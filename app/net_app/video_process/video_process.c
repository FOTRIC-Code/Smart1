#include "video_process.h"

#include "mp4_cover.h"
#include "thermal/thermal_data_provider.h"
#include "image_convert.h"
#include "osd_text.h"
#include "rga_convert.h"
#include "libs/log/log.h"
#include "net_common/net_common.h"
#include "emk/emk_adapter.h"
#include "emk/emk_encode.h"
#include "emk/emk.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* UVC → BGR → RGA I420; encode continuously for live view and alarm pre-roll. */

#define VIDEO_POLL_US 2000
#define VIDEO_UVC_RETRY_US (1 * 1000000)
#define VIDEO_UVC_STALL_US (3 * 1000000)
#define VIDEO_ALARM_PRE_ROLL_MS \
	((unsigned int)ALARM_RECORD_PRE_ROLL_SEC * 1000U)

static pthread_t s_thread;
static volatile int s_running;
static int s_started;

struct cover_job {
	char mp4[256];
	char jpeg[256];
	unsigned int delay_ms;
};

static int attach_emk_cover_file(const char *mp4, const char *jpeg)
{
	FILE *fp;
	unsigned char *data;
	long size;
	int rc;

	fp = fopen(jpeg, "rb");
	if (!fp)
		return MP4_COVER_PENDING;
	if (fseek(fp, 0, SEEK_END) != 0 ||
	    (size = ftell(fp)) <= 0 || size > 16 * 1024 * 1024 ||
	    fseek(fp, 0, SEEK_SET) != 0) {
		fclose(fp);
		return -1;
	}
	data = malloc((size_t)size);
	if (!data) {
		fclose(fp);
		return -1;
	}
	if (fread(data, 1, (size_t)size, fp) != (size_t)size) {
		free(data);
		fclose(fp);
		return -1;
	}
	fclose(fp);
	rc = emk_record_set_mp4_cover(mp4, data, (size_t)size);
	free(data);
	if (rc == EMK_OK)
		return 0;
	return rc == EMK_ERR_IO || rc == EMK_ERR_STATE ?
		       MP4_COVER_PENDING :
		       -1;
}

static void sleep_ms(unsigned int ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000U;
	ts.tv_nsec = (long)(ms % 1000U) * 1000000L;
	while (clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, &ts) == EINTR)
		;
}

/* EMK closes the MP4 on its media thread. The intrusion JPEG appears at clip end. */
static void *cover_main(void *arg)
{
	struct cover_job *job = arg;
	int i;
	int rc = MP4_COVER_PENDING;

	sleep_ms(job->delay_ms);
	for (i = 0; i < 40 && rc == MP4_COVER_PENDING; ++i) {
		if (access(job->jpeg, R_OK) != 0) {
			sleep_ms(250);
			continue;
		}
		rc = attach_emk_cover_file(job->mp4, job->jpeg);
		if (rc == MP4_COVER_PENDING)
			sleep_ms(250);
	}
	if (rc != 0)
		LOGW("[VIDEO] mp4 cover not written: %s", job->mp4);
	free(job);
	return NULL;
}

static void schedule_mp4_cover(const char *mp4, const char *jpeg,
			       unsigned int delay_ms)
{
	struct cover_job *job;
	pthread_t thread;

	if (!jpeg || !jpeg[0])
		return;
	job = calloc(1, sizeof(*job));
	if (!job)
		return;
	if (snprintf(job->mp4, sizeof(job->mp4), "%s", mp4) >=
		    (int)sizeof(job->mp4) ||
	    snprintf(job->jpeg, sizeof(job->jpeg), "%s", jpeg) >=
		    (int)sizeof(job->jpeg)) {
		free(job);
		LOGW("[VIDEO] mp4 cover path too long: %s", mp4);
		return;
	}
	job->delay_ms = delay_ms;
	if (pthread_create(&thread, NULL, cover_main, job) != 0) {
		free(job);
		LOGW("[VIDEO] mp4 cover thread failed: %s", mp4);
		return;
	}
	pthread_detach(thread);
}

int video_process_attach_mp4_cover(const char *mp4_path, const char *jpeg_path)
{
	return mp4_attach_jpeg_cover(mp4_path, jpeg_path);
}

int video_process_record_alarm(const char *path, int duration_sec,
			       const char *cover_jpeg, int pre_roll_ms)
{
	unsigned int forward_ms;
	unsigned int total_ms;
	unsigned int pre_ms;

	if (!s_started || duration_sec <= 0 || !path || !path[0])
		return -1;
	/* record_duration_sec is the total length, pre-roll included. */
	total_ms = (unsigned int)duration_sec * 1000U;
	pre_ms = pre_roll_ms < 0 ? VIDEO_ALARM_PRE_ROLL_MS :
				   (unsigned int)pre_roll_ms;
	if (pre_ms > total_ms)
		pre_ms = total_ms;
	forward_ms = total_ms > pre_ms ? total_ms - pre_ms : 1000U;
	if (emk_adapter_record(path, pre_ms, forward_ms) != 0) {
		LOGE("[VIDEO] alarm MP4 task record start failed: %s", path);
		return -1;
	}
	/* EMK keeps the file open until the task ends. Format waits with umount. */
	schedule_mp4_cover(path, cover_jpeg, forward_ms + 2000U);
	LOGI("[VIDEO] alarm MP4 task record started: %s", path);
	return 0;
}

static uint64_t now_us(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

static stream_info_t *stream_101(void)
{
	int i;

	for (i = 0; i < g_config.stream_count; ++i) {
		if (g_config.streams[i].id == 101)
			return &g_config.streams[i];
	}
	return g_config.stream_count > 0 ? &g_config.streams[0] : NULL;
}

/* Live size is the UVC preview (320x240 or 384x288). RGA wants 16 alignment. */
static void target_size(int src_w, int src_h, int *out_w, int *out_h)
{
	*out_w = image_align16(src_w);
	*out_h = image_align16(src_h);
}

static int ensure_buf(unsigned char **buf, int *cap, int need)
{
	if (*cap >= need)
		return 0;
	free(*buf);
	*buf = malloc((size_t)need);
	*cap = *buf ? need : 0;
	return *buf ? 0 : -1;
}

static int to_i420(const unsigned char *bgr, int src_w, int src_h, int dst_w,
		   int dst_h, unsigned char **i420, int *i420_cap, uint64_t t)
{
	struct rga_rgba_patch patches[3];
	int count;

	if (ensure_buf(i420, i420_cap, dst_w * dst_h * 3 / 2) != 0)
		return -1;
	count = osd_text_collect(dst_w, dst_h, t, patches, 3);
	if (rga_convert_bgr_to_i420_osd(bgr, src_w, src_h, *i420, dst_w, dst_h,
					0, 0, patches, count, NULL) == 0)
		return 0;
	{
		static int failed_logged;

		if (!failed_logged) {
			failed_logged = 1;
			LOGW("[VIDEO] RGA BGR->I420 failed %dx%d -> %dx%d",
			     src_w, src_h, dst_w, dst_h);
		}
	}
	return -1;
}

static void *capture_thread(void *arg)
{
	unsigned char *bgr = NULL;
	unsigned char *i420 = NULL;
	int bgr_cap = 0;
	int i420_cap = 0;
	uint64_t last_uvc_try = 0;
	uint64_t native_ok_since = 0;
	unsigned int last_frame_no = 0;
	int have_frame = 0;
	int uvc_restarts = 0;

	(void)arg;
	LOGI("[VIDEO] capture started");

	while (s_running) {
		thermal_preview_frame_t preview = { 0 };
		int src_w = 0;
		int src_h = 0;
		int dst_w = 0;
		int dst_h = 0;
		unsigned int frame_no = 0;
		uint64_t t = now_us();
		stream_info_t *stream;

		if (thermal_provider_get_native_size(&src_w, &src_h) != 0 ||
		    src_w <= 0 || src_h <= 0) {
			native_ok_since = 0;
			if (t - last_uvc_try >= VIDEO_UVC_RETRY_US) {
				last_uvc_try = t;
				thermal_provider_start();
			}
			usleep(VIDEO_POLL_US);
			continue;
		}
		if (!native_ok_since)
			native_ok_since = t;

		if (ensure_buf(&bgr, &bgr_cap, src_w * src_h * 3) != 0) {
			usleep(VIDEO_POLL_US);
			continue;
		}
		preview.data = bgr;
		preview.capacity = (size_t)bgr_cap;
		if (thermal_provider_copy_preview_bgr(&preview) != 0) {
			if (!have_frame && native_ok_since &&
			    t - native_ok_since > VIDEO_UVC_STALL_US &&
			    uvc_restarts < 5) {
				thermal_frame_stats_t rs = { 0 };

				thermal_provider_get_frame_stats(&rs);
				if (rs.callbacks == 0) {
					uvc_restarts++;
					thermal_provider_stop();
					usleep(500000);
					thermal_provider_start();
					native_ok_since = 0;
				} else {
					native_ok_since = t;
				}
			}
			usleep(VIDEO_POLL_US);
			continue;
		}
		uvc_restarts = 0;
		src_w = preview.width;
		src_h = preview.height;
		frame_no = preview.frame_no;

		/* Same UVC frame_no → keep last I420. Encode runs on a new frame_no.
		 * USB re-enumeration freezes this number. thermal_uvc logs out the
		 * deleted usbfs node after 3s without frame callbacks. */
		if (have_frame && frame_no == last_frame_no) {
			usleep(VIDEO_POLL_US);
			continue;
		}

		target_size(src_w, src_h, &dst_w, &dst_h);
		stream = stream_101();
		if (stream && (stream->width != dst_w || stream->height != dst_h)) {
			LOGI("[VIDEO] UVC encode size %dx%d", dst_w, dst_h);
			stream->width = dst_w;
			stream->height = dst_h;
		}

		if (to_i420(bgr, src_w, src_h, dst_w, dst_h, &i420, &i420_cap, t) != 0)
			continue;

		emk_encode_publish_i420(i420, dst_w, dst_h, frame_no);
		last_frame_no = frame_no;
		have_frame = 1;
	}

	free(bgr);
	free(i420);
	osd_text_reset();
	rga_convert_reset();
	LOGI("[VIDEO] capture stopped");
	return NULL;
}

int video_process_start(void)
{
	if (s_started)
		return 0;
	s_running = 1;
	if (pthread_create(&s_thread, NULL, capture_thread, NULL) != 0) {
		s_running = 0;
		LOGE("[VIDEO] capture thread failed");
		return -1;
	}
	s_started = 1;
	if (emk_adapter_start() != 0) {
		LOGW("[VIDEO] EMK start failed, RTSP/WebRTC unavailable");
	} else if (emk_encode_start() != 0) {
		LOGW("[VIDEO] EMK encoder start failed");
		emk_adapter_stop();
	}
	return 0;
}

void video_process_stop(void)
{
	if (!s_started)
		return;
	s_running = 0;
	pthread_join(s_thread, NULL);
	emk_encode_stop();
	emk_adapter_stop();
	s_started = 0;
}

int video_process_webrtc_answer(const char *type, const char *offer,
				const char *app, const char *stream,
				const char *host, char **out_answer,
				char *errbuf, size_t errbuf_sz)
{
	char candidate_ip[64] = { 0 };
	const char *candidate = NULL;
	size_t n;

	if (!type || strcmp(type, "play") != 0 || !app ||
	    strcmp(app, "video") != 0 || !stream ||
	    strcmp(stream, "101") != 0) {
		if (errbuf && errbuf_sz)
			snprintf(errbuf, errbuf_sz, "unsupported stream");
		return -1;
	}
	if (host && host[0]) {
		n = strcspn(host, ":");
		if (n > 0 && n < sizeof(candidate_ip)) {
			memcpy(candidate_ip, host, n);
			candidate_ip[n] = 0;
			candidate = candidate_ip;
		}
	}
	return emk_adapter_webrtc_answer(offer, stream, candidate, out_answer,
					 errbuf, errbuf_sz);
}
