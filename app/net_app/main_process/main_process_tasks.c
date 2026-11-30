#include "main_process_tasks.h"

#include "alarm/photo_album.h"
#include "libs/log/log.h"
#include "libs/ntp/ntp_client.h"
#include "libs/platform/command.h"
#include "libs/rtc/rtc_util.h"
#include "libs/time/time_util.h"
#include "net_common/net_common.h"
#include "video_process/video_process.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char *const ntp_fallback_servers[] = {
	"cn.ntp.org.cn",
	"ntp.tencent.com",
	"pool.ntp.org",
	"time.windows.com",
	"time.cloudflare.com",
	NULL
};

int main_task_ntp_sync(void)
{
	ntp_info_t *ntp_server = &g_config.ntp_server;
	const char *used_server = NULL;
	time_t ntp_utc;
	int port;

	if (g_config.time_info.time_mode != NET_TIME_MODE_NTP) {
		LOGI("NTP sync: skipped in manual time mode");
		return -1;
	}

	port = ntp_server->port_no > 0 ? ntp_server->port_no : NTP_DEFAULT_PORT;
	LOGI("NTP sync: querying %s:%d (with fallbacks)", ntp_server->host_name,
	     port);

	if (ntp_query_with_fallback(ntp_server->host_name, port,
				    ntp_fallback_servers, &ntp_utc,
				    &used_server) == 0) {
		if (time_set_epoch(ntp_utc) == 0) {
			LOGI("NTP sync: system time updated from %s",
			     used_server);
			rtc_write(ntp_utc);
			return 0;
		}
	}

	LOGW("NTP sync: all servers failed");
	return -1;
}

int main_task_device_restart(void)
{
	LOGI("Device restart scheduled");
	sleep(1);
	sync();
	net_run_command("reboot >/dev/null 2>&1 &");
	return 0;
}

/* Age of the locked background at the moment EMK opens the file. */
static int intrusion_file_pre_roll_ms(const alarm_event_t *event)
{
	uint64_t now;
	uint64_t age_ms;
	unsigned int cap_ms;

	if (!event->background_mono_us)
		return -1;
	now = time_mono_us();
	if (now <= event->background_mono_us)
		return 0;
	cap_ms = (unsigned int)ALARM_RECORD_PRE_ROLL_SEC * 1000U;
	age_ms = (now - event->background_mono_us) / 1000ULL;
	if (age_ms > cap_ms)
		age_ms = cap_ms;
	return (int)age_ms;
}

int main_task_alarm_record(const alarm_event_t *event)
{
	int pre_ms = -1;

	if (!event || !event->video_path[0])
		return -1;
	if (event->type == NET_ALARM_INTRUSION)
		pre_ms = intrusion_file_pre_roll_ms(event);
	LOGI("alarm_record: %ds pre=%dms for type=%d → %s",
	     event->record_duration_sec, pre_ms, event->type, event->video_path);
	return video_process_record_alarm(event->video_path,
					  event->record_duration_sec,
					  event->snapshot_path, pre_ms);
}

int main_task_temp_detect_compose(const alarm_event_t *event)
{
	photo_frame_t photos[PHOTO_ALBUM_CAPACITY];
	video_still_frame_t stills[PHOTO_FRAMES_MAX];
	int count;
	int i;
	int ret;

	if (!event || !event->video_path[0])
		return -1;
	count = photo_album_copy(photos, PHOTO_ALBUM_CAPACITY);
	if (count <= 0) {
		LOGW("temp_detect compose: no photos collected yet");
		return -1;
	}
	for (i = 0; i < count; ++i) {
		stills[i].bgr = photos[i].bgr;
		stills[i].width = photos[i].width;
		stills[i].height = photos[i].height;
	}
	ret = video_process_compose_stills_mp4(stills, count,
					       event->video_path);
	photo_album_free_copy(photos, count);
	if (ret == 0 && event->snapshot_path[0] &&
	    video_process_attach_mp4_cover(event->video_path,
					   event->snapshot_path) != 0)
		LOGW("temp_detect cover attach failed: %s", event->video_path);
	if (ret == 0)
		LOGI("temp_detect compose: %d photos → %s", count,
		     event->video_path);
	else
		LOGE("temp_detect compose failed: %s", event->video_path);
	return ret;
}

int main_task_http_rebind(void)
{
	LOGI("http_rebind: port cfg changed (http=%d rtsp=%d rtp=%d) — restart net_app to apply",
	     g_config.port_info.http_port_no, g_config.port_info.rtsp_port_no,
	     g_config.port_info.rtp_port_no);
	return 0;
}
