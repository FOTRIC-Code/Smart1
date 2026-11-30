#ifndef EMK_OSD_INTERNAL_H
#define EMK_OSD_INTERNAL_H

#include "emk/emk_osd.h"

#include <stddef.h>
#include <stdint.h>

/* 叠加图层快照（由双缓冲保护，工作线程只读当前活动槽位） */
typedef struct emk_osd_plane_buf {
    int enable;
    int x;
    int y;
    int width;
    int height;
    uint32_t seq;         /* 每次图层像素或位置更新递增，供硬件后端跳过重复上传 */
    size_t cap;
    uint8_t *pixels;      /* 紧凑 BGRA8888 (小端 0xAARRGGBB)，size = width * height * 4 */
} emk_osd_plane_buf;

/* 编码产出回调：后端每编出一帧 Annex-B 调用一次，推入会话待取走队列 */
typedef void (*emk_osd_emit_fn)(void *emit_user, emk_codec codec, int keyframe,
                                int64_t pts_ms, const uint8_t *data, size_t size,
                                int width, int height, int reconfigured);

/* 内部硬件后端抽象虚表：保证未来接入海思/星宸/联咏硬件后端时公开头文件零改动 */
typedef struct emk_osd_backend_ops {
    const char *name;
    emk_osd_backend id;
    int (*probe)(emk_osd_caps *caps);
    int (*open)(const emk_osd_config *cfg, void **out_ctx, char *err_buf, size_t err_cap);
    void (*close)(void *ctx);
    int (*process_au)(void *ctx, const emk_frame *in, int force_idr,
                      const emk_osd_plane_buf *plane,
                      emk_osd_emit_fn emit, void *emit_user,
                      char *err_buf, size_t err_cap);
} emk_osd_backend_ops;

/* RK3588 MPP + RGA 硬件后端（Linux AArch64 有效，其它平台返回不可用） */
extern const emk_osd_backend_ops g_emk_osd_rk_ops;

/* 外部标准 .ttf 字体引用管理与 UTF-8 抗锯齿渲染（库内不内置非 ASCII 字库） */
emk_osd_font *emk_osd_font_retain(emk_osd_font *font);
uint32_t      emk_osd_font_id(const emk_osd_font *font);

int emk_osd_text_measure(emk_osd_font *font, const char *utf8_text,
                         int scale, int *out_w, int *out_h);
int emk_osd_text_render(emk_osd_font *font, const char *utf8_text,
                        int scale, uint32_t fg_argb, uint32_t bg_argb,
                        uint8_t *dst_bgra, int dst_w, int dst_h, int dst_stride);

/* 扫描 Annex-B 是否包含 IDR/IRAP 关键帧，以及是否携带参数集 */
int emk_osd_annexb_is_key(emk_codec codec, const uint8_t *data, size_t len);
int emk_osd_annexb_has_param_sets(emk_codec codec, const uint8_t *data, size_t len);

void emk_osd_logf(const emk_osd_config *cfg, int level, const char *fmt, ...);

#endif /* EMK_OSD_INTERNAL_H */
