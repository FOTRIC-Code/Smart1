#include "rga_convert.h"

#include "libs/log/log.h"

#include "im2d.h"
#include "rga.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

/* RK3506 RGA2-Lite2 hardware limit. */
#define RGA_MAX_SIDE 1280

/*
 * RK3506 RGA has no MMU (rga2e_3506_data.mmu = RGA_NONE_MMU).
 * importbuffer_virtualaddr on malloc memory fails because the pages are
 * not physically contiguous. Use CMA dma-heap + importbuffer_fd instead.
 *
 * This kernel builds upstream cma_heap.c (CONFIG_DMABUF_HEAPS_CMA), whose
 * node name is the reserved-memory name: /dev/dma_heap/linux,cma.
 */
static const char *const s_heaps[] = {
	"/dev/dma_heap/linux,cma",
	"/dev/dma_heap/cma-uncached",
	"/dev/dma_heap/cma",
	"/dev/rk_dma_heap/rk-dma-heap-cma",
};

struct dma_heap_allocation_data {
	unsigned long long len;
	unsigned int fd;
	unsigned int fd_flags;
	unsigned long long heap_flags;
};

#define DMA_HEAP_IOC_MAGIC 'H'
#define DMA_HEAP_IOCTL_ALLOC                                                   \
	_IOWR(DMA_HEAP_IOC_MAGIC, 0x0, struct dma_heap_allocation_data)

#define DMA_BUF_SYNC_READ (1 << 0)
#define DMA_BUF_SYNC_WRITE (2 << 0)
#define DMA_BUF_SYNC_RW (DMA_BUF_SYNC_READ | DMA_BUF_SYNC_WRITE)
#define DMA_BUF_SYNC_START (0 << 2)
#define DMA_BUF_SYNC_END (1 << 2)

struct dma_buf_sync {
	unsigned long long flags;
};

#define DMA_BUF_BASE 'b'
#define DMA_BUF_IOCTL_SYNC _IOW(DMA_BUF_BASE, 0, struct dma_buf_sync)

struct rga_dma_buf {
	int fd;
	void *va;
	size_t size;
	rga_buffer_handle_t handle;
	int w;
	int h;
	int format;
};

static struct rga_dma_buf s_src = { .fd = -1 };
static struct rga_dma_buf s_mid = { .fd = -1 };
static struct rga_dma_buf s_dst = { .fd = -1 };
static struct rga_dma_buf s_ov = { .fd = -1 };
static struct rga_dma_buf s_bg = { .fd = -1 };
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static int s_fail_logged;
static int s_ok_i420;
static int s_ok_bgr;
static unsigned int s_fail_count;
static char s_heap_path[128];

static int aligned16(int value)
{
	return value > 0 && (value % 16) == 0;
}

static int dma_sync(int fd, unsigned long long flags)
{
	struct dma_buf_sync sync;

	if (fd < 0)
		return -1;
	memset(&sync, 0, sizeof(sync));
	sync.flags = flags;
	return ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
}

static int try_heap_path(const char *path, size_t size, struct rga_dma_buf *buf)
{
	int heap_fd;
	int prot;
	void *va;
	struct dma_heap_allocation_data data;

	heap_fd = open(path, O_RDWR | O_CLOEXEC);
	if (heap_fd < 0)
		return -1;

	memset(&data, 0, sizeof(data));
	data.len = size;
	data.fd_flags = O_CLOEXEC | O_RDWR;
	if (ioctl(heap_fd, DMA_HEAP_IOCTL_ALLOC, &data) < 0) {
		close(heap_fd);
		return -1;
	}
	close(heap_fd);

	prot = (fcntl(data.fd, F_GETFL) & O_RDWR) ? (PROT_READ | PROT_WRITE)
						  : PROT_READ;
	va = mmap(NULL, data.len, prot, MAP_SHARED, data.fd, 0);
	if (va == MAP_FAILED) {
		close(data.fd);
		return -1;
	}

	buf->fd = (int)data.fd;
	buf->va = va;
	buf->size = (size_t)data.len;
	snprintf(s_heap_path, sizeof(s_heap_path), "%s", path);
	return 0;
}

static int scan_heap_dir(const char *dir, size_t size, struct rga_dma_buf *buf)
{
	DIR *dp;
	struct dirent *de;
	char path[128];

	dp = opendir(dir);
	if (!dp)
		return -1;
	while ((de = readdir(dp)) != NULL) {
		if (de->d_name[0] == '.')
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", dir, de->d_name) >=
		    (int)sizeof(path))
			continue;
		if (try_heap_path(path, size, buf) == 0) {
			closedir(dp);
			return 0;
		}
	}
	closedir(dp);
	return -1;
}

static int dma_alloc(size_t size, struct rga_dma_buf *buf)
{
	unsigned int i;

	if (!buf || size == 0)
		return -1;
	buf->fd = -1;
	buf->va = NULL;
	buf->size = 0;
	buf->handle = 0;
	buf->w = 0;
	buf->h = 0;
	buf->format = 0;

	for (i = 0; i < sizeof(s_heaps) / sizeof(s_heaps[0]); i++) {
		if (try_heap_path(s_heaps[i], size, buf) == 0)
			return 0;
	}
	if (scan_heap_dir("/dev/dma_heap", size, buf) == 0)
		return 0;
	if (scan_heap_dir("/dev/rk_dma_heap", size, buf) == 0)
		return 0;
	return -1;
}

static void dma_release(struct rga_dma_buf *buf)
{
	if (!buf)
		return;
	if (buf->handle) {
		releasebuffer_handle(buf->handle);
		buf->handle = 0;
	}
	if (buf->va && buf->size)
		munmap(buf->va, buf->size);
	if (buf->fd >= 0)
		close(buf->fd);
	buf->va = NULL;
	buf->size = 0;
	buf->fd = -1;
	buf->w = 0;
	buf->h = 0;
	buf->format = 0;
}

static void release_buffers(void)
{
	dma_release(&s_src);
	dma_release(&s_mid);
	dma_release(&s_dst);
	dma_release(&s_ov);
	dma_release(&s_bg);
}

static size_t frame_bytes(int w, int h, int format)
{
	if (format == RK_FORMAT_YCbCr_420_P)
		return (size_t)w * (size_t)h * 3U / 2U;
	if (format == RK_FORMAT_RGBA_8888 || format == RK_FORMAT_BGRA_8888)
		return (size_t)w * (size_t)h * 4U;
	return (size_t)w * (size_t)h * 3U;
}

static int import_one(struct rga_dma_buf *buf, int w, int h, int format)
{
	im_handle_param_t param;

	memset(&param, 0, sizeof(param));
	param.width = (uint32_t)w;
	param.height = (uint32_t)h;
	param.format = (uint32_t)format;
	buf->handle = importbuffer_fd(buf->fd, &param);
	return buf->handle ? 0 : -1;
}

/* Keep the CMA mapping when the next job is smaller. Reimport on size or format change. */
static int bind_buf(struct rga_dma_buf *buf, int w, int h, int format)
{
	size_t need = frame_bytes(w, h, format);

	if (buf->handle && buf->w == w && buf->h == h && buf->format == format &&
	    buf->size >= need)
		return 0;
	if (buf->handle) {
		releasebuffer_handle(buf->handle);
		buf->handle = 0;
	}
	if (buf->fd < 0 || buf->size < need) {
		dma_release(buf);
		if (dma_alloc(need, buf) != 0)
			return -1;
	}
	if (import_one(buf, w, h, format) != 0)
		return -1;
	buf->w = w;
	buf->h = h;
	buf->format = format;
	return 0;
}

static int usage_from_transform(int flip_mode, int rotation)
{
	int usage = IM_SYNC;

	switch (rotation) {
	case 90:
		usage |= IM_HAL_TRANSFORM_ROT_90;
		break;
	case 180:
		usage |= IM_HAL_TRANSFORM_ROT_180;
		break;
	case 270:
		usage |= IM_HAL_TRANSFORM_ROT_270;
		break;
	default:
		break;
	}
	if (flip_mode == 1)
		usage |= IM_HAL_TRANSFORM_FLIP_V;
	else if (flip_mode == 2)
		usage |= IM_HAL_TRANSFORM_FLIP_H;
	else if (flip_mode == 3)
		usage |= IM_HAL_TRANSFORM_FLIP_H_V;
	return usage;
}

static int geometry_ok(int w, int h)
{
	return aligned16(w) && aligned16(h) && w <= RGA_MAX_SIDE &&
	       h <= RGA_MAX_SIDE;
}

/* Caller holds s_lock. Buffers are already bound. CPU source may be NULL when
 * the pixels already sit in src->va from a previous pass. */
static int rga_blit(struct rga_dma_buf *src_buf, int src_w, int src_h,
		    const unsigned char *src_cpu, struct rga_dma_buf *dst_buf,
		    int dst_w, int dst_h, unsigned char *dst_cpu, int dst_format,
		    int flip_mode, int rotation)
{
	rga_buffer_t src;
	rga_buffer_t dst;
	rga_buffer_t pat;
	im_rect srect;
	im_rect drect;
	im_rect prect;
	int usage;
	IM_STATUS status;

	if (src_cpu) {
		dma_sync(src_buf->fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW);
		memcpy(src_buf->va, src_cpu, frame_bytes(src_w, src_h, src_buf->format));
		dma_sync(src_buf->fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW);
	}

	memset(&pat, 0, sizeof(pat));
	memset(&srect, 0, sizeof(srect));
	memset(&drect, 0, sizeof(drect));
	memset(&prect, 0, sizeof(prect));
	src = wrapbuffer_handle_t(src_buf->handle, src_w, src_h, src_w, src_h,
				  src_buf->format);
	dst = wrapbuffer_handle_t(dst_buf->handle, dst_w, dst_h, dst_w, dst_h,
				  dst_buf->format);
	if (dst_format == RK_FORMAT_YCbCr_420_P)
		imsetColorSpace(&dst, IM_RGB_TO_YUV_BT601_LIMIT);

	srect.x = 0;
	srect.y = 0;
	srect.width = src_w;
	srect.height = src_h;
	drect.x = 0;
	drect.y = 0;
	drect.width = dst_w;
	drect.height = dst_h;
	usage = usage_from_transform(flip_mode, rotation);

	/* Drop dirty CPU lines (allocation zeros) before the device writes. */
	dma_sync(dst_buf->fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);

	status = imcheck_t(src, dst, pat, srect, drect, prect, usage);
	if (status != IM_STATUS_NOERROR) {
		s_fail_count++;
		if (!s_fail_logged) {
			s_fail_logged = 1;
			LOGE("[RGA] imcheck %s (%dx%d -> %dx%d)",
			     imStrError_t(status), src_w, src_h, dst_w, dst_h);
		}
		return -1;
	}

	status = improcess(src, dst, pat, srect, drect, prect, usage);
	if (status != IM_STATUS_SUCCESS && status != IM_STATUS_NOERROR) {
		s_fail_count++;
		if (!s_fail_logged) {
			s_fail_logged = 1;
			LOGE("[RGA] improcess %s fails=%u (%dx%d -> %dx%d)",
			     imStrError_t(status), s_fail_count, src_w, src_h,
			     dst_w, dst_h);
		}
		return -1;
	}

	if (dst_cpu) {
		dma_sync(dst_buf->fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
		memcpy(dst_cpu, dst_buf->va, frame_bytes(dst_w, dst_h, dst_format));
		dma_sync(dst_buf->fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
	}
	return 0;
}

static void output_size(int width, int height, int rotation, int *out_w, int *out_h)
{
	int dw = (rotation == 90 || rotation == 270) ? height : width;
	int dh = (rotation == 90 || rotation == 270) ? width : height;

	if (out_w)
		*out_w = dw;
	if (out_h)
		*out_h = dh;
}

static int even_dim(int value)
{
	return value & ~1;
}

static void copy_dst_i420(unsigned char *i420, int dst_w, int dst_h)
{
	dma_sync(s_dst.fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
	memcpy(i420, s_dst.va, frame_bytes(dst_w, dst_h, RK_FORMAT_YCbCr_420_P));
	dma_sync(s_dst.fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
}

static IM_STATUS rect_job(rga_buffer_t src, rga_buffer_t dst, im_rect srect,
			  im_rect drect, int usage, int check_only)
{
	rga_buffer_t pat;
	im_rect prect;

	memset(&pat, 0, sizeof(pat));
	memset(&prect, 0, sizeof(prect));
	if (check_only)
		return imcheck_t(src, dst, pat, srect, drect, prect, usage);
	return improcess(src, dst, pat, srect, drect, prect, usage);
}

/* RK3506 drops per-pixel alpha when RGBA is blended straight onto I420.
 * Lift the destination rectangle to RGBA, blend there, then write it back. */
static int overlay_one(int dst_w, int dst_h, int x, int y, int w, int h,
		       const unsigned char *rgba, int check_only)
{
	rga_buffer_t yuv;
	rga_buffer_t bg;
	rga_buffer_t ov;
	im_rect full;
	im_rect local;
	int copy_usage = IM_SYNC;
	int blend_usage = IM_SYNC | IM_ALPHA_BLEND_SRC_OVER | IM_ALPHA_BLEND_PRE_MUL;
	IM_STATUS status;

	if (bind_buf(&s_bg, w, h, RK_FORMAT_RGBA_8888) != 0 ||
	    bind_buf(&s_ov, w, h, RK_FORMAT_RGBA_8888) != 0)
		return IM_STATUS_OUT_OF_MEMORY;
	if (!check_only) {
		dma_sync(s_ov.fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW);
		memcpy(s_ov.va, rgba, (size_t)w * (size_t)h * 4U);
		dma_sync(s_ov.fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW);
	}

	yuv = wrapbuffer_handle_t(s_dst.handle, dst_w, dst_h, dst_w, dst_h,
				  RK_FORMAT_YCbCr_420_P);
	bg = wrapbuffer_handle_t(s_bg.handle, w, h, w, h, RK_FORMAT_RGBA_8888);
	ov = wrapbuffer_handle_t(s_ov.handle, w, h, w, h, RK_FORMAT_RGBA_8888);
	imsetOpacity(&yuv, 0xff);
	imsetOpacity(&bg, 0xff);
	imsetOpacity(&ov, 0xff);

	memset(&full, 0, sizeof(full));
	memset(&local, 0, sizeof(local));
	full.x = x;
	full.y = y;
	full.width = w;
	full.height = h;
	local.width = w;
	local.height = h;

	imsetColorSpace(&yuv, IM_YUV_TO_RGB_BT601_LIMIT);
	status = rect_job(yuv, bg, full, local, copy_usage, check_only);
	if (status != IM_STATUS_NOERROR && status != IM_STATUS_SUCCESS)
		return (int)status;

	status = rect_job(ov, bg, local, local, blend_usage, check_only);
	if (status != IM_STATUS_NOERROR && status != IM_STATUS_SUCCESS)
		return (int)status;

	imsetColorSpace(&yuv, IM_RGB_TO_YUV_BT601_LIMIT);
	status = rect_job(bg, yuv, local, full, copy_usage, check_only);
	if (status != IM_STATUS_NOERROR && status != IM_STATUS_SUCCESS)
		return (int)status;
	return 0;
}

/* Caller holds s_lock. I420 is already in s_dst. Returns 0 when every patch
 * that fits was blended. Returns 1 when the hardware blend cannot run and
 * s_dst is still the plain frame. */
static int overlay_patches(int dst_w, int dst_h,
			   const struct rga_rgba_patch *patches, int count)
{
	int i;
	int fitted = 0;
	static int logged_ok;
	static int logged_fail;

	if (!patches || count <= 0)
		return 0;

	for (i = 0; i < count; ++i) {
		const struct rga_rgba_patch *p = &patches[i];
		int x = even_dim(p->x);
		int y = even_dim(p->y);
		int w = even_dim(p->width);
		int h = even_dim(p->height);
		int status;

		if (!p->rgba || w < 2 || h < 2 || (w & 3) || x < 0 || y < 0 ||
		    x + w > dst_w || y + h > dst_h)
			continue;
		status = overlay_one(dst_w, dst_h, x, y, w, h, p->rgba, 1);
		if (status != 0) {
			if (!logged_fail) {
				logged_fail = 1;
				LOGW("[RGA] OSD blend unavailable: %s",
				     imStrError_t((IM_STATUS)status));
			}
			return 1;
		}
		fitted++;
	}
	if (fitted == 0)
		return 0;

	for (i = 0; i < count; ++i) {
		const struct rga_rgba_patch *p = &patches[i];
		int x = even_dim(p->x);
		int y = even_dim(p->y);
		int w = even_dim(p->width);
		int h = even_dim(p->height);
		int status;

		if (!p->rgba || w < 2 || h < 2 || (w & 3) || x < 0 || y < 0 ||
		    x + w > dst_w || y + h > dst_h)
			continue;
		status = overlay_one(dst_w, dst_h, x, y, w, h, p->rgba, 0);
		if (status != 0) {
			if (!logged_fail) {
				logged_fail = 1;
				LOGW("[RGA] OSD blend failed: %s",
				     imStrError_t((IM_STATUS)status));
			}
			return 0;
		}
	}
	if (!logged_ok) {
		logged_ok = 1;
		LOGI("[RGA] OSD blend on I420 (%d patch)", fitted);
	}
	return 0;
}

static int convert_i420(const unsigned char *bgr, int src_w, int src_h,
			unsigned char *i420, int dst_w, int dst_h,
			int flip_mode, int rotation,
			const struct rga_rgba_patch *patches, int count,
			int *cpu_osd)
{
	int rc;
	int fallback = 0;

	if (cpu_osd)
		*cpu_osd = 0;
	if (!bgr || !i420 || !geometry_ok(src_w, src_h) ||
	    !geometry_ok(dst_w, dst_h))
		return -1;

	pthread_mutex_lock(&s_lock);
	if (bind_buf(&s_src, src_w, src_h, RK_FORMAT_BGR_888) != 0 ||
	    bind_buf(&s_dst, dst_w, dst_h, RK_FORMAT_YCbCr_420_P) != 0) {
		s_fail_count++;
		if (!s_fail_logged) {
			s_fail_logged = 1;
			LOGE("[RGA] dma-heap alloc failed (%s); ls /dev/dma_heap",
			     strerror(errno));
		}
		rc = -1;
		goto out;
	}
	rc = rga_blit(&s_src, src_w, src_h, bgr, &s_dst, dst_w, dst_h, NULL,
		      RK_FORMAT_YCbCr_420_P, flip_mode, rotation);
	if (rc != 0)
		goto out;
	if (!s_ok_i420) {
		s_ok_i420 = 1;
		LOGI("[RGA] BGR->I420 %dx%d -> %dx%d via %s", src_w, src_h,
		     dst_w, dst_h, s_heap_path[0] ? s_heap_path : "dma-heap");
	}
	fallback = overlay_patches(dst_w, dst_h, patches, count);
	copy_dst_i420(i420, dst_w, dst_h);
	if (cpu_osd)
		*cpu_osd = fallback;
out:
	pthread_mutex_unlock(&s_lock);
	return rc;
}

int rga_convert_bgr_to_i420(const unsigned char *bgr, int src_w, int src_h,
			    unsigned char *i420, int dst_w, int dst_h,
			    int flip_mode, int rotation)
{
	return convert_i420(bgr, src_w, src_h, i420, dst_w, dst_h, flip_mode,
			    rotation, NULL, 0, NULL);
}

int rga_convert_bgr_to_i420_osd(const unsigned char *bgr, int src_w, int src_h,
				unsigned char *i420, int dst_w, int dst_h,
				int flip_mode, int rotation,
				const struct rga_rgba_patch *patches, int count,
				int *cpu_osd)
{
	return convert_i420(bgr, src_w, src_h, i420, dst_w, dst_h, flip_mode,
			    rotation, patches, count, cpu_osd);
}

int rga_transform_bgr(const unsigned char *src, int width, int height,
		      unsigned char *dst, int flip_mode, int rotation,
		      int *out_w, int *out_h)
{
	int dw;
	int dh;
	int rc;

	if (rotation != 90 && rotation != 180 && rotation != 270)
		rotation = 0;
	if (flip_mode != 1 && flip_mode != 2 && flip_mode != 3)
		flip_mode = 0;
	if (!src || !dst || !geometry_ok(width, height))
		return -1;

	dw = (rotation == 90 || rotation == 270) ? height : width;
	dh = (rotation == 90 || rotation == 270) ? width : height;
	if (!geometry_ok(dw, dh))
		return -1;

	pthread_mutex_lock(&s_lock);
	if (bind_buf(&s_src, width, height, RK_FORMAT_BGR_888) != 0 ||
	    bind_buf(&s_dst, dw, dh, RK_FORMAT_BGR_888) != 0) {
		s_fail_count++;
		if (!s_fail_logged) {
			s_fail_logged = 1;
			LOGE("[RGA] dma-heap alloc failed (%s); ls /dev/dma_heap",
			     strerror(errno));
		}
		rc = -1;
		goto out;
	}

	/*
	 * image_transform_bgr flips first, then rotates. RGA applies both
	 * flags in one pass with the other order, which would move alarm
	 * markers off the pixels. Two passes keep the CPU order.
	 */
	if (flip_mode != 0 && rotation != 0) {
		if (bind_buf(&s_mid, width, height, RK_FORMAT_BGR_888) != 0) {
			rc = -1;
			goto out;
		}
		rc = rga_blit(&s_src, width, height, src, &s_mid, width, height,
			      NULL, RK_FORMAT_BGR_888, flip_mode, 0);
		if (rc == 0)
			rc = rga_blit(&s_mid, width, height, NULL, &s_dst, dw,
				      dh, dst, RK_FORMAT_BGR_888, 0, rotation);
	} else {
		rc = rga_blit(&s_src, width, height, src, &s_dst, dw, dh, dst,
			      RK_FORMAT_BGR_888, flip_mode, rotation);
	}
	if (rc == 0) {
		output_size(width, height, rotation, out_w, out_h);
		if (!s_ok_bgr) {
			s_ok_bgr = 1;
			LOGI("[RGA] BGR transform flip=%d rot=%d %dx%d -> %dx%d via %s",
			     flip_mode, rotation, width, height, dw, dh,
			     s_heap_path[0] ? s_heap_path : "dma-heap");
		}
	}
out:
	pthread_mutex_unlock(&s_lock);
	return rc;
}

void rga_convert_reset(void)
{
	pthread_mutex_lock(&s_lock);
	release_buffers();
	s_fail_logged = 0;
	s_ok_i420 = 0;
	s_ok_bgr = 0;
	s_fail_count = 0;
	s_heap_path[0] = '\0';
	pthread_mutex_unlock(&s_lock);
}
