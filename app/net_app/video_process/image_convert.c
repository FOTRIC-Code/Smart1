#include "image_convert.h"
#include "rga_convert.h"

#include <setjmp.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>

int image_align16(int value)
{
	if (value <= 0)
		return 16;
	return (value + 15) & ~15;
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

int image_transform_bgr(const unsigned char *src, int width, int height,
			int flip_mode, int rotation, unsigned char *dst,
			int *out_w, int *out_h)
{
	int dw;
	int dh;

	if (!src || !dst || width <= 0 || height <= 0)
		return -1;
	if (rotation != 90 && rotation != 180 && rotation != 270)
		rotation = 0;

	dw = (rotation == 90 || rotation == 270) ? height : width;
	dh = (rotation == 90 || rotation == 270) ? width : height;
	if (flip_mode == 0 && rotation == 0) {
		memcpy(dst, src, (size_t)width * (size_t)height * 3U);
		if (out_w)
			*out_w = dw;
		if (out_h)
			*out_h = dh;
		return 0;
	}
	return rga_transform_bgr(src, width, height, dst, flip_mode, rotation,
				 out_w, out_h);
}

void image_transform_point(int src_x, int src_y, int width, int height,
			   int flip_mode, int rotation, int *out_x, int *out_y,
			   int *out_w, int *out_h)
{
	int flip_h = (flip_mode == 2 || flip_mode == 3);
	int flip_v = (flip_mode == 1 || flip_mode == 3);
	int ux;
	int uy;
	int dx;
	int dy;
	int dw;
	int dh;

	if (rotation != 90 && rotation != 180 && rotation != 270)
		rotation = 0;
	if (width <= 0 || height <= 0) {
		if (out_x)
			*out_x = 0;
		if (out_y)
			*out_y = 0;
		if (out_w)
			*out_w = 0;
		if (out_h)
			*out_h = 0;
		return;
	}

	dw = (rotation == 90 || rotation == 270) ? height : width;
	dh = (rotation == 90 || rotation == 270) ? width : height;
	if (src_x < 0)
		src_x = 0;
	if (src_y < 0)
		src_y = 0;
	if (src_x >= width)
		src_x = width - 1;
	if (src_y >= height)
		src_y = height - 1;

	ux = flip_h ? width - 1 - src_x : src_x;
	uy = flip_v ? height - 1 - src_y : src_y;
	switch (rotation) {
	case 90:
		dx = height - 1 - uy;
		dy = ux;
		break;
	case 180:
		dx = width - 1 - ux;
		dy = height - 1 - uy;
		break;
	case 270:
		dx = uy;
		dy = width - 1 - ux;
		break;
	default:
		dx = ux;
		dy = uy;
		break;
	}
	if (dx < 0)
		dx = 0;
	if (dy < 0)
		dy = 0;
	if (dx >= dw)
		dx = dw - 1;
	if (dy >= dh)
		dy = dh - 1;
	if (out_x)
		*out_x = dx;
	if (out_y)
		*out_y = dy;
	if (out_w)
		*out_w = dw;
	if (out_h)
		*out_h = dh;
}

void image_untransform_point(int dst_x, int dst_y, int width, int height,
			     int flip_mode, int rotation, int *out_x,
			     int *out_y, int *out_w, int *out_h)
{
	int flip_h = (flip_mode == 2 || flip_mode == 3);
	int flip_v = (flip_mode == 1 || flip_mode == 3);
	int ux;
	int uy;
	int sx;
	int sy;
	int dw;
	int dh;

	if (rotation != 90 && rotation != 180 && rotation != 270)
		rotation = 0;
	if (width <= 0 || height <= 0) {
		if (out_x)
			*out_x = 0;
		if (out_y)
			*out_y = 0;
		if (out_w)
			*out_w = 0;
		if (out_h)
			*out_h = 0;
		return;
	}

	dw = (rotation == 90 || rotation == 270) ? height : width;
	dh = (rotation == 90 || rotation == 270) ? width : height;
	if (dst_x < 0)
		dst_x = 0;
	if (dst_y < 0)
		dst_y = 0;
	if (dst_x >= dw)
		dst_x = dw - 1;
	if (dst_y >= dh)
		dst_y = dh - 1;

	switch (rotation) {
	case 90:
		ux = dst_y;
		uy = height - 1 - dst_x;
		break;
	case 180:
		ux = width - 1 - dst_x;
		uy = height - 1 - dst_y;
		break;
	case 270:
		ux = width - 1 - dst_y;
		uy = dst_x;
		break;
	default:
		ux = dst_x;
		uy = dst_y;
		break;
	}
	sx = flip_h ? width - 1 - ux : ux;
	sy = flip_v ? height - 1 - uy : uy;
	if (sx < 0)
		sx = 0;
	if (sy < 0)
		sy = 0;
	if (sx >= width)
		sx = width - 1;
	if (sy >= height)
		sy = height - 1;
	if (out_x)
		*out_x = sx;
	if (out_y)
		*out_y = sy;
	if (out_w)
		*out_w = dw;
	if (out_h)
		*out_h = dh;
}

/* libjpeg's default error handler exits the process; longjmp back instead. */
typedef struct {
	struct jpeg_error_mgr pub;
	jmp_buf jump;
} jpeg_throw_t;

static void jpeg_throw_exit(j_common_ptr cinfo)
{
	jpeg_throw_t *err = (jpeg_throw_t *)cinfo->err;

	(*cinfo->err->output_message)(cinfo);
	longjmp(err->jump, 1);
}

int image_bgr_to_jpeg_mem(const unsigned char *bgr, int width, int height,
			  int quality, unsigned char **out_data,
			  size_t *out_size)
{
	struct jpeg_compress_struct cinfo;
	jpeg_throw_t jerr;
	unsigned char *rgb = NULL;
	unsigned char *mem = NULL;
	unsigned long mem_size = 0;
	int ret = -1;
	int y;

	if (!bgr || width <= 0 || height <= 0 || !out_data || !out_size)
		return -1;

	cinfo.err = jpeg_std_error(&jerr.pub);
	jerr.pub.error_exit = jpeg_throw_exit;
	if (setjmp(jerr.jump)) {
		jpeg_destroy_compress(&cinfo);
		free(rgb);
		free(mem);
		return -1;
	}

	rgb = malloc((size_t)width * (size_t)height * 3U);
	if (!rgb)
		return -1;
	for (y = 0; y < height; ++y) {
		const unsigned char *src = bgr + (size_t)y * width * 3;
		unsigned char *dst = rgb + (size_t)y * width * 3;
		int x;

		for (x = 0; x < width; ++x) {
			dst[x * 3] = src[x * 3 + 2];
			dst[x * 3 + 1] = src[x * 3 + 1];
			dst[x * 3 + 2] = src[x * 3];
		}
	}

	jpeg_create_compress(&cinfo);
	jpeg_mem_dest(&cinfo, &mem, &mem_size);
	cinfo.image_width = (JDIMENSION)width;
	cinfo.image_height = (JDIMENSION)height;
	cinfo.input_components = 3;
	cinfo.in_color_space = JCS_RGB;
	jpeg_set_defaults(&cinfo);
	jpeg_set_quality(&cinfo, quality > 0 ? quality : 85, TRUE);
	jpeg_start_compress(&cinfo, TRUE);
	while (cinfo.next_scanline < cinfo.image_height) {
		JSAMPROW row = rgb +
			(size_t)cinfo.next_scanline * (size_t)width * 3U;

		jpeg_write_scanlines(&cinfo, &row, 1);
	}
	jpeg_finish_compress(&cinfo);
	jpeg_destroy_compress(&cinfo);

	free(rgb);
	*out_data = mem;
	*out_size = (size_t)mem_size;
	ret = 0;
	return ret;
}
