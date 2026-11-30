#include "alarm_monitor.h"
#include "alarm_region_sample.h"
#include "temp_detect_history.h"
#include "intrusion_motion.h"
#include "photo_album.h"
#include "thermal/thermal_data_provider.h"

#include "libs/log/log.h"
#include "libs/time/time_util.h"
#include "main_process/main_process.h"
#include "net_common/net_common.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static pthread_t s_thread;
static volatile int s_running;
static pthread_mutex_t s_wait_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_wait_cond;
static int s_wait_inited;

static int s_intrusion_have_mono;
static uint64_t s_last_intrusion_mono_us;
static int s_high_temp_have_mono;
static uint64_t s_last_high_temp_mono_us;
static int s_live_motion = -1;
static float s_live_region_max;

static temp_detect_history_t s_temp_detect_history;
static temp_detect_minute_t s_temp_detect_minute;

static void reset_temp_detect_round(void)
{
	temp_detect_minute_reset(&s_temp_detect_minute);
	temp_detect_history_reset(&s_temp_detect_history);
	photo_album_reset();
}

/* Elapsed time only. Wall-clock steps must not shorten or extend this. */
static int cooldown_ready_at(int have_last, uint64_t last_mono_us,
			     int no_repeat_minutes, uint64_t now_mono_us)
{
	uint64_t span_us;

	if (no_repeat_minutes <= 0)
		return 1;
	if (!have_last)
		return 1;
	if (now_mono_us < last_mono_us)
		return 0;
	span_us = (uint64_t)no_repeat_minutes * 60ULL * 1000000ULL;
	return (now_mono_us - last_mono_us) >= span_us;
}

static int alarm_wait_init(void)
{
	pthread_condattr_t attr;
	int rc;

	if (s_wait_inited)
		return 0;
	if (pthread_condattr_init(&attr) != 0)
		return -1;
	rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	if (rc == 0)
		rc = pthread_cond_init(&s_wait_cond, &attr);
	pthread_condattr_destroy(&attr);
	if (rc != 0)
		return -1;
	s_wait_inited = 1;
	return 0;
}

static void alarm_wait_uninit(void)
{
	if (!s_wait_inited)
		return;
	pthread_cond_destroy(&s_wait_cond);
	s_wait_inited = 0;
}

static int alarm_type_in_schedule(int type)
{
	const alarm_schedule_t *schedule;
	time_t now;
	struct tm local_tm;
	int index;
	net_enum_weekday_t weekday;
	int now_seconds;
	int i;

	if (!net_alarm_type_valid(type))
		return 0;
	index = net_alarm_type_index(type);
	/* Live copy refreshed by config_set_alarm_schedule via g_config. */
	schedule = &g_config.alarm_schedules[index];
	now = time_now_sec();
	if (!localtime_r(&now, &local_tm))
		return 0;

	weekday = net_weekday_from_tm_wday(local_tm.tm_wday);
	if (!net_weekday_valid(weekday))
		return 0;
	now_seconds = time_seconds_since_midnight(&local_tm);
	if (now_seconds < 0)
		return 0;

	for (i = 0; i < schedule->day_count && i < NET_WEEKDAY_COUNT; ++i) {
		const alarm_day_t *day = &schedule->days[i];
		int p;

		if (day->weekday != weekday)
			continue;
		for (p = 0; p < day->period_count &&
			    p < NET_ALARM_SCHEDULE_MAX_PERIODS;
		     ++p) {
			if (now_seconds >= day->periods[p].start_sec &&
			    now_seconds <= day->periods[p].end_sec)
				return 1;
		}
		return 0;
	}
	return 0;
}

static void copy_temp_detect_medians(alarm_event_t *event,
				     const temp_detect_history_t *history)
{
	int i;
	int n = history ? history->count : 0;

	if (n > ALARM_SAMPLE_QUEUE_MAX)
		n = ALARM_SAMPLE_QUEUE_MAX;
	for (i = 0; i < n; ++i) {
		event->data_samples[i].timestamp_us =
			history->samples[i].timestamp_us;
		event->data_samples[i].temp_max = history->samples[i].temperature;
	}
	event->sample_count = n;
}

static int publish_event(alarm_event_t *event)
{
	if (!event)
		return -1;
	/* Temp detect already carries its 10 minute medians. */
	if (event->type != NET_ALARM_TEMP_DETECT)
		event->sample_count = alarm_sample_queue_copy(
			event->data_samples, ALARM_SAMPLE_QUEUE_MAX);
	return main_process_submit_alarm_event(event);
}

static void push_live_sample(uint64_t tick_wall_us)
{
	alarm_sample_t sample;
	thermal_snapshot_t shot = { 0 };

	memset(&sample, 0, sizeof(sample));
	sample.timestamp_us = tick_wall_us;
	sample.temp_max = nanf("");
	sample.temp_min = nanf("");
	sample.motion_level = s_live_motion;
	sample.temp_max = s_live_region_max;
	/* Keep only this JPEG when its motion score is the strongest so far. */
	if (s_live_motion >= 0 &&
	    thermal_provider_capture_jpeg(&shot) == 0) {
		alarm_best_frame_offer(s_live_motion, sample.timestamp_us,
				       shot.data, shot.size);
		thermal_provider_release_snapshot(&shot);
	}
	alarm_sample_queue_push(&sample);
}

/* One read per second, shared by the series and the high-temp check. */
static void sample_high_temp(void)
{
	const high_temp_alarm_t *cfg = &g_config.high_temp_alarm;
	float temp = 0;

	s_live_region_max = nanf("");
	if (net_alarm_region_count_usable(cfg->region, cfg->region_count) <= 0)
		return;
	if (alarm_region_max_temp(cfg->region, cfg->region_count, &temp) == 0)
		s_live_region_max = temp;
}

/* --- Alarm check routines --- */

static uint64_t intrusion_hold_us(const intrusion_alarm_t *cfg)
{
	uint64_t hold_us = 0;
	uint64_t cool_us = 0;

	if (cfg->record_duration_sec > 0)
		hold_us = (uint64_t)cfg->record_duration_sec * 1000000ULL;
	if (cfg->no_repeat_minutes > 0)
		cool_us = (uint64_t)cfg->no_repeat_minutes * 60ULL * 1000000ULL;
	return cool_us > hold_us ? cool_us : hold_us;
}

static void sample_intrusion_motion(uint64_t tick_mono_us)
{
	const intrusion_alarm_t *cfg = &g_config.intrusion_alarm;
	int motion = 0;
	int sampled;

	if (!alarm_type_in_schedule(NET_ALARM_INTRUSION) || !cfg->enabled ||
	    net_alarm_region_count_usable(cfg->region, cfg->region_count) <=
		    0) {
		intrusion_motion_reset();
		s_live_motion = -1;
	} else if (!intrusion_motion_is_holding() &&
		   !cooldown_ready_at(s_intrusion_have_mono,
				      s_last_intrusion_mono_us,
				      cfg->no_repeat_minutes, tick_mono_us)) {
		/* Previous hold ended before cooldown (e.g. reset or lengthened
		 * no_repeat_minutes); start the new series only after cooldown. */
		intrusion_motion_reset();
		s_live_motion = -1;
	} else {
		sampled = intrusion_motion_sample_at(&motion, cfg->region,
						     cfg->region_count,
						     tick_mono_us);
		s_live_motion = sampled == INTRUSION_MOTION_READY ? motion : -1;
	}
	/* Scores against the background this call just discarded are stale.
	 * This second is not kept. The next second starts the new background. */
	if (intrusion_motion_take_series_reset()) {
		alarm_sample_queue_clear_motion();
		alarm_best_frame_clear_unarmed();
	}
}

static void check_intrusion(uint64_t tick_mono_us, uint64_t tick_wall_us)
{
	const intrusion_alarm_t *cfg = &g_config.intrusion_alarm;
	alarm_event_t event;
	int threshold;

	/* Never trigger a new round while scoring against a previous round's
	 * held background. */
	if (!cfg->enabled || s_live_motion < 0 ||
	    intrusion_motion_is_holding() ||
	    net_alarm_region_count_usable(cfg->region, cfg->region_count) <= 0)
		return;

	/* HIGH / MID / LOW are motion_level 30 / 50 / 70, i.e. 250 / 1000 / 3000 px. */
	switch (cfg->sensitivity) {
	case NET_ALARM_SENSITIVITY_LOW:
		threshold = 70;
		break;
	case NET_ALARM_SENSITIVITY_HIGH:
		threshold = 30;
		break;
	default:
		threshold = 50;
		break;
	}

	if (s_live_motion < threshold)
		return;
	if (!cooldown_ready_at(s_intrusion_have_mono, s_last_intrusion_mono_us,
			       cfg->no_repeat_minutes, tick_mono_us))
		return;

	memset(&event, 0, sizeof(event));
	event.type = NET_ALARM_INTRUSION;
	event.timestamp_us = tick_wall_us;
	event.motion_level = s_live_motion;
	event.record_duration_sec = cfg->record_duration_sec;
	snprintf(event.message, sizeof(event.message), "intrusion alarm");
	{
		uint16_t *bg = NULL;
		size_t bg_count = 0;
		int bg_w = 0;
		int bg_h = 0;
		uint64_t bg_mono;
		unsigned int cap_ms =
			(unsigned int)ALARM_RECORD_PRE_ROLL_SEC * 1000U;

		/* Lock first, then hand the worker that same raw frame.
		 * Require a valid locked background so an unanchored round
		 * never publishes stale series samples. */
		if (intrusion_motion_hold_background(
			    tick_mono_us + intrusion_hold_us(cfg)) != 0)
			return;
		bg_mono = intrusion_motion_background_mono_us();
		event.background_mono_us = bg_mono;
		event.pre_roll_ms = (int)cap_ms;
		if (bg_mono && tick_mono_us > bg_mono) {
			uint64_t age_ms =
				(tick_mono_us - bg_mono + 999ULL) / 1000ULL;

			if (age_ms > cap_ms)
				age_ms = cap_ms;
			event.pre_roll_ms = (int)age_ms;
		} else if (bg_mono) {
			event.pre_roll_ms = 0;
		}
		if (intrusion_motion_copy_background(&bg, &bg_count, &bg_w,
						     &bg_h) == 0)
			alarm_background_raw_put(bg, bg_count, bg_w, bg_h);
		if (publish_event(&event) != 0) {
			intrusion_motion_release_background();
			if (bg)
				alarm_background_raw_clear();
			return;
		}
		s_intrusion_have_mono = 1;
		s_last_intrusion_mono_us = tick_mono_us;
		LOGI("Intrusion alarm triggered (motion=%d)", s_live_motion);
	}
}

static void check_high_temp(uint64_t tick_mono_us, uint64_t tick_wall_us)
{
	const high_temp_alarm_t *cfg = &g_config.high_temp_alarm;
	alarm_event_t event;
	float temp = 0;

	if (!cfg->enabled)
		return;
	if (!isfinite(s_live_region_max))
		return;
	temp = s_live_region_max;
	if (temp < cfg->alarm_temp)
		return;
	if (!cooldown_ready_at(s_high_temp_have_mono, s_last_high_temp_mono_us,
			       cfg->no_repeat_minutes, tick_mono_us))
		return;

	memset(&event, 0, sizeof(event));
	event.type = NET_ALARM_HIGH_TEMP;
	event.timestamp_us = tick_wall_us;
	event.temperature = temp;
	event.threshold = cfg->alarm_temp;
	event.record_duration_sec = cfg->record_duration_sec;
	snprintf(event.message, sizeof(event.message), "high temperature alarm");
	if (publish_event(&event) == 0) {
		s_high_temp_have_mono = 1;
		s_last_high_temp_mono_us = tick_mono_us;
		LOGI("High temp alarm: %.1f >= %.1f", temp, cfg->alarm_temp);
	}
}

/*
 * Contract (Volga api.md): sensitivity 0/1/2 maps to slope thresholds
 * 0.10/0.05/0.02 °C/min; the alarm fires on |slope| reaching the threshold,
 * so both rising and falling temperature trigger.
 */
static float temp_detect_slope_threshold(int sensitivity)
{
	switch (sensitivity) {
	case NET_ALARM_SENSITIVITY_LOW:
		return 0.10f;
	case NET_ALARM_SENSITIVITY_HIGH:
		return 0.02f;
	default:
		return 0.05f;
	}
}

/* One photo per minute while detecting; the album keeps the latest 10. */
static void temp_detect_take_photo(void)
{
	static unsigned char *s_photo_buf;
	static size_t s_photo_cap;
	thermal_preview_frame_t preview = { 0 };
	size_t need;

	if (thermal_provider_copy_preview_bgr(&preview) != 0 ||
	    preview.width <= 0 || preview.height <= 0)
		return;
	need = (size_t)preview.width * (size_t)preview.height * 3U;
	if (s_photo_cap < need) {
		unsigned char *buf = realloc(s_photo_buf, need);

		if (!buf)
			return;
		s_photo_buf = buf;
		s_photo_cap = need;
	}
	preview.data = s_photo_buf;
	preview.capacity = s_photo_cap;
	if (thermal_provider_copy_preview_bgr(&preview) == 0)
		photo_album_add(preview.data, preview.width, preview.height);
}

/* Runs every second: one in-region max reading into the current minute. */
static void sample_temp_detect(void)
{
	static int s_was_enabled;
	float temp = 0;

	if (!g_config.temp_detect_alarm.enabled ||
	    net_alarm_region_count_usable(g_config.temp_detect_alarm.region,
					  g_config.temp_detect_alarm.region_count) <=
		    0) {
		if (s_was_enabled) {
			reset_temp_detect_round();
			s_was_enabled = 0;
		}
		return;
	}
	s_was_enabled = 1;
	if (alarm_region_max_temp(g_config.temp_detect_alarm.region,
				  g_config.temp_detect_alarm.region_count,
				  &temp) == 0)
		temp_detect_minute_add(&s_temp_detect_minute, temp);
}

static void check_temp_detect(void)
{
	const temp_detect_alarm_t *cfg = &g_config.temp_detect_alarm;
	alarm_event_t event;
	float temp = 0;
	float baseline = 0;
	float slope = 0;
	float threshold;
	int readings;

	if (!cfg->enabled)
		return;
	if (net_alarm_region_count_usable(cfg->region, cfg->region_count) <= 0)
		return;
	readings = s_temp_detect_minute.count;
	if (temp_detect_minute_median(&s_temp_detect_minute, &temp) != 0) {
		temp_detect_minute_reset(&s_temp_detect_minute);
		LOGW("Temp detect minute skipped: %d valid readings (< %d)",
		     readings, TEMP_DETECT_MINUTE_MIN_VALID);
		return;
	}
	temp_detect_minute_reset(&s_temp_detect_minute);

	temp_detect_take_photo();
	temp_detect_history_add(&s_temp_detect_history, temp, time_now_us(),
				time_mono_us());

	if (s_temp_detect_history.count < TEMP_DETECT_HISTORY_CAPACITY)
		return;

	/*
	 * One round (10 minutes) complete: seal the photo round before
	 * evaluation so the linkage worker composites exactly these photos,
	 * then reset the sample window — the next minute starts a fresh round.
	 */
	photo_album_finish_round();
	if (temp_detect_history_trend(&s_temp_detect_history, &baseline, &slope) == 0) {
		threshold = temp_detect_slope_threshold(cfg->sensitivity);
		if (fabsf(slope) >= threshold) {
			memset(&event, 0, sizeof(event));
			event.type = NET_ALARM_TEMP_DETECT;
			event.timestamp_us = time_now_us();
			event.temperature = temp;
			event.baseline = baseline;
			event.slope = slope;
			snprintf(event.message, sizeof(event.message),
				 "temperature detect alarm");
			copy_temp_detect_medians(&event, &s_temp_detect_history);
			if (publish_event(&event) == 0)
				LOGI("Temp detect alarm: temp=%.2f (%d readings) baseline=%.2f slope=%.4f (|slope| >= %.2f)",
				     temp, readings, baseline, slope,
				     threshold);
		} else {
			LOGI("Temp detect round done: temp=%.2f (%d readings) baseline=%.2f slope=%.4f (below %.2f)",
			     temp, readings, baseline, slope, threshold);
		}
	}
	temp_detect_history_reset(&s_temp_detect_history);
}

static void *alarm_thread(void *arg)
{
	int temp_detect_counter = 0;
	int temp_detect_armed = 0;
	struct timespec next;

	(void)arg;
	LOGI("Alarm monitor thread started");
	if (clock_gettime(CLOCK_MONOTONIC, &next) != 0)
		memset(&next, 0, sizeof(next));

	while (s_running) {
		uint64_t tick_mono_us = time_mono_us();
		uint64_t tick_wall_us = time_now_us();

		sample_intrusion_motion(tick_mono_us);
		sample_high_temp();
		push_live_sample(tick_wall_us);

		if (alarm_type_in_schedule(NET_ALARM_INTRUSION))
			check_intrusion(tick_mono_us, tick_wall_us);

		if (alarm_type_in_schedule(NET_ALARM_HIGH_TEMP))
			check_high_temp(tick_mono_us, tick_wall_us);

		if (alarm_type_in_schedule(NET_ALARM_TEMP_DETECT)) {
			temp_detect_armed = 1;
			sample_temp_detect();
			/*
			 * Temp detect reads every second and evaluates the minute
			 * median once per minute (60 iterations x 1s sleep).
			 */
			temp_detect_counter++;
			if (temp_detect_counter >= 60) {
				check_temp_detect();
				temp_detect_counter = 0;
			}
		} else if (temp_detect_armed) {
			reset_temp_detect_round();
			temp_detect_counter = 0;
			temp_detect_armed = 0;
		}

		/* Next tick is one second after the previous tick, so the
		 * sample work stays inside the second. A late pass finds the
		 * deadline already passed and continues. */
		next.tv_sec += 1;
		pthread_mutex_lock(&s_wait_lock);
		if (s_running)
			pthread_cond_timedwait(&s_wait_cond, &s_wait_lock, &next);
		pthread_mutex_unlock(&s_wait_lock);
	}

	LOGI("Alarm monitor thread stopped");
	return NULL;
}

int alarm_monitor_start(void)
{
	if (s_running)
		return 0;
	if (alarm_wait_init() != 0) {
		LOGE("Alarm monitor: CLOCK_MONOTONIC wait unavailable");
		return -1;
	}

	s_running = 1;
	s_intrusion_have_mono = 0;
	s_last_intrusion_mono_us = 0;
	s_high_temp_have_mono = 0;
	s_last_high_temp_mono_us = 0;
	s_live_motion = -1;
	intrusion_motion_reset();
	(void)intrusion_motion_take_series_reset();
	alarm_sample_queue_clear_motion();
	alarm_best_frame_clear_unarmed();
	temp_detect_minute_reset(&s_temp_detect_minute);
	temp_detect_history_reset(&s_temp_detect_history);
	photo_album_reset();

	if (pthread_create(&s_thread, NULL, alarm_thread, NULL) != 0) {
		LOGE("Failed to create alarm monitor thread");
		s_running = 0;
		alarm_wait_uninit();
		return -1;
	}
	LOGI("Alarm monitor started");
	return 0;
}

void alarm_monitor_stop(void)
{
	if (!s_running)
		return;
	pthread_mutex_lock(&s_wait_lock);
	s_running = 0;
	pthread_cond_signal(&s_wait_cond);
	pthread_mutex_unlock(&s_wait_lock);
	pthread_join(s_thread, NULL);
	alarm_wait_uninit();
	LOGI("Alarm monitor stopped");
}
