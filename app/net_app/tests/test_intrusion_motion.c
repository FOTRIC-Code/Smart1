#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alarm/alarm_monitor.h"
#include "alarm/intrusion_motion.h"
#include "alarm/alarm_region_sample.h"
#include "alarm/photo_album.h"
#include "alarm/temp_detect_history.h"
#include "libs/log/log.h"
#include "libs/time/time_util.h"
#include "main_process/main_process.h"
#include "net_common/net_common.h"
#include "thermal/thermal_data_provider.h"
#include "video_process/image_convert.h"

#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_SENSOR_W 384
#define MAX_SENSOR_H 288
#define MAX_SENSOR_PIXELS (MAX_SENSOR_W * MAX_SENSOR_H)

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static pthread_mutex_t g_mock_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_sensor_w = 320;
static int g_sensor_h = 240;
static uint16_t g_mock_frame[MAX_SENSOR_PIXELS];
static int g_mock_has_frame;
static unsigned int g_mock_frame_no;
static volatile unsigned int g_mock_raw_reads;

static pthread_mutex_t g_event_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_submitted_intrusion_count;
static alarm_event_t g_last_intrusion_event;

/* Tests 01–09 step this clock. Test 10 uses the real monotonic clock. */
static int g_fake_mono = 1;
static uint64_t g_fake_mono_us;
static uint64_t g_jpeg_capture_delay_us;
static int g_jpeg_capture_enable;

uint64_t __real_time_mono_us(void);

uint64_t __wrap_time_mono_us(void)
{
	if (!g_fake_mono)
		return __real_time_mono_us();
	return g_fake_mono_us;
}

static void advance_second(void)
{
	g_fake_mono_us += 1000000ULL;
}

void log_init(void)
{
}

void log_write(log_level_t level, const char *file, const char *func, int line,
	       const char *fmt, ...)
{
	(void)level;
	(void)file;
	(void)func;
	(void)line;
	(void)fmt;
}

int main_process_submit_alarm_event(const alarm_event_t *event)
{
	if (!event)
		return -1;
	pthread_mutex_lock(&g_event_mu);
	if (event->type == NET_ALARM_INTRUSION) {
		g_submitted_intrusion_count++;
		g_last_intrusion_event = *event;
	}
	pthread_mutex_unlock(&g_event_mu);
	return 0;
}

int thermal_copy_latest_raw(uint16_t *pixels, size_t capacity, size_t *count,
			    int *width, int *height, unsigned int *frame_no)
{
	size_t need;

	if (!count)
		return -1;
	pthread_mutex_lock(&g_mock_mu);
	if (!g_mock_has_frame) {
		*count = 0;
		pthread_mutex_unlock(&g_mock_mu);
		return -1;
	}
	need = (size_t)g_sensor_w * (size_t)g_sensor_h;
	*count = need;
	if (width)
		*width = g_sensor_w;
	if (height)
		*height = g_sensor_h;
	if (frame_no)
		*frame_no = g_mock_frame_no;
	if (!pixels || capacity < need) {
		pthread_mutex_unlock(&g_mock_mu);
		return -1;
	}
	memcpy(pixels, g_mock_frame, need * sizeof(uint16_t));
	g_mock_raw_reads++;
	pthread_mutex_unlock(&g_mock_mu);
	return 0;
}

int thermal_ad_to_celsius(uint16_t ad, float *temp)
{
	if (!temp)
		return -1;
	*temp = 22.0f + ((float)((int)ad - 8000) / 30.0f);
	return 0;
}

int thermal_provider_copy_preview_bgr(thermal_preview_frame_t *frame)
{
	if (frame)
		frame->err = THERMAL_PREVIEW_ERR_NO_RAW;
	return -1;
}

int thermal_provider_capture_jpeg(thermal_snapshot_t *snapshot)
{
	unsigned char *buf;

	if (!g_jpeg_capture_enable || !snapshot)
		return -1;
	if (g_fake_mono && g_jpeg_capture_delay_us > 0)
		g_fake_mono_us += g_jpeg_capture_delay_us;
	buf = malloc(4);
	if (!buf)
		return -1;
	buf[0] = 0xff;
	buf[1] = 0xd8;
	buf[2] = 0xff;
	buf[3] = 0xd9;
	snapshot->data = buf;
	snapshot->size = 4;
	return 0;
}

void thermal_provider_release_snapshot(thermal_snapshot_t *snapshot)
{
	if (snapshot) {
		free(snapshot->data);
		snapshot->data = NULL;
		snapshot->size = 0;
	}
}

int image_align16(int value)
{
	return value <= 0 ? 16 : ((value + 15) & ~15);
}

int image_map_coord(int src, int src_span, int dst_span)
{
	if (src_span <= 0 || dst_span <= 0)
		return 0;
	if (src < 0)
		src = 0;
	if (src >= src_span)
		src = src_span - 1;
	return (src * dst_span + src_span / 2) / src_span;
}

void image_untransform_point(int dst_x, int dst_y, int width, int height,
			     int flip_mode, int rotation, int *out_x,
			     int *out_y, int *out_w, int *out_h)
{
	int flip_h = (flip_mode == 2 || flip_mode == 3);
	int flip_v = (flip_mode == 1 || flip_mode == 3);
	int dw = (rotation == 90 || rotation == 270) ? height : width;
	int dh = (rotation == 90 || rotation == 270) ? width : height;
	int dst_cx = dst_x < 0 ? 0 : (dst_x >= dw ? dw - 1 : dst_x);
	int dst_cy = dst_y < 0 ? 0 : (dst_y >= dh ? dh - 1 : dst_y);
	int ux, uy, sx, sy;

	switch (rotation) {
	case 90:
		ux = dst_cy;
		uy = height - 1 - dst_cx;
		break;
	case 180:
		ux = width - 1 - dst_cx;
		uy = height - 1 - dst_cy;
		break;
	case 270:
		ux = width - 1 - dst_cy;
		uy = dst_cx;
		break;
	default:
		ux = dst_cx;
		uy = dst_cy;
		break;
	}
	sx = flip_h ? width - 1 - ux : ux;
	sy = flip_v ? height - 1 - uy : uy;
	if (out_x)
		*out_x = sx;
	if (out_y)
		*out_y = sy;
	if (out_w)
		*out_w = dw;
	if (out_h)
		*out_h = dh;
}

static alarm_region_t make_rect_region(uint16_t x0, uint16_t y0,
				       uint16_t x1, uint16_t y1)
{
	alarm_region_t r;

	memset(&r, 0, sizeof(r));
	r.id = 1;
	r.point_count = 4;
	r.points[0].x = x0;
	r.points[0].y = y0;
	r.points[1].x = x1;
	r.points[1].y = y0;
	r.points[2].x = x1;
	r.points[2].y = y1;
	r.points[3].x = x0;
	r.points[3].y = y1;
	return r;
}

static double rand_norm(unsigned int *seed)
{
	double u1, u2;

	*seed = *seed * 1664525U + 1013904223U;
	u1 = ((*seed >> 8) & 0xFFFFU) / 65536.0;
	*seed = *seed * 1664525U + 1013904223U;
	u2 = ((*seed >> 8) & 0xFFFFU) / 65536.0;
	if (u1 < 1e-6)
		u1 = 1e-6;
	return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

static void render_scene(uint16_t bg_ad, double ad_per_c,
			 double hfov_deg, double vfov_deg,
			 int has_human, double dist_m, double cx_m,
			 double dt_cloth_c, double dt_skin_c,
			 unsigned int *seed)
{
	static double temp_map[MAX_SENSOR_H][MAX_SENSOR_W];
	static const double psf[3][3] = {
		{ 0.05, 0.10, 0.05 },
		{ 0.10, 0.40, 0.10 },
		{ 0.05, 0.10, 0.05 },
	};
	int w, h, y, x;
	double scene_w, scene_h, m_per_px_x, m_per_px_y;

	pthread_mutex_lock(&g_mock_mu);
	w = g_sensor_w;
	h = g_sensor_h;
	scene_w = 2.0 * dist_m * tan((hfov_deg * M_PI / 180.0) * 0.5);
	scene_h = 2.0 * dist_m * tan((vfov_deg * M_PI / 180.0) * 0.5);
	m_per_px_x = scene_w / w;
	m_per_px_y = scene_h / h;

	for (y = 0; y < h; ++y) {
		for (x = 0; x < w; ++x) {
			double sum_dt = 0.0;
			int sy, sx;

			if (!has_human) {
				temp_map[y][x] = 0.0;
				continue;
			}
			for (sy = 0; sy < 4; ++sy) {
				for (sx = 0; sx < 4; ++sx) {
					double px_m = ((x + (sx + 0.5) / 4.0) -
						       w * 0.5) *
							      m_per_px_x -
						      cx_m;
					double py_m = (h * 0.5 -
						       (y + (sy + 0.5) / 4.0)) *
							      m_per_px_y +
						      0.875;
					double hx = px_m / 0.10;
					double hy = (py_m - 1.625) / 0.125;
					double dt = 0.0;

					if (hx * hx + hy * hy <= 1.0)
						dt = dt_skin_c;
					else if (py_m >= 0.80 && py_m <= 1.50 &&
						 fabs(px_m) <= 0.21)
						dt = dt_cloth_c;
					else if (py_m >= 0.85 && py_m <= 1.45 &&
						 fabs(px_m) > 0.21 &&
						 fabs(px_m) <= 0.30)
						dt = (py_m < 0.95) ?
							     dt_skin_c * 0.8 :
							     dt_cloth_c * 0.9;
					else if (py_m >= 0.0 && py_m < 0.80 &&
						 (fabs(px_m - 0.11) <= 0.08 ||
						  fabs(px_m + 0.11) <= 0.08))
						dt = dt_cloth_c * 0.85;
					sum_dt += dt;
				}
			}
			temp_map[y][x] = sum_dt / 16.0;
		}
	}

	for (y = 0; y < h; ++y) {
		for (x = 0; x < w; ++x) {
			double blurred = 0.0;
			int ky, kx;
			int val;

			for (ky = -1; ky <= 1; ++ky) {
				int ny = y + ky < 0 ? 0 :
					 (y + ky >= h ? h - 1 : y + ky);
				for (kx = -1; kx <= 1; ++kx) {
					int nx = x + kx < 0 ? 0 :
						 (x + kx >= w ? w - 1 : x + kx);
					blurred += temp_map[ny][nx] *
						   psf[ky + 1][kx + 1];
				}
			}
			val = (int)llround((double)bg_ad + blurred * ad_per_c +
					   rand_norm(seed) * (0.04 * ad_per_c));
			if (val < 0)
				val = 0;
			if (val > 65535)
				val = 65535;
			g_mock_frame[y * w + x] = (uint16_t)val;
		}
	}
	g_mock_has_frame = 1;
	g_mock_frame_no++;
	pthread_mutex_unlock(&g_mock_mu);
}

/* Store one unchanged frame per second for the 10 s background window.
 * The clock ends one pre-roll later than the first stored frame. */
static void seed_history(const alarm_region_t *roi)
{
	int i;
	int motion = -1;

	for (i = 0; i < ALARM_RECORD_PRE_ROLL_SEC; ++i) {
		pthread_mutex_lock(&g_mock_mu);
		g_mock_frame_no++;
		g_mock_has_frame = 1;
		pthread_mutex_unlock(&g_mock_mu);
		assert(intrusion_motion_sample(&motion, roi, 1) ==
		       INTRUSION_MOTION_READY);
		assert(motion == 0);
		advance_second();
	}
}

static void test_best_frame_slot(void)
{
	const unsigned char weak[] = { 1, 2, 3 };
	const unsigned char same[] = { 4, 4, 4 };
	const unsigned char strong[] = { 9, 8, 7, 6 };
	unsigned char *jpeg = NULL;
	size_t len = 0;
	int motion = -1;

	printf("[TEST 00] One strongest intrusion JPEG...\n");
	alarm_best_frame_offer(40, 1000000ULL, weak, sizeof(weak));
	alarm_best_frame_offer(40, 2000000ULL, same, sizeof(same));
	alarm_best_frame_offer(30, 3000000ULL, same, sizeof(same));
	alarm_best_frame_offer(90, 4000000ULL, strong, sizeof(strong));
	assert(alarm_best_frame_take(&jpeg, &len, &motion) == 0);
	assert(motion == 90);
	assert(len == sizeof(strong));
	assert(memcmp(jpeg, strong, len) == 0);
	free(jpeg);
	assert(alarm_best_frame_take(&jpeg, &len, &motion) != 0);

	/* 2186: the trigger frame is 30, then 93, then 80. The clip keeps 93. */
	alarm_best_frame_offer(100, 1000ULL, strong, sizeof(strong));
	alarm_best_frame_arm(10000000ULL, 30000000ULL);
	alarm_best_frame_offer(30, 10000000ULL, weak, sizeof(weak));
	alarm_best_frame_offer(93, 12000000ULL, strong, sizeof(strong));
	alarm_best_frame_offer(80, 16000000ULL, same, sizeof(same));
	alarm_best_frame_offer(99, 31000000ULL, same, sizeof(same));
	assert(alarm_best_frame_take(&jpeg, &len, &motion) == 0);
	assert(motion == 93);
	assert(len == sizeof(strong));
	free(jpeg);
	printf("  -> weaker and equal frames are dropped, take clears the slot\n");
}

int main(void)
{
	unsigned int seed = 20261112U;
	alarm_region_t full_roi = make_rect_region(0, 0, 319, 239);
	int motion = -1;
	int rc, i;

	setvbuf(stdout, NULL, _IONBF, 0);
	test_best_frame_slot();
	net_common_set_runtime_defaults();
	g_config.intrusion_alarm.sensitivity = NET_ALARM_SENSITIVITY_MID;
	g_config.image.flip_mode = NET_IMAGE_FLIP_NONE;
	g_config.image.rotation = 0;

	printf("[TEST 01] Baseline anchoring & unchanged frame_no...\n");
	intrusion_motion_reset();
	render_scene(8000, 30.0, 60.0, 45.0, 0, 5.0, 0.0, 0.0, 0.0, &seed);
	assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
	       INTRUSION_MOTION_READY);
	assert(motion == 0);
	assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
	       INTRUSION_MOTION_BASELINE);
	seed_history(&full_roi);
	pthread_mutex_lock(&g_mock_mu);
	g_mock_frame_no++;
	pthread_mutex_unlock(&g_mock_mu);
	assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
	       INTRUSION_MOTION_READY);
	assert(motion == 0);

	printf("[TEST 02] 5m lateral walk (60x45 lens, full-frame ROI)...\n");
	intrusion_motion_reset();
	render_scene(8000, 30.0, 60.0, 45.0, 0, 5.0, 0.0, 0.0, 0.0, &seed);
	seed_history(&full_roi);
	render_scene(8000, 30.0, 60.0, 45.0, 1, 5.0, -0.5, 3.0, 10.0, &seed);
	rc = intrusion_motion_sample(&motion, &full_roi, 1);
	assert(rc == INTRUSION_MOTION_READY);
	printf("  -> 5m lateral motion_level = %d\n", motion);
	assert(motion >= 50);

	printf("[TEST 03] 5m radial walk directly toward camera (6.5m -> 4.5m)...\n");
	intrusion_motion_reset();
	render_scene(8000, 30.0, 60.0, 45.0, 0, 6.5, 0.0, 0.0, 0.0, &seed);
	seed_history(&full_roi);
	{
		double dists[4] = { 6.5, 5.8, 5.2, 4.6 };

		for (i = 0; i < 4; ++i) {
			if (i > 0)
				advance_second();
			render_scene(8000, 30.0, 60.0, 45.0, 1, dists[i], 0.0,
				     3.0, 10.0, &seed);
			rc = intrusion_motion_sample(&motion, &full_roi, 1);
			assert(rc == INTRUSION_MOTION_READY);
			printf("  -> radial %.1fm motion_level = %d\n",
			       dists[i], motion);
			assert(motion >= 45);
		}
	}

	printf("[TEST 04] 5m winter coat + low-gain range (15 AD/C, dT=1.2C)...\n");
	intrusion_motion_reset();
	render_scene(8000, 15.0, 60.0, 45.0, 0, 5.0, 0.0, 0.0, 0.0, &seed);
	seed_history(&full_roi);
	render_scene(8000, 15.0, 60.0, 45.0, 1, 5.0, 0.0, 1.2, 8.0, &seed);
	rc = intrusion_motion_sample(&motion, &full_roi, 1);
	assert(rc == INTRUSION_MOTION_READY);
	printf("  -> 5m winter coat motion_level = %d\n", motion);
	assert(motion >= 45);

	printf("[TEST 05] Far-distance range sweep (15m, 18m, 24m, 40m)...\n");
	{
		double far_dists[4] = { 15.0, 18.0, 24.0, 40.0 };
		int scores[4] = { 0 };

		for (i = 0; i < 4; ++i) {
			intrusion_motion_reset();
			render_scene(8000, 30.0, 60.0, 45.0, 0, far_dists[i],
				     0.0, 0.0, 0.0, &seed);
			seed_history(&full_roi);
			render_scene(8000, 30.0, 60.0, 45.0, 1, far_dists[i],
				     0.4, 3.0, 10.0, &seed);
			rc = intrusion_motion_sample(&scores[i], &full_roi, 1);
			assert(rc == INTRUSION_MOTION_READY);
			printf("  -> dist %4.1fm: motion_level = %d\n",
			       far_dists[i], scores[i]);
		}
		/* 15 m clears the 250 px high-sensitivity line. 18 m stays under it.
		 * 24 m and 40 m are under the 175 px minimum blob. */
		assert(scores[0] >= 30);
		assert(scores[0] > scores[1]);
		assert(scores[1] < 30);
		assert(scores[1] > scores[2]);
		assert(scores[2] == 0);
		assert(scores[3] == 0);
	}

	printf("[TEST 06] FFC shutter NUC jump (+80 AD) & FPA drift (+18 AD) zero false alarm...\n");
	intrusion_motion_reset();
	render_scene(8000, 30.0, 60.0, 45.0, 0, 5.0, 0.0, 0.0, 0.0, &seed);
	seed_history(&full_roi);
	render_scene(8018, 30.0, 60.0, 45.0, 0, 5.0, 0.0, 0.0, 0.0, &seed);
	assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
	       INTRUSION_MOTION_READY);
	assert(motion == 0);
	advance_second();
	render_scene(8098, 30.0, 60.0, 45.0, 0, 5.0, 0.0, 0.0, 0.0, &seed);
	assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
	       INTRUSION_MOTION_BASELINE);

	printf("[TEST 07] Long far-to-near radial walk (24m -> 4.8m at 0.6 m/s + FFC shutter at 12m)...\n");
	{
		double d;
		uint16_t base = 8000;
		int score_15 = 0, score_8 = 0, score_5 = 0;

		intrusion_motion_reset();
		render_scene(base, 25.0, 60.0, 45.0, 0, 24.0, 0.0, 0.0, 0.0,
			     &seed);
		seed_history(&full_roi);

		/* 1 Hz sampling: 0.6 m/s means 0.6m closer per second */
		for (d = 24.0; d >= 4.5; d -= 0.6) {
			advance_second();
			if (fabs(d - 12.0) < 0.25) {
				base = 8085;
				render_scene(base, 25.0, 60.0, 45.0, 1, d, 0.0,
					     1.5, 6.0, &seed);
				(void)intrusion_motion_sample(&motion,
							      &full_roi, 1);
			}
			render_scene(base, 25.0, 60.0, 45.0, 1, d, 0.0, 1.5,
				     6.0, &seed);
			if (intrusion_motion_sample(&motion, &full_roi, 1) ==
			    INTRUSION_MOTION_READY) {
				if (fabs(d - 15.0) < 0.35)
					score_15 = motion;
				if (fabs(d - 8.4) < 0.35)
					score_8 = motion;
				if (fabs(d - 4.8) < 0.35)
					score_5 = motion;
			}
		}
		printf("  -> 1Hz radial walk scores: 15m=%d, 8.4m=%d, 4.8m=%d\n",
		       score_15, score_8, score_5);
		assert(score_5 > score_8 && score_8 > score_15);
		assert(score_5 >= 50);
	}

	printf("[TEST 08] Slow pipe, standing person, and a held alarm background...\n");
	{
		int max_pipe = 0, t, y, x;

		intrusion_motion_reset();
		for (t = 0; t < 30; ++t) {
			/* +1 AD/s is 10 AD across the 10-second background. */
			int pipe_dt = t;

			advance_second();

			for (y = 0; y < 240; ++y)
				for (x = 0; x < 320; ++x)
					g_mock_frame[y * 320 + x] =
						(uint16_t)(8000 +
							   ((x >= 20 && x < 45 &&
							     y >= 40 &&
							     y < 200) ?
								    pipe_dt :
								    0));
			g_mock_has_frame = 1;
			g_mock_frame_no++;
			if (intrusion_motion_sample(&motion, &full_roi, 1) ==
			    INTRUSION_MOTION_READY) {
				if (motion > max_pipe)
					max_pipe = motion;
			}
		}
		printf("  -> stationary warming pipe max_score = %d (must be 0)\n",
		       max_pipe);
		assert(max_pipe == 0);

		/* Without an alarm the score falls once that blob is itself 10 seconds old.
		 * Holding the pre-alarm frame keeps the score until the round ends. */
		intrusion_motion_reset();
		for (y = 0; y < 240; ++y)
			for (x = 0; x < 320; ++x)
				g_mock_frame[y * 320 + x] = 8000;
		g_mock_has_frame = 1;
		seed_history(&full_roi);
		for (t = 0; t < 5; ++t) {
			for (y = 0; y < 240; ++y)
				for (x = 0; x < 320; ++x)
					g_mock_frame[y * 320 + x] =
						(uint16_t)(8000 +
							   ((x >= 100 &&
							     x < 180 &&
							     y >= 60 &&
							     y < 180) ?
								    80 :
								    0));
			g_mock_frame_no++;
			assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
			       INTRUSION_MOTION_READY);
			assert(motion >= 70);
			advance_second();
		}
		for (t = 0; t < 6; ++t) {
			g_mock_frame_no++;
			assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
			       INTRUSION_MOTION_READY);
			advance_second();
		}
		assert(motion == 0);

		intrusion_motion_reset();
		for (y = 0; y < 240; ++y)
			for (x = 0; x < 320; ++x)
				g_mock_frame[y * 320 + x] = 8000;
		seed_history(&full_roi);
		for (y = 0; y < 240; ++y)
			for (x = 0; x < 320; ++x)
				g_mock_frame[y * 320 + x] =
					(uint16_t)(8000 +
						   ((x >= 100 && x < 180 &&
						     y >= 60 && y < 180) ?
							    80 :
							    0));
		g_mock_frame_no++;
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		assert(motion >= 70);
		assert(intrusion_motion_hold_background(g_fake_mono_us +
							15000000ULL) == 0);
		{
			uint16_t *bg = NULL;
			size_t bg_count = 0;
			int bg_w = 0;
			int bg_h = 0;

			assert(intrusion_motion_copy_background(
				       &bg, &bg_count, &bg_w, &bg_h) == 0);
			assert(bg_count == 320U * 240U);
			assert(bg[60 * 320 + 100] == 8000);
			free(bg);
			assert(intrusion_motion_background_mono_us() != 0);
			assert(intrusion_motion_background_mono_us() <=
			       g_fake_mono_us);
		}
		for (t = 0; t < 12; ++t) {
			advance_second();
			g_mock_frame_no++;
			assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
			       INTRUSION_MOTION_READY);
			assert(motion >= 70);
		}
		advance_second();
		advance_second();
		advance_second();
		g_mock_frame_no++;
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_BASELINE);
		assert(intrusion_motion_take_series_reset() == 1);
		assert(intrusion_motion_take_series_reset() == 0);
		assert(intrusion_motion_background_mono_us() == 0);
		/* The ending second is not the new background. The next second
		 * stores this same scene, so the second after that stays 0. */
		advance_second();
		g_mock_frame_no++;
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		assert(motion == 0);
		advance_second();
		g_mock_frame_no++;
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		assert(motion == 0);
		{
			alarm_sample_t sample;
			alarm_sample_t copied[8];
			int n;
			int k;

			memset(&sample, 0, sizeof(sample));
			sample.temp_max = 36.5f;
			sample.motion_level = 100;
			sample.timestamp_us = 1000;
			alarm_sample_queue_push(&sample);
			sample.temp_max = 37.0f;
			sample.motion_level = 80;
			sample.timestamp_us = 2000;
			alarm_sample_queue_push(&sample);
			alarm_sample_queue_clear_motion();
			n = alarm_sample_queue_copy(copied, 8);
			assert(n >= 2);
			for (k = n - 2; k < n; ++k)
				assert(copied[k].motion_level == -1);
			assert(copied[n - 2].temp_max == 36.5f);
			assert(copied[n - 1].temp_max == 37.0f);
		}
		printf("  -> hold ends at 0, next second stays 0, old motion cleared\n");
	}

	printf("[TEST 09] Small pest (4x4=16px), negative-contrast cold intruder & close 0.7m...\n");
	{
		int max_pest = 0, step, y, x;

		intrusion_motion_reset();
		for (i = 0; i < 320 * 240; ++i)
			g_mock_frame[i] = 8000;
		g_mock_frame_no++;
		(void)intrusion_motion_sample(&motion, &full_roi, 1);

		for (step = 0; step < 10; ++step) {
			int px0 = 30 + step * 15;

			advance_second();

			for (y = 0; y < 240; ++y)
				for (x = 0; x < 320; ++x)
					g_mock_frame[y * 320 + x] =
						(uint16_t)(8000 +
							   ((x >= px0 &&
							     x < px0 + 3 &&
							     y >= 100 &&
							     y < 103) ?
								    120 :
								    0));
			g_mock_frame_no++;
			if (intrusion_motion_sample(&motion, &full_roi, 1) ==
			    INTRUSION_MOTION_READY &&
			    motion > max_pest)
				max_pest = motion;
		}
		printf("  -> 3x3 pest max_score = %d (< 30)\n", max_pest);
		assert(max_pest < 30);

		/* Cold rain-jacket intruder (-180 AD colder than warm wall) */
		advance_second();
		for (y = 0; y < 240; ++y)
			for (x = 0; x < 320; ++x)
				g_mock_frame[y * 320 + x] =
					(uint16_t)(8000 +
						   ((x >= 140 && x < 170 &&
						     y >= 80 && y < 165) ?
							    -180 :
							    0));
		g_mock_frame_no++;
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		assert(motion >= 50);

		/* 0.7m close-range occlusion */
		advance_second();
		render_scene(8000, 30.0, 60.0, 45.0, 1, 0.7, 0.0, 4.0, 11.0,
			     &seed);
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		assert(motion >= 70);
	}

	printf("[TEST 11] Scattered streaks versus one solid mass...\n");
	{
		int y, x;

		intrusion_motion_reset();
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y)
			for (x = 0; x < 320; ++x)
				g_mock_frame[y * 320 + x] = 8000;
		g_mock_has_frame = 1;
		pthread_mutex_unlock(&g_mock_mu);
		seed_history(&full_roi);

		/* Eight 8x30 streaks, 8 px apart. Together they pass the 250 px
		 * high-sensitivity line. Each streak is its own blob and stays under it. */
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y) {
			for (x = 0; x < 320; ++x) {
				int lane = x / 16;
				int v = 8000;

				if (lane < 8 && (x % 16) < 8 && y >= 40 && y < 70)
					v += 80;
				g_mock_frame[y * 320 + x] = (uint16_t)v;
			}
		}
		g_mock_frame_no++;
		pthread_mutex_unlock(&g_mock_mu);
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		printf("  -> eight separate streaks motion_level = %d\n", motion);
		assert(motion < 30);

		advance_second();
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y) {
			for (x = 0; x < 320; ++x) {
				int v = 8000;

				if (x >= 100 && x < 160 && y >= 60 && y < 180)
					v += 80;
				g_mock_frame[y * 320 + x] = (uint16_t)v;
			}
		}
		g_mock_frame_no++;
		pthread_mutex_unlock(&g_mock_mu);
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		printf("  -> one 60x120 mass motion_level = %d\n", motion);
		assert(motion >= 50);
	}

	printf("[TEST 12] Combined anti-shake: global wind shift + sub-pixel / slight roll + person...\n");
	{
		static uint16_t saved[320 * 240];
		int shifts[5][2] = {
			{ 6, -4 }, { -5, 3 }, { 7, 2 }, { -3, -6 }, { 4, 5 },
		};
		int max_shake = 0;
		int y, x;

		intrusion_motion_reset();
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y) {
			for (x = 0; x < 320; ++x) {
				int v = 8000;

				/* Outdoor poles, horizon wall, and roofline forming a connected
				 * edge web (> 3000 edge pixels when shaken without stabilization). */
				if (y < 55)
					v = 7860; /* cold sky */
				if ((x >= 48 && x < 54) || (x >= 112 && x < 118) ||
				    (x >= 218 && x < 225) || (x >= 278 && x < 284))
					v = 8130; /* warm vertical poles */
				if (y >= 118 && y < 124)
					v = 8110; /* horizontal wall cap */
				g_mock_frame[y * 320 + x] = (uint16_t)v;
			}
		}
		g_mock_has_frame = 1;
		pthread_mutex_unlock(&g_mock_mu);
		seed_history(&full_roi);
		pthread_mutex_lock(&g_mock_mu);
		memcpy(saved, g_mock_frame, sizeof(saved));
		pthread_mutex_unlock(&g_mock_mu);

		/* 1) Large ±7 px wind translation + 0.5 px smear + 0.6 deg pole twist */
		for (i = 0; i < 5; ++i) {
			double theta = (i % 2 == 0 ? 1.0 : -1.0) * 0.6 * M_PI / 180.0;
			double cs = cos(theta);
			double sn = sin(theta);

			pthread_mutex_lock(&g_mock_mu);
			for (y = 0; y < 240; ++y) {
				for (x = 0; x < 320; ++x) {
					double rx = (x - shifts[i][0] - 160.0) * cs +
						    (y - shifts[i][1] - 120.0) * sn + 160.0 + 0.45;
					double ry = -(x - shifts[i][0] - 160.0) * sn +
						    (y - shifts[i][1] - 120.0) * cs + 120.0 + 0.35;
					int x0 = (int)floor(rx);
					int y0 = (int)floor(ry);
					double fx = rx - x0;
					double fy = ry - y0;
					int x1, y1;
					double interp;

					x0 = x0 < 0 ? 0 : (x0 >= 320 ? 319 : x0);
					y0 = y0 < 0 ? 0 : (y0 >= 240 ? 239 : y0);
					x1 = x0 + 1 < 320 ? x0 + 1 : 319;
					y1 = y0 + 1 < 240 ? y0 + 1 : 239;
					interp = (1.0 - fx) * (1.0 - fy) * saved[y0 * 320 + x0] +
						 fx * (1.0 - fy) * saved[y0 * 320 + x1] +
						 (1.0 - fx) * fy * saved[y1 * 320 + x0] +
						 fx * fy * saved[y1 * 320 + x1];
					g_mock_frame[y * 320 + x] = (uint16_t)llround(interp + 10.0);
				}
			}
			g_mock_frame_no++;
			pthread_mutex_unlock(&g_mock_mu);
			assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
			       INTRUSION_MOTION_READY);
			if (motion > max_shake)
				max_shake = motion;
			advance_second();
		}
		printf("  -> MID (±3%%: ±10x±7 px) wind shake + subpixel + 0.6 deg twist max_motion = %d\n",
		       max_shake);
		assert(max_shake == 0);

		/* 2) Sensitivity-linked shake bounds: ±14x±10 px (~4.5%) exceeds HIGH (±2%)
		 * and MID (±3%), but is absorbed by LOW (±5%: ±16x±12 px on 320x240). */
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y) {
			for (x = 0; x < 320; ++x) {
				int sx = x - 14;
				int sy = y + 10;

				sx = sx < 0 ? 0 : (sx >= 320 ? 319 : sx);
				sy = sy < 0 ? 0 : (sy >= 240 ? 239 : sy);
				g_mock_frame[y * 320 + x] =
					(uint16_t)(saved[sy * 320 + sx] + 6);
			}
		}
		g_mock_frame_no++;
		pthread_mutex_unlock(&g_mock_mu);
		g_config.intrusion_alarm.sensitivity = NET_ALARM_SENSITIVITY_HIGH;
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		printf("  -> 14x10 px gale under HIGH (±2%%: ±6x±5 px) motion_level = %d\n",
		       motion);
		assert(motion >= 30);

		advance_second();
		pthread_mutex_lock(&g_mock_mu);
		g_mock_frame_no++;
		pthread_mutex_unlock(&g_mock_mu);
		g_config.intrusion_alarm.sensitivity = NET_ALARM_SENSITIVITY_LOW;
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		printf("  -> same 14x10 px gale under LOW (±5%%: ±16x±12 px) motion_level = %d\n",
		       motion);
		assert(motion == 0);
		g_config.intrusion_alarm.sensitivity = NET_ALARM_SENSITIVITY_MID;

		/* 3) Same shaken scene WITH a person occluding the yard (8095 AD) */
		for (y = 85; y < 175; ++y) {
			for (x = 140; x < 180; ++x)
				saved[y * 320 + x] = 8095;
		}
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y) {
			for (x = 0; x < 320; ++x) {
				int sx = x - 6;
				int sy = y + 3;

				sx = sx < 0 ? 0 : (sx >= 320 ? 319 : sx);
				sy = sy < 0 ? 0 : (sy >= 240 ? 239 : sy);
				g_mock_frame[y * 320 + x] =
					(uint16_t)(saved[sy * 320 + sx] + 8);
			}
		}
		g_mock_frame_no++;
		pthread_mutex_unlock(&g_mock_mu);
		advance_second();
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		printf("  -> same wind shake WITH person motion_level = %d\n",
		       motion);
		assert(motion >= 50);
	}

	printf("[TEST 13] Shake-free middle box + anchor recentering on ±3%% peak-to-peak gusts...\n");
	{
		static uint16_t base[320 * 240];
		int y, x;

		g_config.intrusion_alarm.sensitivity = NET_ALARM_SENSITIVITY_MID;
		intrusion_motion_reset();
		for (y = 0; y < 240; ++y) {
			for (x = 0; x < 320; ++x) {
				int v = 8000;

				if (y < 60)
					v = 7850;
				if ((x >= 52 && x < 58) || (x >= 120 && x < 126) ||
				    (x >= 210 && x < 216) || (x >= 272 && x < 278))
					v = 8140;
				if (y >= 122 && y < 128)
					v = 8115;
				base[y * 320 + x] = (uint16_t)v;
			}
		}

		/* Boot mid-gust (+8, +5), then settle to rest (0, 0) for 6 s so
		 * s_anchor recenters onto the true mechanical rest pose. */
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y) {
			for (x = 0; x < 320; ++x) {
				int sx = x - 8 < 0 ? 0 : (x - 8 >= 320 ? 319 : x - 8);
				int sy = y - 5 < 0 ? 0 : (y - 5 >= 240 ? 239 : y - 5);

				g_mock_frame[y * 320 + x] = base[sy * 320 + sx];
			}
		}
		g_mock_has_frame = 1;
		g_mock_frame_no++;
		pthread_mutex_unlock(&g_mock_mu);
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		assert(motion == 0);

		for (i = 0; i < 6; ++i) {
			advance_second();
			pthread_mutex_lock(&g_mock_mu);
			memcpy(g_mock_frame, base, sizeof(base));
			g_mock_frame_no++;
			pthread_mutex_unlock(&g_mock_mu);
			assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
			       INTRUSION_MOTION_READY);
			assert(motion == 0);
		}

		/* t = T0: store "last time" background at extreme (-10, -7) gust
		 * WITH hot out-of-bounds / peripheral clutter swinging into the frame edges. */
		advance_second();
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y) {
			for (x = 0; x < 320; ++x) {
				int raw_sx = x + 10;
				int raw_sy = y + 7;
				int sx = raw_sx < 0 ? 0 : (raw_sx >= 320 ? 319 : raw_sx);
				int sy = raw_sy < 0 ? 0 : (raw_sy >= 240 ? 239 : raw_sy);

				g_mock_frame[y * 320 + x] = base[sy * 320 + sx];
				if (raw_sx < 10 || raw_sx >= 310 ||
				    raw_sy < 7 || raw_sy >= 233)
					g_mock_frame[y * 320 + x] = 8500;
			}
		}
		g_mock_frame_no++;
		pthread_mutex_unlock(&g_mock_mu);
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		assert(motion == 0);

		/* Advance 10 s with rest frames so the (-10, -7) frame becomes
		 * oldest_background() ("last time") at t = T0 + 10 s. */
		for (i = 0; i < 9; ++i) {
			advance_second();
			pthread_mutex_lock(&g_mock_mu);
			memcpy(g_mock_frame, base, sizeof(base));
			g_mock_frame_no++;
			pthread_mutex_unlock(&g_mock_mu);
			assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
			       INTRUSION_MOTION_READY);
			assert(motion == 0);
		}

		/* t = T0 + 10 s: "next time" frame is at opposite extreme (+10, +7)
		 * -> 20x14 px total swing vs "last time", plus cold peripheral clutter
		 * swinging into the opposite edges! Only middle [10, 310) x [7, 233) is compared. */
		advance_second();
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y) {
			for (x = 0; x < 320; ++x) {
				int raw_sx = x - 10;
				int raw_sy = y - 7;
				int sx = raw_sx < 0 ? 0 : (raw_sx >= 320 ? 319 : raw_sx);
				int sy = raw_sy < 0 ? 0 : (raw_sy >= 240 ? 239 : raw_sy);

				g_mock_frame[y * 320 + x] =
					(uint16_t)(base[sy * 320 + sx] + 9);
				if (raw_sx < 10 || raw_sx >= 310 ||
				    raw_sy < 7 || raw_sy >= 233)
					g_mock_frame[y * 320 + x] = 7600;
			}
		}
		g_mock_frame_no++;
		pthread_mutex_unlock(&g_mock_mu);
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		printf("  -> (-10,-7) vs (+10,+7) peak-to-peak + border clutter motion = %d\n",
		       motion);
		assert(motion == 0);

		/* Real intruder (35x35 = 1225 px) inside the middle box still triggers! */
		advance_second();
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y) {
			for (x = 0; x < 320; ++x) {
				int sx = x - 10 < 0 ? 0 : (x - 10 >= 320 ? 319 : x - 10);
				int sy = y - 7 < 0 ? 0 : (y - 7 >= 240 ? 239 : y - 7);
				int v = base[sy * 320 + sx] + 9;

				if (sx >= 145 && sx < 180 && sy >= 90 && sy < 125)
					v = 8105;
				g_mock_frame[y * 320 + x] = (uint16_t)v;
			}
		}
		g_mock_frame_no++;
		pthread_mutex_unlock(&g_mock_mu);
		assert(intrusion_motion_sample(&motion, &full_roi, 1) ==
		       INTRUSION_MOTION_READY);
		printf("  -> peak-to-peak swing WITH center intruder motion = %d\n",
		       motion);
		assert(motion >= 50);
	}

	printf("[TEST 10] Live unmodified 1Hz alarm_monitor integration test...\n");
	{
		int d_idx = net_alarm_type_index(NET_ALARM_INTRUSION);

		for (i = 0; i < NET_WEEKDAY_COUNT; ++i) {
			g_config.alarm_schedules[d_idx].days[i].weekday =
				(net_enum_weekday_t)(NET_WEEKDAY_MONDAY + i);
			g_config.alarm_schedules[d_idx].days[i].period_count = 1;
			g_config.alarm_schedules[d_idx]
				.days[i]
				.periods[0]
				.start_sec = 0;
			g_config.alarm_schedules[d_idx]
				.days[i]
				.periods[0]
				.end_sec = 86400;
		}
		g_config.intrusion_alarm.enabled = 1;
		g_config.intrusion_alarm.sensitivity = NET_ALARM_SENSITIVITY_MID;
		g_config.intrusion_alarm.no_repeat_minutes = 1;
		g_config.intrusion_alarm.record_duration_sec = 30;
		g_config.intrusion_alarm.region_count = 1;
		g_config.intrusion_alarm.region[0] = full_roi;

		g_fake_mono = 0;
		g_submitted_intrusion_count = 0;
		render_scene(8000, 30.0, 60.0, 45.0, 0, 5.0, 0.0, 0.0, 0.0,
			     &seed);
		assert(alarm_monitor_start() == 0);
		/* First sample locks the empty scene. Later empty frames stay quiet. */
		for (i = 0; i < 55; ++i) {
			usleep(200000);
			pthread_mutex_lock(&g_mock_mu);
			g_mock_frame_no++;
			pthread_mutex_unlock(&g_mock_mu);
		}
		render_scene(8000, 30.0, 60.0, 45.0, 1, 5.0, 0.0, 3.0, 10.0,
			     &seed);
		usleep(2200000);
		alarm_monitor_stop();

		printf("  -> 1Hz alarm_monitor submitted_events=%d, motion_level=%d\n",
		       g_submitted_intrusion_count,
		       g_last_intrusion_event.motion_level);
		assert(g_submitted_intrusion_count == 1);
		assert(g_last_intrusion_event.motion_level >= 50);
		alarm_background_raw_clear();
	}

	printf("[TEST 14] 60s hold/cooldown boundary race with JPEG capture latency (issue 6093 / 6101)...\n");
	{
		unsigned int target_reads;
		uint16_t *bg = NULL;
		size_t bg_count = 0;
		int bg_w = 0, bg_h = 0;
		int y, x, k, first_valid;

		g_config.intrusion_alarm.enabled = 1;
		g_config.intrusion_alarm.sensitivity = NET_ALARM_SENSITIVITY_LOW;
		g_config.intrusion_alarm.no_repeat_minutes = 1;
		g_config.intrusion_alarm.record_duration_sec = 30;
		g_config.intrusion_alarm.region_count = 1;
		g_config.intrusion_alarm.region[0] = full_roi;

		g_fake_mono = 1;
		g_fake_mono_us = 10000000ULL; /* t = 10.000 s */
		g_jpeg_capture_enable = 1;
		g_jpeg_capture_delay_us = 50000ULL; /* +50 ms JPEG encode per tick */
		g_submitted_intrusion_count = 0;
		memset(&g_last_intrusion_event, 0,
		       sizeof(g_last_intrusion_event));
		alarm_background_raw_clear();

		/* Tick 0 (10.000 s): empty background frame -> motion = 0 */
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y)
			for (x = 0; x < 320; ++x)
				g_mock_frame[y * 320 + x] = 8000;
		g_mock_has_frame = 1;
		g_mock_frame_no++;
		target_reads = g_mock_raw_reads + 1;
		pthread_mutex_unlock(&g_mock_mu);

		assert(alarm_monitor_start() == 0);
		while (g_mock_raw_reads < target_reads)
			usleep(5000);
		usleep(30000);
		assert(g_submitted_intrusion_count == 0);

		/* Tick 1 (15.000 s): large close target enters (motion = 100 >= 70).
		 * push_live_sample's JPEG capture advances mono clock to 15.050 s! */
		pthread_mutex_lock(&g_mock_mu);
		g_fake_mono_us = 15000000ULL;
		for (y = 0; y < 240; ++y)
			for (x = 0; x < 320; ++x)
				g_mock_frame[y * 320 + x] =
					(uint16_t)((x >= 60 && x < 260 &&
						    y >= 30 && y < 210) ?
							   8150 :
							   8000);
		g_mock_frame_no++;
		target_reads = g_mock_raw_reads + 1;
		pthread_mutex_unlock(&g_mock_mu);
		while (g_mock_raw_reads < target_reads)
			usleep(5000);
		usleep(30000);

		assert(g_submitted_intrusion_count == 1);
		assert(g_last_intrusion_event.motion_level == 100);
		assert(g_last_intrusion_event.background_mono_us == 10000000ULL);
		assert(alarm_background_raw_take(&bg, &bg_count, &bg_w,
						 &bg_h) == 0);
		free(bg);
		bg = NULL;

		/* Tick 2 (74.980 s = 20 ms BEFORE 75.000 s): JPEG capture pushes
		 * raw mono clock past 75.000 s (75.030 s), testing intra-tick skew!
		 * Must NOT trigger a false alarm against Alarm #1's held background! */
		pthread_mutex_lock(&g_mock_mu);
		g_fake_mono_us = 74980000ULL;
		g_mock_frame_no++;
		target_reads = g_mock_raw_reads + 1;
		pthread_mutex_unlock(&g_mock_mu);
		while (g_mock_raw_reads < target_reads)
			usleep(5000);
		usleep(30000);
		assert(g_submitted_intrusion_count == 1);

		/* Tick 3 (75.020 s = exact 6093 / 6101 boundary: +60.020 s after
		 * Tick 1's sample, < 15.050 + 60 = 75.050 s under the old buggy
		 * timer, while JPEG pushes mono to 75.070 s!):
		 * Hold MUST expire right here, wipe stale 100s in sample queue,
		 * and NEVER fire a false 100 alarm! */
		pthread_mutex_lock(&g_mock_mu);
		g_fake_mono_us = 75020000ULL;
		g_mock_frame_no++;
		target_reads = g_mock_raw_reads + 1;
		pthread_mutex_unlock(&g_mock_mu);
		while (g_mock_raw_reads < target_reads)
			usleep(5000);
		usleep(30000);
		assert(g_submitted_intrusion_count == 1);

		/* Tick 4 (76.020 s): scene stays unchanged (like 6101) -> stored as
		 * the NEW baseline background with motion_level = 0! */
		pthread_mutex_lock(&g_mock_mu);
		g_fake_mono_us = 76020000ULL;
		g_mock_frame_no++;
		target_reads = g_mock_raw_reads + 1;
		pthread_mutex_unlock(&g_mock_mu);
		while (g_mock_raw_reads < target_reads)
			usleep(5000);
		usleep(30000);
		assert(g_submitted_intrusion_count == 1);

		/* Tick 5 (77.020 s): scene still unchanged -> motion_level = 0, no alarm */
		pthread_mutex_lock(&g_mock_mu);
		g_fake_mono_us = 77020000ULL;
		g_mock_frame_no++;
		target_reads = g_mock_raw_reads + 1;
		pthread_mutex_unlock(&g_mock_mu);
		while (g_mock_raw_reads < target_reads)
			usleep(5000);
		usleep(30000);
		assert(g_submitted_intrusion_count == 1);

		/* Tick 6 (78.020 s): genuine new movement (target leaves scene) ->
		 * Alarm #2 triggers cleanly with locked background and 0-starting curve! */
		pthread_mutex_lock(&g_mock_mu);
		g_fake_mono_us = 78020000ULL;
		for (y = 0; y < 240; ++y)
			for (x = 0; x < 320; ++x)
				g_mock_frame[y * 320 + x] = 8000;
		g_mock_frame_no++;
		target_reads = g_mock_raw_reads + 1;
		pthread_mutex_unlock(&g_mock_mu);
		while (g_mock_raw_reads < target_reads)
			usleep(5000);
		usleep(30000);

		alarm_monitor_stop();

		assert(g_submitted_intrusion_count == 2);
		assert(g_last_intrusion_event.background_mono_us == 76020000ULL);
		assert(alarm_background_raw_take(&bg, &bg_count, &bg_w,
						 &bg_h) == 0);
		free(bg);
		bg = NULL;

		/* Verify Alarm #2's pre-roll samples have NO stale 100s from Alarm #1:
		 * the first valid sample in the new series MUST be 0! */
		first_valid = -1;
		for (k = 0; k < g_last_intrusion_event.sample_count; ++k) {
			if (g_last_intrusion_event.data_samples[k].motion_level >=
			    0) {
				first_valid = g_last_intrusion_event
						      .data_samples[k]
						      .motion_level;
				break;
			}
		}
		printf("  -> Alarm #2 background_mono_us=%llu, pre_roll_ms=%d, first_valid_motion=%d, trigger_motion=%d\n",
		       (unsigned long long)
			       g_last_intrusion_event.background_mono_us,
		       g_last_intrusion_event.pre_roll_ms, first_valid,
		       g_last_intrusion_event.motion_level);
		assert(first_valid == 0);
		assert(g_last_intrusion_event.pre_roll_ms == 2000);
	}

	printf("[TEST 15] no_repeat_minutes=0 must not re-fire on held background during record window...\n");
	{
		unsigned int target_reads;
		int y, x;

		g_config.intrusion_alarm.enabled = 1;
		g_config.intrusion_alarm.sensitivity = NET_ALARM_SENSITIVITY_LOW;
		g_config.intrusion_alarm.no_repeat_minutes = 0;
		g_config.intrusion_alarm.record_duration_sec = 30;
		g_config.intrusion_alarm.region_count = 1;
		g_config.intrusion_alarm.region[0] = full_roi;

		g_fake_mono = 1;
		g_fake_mono_us = 200000000ULL;
		g_jpeg_capture_enable = 1;
		g_jpeg_capture_delay_us = 40000ULL;
		g_submitted_intrusion_count = 0;
		alarm_background_raw_clear();

		/* Tick 0 (200 s): empty background */
		pthread_mutex_lock(&g_mock_mu);
		for (y = 0; y < 240; ++y)
			for (x = 0; x < 320; ++x)
				g_mock_frame[y * 320 + x] = 8000;
		g_mock_has_frame = 1;
		g_mock_frame_no++;
		target_reads = g_mock_raw_reads + 1;
		pthread_mutex_unlock(&g_mock_mu);

		assert(alarm_monitor_start() == 0);
		while (g_mock_raw_reads < target_reads)
			usleep(5000);
		usleep(30000);

		/* Tick 1 (205 s): intruder enters -> Alarm #1 fires, holding for 30 s */
		pthread_mutex_lock(&g_mock_mu);
		g_fake_mono_us = 205000000ULL;
		for (y = 0; y < 240; ++y)
			for (x = 0; x < 320; ++x)
				g_mock_frame[y * 320 + x] =
					(uint16_t)((x >= 60 && x < 260 &&
						    y >= 30 && y < 210) ?
							   8150 :
							   8000);
		g_mock_frame_no++;
		target_reads = g_mock_raw_reads + 1;
		pthread_mutex_unlock(&g_mock_mu);
		while (g_mock_raw_reads < target_reads)
			usleep(5000);
		usleep(30000);
		assert(g_submitted_intrusion_count == 1);

		/* Tick 2 (210 s, mid-recording with no_repeat_minutes=0):
		 * intruder still in scene (motion=100 vs held background),
		 * must NOT fire a duplicate alarm while held! */
		pthread_mutex_lock(&g_mock_mu);
		g_fake_mono_us = 210000000ULL;
		g_mock_frame_no++;
		target_reads = g_mock_raw_reads + 1;
		pthread_mutex_unlock(&g_mock_mu);
		while (g_mock_raw_reads < target_reads)
			usleep(5000);
		usleep(30000);
		assert(g_submitted_intrusion_count == 1);

		alarm_monitor_stop();
		alarm_background_raw_clear();
		alarm_best_frame_clear_unarmed();
		g_jpeg_capture_enable = 0;
		g_jpeg_capture_delay_us = 0;
		printf("  -> no_repeat_minutes=0 suppressed held-background re-trigger (submitted_events=%d)\n",
		       g_submitted_intrusion_count);
	}

	printf("\nALL 15 INTRUSION TESTS PASSED!\n");
	return 0;
}
