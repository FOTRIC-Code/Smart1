/*
 * osd_rk_mpp.c - 瑞芯微 RK3588 (RKVDEC + RGA2 + RKVENC) 纯硬件解码/叠加/编码后端
 *
 * 严格约束：
 *   1. 不在 DT_NEEDED 中链接 librockchip_mpp.so / librga.so，运行期按序 dlopen 系统库。
 *   2. 绝不在解码器 DPB 参考帧上原地叠加，使用独立 DRM dma-buf 作为 RGA2 合成与编码输入，
 *      全程 dma-buf fd 硬件直通，零 CPU 整帧拷贝，且杜绝运动画面文字残影。
 *   3. 宽或高超过 RGA2 输出上限 4096 时立即报错返回，无任何软解/软编兜底。
 */
#include "osd_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) && (defined(__aarch64__) || defined(__arm__))

#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>

/* ---------------- 编译期系统头或经 R6S 实机校验的最小 C ABI 声明 ---------------- */

#if defined(EMK_HAVE_RK_MPI_H)
#include <rockchip/mpp_buffer.h>
#include <rockchip/mpp_frame.h>
#include <rockchip/mpp_packet.h>
#include <rockchip/rk_mpi.h>
#include <rockchip/rk_venc_cfg.h>
#include <rockchip/rk_venc_cmd.h>
#include <rockchip/rk_venc_rc.h>
#else
typedef int32_t RK_S32;
typedef uint32_t RK_U32;
typedef int64_t RK_S64;
typedef int32_t MPP_RET;
typedef void *MppCtx;
typedef void *MppParam;
typedef void *MppPacket;
typedef void *MppFrame;
typedef void *MppBuffer;
typedef void *MppBufferGroup;
typedef void *MppTask;
typedef void *MppEncCfg;

typedef enum { MPP_CTX_DEC = 0, MPP_CTX_ENC = 1 } MppCtxType;
typedef enum { MPP_VIDEO_CodingAVC = 7, MPP_VIDEO_CodingHEVC = 16777220 } MppCodingType;
typedef enum { MPP_PORT_INPUT = 0, MPP_PORT_OUTPUT = 1 } MppPortType;
typedef enum { MPP_POLL_NON_BLOCK = 0, MPP_POLL_BLOCK = -1 } MppPollType;
typedef enum { MPP_BUFFER_TYPE_NORMAL = 0, MPP_BUFFER_TYPE_ION = 1, MPP_BUFFER_TYPE_DRM = 3, MPP_BUFFER_TYPE_DMA_HEAP = 4 } MppBufferType;
typedef enum { MPP_BUFFER_INTERNAL = 0, MPP_BUFFER_EXTERNAL = 1 } MppBufferMode;
typedef int MppFrameFormat;

#define MPP_FMT_YUV420SP             0
#define MPP_FRAME_FMT_MASK           0x000fffff
#define MPP_BUFFER_FLAGS_DMA32       0x00200000
#define MPP_ENC_RC_MODE_CBR          1
#define MPP_ENC_HEADER_MODE_EACH_IDR 1
#define MPP_SET_INPUT_TIMEOUT        0x00200006
#define MPP_SET_OUTPUT_TIMEOUT       0x00200007
#define MPP_DEC_SET_EXT_BUF_GROUP    0x00310002
#define MPP_DEC_SET_INFO_CHANGE_READY 0x00310003
#define MPP_DEC_SET_PARSER_SPLIT_MODE 0x00310005
#define MPP_DEC_SET_OUTPUT_FORMAT    0x00310008
#define MPP_DEC_SET_IMMEDIATE_OUT    0x0031000c
#define MPP_ENC_SET_CFG              0x00320001
#define MPP_ENC_GET_CFG              0x00320002
#define MPP_ENC_SET_IDR_FRAME        0x00320009
#define MPP_ENC_GET_HDR_SYNC         0x0032000d
#define MPP_ENC_SET_HEADER_MODE      0x00328001

typedef uint32_t MpiCmd;
typedef struct MppApi_t {
    RK_U32 size;
    RK_U32 version;
    MPP_RET (*decode)(MppCtx ctx, MppPacket packet, MppFrame *frame);
    MPP_RET (*decode_put_packet)(MppCtx ctx, MppPacket packet);
    MPP_RET (*decode_get_frame)(MppCtx ctx, MppFrame *frame);
    MPP_RET (*encode)(MppCtx ctx, MppFrame frame, MppPacket *packet);
    MPP_RET (*encode_put_frame)(MppCtx ctx, MppFrame frame);
    MPP_RET (*encode_get_packet)(MppCtx ctx, MppPacket *packet);
    MPP_RET (*isp)(MppCtx ctx, MppFrame dst, MppFrame src);
    MPP_RET (*isp_put_frame)(MppCtx ctx, MppFrame frame);
    MPP_RET (*isp_get_frame)(MppCtx ctx, MppFrame *frame);
    MPP_RET (*poll)(MppCtx ctx, MppPortType type, MppPollType timeout);
    MPP_RET (*dequeue)(MppCtx ctx, MppPortType type, MppTask *task);
    MPP_RET (*enqueue)(MppCtx ctx, MppPortType type, MppTask task);
    MPP_RET (*reset)(MppCtx ctx);
    MPP_RET (*control)(MppCtx ctx, MpiCmd cmd, MppParam param);
    RK_U32 reserv[16];
} MppApi;
#endif

#if defined(EMK_HAVE_RGA_IM2D_H)
#include <rga/im2d.h>
#include <rga/rga.h>
#else
typedef uint32_t rga_buffer_handle_t;
typedef int IM_STATUS;

#define IM_STATUS_NOERROR            2
#define IM_STATUS_SUCCESS            1
#define IM_ALPHA_BLEND_SRC_OVER      (1 << 6)
#define IM_SYNC                      (1 << 19)
#define IM_RGB_TO_YUV_BT601_LIMIT    (2 << 2)
#define IM_CONFIG_SCHEDULER_CORE     0
#define IM_SCHEDULER_RGA2_CORE0      (1 << 2)
#define RK_FORMAT_BGRA_8888          (0x3 << 8)
#define RK_FORMAT_YCbCr_420_SP       (0xa << 8)

typedef struct {
    int x;
    int y;
    int width;
    int height;
} im_rect;

typedef struct {
    int max;
    int min;
} im_colorkey_range;

typedef struct {
    int scale_r, scale_g, scale_b;
    int offset_r, offset_g, offset_b;
} im_nn_t;

typedef struct {
    void *vir_addr;
    void *phy_addr;
    int fd;
    int width;
    int height;
    int wstride;
    int hstride;
    int format;
    int color_space_mode;
    union {
        int global_alpha;
        struct { uint16_t alpha0; uint16_t alpha1; } alpha_bit;
    };
    int rd_mode;
    int color;
    im_colorkey_range colorkey_range;
    im_nn_t nn;
    int rop_code;
    rga_buffer_handle_t handle;
} rga_buffer_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t format;
} im_handle_param_t;
#endif

/* ---------------- dlopen 符号绑定表 ---------------- */

typedef struct rk_syms {
    void *mpp_dl;
    void *rga_dl;
    char mpp_path[128];
    char rga_path[128];

    /* MPP 核心与上下文 */
    MPP_RET (*mpp_create)(MppCtx *ctx, MppApi **mpi);
    MPP_RET (*mpp_init)(MppCtx ctx, MppCtxType type, MppCodingType coding);
    MPP_RET (*mpp_destroy)(MppCtx ctx);
    MPP_RET (*mpp_check_support_format)(MppCtxType type, MppCodingType coding);

    /* MppPacket */
    MPP_RET (*mpp_packet_init)(MppPacket *packet, void *data, size_t size);
    MPP_RET (*mpp_packet_init_with_buffer)(MppPacket *packet, MppBuffer buffer);
    MPP_RET (*mpp_packet_deinit)(MppPacket *packet);
    void (*mpp_packet_set_pts)(MppPacket packet, RK_S64 pts);
    RK_S64 (*mpp_packet_get_pts)(const MppPacket packet);
    void *(*mpp_packet_get_pos)(const MppPacket packet);
    size_t (*mpp_packet_get_length)(const MppPacket packet);
    void (*mpp_packet_set_length)(MppPacket packet, size_t size);

    /* MppFrame */
    MPP_RET (*mpp_frame_init)(MppFrame *frame);
    MPP_RET (*mpp_frame_deinit)(MppFrame *frame);
    RK_U32 (*mpp_frame_get_width)(const MppFrame frame);
    RK_U32 (*mpp_frame_get_height)(const MppFrame frame);
    RK_U32 (*mpp_frame_get_hor_stride)(const MppFrame frame);
    RK_U32 (*mpp_frame_get_ver_stride)(const MppFrame frame);
    size_t (*mpp_frame_get_buf_size)(const MppFrame frame);
    MppFrameFormat (*mpp_frame_get_fmt)(MppFrame frame);
    RK_U32 (*mpp_frame_get_info_change)(MppFrame frame);
    RK_U32 (*mpp_frame_get_errinfo)(const MppFrame frame);
    RK_U32 (*mpp_frame_get_discard)(const MppFrame frame);
    RK_U32 (*mpp_frame_get_eos)(const MppFrame frame);
    RK_S64 (*mpp_frame_get_pts)(const MppFrame frame);
    MppBuffer (*mpp_frame_get_buffer)(const MppFrame frame);
    void (*mpp_frame_set_width)(MppFrame frame, RK_U32 width);
    void (*mpp_frame_set_height)(MppFrame frame, RK_U32 height);
    void (*mpp_frame_set_hor_stride)(MppFrame frame, RK_U32 hor_stride);
    void (*mpp_frame_set_ver_stride)(MppFrame frame, RK_U32 ver_stride);
    void (*mpp_frame_set_fmt)(MppFrame frame, MppFrameFormat fmt);
    void (*mpp_frame_set_pts)(MppFrame frame, RK_S64 pts);
    void (*mpp_frame_set_eos)(MppFrame frame, RK_U32 eos);
    void (*mpp_frame_set_buffer)(MppFrame frame, MppBuffer buffer);

    /* MppBuffer & MppBufferGroup（底层真实 C 导出名） */
    MPP_RET (*mpp_buffer_group_get)(MppBufferGroup *group, MppBufferType type, MppBufferMode mode,
                                    const char *tag, const char *caller);
    MPP_RET (*mpp_buffer_group_put)(MppBufferGroup group);
    MPP_RET (*mpp_buffer_group_clear)(MppBufferGroup group);
    MPP_RET (*mpp_buffer_group_limit_config)(MppBufferGroup group, size_t size, RK_S32 count);
    MPP_RET (*mpp_buffer_get_with_tag)(MppBufferGroup group, MppBuffer *buffer, size_t size,
                                       const char *tag, const char *caller);
    MPP_RET (*mpp_buffer_put_with_caller)(MppBuffer buffer, const char *caller);
    int (*mpp_buffer_get_fd_with_caller)(MppBuffer buffer, const char *caller);
    void *(*mpp_buffer_get_ptr_with_caller)(MppBuffer buffer, const char *caller);
    size_t (*mpp_buffer_get_size_with_caller)(MppBuffer buffer, const char *caller);
    MPP_RET (*mpp_buffer_sync_end_f)(MppBuffer buffer, RK_S32 ro, const char *caller);

    /* MppEncCfg */
    MPP_RET (*mpp_enc_cfg_init)(MppEncCfg *cfg);
    MPP_RET (*mpp_enc_cfg_deinit)(MppEncCfg cfg);
    MPP_RET (*mpp_enc_cfg_set_s32)(MppEncCfg cfg, const char *name, RK_S32 val);

    /* RGA2 im2d C 导出符号 */
    rga_buffer_handle_t (*importbuffer_fd)(int fd, im_handle_param_t *param);
    IM_STATUS (*releasebuffer_handle)(rga_buffer_handle_t handle);
    rga_buffer_t (*wrapbuffer_handle_t)(rga_buffer_handle_t handle, int width, int height,
                                        int wstride, int hstride, int format);
    IM_STATUS (*imcopy_t)(const rga_buffer_t src, rga_buffer_t dst, int sync);
    IM_STATUS (*improcess)(rga_buffer_t src, rga_buffer_t dst, rga_buffer_t pat,
                           im_rect srect, im_rect drect, im_rect prect, int usage);
    IM_STATUS (*imconfig)(int name, uint64_t value);
    const char *(*imStrError_t)(IM_STATUS status);
} rk_syms;

static pthread_mutex_t g_rk_mtx = PTHREAD_MUTEX_INITIALIZER;
static int g_rk_refs = 0;
static rk_syms g_rk;

static const char *const k_mpp_candidates[] = {
    "librockchip_mpp.so",
    "librockchip_mpp.so.1",
    "librockchip_mpp.so.0",
    NULL
};

static const char *const k_rga_candidates[] = {
    "librga.so",
    "librga.so.2",
    "librga.so.2.2.0",
    NULL
};

#define LOAD_SYM(dl, dst, name) do { \
    *(void **)(&(dst)) = dlsym((dl), (name)); \
    if (!(dst)) return -1; \
} while (0)

static int bind_mpp_syms(void *dl, rk_syms *t) {
    LOAD_SYM(dl, t->mpp_create, "mpp_create");
    LOAD_SYM(dl, t->mpp_init, "mpp_init");
    LOAD_SYM(dl, t->mpp_destroy, "mpp_destroy");
    *(void **)(&t->mpp_check_support_format) = dlsym(dl, "mpp_check_support_format");

    LOAD_SYM(dl, t->mpp_packet_init, "mpp_packet_init");
    LOAD_SYM(dl, t->mpp_packet_init_with_buffer, "mpp_packet_init_with_buffer");
    LOAD_SYM(dl, t->mpp_packet_deinit, "mpp_packet_deinit");
    LOAD_SYM(dl, t->mpp_packet_set_pts, "mpp_packet_set_pts");
    LOAD_SYM(dl, t->mpp_packet_get_pts, "mpp_packet_get_pts");
    LOAD_SYM(dl, t->mpp_packet_get_pos, "mpp_packet_get_pos");
    LOAD_SYM(dl, t->mpp_packet_get_length, "mpp_packet_get_length");
    LOAD_SYM(dl, t->mpp_packet_set_length, "mpp_packet_set_length");

    LOAD_SYM(dl, t->mpp_frame_init, "mpp_frame_init");
    LOAD_SYM(dl, t->mpp_frame_deinit, "mpp_frame_deinit");
    LOAD_SYM(dl, t->mpp_frame_get_width, "mpp_frame_get_width");
    LOAD_SYM(dl, t->mpp_frame_get_height, "mpp_frame_get_height");
    LOAD_SYM(dl, t->mpp_frame_get_hor_stride, "mpp_frame_get_hor_stride");
    LOAD_SYM(dl, t->mpp_frame_get_ver_stride, "mpp_frame_get_ver_stride");
    LOAD_SYM(dl, t->mpp_frame_get_buf_size, "mpp_frame_get_buf_size");
    LOAD_SYM(dl, t->mpp_frame_get_fmt, "mpp_frame_get_fmt");
    LOAD_SYM(dl, t->mpp_frame_get_info_change, "mpp_frame_get_info_change");
    LOAD_SYM(dl, t->mpp_frame_get_errinfo, "mpp_frame_get_errinfo");
    LOAD_SYM(dl, t->mpp_frame_get_discard, "mpp_frame_get_discard");
    LOAD_SYM(dl, t->mpp_frame_get_eos, "mpp_frame_get_eos");
    LOAD_SYM(dl, t->mpp_frame_get_pts, "mpp_frame_get_pts");
    LOAD_SYM(dl, t->mpp_frame_get_buffer, "mpp_frame_get_buffer");
    LOAD_SYM(dl, t->mpp_frame_set_width, "mpp_frame_set_width");
    LOAD_SYM(dl, t->mpp_frame_set_height, "mpp_frame_set_height");
    LOAD_SYM(dl, t->mpp_frame_set_hor_stride, "mpp_frame_set_hor_stride");
    LOAD_SYM(dl, t->mpp_frame_set_ver_stride, "mpp_frame_set_ver_stride");
    LOAD_SYM(dl, t->mpp_frame_set_fmt, "mpp_frame_set_fmt");
    LOAD_SYM(dl, t->mpp_frame_set_pts, "mpp_frame_set_pts");
    LOAD_SYM(dl, t->mpp_frame_set_eos, "mpp_frame_set_eos");
    LOAD_SYM(dl, t->mpp_frame_set_buffer, "mpp_frame_set_buffer");

    LOAD_SYM(dl, t->mpp_buffer_group_get, "mpp_buffer_group_get");
    LOAD_SYM(dl, t->mpp_buffer_group_put, "mpp_buffer_group_put");
    LOAD_SYM(dl, t->mpp_buffer_group_clear, "mpp_buffer_group_clear");
    LOAD_SYM(dl, t->mpp_buffer_group_limit_config, "mpp_buffer_group_limit_config");
    LOAD_SYM(dl, t->mpp_buffer_get_with_tag, "mpp_buffer_get_with_tag");
    LOAD_SYM(dl, t->mpp_buffer_put_with_caller, "mpp_buffer_put_with_caller");
    LOAD_SYM(dl, t->mpp_buffer_get_fd_with_caller, "mpp_buffer_get_fd_with_caller");
    LOAD_SYM(dl, t->mpp_buffer_get_ptr_with_caller, "mpp_buffer_get_ptr_with_caller");
    LOAD_SYM(dl, t->mpp_buffer_get_size_with_caller, "mpp_buffer_get_size_with_caller");
    LOAD_SYM(dl, t->mpp_buffer_sync_end_f, "mpp_buffer_sync_end_f");

    LOAD_SYM(dl, t->mpp_enc_cfg_init, "mpp_enc_cfg_init");
    LOAD_SYM(dl, t->mpp_enc_cfg_deinit, "mpp_enc_cfg_deinit");
    LOAD_SYM(dl, t->mpp_enc_cfg_set_s32, "mpp_enc_cfg_set_s32");
    return 0;
}

static int bind_rga_syms(void *dl, rk_syms *t) {
    LOAD_SYM(dl, t->importbuffer_fd, "importbuffer_fd");
    LOAD_SYM(dl, t->releasebuffer_handle, "releasebuffer_handle");
    LOAD_SYM(dl, t->wrapbuffer_handle_t, "wrapbuffer_handle_t");
    LOAD_SYM(dl, t->imcopy_t, "imcopy_t");
    LOAD_SYM(dl, t->improcess, "improcess");
    *(void **)(&t->imconfig) = dlsym(dl, "imconfig");
    *(void **)(&t->imStrError_t) = dlsym(dl, "imStrError_t");
    return 0;
}

static int check_device_nodes(char *err_buf, size_t err_cap) {
    if (access("/dev/mpp_service", R_OK | W_OK) != 0) {
        if (err_buf && err_cap) {
            snprintf(err_buf, err_cap, "missing or no R/W permission on /dev/mpp_service");
        }
        return EMK_ERR_IO;
    }
    if (access("/dev/rga", R_OK | W_OK) != 0) {
        if (err_buf && err_cap) {
            snprintf(err_buf, err_cap, "missing or no R/W permission on /dev/rga");
        }
        return EMK_ERR_IO;
    }
    if (access("/dev/video-dec0", F_OK) != 0 || access("/dev/video-enc0", F_OK) != 0) {
        if (err_buf && err_cap) {
            snprintf(err_buf, err_cap, "missing /dev/video-dec0 or /dev/video-enc0 node");
        }
        return EMK_ERR_IO;
    }
    return EMK_OK;
}

static int rk_libs_acquire(char *err_buf, size_t err_cap) {
    pthread_mutex_lock(&g_rk_mtx);
    if (g_rk_refs > 0) {
        g_rk_refs++;
        pthread_mutex_unlock(&g_rk_mtx);
        return EMK_OK;
    }

    int nrc = check_device_nodes(err_buf, err_cap);
    if (nrc != EMK_OK) {
        pthread_mutex_unlock(&g_rk_mtx);
        return nrc;
    }

    memset(&g_rk, 0, sizeof(g_rk));

    const char *override_mpp = getenv("EMK_OSD_MPP_LIB");
    if (override_mpp && override_mpp[0]) {
        void *dl = dlopen(override_mpp, RTLD_NOW | RTLD_LOCAL);
        if (!dl || bind_mpp_syms(dl, &g_rk) != 0) {
            if (dl) dlclose(dl);
            if (err_buf && err_cap) {
                snprintf(err_buf, err_cap, "failed to dlopen MPP override: %s", override_mpp);
            }
            pthread_mutex_unlock(&g_rk_mtx);
            return EMK_ERR_DISABLED;
        }
        g_rk.mpp_dl = dl;
        snprintf(g_rk.mpp_path, sizeof(g_rk.mpp_path), "%s", override_mpp);
    } else {
        for (int i = 0; k_mpp_candidates[i]; i++) {
            void *dl = dlopen(k_mpp_candidates[i], RTLD_NOW | RTLD_LOCAL);
            if (!dl) continue;
            if (bind_mpp_syms(dl, &g_rk) == 0) {
                g_rk.mpp_dl = dl;
                snprintf(g_rk.mpp_path, sizeof(g_rk.mpp_path), "%s", k_mpp_candidates[i]);
                break;
            }
            dlclose(dl);
            memset(&g_rk, 0, sizeof(g_rk));
        }
    }

    if (!g_rk.mpp_dl) {
        if (err_buf && err_cap) {
            snprintf(err_buf, err_cap, "dlopen failed for librockchip_mpp.so / .so.1 / .so.0");
        }
        pthread_mutex_unlock(&g_rk_mtx);
        return EMK_ERR_DISABLED;
    }

    const char *override_rga = getenv("EMK_OSD_RGA_LIB");
    if (override_rga && override_rga[0]) {
        void *dl = dlopen(override_rga, RTLD_NOW | RTLD_LOCAL);
        if (!dl || bind_rga_syms(dl, &g_rk) != 0) {
            if (dl) dlclose(dl);
            dlclose(g_rk.mpp_dl);
            memset(&g_rk, 0, sizeof(g_rk));
            if (err_buf && err_cap) {
                snprintf(err_buf, err_cap, "failed to dlopen RGA override: %s", override_rga);
            }
            pthread_mutex_unlock(&g_rk_mtx);
            return EMK_ERR_DISABLED;
        }
        g_rk.rga_dl = dl;
        snprintf(g_rk.rga_path, sizeof(g_rk.rga_path), "%s", override_rga);
    } else {
        for (int i = 0; k_rga_candidates[i]; i++) {
            void *dl = dlopen(k_rga_candidates[i], RTLD_NOW | RTLD_LOCAL);
            if (!dl) continue;
            if (bind_rga_syms(dl, &g_rk) == 0) {
                g_rk.rga_dl = dl;
                snprintf(g_rk.rga_path, sizeof(g_rk.rga_path), "%s", k_rga_candidates[i]);
                break;
            }
            dlclose(dl);
        }
    }

    if (!g_rk.rga_dl) {
        dlclose(g_rk.mpp_dl);
        memset(&g_rk, 0, sizeof(g_rk));
        if (err_buf && err_cap) {
            snprintf(err_buf, err_cap, "dlopen failed for librga.so / .so.2 / .so.2.2.0");
        }
        pthread_mutex_unlock(&g_rk_mtx);
        return EMK_ERR_DISABLED;
    }

    g_rk_refs = 1;
    pthread_mutex_unlock(&g_rk_mtx);
    return EMK_OK;
}

static void rk_libs_release(void) {
    /*
     * 注意：librga.so 与 librockchip_mpp.so 内部均含有 C++ 全局单例构造器
     * (RgaSingleton / MppEnv)。进程内一旦成功 dlopen 后保持常驻，不在会话关闭时
     * 反复 dlclose/dlopen，避免破坏厂商库内部全局设备单例状态。
     * 会话自身的 MppCtx、dma-buf 与 RGA buffer handle 均已在 rk_close 中完整释放。
     */
    pthread_mutex_lock(&g_rk_mtx);
    if (g_rk_refs > 1) {
        g_rk_refs--;
    }
    pthread_mutex_unlock(&g_rk_mtx);
}

/* ---------------- 单路 RK MPP + RGA2 会话上下文 ---------------- */

#define RK_FD_CACHE_MAX 24

typedef struct rk_fd_entry {
    int fd;
    uint32_t wstride;
    uint32_t hstride;
    rga_buffer_handle_t handle;
} rk_fd_entry;

typedef struct rk_osd_ctx {
    emk_osd_config cfg;
    emk_codec codec;

    /* 解码器 */
    MppCtx dec_ctx;
    MppApi *dec_mpi;
    MppBufferGroup dec_grp;

    /* 编码器与独立编码输入缓冲（严禁原地写解码参考帧） */
    MppCtx enc_ctx;
    MppApi *enc_mpi;
    MppEncCfg enc_cfg;
    MppBufferGroup io_grp;
    MppBuffer enc_in_buf;
    rga_buffer_handle_t enc_in_rga;
    MppBuffer pkt_out_buf;

    int width;
    int height;
    int enc_hor_stride;
    int enc_ver_stride;
    int first_enc_frame;

    /* 编码器 VPS/SPS/PPS 参数集备份（确保每个 IDR 前一定携带完整头） */
    uint8_t hdr_buf[2048];
    size_t hdr_len;
    uint8_t *emit_buf;
    size_t emit_cap;

    /* OSD 图层 dma-buf 驻留缓冲 */
    MppBuffer osd_buf;
    rga_buffer_handle_t osd_rga;
    int osd_w;
    int osd_ws;
    int osd_h;
    uint32_t osd_seq;

    /* 解码器输出 dma-buf fd -> RGA handle 映射缓存 */
    rk_fd_entry dec_fd_cache[RK_FD_CACHE_MAX];
    int dec_fd_count;
} rk_osd_ctx;

static void clear_dec_fd_cache(rk_osd_ctx *rk) {
    for (int i = 0; i < rk->dec_fd_count; i++) {
        if (rk->dec_fd_cache[i].handle) {
            g_rk.releasebuffer_handle(rk->dec_fd_cache[i].handle);
            rk->dec_fd_cache[i].handle = 0;
        }
    }
    rk->dec_fd_count = 0;
}

static rga_buffer_handle_t get_dec_rga_handle(rk_osd_ctx *rk, int fd, uint32_t ws, uint32_t hs) {
    for (int i = 0; i < rk->dec_fd_count; i++) {
        if (rk->dec_fd_cache[i].fd == fd &&
            rk->dec_fd_cache[i].wstride == ws &&
            rk->dec_fd_cache[i].hstride == hs) {
            return rk->dec_fd_cache[i].handle;
        }
    }
    im_handle_param_t param;
    param.width = ws;
    param.height = hs;
    param.format = RK_FORMAT_YCbCr_420_SP;
    rga_buffer_handle_t h = g_rk.importbuffer_fd(fd, &param);
    if (!h) return 0;

    if (rk->dec_fd_count < RK_FD_CACHE_MAX) {
        rk_fd_entry *e = &rk->dec_fd_cache[rk->dec_fd_count++];
        e->fd = fd;
        e->wstride = ws;
        e->hstride = hs;
        e->handle = h;
    }
    return h;
}

static void destroy_osd_dma_buf(rk_osd_ctx *rk) {
    if (rk->osd_rga) {
        g_rk.releasebuffer_handle(rk->osd_rga);
        rk->osd_rga = 0;
    }
    if (rk->osd_buf) {
        g_rk.mpp_buffer_put_with_caller(rk->osd_buf, __func__);
        rk->osd_buf = NULL;
    }
    rk->osd_w = 0;
    rk->osd_h = 0;
    rk->osd_seq = 0;
}

static void destroy_encoder(rk_osd_ctx *rk) {
    destroy_osd_dma_buf(rk);
    if (rk->enc_in_rga) {
        g_rk.releasebuffer_handle(rk->enc_in_rga);
        rk->enc_in_rga = 0;
    }
    if (rk->enc_in_buf) {
        g_rk.mpp_buffer_put_with_caller(rk->enc_in_buf, __func__);
        rk->enc_in_buf = NULL;
    }
    if (rk->pkt_out_buf) {
        g_rk.mpp_buffer_put_with_caller(rk->pkt_out_buf, __func__);
        rk->pkt_out_buf = NULL;
    }
    if (rk->enc_cfg) {
        g_rk.mpp_enc_cfg_deinit(rk->enc_cfg);
        rk->enc_cfg = NULL;
    }
    if (rk->enc_ctx) {
        if (rk->enc_mpi && rk->enc_mpi->reset) rk->enc_mpi->reset(rk->enc_ctx);
        g_rk.mpp_destroy(rk->enc_ctx);
        rk->enc_ctx = NULL;
        rk->enc_mpi = NULL;
    }
    if (rk->io_grp) {
        g_rk.mpp_buffer_group_put(rk->io_grp);
        rk->io_grp = NULL;
    }
    rk->width = 0;
    rk->height = 0;
    rk->hdr_len = 0;
}

static void destroy_decoder(rk_osd_ctx *rk) {
    clear_dec_fd_cache(rk);
    if (rk->dec_ctx) {
        if (rk->dec_mpi && rk->dec_mpi->reset) rk->dec_mpi->reset(rk->dec_ctx);
        g_rk.mpp_destroy(rk->dec_ctx);
        rk->dec_ctx = NULL;
        rk->dec_mpi = NULL;
    }
    if (rk->dec_grp) {
        g_rk.mpp_buffer_group_put(rk->dec_grp);
        rk->dec_grp = NULL;
    }
}

static MppCodingType to_mpp_coding(emk_codec c) {
    return (c == EMK_CODEC_H265) ? MPP_VIDEO_CodingHEVC : MPP_VIDEO_CodingAVC;
}

static int setup_decoder(rk_osd_ctx *rk, emk_codec codec, char *err_buf, size_t err_cap) {
    destroy_decoder(rk);
    MppCodingType coding = to_mpp_coding(codec);

    if (g_rk.mpp_create(&rk->dec_ctx, &rk->dec_mpi) != 0 || !rk->dec_ctx || !rk->dec_mpi) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "mpp_create decoder failed");
        return EMK_ERR_IO;
    }

    /* 调用方按完整 AU 帧送入，关闭内部拆包器避免扣留 1 帧延迟 */
    RK_U32 split = 0;
    rk->dec_mpi->control(rk->dec_ctx, MPP_DEC_SET_PARSER_SPLIT_MODE, &split);

    if (g_rk.mpp_init(rk->dec_ctx, MPP_CTX_DEC, coding) != 0) {
        g_rk.mpp_destroy(rk->dec_ctx);
        rk->dec_ctx = NULL;
        rk->dec_mpi = NULL;
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "mpp_init RKVDEC failed");
        return EMK_ERR_IO;
    }

    /* 强制输出标准线性 NV12（避免 AFBC 压缩格式），并开启低延迟即时出帧 */
    MppFrameFormat out_fmt = MPP_FMT_YUV420SP;
    rk->dec_mpi->control(rk->dec_ctx, MPP_DEC_SET_OUTPUT_FORMAT, &out_fmt);
    RK_U32 fast_out = 1;
    rk->dec_mpi->control(rk->dec_ctx, MPP_DEC_SET_IMMEDIATE_OUT, &fast_out);

    RK_S64 in_to = 20;
    RK_S64 out_to = 5;
    rk->dec_mpi->control(rk->dec_ctx, MPP_SET_INPUT_TIMEOUT, &in_to);
    rk->dec_mpi->control(rk->dec_ctx, MPP_SET_OUTPUT_TIMEOUT, &out_to);

    rk->codec = codec;
    return EMK_OK;
}

/*
 * RK3588 的 RGA2 (fdb80000.rga) 无 IOMMU，仅支持 32 位物理地址 (< 4GB)。
 * 因此由 RGA2 读写的独立编码输入缓冲与 OSD 位图缓冲统一走 DMA32 堆 (system-dma32)。
 * 解码器输出缓冲由 MPP 内部自动管理，并通过带 IOMMU 的默认 RGA3 核 imcopy 到 DMA32 编码输入缓冲。
 */
#ifndef MPP_BUFFER_FLAGS_DMA32
#define MPP_BUFFER_FLAGS_DMA32 0x00200000
#endif

static int alloc_drm_group(MppBufferGroup *grp) {
    MppBufferType dma32_heap = (MppBufferType)(MPP_BUFFER_TYPE_DMA_HEAP | MPP_BUFFER_FLAGS_DMA32);
    if (g_rk.mpp_buffer_group_get(grp, dma32_heap, MPP_BUFFER_INTERNAL,
                                  "emk_osd", __func__) == 0 && *grp) {
        return 0;
    }
    if (g_rk.mpp_buffer_group_get(grp, MPP_BUFFER_TYPE_DMA_HEAP, MPP_BUFFER_INTERNAL,
                                  "emk_osd", __func__) == 0 && *grp) {
        return 0;
    }
    if (g_rk.mpp_buffer_group_get(grp, MPP_BUFFER_TYPE_DRM, MPP_BUFFER_INTERNAL,
                                  "emk_osd", __func__) == 0 && *grp) {
        return 0;
    }
    return g_rk.mpp_buffer_group_get(grp, MPP_BUFFER_TYPE_ION, MPP_BUFFER_INTERNAL,
                                     "emk_osd", __func__);
}

static int setup_encoder(rk_osd_ctx *rk, int width, int height, char *err_buf, size_t err_cap) {
    destroy_encoder(rk);

    if (width <= 0 || height <= 0 || width > EMK_OSD_MAX_DIM || height > EMK_OSD_MAX_DIM) {
        if (err_buf && err_cap) {
            snprintf(err_buf, err_cap, "frame %dx%d exceeds RGA2 %dx%d limit",
                     width, height, EMK_OSD_MAX_DIM, EMK_OSD_MAX_DIM);
        }
        return EMK_ERR_PARAM;
    }

    int w = (width + 1) & ~1;
    int h = (height + 1) & ~1;
    int hor_stride = (w + 63) & ~63;
    int ver_stride = (h + 15) & ~15;
    size_t nv12_bytes = (size_t)hor_stride * (size_t)ver_stride * 3u / 2u + 4096u;

    if (alloc_drm_group(&rk->io_grp) != 0 || !rk->io_grp) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "failed to allocate DRM/DMA-HEAP buffer group");
        return EMK_ERR_NOMEM;
    }

    if (g_rk.mpp_buffer_get_with_tag(rk->io_grp, &rk->enc_in_buf, nv12_bytes,
                                     "enc_in", __func__) != 0 || !rk->enc_in_buf) {
        destroy_encoder(rk);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "failed to allocate encoder input dma-buf");
        return EMK_ERR_NOMEM;
    }

    int enc_fd = g_rk.mpp_buffer_get_fd_with_caller(rk->enc_in_buf, __func__);
    im_handle_param_t enc_param;
    enc_param.width = (uint32_t)hor_stride;
    enc_param.height = (uint32_t)ver_stride;
    enc_param.format = RK_FORMAT_YCbCr_420_SP;
    rk->enc_in_rga = g_rk.importbuffer_fd(enc_fd, &enc_param);
    if (!rk->enc_in_rga) {
        destroy_encoder(rk);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "RGA importbuffer_fd failed for encoder input");
        return EMK_ERR_IO;
    }

    size_t pkt_cap = rk->cfg.max_packet_bytes;
    if (pkt_cap < (size_t)hor_stride * (size_t)ver_stride) {
        pkt_cap = (size_t)hor_stride * (size_t)ver_stride;
    }
    if (g_rk.mpp_buffer_get_with_tag(rk->io_grp, &rk->pkt_out_buf, pkt_cap,
                                     "pkt_out", __func__) != 0 || !rk->pkt_out_buf) {
        destroy_encoder(rk);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "failed to allocate packet output buffer");
        return EMK_ERR_NOMEM;
    }

    MppCodingType coding = to_mpp_coding(rk->codec);
    if (g_rk.mpp_create(&rk->enc_ctx, &rk->enc_mpi) != 0 || !rk->enc_ctx || !rk->enc_mpi) {
        destroy_encoder(rk);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "mpp_create encoder failed");
        return EMK_ERR_IO;
    }

    RK_S64 timeout = -1; /* 编码端同步阻塞等待单帧硬件完成（约 1~3ms） */
    rk->enc_mpi->control(rk->enc_ctx, MPP_SET_INPUT_TIMEOUT, &timeout);
    rk->enc_mpi->control(rk->enc_ctx, MPP_SET_OUTPUT_TIMEOUT, &timeout);

    if (g_rk.mpp_init(rk->enc_ctx, MPP_CTX_ENC, coding) != 0) {
        destroy_encoder(rk);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "mpp_init RKVENC failed");
        return EMK_ERR_IO;
    }

    if (g_rk.mpp_enc_cfg_init(&rk->enc_cfg) != 0 || !rk->enc_cfg) {
        destroy_encoder(rk);
        return EMK_ERR_NOMEM;
    }
    rk->enc_mpi->control(rk->enc_ctx, MPP_ENC_GET_CFG, rk->enc_cfg);

    int fps = rk->cfg.fps > 0 ? rk->cfg.fps : 25;
    int gop = fps * (rk->cfg.gop_sec > 0 ? rk->cfg.gop_sec : 2);
    if (gop < 1) gop = fps;
    RK_S32 bps = (RK_S32)rk->cfg.bitrate_bps;

    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "prep:width", w);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "prep:height", h);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "prep:hor_stride", hor_stride);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "prep:ver_stride", ver_stride);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "prep:format", MPP_FMT_YUV420SP);

    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:mode", MPP_ENC_RC_MODE_CBR);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:bps_target", bps);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:bps_max", bps * 17 / 16);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:bps_min", bps * 12 / 16);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:fps_in_flex", 0);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:fps_in_num", fps);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:fps_in_denom", 1);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:fps_out_flex", 0);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:fps_out_num", fps);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:fps_out_denom", 1);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:gop", gop);
    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "rc:drop_mode", 0);

    g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "codec:type", (RK_S32)coding);
    if (rk->codec == EMK_CODEC_H264) {
        g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "h264:profile", 100); /* High Profile */
        g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "h264:level", 41);
        g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "h264:cabac_en", 1);
        g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "h264:cabac_idc", 0);
        g_rk.mpp_enc_cfg_set_s32(rk->enc_cfg, "h264:trans8x8", 1);
    }

    if (rk->enc_mpi->control(rk->enc_ctx, MPP_ENC_SET_CFG, rk->enc_cfg) != 0) {
        destroy_encoder(rk);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "MPP_ENC_SET_CFG failed");
        return EMK_ERR_IO;
    }

    RK_U32 hdr_mode = MPP_ENC_HEADER_MODE_EACH_IDR;
    rk->enc_mpi->control(rk->enc_ctx, MPP_ENC_SET_HEADER_MODE, &hdr_mode);

    /* 预先提取 VPS/SPS/PPS 备份，防止首帧关键帧未内联参数集 */
    MppPacket hdr_pkt = NULL;
    if (g_rk.mpp_packet_init_with_buffer(&hdr_pkt, rk->pkt_out_buf) == 0 && hdr_pkt) {
        g_rk.mpp_packet_set_length(hdr_pkt, 0);
        if (rk->enc_mpi->control(rk->enc_ctx, MPP_ENC_GET_HDR_SYNC, hdr_pkt) == 0) {
            size_t hlen = g_rk.mpp_packet_get_length(hdr_pkt);
            void *hpos = g_rk.mpp_packet_get_pos(hdr_pkt);
            if (hpos && hlen > 0 && hlen <= sizeof(rk->hdr_buf)) {
                memcpy(rk->hdr_buf, hpos, hlen);
                rk->hdr_len = hlen;
            }
        }
        g_rk.mpp_packet_deinit(&hdr_pkt);
    }

    rk->width = w;
    rk->height = h;
    rk->enc_hor_stride = hor_stride;
    rk->enc_ver_stride = ver_stride;
    rk->first_enc_frame = 1;
    return EMK_OK;
}

static int ensure_osd_dma_buf(rk_osd_ctx *rk, const emk_osd_plane_buf *plane,
                              char *err_buf, size_t err_cap) {
    if (!plane || !plane->enable || plane->width < 2 || plane->height < 2 || !plane->pixels) {
        return EMK_OK;
    }

    int aligned_ws = (plane->width + 15) & ~15;

    if (rk->osd_w != plane->width || rk->osd_h != plane->height || !rk->osd_buf || !rk->osd_rga) {
        destroy_osd_dma_buf(rk);
        size_t need = (size_t)aligned_ws * (size_t)plane->height * 4u + 4096u;
        if (g_rk.mpp_buffer_get_with_tag(rk->io_grp, &rk->osd_buf, need,
                                         "osd_bgra", __func__) != 0 || !rk->osd_buf) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "failed to allocate OSD dma-buf");
            return EMK_ERR_NOMEM;
        }
        int fd = g_rk.mpp_buffer_get_fd_with_caller(rk->osd_buf, __func__);
        im_handle_param_t param;
        param.width = (uint32_t)aligned_ws;
        param.height = (uint32_t)plane->height;
        param.format = RK_FORMAT_BGRA_8888;
        rk->osd_rga = g_rk.importbuffer_fd(fd, &param);
        if (!rk->osd_rga) {
            destroy_osd_dma_buf(rk);
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "RGA importbuffer_fd failed for OSD plane");
            return EMK_ERR_IO;
        }
        rk->osd_w = plane->width;
        rk->osd_ws = aligned_ws;
        rk->osd_h = plane->height;
        rk->osd_seq = 0;
    }

    /* 仅当 OSD 内容更新时按 16 像素对齐步长写入 dma-buf 并刷 CPU cache */
    if (rk->osd_seq != plane->seq) {
        uint8_t *ptr = (uint8_t *)g_rk.mpp_buffer_get_ptr_with_caller(rk->osd_buf, __func__);
        if (!ptr) return EMK_ERR_IO;
        size_t src_row = (size_t)plane->width * 4u;
        size_t dst_row = (size_t)rk->osd_ws * 4u;
        if (src_row == dst_row) {
            memcpy(ptr, plane->pixels, src_row * (size_t)plane->height);
        } else {
            memset(ptr, 0, dst_row * (size_t)plane->height);
            for (int r = 0; r < plane->height; r++) {
                memcpy(ptr + (size_t)r * dst_row, plane->pixels + (size_t)r * src_row, src_row);
            }
        }
        g_rk.mpp_buffer_sync_end_f(rk->osd_buf, 0, __func__);
        rk->osd_seq = plane->seq;
    }
    return EMK_OK;
}

static int blend_and_encode_frame(rk_osd_ctx *rk, MppFrame dec_frm, int *io_force_idr,
                                  const emk_osd_plane_buf *plane, int reconfigured,
                                  emk_osd_emit_fn emit, void *emit_user,
                                  char *err_buf, size_t err_cap) {
    MppBuffer dec_buf = g_rk.mpp_frame_get_buffer(dec_frm);
    if (!dec_buf) return EMK_OK;

    uint32_t dw = g_rk.mpp_frame_get_width(dec_frm);
    uint32_t dh = g_rk.mpp_frame_get_height(dec_frm);
    uint32_t dws = g_rk.mpp_frame_get_hor_stride(dec_frm);
    uint32_t dhs = g_rk.mpp_frame_get_ver_stride(dec_frm);
    int64_t pts_ms = (int64_t)g_rk.mpp_frame_get_pts(dec_frm);

    if ((int)((dw + 1u) & ~1u) != rk->width || (int)((dh + 1u) & ~1u) != rk->height || !rk->enc_ctx) {
        int had_enc = (rk->enc_ctx != NULL);
        int rc = setup_encoder(rk, (int)dw, (int)dh, err_buf, err_cap);
        if (rc != EMK_OK) return rc;
        if (had_enc) reconfigured = 1;
    }

    int dec_fd = g_rk.mpp_buffer_get_fd_with_caller(dec_buf, __func__);
    rga_buffer_handle_t dec_h = get_dec_rga_handle(rk, dec_fd, dws, dhs);
    if (!dec_h) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "RGA importbuffer_fd failed for decoded frame");
        return EMK_ERR_IO;
    }

    /* 第 1 步：由默认带 IOMMU 的 RGA3 核将解码图像硬件拷贝对齐到独立 DMA32 编码输入缓冲，保护 DPB 参考帧 */
    rga_buffer_t src_nv12 = g_rk.wrapbuffer_handle_t(dec_h, rk->width, rk->height,
                                                     (int)dws, (int)dhs, RK_FORMAT_YCbCr_420_SP);
    rga_buffer_t dst_nv12 = g_rk.wrapbuffer_handle_t(rk->enc_in_rga, rk->width, rk->height,
                                                     rk->enc_hor_stride, rk->enc_ver_stride,
                                                     RK_FORMAT_YCbCr_420_SP);
    IM_STATUS ist = g_rk.imcopy_t(src_nv12, dst_nv12, 1);
    if (ist != IM_STATUS_SUCCESS && ist != IM_STATUS_NOERROR) {
        if (err_buf && err_cap) {
            snprintf(err_buf, err_cap, "RGA2 imcopy failed: %s (%d)",
                     g_rk.imStrError_t ? g_rk.imStrError_t(ist) : "err", (int)ist);
        }
        return EMK_ERR_IO;
    }

    /* 第 2 步：若启用 OSD，调用 RGA2 在目标缓冲 ROI 区域硬件混合单层 BGRA8888 位图 */
    if (plane && plane->enable && plane->width >= 2 && plane->height >= 2 && plane->pixels) {
        int ox = plane->x & ~1;
        int oy = plane->y & ~1;
        if (ox >= 0 && oy >= 0 && ox < rk->width && oy < rk->height) {
            int ow = plane->width;
            int oh = plane->height;
            if (ox + ow > rk->width) ow = rk->width - ox;
            if (oy + oh > rk->height) oh = rk->height - oy;
            ow &= ~1;
            oh &= ~1;

            if (ow >= 2 && oh >= 2) {
                int orc = ensure_osd_dma_buf(rk, plane, err_buf, err_cap);
                if (orc != EMK_OK) return orc;

                rga_buffer_t fg_osd = g_rk.wrapbuffer_handle_t(
                    rk->osd_rga, plane->width, plane->height,
                    rk->osd_ws, plane->height, RK_FORMAT_BGRA_8888);

                rga_buffer_t empty_pat;
                memset(&empty_pat, 0, sizeof(empty_pat));
                im_rect srect = {0, 0, ow, oh};
                im_rect drect = {ox, oy, ow, oh};
                im_rect prect = {0, 0, 0, 0};

                ist = g_rk.improcess(fg_osd, dst_nv12, empty_pat, srect, drect, prect,
                                     IM_ALPHA_BLEND_SRC_OVER | IM_SYNC);
                if (ist != IM_STATUS_SUCCESS && ist != IM_STATUS_NOERROR) {
                    if (err_buf && err_cap) {
                        snprintf(err_buf, err_cap, "RGA2 blend improcess failed: %s (%d)",
                                 g_rk.imStrError_t ? g_rk.imStrError_t(ist) : "err", (int)ist);
                    }
                    return EMK_ERR_IO;
                }
            }
        }
    }

    /* 第 3 步：送入 RKVENC 硬件编码 */
    if (*io_force_idr || rk->first_enc_frame) {
        rk->enc_mpi->control(rk->enc_ctx, MPP_ENC_SET_IDR_FRAME, NULL);
        *io_force_idr = 0;
        rk->first_enc_frame = 0;
    }

    MppFrame enc_frm = NULL;
    if (g_rk.mpp_frame_init(&enc_frm) != 0 || !enc_frm) return EMK_ERR_NOMEM;
    g_rk.mpp_frame_set_width(enc_frm, (RK_U32)rk->width);
    g_rk.mpp_frame_set_height(enc_frm, (RK_U32)rk->height);
    g_rk.mpp_frame_set_hor_stride(enc_frm, (RK_U32)rk->enc_hor_stride);
    g_rk.mpp_frame_set_ver_stride(enc_frm, (RK_U32)rk->enc_ver_stride);
    g_rk.mpp_frame_set_fmt(enc_frm, MPP_FMT_YUV420SP);
    g_rk.mpp_frame_set_pts(enc_frm, (RK_S64)pts_ms);
    g_rk.mpp_frame_set_eos(enc_frm, 0);
    g_rk.mpp_frame_set_buffer(enc_frm, rk->enc_in_buf);

    MPP_RET mret = rk->enc_mpi->encode_put_frame(rk->enc_ctx, enc_frm);
    g_rk.mpp_frame_deinit(&enc_frm);
    if (mret != 0) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "RKVENC encode_put_frame failed (%d)", (int)mret);
        return EMK_ERR_IO;
    }

    MppPacket out_pkt = NULL;
    mret = rk->enc_mpi->encode_get_packet(rk->enc_ctx, &out_pkt);
    if (mret != 0 || !out_pkt) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "RKVENC encode_get_packet failed (%d)", (int)mret);
        return EMK_ERR_IO;
    }

    const uint8_t *pdata = (const uint8_t *)g_rk.mpp_packet_get_pos(out_pkt);
    size_t plen = g_rk.mpp_packet_get_length(out_pkt);
    if (pdata && plen > 0) {
        int is_key = emk_osd_annexb_is_key(rk->codec, pdata, plen);
        if (is_key && rk->hdr_len > 0 && !emk_osd_annexb_has_param_sets(rk->codec, pdata, plen)) {
            size_t total = rk->hdr_len + plen;
            if (rk->emit_cap < total) {
                uint8_t *nb = (uint8_t *)realloc(rk->emit_buf, total);
                if (nb) {
                    rk->emit_buf = nb;
                    rk->emit_cap = total;
                }
            }
            if (rk->emit_cap >= total) {
                memcpy(rk->emit_buf, rk->hdr_buf, rk->hdr_len);
                memcpy(rk->emit_buf + rk->hdr_len, pdata, plen);
                emit(emit_user, rk->codec, 1, pts_ms, rk->emit_buf, total,
                     rk->width, rk->height, reconfigured);
            }
        } else {
            emit(emit_user, rk->codec, is_key, pts_ms, pdata, plen,
                 rk->width, rk->height, reconfigured);
        }
    }
    g_rk.mpp_packet_deinit(&out_pkt);
    return EMK_OK;
}

static int drain_decoded_frames(rk_osd_ctx *rk, int *io_force_idr,
                                const emk_osd_plane_buf *plane, int *io_reconfigured,
                                emk_osd_emit_fn emit, void *emit_user,
                                char *err_buf, size_t err_cap) {
    for (int iter = 0; iter < 16; iter++) {
        MppFrame frm = NULL;
        MPP_RET ret = rk->dec_mpi->decode_get_frame(rk->dec_ctx, &frm);
        if (ret != 0 || !frm) break;

        if (g_rk.mpp_frame_get_info_change(frm)) {
            uint32_t w = g_rk.mpp_frame_get_width(frm);
            uint32_t h = g_rk.mpp_frame_get_height(frm);
            g_rk.mpp_frame_deinit(&frm);

            if (w == 0 || h == 0 || w > EMK_OSD_MAX_DIM || h > EMK_OSD_MAX_DIM) {
                if (err_buf && err_cap) {
                    snprintf(err_buf, err_cap, "decoded resolution %ux%u exceeds RGA2 limit %d",
                             w, h, EMK_OSD_MAX_DIM);
                }
                return EMK_ERR_PARAM;
            }

            /*
             * 清理旧解码帧 fd -> RGA handle 映射，交由 MPP 内部帧缓冲组按新分辨率自动管理 DPB，
             * 彻底避免分辨率动态放大（如 720p -> 1080p/4K）时外部池旧尺寸引发 DMA 写越界。
             */
            clear_dec_fd_cache(rk);
            rk->dec_mpi->control(rk->dec_ctx, MPP_DEC_SET_INFO_CHANGE_READY, NULL);

            int had_enc = (rk->enc_ctx != NULL);
            int erc = setup_encoder(rk, (int)w, (int)h, err_buf, err_cap);
            if (erc != EMK_OK) return erc;
            if (had_enc) *io_reconfigured = 1;
            continue;
        }

        RK_U32 errinfo = g_rk.mpp_frame_get_errinfo(frm);
        RK_U32 discard = g_rk.mpp_frame_get_discard(frm);
        if (!errinfo && !discard && g_rk.mpp_frame_get_buffer(frm)) {
            int brc = blend_and_encode_frame(rk, frm, io_force_idr, plane, *io_reconfigured,
                                             emit, emit_user, err_buf, err_cap);
            *io_reconfigured = 0;
            g_rk.mpp_frame_deinit(&frm);
            if (brc != EMK_OK) return brc;
        } else {
            g_rk.mpp_frame_deinit(&frm);
        }
    }
    return EMK_OK;
}

static int rk_probe(emk_osd_caps *caps) {
    caps->available = 0;
    caps->backend = EMK_OSD_BACKEND_RK_MPP;
    caps->max_width = EMK_OSD_MAX_DIM;
    caps->max_height = EMK_OSD_MAX_DIM;
    caps->max_sessions = EMK_OSD_MAX_SESSIONS;

    char err_buf[160] = {0};
    int rc = rk_libs_acquire(err_buf, sizeof(err_buf));
    if (rc != EMK_OK) {
        snprintf(caps->detail, sizeof(caps->detail), "%s",
                 err_buf[0] ? err_buf : "RK MPP/RGA unavailable");
        return rc;
    }

    snprintf(caps->mpp_lib, sizeof(caps->mpp_lib), "%s", g_rk.mpp_path);
    snprintf(caps->rga_lib, sizeof(caps->rga_lib), "%s", g_rk.rga_path);

    int h264_ok = 1, h265_ok = 1;
    if (g_rk.mpp_check_support_format) {
        h264_ok = (g_rk.mpp_check_support_format(MPP_CTX_DEC, MPP_VIDEO_CodingAVC) == 0 &&
                   g_rk.mpp_check_support_format(MPP_CTX_ENC, MPP_VIDEO_CodingAVC) == 0);
        h265_ok = (g_rk.mpp_check_support_format(MPP_CTX_DEC, MPP_VIDEO_CodingHEVC) == 0 &&
                   g_rk.mpp_check_support_format(MPP_CTX_ENC, MPP_VIDEO_CodingHEVC) == 0);
    }
    caps->has_h264 = h264_ok;
    caps->has_h265 = h265_ok;
    caps->available = (h264_ok || h265_ok) ? 1 : 0;
    snprintf(caps->detail, sizeof(caps->detail),
             "ready: mpp=%.44s rga=%.44s h264=%d h265=%d limit=%dx%d",
             g_rk.mpp_path, g_rk.rga_path, h264_ok, h265_ok,
             EMK_OSD_MAX_DIM, EMK_OSD_MAX_DIM);

    rk_libs_release();
    return caps->available ? EMK_OK : EMK_ERR_DISABLED;
}

static int rk_open(const emk_osd_config *cfg, void **out_ctx, char *err_buf, size_t err_cap) {
    int rc = rk_libs_acquire(err_buf, err_cap);
    if (rc != EMK_OK) return rc;

    rk_osd_ctx *rk = (rk_osd_ctx *)calloc(1, sizeof(*rk));
    if (!rk) {
        rk_libs_release();
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "out of memory");
        return EMK_ERR_NOMEM;
    }
    rk->cfg = *cfg;
    *out_ctx = rk;
    return EMK_OK;
}

static void rk_close(void *ctx) {
    rk_osd_ctx *rk = (rk_osd_ctx *)ctx;
    if (!rk) return;
    destroy_encoder(rk);
    destroy_decoder(rk);
    free(rk->emit_buf);
    free(rk);
    rk_libs_release();
}

static int rk_process_au(void *ctx, const emk_frame *in, int force_idr,
                         const emk_osd_plane_buf *plane,
                         emk_osd_emit_fn emit, void *emit_user,
                         char *err_buf, size_t err_cap) {
    rk_osd_ctx *rk = (rk_osd_ctx *)ctx;
    int reconfigured = 0;

    if (!rk->dec_ctx || rk->codec != in->codec) {
        int had_dec = (rk->dec_ctx != NULL);
        destroy_encoder(rk);
        int rc = setup_decoder(rk, in->codec, err_buf, err_cap);
        if (rc != EMK_OK) return rc;
        if (had_dec) reconfigured = 1;
    }

    MppPacket pkt = NULL;
    if (g_rk.mpp_packet_init(&pkt, (void *)(uintptr_t)in->data, in->size) != 0 || !pkt) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "mpp_packet_init failed");
        return EMK_ERR_NOMEM;
    }
    g_rk.mpp_packet_set_pts(pkt, (RK_S64)in->pts_ms);

    int put_ok = 0;
    for (int retry = 0; retry < 32; retry++) {
        if (rk->dec_mpi->decode_put_packet(rk->dec_ctx, pkt) == 0) {
            put_ok = 1;
            break;
        }
        int drc = drain_decoded_frames(rk, &force_idr, plane, &reconfigured,
                                       emit, emit_user, err_buf, err_cap);
        if (drc != EMK_OK) {
            g_rk.mpp_packet_deinit(&pkt);
            return drc;
        }
        usleep(1000);
    }
    g_rk.mpp_packet_deinit(&pkt);

    if (!put_ok) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "RKVDEC input queue stuck");
        return EMK_ERR_TIMEOUT;
    }

    return drain_decoded_frames(rk, &force_idr, plane, &reconfigured,
                                emit, emit_user, err_buf, err_cap);
}

const emk_osd_backend_ops g_emk_osd_rk_ops = {
    "rk-mpp-rga2",
    EMK_OSD_BACKEND_RK_MPP,
    rk_probe,
    rk_open,
    rk_close,
    rk_process_au
};

#else /* 非 Linux ARM 平台：生产硬件后端返回不可用，绝不回退软编 */

static int rk_stub_probe(emk_osd_caps *caps) {
    caps->available = 0;
    caps->backend = EMK_OSD_BACKEND_RK_MPP;
    caps->max_width = EMK_OSD_MAX_DIM;
    caps->max_height = EMK_OSD_MAX_DIM;
    caps->max_sessions = EMK_OSD_MAX_SESSIONS;
    snprintf(caps->detail, sizeof(caps->detail),
             "Rockchip MPP/RGA2 hardware backend requires Linux ARM/ARM64");
    return EMK_ERR_DISABLED;
}

static int rk_stub_open(const emk_osd_config *cfg, void **out_ctx, char *err_buf, size_t err_cap) {
    (void)cfg;
    (void)out_ctx;
    if (err_buf && err_cap) {
        snprintf(err_buf, err_cap, "hardware backend unavailable on this OS/arch");
    }
    return EMK_ERR_DISABLED;
}

static void rk_stub_close(void *ctx) { (void)ctx; }

static int rk_stub_process(void *ctx, const emk_frame *in, int force_idr,
                           const emk_osd_plane_buf *plane,
                           emk_osd_emit_fn emit, void *emit_user,
                           char *err_buf, size_t err_cap) {
    (void)ctx; (void)in; (void)force_idr; (void)plane; (void)emit; (void)emit_user;
    if (err_buf && err_cap) snprintf(err_buf, err_cap, "unavailable");
    return EMK_ERR_DISABLED;
}

const emk_osd_backend_ops g_emk_osd_rk_ops = {
    "rk-mpp-rga2",
    EMK_OSD_BACKEND_RK_MPP,
    rk_stub_probe,
    rk_stub_open,
    rk_stub_close,
    rk_stub_process
};

#endif
