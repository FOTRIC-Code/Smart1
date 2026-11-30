#include "intrusion_motion.h"
#include "alarm_region_sample.h"

#include "libs/time/time_util.h"
#include "thermal/thermal_data_provider.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Per-pixel AD change threshold after subtracting global frame-median drift. */
#define INTRUSION_DIFF_THRESHOLD 16
/* Max global drift subtracted per comparison so a uniform shift is not an intrusion. */
#define INTRUSION_MAX_DRIFT_AD 40
/* Uniform full-frame step (large median shift, tiny MAD) indicates FFC shutter NUC. */
#define INTRUSION_FFC_STEP_AD 24
#define INTRUSION_FFC_MAX_MAD 4

/* One slot per second, long enough to still hold the frame from 10 seconds ago. */
#define INTRUSION_HISTORY_SLOTS 16

/* Largest blob maps to motion_level 0..100.
 * 250 px -> 30 (HIGH), 1000 px -> 50 (MID), 3000 px -> 70 (LOW).
 * 12000 px is 100. A mass smaller than 175 px scores 0. */
#define INTRUSION_MIN_BLOB_PX 175
#define INTRUSION_HIGH_PX 250
#define INTRUSION_MID_PX 1000
#define INTRUSION_LOW_PX 3000
#define INTRUSION_SAT_PX 12000

/* Global motion compensation + ViBe-style spatial neighborhood matching.
 * Max global shift per axis scales with sensitivity:
 * HIGH -> ±2%, MID -> ±3%, LOW -> ±5% of frame width and height. */
#define INTRUSION_SHIFT_PCT_HIGH 2
#define INTRUSION_SHIFT_PCT_MID 3
#define INTRUSION_SHIFT_PCT_LOW 5
#define INTRUSION_EDGE_CELL 8
#define INTRUSION_NEIGHBOR_MATCH_RADIUS 2

struct hist_slot {
	uint64_t mono_us;
	int dx;
	int dy;
	int used;
};

static uint16_t *s_current;
static size_t s_current_cap;
static uint16_t *s_previous;
static size_t s_previous_cap;
static uint16_t *s_anchor;
static size_t s_anchor_cap;
static uint16_t *s_held;
static size_t s_held_cap;
static uint16_t *s_hist_px[INTRUSION_HISTORY_SLOTS];
static size_t s_hist_cap[INTRUSION_HISTORY_SLOTS];
static struct hist_slot s_hist[INTRUSION_HISTORY_SLOTS];
static int s_hist_next;
static const uint16_t *s_compare;
static int s_scored_slot;
static int s_holding;
static int s_held_dx;
static int s_held_dy;
static int s_have_anchor;
static uint64_t s_hold_until_us;
static uint64_t s_held_mono_us;
static size_t s_frame_pixels;
static int s_width;
static int s_height;
static unsigned int s_last_frame_no;
static int s_have_frame;
/* Set when the background just became unusable for later samples. */
static int s_series_reset;

static int cmp_i32(const void *a, const void *b)
{
	int32_t va = *(const int32_t *)a;
	int32_t vb = *(const int32_t *)b;

	return (va > vb) - (va < vb);
}

static int clamp_i32(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static int ensure_buf(uint16_t **buf, size_t *cap, size_t count)
{
	uint16_t *grown;

	if (*cap >= count)
		return 0;
	grown = realloc(*buf, count * sizeof(*grown));
	if (!grown)
		return -1;
	*buf = grown;
	*cap = count;
	return 0;
}

static int ensure_storage(size_t count)
{
	int i;

	if (ensure_buf(&s_current, &s_current_cap, count) != 0)
		return -1;
	if (ensure_buf(&s_previous, &s_previous_cap, count) != 0)
		return -1;
	if (ensure_buf(&s_anchor, &s_anchor_cap, count) != 0)
		return -1;
	if (ensure_buf(&s_held, &s_held_cap, count) != 0)
		return -1;
	for (i = 0; i < INTRUSION_HISTORY_SLOTS; ++i) {
		if (ensure_buf(&s_hist_px[i], &s_hist_cap[i], count) != 0)
			return -1;
	}
	return 0;
}

/* Median drift of current against ref. *is_ffc is set when that step is a
 * flat shutter jump. Samples 256 pixels spread across the whole frame.
 * is_ffc may be NULL when the caller only wants the drift. */
static void frame_drift(const uint16_t *ref, size_t count, int *drift,
			int *is_ffc)
{
	int32_t d[256];
	size_t step = count / 256U;
	size_t n = 0;
	size_t i;
	int32_t med;
	int32_t mad;

	*drift = 0;
	if (is_ffc)
		*is_ffc = 0;
	if (!ref || count == 0)
		return;
	if (step == 0)
		step = 1;
	for (i = step / 2U; i < count && n < 256U; i += step)
		d[n++] = (int32_t)s_current[i] - (int32_t)ref[i];
	if (n == 0)
		return;

	qsort(d, n, sizeof(*d), cmp_i32);
	med = d[n / 2U];
	for (i = 0; i < n; ++i) {
		int32_t dev = d[i] - med;

		d[i] = dev >= 0 ? dev : -dev;
	}
	qsort(d, n, sizeof(*d), cmp_i32);
	mad = d[n / 2U];
	if ((med >= INTRUSION_FFC_STEP_AD || med <= -INTRUSION_FFC_STEP_AD) &&
	    mad <= INTRUSION_FFC_MAX_MAD) {
		*drift = (int)med;
		if (is_ffc)
			*is_ffc = 1;
		return;
	}
	*drift = clamp_i32((int)med, -INTRUSION_MAX_DRIFT_AD,
			   INTRUSION_MAX_DRIFT_AD);
}

static int median_i32(int32_t *d, int n)
{
	qsort(d, (size_t)n, sizeof(*d), cmp_i32);
	return (int)d[n / 2];
}

static void intrusion_shift_limits(int width, int height, int *max_dx,
				   int *max_dy)
{
	int pct;
	int dx;
	int dy;

	switch (g_config.intrusion_alarm.sensitivity) {
	case NET_ALARM_SENSITIVITY_HIGH:
		pct = INTRUSION_SHIFT_PCT_HIGH;
		break;
	case NET_ALARM_SENSITIVITY_LOW:
		pct = INTRUSION_SHIFT_PCT_LOW;
		break;
	default:
		pct = INTRUSION_SHIFT_PCT_MID;
		break;
	}
	dx = (width * pct + 50) / 100;
	dy = (height * pct + 50) / 100;
	if (dx < 1)
		dx = 1;
	if (dy < 1)
		dy = 1;
	if (dx * 2 >= width)
		dx = (width - 1) / 2;
	if (dy * 2 >= height)
		dy = (height - 1) / 2;
	*max_dx = dx;
	*max_dy = dy;
}

static int img_grad_at(const uint16_t *img, int x, int y, int width, int height)
{
	int ad;
	int peak = 0;
	int k;
	static const int off[4][2] = {
		{ 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 },
	};

	if (x < 0 || y < 0 || x >= width || y >= height)
		return 0;
	ad = (int)img[(size_t)y * (size_t)width + (size_t)x];
	for (k = 0; k < 4; ++k) {
		int nx = x + off[k][0];
		int ny = y + off[k][1];
		int g;

		if (nx < 0 || ny < 0 || nx >= width || ny >= height)
			continue;
		g = abs(ad - (int)img[(size_t)ny * (size_t)width + (size_t)nx]);
		if (g > peak)
			peak = g;
	}
	return peak;
}

/* Strongest edge pixel per 8x8 cell strictly inside the center safe box
 * [x_beg, x_end) x [y_beg, y_end), inset by margin + 2 so the 5-point
 * straddling cross (±2 px across the edge) never leaves the frame under any
 * candidate shift in [-margin_x, +margin_x] x [-margin_y, +margin_y]. */
static int collect_edge_points(const uint16_t *img, int width, int height,
			       int margin_x, int margin_y, int *xs, int *ys,
			       int cap)
{
	int cell = INTRUSION_EDGE_CELL;
	int x_beg = margin_x + 2;
	int y_beg = margin_y + 2;
	int x_end = width - margin_x - 2;
	int y_end = height - margin_y - 2;
	int n = 0;
	int y0;
	int x0;

	if (x_beg >= x_end) {
		x_beg = margin_x;
		x_end = width - margin_x;
	}
	if (y_beg >= y_end) {
		y_beg = margin_y;
		y_end = height - margin_y;
	}
	if (cell < 1)
		cell = 1;
	for (y0 = y_beg; y0 < y_end && n < cap; y0 += cell) {
		int y1 = y0 + cell > y_end ? y_end : y0 + cell;

		for (x0 = x_beg; x0 < x_end && n < cap; x0 += cell) {
			int x1 = x0 + cell > x_end ? x_end : x0 + cell;
			int best_g = INTRUSION_DIFF_THRESHOLD - 1;
			int bx = -1;
			int by = -1;
			int y;

			for (y = y0; y < y1; ++y) {
				int x;

				for (x = x0; x < x1; ++x) {
					int g = img_grad_at(img, x, y, width,
							    height);

					if (g > best_g) {
						best_g = g;
						bx = x;
						by = y;
					}
				}
			}
			if (bx >= 0) {
				xs[n] = bx;
				ys[n] = by;
				n++;
			}
		}
	}
	return n;
}

/* Clamped 5-point straddling residual around each anchor edge pixel:
 * sampling (±2, 0) and (0, ±2) checks both sides of the step edge (avoiding
 * half-pixel blur right on the transition and preventing false slides into
 * flat sky/ground interiors), while clamping each sample at 64 AD prevents
 * an entering person from pulling the alignment away from background edges. */
static int edge_cost(const uint16_t *ref, int width, int height, int dx, int dy,
		     int drift, const int *xs, const int *ys, int nedges)
{
	static const int taps[5][2] = {
		{ 0, 0 }, { -2, 0 }, { 2, 0 }, { 0, -2 }, { 0, 2 },
	};
	int64_t cost = 0;
	int n = 0;
	int i;

	for (i = 0; i < nedges; ++i) {
		int k;

		for (k = 0; k < 5; ++k) {
			int rx = xs[i] + taps[k][0];
			int ry = ys[i] + taps[k][1];
			int cx = rx + dx;
			int cy = ry + dy;
			int diff;

			if (rx < 0 || ry < 0 || rx >= width || ry >= height ||
			    cx < 0 || cy < 0 || cx >= width || cy >= height)
				continue;
			diff = abs(((int)s_current[(size_t)cy * (size_t)width +
						   (size_t)cx] -
				    (int)ref[(size_t)ry * (size_t)width +
					     (size_t)rx]) -
				   drift);
			if (diff > 64)
				diff = 64;
			cost += diff;
			n++;
		}
	}
	if (n < 64)
		return 0x7fffffff;
	return (int)((cost * 16) / n);
}

/* Median AD offset between two frames over up to 256 canonical center points
 * (x0, y0) in [margin_x, width - margin_x) x [margin_y, height - margin_y). */
static int collect_center_diffs(const uint16_t *ref, int width, int height,
				int margin_x, int margin_y, int cur_dx,
				int cur_dy, int ref_dx, int ref_dy, int32_t *d,
				int cap)
{
	int span_x = width - 2 * margin_x;
	int span_y = height - 2 * margin_y;
	int step_x;
	int step_y;
	int n = 0;
	int y0;
	int x0;

	if (span_x <= 0 || span_y <= 0)
		return 0;
	step_x = span_x / 16;
	step_y = span_y / 16;
	if (step_x < 1)
		step_x = 1;
	if (step_y < 1)
		step_y = 1;
	for (y0 = margin_y + step_y / 2; y0 < height - margin_y && n < cap;
	     y0 += step_y) {
		for (x0 = margin_x + step_x / 2;
		     x0 < width - margin_x && n < cap; x0 += step_x) {
			int cx = x0 + cur_dx;
			int cy = y0 + cur_dy;
			int rx = x0 + ref_dx;
			int ry = y0 + ref_dy;

			if (cx < 0 || cy < 0 || cx >= width || cy >= height ||
			    rx < 0 || ry < 0 || rx >= width || ry >= height)
				continue;
			d[n++] = (int32_t)s_current[(size_t)cy * (size_t)width +
						    (size_t)cx] -
				 (int32_t)ref[(size_t)ry * (size_t)width +
					      (size_t)rx];
		}
	}
	return n;
}

/* Align s_current against the canonical reference s_anchor within sensitivity
 * bounds (±2% / ±3% / ±5%). Because both the current frame and every stored
 * background frame are aligned to the same s_anchor, comparing canonical center
 * coordinates (x0, y0) always compares the exact same shake-free middle region. */
static void align_to_anchor(int width, int height, int max_dx, int max_dy,
			    int *out_dx, int *out_dy)
{
	static int xs[2048];
	static int ys[2048];
	int32_t diffs[256];
	int nedges;
	int anchor_drift = 0;
	int best_cost = 0x7fffffff;
	int best_mag = 0x7fffffff;
	int n0;
	int sy;
	int sx;

	*out_dx = 0;
	*out_dy = 0;
	if (!s_have_anchor)
		return;
	nedges = collect_edge_points(s_anchor, width, height, max_dx, max_dy,
				     xs, ys, 2048);
	if (nedges < 16)
		return;
	n0 = collect_center_diffs(s_anchor, width, height, max_dx, max_dy, 0, 0,
				  0, 0, diffs, 256);
	if (n0 >= 16)
		anchor_drift = median_i32(diffs, n0);
	for (sy = -max_dy; sy <= max_dy; ++sy) {
		for (sx = -max_dx; sx <= max_dx; ++sx) {
			int cost = edge_cost(s_anchor, width, height, sx, sy,
					     anchor_drift, xs, ys, nedges);
			int mag = sx * sx + sy * sy;

			if (cost < best_cost ||
			    (cost == best_cost && mag < best_mag)) {
				best_cost = cost;
				best_mag = mag;
				*out_dx = sx;
				*out_dy = sy;
			}
		}
	}
}

/* Spatial neighborhood envelope match (ViBe / W4 continuous range model)
 * at canonical center coordinate (x0, y0):
 * - current frame ("next") is sampled at (x0 + cur_dx, y0 + cur_dy)
 * - background frame ("last") is sampled around (x0 + bg_dx, y0 + bg_dy) */
static int pixel_differs_from_bg_neighborhood(int width, int height, int x0,
					      int y0, int cur_dx, int cur_dy,
					      int bg_dx, int bg_dy,
					      int bg_drift)
{
	const int r = INTRUSION_NEIGHBOR_MATCH_RADIUS;
	int cx = x0 + cur_dx;
	int cy = y0 + cur_dy;
	int bx = x0 + bg_dx;
	int by = y0 + bg_dy;
	int cur;
	int lo;
	int hi;
	int oy;
	int ox;

	if (cx < 0 || cy < 0 || cx >= width || cy >= height || bx < 0 ||
	    by < 0 || bx >= width || by >= height)
		return 0;
	cur = (int)s_current[(size_t)cy * (size_t)width + (size_t)cx] -
	      bg_drift;
	lo = (int)s_compare[(size_t)by * (size_t)width + (size_t)bx];
	hi = lo;

	if (cur >= lo - (INTRUSION_DIFF_THRESHOLD - 1) &&
	    cur <= hi + (INTRUSION_DIFF_THRESHOLD - 1))
		return 0;

	for (oy = -r; oy <= r; ++oy) {
		int sy = by + oy;

		if (sy < 0 || sy >= height)
			continue;
		for (ox = -r; ox <= r; ++ox) {
			int sx = bx + ox;
			int v;

			if ((ox == 0 && oy == 0) || sx < 0 || sx >= width)
				continue;
			v = (int)s_compare[(size_t)sy * (size_t)width +
					   (size_t)sx];
			if (v < lo)
				lo = v;
			if (v > hi)
				hi = v;
			if (cur >= lo - (INTRUSION_DIFF_THRESHOLD - 1) &&
			    cur <= hi + (INTRUSION_DIFF_THRESHOLD - 1))
				return 0;
		}
	}
	return 1;
}

/* Isolated thermal spikes fail this: require >= 2 of 8 neighbors to also
 * fail the spatial neighborhood background match. */
static int has_changed_neighbors(const uint8_t *raw_fg, int width, int height,
				 int x, int y)
{
	int hits = 0;
	int dy;
	int dx;

	for (dy = -1; dy <= 1; ++dy) {
		int ny = y + dy;

		if (ny < 0 || ny >= height)
			continue;
		for (dx = -1; dx <= 1; ++dx) {
			int nx = x + dx;

			if ((dx == 0 && dy == 0) || nx < 0 || nx >= width)
				continue;
			if (raw_fg[(size_t)ny * (size_t)width + (size_t)nx] &&
			    ++hits >= 2)
				return 1;
		}
	}
	return 0;
}

static int lerp_level(size_t px, size_t x0, size_t x1, int y0, int y1)
{
	if (px <= x0)
		return y0;
	if (px >= x1)
		return y1;
	return y0 + (int)(((px - x0) * (size_t)(y1 - y0) + (x1 - x0) / 2U) /
			  (x1 - x0));
}

static int px_to_motion_level(size_t fg_px, size_t sampled, size_t total_px)
{
	size_t norm_px = fg_px;
	int score;

	if (fg_px == 0 || sampled == 0)
		return 0;
	if (total_px > 0 && total_px != 320U * 240U)
		norm_px = (fg_px * 320U * 240U + total_px / 2U) / total_px;

	if (norm_px < INTRUSION_MIN_BLOB_PX)
		return 0;

	if (norm_px < INTRUSION_HIGH_PX)
		score = lerp_level(norm_px, 0, INTRUSION_HIGH_PX, 1, 30);
	else if (norm_px < INTRUSION_MID_PX)
		score = lerp_level(norm_px, INTRUSION_HIGH_PX, INTRUSION_MID_PX,
				   30, 50);
	else if (norm_px < INTRUSION_LOW_PX)
		score = lerp_level(norm_px, INTRUSION_MID_PX, INTRUSION_LOW_PX,
				   50, 70);
	else
		score = lerp_level(norm_px, INTRUSION_LOW_PX, INTRUSION_SAT_PX,
				   70, 100);

	/* Small tripwire ROI (< 400 px): also honor direct area ratio. */
	if (sampled < 400U) {
		int ratio = (int)((fg_px * 100U + sampled / 2U) / sampled);

		if (ratio > score)
			score = ratio > 100 ? 100 : ratio;
	}
	return clamp_i32(score, 0, 100);
}

/* 1 = foreground not yet visited, 2 = already counted in a blob. */
static uint8_t *s_raw_fg;
static size_t s_raw_fg_cap;
static uint8_t *s_fg;
static size_t s_fg_cap;
static int *s_blob_q;
static size_t s_blob_q_cap;

static int ensure_u8(uint8_t **buf, size_t *cap, size_t count)
{
	uint8_t *grown;

	if (*cap >= count)
		return 0;
	grown = realloc(*buf, count);
	if (!grown)
		return -1;
	*buf = grown;
	*cap = count;
	return 0;
}

static int ensure_blob_queue(size_t count)
{
	int *grown;

	if (s_blob_q_cap >= count)
		return 0;
	grown = realloc(s_blob_q, count * sizeof(*grown));
	if (!grown)
		return -1;
	s_blob_q = grown;
	s_blob_q_cap = count;
	return 0;
}

/* Eight neighbors. A one-pixel crack from sensor noise does not split a
 * person; streaks separated by a gap stay separate. */
static size_t largest_blob(int width, int height)
{
	size_t best = 0;
	size_t n = (size_t)width * (size_t)height;
	size_t i;

	for (i = 0; i < n; ++i) {
		size_t count = 0;
		size_t qh = 0;
		size_t qt = 0;

		if (s_fg[i] != 1)
			continue;
		s_fg[i] = 2;
		s_blob_q[qt++] = (int)i;
		while (qh < qt) {
			int pos = s_blob_q[qh++];
			int x = pos % width;
			int y = pos / width;
			int oy;
			int ox;

			count++;
			for (oy = -1; oy <= 1; ++oy) {
				int ny = y + oy;

				if (ny < 0 || ny >= height)
					continue;
				for (ox = -1; ox <= 1; ++ox) {
					int nx = x + ox;
					size_t ni;

					if ((ox == 0 && oy == 0) || nx < 0 ||
					    nx >= width)
						continue;
					ni = (size_t)ny * (size_t)width +
					     (size_t)nx;
					if (s_fg[ni] != 1)
						continue;
					s_fg[ni] = 2;
					s_blob_q[qt++] = (int)ni;
				}
			}
		}
		if (count > best)
			best = count;
	}
	return best;
}

static int motion_score(int width, int height, const alarm_region_t *regions,
			int region_count, int max_dx, int max_dy, int cur_dx,
			int cur_dy, int bg_dx, int bg_dy, int bg_drift)
{
	size_t sampled = 0;
	size_t pixels;
	size_t blob;
	int x_end = width - max_dx;
	int y_end = height - max_dy;
	int y0;
	int x0;

	pixels = (size_t)width * (size_t)height;
	if (ensure_u8(&s_raw_fg, &s_raw_fg_cap, pixels) != 0 ||
	    ensure_u8(&s_fg, &s_fg_cap, pixels) != 0 ||
	    ensure_blob_queue(pixels) != 0)
		return -1;
	memset(s_raw_fg, 0, pixels);
	memset(s_fg, 0, pixels);

	/* Compare strictly inside the shake-free middle box
	 * [max_dx, width - max_dx) x [max_dy, height - max_dy). */
	for (y0 = max_dy; y0 < y_end; ++y0) {
		for (x0 = max_dx; x0 < x_end; ++x0) {
			if (pixel_differs_from_bg_neighborhood(
				    width, height, x0, y0, cur_dx, cur_dy,
				    bg_dx, bg_dy, bg_drift))
				s_raw_fg[(size_t)y0 * (size_t)width +
					 (size_t)x0] = 1;
		}
	}
	for (y0 = max_dy; y0 < y_end; ++y0) {
		for (x0 = max_dx; x0 < x_end; ++x0) {
			size_t i = (size_t)y0 * (size_t)width + (size_t)x0;

			if (!net_point_in_regions(x0, y0, regions,
						  region_count))
				continue;
			sampled++;
			if (s_raw_fg[i] &&
			    has_changed_neighbors(s_raw_fg, width, height, x0,
						 y0))
				s_fg[i] = 1;
		}
	}
	blob = largest_blob(width, height);
	return px_to_motion_level(blob, sampled, pixels);
}

static int history_in_use(void)
{
	int i;

	if (s_have_frame || s_holding)
		return 1;
	for (i = 0; i < INTRUSION_HISTORY_SLOTS; ++i) {
		if (s_hist[i].used)
			return 1;
	}
	return 0;
}

static void forget_slots(void)
{
	int i;

	for (i = 0; i < INTRUSION_HISTORY_SLOTS; ++i) {
		s_hist[i].used = 0;
		s_hist[i].dx = 0;
		s_hist[i].dy = 0;
	}
	s_hist_next = 0;
	s_scored_slot = -1;
}

static void clear_history(void)
{
	int had = history_in_use();

	forget_slots();
	s_holding = 0;
	s_held_dx = 0;
	s_held_dy = 0;
	s_have_anchor = 0;
	s_hold_until_us = 0;
	s_held_mono_us = 0;
	s_frame_pixels = 0;
	s_width = 0;
	s_height = 0;
	s_last_frame_no = 0;
	s_have_frame = 0;
	s_compare = NULL;
	if (had)
		s_series_reset = 1;
}

static void shift_pixels(uint16_t *px, size_t count, int delta)
{
	size_t i;

	if (!px || delta == 0)
		return;
	for (i = 0; i < count; ++i)
		px[i] = (uint16_t)clamp_i32((int)px[i] + delta, 0, 65535);
}

static void shift_history(size_t count, int delta)
{
	int i;

	if (delta == 0)
		return;
	for (i = 0; i < INTRUSION_HISTORY_SLOTS; ++i) {
		if (s_hist[i].used)
			shift_pixels(s_hist_px[i], count, delta);
	}
	if (s_holding)
		shift_pixels(s_held, count, delta);
	if (s_have_anchor)
		shift_pixels(s_anchor, count, delta);
	shift_pixels(s_previous, count, delta);
}

static void drop_background_frames(void)
{
	forget_slots();
	s_have_anchor = 0;
	s_series_reset = 1;
}

static int newest_slot(void)
{
	return (s_hist_next + INTRUSION_HISTORY_SLOTS - 1) %
	       INTRUSION_HISTORY_SLOTS;
}

/* Remember this second for the shutter check. Does not enter the background. */
static void note_previous(size_t count, unsigned int frame_no)
{
	s_last_frame_no = frame_no;
	memcpy(s_previous, s_current, count * sizeof(*s_previous));
	s_have_frame = 1;
}

/* Drop frames older than 10 s. The oldest one left is the background. */
static int oldest_background(uint64_t now)
{
	uint64_t window_us = (uint64_t)ALARM_RECORD_PRE_ROLL_SEC * 1000000ULL;
	uint64_t oldest_us = 0;
	int oldest = -1;
	int i;

	for (i = 0; i < INTRUSION_HISTORY_SLOTS; ++i) {
		if (!s_hist[i].used)
			continue;
		if (now >= window_us && s_hist[i].mono_us < now - window_us) {
			s_hist[i].used = 0;
			continue;
		}
		if (oldest < 0 || s_hist[i].mono_us < oldest_us) {
			oldest = i;
			oldest_us = s_hist[i].mono_us;
		}
	}
	return oldest;
}

static int store_current(size_t count, int width, int height,
			 unsigned int frame_no, uint64_t now, int dx, int dy)
{
	int slot = s_hist_next;

	if (ensure_storage(count) != 0)
		return -1;
	if (!s_have_anchor) {
		memcpy(s_anchor, s_current, count * sizeof(*s_anchor));
		s_have_anchor = 1;
		dx = 0;
		dy = 0;
	}
	memcpy(s_hist_px[slot], s_current, count * sizeof(*s_current));
	s_hist[slot].mono_us = now;
	s_hist[slot].dx = dx;
	s_hist[slot].dy = dy;
	s_hist[slot].used = 1;
	s_hist_next = (slot + 1) % INTRUSION_HISTORY_SLOTS;
	memcpy(s_previous, s_current, count * sizeof(*s_current));
	s_frame_pixels = count;
	s_width = width;
	s_height = height;
	s_last_frame_no = frame_no;
	s_have_frame = 1;
	return 0;
}

/* Keep s_anchor centered on the pole's true rest pose during quiet scenes:
 * if startup occurred mid-gust or the mount slowly sagged over hours, re-center
 * s_anchor onto the median-pose frame of the 10 s history window. */
static void maybe_recenter_anchor(size_t count, int width, int height,
				  int max_dx, int max_dy)
{
	static int xs[64];
	static int ys[64];
	int32_t dxs[INTRUSION_HISTORY_SLOTS];
	int32_t dys[INTRUSION_HISTORY_SLOTS];
	int n = 0;
	int med_dx;
	int med_dy;
	int best_slot = -1;
	int best_dist = 0x7fffffff;
	int i;

	if (!s_have_anchor)
		return;
	if (collect_edge_points(s_anchor, width, height, max_dx, max_dy, xs, ys,
				64) < 16 &&
	    collect_edge_points(s_current, width, height, max_dx, max_dy, xs,
				ys, 64) >= 16) {
		memcpy(s_anchor, s_current, count * sizeof(*s_anchor));
		for (i = 0; i < INTRUSION_HISTORY_SLOTS; ++i) {
			s_hist[i].dx = 0;
			s_hist[i].dy = 0;
		}
		return;
	}

	for (i = 0; i < INTRUSION_HISTORY_SLOTS; ++i) {
		if (!s_hist[i].used)
			continue;
		dxs[n] = s_hist[i].dx;
		dys[n] = s_hist[i].dy;
		n++;
	}
	if (n < 5)
		return;
	med_dx = median_i32(dxs, n);
	med_dy = median_i32(dys, n);
	if (med_dx == 0 && med_dy == 0)
		return;
	for (i = 0; i < INTRUSION_HISTORY_SLOTS; ++i) {
		int dist;

		if (!s_hist[i].used)
			continue;
		dist = abs(s_hist[i].dx - med_dx) + abs(s_hist[i].dy - med_dy);
		if (dist < best_dist) {
			best_dist = dist;
			best_slot = i;
		}
	}
	if (best_slot < 0)
		return;
	med_dx = s_hist[best_slot].dx;
	med_dy = s_hist[best_slot].dy;
	if (med_dx == 0 && med_dy == 0)
		return;
	memcpy(s_anchor, s_hist_px[best_slot], count * sizeof(*s_anchor));
	for (i = 0; i < INTRUSION_HISTORY_SLOTS; ++i) {
		if (!s_hist[i].used)
			continue;
		s_hist[i].dx -= med_dx;
		s_hist[i].dy -= med_dy;
	}
}

static int copy_latest(size_t *count, int *width, int *height,
		       unsigned int *frame_no)
{
	if (thermal_copy_latest_raw(s_current, s_current_cap, count, width,
				    height, frame_no) == 0)
		return 0;
	if (*count == 0 || *count <= s_current_cap)
		return -1;
	if (ensure_buf(&s_current, &s_current_cap, *count) != 0)
		return -1;
	return thermal_copy_latest_raw(s_current, s_current_cap, count, width,
				       height, frame_no);
}

static int frame_ready(size_t count, int width, int height)
{
	return count > 0 && width > 0 && height > 0 &&
	       (size_t)width * (size_t)height <= count;
}

void intrusion_motion_reset(void)
{
	clear_history();
}

int intrusion_motion_hold_background(uint64_t until_mono_us)
{
	if (s_scored_slot < 0 || s_scored_slot >= INTRUSION_HISTORY_SLOTS ||
	    !s_hist[s_scored_slot].used || !s_hist_px[s_scored_slot])
		return -1;
	if (ensure_buf(&s_held, &s_held_cap, s_frame_pixels) != 0)
		return -1;
	memcpy(s_held, s_hist_px[s_scored_slot],
	       s_frame_pixels * sizeof(*s_held));
	s_holding = 1;
	s_held_dx = s_hist[s_scored_slot].dx;
	s_held_dy = s_hist[s_scored_slot].dy;
	s_hold_until_us = until_mono_us;
	s_held_mono_us = s_hist[s_scored_slot].mono_us;
	return 0;
}

void intrusion_motion_release_background(void)
{
	s_holding = 0;
	s_held_dx = 0;
	s_held_dy = 0;
	s_hold_until_us = 0;
	s_held_mono_us = 0;
}

uint64_t intrusion_motion_background_mono_us(void)
{
	return s_holding ? s_held_mono_us : 0;
}

int intrusion_motion_is_holding(void)
{
	return s_holding != 0;
}

int intrusion_motion_take_series_reset(void)
{
	int reset = s_series_reset;

	s_series_reset = 0;
	return reset;
}

int intrusion_motion_copy_background(uint16_t **out, size_t *count, int *width,
				     int *height)
{
	uint16_t *copy;

	if (!out || !count || !width || !height)
		return -1;
	*out = NULL;
	*count = 0;
	if (!s_holding || !s_held || s_frame_pixels == 0 || s_width <= 0 ||
	    s_height <= 0)
		return -1;
	copy = malloc(s_frame_pixels * sizeof(*copy));
	if (!copy)
		return -1;
	memcpy(copy, s_held, s_frame_pixels * sizeof(*copy));
	*out = copy;
	*count = s_frame_pixels;
	*width = s_width;
	*height = s_height;
	return 0;
}

int intrusion_motion_sample_at(int *motion, const alarm_region_t *regions,
			       int region_count, uint64_t now)
{
	int32_t diffs[256];
	size_t count = 0;
	int width = 0;
	int height = 0;
	unsigned int frame_no = 0;
	alarm_region_t raw_regions[NET_MAX_ALARM_REGIONS];
	int raw_count = 0;
	int max_dx = 0;
	int max_dy = 0;
	int cur_dx = 0;
	int cur_dy = 0;
	int bg_dx = 0;
	int bg_dy = 0;
	int bg_drift = 0;
	int prev_drift = 0;
	int ffc = 0;
	int slot = -1;
	int ndiffs;

	if (!motion)
		return INTRUSION_MOTION_UNAVAILABLE;
	if (net_alarm_region_count_usable(regions, region_count) <= 0) {
		intrusion_motion_reset();
		return INTRUSION_MOTION_BASELINE;
	}
	if (copy_latest(&count, &width, &height, &frame_no) != 0 ||
	    !frame_ready(count, width, height) || ensure_storage(count) != 0)
		return INTRUSION_MOTION_UNAVAILABLE;

	if (!s_have_frame || s_frame_pixels != count || s_width != width ||
	    s_height != height)
		clear_history();
	if (s_holding && now >= s_hold_until_us) {
		/* This second only ends the old round. The next second stores
		 * the background and the scores that belong to it. */
		s_holding = 0;
		drop_background_frames();
		note_previous(count, frame_no);
		return INTRUSION_MOTION_BASELINE;
	}
	if (s_have_frame && s_last_frame_no == frame_no)
		return INTRUSION_MOTION_BASELINE;

	intrusion_shift_limits(width, height, &max_dx, &max_dy);
	if (s_have_frame) {
		frame_drift(s_previous, count, &prev_drift, &ffc);
		if (ffc) {
			shift_history(count, prev_drift);
			if (s_holding) {
				note_previous(count, frame_no);
			} else {
				align_to_anchor(width, height, max_dx, max_dy,
						&cur_dx, &cur_dy);
				if (store_current(count, width, height,
						  frame_no, now, cur_dx,
						  cur_dy) != 0)
					return INTRUSION_MOTION_UNAVAILABLE;
			}
			return INTRUSION_MOTION_BASELINE;
		}
	}

	if (s_holding) {
		s_compare = s_held;
		bg_dx = s_held_dx;
		bg_dy = s_held_dy;
	} else {
		slot = oldest_background(now);
		if (slot < 0) {
			if (store_current(count, width, height, frame_no, now,
					  0, 0) != 0)
				return INTRUSION_MOTION_UNAVAILABLE;
			*motion = 0;
			s_scored_slot = newest_slot();
			return INTRUSION_MOTION_READY;
		}
		s_compare = s_hist_px[slot];
		bg_dx = s_hist[slot].dx;
		bg_dy = s_hist[slot].dy;
	}

	align_to_anchor(width, height, max_dx, max_dy, &cur_dx, &cur_dy);
	if (alarm_map_regions_to_raw(regions, region_count, width, height,
				     raw_regions, &raw_count) != 0 ||
	    raw_count <= 0) {
		if (!s_holding &&
		    store_current(count, width, height, frame_no, now, cur_dx,
				  cur_dy) != 0)
			return INTRUSION_MOTION_UNAVAILABLE;
		s_last_frame_no = frame_no;
		return INTRUSION_MOTION_BASELINE;
	}

	ndiffs = collect_center_diffs(s_compare, width, height, max_dx, max_dy,
				      cur_dx, cur_dy, bg_dx, bg_dy, diffs, 256);
	if (ndiffs >= 16)
		bg_drift = clamp_i32(median_i32(diffs, ndiffs),
				     -INTRUSION_MAX_DRIFT_AD,
				     INTRUSION_MAX_DRIFT_AD);
	*motion = motion_score(width, height, raw_regions, raw_count, max_dx,
			       max_dy, cur_dx, cur_dy, bg_dx, bg_dy, bg_drift);
	if (*motion < 0)
		return INTRUSION_MOTION_UNAVAILABLE;
	s_scored_slot = s_holding ? -1 : slot;
	if (s_holding) {
		note_previous(count, frame_no);
		return INTRUSION_MOTION_READY;
	}
	if (store_current(count, width, height, frame_no, now, cur_dx,
			  cur_dy) != 0)
		return INTRUSION_MOTION_UNAVAILABLE;
	if (*motion == 0)
		maybe_recenter_anchor(count, width, height, max_dx, max_dy);
	return INTRUSION_MOTION_READY;
}

int intrusion_motion_sample(int *motion, const alarm_region_t *regions,
			    int region_count)
{
	return intrusion_motion_sample_at(motion, regions, region_count,
					  time_mono_us());
}
