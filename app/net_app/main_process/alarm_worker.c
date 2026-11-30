#include "alarm_worker.h"

#include "alarm_store.h"
#include "alarm_transfer.h"
#include "main_process_tasks.h"
#include "libs/file/file_util.h"
#include "libs/log/log.h"
#include "libs/storage/sd_card.h"
#include "libs/time/time_util.h"
#include "libs/unit/unit_convert.h"
#include "net_common/net_common.h"
#include "rtp/rtp_server.h"
#include "thermal/thermal_data_provider.h"
#include "video_process/image_convert.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ALARM_EVENT_QUEUE_SIZE 16
#define ALARM_TRANSFER_JOB_LIMIT 16
#define ALARM_DATA_JSON_MAX 8192
#define ALARM_WRITE_RECYCLE_TRIES 8
/* 1 Hz across [T-10s, T+50s] is about 61 points. */
#define ALARM_DATA_WINDOW_MAX 64
/* Let the 1 Hz sample that lands on the window edge finish offering its JPEG. */
#define ALARM_SNAPSHOT_SETTLE_US 500000ULL

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_alarm_cond = PTHREAD_COND_INITIALIZER;
static pthread_cond_t s_job_cond = PTHREAD_COND_INITIALIZER;
static int s_inited;
static pthread_t s_thread;
static alarm_event_t s_queue[ALARM_EVENT_QUEUE_SIZE];
static int s_head;
static int s_count;
static int s_transfer_jobs;
static int s_data_jobs;

static const alarm_trigger_t *alarm_trigger_of(int type)
{
	int index = net_alarm_type_index(type);

	return index >= 0 ? &g_config.alarm_triggers[index] : NULL;
}

static int write_bytes(const char *path, const void *data, size_t len)
{
	FILE *fp;
	size_t wrote;

	if (!path || !path[0] || !data)
		return -1;
	fp = fopen(path, "wb");
	if (!fp)
		return -1;
	wrote = fwrite(data, 1, len, fp);
	fclose(fp);
	return wrote == len ? 0 : -1;
}

static void event_keep_dir(const alarm_event_t *event, char *keep, size_t keep_sz)
{
	const char *src;
	char *slash;

	if (!keep || keep_sz == 0)
		return;
	keep[0] = '\0';
	if (!event)
		return;
	if (event->snapshot_path[0])
		src = event->snapshot_path;
	else if (event->data_path[0])
		src = event->data_path;
	else if (event->video_path[0])
		src = event->video_path;
	else
		return;
	snprintf(keep, keep_sz, "%s", src);
	slash = strrchr(keep, '/');
	if (slash)
		*slash = '\0';
}

static int persist_with_space(int (*fn)(const alarm_event_t *),
			      const alarm_event_t *event, const char *keep)
{
	int rc;
	int i;

	rc = fn(event);
	if (rc == 0)
		return 0;
	if (sd_card_enough_space())
		return rc;
	for (i = 0; i < ALARM_WRITE_RECYCLE_TRIES; ++i) {
		if (alarm_store_recycle_oldest(keep) != 0)
			return rc;
		rc = fn(event);
		if (rc == 0)
			return 0;
		if (sd_card_enough_space())
			return rc;
	}
	return rc;
}

static int write_snapshot(const alarm_event_t *event)
{
	thermal_snapshot_t snapshot = { 0 };
	int rc;

	if (!event || !event->snapshot_path[0])
		return 0;
	if (thermal_provider_capture_jpeg(&snapshot) != 0) {
		LOGW("alarm_worker: snapshot unavailable id=%lld",
		     (long long)event->id);
		return -1;
	}
	rc = write_bytes(event->snapshot_path, snapshot.data, snapshot.size);
	thermal_provider_release_snapshot(&snapshot);
	if (rc != 0)
		LOGE("alarm_worker: snapshot write failed %s",
		     event->snapshot_path);
	return rc;
}

/* Write the one strongest JPEG and upload that same buffer. Clears the slot. */
static int commit_intrusion_snapshot(const alarm_event_t *event)
{
	const alarm_trigger_t *trigger;
	unsigned char *jpeg = NULL;
	size_t len = 0;
	int motion = -1;
	int rc;

	if (!event || !event->snapshot_path[0])
		return 0;
	if (alarm_best_frame_take(&jpeg, &len, &motion) != 0)
		return write_snapshot(event);
	rc = write_bytes(event->snapshot_path, jpeg, len);
	if (rc != 0) {
		LOGE("alarm_worker: snapshot write failed %s",
		     event->snapshot_path);
		free(jpeg);
		return rc;
	}
	LOGI("intrusion snapshot motion=%d %s", motion, event->snapshot_path);
	trigger = alarm_trigger_of(event->type);
	if (trigger && trigger->trigger_ftp_enabled &&
	    alarm_ftp_upload_buffer(event, jpeg, len) != 0)
		LOGW("intrusion FTP snapshot failed id=%lld",
		     (long long)event->id);
	free(jpeg);
	return 0;
}

static int format_data_sample(char *chunk, size_t chunk_size, int type,
			      const alarm_sample_t *s, int comma)
{
	const char *sep = comma ? "," : "";

	if (!chunk || !s || chunk_size == 0)
		return -1;
	switch (type) {
	case NET_ALARM_INTRUSION:
		return snprintf(chunk, chunk_size,
				"%s{\"t_us\":%llu,\"motion_level\":%d}",
				sep, (unsigned long long)s->timestamp_us,
				s->motion_level);
	case NET_ALARM_HIGH_TEMP:
	case NET_ALARM_TEMP_DETECT:
		if (isfinite(s->temp_max))
			return snprintf(chunk, chunk_size,
					"%s{\"t_us\":%llu,\"max\":%.1f}",
					sep, (unsigned long long)s->timestamp_us,
					unit_round1f(s->temp_max));
		return snprintf(chunk, chunk_size,
				"%s{\"t_us\":%llu,\"max\":null}",
				sep, (unsigned long long)s->timestamp_us);
	default:
		return -1;
	}
}

static int write_data_json_samples(const alarm_event_t *event,
				   const alarm_sample_t *samples, int count)
{
	char json[ALARM_DATA_JSON_MAX];
	size_t used = 0;
	int i;
	int n;

	if (!event || !event->data_path[0])
		return 0;
	if (count < 0)
		count = 0;
	n = snprintf(json, sizeof(json), "{\"type\":%d,\"samples\":[",
		     event->type);
	if (n < 0 || (size_t)n >= sizeof(json))
		return -1;
	used = (size_t)n;
	for (i = 0; i < count; ++i) {
		char chunk[128];
		int cn;
		int wrote = used > (size_t)n;

		/* Not scored this second. High-temp values on the same sample
		 * are written by the other branch. */
		if (event->type == NET_ALARM_INTRUSION &&
		    samples[i].motion_level < 0)
			continue;
		cn = format_data_sample(chunk, sizeof(chunk), event->type,
					&samples[i], wrote);

		if (cn < 0 || (size_t)cn >= sizeof(chunk) ||
		    used + (size_t)cn + 3 >= sizeof(json))
			return -1;
		memcpy(json + used, chunk, (size_t)cn);
		used += (size_t)cn;
	}
	if (used + 3 >= sizeof(json))
		return -1;
	json[used++] = ']';
	json[used++] = '}';
	json[used] = '\0';
	if (file_write(event->data_path, json) != 0) {
		LOGE("alarm_worker: data.json write failed %s", event->data_path);
		return -1;
	}
	return 0;
}

static int write_data_json(const alarm_event_t *event)
{
	if (!event)
		return 0;
	return write_data_json_samples(event, event->data_samples,
				       event->sample_count);
}

/* High temp is [T-10s, T+(duration-10)s]. Intrusion starts at the locked
 * background and still lasts record_duration_sec. */
static int record_window(const alarm_event_t *event, uint64_t *start_us,
			 uint64_t *end_us)
{
	int pre_ms;
	int forward_ms;
	int total_ms;
	uint64_t pre_us;

	if (!event || !start_us || !end_us || event->record_duration_sec <= 0)
		return 0;
	if (event->type != NET_ALARM_INTRUSION &&
	    event->type != NET_ALARM_HIGH_TEMP)
		return 0;
	total_ms = event->record_duration_sec * 1000;
	pre_ms = ALARM_RECORD_PRE_ROLL_SEC * 1000;
	if (event->type == NET_ALARM_INTRUSION && event->background_mono_us)
		pre_ms = event->pre_roll_ms;
	if (pre_ms < 0)
		pre_ms = 0;
	if (pre_ms > total_ms)
		pre_ms = total_ms;
	forward_ms = total_ms - pre_ms;
	if (forward_ms < 1000)
		forward_ms = 1000;
	pre_us = (uint64_t)pre_ms * 1000ULL;
	*start_us = event->timestamp_us > pre_us ? event->timestamp_us - pre_us :
						   0;
	*end_us = event->timestamp_us + (uint64_t)forward_ms * 1000ULL;
	return 1;
}

/* src is oldest-first. A timestamp already kept is skipped. */
static int append_span(alarm_sample_t *dst, int count, const alarm_sample_t *src,
		       int src_count, uint64_t start_us, uint64_t end_us)
{
	int i;

	if (!dst || !src || count < 0)
		return count < 0 ? 0 : count;
	for (i = 0; i < src_count && count < ALARM_DATA_WINDOW_MAX; ++i) {
		uint64_t ts = src[i].timestamp_us;

		if (ts < start_us || ts > end_us)
			continue;
		if (count > 0 && ts <= dst[count - 1].timestamp_us)
			continue;
		dst[count++] = src[i];
	}
	return count;
}

/*
 * The publish snapshot still holds [T-10s, T]. By the end of a 60s record
 * that first second can have fallen out of the 60-deep live ring, so keep
 * the snapshot and only append samples newer than it.
 */
static int collect_record_window(alarm_sample_t *out, const alarm_event_t *event,
				 uint64_t start_us, uint64_t end_us)
{
	alarm_sample_t live[ALARM_SAMPLE_QUEUE_MAX];
	int count;
	int live_n;

	count = append_span(out, 0, event->data_samples, event->sample_count,
			    start_us, end_us);
	live_n = alarm_sample_queue_copy(live, ALARM_SAMPLE_QUEUE_MAX);
	return append_span(out, count, live, live_n, start_us, end_us);
}

static int save_data_json(const alarm_event_t *event,
			  const alarm_sample_t *samples, int count)
{
	char keep[256];
	int rc;
	int i;

	event_keep_dir(event, keep, sizeof(keep));
	rc = write_data_json_samples(event, samples, count);
	if (rc == 0 || sd_card_enough_space())
		return rc;
	for (i = 0; i < ALARM_WRITE_RECYCLE_TRIES; ++i) {
		if (alarm_store_recycle_oldest(keep) != 0)
			return rc;
		rc = write_data_json_samples(event, samples, count);
		if (rc == 0 || sd_card_enough_space())
			return rc;
	}
	return rc;
}

static int background_jpeg_path(const alarm_event_t *event, char *out, size_t out_sz)
{
	const char *slash;
	int dir_len;

	if (!event || !event->snapshot_path[0] || !out || out_sz == 0)
		return -1;
	slash = strrchr(event->snapshot_path, '/');
	if (!slash)
		return -1;
	dir_len = (int)(slash - event->snapshot_path);
	if (snprintf(out, out_sz, "%.*s/background.jpg", dir_len,
		     event->snapshot_path) >= (int)out_sz)
		return -1;
	return 0;
}

/* Stretch this raw frame to gray so the locked background can be opened beside the clip. */
static int raw_background_jpeg(const uint16_t *raw, size_t count, int width,
			       int height, unsigned char **jpeg, size_t *len)
{
	uint16_t lo;
	uint16_t hi;
	unsigned int span;
	unsigned char *bgr;
	size_t i;
	int rc;

	if (!raw || count == 0 || width <= 0 || height <= 0)
		return -1;
	lo = raw[0];
	hi = raw[0];
	for (i = 1; i < count; ++i) {
		if (raw[i] < lo)
			lo = raw[i];
		if (raw[i] > hi)
			hi = raw[i];
	}
	span = (unsigned int)hi - (unsigned int)lo;
	if (span == 0)
		span = 1;
	bgr = malloc(count * 3U);
	if (!bgr)
		return -1;
	for (i = 0; i < count; ++i) {
		unsigned char gray = (unsigned char)(((unsigned int)raw[i] -
						       (unsigned int)lo) *
						      255U / span);

		bgr[i * 3U] = gray;
		bgr[i * 3U + 1U] = gray;
		bgr[i * 3U + 2U] = gray;
	}
	rc = image_bgr_to_jpeg_mem(bgr, width, height, 85, jpeg, len);
	free(bgr);
	return rc;
}

static void save_background_image(const alarm_event_t *event)
{
	uint16_t *raw = NULL;
	size_t count = 0;
	int width = 0;
	int height = 0;
	unsigned char *jpeg = NULL;
	size_t len = 0;
	char path[256];

	if (alarm_background_raw_take(&raw, &count, &width, &height) != 0)
		return;
	if (background_jpeg_path(event, path, sizeof(path)) == 0 &&
	    raw_background_jpeg(raw, count, width, height, &jpeg, &len) == 0 &&
	    write_bytes(path, jpeg, len) != 0)
		LOGW("alarm_worker: background.jpg write failed %s", path);
	free(jpeg);
	free(raw);
}

static void save_intrusion_snapshot(const alarm_event_t *event)
{
	char keep[256];

	if (!event || event->type != NET_ALARM_INTRUSION)
		return;
	event_keep_dir(event, keep, sizeof(keep));
	(void)persist_with_space(commit_intrusion_snapshot, event, keep);
}

static void arm_intrusion_snapshot(const alarm_event_t *event)
{
	uint64_t start_us = 0;
	uint64_t end_us = 0;

	if (!record_window(event, &start_us, &end_us))
		return;
	alarm_best_frame_arm(start_us, end_us);
}

static void wait_until_us(uint64_t deadline_us)
{
	pthread_mutex_lock(&s_lock);
	while (s_inited && time_now_us() < deadline_us) {
		struct timespec ts;

		ts.tv_sec = (time_t)(deadline_us / 1000000ULL);
		ts.tv_nsec = (long)((deadline_us % 1000000ULL) * 1000ULL);
		pthread_cond_timedwait(&s_job_cond, &s_lock, &ts);
	}
	pthread_mutex_unlock(&s_lock);
}

static void *data_window_main(void *opaque)
{
	alarm_event_t *event = opaque;
	alarm_sample_t samples[ALARM_DATA_WINDOW_MAX];
	uint64_t start_us = 0;
	uint64_t end_us = 0;
	int count = 0;

	if (record_window(event, &start_us, &end_us)) {
		wait_until_us(end_us + ALARM_SNAPSHOT_SETTLE_US);
		save_intrusion_snapshot(event);
		count = collect_record_window(samples, event, start_us, end_us);
		if (save_data_json(event, samples, count) == 0)
			LOGI("alarm data.json %d samples %s", count,
			     event->data_path);
	}
	free(event);
	net_storage_gate(NET_STORAGE_GATE_RELEASE, 0);

	pthread_mutex_lock(&s_lock);
	s_data_jobs--;
	pthread_cond_broadcast(&s_job_cond);
	pthread_mutex_unlock(&s_lock);
	return NULL;
}

/* 1 when this event owns a delayed data.json. 0 means write it now. */
static int submit_data_window_job(const alarm_event_t *event)
{
	alarm_event_t *copy;
	pthread_t thread;
	uint64_t start_us;
	uint64_t end_us;

	if (!record_window(event, &start_us, &end_us) || !event->data_path[0])
		return 0;
	copy = malloc(sizeof(*copy));
	if (!copy)
		return 0;
	*copy = *event;

	pthread_mutex_lock(&s_lock);
	if (!s_inited || s_data_jobs >= ALARM_EVENT_QUEUE_SIZE) {
		pthread_mutex_unlock(&s_lock);
		LOGW("alarm data window skipped");
		free(copy);
		return 0;
	}
	s_data_jobs++;
	pthread_mutex_unlock(&s_lock);

	/* Keeps the claim from plan_paths until data.json is written. */
	if (pthread_create(&thread, NULL, data_window_main, copy) != 0) {
		pthread_mutex_lock(&s_lock);
		s_data_jobs--;
		pthread_cond_broadcast(&s_job_cond);
		pthread_mutex_unlock(&s_lock);
		free(copy);
		LOGW("alarm data window thread failed");
		return 0;
	}
	pthread_detach(thread);
	return 1;
}

static int record_alarm_file(const alarm_event_t *event)
{
	if (event->type == NET_ALARM_TEMP_DETECT)
		return main_task_temp_detect_compose(event);
	return main_task_alarm_record(event);
}

static void persist_files(const alarm_event_t *event)
{
	const alarm_trigger_t *trigger;
	char keep[256];
	int window;

	if (!event)
		return;
	event_keep_dir(event, keep, sizeof(keep));
	alarm_store_recycle_if_needed(keep);
	if (event->type == NET_ALARM_INTRUSION) {
		arm_intrusion_snapshot(event);
		save_background_image(event);
	} else {
		(void)persist_with_space(write_snapshot, event, keep);
	}
	window = submit_data_window_job(event);
	if (!window) {
		save_intrusion_snapshot(event);
		(void)persist_with_space(write_data_json, event, keep);
	}
	trigger = alarm_trigger_of(event->type);
	if (trigger && trigger->trigger_record_enabled && event->video_path[0])
		(void)persist_with_space(record_alarm_file, event, keep);
	if (!window && (event->snapshot_path[0] || event->data_path[0] ||
			event->video_path[0]))
		net_storage_gate(NET_STORAGE_GATE_RELEASE, 0);
}

static void *linkage_job_main(void *opaque)
{
	alarm_event_t *event = opaque;
	const alarm_trigger_t *trigger = alarm_trigger_of(event->type);

	/* Intrusion FTP uploads the peak snapshot when the clip window ends. */
	if (trigger && trigger->trigger_ftp_enabled &&
	    event->type != NET_ALARM_INTRUSION)
		alarm_ftp_upload(event);
	if (trigger && trigger->trigger_webhook_enabled)
		alarm_webhook_post(event);
	free(event);

	pthread_mutex_lock(&s_lock);
	s_transfer_jobs--;
	pthread_cond_broadcast(&s_job_cond);
	pthread_mutex_unlock(&s_lock);
	return NULL;
}

static void submit_linkage_job(const alarm_event_t *event)
{
	alarm_event_t *job;
	pthread_t thread;
	const alarm_trigger_t *trigger;

	if (!event)
		return;
	trigger = alarm_trigger_of(event->type);
	if (!trigger ||
	    (!trigger->trigger_ftp_enabled && !trigger->trigger_webhook_enabled))
		return;
	job = calloc(1, sizeof(*job));
	if (!job)
		return;
	*job = *event;

	pthread_mutex_lock(&s_lock);
	if (s_transfer_jobs >= ALARM_TRANSFER_JOB_LIMIT) {
		pthread_mutex_unlock(&s_lock);
		LOGW("Alarm transfer job limit reached");
		free(job);
		return;
	}
	s_transfer_jobs++;
	pthread_mutex_unlock(&s_lock);

	if (pthread_create(&thread, NULL, linkage_job_main, job) != 0) {
		pthread_mutex_lock(&s_lock);
		s_transfer_jobs--;
		pthread_cond_broadcast(&s_job_cond);
		pthread_mutex_unlock(&s_lock);
		free(job);
		return;
	}
	pthread_detach(thread);
}

static void *alarm_worker_main(void *unused)
{
	(void)unused;
	for (;;) {
		alarm_event_t event;

		pthread_mutex_lock(&s_lock);
		while (s_inited && s_count == 0)
			pthread_cond_wait(&s_alarm_cond, &s_lock);
		if (!s_inited && s_count == 0) {
			pthread_mutex_unlock(&s_lock);
			break;
		}
		event = s_queue[s_head];
		s_head = (s_head + 1) % ALARM_EVENT_QUEUE_SIZE;
		s_count--;
		pthread_mutex_unlock(&s_lock);

		persist_files(&event);
		submit_linkage_job(&event);
	}
	return NULL;
}

int alarm_worker_submit(const alarm_event_t *event)
{
	alarm_event_t enriched;
	int tail;

	if (!event)
		return -1;
	pthread_mutex_lock(&s_lock);
	if (!s_inited || s_count == ALARM_EVENT_QUEUE_SIZE) {
		pthread_mutex_unlock(&s_lock);
		LOGW("Alarm linkage queue unavailable or full");
		return -1;
	}
	pthread_mutex_unlock(&s_lock);

	enriched = *event;
	if (alarm_store_insert(&enriched) != 0)
		LOGW("alarm_worker: persist skipped, realtime path continues");

	pthread_mutex_lock(&s_lock);
	if (!s_inited || s_count == ALARM_EVENT_QUEUE_SIZE) {
		pthread_mutex_unlock(&s_lock);
		LOGW("Alarm linkage queue unavailable or full");
		if (enriched.snapshot_path[0] || enriched.data_path[0] ||
		    enriched.video_path[0])
			net_storage_gate(NET_STORAGE_GATE_RELEASE, 0);
		return -1;
	}
	tail = (s_head + s_count) % ALARM_EVENT_QUEUE_SIZE;
	s_queue[tail] = enriched;
	s_count++;
	pthread_cond_signal(&s_alarm_cond);
	pthread_mutex_unlock(&s_lock);
	rtp_push_alarm_event(&enriched);
	return 0;
}

int alarm_worker_start(void)
{
	if (alarm_store_init() != 0)
		LOGW("alarm_store_init failed, alarm rows unavailable");
	s_head = 0;
	s_count = 0;
	s_transfer_jobs = 0;
	s_data_jobs = 0;
	s_inited = 1;
	if (alarm_transfer_init() != 0) {
		s_inited = 0;
		LOGE("Failed to initialize alarm transfer client");
		return -1;
	}
	if (pthread_create(&s_thread, NULL, alarm_worker_main, NULL) != 0) {
		s_inited = 0;
		alarm_transfer_uninit();
		LOGE("Failed to start alarm_worker");
		return -1;
	}
	LOGI("alarm_worker started");
	return 0;
}

void alarm_worker_stop(void)
{
	pthread_mutex_lock(&s_lock);
	s_inited = 0;
	pthread_cond_signal(&s_alarm_cond);
	pthread_cond_broadcast(&s_job_cond);
	pthread_mutex_unlock(&s_lock);
	pthread_join(s_thread, NULL);
	pthread_mutex_lock(&s_lock);
	while (s_transfer_jobs > 0 || s_data_jobs > 0)
		pthread_cond_wait(&s_job_cond, &s_lock);
	pthread_mutex_unlock(&s_lock);
	alarm_transfer_uninit();
}
