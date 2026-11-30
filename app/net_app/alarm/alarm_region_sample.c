#include "alarm_region_sample.h"

#include "thermal/thermal_data_provider.h"
#include "video_process/image_convert.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static uint16_t *s_raw;
static size_t s_raw_cap;

static int copy_latest_raw(size_t *count, int *width, int *height)
{
	unsigned int frame_no = 0;

	if (thermal_copy_latest_raw(s_raw, s_raw_cap, count, width, height,
				    &frame_no) == 0)
		return 0;
	if (*count == 0 || *count <= s_raw_cap)
		return -1;

	{
		uint16_t *grown = realloc(s_raw, *count * sizeof(*s_raw));

		if (!grown)
			return -1;
		s_raw = grown;
		s_raw_cap = *count;
	}
	return thermal_copy_latest_raw(s_raw, s_raw_cap, count, width, height,
				       &frame_no);
}

int alarm_map_regions_to_raw(const alarm_region_t *in, int in_count,
			     int raw_w, int raw_h, alarm_region_t *out,
			     int *out_count)
{
	int preview_w;
	int preview_h;
	int enc_w = 0;
	int enc_h = 0;
	int n = in_count;
	int written = 0;
	int i;
	int p;
	int flip;
	int rotation;

	if (!out || !out_count)
		return -1;
	memset(out, 0, sizeof(alarm_region_t) * NET_MAX_ALARM_REGIONS);
	*out_count = 0;
	if (raw_w <= 0 || raw_h <= 0)
		return -1;
	if (!in || n <= 0)
		return 0;
	if (n > NET_MAX_ALARM_REGIONS)
		n = NET_MAX_ALARM_REGIONS;

	flip = g_config.image.flip_mode;
	rotation = g_config.image.rotation;
	preview_w = (rotation == 90 || rotation == 270) ? raw_h : raw_w;
	preview_h = (rotation == 90 || rotation == 270) ? raw_w : raw_h;
	enc_w = image_align16(preview_w);
	enc_h = image_align16(preview_h);
	if (enc_w <= 0 || enc_h <= 0) {
		enc_w = preview_w;
		enc_h = preview_h;
	}

	for (i = 0; i < n; ++i) {
		if (!net_alarm_region_usable(&in[i]))
			continue;
		out[written].id = in[i].id;
		out[written].point_count = in[i].point_count;
		for (p = 0; p < in[i].point_count; ++p) {
			int px = image_map_coord(in[i].points[p].x, enc_w,
						 preview_w);
			int py = image_map_coord(in[i].points[p].y, enc_h,
						 preview_h);
			int rx = 0;
			int ry = 0;

			image_untransform_point(px, py, raw_w, raw_h, flip,
						rotation, &rx, &ry, NULL, NULL);
			out[written].points[p].x = (uint16_t)rx;
			out[written].points[p].y = (uint16_t)ry;
		}
		written++;
	}
	*out_count = written;
	return 0;
}

static int region_max_ad(const uint16_t *raw, int width, int height,
			 const alarm_region_t *raw_regions, int raw_count,
			 uint16_t *max_ad)
{
	int min_x = width;
	int min_y = height;
	int max_x = -1;
	int max_y = -1;
	int r;
	int y;
	int x;
	int any = 0;
	uint16_t peak = 0;

	if (!raw || !raw_regions || !max_ad || width <= 0 || height <= 0 ||
	    raw_count <= 0)
		return -1;
	for (r = 0; r < raw_count; ++r) {
		int p;

		for (p = 0; p < raw_regions[r].point_count; ++p) {
			x = raw_regions[r].points[p].x;
			y = raw_regions[r].points[p].y;
			if (x < min_x)
				min_x = x;
			if (y < min_y)
				min_y = y;
			if (x > max_x)
				max_x = x;
			if (y > max_y)
				max_y = y;
		}
	}
	if (min_x < 0)
		min_x = 0;
	if (min_y < 0)
		min_y = 0;
	if (max_x >= width)
		max_x = width - 1;
	if (max_y >= height)
		max_y = height - 1;
	if (min_x > max_x || min_y > max_y)
		return -1;

	for (y = min_y; y <= max_y; ++y) {
		for (x = min_x; x <= max_x; ++x) {
			uint16_t ad;

			if (!net_point_in_regions(x, y, raw_regions, raw_count))
				continue;
			ad = raw[(size_t)y * (size_t)width + (size_t)x];
			if (!any || ad > peak) {
				peak = ad;
				any = 1;
			}
		}
	}
	if (!any)
		return -1;
	*max_ad = peak;
	return 0;
}

int alarm_region_max_temp(const alarm_region_t *regions, int region_count,
			  float *temp_celsius)
{
	size_t count = 0;
	int width = 0;
	int height = 0;
	alarm_region_t raw_regions[NET_MAX_ALARM_REGIONS];
	int raw_count = 0;
	uint16_t max_ad = 0;

	if (!temp_celsius)
		return -1;
	if (net_alarm_region_count_usable(regions, region_count) <= 0)
		return -1;
	if (copy_latest_raw(&count, &width, &height) != 0 || count == 0)
		return -1;
	if ((size_t)width * (size_t)height > count)
		return -1;
	if (alarm_map_regions_to_raw(regions, region_count, width, height,
				     raw_regions, &raw_count) != 0 ||
	    raw_count <= 0)
		return -1;
	if (region_max_ad(s_raw, width, height, raw_regions, raw_count,
			  &max_ad) != 0)
		return -1;
	return thermal_ad_to_celsius(max_ad, temp_celsius);
}
