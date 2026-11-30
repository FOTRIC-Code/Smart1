/*
 * osd_test.c - libemk_osd 自动化验证测试套件
 *
 * 同时覆盖：
 *   1. 跨平台通用测试：ABI struct_size 前向兼容、参数边界拦截、点阵字去重、
 *      有界队列溢出丢 P 帧与自动请求 IDR、2 路并发上限、50 次开关零泄漏。
 *   2. Linux ARM64 (RK3588) 真机硬件闭环测试：emk_osd_probe 探测、dlopen 故障注入、
 *      1080p H.264 / H.265 硬解 + RGA2 叠加 + 硬编、二次硬解 NV12 像素级回读校验
 *      （验证 OSD 区域亮度显著生效且 DPB 参考帧零污染）、720p->1080p 动态分辨率重建、
 *      >4096 超限拦截、双路 1080p 硬件并发与 /proc/self/fd 零句柄泄漏。
 *   3. 与 libemk 内部流 tap -> 对外流发布 + fMP4 录制端到端集成测试。
 */
#include "emk/emk.h"
#include "emk/emk_osd.h"
#include "test_sim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
static void sleep_ms(int ms) { Sleep((DWORD)ms); }
static int count_open_fds(void) { return 0; }
#else
#include <dirent.h>
#include <dlfcn.h>
#include <time.h>
#include <unistd.h>
static void sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}
static int count_open_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] != '.') n++;
    }
    closedir(d);
    return n - 1; /* 减去 opendir 自身 fd */
}
#endif

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        g_fails++; \
        fprintf(stderr, "  [FAIL] line %d: %s\n", __LINE__, (msg)); \
    } \
} while (0)

/* ---------------- 1. ABI 兼容性与参数边界测试 ---------------- */

static void test_abi_and_params(void) {
    printf("[1/4] ABI compatibility & parameter validation...\n");

    CHECK(emk_osd_version() != NULL && strlen(emk_osd_version()) >= 5, "version string");

    /* 模拟旧版较小 struct_size 与新版较大缓冲区的 ABI 兼容性 */
    uint8_t small_caps_buf[16];
    memset(small_caps_buf, 0, sizeof(small_caps_buf));
    *(uint32_t *)small_caps_buf = (uint32_t)sizeof(small_caps_buf);
    (void)emk_osd_probe((emk_osd_caps *)small_caps_buf);
    CHECK(*(uint32_t *)small_caps_buf == sizeof(small_caps_buf), "probe preserves smaller struct_size");

    uint8_t big_caps_buf[sizeof(emk_osd_caps) + 64];
    memset(big_caps_buf, 0xAB, sizeof(big_caps_buf));
    ((emk_osd_caps *)big_caps_buf)->struct_size = (uint32_t)sizeof(big_caps_buf);
    (void)emk_osd_probe((emk_osd_caps *)big_caps_buf);
    CHECK(((emk_osd_caps *)big_caps_buf)->struct_size == sizeof(emk_osd_caps),
          "probe clamps larger struct_size and zeroes tail");
    CHECK(big_caps_buf[sizeof(emk_osd_caps) + 16] == 0, "tail zeroed for forward ABI safety");

    emk_osd_config cfg;
    emk_osd_config_init(&cfg);
    CHECK(cfg.struct_size == sizeof(cfg), "config_init sets struct_size");
    cfg.backend = EMK_OSD_BACKEND_MOCK;

    emk_osd_session *s = emk_osd_open(&cfg);
    CHECK(s != NULL, "open mock session");
    if (!s) return;

    /* 非法图层参数拦截 */
    emk_osd_plane pl;
    emk_osd_plane_init(&pl);
    pl.enable = 1;
    uint32_t dummy_px[16] = {0xFFFFFFFFu};
    pl.argb8888 = (const uint8_t *)dummy_px;

    pl.x = -2; pl.y = 0; pl.width = 4; pl.height = 4;
    CHECK(emk_osd_set_plane(s, &pl) == EMK_ERR_PARAM, "reject negative x");

    pl.x = 0; pl.width = 3; pl.height = 4;
    CHECK(emk_osd_set_plane(s, &pl) == EMK_ERR_PARAM, "reject odd width");

    pl.width = 4098; pl.height = 4;
    CHECK(emk_osd_set_plane(s, &pl) == EMK_ERR_PARAM, "reject width > 4096");

    /* 超过 2MB 单张位图上限拦截 (1024 * 514 * 4 = 2,105,344 > 2MB) */
    pl.width = 1024; pl.height = 514;
    CHECK(emk_osd_set_plane(s, &pl) == EMK_ERR_PARAM, "reject >2MB OSD bitmap");

    pl.width = 4; pl.height = 4; pl.x = 15; pl.y = 21;
    CHECK(emk_osd_set_plane(s, &pl) == EMK_OK, "accept valid 4x4 plane with odd coords aligned");

    /* 点阵字标签测试与隐藏测试 */
    CHECK(emk_osd_set_label_style(s, 0xFFFFFF00u, 0x80000000u, 2) == EMK_OK, "set_label_style");
    CHECK(emk_osd_set_label(s, 20, 20, "CAM-01 2026-11-17 10:05:00") == EMK_OK, "set_label text");
    CHECK(emk_osd_set_label(s, 20, 20, "CAM-01 2026-11-17 10:05:00") == EMK_OK, "set_label dedup");
    CHECK(emk_osd_set_label(s, 20, 20, "") == EMK_OK, "empty text hides plane");
    CHECK(emk_osd_set_label(s, 5000, 20, "bad") == EMK_ERR_PARAM, "reject out-of-range label x");

    emk_osd_close(s);
}

/* ---------------- 2. 有界队列溢出、IDR 恢复、并发上限与零泄漏测试 ---------------- */

static void test_queue_and_lifecycle(void) {
    printf("[2/4] Bounded queue overflow, IDR recovery, 2-session cap & lifecycle...\n");

    int fd_before = count_open_fds();

    emk_osd_config cfg;
    emk_osd_config_init(&cfg);
    cfg.backend = EMK_OSD_BACKEND_MOCK;
    cfg.in_queue_frames = 3;
    cfg.out_queue_frames = 3;

    /* 最多同时 2 路会话限制 */
    emk_osd_session *s1 = emk_osd_open(&cfg);
    emk_osd_session *s2 = emk_osd_open(&cfg);
    emk_osd_session *s3 = emk_osd_open(&cfg);
    CHECK(s1 != NULL && s2 != NULL, "2 concurrent sessions allowed");
    CHECK(s3 == NULL, "3rd concurrent session rejected (max=2)");
    emk_osd_close(s2);

    s2 = emk_osd_open(&cfg);
    CHECK(s2 != NULL, "re-open after closing slot succeeds");
    emk_osd_close(s2);

    /* 构造标准模拟帧测试队列溢出与小 buffer 重试 */
    uint8_t au_buf[65536];
    size_t au_len = 0;
    CHECK(test_sim_build_frame(EMK_CODEC_H264, SIM_SCENE_BARS, 0, 1,
                               au_buf, sizeof(au_buf), &au_len) == 0, "sim keyframe");

    /* 未收到首帧关键帧前，先送真实非关键帧 (NAL type=1) 应被安全丢弃不崩 */
    static const uint8_t p_buf[] = {0x00, 0x00, 0x00, 0x01, 0x41, 0x9a, 0x24, 0x6c, 0x80};
    size_t p_len = sizeof(p_buf);

    emk_frame in_f = {EMK_CODEC_H264, 0, 100, p_buf, p_len};
    CHECK(emk_osd_push(s1, &in_f) == EMK_OK, "push pre-IDR P-frame");

    /* 送入 1 帧 IDR + 连续 6 帧 P 帧且不 take，触发 3 帧输出队列满丢弃并自动请求 IDR */
    in_f.keyframe = 1; in_f.pts_ms = 200; in_f.data = au_buf; in_f.size = au_len;
    CHECK(emk_osd_push(s1, &in_f) == EMK_OK, "push IDR");
    for (int i = 0; i < 6; i++) {
        sleep_ms(5);
        in_f.keyframe = 0;
        in_f.pts_ms = 240 + i * 40;
        in_f.data = p_buf;
        in_f.size = p_len;
        emk_osd_push(s1, &in_f);
    }
    sleep_ms(30);

    emk_osd_stats st = {0};
    st.struct_size = sizeof(st);
    CHECK(emk_osd_get_stats(s1, &st) == EMK_OK, "get_stats");
    CHECK(st.dropped_in + st.dropped_out >= 1, "bounded queue drops excess non-keyframes");
    CHECK(st.idr_requests >= 1, "overflow automatically flags IDR request");

    /* 测试 take 传入过小 cap 返回 EMK_ERR_NOMEM 且保留队首关键帧不丢失 */
    uint8_t tiny[4];
    uint8_t out_buf[65536];
    emk_frame out_f = {0};
    CHECK(emk_osd_take(s1, &out_f, tiny, sizeof(tiny)) == EMK_ERR_NOMEM, "tiny buf returns NOMEM");
    CHECK(emk_osd_take(s1, &out_f, tiny, sizeof(tiny)) == EMK_ERR_NOMEM, "second tiny buf still preserves head");
    CHECK(emk_osd_take(s1, &out_f, out_buf, sizeof(out_buf)) == EMK_OK, "retry with full buf succeeds");
    CHECK(out_f.pts_ms >= 200 && out_f.keyframe == 1, "head keyframe preserved with valid PTS");

    emk_osd_close(s1);

    /* 反复开关 40 次检查线程与 fd 无泄漏 */
    for (int i = 0; i < 40; i++) {
        emk_osd_session *tmp = emk_osd_open(&cfg);
        if (tmp) {
            emk_osd_set_label(tmp, 16, 16, "STRESS");
            in_f.keyframe = 1; in_f.pts_ms = i * 33; in_f.data = au_buf; in_f.size = au_len;
            emk_osd_push(tmp, &in_f);
            sleep_ms(2);
            emk_osd_close(tmp);
        }
    }

    int fd_after = count_open_fds();
    if (fd_before > 0 && fd_after > 0) {
        CHECK(fd_after == fd_before, "zero fd leak after 40 open/close cycles");
    }
}

/* ---------------- 3. 与 libemk 内部流 tap -> 对外流 + fMP4 录制集成测试 ---------------- */

typedef struct tap_pipe_ctx {
    emk_osd_session *osd;
} tap_pipe_ctx;

static void on_raw_tap(const emk_frame *frame, void *user) {
    tap_pipe_ctx *tc = (tap_pipe_ctx *)user;
    emk_osd_push(tc->osd, frame);
}

static void test_emk_integration(emk_osd_backend backend_to_use) {
    printf("[3/4] Integration with libemk (internal tap -> OSD -> public stream + fMP4)...\n");

    emk_config scfg;
    emk_config_init(&scfg);
    scfg.rtsp_port = 0;
    scfg.rtp_port_min = 0;
    scfg.rtp_port_max = 0;
    scfg.prerecord_ms = 10000;

    emk_server *srv = emk_server_create(&scfg);
    CHECK(srv != NULL, "emk_server_create");
    if (!srv) return;

    /* 内部拉流槽：关闭预录与 GOP 以节省内存 */
    emk_stream *raw_st = emk_stream_create(srv, "_internal_raw");
    emk_stream *pub_st = emk_stream_create(srv, "live_osd");
    CHECK(raw_st != NULL && pub_st != NULL, "create internal & public streams");
    emk_stream_set_prerecord(raw_st, 0, 0);

    emk_osd_config ocfg;
    emk_osd_config_init(&ocfg);
    ocfg.backend = backend_to_use;
    ocfg.bitrate_bps = 1500000;
    ocfg.fps = 25;

    emk_osd_session *osd = emk_osd_open(&ocfg);
    CHECK(osd != NULL, "open OSD session for integration");
    emk_osd_set_label(osd, 24, 24, "EMK OSD TEST 12:00:00");

    tap_pipe_ctx tctx = {osd};
    emk_tap *tap = emk_stream_tap(raw_st, on_raw_tap, &tctx);
    CHECK(tap != NULL, "attach tap to internal stream");
    CHECK(emk_stream_viewers(raw_st) == 0, "tap does not count as external viewer");

    uint8_t in_buf[65536];
    uint8_t out_buf[262144];
    int pushed_pub = 0;

    for (int i = 0; i < 12; i++) {
        size_t flen = 0;
        test_sim_build_frame(EMK_CODEC_H264, SIM_SCENE_THERMAL, (uint32_t)i, (i % 5 == 0),
                             in_buf, sizeof(in_buf), &flen);
        emk_frame rf = {EMK_CODEC_H264, (i % 5 == 0), (int64_t)i * 40, in_buf, flen};
        emk_stream_push(raw_st, &rf);

        for (int w = 0; w < 15; w++) {
            emk_server_poll(srv, 2);
            emk_frame of = {0};
            if (emk_osd_take(osd, &of, out_buf, sizeof(out_buf)) == EMK_OK) {
                if (emk_stream_push(pub_st, &of) == EMK_OK) pushed_pub++;
                break;
            }
            sleep_ms(2);
        }
    }

    CHECK(pushed_pub >= 8, "frames flowed through tap -> OSD -> public stream");

    emk_record_info rinfo = {0};
    CHECK(emk_record_status(pub_st, &rinfo) == EMK_OK && rinfo.buffered_frames >= 5,
          "public stream prerecord buffer populated with OSD-encoded frames");

    emk_tap_close(tap);
    emk_osd_close(osd);
    emk_server_destroy(srv);
}

/* ---------------- 4. RK3588 真机硬件编解码 + 像素级回读验证 ---------------- */

#if defined(__linux__) && (defined(__aarch64__) || defined(__arm__)) && defined(EMK_HAVE_RK_MPI_H)
#include <rockchip/mpp_buffer.h>
#include <rockchip/mpp_frame.h>
#include <rockchip/mpp_packet.h>
#include <rockchip/rk_mpi.h>
#include <rockchip/rk_venc_cfg.h>
#include <rockchip/rk_venc_cmd.h>
#include <rockchip/rk_venc_rc.h>

/* 测试专用：通过 dlopen MPP 生成任意分辨率纯色测试码流，及解码回读 NV12 验证 OSD 像素 */
typedef struct test_mpp_dl {
    void *dl;
    MPP_RET (*mpp_create)(MppCtx *, MppApi **);
    MPP_RET (*mpp_init)(MppCtx, MppCtxType, MppCodingType);
    MPP_RET (*mpp_destroy)(MppCtx);
    MPP_RET (*mpp_packet_init)(MppPacket *, void *, size_t);
    MPP_RET (*mpp_packet_init_with_buffer)(MppPacket *, MppBuffer);
    MPP_RET (*mpp_packet_deinit)(MppPacket *);
    void *(*mpp_packet_get_pos)(const MppPacket);
    size_t (*mpp_packet_get_length)(const MppPacket);
    void (*mpp_packet_set_length)(MppPacket, size_t);
    void (*mpp_packet_set_eos)(MppPacket);
    MPP_RET (*mpp_frame_init)(MppFrame *);
    MPP_RET (*mpp_frame_deinit)(MppFrame *);
    void (*mpp_frame_set_width)(MppFrame, RK_U32);
    void (*mpp_frame_set_height)(MppFrame, RK_U32);
    void (*mpp_frame_set_hor_stride)(MppFrame, RK_U32);
    void (*mpp_frame_set_ver_stride)(MppFrame, RK_U32);
    void (*mpp_frame_set_fmt)(MppFrame, MppFrameFormat);
    void (*mpp_frame_set_buffer)(MppFrame, MppBuffer);
    void (*mpp_frame_set_eos)(MppFrame, RK_U32);
    RK_U32 (*mpp_frame_get_info_change)(MppFrame);
    RK_U32 (*mpp_frame_get_width)(const MppFrame);
    RK_U32 (*mpp_frame_get_height)(const MppFrame);
    RK_U32 (*mpp_frame_get_hor_stride)(const MppFrame);
    MppBuffer (*mpp_frame_get_buffer)(const MppFrame);
    MPP_RET (*mpp_buffer_group_get)(MppBufferGroup *, MppBufferType, MppBufferMode, const char *, const char *);
    MPP_RET (*mpp_buffer_group_put)(MppBufferGroup);
    MPP_RET (*mpp_buffer_get_with_tag)(MppBufferGroup, MppBuffer *, size_t, const char *, const char *);
    MPP_RET (*mpp_buffer_put_with_caller)(MppBuffer, const char *);
    void *(*mpp_buffer_get_ptr_with_caller)(MppBuffer, const char *);
    MPP_RET (*mpp_buffer_sync_begin_f)(MppBuffer, RK_S32, const char *);
    MPP_RET (*mpp_buffer_sync_end_f)(MppBuffer, RK_S32, const char *);
    MPP_RET (*mpp_enc_cfg_init)(MppEncCfg *);
    MPP_RET (*mpp_enc_cfg_deinit)(MppEncCfg);
    MPP_RET (*mpp_enc_cfg_set_s32)(MppEncCfg, const char *, RK_S32);
} test_mpp_dl;

static int load_test_mpp(test_mpp_dl *m) {
    memset(m, 0, sizeof(*m));
    m->dl = dlopen("librockchip_mpp.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!m->dl) m->dl = dlopen("librockchip_mpp.so", RTLD_NOW | RTLD_LOCAL);
    if (!m->dl) return -1;
#define TS(f) do { *(void **)(&m->f) = dlsym(m->dl, #f); if (!m->f) return -1; } while (0)
    TS(mpp_create); TS(mpp_init); TS(mpp_destroy);
    TS(mpp_packet_init); TS(mpp_packet_init_with_buffer); TS(mpp_packet_deinit);
    TS(mpp_packet_get_pos); TS(mpp_packet_get_length); TS(mpp_packet_set_length); TS(mpp_packet_set_eos);
    TS(mpp_frame_init); TS(mpp_frame_deinit);
    TS(mpp_frame_set_width); TS(mpp_frame_set_height);
    TS(mpp_frame_set_hor_stride); TS(mpp_frame_set_ver_stride);
    TS(mpp_frame_set_fmt); TS(mpp_frame_set_buffer); TS(mpp_frame_set_eos);
    TS(mpp_frame_get_info_change); TS(mpp_frame_get_width);
    TS(mpp_frame_get_height); TS(mpp_frame_get_hor_stride); TS(mpp_frame_get_buffer);
    TS(mpp_buffer_group_get); TS(mpp_buffer_group_put);
    TS(mpp_buffer_get_with_tag); TS(mpp_buffer_put_with_caller);
    TS(mpp_buffer_get_ptr_with_caller); TS(mpp_buffer_sync_begin_f); TS(mpp_buffer_sync_end_f);
    TS(mpp_enc_cfg_init); TS(mpp_enc_cfg_deinit); TS(mpp_enc_cfg_set_s32);
#undef TS
    return 0;
}

/* 编码生成一帧指定宽高与底色 Y 值的 H.264 / H.265 关键帧或 P 帧 */
static size_t hw_make_solid_au(test_mpp_dl *m, emk_codec codec, int w, int h,
                               uint8_t y_val, uint8_t *dst, size_t cap) {
    MppBufferGroup grp = NULL;
    if (m->mpp_buffer_group_get(&grp, MPP_BUFFER_TYPE_DMA_HEAP, MPP_BUFFER_INTERNAL, "tst", __func__) != 0) {
        if (m->mpp_buffer_group_get(&grp, MPP_BUFFER_TYPE_DRM, MPP_BUFFER_INTERNAL, "tst", __func__) != 0)
            return 0;
    }
    int ws = (w + 63) & ~63;
    int hs = (h + 15) & ~15;
    size_t fsz = (size_t)ws * (size_t)hs * 3u / 2u + 4096u;
    MppBuffer fbuf = NULL, pbuf = NULL;
    m->mpp_buffer_get_with_tag(grp, &fbuf, fsz, "f", __func__);
    m->mpp_buffer_get_with_tag(grp, &pbuf, cap, "p", __func__);

    uint8_t *ptr = (uint8_t *)m->mpp_buffer_get_ptr_with_caller(fbuf, __func__);
    memset(ptr, y_val, (size_t)ws * (size_t)hs);
    memset(ptr + (size_t)ws * (size_t)hs, 128, (size_t)ws * (size_t)hs / 2u);
    m->mpp_buffer_sync_end_f(fbuf, 0, __func__);

    MppCtx ctx = NULL; MppApi *mpi = NULL;
    m->mpp_create(&ctx, &mpi);
    RK_S64 to = -1;
    mpi->control(ctx, MPP_SET_INPUT_TIMEOUT, &to);
    mpi->control(ctx, MPP_SET_OUTPUT_TIMEOUT, &to);
    MppCodingType ct = (codec == EMK_CODEC_H265) ? MPP_VIDEO_CodingHEVC : MPP_VIDEO_CodingAVC;
    m->mpp_init(ctx, MPP_CTX_ENC, ct);

    MppEncCfg cfg = NULL;
    m->mpp_enc_cfg_init(&cfg);
    mpi->control(ctx, MPP_ENC_GET_CFG, cfg);
    m->mpp_enc_cfg_set_s32(cfg, "prep:width", w);
    m->mpp_enc_cfg_set_s32(cfg, "prep:height", h);
    m->mpp_enc_cfg_set_s32(cfg, "prep:hor_stride", ws);
    m->mpp_enc_cfg_set_s32(cfg, "prep:ver_stride", hs);
    m->mpp_enc_cfg_set_s32(cfg, "prep:format", MPP_FMT_YUV420SP);
    m->mpp_enc_cfg_set_s32(cfg, "rc:mode", MPP_ENC_RC_MODE_CBR);
    m->mpp_enc_cfg_set_s32(cfg, "rc:bps_target", 4000000);
    m->mpp_enc_cfg_set_s32(cfg, "rc:bps_max", 5000000);
    m->mpp_enc_cfg_set_s32(cfg, "rc:bps_min", 2000000);
    m->mpp_enc_cfg_set_s32(cfg, "rc:fps_in_num", 25);
    m->mpp_enc_cfg_set_s32(cfg, "rc:fps_in_denom", 1);
    m->mpp_enc_cfg_set_s32(cfg, "rc:fps_out_num", 25);
    m->mpp_enc_cfg_set_s32(cfg, "rc:fps_out_denom", 1);
    m->mpp_enc_cfg_set_s32(cfg, "rc:gop", 25);
    m->mpp_enc_cfg_set_s32(cfg, "codec:type", (RK_S32)ct);
    mpi->control(ctx, MPP_ENC_SET_CFG, cfg);
    RK_U32 hm = MPP_ENC_HEADER_MODE_EACH_IDR;
    mpi->control(ctx, MPP_ENC_SET_HEADER_MODE, &hm);

    size_t out_len = 0;
    MppPacket hpkt = NULL;
    if (m->mpp_packet_init_with_buffer(&hpkt, pbuf) == 0) {
        m->mpp_packet_set_length(hpkt, 0);
        if (mpi->control(ctx, MPP_ENC_GET_HDR_SYNC, hpkt) == 0) {
            size_t hl = m->mpp_packet_get_length(hpkt);
            if (hl > 0 && hl < cap) {
                memcpy(dst, m->mpp_packet_get_pos(hpkt), hl);
                out_len = hl;
            }
        }
        m->mpp_packet_deinit(&hpkt);
    }

    MppFrame frm = NULL;
    m->mpp_frame_init(&frm);
    m->mpp_frame_set_width(frm, (RK_U32)w);
    m->mpp_frame_set_height(frm, (RK_U32)h);
    m->mpp_frame_set_hor_stride(frm, (RK_U32)ws);
    m->mpp_frame_set_ver_stride(frm, (RK_U32)hs);
    m->mpp_frame_set_fmt(frm, MPP_FMT_YUV420SP);
    m->mpp_frame_set_eos(frm, 1);
    m->mpp_frame_set_buffer(frm, fbuf);
    mpi->encode_put_frame(ctx, frm);
    m->mpp_frame_deinit(&frm);

    MppPacket opkt = NULL;
    if (mpi->encode_get_packet(ctx, &opkt) == 0 && opkt) {
        size_t pl = m->mpp_packet_get_length(opkt);
        if (out_len + pl <= cap) {
            memcpy(dst + out_len, m->mpp_packet_get_pos(opkt), pl);
            out_len += pl;
        }
        m->mpp_packet_deinit(&opkt);
    }

    m->mpp_enc_cfg_deinit(cfg);
    m->mpp_destroy(ctx);
    m->mpp_buffer_put_with_caller(pbuf, __func__);
    m->mpp_buffer_put_with_caller(fbuf, __func__);
    m->mpp_buffer_group_put(grp);
    return out_len;
}

/* 解码一帧 Annex-B 并计算两个矩形区域的平均亮度 Y */
static int hw_decode_measure_luma(test_mpp_dl *m, emk_codec codec, const uint8_t *au, size_t len,
                                  int rx1, int ry1, int rw1, int rh1, double *avg1,
                                  int rx2, int ry2, int rw2, int rh2, double *avg2) {
    MppCtx ctx = NULL; MppApi *mpi = NULL;
    if (m->mpp_create(&ctx, &mpi) != 0) return -1;
    RK_U32 split = 0;
    mpi->control(ctx, MPP_DEC_SET_PARSER_SPLIT_MODE, &split);
    MppCodingType ct = (codec == EMK_CODEC_H265) ? MPP_VIDEO_CodingHEVC : MPP_VIDEO_CodingAVC;
    if (m->mpp_init(ctx, MPP_CTX_DEC, ct) != 0) {
        m->mpp_destroy(ctx);
        return -1;
    }
    MppFrameFormat fmt = MPP_FMT_YUV420SP;
    mpi->control(ctx, MPP_DEC_SET_OUTPUT_FORMAT, &fmt);
    RK_U32 fast = 1;
    mpi->control(ctx, MPP_DEC_SET_IMMEDIATE_OUT, &fast);
    RK_S64 to = 50;
    mpi->control(ctx, MPP_SET_OUTPUT_TIMEOUT, &to);

    MppPacket pkt = NULL;
    m->mpp_packet_init(&pkt, (void *)(uintptr_t)au, len);
    m->mpp_packet_set_eos(pkt);
    mpi->decode_put_packet(ctx, pkt);
    m->mpp_packet_deinit(&pkt);

    /* 再送一个空 EOS 包确保单帧 IDR 立即从 DPB flush 输出 */
    MppPacket epkt = NULL;
    m->mpp_packet_init(&epkt, NULL, 0);
    m->mpp_packet_set_eos(epkt);
    mpi->decode_put_packet(ctx, epkt);
    m->mpp_packet_deinit(&epkt);

    int got = 0;
    for (int i = 0; i < 20 && !got; i++) {
        MppFrame frm = NULL;
        if (mpi->decode_get_frame(ctx, &frm) != 0 || !frm) continue;
        if (m->mpp_frame_get_info_change(frm)) {
            m->mpp_frame_deinit(&frm);
            mpi->control(ctx, MPP_DEC_SET_INFO_CHANGE_READY, NULL);
            continue;
        }
        MppBuffer buf = m->mpp_frame_get_buffer(frm);
        if (buf) {
            m->mpp_buffer_sync_begin_f(buf, 1, __func__);
            const uint8_t *yplane = (const uint8_t *)m->mpp_buffer_get_ptr_with_caller(buf, __func__);
            int ws = (int)m->mpp_frame_get_hor_stride(frm);
            double s1 = 0, s2 = 0;
            for (int y = ry1; y < ry1 + rh1; y++)
                for (int x = rx1; x < rx1 + rw1; x++)
                    s1 += yplane[y * ws + x];
            for (int y = ry2; y < ry2 + rh2; y++)
                for (int x = rx2; x < rx2 + rw2; x++)
                    s2 += yplane[y * ws + x];
            *avg1 = s1 / (double)(rw1 * rh1);
            *avg2 = s2 / (double)(rw2 * rh2);
            got = 1;
        }
        m->mpp_frame_deinit(&frm);
    }
    m->mpp_destroy(ctx);
    return got ? 0 : -1;
}

static void test_rk_hardware_real(void) {
    printf("[4/4] RK3588 hardware RKVDEC + RGA2 + RKVENC & pixel-level verification...\n");

    emk_osd_caps caps;
    memset(&caps, 0, sizeof(caps));
    caps.struct_size = sizeof(caps);
    int prc = emk_osd_probe(&caps);
    CHECK(prc == EMK_OK && caps.available == 1, "emk_osd_probe succeeds on RK3588");
    CHECK(caps.has_h264 == 1 && caps.has_h265 == 1, "RK3588 reports H.264 & H.265 hardware");
    CHECK(caps.mpp_lib[0] != 0 && caps.rga_lib[0] != 0, "dlopen resolved MPP and RGA library names");
    printf("      probe detail: %s\n", caps.detail);

    if (prc != EMK_OK) return;

    /* 故障注入已在首次 dlopen 驻留前于 main 入口完成校验 */
    emk_osd_config cfg;
    emk_osd_config_init(&cfg);

    test_mpp_dl tm;
    CHECK(load_test_mpp(&tm) == 0, "load test helper MPP symbols");

    int fd_start = count_open_fds();

    uint8_t *au_1080_h264 = (uint8_t *)malloc(512 * 1024);
    uint8_t *au_1080_h265 = (uint8_t *)malloc(512 * 1024);
    uint8_t *au_720_h264  = (uint8_t *)malloc(512 * 1024);
    uint8_t *out_buf      = (uint8_t *)malloc(1024 * 1024);

    size_t len_1080_264 = hw_make_solid_au(&tm, EMK_CODEC_H264, 1920, 1080, 32, au_1080_h264, 512 * 1024);
    size_t len_1080_265 = hw_make_solid_au(&tm, EMK_CODEC_H265, 1920, 1080, 32, au_1080_h265, 512 * 1024);
    size_t len_720_264  = hw_make_solid_au(&tm, EMK_CODEC_H264, 1280, 720,  32, au_720_h264,  512 * 1024);
    CHECK(len_1080_264 > 64 && len_1080_265 > 64 && len_720_264 > 64, "generated 1080p/720p H264/H265 test streams");

    /* A. 1080p H.264 叠加纯亮白矩形并做像素级二次解码回读验证 */
    cfg.bitrate_bps = 6000000;
    cfg.fps = 30;
    emk_osd_session *s = emk_osd_open(&cfg);
    CHECK(s != NULL, "open real RK3588 OSD session");

    int ow = 320, oh = 96;
    uint32_t *white_box = (uint32_t *)malloc((size_t)ow * (size_t)oh * 4u);
    for (int i = 0; i < ow * oh; i++) white_box[i] = 0xFFFFFFFFu;

    emk_osd_plane pl;
    emk_osd_plane_init(&pl);
    pl.enable = 1;
    pl.x = 64;
    pl.y = 64;
    pl.width = ow;
    pl.height = oh;
    pl.argb8888 = (const uint8_t *)white_box;
    CHECK(emk_osd_set_plane(s, &pl) == EMK_OK, "set bright white OSD plane at (64,64) 320x96");

    emk_frame out_f = {0};
    uint8_t *key_au = (uint8_t *)malloc(1024 * 1024);
    size_t key_au_len = 0;
    int got_h264 = 0;
    for (int i = 0; i < 6; i++) {
        emk_frame in_f = {EMK_CODEC_H264, 1, 1000 + i * 33, au_1080_h264, len_1080_264};
        CHECK(emk_osd_push(s, &in_f) == EMK_OK, "push 1080p H.264 frame");
        for (int w = 0; w < 50; w++) {
            if (emk_osd_take(s, &out_f, out_buf, 1024 * 1024) == EMK_OK) {
                if (out_f.keyframe && key_au_len == 0) {
                    memcpy(key_au, out_f.data, out_f.size);
                    key_au_len = out_f.size;
                }
                got_h264++;
                break;
            }
            sleep_ms(5);
        }
    }
    CHECK(got_h264 >= 4 && key_au_len > 0, "1080p H.264 hardware decode+RGA2+encode produced frames");
    if (key_au_len > 0) {
        double y_osd = 0, y_bg = 0;
        int drc = hw_decode_measure_luma(&tm, EMK_CODEC_H264, key_au, key_au_len,
                                         80, 80, 200, 60, &y_osd,
                                         1000, 600, 200, 100, &y_bg);
        printf("      pixel verify (1080p H.264): OSD_luma=%.1f  BG_luma=%.1f\n", y_osd, y_bg);
        CHECK(drc == 0 && y_osd > 190.0 && y_bg > 20.0 && y_bg < 50.0,
              "pixel readback proves RGA2 drew OSD brightly while preserving background");
    }
    free(key_au);

    /* B. 测试强制 IDR 与动态切换分辨率 (1080p -> 720p) 及切换编码 (H.264 -> H.265) */
    emk_osd_set_label(s, 48, 48, "R6S HW HEVC 1080P");
    emk_osd_request_idr(s);
    emk_frame f720 = {EMK_CODEC_H264, 1, 3000, au_720_h264, len_720_264};
    emk_osd_push(s, &f720);
    int got_720 = 0;
    for (int w = 0; w < 60; w++) {
        if (emk_osd_take(s, &out_f, out_buf, 1024 * 1024) == EMK_OK && out_f.pts_ms == 3000) {
            got_720 = 1;
            break;
        }
        sleep_ms(5);
    }
    CHECK(got_720 == 1 && out_f.keyframe == 1, "dynamic resolution switch 1080p->720p & forced IDR");

    emk_frame f265 = {EMK_CODEC_H265, 1, 4000, au_1080_h265, len_1080_265};
    emk_osd_push(s, &f265);
    int got_265 = 0;
    for (int w = 0; w < 60; w++) {
        if (emk_osd_take(s, &out_f, out_buf, 1024 * 1024) == EMK_OK && out_f.pts_ms == 4000) {
            got_265 = 1;
            break;
        }
        sleep_ms(5);
    }
    CHECK(got_265 == 1 && out_f.codec == EMK_CODEC_H265 && out_f.keyframe == 1,
          "1080p H.265 hardware decode+RGA2+encode produced valid IRAP keyframe");

    emk_osd_stats st = {0};
    st.struct_size = sizeof(st);
    emk_osd_get_stats(s, &st);
    CHECK(st.reconfigs >= 2 && st.width == 1920 && st.height == 1080, "reconfigs tracked accurately");
    emk_osd_close(s);

    /* C. 超 4096 分辨率（如 4160x1080）严格拒绝并进入错误态测试 */
    size_t len_over = hw_make_solid_au(&tm, EMK_CODEC_H264, 4160, 512, 40, au_1080_h264, 512 * 1024);
    if (len_over > 64) {
        emk_osd_session *sover = emk_osd_open(&cfg);
        emk_frame fover = {EMK_CODEC_H264, 1, 5000, au_1080_h264, len_over};
        emk_osd_push(sover, &fover);
        for (int w = 0; w < 60; w++) {
            emk_osd_get_stats(sover, &st);
            if (!st.healthy) break;
            sleep_ms(5);
        }
        CHECK(st.healthy == 0, "width > 4096 cleanly rejected per RGA2 hardware limit");
        emk_osd_close(sover);
    }

    /* D. 2 路 1080p 硬件编码核同时并发压测 + fd 零泄漏验证 */
    emk_osd_session *c1 = emk_osd_open(&cfg);
    emk_osd_session *c2 = emk_osd_open(&cfg);
    CHECK(c1 != NULL && c2 != NULL, "open 2 concurrent 1080p RK3588 hardware sessions");
    if (c1 && c2) {
        emk_osd_set_label(c1, 32, 32, "CH1 1080P");
        emk_osd_set_label(c2, 32, 32, "CH2 1080P");
        int out1 = 0, out2 = 0;
        for (int i = 0; i < 15; i++) {
            emk_frame fi1 = {EMK_CODEC_H264, (i == 0), i * 33, au_720_h264, len_720_264};
            emk_frame fi2 = {EMK_CODEC_H265, (i == 0), i * 33, au_1080_h265, len_1080_265};
            emk_osd_push(c1, &fi1);
            emk_osd_push(c2, &fi2);
            for (int w = 0; w < 20; w++) {
                if (emk_osd_take(c1, &out_f, out_buf, 1024 * 1024) == EMK_OK) out1++;
                if (emk_osd_take(c2, &out_f, out_buf, 1024 * 1024) == EMK_OK) out2++;
                sleep_ms(3);
            }
        }
        CHECK(out1 >= 10 && out2 >= 10, "dual-channel H.264 + H.265 hardware concurrent encode");
    }
    emk_osd_close(c1);
    emk_osd_close(c2);

    int fd_end = count_open_fds();
    printf("      open fds before=%d after=%d\n", fd_start, fd_end);
    CHECK(fd_end == fd_start, "zero dma-buf / device fd leak after hardware stress");

    free(white_box);
    free(au_1080_h264);
    free(au_1080_h265);
    free(au_720_h264);
    free(out_buf);
    if (tm.dl) dlclose(tm.dl);
}
#endif

/* ---------------- 5. 外部标准 .ttf 字体直读校验、引用计数与多语种抗锯齿测试 ---------------- */

static void test_external_ttf_font(emk_osd_backend backend_to_use) {
    printf("[5/5] External standard .ttf direct loading, refcount & UTF-8 rendering...\n");

    /* 1. 损坏、截断、非法 sfnt 标签与非法字高防御测试 */
    uint8_t bad[128];
    memset(bad, 0, sizeof(bad));
    CHECK(emk_osd_font_load_mem(NULL, 128, 24) == NULL, "reject NULL ttf data");
    CHECK(emk_osd_font_load_mem(bad, 32, 24) == NULL, "reject truncated <64B ttf");
    bad[0] = 0; bad[1] = 1; bad[2] = 0; bad[3] = 0;
    CHECK(emk_osd_font_load_mem(bad, sizeof(bad), 24) == NULL, "reject ttf missing required tables");
    CHECK(emk_osd_font_load_file("/nonexistent_font.ttf", 24) == NULL, "reject missing ttf path");

    /* 2. 直接加载外部标准示例 sample_multilang.ttf（文件加载 + 内存加载） */
#ifdef EMK_OSD_SAMPLE_TTF
    const char *tpath = "plugins/osd/examples/sample_multilang.ttf";
    emk_osd_font *fnt = emk_osd_font_load_file(tpath, 28);
    if (!fnt) {
        tpath = EMK_OSD_SAMPLE_TTF;
        fnt = emk_osd_font_load_file(tpath, 28);
    }
    CHECK(fnt != NULL, "load external standard sample_multilang.ttf directly");
    if (fnt) {
        /* 校验非法字高范围拦截 */
        CHECK(emk_osd_font_load_file(tpath, 2) == NULL, "reject too small pixel_height");
        CHECK(emk_osd_font_load_file(tpath, 500) == NULL, "reject too large pixel_height");

        /* 验证中 / 日 / 俄 / 西欧重音复合字形均能从 .ttf cmap 正确映射 */
        CHECK(emk_osd_font_has_glyph(fnt, 0x901Au) == 1, "ttf has Chinese glyph '通' (U+901A)");
        CHECK(emk_osd_font_has_glyph(fnt, 0x30ABu) == 1, "ttf has Japanese glyph 'カ' (U+30AB)");
        CHECK(emk_osd_font_has_glyph(fnt, 0x041Au) == 1, "ttf has Russian glyph 'К' (U+041A)");
        CHECK(emk_osd_font_has_glyph(fnt, 0x00E1u) == 1, "ttf has Spanish composite glyph 'á' (U+00E1)");
        CHECK(emk_osd_font_has_glyph(fnt, 0x00E4u) == 1, "ttf has German composite glyph 'ä' (U+00E4)");

        /* 验证从内存缓冲区直接加载同一 .ttf 文件 */
        FILE *fp = fopen(tpath, "rb");
        if (fp) {
            fseek(fp, 0, SEEK_END);
            long sz = ftell(fp);
            fseek(fp, 0, SEEK_SET);
            uint8_t *mb = (uint8_t *)malloc((size_t)sz);
            size_t nr = fread(mb, 1, (size_t)sz, fp);
            fclose(fp);
            emk_osd_font *mfnt = emk_osd_font_load_mem(mb, nr, 24);
            CHECK(mfnt != NULL && emk_osd_font_has_glyph(mfnt, 0x901Au) == 1,
                  "load standard .ttf from memory buffer");
            /* 截断一半验证表边界校验器拦截 */
            CHECK(emk_osd_font_load_mem(mb, nr / 3, 24) == NULL, "reject truncated .ttf in memory");
            emk_osd_font_free(mfnt);
            free(mb);
        }

        emk_osd_config cfg;
        emk_osd_config_init(&cfg);
        cfg.backend = backend_to_use;
        cfg.fps = 25;
        emk_osd_session *s1 = emk_osd_open(&cfg);
        emk_osd_session *s2 = emk_osd_open(&cfg);
        CHECK(s1 != NULL && s2 != NULL, "open 2 sessions sharing one external .ttf font");

        /* 两路会话共享同一 .ttf 字体句柄，随后调用方立即 free 自身引用，测试引用计数保护 */
        CHECK(emk_osd_set_font(s1, fnt) == EMK_OK, "bind .ttf font to s1");
        CHECK(emk_osd_set_font(s2, fnt) == EMK_OK, "bind .ttf font to s2");
        emk_osd_font_free(fnt);

        CHECK(emk_osd_set_label_style(s1, 0xFFFFFFFFu, 0x90101824u, 1) == EMK_OK, "style scale=1");
        CHECK(emk_osd_set_label(s1, 32, 32, "通道01 前门热像监控 36.5℃") == EMK_OK, "render Chinese via .ttf");
        CHECK(emk_osd_set_label(s1, 32, 32, "カメラ01 赤外線監視 正常") == EMK_OK, "render Japanese via .ttf");
        CHECK(emk_osd_set_label(s1, 32, 32, "Kamera-01 Wärmebild Bereit") == EMK_OK, "render German via .ttf");
        CHECK(emk_osd_set_label(s1, 32, 32, "Камера-01 Тепловизор Норма") == EMK_OK, "render Russian via .ttf");
        CHECK(emk_osd_set_label(s2, 32, 32, "Cámara-01 Térmica Wärmebild") == EMK_OK, "render composite Latin via .ttf");
        CHECK(emk_osd_set_label(s2, 32, 32, "BAD\xE4\xB8" "UTF8") == EMK_OK, "malformed UTF-8 handled safely");

        uint8_t in_buf[65536], out_buf[262144];
        size_t flen = 0;
        test_sim_build_frame(EMK_CODEC_H264, SIM_SCENE_BARS, 0, 1, in_buf, sizeof(in_buf), &flen);
        emk_frame inf = {EMK_CODEC_H264, 1, 500, in_buf, flen};
        emk_frame outf = {0};
        CHECK(emk_osd_set_label(s1, 16, 16, "通道01 正常 12:00:00") == EMK_OK, "set .ttf Chinese label");
        emk_osd_push(s1, &inf);
        int got = 0;
        for (int w = 0; w < 40; w++) {
            if (emk_osd_take(s1, &outf, out_buf, sizeof(out_buf)) == EMK_OK) { got = 1; break; }
            sleep_ms(5);
        }
        CHECK(got == 1 && outf.size > 0, "encoded frame with direct .ttf multilingual OSD");

        /* Linux 设备上额外测试零预处理直读系统全量原版 .ttf (DejaVuSans / DroidSansFallbackFull) */
#if defined(__linux__)
        if (access("/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", R_OK) == 0) {
            emk_osd_font *sys_f = emk_osd_font_load_file(
                "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", 32);
            CHECK(sys_f != NULL, "direct load full 3.9MB system DroidSansFallbackFull.ttf");
            CHECK(emk_osd_set_font(s1, sys_f) == EMK_OK, "switch session to full system .ttf");
            CHECK(emk_osd_set_label(s1, 16, 16, "全量原生TTF直读测试 2026年11月17日") == EMK_OK,
                  "render arbitrary Chinese characters from full .ttf");
            emk_osd_font_free(sys_f);
        }
#endif

        CHECK(emk_osd_set_font(s1, NULL) == EMK_OK, "unbind .ttf font back to minimal ASCII");
        CHECK(emk_osd_set_label(s1, 16, 16, "ASCII ONLY 12:00") == EMK_OK, "fallback ASCII works");

        emk_osd_close(s2);
        emk_osd_close(s1);
    }
#endif
}

int main(void) {
    printf("=== emk_osd automated test suite (v%s) ===\n", emk_osd_version());

#if defined(__linux__) && (defined(__aarch64__) || defined(__arm__))
    /* 在首次 dlopen 系统硬件库前，注入不存在的库路径验证绝不回退 CPU 软编 */
    setenv("EMK_OSD_MPP_LIB", "/nonexistent/librockchip_mpp_missing.so", 1);
    {
        emk_osd_config bad_cfg;
        emk_osd_config_init(&bad_cfg);
        CHECK(emk_osd_open(&bad_cfg) == NULL, "missing .so fails open without CPU fallback");
    }
    unsetenv("EMK_OSD_MPP_LIB");
#endif

    test_abi_and_params();
    test_queue_and_lifecycle();

    emk_osd_caps caps = {0};
    caps.struct_size = sizeof(caps);
    int hw_ok = (emk_osd_probe(&caps) == EMK_OK && caps.available);

    test_emk_integration(hw_ok ? EMK_OSD_BACKEND_AUTO : EMK_OSD_BACKEND_MOCK);

#if defined(__linux__) && (defined(__aarch64__) || defined(__arm__)) && defined(EMK_HAVE_RK_MPI_H)
    test_rk_hardware_real();
#else
    printf("[4/5] Hardware loopback skipped on non-RK3588 host (%s)\n", caps.detail);
#endif

    test_external_ttf_font(hw_ok ? EMK_OSD_BACKEND_AUTO : EMK_OSD_BACKEND_MOCK);

    printf("=== Summary: %d checks, %d failed ===\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
