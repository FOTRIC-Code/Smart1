#ifndef NET_APP_IMAGE_CONVERT_H
#define NET_APP_IMAGE_CONVERT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int image_align16(int value);
/* Map a coordinate from src_span to dst_span (OSD / region overlay). */
int image_map_coord(int src, int src_span, int dst_span);
/*
 * Flip then rotate via RGA. flip_mode: net_enum_image_flip_mode_t
 * (1=up-down, 2=left-right, 3=center). rotation: 0/90/180/270.
 * dst must hold width*height*3 bytes; out dims swap on 90/270.
 * Returns 0 on success.
 */
int image_transform_bgr(const unsigned char *src, int width, int height,
			int flip_mode, int rotation, unsigned char *dst,
			int *out_w, int *out_h);
/* Same flip-then-rotate as image_transform_bgr, for a single pixel. */
void image_transform_point(int src_x, int src_y, int width, int height,
			   int flip_mode, int rotation, int *out_x, int *out_y,
			   int *out_w, int *out_h);
/* Inverse of image_transform_point: preview pixel -> raw sensor pixel. */
void image_untransform_point(int dst_x, int dst_y, int width, int height,
			     int flip_mode, int rotation, int *out_x,
			     int *out_y, int *out_w, int *out_h);
/* Encodes BGR as JPEG into a malloc'd buffer; caller frees *out_data. */
int image_bgr_to_jpeg_mem(const unsigned char *bgr, int width, int height,
			  int quality, unsigned char **out_data,
			  size_t *out_size);

#ifdef __cplusplus
}
#endif

#endif
