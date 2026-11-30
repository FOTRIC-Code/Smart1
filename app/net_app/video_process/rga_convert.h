#ifndef NET_APP_RGA_CONVERT_H
#define NET_APP_RGA_CONVERT_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * One-shot BGR to I420 via RGA2: crop (full frame), scale, optional
 * flip-then-rotate, colour convert. Width/height must be 16-aligned and
 * within the RK3506 RGA2-Lite2 1280x1280 cap.
 *
 * RK3506 RGA has no MMU, so this path uses CMA dma-heap + importbuffer_fd
 * rather than importbuffer_virtualaddr on malloc memory.
 *
 * flip_mode: 0=none, 1=up-down, 2=left-right, 3=center (same as
 * image_transform_bgr). rotation: 0/90/180/270 clockwise.
 *
 * Returns 0 on hardware success. On failure the destination is untouched.
 */
int rga_convert_bgr_to_i420(const unsigned char *bgr, int src_w, int src_h,
			    unsigned char *i420, int dst_w, int dst_h,
			    int flip_mode, int rotation);

/* Straight-alpha RGBA8888 patch blended onto the I420 result. */
struct rga_rgba_patch {
	const unsigned char *rgba;
	int width;
	int height;
	int x;
	int y;
};

/*
 * Same convert as rga_convert_bgr_to_i420, then SRC_OVER each patch.
 * *cpu_osd is 1 when the blend is unavailable and the I420 is still clean,
 * so the caller can draw the same patches on the CPU.
 */
int rga_convert_bgr_to_i420_osd(const unsigned char *bgr, int src_w, int src_h,
				unsigned char *i420, int dst_w, int dst_h,
				int flip_mode, int rotation,
				const struct rga_rgba_patch *patches, int count,
				int *cpu_osd);

/*
 * Flip then rotate one BGR frame, matching image_transform_bgr.
 * flip_mode and rotation use the same values as that function.
 * On success writes dst and the output size. On failure dst is untouched.
 */
int rga_transform_bgr(const unsigned char *src, int width, int height,
		      unsigned char *dst, int flip_mode, int rotation,
		      int *out_w, int *out_h);
void rga_convert_reset(void);

#ifdef __cplusplus
}
#endif

#endif
