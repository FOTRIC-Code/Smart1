#include "net_common.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

net_app_config_t g_config;
system_status_t g_system_status;
net_alarm_device_info_t g_dev_info;

static pthread_mutex_t s_sample_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_temp_lock = PTHREAD_MUTEX_INITIALIZER;
static alarm_sample_queue_t s_sample_queue;

void net_common_set_global_temps(const net_global_temps_t *temps)
{
	pthread_mutex_lock(&s_temp_lock);
	if (temps && temps->valid) {
		g_system_status.global_min_c = temps->min_c;
		g_system_status.global_max_c = temps->max_c;
		g_system_status.global_min_x = temps->min_x;
		g_system_status.global_min_y = temps->min_y;
		g_system_status.global_max_x = temps->max_x;
		g_system_status.global_max_y = temps->max_y;
		g_system_status.global_frame_w = temps->width;
		g_system_status.global_frame_h = temps->height;
		g_system_status.global_temp_valid = 1;
	} else {
		g_system_status.global_temp_valid = 0;
	}
	pthread_mutex_unlock(&s_temp_lock);
}

int net_common_get_global_temps(net_global_temps_t *temps)
{
	int valid;

	pthread_mutex_lock(&s_temp_lock);
	valid = g_system_status.global_temp_valid;
	if (temps) {
		memset(temps, 0, sizeof(*temps));
		temps->valid = valid;
		if (valid) {
			temps->min_c = g_system_status.global_min_c;
			temps->max_c = g_system_status.global_max_c;
			temps->min_x = g_system_status.global_min_x;
			temps->min_y = g_system_status.global_min_y;
			temps->max_x = g_system_status.global_max_x;
			temps->max_y = g_system_status.global_max_y;
			temps->width = g_system_status.global_frame_w;
			temps->height = g_system_status.global_frame_h;
		}
	}
	pthread_mutex_unlock(&s_temp_lock);
	return valid;
}

void alarm_sample_queue_push(const alarm_sample_t *sample)
{
	if (!sample)
		return;
	pthread_mutex_lock(&s_sample_lock);
	s_sample_queue.samples[s_sample_queue.head] = *sample;
	s_sample_queue.head =
		(s_sample_queue.head + 1) % ALARM_SAMPLE_QUEUE_MAX;
	if (s_sample_queue.count < ALARM_SAMPLE_QUEUE_MAX)
		s_sample_queue.count++;
	pthread_mutex_unlock(&s_sample_lock);
}

int alarm_sample_queue_copy(alarm_sample_t *out, int max_count)
{
	int n;
	int i;
	int start;

	if (!out || max_count <= 0)
		return 0;
	pthread_mutex_lock(&s_sample_lock);
	n = s_sample_queue.count;
	if (n > max_count)
		n = max_count;
	start = (s_sample_queue.head - n + ALARM_SAMPLE_QUEUE_MAX) %
		ALARM_SAMPLE_QUEUE_MAX;
	for (i = 0; i < n; ++i)
		out[i] = s_sample_queue.samples[(start + i) %
						ALARM_SAMPLE_QUEUE_MAX];
	pthread_mutex_unlock(&s_sample_lock);
	return n;
}

void alarm_sample_queue_clear_motion(void)
{
	int i;
	int start;

	pthread_mutex_lock(&s_sample_lock);
	start = (s_sample_queue.head - s_sample_queue.count +
		 ALARM_SAMPLE_QUEUE_MAX) %
		ALARM_SAMPLE_QUEUE_MAX;
	for (i = 0; i < s_sample_queue.count; ++i) {
		int idx = (start + i) % ALARM_SAMPLE_QUEUE_MAX;

		s_sample_queue.samples[idx].motion_level = -1;
	}
	pthread_mutex_unlock(&s_sample_lock);
}

static pthread_mutex_t s_bg_lock = PTHREAD_MUTEX_INITIALIZER;
static uint16_t *s_bg_raw;
static size_t s_bg_count;
static int s_bg_width;
static int s_bg_height;

void alarm_background_raw_clear(void)
{
	pthread_mutex_lock(&s_bg_lock);
	free(s_bg_raw);
	s_bg_raw = NULL;
	s_bg_count = 0;
	s_bg_width = 0;
	s_bg_height = 0;
	pthread_mutex_unlock(&s_bg_lock);
}

void alarm_background_raw_put(uint16_t *raw, size_t count, int width, int height)
{
	if (!raw || count == 0 || width <= 0 || height <= 0 ||
	    (size_t)width * (size_t)height != count) {
		free(raw);
		return;
	}
	pthread_mutex_lock(&s_bg_lock);
	free(s_bg_raw);
	s_bg_raw = raw;
	s_bg_count = count;
	s_bg_width = width;
	s_bg_height = height;
	pthread_mutex_unlock(&s_bg_lock);
}

int alarm_background_raw_take(uint16_t **out, size_t *count, int *width,
			      int *height)
{
	if (!out || !count || !width || !height)
		return -1;
	*out = NULL;
	*count = 0;
	pthread_mutex_lock(&s_bg_lock);
	if (!s_bg_raw) {
		pthread_mutex_unlock(&s_bg_lock);
		return -1;
	}
	*out = s_bg_raw;
	*count = s_bg_count;
	*width = s_bg_width;
	*height = s_bg_height;
	s_bg_raw = NULL;
	s_bg_count = 0;
	s_bg_width = 0;
	s_bg_height = 0;
	pthread_mutex_unlock(&s_bg_lock);
	return 0;
}

static pthread_mutex_t s_best_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned char *s_best_jpeg;
static size_t s_best_len;
static int s_best_motion = -1;
static uint64_t s_best_ts;
static int s_best_armed;
static uint64_t s_best_start_us;
static uint64_t s_best_end_us;

static void clear_best_jpeg_locked(void)
{
	free(s_best_jpeg);
	s_best_jpeg = NULL;
	s_best_len = 0;
	s_best_motion = -1;
	s_best_ts = 0;
}

static void disarm_best_frame_locked(void)
{
	s_best_armed = 0;
	s_best_start_us = 0;
	s_best_end_us = 0;
}

static int in_best_window_locked(uint64_t timestamp_us)
{
	return timestamp_us >= s_best_start_us && timestamp_us <= s_best_end_us;
}

/* A second alarm that starts while this clip is still open keeps the first window. */
static int best_window_busy_locked(uint64_t start_us)
{
	return s_best_armed && start_us < s_best_end_us;
}

static int best_jpeg_expired_locked(uint64_t timestamp_us)
{
	int dur = g_config.intrusion_alarm.record_duration_sec;
	uint64_t keep_us;

	if (dur <= 0)
		dur = 30;
	keep_us = (uint64_t)(dur + ALARM_RECORD_PRE_ROLL_SEC) * 1000000ULL;
	return timestamp_us > s_best_ts && timestamp_us - s_best_ts > keep_us;
}

/* Higher score wins. Equal score keeps the frame already stored. */
static int best_jpeg_should_replace_locked(int motion, uint64_t timestamp_us)
{
	if (s_best_motion < 0)
		return 1;
	if (s_best_armed)
		return !in_best_window_locked(s_best_ts) || motion > s_best_motion;
	return motion > s_best_motion || best_jpeg_expired_locked(timestamp_us);
}

void alarm_best_frame_arm(uint64_t start_us, uint64_t end_us)
{
	if (end_us < start_us)
		return;
	pthread_mutex_lock(&s_best_lock);
	if (!best_window_busy_locked(start_us)) {
		s_best_armed = 1;
		s_best_start_us = start_us;
		s_best_end_us = end_us;
		if (s_best_jpeg && !in_best_window_locked(s_best_ts))
			clear_best_jpeg_locked();
	}
	pthread_mutex_unlock(&s_best_lock);
}

void alarm_best_frame_offer(int motion, uint64_t timestamp_us,
			    const void *jpeg, size_t len)
{
	unsigned char *copy;

	if (motion < 0 || !jpeg || len == 0 || len > ALARM_MOTION_FRAME_MAX_BYTES)
		return;
	copy = malloc(len);
	if (!copy)
		return;
	memcpy(copy, jpeg, len);

	pthread_mutex_lock(&s_best_lock);
	if (s_best_armed && !in_best_window_locked(timestamp_us)) {
		pthread_mutex_unlock(&s_best_lock);
		free(copy);
		return;
	}
	if (best_jpeg_should_replace_locked(motion, timestamp_us)) {
		free(s_best_jpeg);
		s_best_jpeg = copy;
		s_best_len = len;
		s_best_motion = motion;
		s_best_ts = timestamp_us;
		copy = NULL;
	}
	pthread_mutex_unlock(&s_best_lock);
	free(copy);
}

int alarm_best_frame_take(unsigned char **out_jpeg, size_t *out_len, int *motion)
{
	if (!out_jpeg || !out_len)
		return -1;
	*out_jpeg = NULL;
	*out_len = 0;
	pthread_mutex_lock(&s_best_lock);
	if (!s_best_jpeg || s_best_len == 0) {
		disarm_best_frame_locked();
		pthread_mutex_unlock(&s_best_lock);
		return -1;
	}
	*out_jpeg = s_best_jpeg;
	*out_len = s_best_len;
	if (motion)
		*motion = s_best_motion;
	s_best_jpeg = NULL; /* caller owns this buffer */
	clear_best_jpeg_locked();
	disarm_best_frame_locked();
	pthread_mutex_unlock(&s_best_lock);
	return 0;
}

void alarm_best_frame_clear_unarmed(void)
{
	pthread_mutex_lock(&s_best_lock);
	if (!s_best_armed)
		clear_best_jpeg_locked();
	pthread_mutex_unlock(&s_best_lock);
}

static void set_str(char *dst, size_t size, const char *src)
{
	if (!dst || size == 0)
		return;
	snprintf(dst, size, "%s", src ? src : "");
}

void net_common_set_runtime_defaults(void)
{
	int i;

	memset(&g_system_status, 0, sizeof(g_system_status));
	g_system_status.network_mode = -1;
	memset(&g_dev_info, 0, sizeof(g_dev_info));
	g_dev_info.channel_id = NET_ALARM_CHANNEL_ID;

	g_config.stream_count = 1;
	g_config.streams[0].id = 101;
	set_str(g_config.streams[0].codec_type,
		sizeof(g_config.streams[0].codec_type), "h264");
	g_config.streams[0].bit_rate = 400000;
	/* Filled from the attached UVC frame (320x240 or 384x288). */
	g_config.streams[0].width = 0;
	g_config.streams[0].height = 0;
	/* Stream at 25fps; GOP=6 ≈ 0.24s for low live latency. */
	g_config.streams[0].max_frame_rate = 25;
	g_config.streams[0].gop_size = 6;
	g_config.streams[0].h264_profile = 1;
	set_str(g_config.streams[0].quality_control_type,
		sizeof(g_config.streams[0].quality_control_type), "MDQ");
	for (i = 0; i < NET_PARKIA_ALARM_TYPE_COUNT; ++i)
		net_alarm_schedule_set_default(&g_config.alarm_schedules[i]);
	g_config.storage.id = NET_STORAGE_VOLUME_ID;
	set_str(g_config.storage.name, sizeof(g_config.storage.name), "sd0");
	g_config.storage.attr = NET_STORAGE_ATTR_RW;
	g_config.storage.recycling = 1;
}

/*
 * One counter of claims not yet released. A delayed data.json keeps the
 * claim taken when its path was planned. Open MP4s are left to umount.
 */
static pthread_mutex_t s_gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_gate_cond;
static int s_gate_cond_ready;
static net_enum_storage_gate_state_t s_gate_state = NET_STORAGE_GATE_IDLE;
static int s_gate_users;

static void gate_init_cond(void)
{
	pthread_condattr_t attr;

	if (s_gate_cond_ready)
		return;
	pthread_condattr_init(&attr);
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	pthread_cond_init(&s_gate_cond, &attr);
	pthread_condattr_destroy(&attr);
	s_gate_cond_ready = 1;
}

static int gate_wait(int timeout_ms)
{
	struct timespec wake;

	if (timeout_ms < 0)
		timeout_ms = 0;
	clock_gettime(CLOCK_MONOTONIC, &wake);
	wake.tv_sec += timeout_ms / 1000;
	wake.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
	if (wake.tv_nsec >= 1000000000L) {
		wake.tv_sec += 1;
		wake.tv_nsec -= 1000000000L;
	}
	while (s_gate_users > 0) {
		int wr = pthread_cond_timedwait(&s_gate_cond, &s_gate_lock, &wake);

		if (wr == ETIMEDOUT)
			return -1;
	}
	return 0;
}

int net_storage_gate(net_enum_storage_gate_op_t op, int timeout_ms)
{
	int rc = 0;

	pthread_mutex_lock(&s_gate_lock);
	gate_init_cond();
	switch (op) {
	case NET_STORAGE_GATE_CLAIM:
		if (s_gate_state == NET_STORAGE_GATE_FORMAT)
			rc = -1;
		else
			s_gate_users++;
		break;
	case NET_STORAGE_GATE_RELEASE:
		if (s_gate_users > 0)
			s_gate_users--;
		pthread_cond_broadcast(&s_gate_cond);
		break;
	case NET_STORAGE_GATE_BEGIN:
		s_gate_state = NET_STORAGE_GATE_FORMAT;
		break;
	case NET_STORAGE_GATE_END:
		s_gate_state = NET_STORAGE_GATE_IDLE;
		break;
	case NET_STORAGE_GATE_WAIT:
		rc = gate_wait(timeout_ms);
		break;
	case NET_STORAGE_GATE_GET:
		rc = (int)s_gate_state;
		break;
	default:
		rc = -1;
		break;
	}
	pthread_mutex_unlock(&s_gate_lock);
	return rc;
}

int net_record_dir_ready(void)
{
	if (g_config.storage.attr == NET_STORAGE_ATTR_READONLY)
		return 0;
	if (net_storage_gate(NET_STORAGE_GATE_GET, 0) == NET_STORAGE_GATE_FORMAT)
		return 0;
	return access(NET_ALARM_RECORD_READY_FLAG, F_OK) == 0;
}

void net_alarm_schedule_set_default(alarm_schedule_t *schedule)
{
	int i;

	if (!schedule)
		return;

	memset(schedule, 0, sizeof(*schedule));
	schedule->day_count = NET_WEEKDAY_COUNT;
	for (i = 0; i < schedule->day_count; ++i) {
		schedule->days[i].weekday =
			(net_enum_weekday_t)(NET_WEEKDAY_MONDAY + i);
		schedule->days[i].period_count = 0;
	}
}

int net_alarm_region_usable(const alarm_region_t *region)
{
	return region && region->point_count >= 3 &&
	       region->point_count <= NET_MAX_MARKER_POINTS;
}

int net_alarm_region_count_usable(const alarm_region_t *regions, int count)
{
	int i;
	int n = 0;

	if (!regions || count <= 0)
		return 0;
	if (count > NET_MAX_ALARM_REGIONS)
		count = NET_MAX_ALARM_REGIONS;
	for (i = 0; i < count; ++i) {
		if (net_alarm_region_usable(&regions[i]))
			n++;
	}
	return n;
}

int net_point_in_polygon(int x, int y, const net_point_t *points, int count)
{
	int inside = 0;
	int i;
	int j;

	if (!points || count < 3)
		return 0;
	for (i = 0, j = count - 1; i < count; j = i++) {
		int xi = (int)points[i].x;
		int yi = (int)points[i].y;
		int xj = (int)points[j].x;
		int yj = (int)points[j].y;
		long dy = (long)yj - (long)yi;

		if (((yi > y) != (yj > y)) && dy != 0 &&
		    ((double)x < (double)(xj - xi) * (double)(y - yi) /
					 (double)dy +
				 (double)xi))
			inside = !inside;
	}
	return inside;
}

int net_point_in_regions(int x, int y, const alarm_region_t *regions, int count)
{
	int i;

	if (!regions || count <= 0)
		return 0;
	if (count > NET_MAX_ALARM_REGIONS)
		count = NET_MAX_ALARM_REGIONS;
	for (i = 0; i < count; ++i) {
		if (net_alarm_region_usable(&regions[i]) &&
		    net_point_in_polygon(x, y, regions[i].points,
					 regions[i].point_count))
			return 1;
	}
	return 0;
}

