#include "osd_text.h"

#include "libs/unit/unit_convert.h"
#include "net_common/net_common.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OSD_REFRESH_US 1000000ULL
#define OSD_MARGIN 4
#define OSD_FONT_W 8
#define OSD_FONT_H 12
#define OSD_PAD_X 4
#define OSD_PAD_Y 3
#define OSD_LINE_GAP 2
#define OSD_DEGREE 0x7F
#define OSD_LINE_MAX 32

/* Holly stream-102 size on a 320-wide frame. Wider encodes scale it. */
#define OSD_MARK_HALF 5
#define OSD_MARK_SPAN 7
#define OSD_MARK_SCALE_MAX 4
#define OSD_MARK_W (((OSD_MARK_HALF * OSD_MARK_SCALE_MAX * 2 + 1) + 3) & ~3)
#define OSD_MARK_H (((OSD_MARK_SPAN * OSD_MARK_SCALE_MAX + 1) + 1) & ~1)

static unsigned char *s_rgba;
static int s_rgba_cap;
static int s_panel_w;
static int s_panel_h;
static int s_have_panel;
static int s_have_marks;
static int s_max_ex;
static int s_max_ey;
static int s_min_ex;
static int s_min_ey;
static int s_last_enc_w;
static int s_last_enc_h;
static uint64_t s_last_build_us;
static int s_last_unit = -1;
static char s_last_max[OSD_LINE_MAX];
static char s_last_min[OSD_LINE_MAX];
static unsigned char s_max_mark[OSD_MARK_W * OSD_MARK_H * 4];
static unsigned char s_min_mark[OSD_MARK_W * OSD_MARK_H * 4];
static int s_mark_w;
static int s_mark_h;
static int s_mark_half;
static int s_mark_span;
static int s_mark_scale;

/* 8x12, bit7 = leftmost. Covers Max/Min, digits, sign, units, degree. */
static const uint8_t *glyph_rows(int ch)
{
	static const uint8_t space[OSD_FONT_H] = { 0 };
	static const uint8_t plus[OSD_FONT_H] = {
		0x00, 0x00, 0x18, 0x18, 0x18, 0x7E, 0x18, 0x18, 0x18, 0x00, 0x00, 0x00
	};
	static const uint8_t minus[OSD_FONT_H] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	static const uint8_t dot[OSD_FONT_H] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00
	};
	static const uint8_t d0[OSD_FONT_H] = {
		0x00, 0x3C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00, 0x00
	};
	static const uint8_t d1[OSD_FONT_H] = {
		0x00, 0x18, 0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x7E, 0x00, 0x00
	};
	static const uint8_t d2[OSD_FONT_H] = {
		0x00, 0x3C, 0x66, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x66, 0x7E, 0x00, 0x00
	};
	static const uint8_t d3[OSD_FONT_H] = {
		0x00, 0x3C, 0x66, 0x06, 0x06, 0x1C, 0x06, 0x06, 0x66, 0x3C, 0x00, 0x00
	};
	static const uint8_t d4[OSD_FONT_H] = {
		0x00, 0x0C, 0x1C, 0x2C, 0x4C, 0x4C, 0x7E, 0x0C, 0x0C, 0x0C, 0x00, 0x00
	};
	static const uint8_t d5[OSD_FONT_H] = {
		0x00, 0x7E, 0x60, 0x60, 0x7C, 0x06, 0x06, 0x06, 0x66, 0x3C, 0x00, 0x00
	};
	static const uint8_t d6[OSD_FONT_H] = {
		0x00, 0x1C, 0x30, 0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x3C, 0x00, 0x00
	};
	static const uint8_t d7[OSD_FONT_H] = {
		0x00, 0x7E, 0x66, 0x06, 0x0C, 0x0C, 0x18, 0x18, 0x18, 0x18, 0x00, 0x00
	};
	static const uint8_t d8[OSD_FONT_H] = {
		0x00, 0x3C, 0x66, 0x66, 0x66, 0x3C, 0x66, 0x66, 0x66, 0x3C, 0x00, 0x00
	};
	static const uint8_t d9[OSD_FONT_H] = {
		0x00, 0x3C, 0x66, 0x66, 0x66, 0x3E, 0x06, 0x06, 0x0C, 0x38, 0x00, 0x00
	};
	static const uint8_t C[OSD_FONT_H] = {
		0x00, 0x3C, 0x66, 0x60, 0x60, 0x60, 0x60, 0x60, 0x66, 0x3C, 0x00, 0x00
	};
	static const uint8_t F[OSD_FONT_H] = {
		0x00, 0x7E, 0x60, 0x60, 0x60, 0x7C, 0x60, 0x60, 0x60, 0x60, 0x00, 0x00
	};
	static const uint8_t K[OSD_FONT_H] = {
		0x00, 0x66, 0x66, 0x6C, 0x78, 0x70, 0x78, 0x6C, 0x66, 0x66, 0x00, 0x00
	};
	static const uint8_t M[OSD_FONT_H] = {
		0x00, 0x63, 0x77, 0x7F, 0x6B, 0x63, 0x63, 0x63, 0x63, 0x63, 0x00, 0x00
	};
	static const uint8_t a[OSD_FONT_H] = {
		0x00, 0x00, 0x00, 0x3C, 0x06, 0x3E, 0x66, 0x66, 0x66, 0x3E, 0x00, 0x00
	};
	static const uint8_t i_[OSD_FONT_H] = {
		0x00, 0x18, 0x18, 0x00, 0x38, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00, 0x00
	};
	static const uint8_t n[OSD_FONT_H] = {
		0x00, 0x00, 0x00, 0x6C, 0x76, 0x66, 0x66, 0x66, 0x66, 0x66, 0x00, 0x00
	};
	static const uint8_t x[OSD_FONT_H] = {
		0x00, 0x00, 0x00, 0x66, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x66, 0x00, 0x00
	};
	static const uint8_t deg[OSD_FONT_H] = {
		0x00, 0x38, 0x44, 0x44, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	static const uint8_t *digits[] = { d0, d1, d2, d3, d4, d5, d6, d7, d8, d9 };

	if (ch >= '0' && ch <= '9')
		return digits[ch - '0'];
	switch (ch) {
	case ' ':
		return space;
	case '+':
		return plus;
	case '-':
		return minus;
	case '.':
		return dot;
	case 'C':
		return C;
	case 'F':
		return F;
	case 'K':
		return K;
	case 'M':
		return M;
	case 'a':
		return a;
	case 'i':
		return i_;
	case 'n':
		return n;
	case 'x':
		return x;
	case OSD_DEGREE:
		return deg;
	default:
		return space;
	}
}

static void format_line(char *buf, size_t n, const char *prefix, float celsius,
			int unit)
{
	float v = temp_kelvin_to_unit(celsius + 273.15f,
				      (net_enum_temp_unit_t)unit);

	if (unit == NET_TEMP_UNIT_KELVIN)
		snprintf(buf, n, "%s %.1f K", prefix, v);
	else if (unit == NET_TEMP_UNIT_FAHRENHEIT)
		snprintf(buf, n, "%s %.1f%cF", prefix, v, OSD_DEGREE);
	else
		snprintf(buf, n, "%s %.1f%cC", prefix, v, OSD_DEGREE);
}

static int text_width(const char *s)
{
	int n = 0;

	while (s && *s) {
		n += OSD_FONT_W;
		s++;
	}
	return n;
}

static int align_up(int v, int a)
{
	return (v + a - 1) & ~(a - 1);
}

static void put_px(unsigned char *px, int r, int g, int b, int a)
{
	px[0] = (unsigned char)r;
	px[1] = (unsigned char)g;
	px[2] = (unsigned char)b;
	px[3] = (unsigned char)a;
}

static void paint_text(int x0, int y0, const char *s, int spread,
		       int r, int g, int b, int a)
{
	int x = x0;

	while (s && *s) {
		const uint8_t *rows = glyph_rows((unsigned char)*s);
		int row;

		for (row = 0; row < OSD_FONT_H; ++row) {
			uint8_t bits = rows[row];
			int col;

			for (col = 0; col < OSD_FONT_W; ++col) {
				int dy;
				int dx;

				if ((bits & (uint8_t)(0x80u >> col)) == 0)
					continue;
				for (dy = -spread; dy <= spread; ++dy) {
					for (dx = -spread; dx <= spread; ++dx) {
						int px = x + col + dx;
						int py = y0 + row + dy;

						if (px < 0 || py < 0 ||
						    px >= s_panel_w ||
						    py >= s_panel_h)
							continue;
						put_px(s_rgba +
							       (py * s_panel_w + px) * 4,
						       r, g, b, a);
					}
				}
			}
		}
		x += OSD_FONT_W;
		s++;
	}
}

static int rebuild_panel(const char *max_line, const char *min_line)
{
	int text_w = text_width(max_line);
	int w1 = text_width(min_line);
	int bytes;
	int i;
	int y1;

	if (w1 > text_w)
		text_w = w1;
	s_panel_w = align_up(text_w + OSD_PAD_X * 2, 4);
	s_panel_h = align_up(OSD_PAD_Y * 2 + OSD_FONT_H * 2 + OSD_LINE_GAP, 2);
	bytes = s_panel_w * s_panel_h * 4;
	if (s_panel_w < 2 || s_panel_h < 2)
		return -1;
	if (s_rgba_cap < bytes) {
		free(s_rgba);
		s_rgba = malloc((size_t)bytes);
		s_rgba_cap = s_rgba ? bytes : 0;
		if (!s_rgba)
			return -1;
	}
	for (i = 0; i < s_panel_w * s_panel_h; ++i)
		put_px(s_rgba + i * 4, 0, 0, 0, 102);
	y1 = OSD_PAD_Y + OSD_FONT_H + OSD_LINE_GAP;
	paint_text(OSD_PAD_X, OSD_PAD_Y, max_line, 1, 0, 0, 0, 255);
	paint_text(OSD_PAD_X, y1, min_line, 1, 0, 0, 0, 255);
	paint_text(OSD_PAD_X, OSD_PAD_Y, max_line, 0, 255, 255, 255, 255);
	paint_text(OSD_PAD_X, y1, min_line, 0, 255, 255, 255, 255);
	return 0;
}

static int map_coord(int src, int src_span, int dst_span)
{
	if (src_span <= 0 || dst_span <= 0)
		return 0;
	if (src < 0)
		src = 0;
	if (src >= src_span)
		src = src_span - 1;
	return (src * dst_span + src_span / 2) / src_span;
}

static void paint_mark(unsigned char *dst, int is_max)
{
	int tip_y = is_max ? 0 : s_mark_span;
	int base_y = is_max ? s_mark_span : 0;
	int span = base_y - tip_y;
	int fill_r = is_max ? 255 : 48;
	int fill_b = is_max ? 48 : 255;
	int y0 = tip_y < base_y ? tip_y : base_y;
	int y1 = tip_y < base_y ? base_y : tip_y;
	int y;

	memset(dst, 0, (size_t)s_mark_w * s_mark_h * 4);
	if (span == 0)
		return;
	for (y = y0; y <= y1; ++y) {
		int t = y - tip_y;
		int lx = s_mark_half - s_mark_half * t / span;
		int rx = s_mark_half + s_mark_half * t / span;
		int x;

		for (x = lx; x <= rx; ++x) {
			int edge = x == lx || x == rx || y == base_y;

			if (x < 0 || x >= s_mark_w || y < 0 || y >= s_mark_h)
				continue;
			if (edge)
				put_px(dst + (y * s_mark_w + x) * 4, 255, 255, 255, 255);
			else
				put_px(dst + (y * s_mark_w + x) * 4,
				       fill_r, 48, fill_b, 255);
		}
	}
}

static void ensure_marks(int width)
{
	int scale = width / 320;

	if (scale < 1)
		scale = 1;
	if (scale > OSD_MARK_SCALE_MAX)
		scale = OSD_MARK_SCALE_MAX;
	if (scale == s_mark_scale)
		return;
	s_mark_half = OSD_MARK_HALF * scale;
	s_mark_span = OSD_MARK_SPAN * scale;
	s_mark_w = align_up(s_mark_half * 2 + 1, 4);
	s_mark_h = align_up(s_mark_span + 1, 2);
	paint_mark(s_max_mark, 1);
	paint_mark(s_min_mark, 0);
	s_mark_scale = scale;
}

static int refresh_osd(int width, int height, uint64_t now_us)
{
	net_global_temps_t temps;
	int unit;
	int sample;

	if (width < 16 || height < 16 || (width & 1) || (height & 1))
		return -1;
	ensure_marks(width);
	if (!net_common_get_global_temps(NULL)) {
		s_have_panel = 0;
		s_have_marks = 0;
		return -1;
	}

	unit = g_config.thermal.temp_unit;
	sample = !s_have_panel || unit != s_last_unit ||
		 width != s_last_enc_w || height != s_last_enc_h ||
		 (now_us - s_last_build_us) >= OSD_REFRESH_US;
	if (!sample)
		return 0;
	if (!net_common_get_global_temps(&temps) || !temps.valid ||
	    !isfinite(temps.min_c) || !isfinite(temps.max_c)) {
		s_have_panel = 0;
		s_have_marks = 0;
		return -1;
	}
	{
		char max_line[OSD_LINE_MAX];
		char min_line[OSD_LINE_MAX];

		format_line(max_line, sizeof(max_line), "Max", temps.max_c, unit);
		format_line(min_line, sizeof(min_line), "Min", temps.min_c, unit);
		if (!s_have_panel || strcmp(max_line, s_last_max) != 0 ||
		    strcmp(min_line, s_last_min) != 0) {
			if (rebuild_panel(max_line, min_line) != 0) {
				s_have_panel = 0;
				s_have_marks = 0;
				return -1;
			}
			snprintf(s_last_max, sizeof(s_last_max), "%s", max_line);
			snprintf(s_last_min, sizeof(s_last_min), "%s", min_line);
		}
	}
	if (temps.width > 0 && temps.height > 0) {
		s_max_ex = map_coord(temps.max_x, temps.width, width);
		s_max_ey = map_coord(temps.max_y, temps.height, height);
		s_min_ex = map_coord(temps.min_x, temps.width, width);
		s_min_ey = map_coord(temps.min_y, temps.height, height);
		s_have_marks = 1;
	} else {
		s_have_marks = 0;
	}
	s_last_unit = unit;
	s_last_enc_w = width;
	s_last_enc_h = height;
	s_last_build_us = now_us;
	s_have_panel = 1;
	return 0;
}

static int place_even(int origin, int span, int limit)
{
	int value = origin & ~1;

	if (value < 0)
		value = 0;
	if (value + span > limit)
		value = (limit - span) & ~1;
	if (value < 0 || value + span > limit)
		return -1;
	return value;
}

static void add_mark(struct rga_rgba_patch *out, int *n, int max_out,
		     int frame_w, int frame_h, const unsigned char *rgba,
		     int tip_x, int tip_y, int is_max)
{
	int x = place_even(tip_x - s_mark_half, s_mark_w, frame_w);
	int y = place_even(is_max ? tip_y : tip_y - s_mark_span, s_mark_h,
			   frame_h);

	if (*n >= max_out || x < 0 || y < 0)
		return;
	out[*n].rgba = rgba;
	out[*n].width = s_mark_w;
	out[*n].height = s_mark_h;
	out[*n].x = x;
	out[*n].y = y;
	(*n)++;
}

int osd_text_collect(int width, int height, uint64_t now_us,
		     struct rga_rgba_patch *out, int max_out)
{
	int n = 0;

	if (!out || max_out <= 0 || refresh_osd(width, height, now_us) != 0)
		return 0;
	if (s_have_panel && s_rgba && n < max_out) {
		out[n].rgba = s_rgba;
		out[n].width = s_panel_w;
		out[n].height = s_panel_h;
		out[n].x = OSD_MARGIN;
		out[n].y = OSD_MARGIN;
		n++;
	}
	if (s_have_marks && s_mark_scale > 0) {
		add_mark(out, &n, max_out, width, height, s_min_mark,
			 s_min_ex, s_min_ey, 0);
		add_mark(out, &n, max_out, width, height, s_max_mark,
			 s_max_ex, s_max_ey, 1);
	}
	return n;
}

void osd_text_reset(void)
{
	free(s_rgba);
	s_rgba = NULL;
	s_rgba_cap = 0;
	s_panel_w = 0;
	s_panel_h = 0;
	s_have_panel = 0;
	s_have_marks = 0;
	s_mark_w = 0;
	s_mark_h = 0;
	s_mark_half = 0;
	s_mark_span = 0;
	s_mark_scale = 0;
	s_last_enc_w = 0;
	s_last_enc_h = 0;
	s_last_build_us = 0;
	s_last_unit = -1;
	s_last_max[0] = '\0';
	s_last_min[0] = '\0';
}
