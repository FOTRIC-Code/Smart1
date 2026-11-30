#include "test_http.h"

#include "internal.h"
#include "test_page.h"
#include "test_sim.h"
#include "test_suite.h"

#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
#include "emk/emk_osd.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET http_fd;
#define HTTP_INVALID INVALID_SOCKET
#define MAKE_DIR(p) _mkdir(p)
#else
#include <arpa/inet.h>
#if defined(__linux__) && defined(EMK_WITH_OSD) && EMK_WITH_OSD
#include <dlfcn.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
typedef int http_fd;
#define HTTP_INVALID (-1)
#define MAKE_DIR(p) mkdir(p, 0755)
#endif

#define HTTP_MAX_CLIENTS 6
#define HTTP_LOG_LINES   32
#define HTTP_MAX_RECS    16

enum {
    MODE_IDLE = 0,
    MODE_SIM_FRAME = 1,
    MODE_PULL_RTSP = 2,
    MODE_ANNEXB_STREAM = 3
};

typedef struct au_blob {
    uint8_t *data;
    size_t size;
    int key;
} au_blob;

typedef struct http_conn {
    http_fd fd;
    char *buf;
    size_t len;
    size_t cap;
    int64_t active_ms;
} http_conn;

struct test_http {
    emk_server *srv;
    http_fd listen_fd;
    http_conn clients[HTTP_MAX_CLIENTS];
    uint16_t http_port;
    uint16_t rtsp_port;
    int quiet_console;
    int64_t start_ms;

    char target[64];
    int mode;
    char source[480];

    /* 模拟视频帧源 */
    emk_codec sim_codec;
    int sim_scene;
    int sim_fps;
    int sim_via_parser;
    uint32_t sim_seq;
    int64_t sim_next_ms;
    uint8_t *sim_buf;
    size_t sim_cap;

    /* 本机内置 RTSP 回环源（用于无外网相机时测试 RTSP 拉流） */
    int loop_on;
    emk_codec loop_codec;
    uint32_t loop_seq;
    int64_t loop_next_ms;

    /* Annex-B 连续码流输入 */
    au_blob *ab_items;
    int ab_count;
    int ab_cap;
    int ab_index;
    int ab_loop;
    int ab_fps;
    emk_codec ab_codec;
    int64_t ab_next_ms;

    /* 实时流统计（通过 emk_stream_tap 采样） */
    emk_tap *tap;
    char tap_name[64];
    uint64_t rx_frames;
    uint64_t rx_keyframes;
    uint64_t rx_bytes;
    size_t last_frame_bytes;
    int64_t rate_t0;
    uint64_t rate_f0;
    uint64_t rate_b0;
    double fps_live;
    double kbps_live;

    /* 服务端日志环形缓冲 */
    char logs[HTTP_LOG_LINES][220];
    int log_head;
    int log_count;

    /* 流请求回调与流未观看回调状态 */
    int cb_on_demand;
    int cb_auto_stop;
    int cb_reject;
    uint32_t cb_req_count;
    uint32_t cb_no_viewer_count;
    char cb_last_event[160];

    /* 预录导出与录像列表 */
    struct {
        char name[96];
        char path[160];
        uint32_t frames;
        uint64_t bytes;
        int elapsed_ms;
    } recs[HTTP_MAX_RECS];
    int rec_count;
    int rec_seq;
    char active_rec_name[96];
    char active_rec_path[160];

    /* 记录最近一次 RTSP 拉流参数，支持运行期切换直通 / OSD 管线 */
    char last_pull_url[480];
    int last_pull_loop;
    emk_codec last_pull_codec;

#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    emk_osd_caps osd_caps;
    emk_osd_session *osd;
    emk_osd_font *osd_font;
    emk_tap *osd_pull_tap;
    uint8_t *osd_out_buf;
    size_t osd_out_cap;
    int osd_pipe_on;
    int osd_label_on;
    int osd_clock_on;
    int osd_x;
    int osd_y;
    int osd_scale;
    int osd_font_px;
    int osd_bitrate_kbps;
    int64_t osd_last_tick_ms;
    char osd_text[192];
    char osd_ttf[240];
    char osd_rendered[256];

    /* 1080p 硬件彩条预生成缓存（模拟场景 4） */
    uint8_t *hd_au[30];
    size_t hd_len[30];
    int hd_key[30];
    emk_codec hd_codec;
    int hd_ready;
#endif
};

static void set_nb_fd(http_fd fd) {
#ifdef _WIN32
    u_long mode = 1;
    ioctlsocket(fd, FIONBIO, &mode);
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#endif
}

static void close_http_fd(http_fd fd) {
    if (fd == HTTP_INVALID) return;
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
}

static int send_all(http_fd fd, const void *data, size_t len) {
    const char *p = (const char *)data;
    size_t off = 0;
    int spins = 0;
    while (off < len) {
        int chunk = (len - off > 65536u) ? 65536 : (int)(len - off);
        int n = send(fd, p + off, chunk, 0);
        if (n > 0) {
            off += (size_t)n;
            spins = 0;
            continue;
        }
        if (n < 0) {
#ifdef _WIN32
            int e = WSAGetLastError();
            if ((e == WSAEWOULDBLOCK || e == WSAEINPROGRESS) && spins++ < 60) {
                WSAPOLLFD pf;
                pf.fd = fd;
                pf.events = POLLOUT;
                pf.revents = 0;
                WSAPoll(&pf, 1, 15);
                continue;
            }
#else
            if ((errno == EAGAIN || errno == EWOULDBLOCK) && spins++ < 60) {
                struct pollfd pf;
                pf.fd = fd;
                pf.events = POLLOUT;
                pf.revents = 0;
                poll(&pf, 1, 15);
                continue;
            }
#endif
        }
        return -1;
    }
    return 0;
}

static void conn_drop(http_conn *c) {
    close_http_fd(c->fd);
    c->fd = HTTP_INVALID;
    c->len = 0;
}

static void reply_raw(http_conn *c, int code, const char *text, const char *ctype,
                      const void *body, size_t len) {
    char hdr[420];
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %u\r\n"
                     "Cache-Control: no-store\r\n"
                     "Connection: close\r\n"
                     "Access-Control-Allow-Origin: *\r\n\r\n",
                     code, text, ctype, (unsigned)len);
    if (n > 0) send_all(c->fd, hdr, (size_t)n);
    if (len && body) send_all(c->fd, body, len);
    conn_drop(c);
}

static void reply_json(http_conn *c, int code, const char *json) {
    const char *text = (code >= 200 && code < 300) ? "OK" : (code == 400 ? "Bad Request" : "Error");
    reply_raw(c, code, text, "application/json; charset=utf-8", json, strlen(json));
}

static void reply_err(http_conn *c, int code, const char *msg) {
    char buf[512];
    char esc[360];
    size_t j = 0;
    for (size_t i = 0; msg && msg[i] && j + 3 < sizeof esc; i++) {
        char ch = msg[i];
        if (ch == '"' || ch == '\\') esc[j++] = '\\';
        if ((unsigned char)ch >= 32) esc[j++] = ch;
    }
    esc[j] = 0;
    snprintf(buf, sizeof buf, "{\"ok\":false,\"error\":\"%s\"}", esc);
    reply_json(c, code, buf);
}

static void json_escape(const char *in, char *out, size_t cap) {
    size_t j = 0;
    if (!cap) return;
    for (size_t i = 0; in && in[i] && j + 6 < cap; i++) {
        unsigned char ch = (unsigned char)in[i];
        if (ch == '"' || ch == '\\') {
            out[j++] = '\\';
            out[j++] = (char)ch;
        } else if (ch == '\n') {
            out[j++] = '\\';
            out[j++] = 'n';
        } else if (ch == '\r') {
            continue;
        } else if (ch == '\t') {
            out[j++] = ' ';
        } else if (ch >= 32) {
            out[j++] = (char)ch;
        }
    }
    out[j] = 0;
}

static int starts_ci(const char *s, const char *lit, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char a = (unsigned char)s[i];
        unsigned char b = (unsigned char)lit[i];
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

static int hex_nib(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode(char *s) {
    char *w = s;
    for (char *r = s; *r; r++) {
        if (*r == '+') {
            *w++ = ' ';
            continue;
        }
        if (*r == '%' && hex_nib(r[1]) >= 0 && hex_nib(r[2]) >= 0) {
            *w++ = (char)((hex_nib(r[1]) << 4) | hex_nib(r[2]));
            r += 2;
            continue;
        }
        *w++ = *r;
    }
    *w = 0;
}

static int form_get(const char *body, const char *key, char *out, size_t cap) {
    size_t klen = strlen(key);
    const char *p = body ? body : "";
    if (cap) out[0] = 0;
    while (*p) {
        if ((p == body || p[-1] == '&') && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            p += klen + 1;
            size_t n = 0;
            while (*p && *p != '&' && n + 1 < cap) out[n++] = *p++;
            out[n] = 0;
            url_decode(out);
            return 0;
        }
        while (*p && *p != '&') p++;
        if (*p == '&') p++;
    }
    return -1;
}

static void log_append(test_http *h, int level, const char *msg) {
    static const char *lvl[] = {"ERR", "WRN", "INF", "DBG"};
    if (level < 0) level = 0;
    if (level > 3) level = 3;
    int64_t up = (emk_now_ms() - h->start_ms) / 1000;
    int slot = (h->log_head + h->log_count) % HTTP_LOG_LINES;
    if (h->log_count == HTTP_LOG_LINES) h->log_head = (h->log_head + 1) % HTTP_LOG_LINES;
    else h->log_count++;
    snprintf(h->logs[slot], sizeof h->logs[slot], "[%04lld s] %s %s", (long long)up, lvl[level], msg);
    if (!h->quiet_console) fprintf(stderr, "emk %s %s\n", lvl[level], msg);
}

static void on_srv_log(int level, const char *msg, void *user) {
    test_http *h = (test_http *)user;
    if (h) log_append(h, level, msg);
}

static void on_tap_stat(const emk_frame *f, void *user) {
    test_http *h = (test_http *)user;
    h->rx_frames++;
    if (f->keyframe) h->rx_keyframes++;
    h->rx_bytes += f->size;
    h->last_frame_bytes = f->size;
}

static void ensure_tap(test_http *h, const char *name) {
    emk_stream *st = emk_stream_find(h->srv, name);
    if (!st) {
        if (h->tap) {
            emk_tap_close(h->tap);
            h->tap = NULL;
            h->tap_name[0] = 0;
        }
        return;
    }
    if (h->tap && strcmp(h->tap_name, name) == 0) return;
    if (h->tap) emk_tap_close(h->tap);
    h->rx_frames = 0;
    h->rx_keyframes = 0;
    h->rx_bytes = 0;
    h->last_frame_bytes = 0;
    h->fps_live = 0.0;
    h->kbps_live = 0.0;
    h->rate_t0 = emk_now_ms();
    h->rate_f0 = 0;
    h->rate_b0 = 0;
    emk_strlcpy(h->tap_name, name, sizeof h->tap_name);
    h->tap = emk_stream_tap(st, on_tap_stat, h);
}

static void free_ab(test_http *h) {
    for (int i = 0; i < h->ab_count; i++) free(h->ab_items[i].data);
    free(h->ab_items);
    h->ab_items = NULL;
    h->ab_count = 0;
    h->ab_cap = 0;
    h->ab_index = 0;
}

static void stop_current_input(test_http *h, const char *stream_name) {
    if (stream_name && stream_name[0]) emk_pull_stop(h->srv, stream_name);
    if (h->target[0]) emk_pull_stop(h->srv, h->target);
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    if (h->osd_pull_tap) {
        emk_tap_close(h->osd_pull_tap);
        h->osd_pull_tap = NULL;
    }
    emk_pull_stop(h->srv, "_osd_pull_in");
#endif
    h->loop_on = 0;
    free_ab(h);
    h->mode = MODE_IDLE;
    h->source[0] = 0;
}

#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
static void osd_refresh_banner(test_http *h, int force) {
    if (!h->osd) return;
    if (!h->osd_label_on) {
        if (force || h->osd_rendered[0] != '\0') {
            emk_osd_set_label(h->osd, h->osd_x, h->osd_y, "");
            h->osd_rendered[0] = '\0';
        }
        return;
    }
    char full[256];
    if (h->osd_clock_on) {
        time_t now_t = time(NULL);
        struct tm tmv;
#ifdef _WIN32
        localtime_s(&tmv, &now_t);
#else
        localtime_r(&now_t, &tmv);
#endif
        char ts[32];
        strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);
        if (h->osd_text[0]) snprintf(full, sizeof full, "%s  %s", h->osd_text, ts);
        else snprintf(full, sizeof full, "%s", ts);
    } else {
        snprintf(full, sizeof full, "%s", h->osd_text);
    }
    if (force || strcmp(full, h->osd_rendered) != 0) {
        emk_osd_set_label_style(h->osd, 0xFFFFFFFFu, 0xA0101824u, h->osd_scale);
        emk_osd_set_label(h->osd, h->osd_x, h->osd_y, full);
        emk_strlcpy(h->osd_rendered, full, sizeof h->osd_rendered);
    }
}

static void on_osd_pull_frame(const emk_frame *f, void *user) {
    test_http *h = (test_http *)user;
    if (h->osd_pipe_on && h->osd) {
        emk_osd_push(h->osd, f);
    }
}

static void drain_osd_to_target(test_http *h) {
    if (!h->osd_pipe_on || !h->osd || !h->target[0]) return;
    emk_stream *st = emk_stream_find(h->srv, h->target);
    if (!st) st = emk_stream_create(h->srv, h->target);
    if (!st) return;
    ensure_tap(h, h->target);

    if (emk_stream_take_idr_request(st)) {
        emk_osd_request_idr(h->osd);
    }
    for (int i = 0; i < 6; i++) {
        emk_frame outf;
        memset(&outf, 0, sizeof outf);
        int rc = emk_osd_take(h->osd, &outf, h->osd_out_buf, h->osd_out_cap);
        if (rc == EMK_OK) {
            emk_stream_push(st, &outf);
        } else {
            break;
        }
    }
}

static void free_hd_bars(test_http *h) {
    for (int i = 0; i < 30; i++) {
        free(h->hd_au[i]);
        h->hd_au[i] = NULL;
        h->hd_len[i] = 0;
    }
    h->hd_ready = 0;
}

#if defined(__linux__) && (defined(__aarch64__) || defined(__arm__)) && defined(EMK_HAVE_RK_MPI_H)
#include <rockchip/mpp_buffer.h>
#include <rockchip/mpp_frame.h>
#include <rockchip/mpp_packet.h>
#include <rockchip/rk_mpi.h>
#include <rockchip/rk_venc_cfg.h>
#include <rockchip/rk_venc_cmd.h>
#include <rockchip/rk_venc_rc.h>

static void ensure_hd_bars(test_http *h, emk_codec codec) {
    if (h->hd_ready && h->hd_codec == codec) return;
    free_hd_bars(h);
    void *dl = dlopen("librockchip_mpp.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!dl) dl = dlopen("librockchip_mpp.so", RTLD_NOW | RTLD_LOCAL);
    if (!dl) return;

    MPP_RET (*p_create)(MppCtx *, MppApi **) = dlsym(dl, "mpp_create");
    MPP_RET (*p_init)(MppCtx, MppCtxType, MppCodingType) = dlsym(dl, "mpp_init");
    MPP_RET (*p_destroy)(MppCtx) = dlsym(dl, "mpp_destroy");
    MPP_RET (*p_grp_get)(MppBufferGroup *, MppBufferType, MppBufferMode, const char *, const char *) = dlsym(dl, "mpp_buffer_group_get");
    MPP_RET (*p_grp_put)(MppBufferGroup) = dlsym(dl, "mpp_buffer_group_put");
    MPP_RET (*p_bget)(MppBufferGroup, MppBuffer *, size_t, const char *, const char *) = dlsym(dl, "mpp_buffer_get_with_tag");
    MPP_RET (*p_bput)(MppBuffer, const char *) = dlsym(dl, "mpp_buffer_put_with_caller");
    void *(*p_bptr)(MppBuffer, const char *) = dlsym(dl, "mpp_buffer_get_ptr_with_caller");
    MPP_RET (*p_bsync)(MppBuffer, RK_S32, const char *) = dlsym(dl, "mpp_buffer_sync_end_f");
    MPP_RET (*p_finit)(MppFrame *) = dlsym(dl, "mpp_frame_init");
    MPP_RET (*p_fdeinit)(MppFrame *) = dlsym(dl, "mpp_frame_deinit");
    void (*p_fw)(MppFrame, RK_U32) = dlsym(dl, "mpp_frame_set_width");
    void (*p_fh)(MppFrame, RK_U32) = dlsym(dl, "mpp_frame_set_height");
    void (*p_fws)(MppFrame, RK_U32) = dlsym(dl, "mpp_frame_set_hor_stride");
    void (*p_fhs)(MppFrame, RK_U32) = dlsym(dl, "mpp_frame_set_ver_stride");
    void (*p_ffmt)(MppFrame, MppFrameFormat) = dlsym(dl, "mpp_frame_set_fmt");
    void (*p_fbuf)(MppFrame, MppBuffer) = dlsym(dl, "mpp_frame_set_buffer");
    MPP_RET (*p_pinit_b)(MppPacket *, MppBuffer) = dlsym(dl, "mpp_packet_init_with_buffer");
    MPP_RET (*p_pdeinit)(MppPacket *) = dlsym(dl, "mpp_packet_deinit");
    void *(*p_ppos)(const MppPacket) = dlsym(dl, "mpp_packet_get_pos");
    size_t (*p_plen)(const MppPacket) = dlsym(dl, "mpp_packet_get_length");
    void (*p_pslen)(MppPacket, size_t) = dlsym(dl, "mpp_packet_set_length");
    MPP_RET (*p_cinit)(MppEncCfg *) = dlsym(dl, "mpp_enc_cfg_init");
    MPP_RET (*p_cdeinit)(MppEncCfg) = dlsym(dl, "mpp_enc_cfg_deinit");
    MPP_RET (*p_cs32)(MppEncCfg, const char *, RK_S32) = dlsym(dl, "mpp_enc_cfg_set_s32");
    if (!p_create || !p_grp_get || !p_cinit) return;

    int w = 1920, ht = 1080, ws = 1920, hs = 1088;
    MppBufferGroup grp = NULL;
    if (p_grp_get(&grp, MPP_BUFFER_TYPE_DMA_HEAP, MPP_BUFFER_INTERNAL, "hdsim", __func__) != 0) return;
    MppBuffer fbuf = NULL, hbuf = NULL;
    p_bget(grp, &fbuf, (size_t)ws * (size_t)hs * 3u / 2u + 4096u, "f", __func__);
    p_bget(grp, &hbuf, 65536u, "h", __func__);
    uint8_t *nv = (uint8_t *)p_bptr(fbuf, __func__);
    uint8_t *uv = nv + (size_t)ws * (size_t)hs;

    static const uint8_t by[8] = {45, 75, 95, 110, 65, 55, 85, 32};
    static const uint8_t bu[8] = {128, 90, 160, 100, 156, 170, 84, 128};
    static const uint8_t bv[8] = {128, 165, 90, 85, 175, 110, 145, 128};
    for (int y = 0; y < ht; y++) {
        for (int x = 0; x < w; x++) {
            int b = (x * 8) / w;
            uint8_t yv = by[b];
            if ((x % 120 == 0) || (y % 120 == 0)) yv = (uint8_t)(yv + 28);
            nv[y * ws + x] = yv;
        }
    }
    for (int y = 0; y < ht / 2; y++) {
        for (int x = 0; x < w / 2; x++) {
            int b = (x * 8) / (w / 2);
            uv[y * ws + x * 2] = bu[b];
            uv[y * ws + x * 2 + 1] = bv[b];
        }
    }

    MppCtx ctx = NULL; MppApi *mpi = NULL;
    p_create(&ctx, &mpi);
    RK_S64 to = -1;
    mpi->control(ctx, MPP_SET_INPUT_TIMEOUT, &to);
    mpi->control(ctx, MPP_SET_OUTPUT_TIMEOUT, &to);
    MppCodingType ct = (codec == EMK_CODEC_H265) ? MPP_VIDEO_CodingHEVC : MPP_VIDEO_CodingAVC;
    p_init(ctx, MPP_CTX_ENC, ct);
    MppEncCfg cfg = NULL;
    p_cinit(&cfg);
    mpi->control(ctx, MPP_ENC_GET_CFG, cfg);
    p_cs32(cfg, "prep:width", w); p_cs32(cfg, "prep:height", ht);
    p_cs32(cfg, "prep:hor_stride", ws); p_cs32(cfg, "prep:ver_stride", hs);
    p_cs32(cfg, "prep:format", MPP_FMT_YUV420SP);
    p_cs32(cfg, "rc:mode", MPP_ENC_RC_MODE_CBR);
    p_cs32(cfg, "rc:bps_target", 4000000); p_cs32(cfg, "rc:bps_max", 5000000); p_cs32(cfg, "rc:bps_min", 2000000);
    p_cs32(cfg, "rc:fps_in_num", 25); p_cs32(cfg, "rc:fps_in_denom", 1);
    p_cs32(cfg, "rc:fps_out_num", 25); p_cs32(cfg, "rc:fps_out_denom", 1);
    p_cs32(cfg, "rc:gop", 30); p_cs32(cfg, "codec:type", (RK_S32)ct);
    mpi->control(ctx, MPP_ENC_SET_CFG, cfg);
    RK_U32 hm = MPP_ENC_HEADER_MODE_EACH_IDR;
    mpi->control(ctx, MPP_ENC_SET_HEADER_MODE, &hm);

    uint8_t hdr[1024]; size_t hdr_len = 0;
    MppPacket hpkt = NULL;
    if (p_pinit_b(&hpkt, hbuf) == 0) {
        p_pslen(hpkt, 0);
        if (mpi->control(ctx, MPP_ENC_GET_HDR_SYNC, hpkt) == 0) {
            hdr_len = p_plen(hpkt);
            if (hdr_len <= sizeof hdr) memcpy(hdr, p_ppos(hpkt), hdr_len);
            else hdr_len = 0;
        }
        p_pdeinit(&hpkt);
    }

    for (int i = 0; i < 30; i++) {
        int bx = (i * (w - 160)) / 30;
        for (int y = 460; y < 620; y++) memset(nv + y * ws + bx, 225, 160);
        p_bsync(fbuf, 0, __func__);
        if (i == 0) mpi->control(ctx, MPP_ENC_SET_IDR_FRAME, NULL);
        MppFrame frm = NULL;
        p_finit(&frm);
        p_fw(frm, (RK_U32)w); p_fh(frm, (RK_U32)ht);
        p_fws(frm, (RK_U32)ws); p_fhs(frm, (RK_U32)hs);
        p_ffmt(frm, MPP_FMT_YUV420SP); p_fbuf(frm, fbuf);
        mpi->encode_put_frame(ctx, frm);
        p_fdeinit(&frm);
        MppPacket opkt = NULL;
        if (mpi->encode_get_packet(ctx, &opkt) == 0 && opkt) {
            size_t pl = p_plen(opkt);
            size_t ex = (i == 0) ? hdr_len : 0;
            h->hd_au[i] = (uint8_t *)malloc(ex + pl);
            if (h->hd_au[i]) {
                if (ex) memcpy(h->hd_au[i], hdr, ex);
                memcpy(h->hd_au[i] + ex, p_ppos(opkt), pl);
                h->hd_len[i] = ex + pl;
                h->hd_key[i] = (i == 0);
            }
            p_pdeinit(&opkt);
        }
        for (int y = 460; y < 620; y++) {
            for (int x = bx; x < bx + 160; x++) {
                int b = (x * 8) / w;
                uint8_t yv = by[b];
                if ((x % 120 == 0) || (y % 120 == 0)) yv = (uint8_t)(yv + 28);
                nv[y * ws + x] = yv;
            }
        }
    }
    p_cdeinit(cfg); p_destroy(ctx);
    p_bput(hbuf, __func__); p_bput(fbuf, __func__); p_grp_put(grp);
    h->hd_codec = codec;
    h->hd_ready = (h->hd_au[0] != NULL && h->hd_len[0] > 0);
}
#else
static void ensure_hd_bars(test_http *h, emk_codec codec) { (void)h; (void)codec; }
#endif
#endif

static int deliver_frame(test_http *h, emk_stream *st, const emk_frame *f) {
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    if (h->osd_pipe_on && h->osd && st && strcmp(st->name, h->target) == 0) {
        int rc = emk_osd_push(h->osd, f);
        drain_osd_to_target(h);
        return rc;
    }
#else
    (void)h;
#endif
    return emk_stream_push(st, f);
}

typedef struct parser_push_ctx {
    test_http *h;
    emk_stream *st;
    emk_codec codec;
    int64_t pts_ms;
    int pushed;
} parser_push_ctx;

static void on_parsed_push(const uint8_t *au, size_t len, int key, void *user) {
    parser_push_ctx *ctx = (parser_push_ctx *)user;
    emk_frame f;
    memset(&f, 0, sizeof f);
    f.codec = ctx->codec;
    f.keyframe = key;
    f.pts_ms = ctx->pts_ms;
    f.data = au;
    f.size = len;
    if (deliver_frame(ctx->h, ctx->st, &f) == EMK_OK) ctx->pushed++;
}

static int push_sim_once(test_http *h, const char *stream_name, emk_codec codec,
                         int scene, uint32_t seq_no, int via_parser) {
    emk_stream *st = emk_stream_find(h->srv, stream_name);
    if (!st) st = emk_stream_create(h->srv, stream_name);
    if (!st) return EMK_ERR_FULL;
    ensure_tap(h, stream_name);

    int force_idr = emk_stream_take_idr_request(st);
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    if (force_idr && h->osd_pipe_on && h->osd) emk_osd_request_idr(h->osd);
    if (scene == 4) {
        ensure_hd_bars(h, codec);
        if (h->hd_ready) {
            int idx = (int)(seq_no % 30u);
            if (force_idr) idx = 0;
            emk_frame hf = {codec, h->hd_key[idx], emk_now_ms(), h->hd_au[idx], h->hd_len[idx]};
            return deliver_frame(h, st, &hf);
        }
        scene = SIM_SCENE_BARS;
    }
#endif
    int key = force_idr || (seq_no % 10u == 0u) || (codec == EMK_CODEC_H264);
    size_t len = 0;
    int rc = test_sim_build_frame(codec, scene, seq_no, key, h->sim_buf, h->sim_cap, &len);
    if (rc != EMK_OK) return rc;

    int64_t now = emk_now_ms();
    if (via_parser) {
        emk_au_parser *p = emk_au_parser_create(codec, len + 4096u);
        if (!p) return EMK_ERR_NOMEM;
        parser_push_ctx ctx;
        ctx.h = h;
        ctx.st = st;
        ctx.codec = codec;
        ctx.pts_ms = now;
        ctx.pushed = 0;
        for (size_t off = 0; off < len;) {
            size_t chunk = (len - off > 512u) ? 512u : (len - off);
            rc = emk_au_parser_feed(p, h->sim_buf + off, chunk, on_parsed_push, &ctx);
            if (rc != EMK_OK) break;
            off += chunk;
        }
        if (rc == EMK_OK) rc = emk_au_parser_flush(p, on_parsed_push, &ctx);
        emk_au_parser_destroy(p);
        return (rc == EMK_OK && ctx.pushed > 0) ? EMK_OK : EMK_ERR;
    }

    emk_frame f;
    memset(&f, 0, sizeof f);
    f.codec = codec;
    f.keyframe = key;
    f.pts_ms = now;
    f.data = h->sim_buf;
    f.size = len;
    return deliver_frame(h, st, &f);
}

int test_http_start_sim(test_http *h, const char *stream_name, emk_codec codec,
                        int scene, int fps, int via_parser) {
    if (!h || !emk_name_ok(stream_name)) return EMK_ERR_PARAM;
    if (fps < 1) fps = 1;
    if (fps > 30) fps = 30;
    if (scene < 0 || scene > 4) scene = 0;
    stop_current_input(h, stream_name);
    emk_strlcpy(h->target, stream_name, sizeof h->target);
    h->mode = MODE_SIM_FRAME;
    h->sim_codec = (codec == EMK_CODEC_H265) ? EMK_CODEC_H265 : EMK_CODEC_H264;
    h->sim_scene = scene;
    h->sim_fps = fps;
    h->sim_via_parser = via_parser ? 1 : 0;
    h->sim_seq = 0;
    h->sim_next_ms = emk_now_ms();
    snprintf(h->source, sizeof h->source, "sim:%s:%s@%dfps%s",
             scene == 4 ? "1080p-hd-bars" : test_sim_scene_name(scene),
             h->sim_codec == EMK_CODEC_H265 ? "h265" : "h264",
             fps, h->sim_via_parser ? "(au_parser)" : "");
    int rc = push_sim_once(h, stream_name, h->sim_codec, h->sim_scene, h->sim_seq++, h->sim_via_parser);
    h->sim_next_ms = emk_now_ms() + (1000 / fps);
    return rc;
}

int test_http_start_pull(test_http *h, const char *stream_name, const char *url,
                         int loopback, emk_codec loop_codec) {
    if (!h || !emk_name_ok(stream_name)) return EMK_ERR_PARAM;
    char actual[480];
    if (loopback || (url && strcmp(url, "loopback") == 0)) {
        if (!h->rtsp_port) return EMK_ERR_STATE;
        if (strcmp(stream_name, "_loop_src") == 0) return EMK_ERR_PARAM;
        snprintf(actual, sizeof actual, "rtsp://127.0.0.1:%u/_loop_src", (unsigned)h->rtsp_port);
        loopback = 1;
    } else {
        if (!url || strncmp(url, "rtsp://", 7) != 0) return EMK_ERR_PARAM;
        emk_strlcpy(actual, url, sizeof actual);
    }

    stop_current_input(h, stream_name);
    if (loopback) {
        emk_codec lc = (loop_codec == EMK_CODEC_H265) ? EMK_CODEC_H265 : EMK_CODEC_H264;
        emk_stream *src = emk_stream_find(h->srv, "_loop_src");
        if (!src) src = emk_stream_create(h->srv, "_loop_src");
        if (!src) return EMK_ERR_FULL;
        h->loop_on = 1;
        h->loop_codec = lc;
        h->loop_seq = 0;
        h->loop_next_ms = emk_now_ms();
        size_t len = 0;
        if (test_sim_build_frame(lc, SIM_SCENE_BARS, h->loop_seq++, 1, h->sim_buf, h->sim_cap, &len) == EMK_OK) {
            emk_frame f;
            memset(&f, 0, sizeof f);
            f.codec = lc;
            f.keyframe = 1;
            f.pts_ms = emk_now_ms();
            f.data = h->sim_buf;
            f.size = len;
            emk_stream_push(src, &f);
        }
    }

    int rc;
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    if (h->osd_pipe_on && h->osd && strcmp(stream_name, "_osd_pull_in") != 0) {
        emk_stream *pub = emk_stream_find(h->srv, stream_name);
        if (!pub) pub = emk_stream_create(h->srv, stream_name);
        emk_stream *raw = emk_stream_find(h->srv, "_osd_pull_in");
        if (!raw) raw = emk_stream_create(h->srv, "_osd_pull_in");
        if (!pub || !raw) {
            h->loop_on = 0;
            return EMK_ERR_FULL;
        }
        emk_stream_set_prerecord(raw, 0, 0);
        h->osd_pull_tap = emk_stream_tap(raw, on_osd_pull_frame, h);
        rc = emk_pull_rtsp(h->srv, actual, "_osd_pull_in");
    } else
#endif
    {
        rc = emk_pull_rtsp(h->srv, actual, stream_name);
    }
    if (rc != EMK_OK) {
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
        if (h->osd_pull_tap) {
            emk_tap_close(h->osd_pull_tap);
            h->osd_pull_tap = NULL;
        }
#endif
        h->loop_on = 0;
        return rc;
    }
    emk_strlcpy(h->last_pull_url, actual, sizeof h->last_pull_url);
    h->last_pull_loop = loopback;
    h->last_pull_codec = loop_codec;
    emk_strlcpy(h->target, stream_name, sizeof h->target);
    h->mode = MODE_PULL_RTSP;
    emk_strlcpy(h->source, actual, sizeof h->source);
    ensure_tap(h, stream_name);
    return EMK_OK;
}

static void on_collect_au(const uint8_t *au, size_t len, int key, void *user) {
    test_http *h = (test_http *)user;
    if (h->ab_count == h->ab_cap) {
        int ncap = h->ab_cap ? h->ab_cap * 2 : 32;
        au_blob *next = (au_blob *)realloc(h->ab_items, (size_t)ncap * sizeof(au_blob));
        if (!next) return;
        h->ab_items = next;
        h->ab_cap = ncap;
    }
    uint8_t *copy = (uint8_t *)malloc(len);
    if (!copy) return;
    memcpy(copy, au, len);
    h->ab_items[h->ab_count].data = copy;
    h->ab_items[h->ab_count].size = len;
    h->ab_items[h->ab_count].key = key;
    h->ab_count++;
}

static int start_annexb_bytes(test_http *h, const char *stream_name, const uint8_t *bytes, size_t size,
                              emk_codec codec, int fps, int loop, const char *label) {
    if (!h || !emk_name_ok(stream_name) || !bytes || !size) return EMK_ERR_PARAM;
    if (fps < 1) fps = 1;
    if (fps > 30) fps = 30;
    stop_current_input(h, stream_name);

    emk_au_parser *p = emk_au_parser_create(codec, 256u * 1024u);
    if (!p) return EMK_ERR_NOMEM;
    int rc = emk_au_parser_feed(p, bytes, size, on_collect_au, h);
    if (rc == EMK_OK) rc = emk_au_parser_flush(p, on_collect_au, h);
    emk_au_parser_destroy(p);
    if (rc != EMK_OK || h->ab_count == 0) {
        free_ab(h);
        return EMK_ERR_PROTO;
    }

    emk_stream *st = emk_stream_find(h->srv, stream_name);
    if (!st) st = emk_stream_create(h->srv, stream_name);
    if (!st) {
        free_ab(h);
        return EMK_ERR_FULL;
    }

    emk_strlcpy(h->target, stream_name, sizeof h->target);
    h->mode = MODE_ANNEXB_STREAM;
    h->ab_codec = codec;
    h->ab_fps = fps;
    h->ab_loop = loop;
    h->ab_index = 0;
    h->ab_next_ms = emk_now_ms();
    snprintf(h->source, sizeof h->source, "%s (%d 帧)", label, h->ab_count);
    ensure_tap(h, stream_name);
    return EMK_OK;
}

int test_http_start_annexb_file(test_http *h, const char *stream_name, const char *path,
                                emk_codec codec, int fps, int loop) {
    if (!path || !path[0]) return EMK_ERR_PARAM;
    FILE *fp = fopen(path, "rb");
    if (!fp) return EMK_ERR_IO;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return EMK_ERR_IO;
    }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 16L * 1024L * 1024L) {
        fclose(fp);
        return EMK_ERR_PARAM;
    }
    rewind(fp);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return EMK_ERR_IO;
    }
    fclose(fp);
    char label[300];
    snprintf(label, sizeof label, "annexb:%s", path);
    int rc = start_annexb_bytes(h, stream_name, buf, (size_t)sz, codec, fps, loop, label);
    free(buf);
    return rc;
}

static int start_builtin_annexb(test_http *h, const char *stream_name, emk_codec codec, int fps) {
    size_t cap = 8u * 65536u;
    uint8_t *raw = (uint8_t *)malloc(cap);
    if (!raw) return EMK_ERR_NOMEM;
    size_t total = 0;
    for (uint32_t i = 0; i < 8; i++) {
        size_t flen = 0;
        if (test_sim_build_frame(codec, SIM_SCENE_RADAR, i * 4u, i == 0, raw + total, cap - total, &flen) != EMK_OK)
            break;
        total += flen;
    }
    int rc = start_annexb_bytes(h, stream_name, raw, total, codec, fps, 1,
                                codec == EMK_CODEC_H265 ? "annexb:builtin-h265" : "annexb:builtin-h264");
    free(raw);
    return rc;
}

static void tick_sources(test_http *h) {
    int64_t now = emk_now_ms();

    if (h->loop_on && now >= h->loop_next_ms) {
        emk_stream *src = emk_stream_find(h->srv, "_loop_src");
        if (src) {
            emk_codec lc = (h->loop_codec == EMK_CODEC_H265) ? EMK_CODEC_H265 : EMK_CODEC_H264;
            size_t len = 0;
            if (test_sim_build_frame(lc, SIM_SCENE_BARS, h->loop_seq++, 1,
                                     h->sim_buf, h->sim_cap, &len) == EMK_OK) {
                emk_frame f;
                memset(&f, 0, sizeof f);
                f.codec = lc;
                f.keyframe = 1;
                f.pts_ms = now;
                f.data = h->sim_buf;
                f.size = len;
                emk_stream_push(src, &f);
            }
        }
        h->loop_next_ms = now + 100;
    }

    if (h->mode == MODE_SIM_FRAME && h->target[0] && now >= h->sim_next_ms) {
        push_sim_once(h, h->target, h->sim_codec, h->sim_scene, h->sim_seq++, h->sim_via_parser);
        int step = 1000 / (h->sim_fps > 0 ? h->sim_fps : 10);
        h->sim_next_ms += step;
        if (h->sim_next_ms < now - 500) h->sim_next_ms = now + step;
    } else if (h->mode == MODE_ANNEXB_STREAM && h->ab_count > 0 && now >= h->ab_next_ms) {
        emk_stream *st = emk_stream_find(h->srv, h->target);
        if (st) {
            if (emk_stream_take_idr_request(st)) {
                for (int i = 0; i < h->ab_count; i++) {
                    if (h->ab_items[i].key) {
                        h->ab_index = i;
                        break;
                    }
                }
            }
            emk_frame f;
            memset(&f, 0, sizeof f);
            f.codec = h->ab_codec;
            f.keyframe = h->ab_items[h->ab_index].key;
            f.pts_ms = now;
            f.data = h->ab_items[h->ab_index].data;
            f.size = h->ab_items[h->ab_index].size;
            deliver_frame(h, st, &f);
            h->ab_index++;
            if (h->ab_index >= h->ab_count) {
                if (h->ab_loop) h->ab_index = 0;
                else h->mode = MODE_IDLE;
            }
        }
        int step = 1000 / (h->ab_fps > 0 ? h->ab_fps : 12);
        h->ab_next_ms += step;
        if (h->ab_next_ms < now - 500) h->ab_next_ms = now + step;
    }

#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    if (h->osd_pipe_on && h->osd) {
        if (now - h->osd_last_tick_ms >= 250) {
            osd_refresh_banner(h, 0);
            h->osd_last_tick_ms = now;
        }
        drain_osd_to_target(h);
    }
#endif

    int64_t dt = now - h->rate_t0;
    if (dt >= 1000) {
        uint64_t df = h->rx_frames - h->rate_f0;
        uint64_t db = h->rx_bytes - h->rate_b0;
        h->fps_live = (double)df * 1000.0 / (double)dt;
        h->kbps_live = (double)db * 8.0 / (double)dt;
        h->rate_t0 = now;
        h->rate_f0 = h->rx_frames;
        h->rate_b0 = h->rx_bytes;
    }
}

static int demo_on_request(emk_server *srv, const char *stream_name, emk_proto proto, void *user) {
    test_http *h = (test_http *)user;
    if (!h) return EMK_OK;
    if (strcmp(stream_name, "_loop_src") == 0 || strcmp(stream_name, "_osd_pull_in") == 0) return EMK_OK;

    h->cb_req_count++;
    snprintf(h->cb_last_event, sizeof h->cb_last_event,
             "请求流 %s (%s)", stream_name, emk_proto_name(proto));
    char lmsg[180];
    snprintf(lmsg, sizeof lmsg, "[回调] 视频流请求: stream=%s proto=%s%s",
             stream_name, emk_proto_name(proto), h->cb_reject ? " -> 已拦截拒绝" : "");
    log_append(h, EMK_LOG_INFO, lmsg);

    if (h->cb_reject) return EMK_ERR_AUTH;

    if (h->cb_on_demand) {
        emk_stream *st = emk_stream_find(srv, stream_name);
        if (!st) {
            /* 按需创建新流并立即写入首帧 SPS/PPS/IDR，使 RTSP DESCRIBE 与 WebRTC Answer 即刻可用 */
            emk_codec c = h->sim_codec ? h->sim_codec : EMK_CODEC_H264;
            int sc = (h->sim_scene >= 0 && h->sim_scene <= 3) ? h->sim_scene : SIM_SCENE_THERMAL;
            int fps = h->sim_fps > 0 ? h->sim_fps : 10;
            if (h->mode == MODE_IDLE) {
                test_http_start_sim(h, stream_name, c, sc, fps, 0);
            } else {
                push_sim_once(h, stream_name, c, sc, h->sim_seq++, 0);
            }
            snprintf(lmsg, sizeof lmsg, "[回调] 按需建流完成: %s", stream_name);
            log_append(h, EMK_LOG_INFO, lmsg);
        } else if (strcmp(h->target, stream_name) == 0 && h->mode == MODE_IDLE) {
            emk_codec c = h->sim_codec ? h->sim_codec : (st->codec ? st->codec : EMK_CODEC_H264);
            int fps = h->sim_fps > 0 ? h->sim_fps : 10;
            test_http_start_sim(h, stream_name, c, h->sim_scene, fps, h->sim_via_parser);
            snprintf(lmsg, sizeof lmsg, "[回调] 按需唤醒休眠流: %s", stream_name);
            log_append(h, EMK_LOG_INFO, lmsg);
        }
    }
    return EMK_OK;
}

static void demo_on_no_viewer(emk_server *srv, emk_stream *st, const char *stream_name, void *user) {
    test_http *h = (test_http *)user;
    EMK_UNUSED(st);
    if (!h || strcmp(stream_name, "_loop_src") == 0 || strcmp(stream_name, "_osd_pull_in") == 0) return;

    h->cb_no_viewer_count++;
    snprintf(h->cb_last_event, sizeof h->cb_last_event, "流 %s 无人观看", stream_name);
    char lmsg[180];
    snprintf(lmsg, sizeof lmsg, "[回调] 流未观看通知: stream=%s (持续 %dms 无观看端)%s",
             stream_name, srv->cfg.no_viewer_delay_ms,
             h->cb_auto_stop ? " -> 自动休眠停流" : "");
    log_append(h, EMK_LOG_INFO, lmsg);

    if (h->cb_auto_stop && strcmp(h->target, stream_name) == 0) {
        stop_current_input(h, stream_name);
    }
}

static void on_demo_rec_done(emk_stream *st, int status, uint32_t frames, uint64_t bytes, void *user) {
    test_http *h = (test_http *)user;
    if (!h || !h->active_rec_name[0]) return;
    int el_ms = 0;
    emk_record_info rinfo;
    if (st && emk_record_status(st, &rinfo) == EMK_OK) el_ms = rinfo.elapsed_ms;

    if (status == EMK_OK && frames > 0) {
        if (h->rec_count == HTTP_MAX_RECS) {
            memmove(&h->recs[0], &h->recs[1], (HTTP_MAX_RECS - 1) * sizeof(h->recs[0]));
            h->rec_count--;
        }
        int idx = h->rec_count;
        for (int i = idx; i > 0; i--) h->recs[i] = h->recs[i - 1];
        emk_strlcpy(h->recs[0].name, h->active_rec_name, sizeof h->recs[0].name);
        emk_strlcpy(h->recs[0].path, h->active_rec_path, sizeof h->recs[0].path);
        h->recs[0].frames = frames;
        h->recs[0].bytes = bytes;
        h->recs[0].elapsed_ms = el_ms;
        h->rec_count++;

        char lmsg[200];
        snprintf(lmsg, sizeof lmsg, "[录制完成] %s (%u 帧, %.1fs, %llu B)",
                 h->active_rec_name, (unsigned)frames, (double)el_ms / 1000.0, (unsigned long long)bytes);
        log_append(h, EMK_LOG_INFO, lmsg);
    }
    h->active_rec_name[0] = 0;
    h->active_rec_path[0] = 0;
}

static int start_demo_record_file(test_http *h, const char *stream_name, emk_record_format fmt,
                                  int pre_ms, int duration_ms, char *out_name, size_t out_cap) {
    emk_stream *st = emk_stream_find(h->srv, stream_name);
    if (!st) return EMK_ERR_PARAM;
    MAKE_DIR("records");
    time_t now_t = time(NULL);
    struct tm *tmv = localtime(&now_t);
    const char *ext = (fmt == EMK_RECORD_ANNEXB)
                          ? (st->codec == EMK_CODEC_H265 ? "h265" : "h264")
                          : "mp4";
    char fname[96], fpath[160];
    if (tmv) {
        snprintf(fname, sizeof fname, "%s_%02d%02d%02d_%02d.%s",
                 stream_name, tmv->tm_hour, tmv->tm_min, tmv->tm_sec, (++h->rec_seq) % 100, ext);
    } else {
        snprintf(fname, sizeof fname, "%s_%d.%s", stream_name, ++h->rec_seq, ext);
    }
    snprintf(fpath, sizeof fpath, "records/%s", fname);
    emk_strlcpy(h->active_rec_name, fname, sizeof h->active_rec_name);
    emk_strlcpy(h->active_rec_path, fpath, sizeof h->active_rec_path);
    if (out_name && out_cap) emk_strlcpy(out_name, fname, out_cap);

    int rc = emk_record_start_file(st, fpath, fmt, pre_ms, duration_ms, on_demo_rec_done, h);
    if (rc != EMK_OK) {
        h->active_rec_name[0] = 0;
        h->active_rec_path[0] = 0;
    }
    return rc;
}

static void handle_status(test_http *h, http_conn *c, const char *query) {
    char name[64];
    if (form_get(query, "stream", name, sizeof name) != 0 || !emk_name_ok(name))
        emk_strlcpy(name, h->target[0] ? h->target : "live", sizeof name);

    ensure_tap(h, name);
    emk_stream *st = emk_stream_find(h->srv, name);
    int pstate = emk_pull_state(h->srv, name);
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    if (pstate < 0 && h->osd_pipe_on && strcmp(h->target, name) == 0 && h->mode == MODE_PULL_RTSP) {
        pstate = emk_pull_state(h->srv, "_osd_pull_in");
    }
#endif
    const char *mode_key = "idle";
    const char *mode_label = "空闲（未启动输入）";
    const char *src = (strcmp(h->target, name) == 0) ? h->source : "";

    if (pstate >= 0) {
        mode_key = "rtsp_pull";
        if (pstate == 3) mode_label = "RTSP 正在拉流转发";
        else if (pstate == 2) mode_label = "RTSP 握手协商中";
        else mode_label = "RTSP 连接/重连中";
    } else if (strcmp(h->target, name) == 0 && h->mode == MODE_SIM_FRAME) {
        mode_key = "sim_frame";
        mode_label = "模拟视频帧实时推流中";
    } else if (strcmp(h->target, name) == 0 && h->mode == MODE_ANNEXB_STREAM) {
        mode_key = "annexb_stream";
        mode_label = "Annex-B 连续码流推流中";
    } else if (st && st->codec != EMK_CODEC_NONE) {
        mode_key = "external_push";
        mode_label = "已写入视频帧（等待新帧）";
    }

    const char *codec = "none";
    if (st && st->codec == EMK_CODEC_H264) codec = "h264";
    else if (st && st->codec == EMK_CODEC_H265) codec = "h265";

    char esc_src[600], esc_ev[240], play_url[220];
    json_escape(src, esc_src, sizeof esc_src);
    json_escape(h->cb_last_event, esc_ev, sizeof esc_ev);
    if (h->rtsp_port)
        snprintf(play_url, sizeof play_url, "rtsp://%s:%u/%s", emk_server_ip(h->srv), (unsigned)h->rtsp_port, name);
    else
        play_url[0] = 0;

    emk_record_info rinfo;
    memset(&rinfo, 0, sizeof rinfo);
    if (st) emk_record_status(st, &rinfo);
    else rinfo.prerecord_max_ms = h->srv->cfg.prerecord_ms;

    int has_osd = 0, osd_hw_ready = 0, osd_pipe_on = 0, osd_label_on = 1, osd_clock_on = 1;
    int osd_x = 24, osd_y = 24, osd_scale = 1, osd_font_px = 28, osd_kbps = 4000;
    int osd_w = 0, osd_h = 0;
    uint64_t osd_in = 0, osd_out = 0, osd_drop = 0;
    char esc_osd_det[240] = "", esc_osd_txt[320] = "", esc_osd_ttf[320] = "";
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    has_osd = 1;
    osd_hw_ready = h->osd_caps.available;
    osd_pipe_on = h->osd_pipe_on;
    osd_label_on = h->osd_label_on;
    osd_clock_on = h->osd_clock_on;
    osd_x = h->osd_x;
    osd_y = h->osd_y;
    osd_scale = h->osd_scale;
    osd_font_px = h->osd_font_px;
    osd_kbps = h->osd_bitrate_kbps;
    json_escape(h->osd_caps.detail, esc_osd_det, sizeof esc_osd_det);
    json_escape(h->osd_text, esc_osd_txt, sizeof esc_osd_txt);
    json_escape(h->osd_ttf, esc_osd_ttf, sizeof esc_osd_ttf);
    if (h->osd) {
        emk_osd_stats ost;
        memset(&ost, 0, sizeof ost);
        ost.struct_size = sizeof ost;
        if (emk_osd_get_stats(h->osd, &ost) == EMK_OK) {
            osd_w = ost.width;
            osd_h = ost.height;
            osd_in = ost.in_frames;
            osd_out = ost.out_frames;
            osd_drop = ost.dropped_in + ost.dropped_out;
        }
    }
#endif

    char *out = (char *)malloc(16384);
    if (!out) {
        reply_err(c, 500, "no memory");
        return;
    }
    int n = snprintf(
        out, 16384,
        "{"
        "\"version\":\"%s\","
        "\"server_ip\":\"%s\","
        "\"rtsp_port\":%u,"
        "\"http_port\":%u,"
        "\"has_rtsp\":%d,"
        "\"has_webrtc\":%d,"
        "\"has_gb28181\":%d,"
        "\"has_record\":%d,"
        "\"has_osd\":%d,"
        "\"osd_hw_ready\":%d,"
        "\"osd_pipe_on\":%d,"
        "\"osd_label_on\":%d,"
        "\"osd_clock_on\":%d,"
        "\"osd_x\":%d,"
        "\"osd_y\":%d,"
        "\"osd_scale\":%d,"
        "\"osd_font_px\":%d,"
        "\"osd_bitrate_kbps\":%d,"
        "\"osd_width\":%d,"
        "\"osd_height\":%d,"
        "\"osd_in_frames\":%llu,"
        "\"osd_out_frames\":%llu,"
        "\"osd_dropped\":%llu,"
        "\"osd_detail\":\"%s\","
        "\"osd_text\":\"%s\","
        "\"osd_ttf\":\"%s\","
        "\"gb_registered\":%d,"
        "\"uptime_sec\":%lld,"
        "\"stream\":\"%s\","
        "\"exists\":%d,"
        "\"viewers\":%d,"
        "\"mode\":\"%s\","
        "\"mode_label\":\"%s\","
        "\"pull_state\":%d,"
        "\"source\":\"%s\","
        "\"codec\":\"%s\","
        "\"sps_bytes\":%u,"
        "\"pps_bytes\":%u,"
        "\"vps_bytes\":%u,"
        "\"gop_frames\":%d,"
        "\"gop_bytes\":%u,"
        "\"rx_frames\":%llu,"
        "\"rx_keyframes\":%llu,"
        "\"last_frame_bytes\":%u,"
        "\"fps_live\":%.2f,"
        "\"kbps_live\":%.1f,"
        "\"no_viewer_delay_ms\":%d,"
        "\"cb_on_demand\":%d,"
        "\"cb_auto_stop\":%d,"
        "\"cb_reject\":%d,"
        "\"cb_request_count\":%u,"
        "\"cb_no_viewer_count\":%u,"
        "\"cb_last_event\":\"%s\","
        "\"prerecord_max_ms\":%d,"
        "\"record_duration_ms\":%d,"
        "\"prerecord_buffered_ms\":%d,"
        "\"prerecord_frames\":%d,"
        "\"prerecord_bytes\":%u,"
        "\"recording\":%d,"
        "\"rec_written_frames\":%u,"
        "\"rec_written_bytes\":%llu,"
        "\"rec_elapsed_ms\":%d,"
        "\"record_files_count\":%d,"
        "\"rtsp_play_url\":\"%s\","
        "\"logs\":[",
        emk_version(), emk_server_ip(h->srv), (unsigned)h->rtsp_port, (unsigned)h->http_port,
        emk_has_rtsp(), emk_has_webrtc(), emk_has_gb28181(), emk_has_record(),
        has_osd, osd_hw_ready, osd_pipe_on, osd_label_on, osd_clock_on,
        osd_x, osd_y, osd_scale, osd_font_px, osd_kbps, osd_w, osd_h,
        (unsigned long long)osd_in, (unsigned long long)osd_out, (unsigned long long)osd_drop,
        esc_osd_det, esc_osd_txt, esc_osd_ttf,
        emk_gb28181_registered(h->srv),
        (long long)((emk_now_ms() - h->start_ms) / 1000),
        name, st ? 1 : 0, st ? emk_stream_viewers(st) : 0,
        mode_key, mode_label, pstate, esc_src, codec,
        st ? (unsigned)st->sps.len : 0u, st ? (unsigned)st->pps.len : 0u, st ? (unsigned)st->vps.len : 0u,
        st ? st->gop.nframes : 0, st ? (unsigned)st->gop.len : 0u,
        (unsigned long long)h->rx_frames, (unsigned long long)h->rx_keyframes, (unsigned)h->last_frame_bytes,
        h->fps_live, h->kbps_live,
        h->srv->cfg.no_viewer_delay_ms, h->cb_on_demand, h->cb_auto_stop, h->cb_reject,
        (unsigned)h->cb_req_count, (unsigned)h->cb_no_viewer_count, esc_ev,
        rinfo.prerecord_max_ms, h->srv->cfg.record_duration_ms,
        rinfo.buffered_ms, rinfo.buffered_frames, (unsigned)rinfo.buffered_bytes,
        rinfo.recording, (unsigned)rinfo.written_frames, (unsigned long long)rinfo.written_bytes,
        rinfo.elapsed_ms, h->rec_count,
        play_url);

    for (int i = 0; i < h->log_count && n > 0 && n < 15800; i++) {
        int idx = (h->log_head + i) % HTTP_LOG_LINES;
        char esc_log[320];
        json_escape(h->logs[idx], esc_log, sizeof esc_log);
        n += snprintf(out + n, (size_t)(16200 - n), "%s\"%s\"", i ? "," : "", esc_log);
    }
    snprintf(out + n, (size_t)(16384 - n), "]}");
    reply_json(c, 200, out);
    free(out);
}

static void handle_test_list(http_conn *c) {
    char buf[4096];
    int n = snprintf(buf, sizeof buf, "{\"cases\":[");
    int cnt = test_suite_count();
    for (int i = 0; i < cnt && n < (int)sizeof(buf) - 256; i++) {
        char et[160], ea[200];
        json_escape(test_suite_title(i), et, sizeof et);
        json_escape(test_suite_apis(i), ea, sizeof ea);
        n += snprintf(buf + n, sizeof buf - (size_t)n,
                      "%s{\"id\":\"%s\",\"title\":\"%s\",\"apis\":\"%s\"}",
                      i ? "," : "", test_suite_id(i), et, ea);
    }
    snprintf(buf + n, sizeof buf - (size_t)n, "]}");
    reply_json(c, 200, buf);
}

static void handle_test_run(http_conn *c, const char *form) {
    char id[64];
    if (form_get(form, "case", id, sizeof id) != 0 || !id[0]) emk_strlcpy(id, "all", sizeof id);

    test_case_result res[EMK_TEST_MAX_CASES];
    int count = 0;
    int64_t t0 = emk_now_ms();
    int failed = test_suite_run(id, res, EMK_TEST_MAX_CASES, &count);
    int elapsed = (int)(emk_now_ms() - t0);

    int total_checks = 0;
    for (int i = 0; i < count; i++) total_checks += res[i].checks;

    char *out = (char *)malloc(8192);
    if (!out) {
        reply_err(c, 500, "no memory");
        return;
    }
    int n = snprintf(out, 8192,
                     "{\"ok\":%s,\"total\":%d,\"passed\":%d,\"failed\":%d,\"checks\":%d,\"elapsed_ms\":%d,\"cases\":[",
                     failed == 0 ? "true" : "false", count, count - failed, failed, total_checks, elapsed);
    for (int i = 0; i < count && n < 7800; i++) {
        char et[160], ea[200], ed[220];
        json_escape(res[i].title, et, sizeof et);
        json_escape(res[i].apis, ea, sizeof ea);
        json_escape(res[i].detail, ed, sizeof ed);
        n += snprintf(out + n, (size_t)(8100 - n),
                      "%s{\"id\":\"%s\",\"title\":\"%s\",\"apis\":\"%s\",\"ok\":%s,\"checks\":%d,\"fails\":%d,\"ms\":%d,\"detail\":\"%s\"}",
                      i ? "," : "", res[i].id, et, ea, res[i].passed ? "true" : "false",
                      res[i].checks, res[i].fails, res[i].elapsed_ms, ed);
    }
    snprintf(out + n, (size_t)(8192 - n), "]}");
    reply_json(c, 200, out);
    free(out);
}

static void handle_test_call(test_http *h, http_conn *c, const char *form) {
    char api[48], stream[64], codec_s[16], url[480], sdp[8192];
    if (form_get(form, "api", api, sizeof api) != 0 || !api[0]) {
        reply_err(c, 400, "missing api");
        return;
    }
    if (form_get(form, "stream", stream, sizeof stream) != 0 || !stream[0])
        emk_strlcpy(stream, "test_cam", sizeof stream);
    if (form_get(form, "codec", codec_s, sizeof codec_s) != 0)
        emk_strlcpy(codec_s, "h264", sizeof codec_s);
    form_get(form, "url", url, sizeof url);
    form_get(form, "sdp", sdp, sizeof sdp);
    emk_codec codec = strcmp(codec_s, "h265") == 0 ? EMK_CODEC_H265 : EMK_CODEC_H264;

    char out[6000];
    if (strcmp(api, "info") == 0) {
        snprintf(out, sizeof out,
                 "{\"api\":\"info\",\"version\":\"%s\",\"server_ip\":\"%s\",\"has_rtsp\":%d,\"has_webrtc\":%d,\"has_gb28181\":%d,\"has_record\":%d,\"prerecord_ms\":%d,\"record_duration_ms\":%d,\"no_viewer_delay_ms\":%d}",
                 emk_version(), emk_server_ip(h->srv), emk_has_rtsp(), emk_has_webrtc(),
                 emk_has_gb28181(), emk_has_record(),
                 h->srv->cfg.prerecord_ms, h->srv->cfg.record_duration_ms, h->srv->cfg.no_viewer_delay_ms);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "stream_viewers") == 0) {
        emk_stream *st = emk_stream_find(h->srv, stream);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_stream_viewers\",\"stream\":\"%s\",\"exists\":%s,\"viewers\":%d}",
                 stream, st ? "true" : "false", st ? emk_stream_viewers(st) : 0);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "record_status") == 0) {
        emk_stream *st = emk_stream_find(h->srv, stream);
        emk_record_info rinfo;
        int rc = st ? emk_record_status(st, &rinfo) : EMK_ERR_PARAM;
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_record_status\",\"stream\":\"%s\",\"rc\":%d,\"recording\":%d,\"prerecord_max_ms\":%d,\"buffered_ms\":%d,\"buffered_frames\":%d,\"buffered_bytes\":%u,\"written_frames\":%u,\"written_bytes\":%llu}",
                 stream, rc, rc == EMK_OK ? rinfo.recording : 0,
                 rc == EMK_OK ? rinfo.prerecord_max_ms : 0,
                 rc == EMK_OK ? rinfo.buffered_ms : 0,
                 rc == EMK_OK ? rinfo.buffered_frames : 0,
                 rc == EMK_OK ? (unsigned)rinfo.buffered_bytes : 0u,
                 rc == EMK_OK ? (unsigned)rinfo.written_frames : 0u,
                 rc == EMK_OK ? (unsigned long long)rinfo.written_bytes : 0ull);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "record_snapshot") == 0) {
        char fname[96] = "";
        int rc = start_demo_record_file(h, stream, EMK_RECORD_MP4, -1, 0, fname, sizeof fname);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_record_start_file\",\"stream\":\"%s\",\"rc\":%d,\"status\":\"%s\",\"file\":\"%s\"}",
                 stream, rc, emk_strerror(rc), rc == EMK_OK ? fname : "");
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "stream_create") == 0) {
        emk_stream *st = emk_stream_create(h->srv, stream);
        int existed = (!st && emk_stream_find(h->srv, stream) != NULL);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_stream_create\",\"stream\":\"%s\",\"created\":%s,\"already_exists\":%s}",
                 stream, st ? "true" : "false", existed ? "true" : "false");
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "stream_find") == 0) {
        emk_stream *st = emk_stream_find(h->srv, stream);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_stream_find\",\"stream\":\"%s\",\"found\":%s,\"codec\":%d,\"sps_bytes\":%u,\"pps_bytes\":%u,\"vps_bytes\":%u,\"gop_frames\":%d,\"gop_bytes\":%u}",
                 stream, st ? "true" : "false", st ? (int)st->codec : 0,
                 st ? (unsigned)st->sps.len : 0u, st ? (unsigned)st->pps.len : 0u,
                 st ? (unsigned)st->vps.len : 0u, st ? st->gop.nframes : 0, st ? (unsigned)st->gop.len : 0u);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "stream_push") == 0) {
        int rc = push_sim_once(h, stream, codec, SIM_SCENE_THERMAL, h->sim_seq++, 0);
        emk_stream *st = emk_stream_find(h->srv, stream);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_stream_push\",\"stream\":\"%s\",\"rc\":%d,\"status\":\"%s\",\"gop_frames\":%d,\"sps_bytes\":%u}",
                 stream, rc, emk_strerror(rc), st ? st->gop.nframes : 0, st ? (unsigned)st->sps.len : 0u);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "idr_flag") == 0) {
        emk_stream *st = emk_stream_find(h->srv, stream);
        if (!st) st = emk_stream_create(h->srv, stream);
        emk_stream_request_idr(st);
        int first = emk_stream_take_idr_request(st);
        int second = emk_stream_take_idr_request(st);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_stream_take_idr_request\",\"stream\":\"%s\",\"first_take\":%d,\"second_take\":%d}",
                 stream, first, second);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "au_parser") == 0) {
        uint8_t *raw = (uint8_t *)malloc(196608);
        if (!raw) {
            reply_err(c, 500, "no memory");
            return;
        }
        size_t total = 0, flen = 0;
        for (uint32_t i = 0; i < 3; i++) {
            if (test_sim_build_frame(codec, SIM_SCENE_BARS, i, 1, raw + total, 196608 - total, &flen) == EMK_OK)
                total += flen;
        }
        emk_stream *st = emk_stream_find(h->srv, stream);
        if (!st) st = emk_stream_create(h->srv, stream);
        parser_push_ctx ctx = {h, st, codec, emk_now_ms(), 0};
        emk_au_parser *p = emk_au_parser_create(codec, 196608);
        int rc = p ? emk_au_parser_feed(p, raw, total, on_parsed_push, &ctx) : EMK_ERR_NOMEM;
        if (rc == EMK_OK) rc = emk_au_parser_flush(p, on_parsed_push, &ctx);
        emk_au_parser_destroy(p);
        free(raw);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_au_parser_feed+flush\",\"codec\":\"%s\",\"input_bytes\":%u,\"parsed_access_units\":%d,\"rc\":%d}",
                 codec == EMK_CODEC_H265 ? "h265" : "h264", (unsigned)total, ctx.pushed, rc);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "pull_rtsp") == 0) {
        int loop = (!url[0] || strcmp(url, "loopback") == 0);
        int rc = test_http_start_pull(h, stream, url, loop, codec);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_pull_rtsp\",\"stream\":\"%s\",\"source\":\"%s\",\"rc\":%d,\"status\":\"%s\",\"pull_state\":%d}",
                 stream, h->source, rc, emk_strerror(rc), emk_pull_state(h->srv, stream));
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "pull_state") == 0) {
        int st_code = emk_pull_state(h->srv, stream);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_pull_state\",\"stream\":\"%s\",\"pull_state\":%d}",
                 stream, st_code);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "pull_stop") == 0) {
        int rc = emk_pull_stop(h->srv, stream);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_pull_stop\",\"stream\":\"%s\",\"rc\":%d,\"pull_state_after\":%d}",
                 stream, rc, emk_pull_state(h->srv, stream));
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "webrtc_answer") == 0) {
        emk_config tcfg;
        emk_config_init(&tcfg);
        tcfg.bind_ip = "127.0.0.1";
        tcfg.public_ip = emk_server_ip(h->srv);
        tcfg.rtsp_port = 0;
        tcfg.log_level = EMK_LOG_ERROR;
        tcfg.rtp_port_min = 45000;
        tcfg.rtp_port_max = 45020;
        emk_server *tsrv = emk_server_create(&tcfg);
        if (!tsrv) {
            reply_err(c, 500, "create sandbox server failed");
            return;
        }
        emk_stream *tst = emk_stream_create(tsrv, stream);
        if (tst) {
            size_t flen = 0;
            if (test_sim_build_frame(codec, SIM_SCENE_THERMAL, 0, 1, h->sim_buf, h->sim_cap, &flen) == EMK_OK) {
                emk_frame f = {codec, 1, 0, h->sim_buf, flen};
                emk_stream_push(tst, &f);
            }
        }
        char ans[3200], esc_ans[4600];
        ans[0] = 0;
        int rc = emk_webrtc_answer(tsrv, stream, sdp, ans, sizeof ans);
        emk_server_destroy(tsrv);
        json_escape(ans, esc_ans, sizeof esc_ans);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_webrtc_answer\",\"stream\":\"%s\",\"codec\":\"%s\",\"rc\":%d,\"status\":\"%s\",\"answer_sdp\":\"%s\"}",
                 stream, codec == EMK_CODEC_H265 ? "h265" : "h264", rc, emk_strerror(rc), esc_ans);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "gb_status") == 0) {
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_gb28181_registered\",\"registered\":%d}",
                 emk_gb28181_registered(h->srv));
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "stream_close") == 0) {
        if (strcmp(h->target, stream) == 0) stop_current_input(h, stream);
        if (h->tap && strcmp(h->tap_name, stream) == 0) {
            emk_tap_close(h->tap);
            h->tap = NULL;
            h->tap_name[0] = 0;
        }
        emk_stream *st = emk_stream_find(h->srv, stream);
        int had = st != NULL;
        if (st) emk_stream_close(st);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_stream_close\",\"stream\":\"%s\",\"closed\":%s}",
                 stream, had ? "true" : "false");
        reply_json(c, 200, out);
        return;
    }
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    if (strcmp(api, "osd_probe") == 0) {
        emk_osd_caps cp;
        memset(&cp, 0, sizeof cp);
        cp.struct_size = sizeof cp;
        int rc = emk_osd_probe(&cp);
        char ed[220];
        json_escape(cp.detail, ed, sizeof ed);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_osd_probe\",\"rc\":%d,\"available\":%d,\"has_h264\":%d,\"has_h265\":%d,\"max_width\":%d,\"max_height\":%d,\"max_sessions\":%d,\"mpp_lib\":\"%s\",\"rga_lib\":\"%s\",\"detail\":\"%s\"}",
                 rc, cp.available, cp.has_h264, cp.has_h265, cp.max_width, cp.max_height, cp.max_sessions, cp.mpp_lib, cp.rga_lib, ed);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "osd_font_check") == 0) {
        const char *tp = h->osd_ttf[0] ? h->osd_ttf : "plugins/osd/examples/sample_multilang.ttf";
        emk_osd_font *f = emk_osd_font_load_file(tp, 28);
        int zh = f ? emk_osd_font_has_glyph(f, 0x901Au) : 0;
        int ja = f ? emk_osd_font_has_glyph(f, 0x30ABu) : 0;
        int ru = f ? emk_osd_font_has_glyph(f, 0x041Au) : 0;
        int es = f ? emk_osd_font_has_glyph(f, 0x00E1u) : 0;
        if (f) emk_osd_font_free(f);
        char etp[260];
        json_escape(tp, etp, sizeof etp);
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_osd_font_load_file+has_glyph\",\"ttf\":\"%s\",\"loaded\":%s,\"has_zh\":%d,\"has_ja\":%d,\"has_ru\":%d,\"has_es\":%d}",
                 etp, f ? "true" : "false", zh, ja, ru, es);
        reply_json(c, 200, out);
        return;
    }
    if (strcmp(api, "osd_stats") == 0) {
        emk_osd_stats ost;
        memset(&ost, 0, sizeof ost);
        ost.struct_size = sizeof ost;
        int rc = h->osd ? emk_osd_get_stats(h->osd, &ost) : EMK_ERR_STATE;
        snprintf(out, sizeof out,
                 "{\"api\":\"emk_osd_get_stats\",\"pipe_on\":%d,\"rc\":%d,\"healthy\":%d,\"width\":%d,\"height\":%d,\"in_frames\":%llu,\"out_frames\":%llu,\"dropped_in\":%llu,\"dropped_out\":%llu,\"idr_requests\":%llu,\"reconfigs\":%u}",
                 h->osd_pipe_on, rc, ost.healthy, ost.width, ost.height,
                 (unsigned long long)ost.in_frames, (unsigned long long)ost.out_frames,
                 (unsigned long long)ost.dropped_in, (unsigned long long)ost.dropped_out,
                 (unsigned long long)ost.idr_requests, ost.reconfigs);
        reply_json(c, 200, out);
        return;
    }
#endif

    reply_err(c, 400, "unknown api");
}

static void handle_request(test_http *h, http_conn *c) {
    size_t hdr = 0;
    int found = 0;
    for (size_t i = 0; i + 3 < c->len; i++) {
        if (c->buf[i] == '\r' && c->buf[i + 1] == '\n' && c->buf[i + 2] == '\r' && c->buf[i + 3] == '\n') {
            hdr = i;
            found = 1;
            break;
        }
    }
    if (!found) {
        if (c->len + 1 >= c->cap) reply_err(c, 413, "header too large");
        return;
    }

    size_t body_len = 0;
    for (size_t k = 0; k + 15 < hdr; k++) {
        if (starts_ci(c->buf + k, "content-length:", 15)) {
            body_len = (size_t)strtoul(c->buf + k + 15, NULL, 10);
            break;
        }
    }
    if (hdr + 4 + body_len > c->cap - 1) {
        reply_err(c, 413, "payload too large");
        return;
    }
    if (c->len < hdr + 4 + body_len) return;

    char method[16], path[240];
    method[0] = path[0] = 0;
    sscanf(c->buf, "%15s %239s", method, path);
    char *query = "";
    char *qmark = strchr(path, '?');
    if (qmark) {
        *qmark = 0;
        query = qmark + 1;
    }
    const char *body = c->buf + hdr + 4;

    if (strcmp(method, "OPTIONS") == 0) {
        reply_raw(c, 204, "No Content", "text/plain", "", 0);
        return;
    }

    if (strcmp(method, "GET") == 0 && (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0)) {
        size_t total = (sizeof TEST_PAGE_1 - 1) + (sizeof TEST_PAGE_2 - 1) +
                       (sizeof TEST_PAGE_OSD - 1) + (sizeof TEST_PAGE_2B - 1) +
                       (sizeof TEST_PAGE_3 - 1) + (sizeof TEST_PAGE_3B - 1);
        char hbuf[320];
        int n = snprintf(hbuf, sizeof hbuf,
                         "HTTP/1.1 200 OK\r\n"
                         "Content-Type: text/html; charset=utf-8\r\n"
                         "Content-Length: %u\r\n"
                         "Cache-Control: no-store\r\n"
                         "Connection: close\r\n\r\n",
                         (unsigned)total);
        if (n > 0) send_all(c->fd, hbuf, (size_t)n);
        send_all(c->fd, TEST_PAGE_1, sizeof TEST_PAGE_1 - 1);
        send_all(c->fd, TEST_PAGE_2, sizeof TEST_PAGE_2 - 1);
        send_all(c->fd, TEST_PAGE_OSD, sizeof TEST_PAGE_OSD - 1);
        send_all(c->fd, TEST_PAGE_2B, sizeof TEST_PAGE_2B - 1);
        send_all(c->fd, TEST_PAGE_3, sizeof TEST_PAGE_3 - 1);
        send_all(c->fd, TEST_PAGE_3B, sizeof TEST_PAGE_3B - 1);
        conn_drop(c);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/record/list") == 0) {
        char rbuf[4096];
        int n = snprintf(rbuf, sizeof rbuf, "{\"files\":[");
        for (int i = 0; i < h->rec_count && n < (int)sizeof(rbuf) - 200; i++) {
            char en[140];
            json_escape(h->recs[i].name, en, sizeof en);
            n += snprintf(rbuf + n, sizeof rbuf - (size_t)n,
                          "%s{\"name\":\"%s\",\"frames\":%u,\"bytes\":%llu,\"elapsed_ms\":%d}",
                          i ? "," : "", en, (unsigned)h->recs[i].frames,
                          (unsigned long long)h->recs[i].bytes, h->recs[i].elapsed_ms);
        }
        snprintf(rbuf + n, sizeof rbuf - (size_t)n, "]}");
        reply_json(c, 200, rbuf);
        return;
    }

    if (strcmp(method, "GET") == 0 && strncmp(path, "/records/", 9) == 0) {
        char fname[96], fpath[160];
        emk_strlcpy(fname, path + 9, sizeof fname);
        url_decode(fname);
        if (!fname[0] || strstr(fname, "..") || strchr(fname, '/') || strchr(fname, '\\')) {
            reply_err(c, 400, "invalid filename");
            return;
        }
        snprintf(fpath, sizeof fpath, "records/%s", fname);
        FILE *fp = fopen(fpath, "rb");
        if (!fp) {
            reply_err(c, 404, "record file not found");
            return;
        }
        fseek(fp, 0, SEEK_END);
        long total_sz = ftell(fp);
        if (total_sz < 0) total_sz = 0;
        long r_start = 0, r_end = total_sz > 0 ? total_sz - 1 : 0;
        int is_partial = 0;
        for (size_t k = 0; k + 6 < hdr; k++) {
            if (starts_ci(c->buf + k, "range:", 6)) {
                const char *eq = strstr(c->buf + k + 6, "bytes=");
                if (eq && eq < c->buf + hdr) {
                    long s = 0, e = -1;
                    if (sscanf(eq + 6, "%ld-%ld", &s, &e) >= 1 && s >= 0 && s < total_sz) {
                        r_start = s;
                        if (e >= s && e < total_sz) r_end = e;
                        is_partial = 1;
                    }
                }
                break;
            }
        }
        size_t send_len = (total_sz > 0 && r_end >= r_start) ? (size_t)(r_end - r_start + 1) : 0;
        const char *ctype = strstr(fname, ".mp4") ? "video/mp4" : "application/octet-stream";
        char rhdr[420];
        int hn;
        if (is_partial) {
            hn = snprintf(rhdr, sizeof rhdr,
                          "HTTP/1.1 206 Partial Content\r\nContent-Type: %s\r\nAccept-Ranges: bytes\r\n"
                          "Content-Range: bytes %ld-%ld/%ld\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                          ctype, r_start, r_end, total_sz, (unsigned)send_len);
        } else {
            hn = snprintf(rhdr, sizeof rhdr,
                          "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nAccept-Ranges: bytes\r\n"
                          "Content-Length: %u\r\nConnection: close\r\n\r\n",
                          ctype, (unsigned)send_len);
        }
        if (hn > 0) send_all(c->fd, rhdr, (size_t)hn);
        if (send_len > 0) {
            fseek(fp, r_start, SEEK_SET);
            uint8_t chunk[16384];
            size_t rem = send_len;
            while (rem > 0) {
                size_t want = rem > sizeof chunk ? sizeof chunk : rem;
                size_t got = fread(chunk, 1, want, fp);
                if (!got) break;
                if (send_all(c->fd, chunk, got) != 0) break;
                rem -= got;
            }
        }
        fclose(fp);
        conn_drop(c);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/status") == 0) {
        handle_status(h, c, query);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/test/list") == 0) {
        handle_test_list(c);
        return;
    }

    if (strcmp(method, "POST") == 0 && strncmp(path, "/webrtc/", 8) == 0) {
        char sname[64], offer[12000], answer[4096];
        emk_strlcpy(sname, path + 8, sizeof sname);
        url_decode(sname);
        if (body_len >= sizeof offer) {
            reply_raw(c, 413, "Payload Too Large", "text/plain; charset=utf-8", "offer too large", 15);
            return;
        }
        memcpy(offer, body, body_len);
        offer[body_len] = 0;
        int rc = emk_webrtc_answer(h->srv, sname, offer, answer, sizeof answer);
        if (rc != EMK_OK) {
            const char *msg = emk_strerror(rc);
            reply_raw(c, 503, "Unavailable", "text/plain; charset=utf-8", msg, strlen(msg));
            return;
        }
        reply_raw(c, 200, "OK", "application/sdp", answer, strlen(answer));
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/input/upload") == 0) {
        char stream[64], codec_s[16], fps_s[16];
        if (form_get(query, "stream", stream, sizeof stream) != 0 || !stream[0])
            emk_strlcpy(stream, "live", sizeof stream);
        form_get(query, "codec", codec_s, sizeof codec_s);
        form_get(query, "fps", fps_s, sizeof fps_s);
        emk_codec codec = strcmp(codec_s, "h265") == 0 ? EMK_CODEC_H265 : EMK_CODEC_H264;
        int fps = fps_s[0] ? atoi(fps_s) : 12;
        int rc = start_annexb_bytes(h, stream, (const uint8_t *)body, body_len, codec, fps, 1, "annexb:uploaded");
        if (rc != EMK_OK) {
            reply_err(c, 400, emk_strerror(rc));
            return;
        }
        char ok[256];
        snprintf(ok, sizeof ok, "{\"ok\":true,\"message\":\"已加载上传裸码流 (%d 帧) 并循环推流\"}", h->ab_count);
        reply_json(c, 200, ok);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/frame") == 0) {
        char stream[64], codec_s[16], val[32];
        if (form_get(query, "name", stream, sizeof stream) != 0 || !stream[0])
            emk_strlcpy(stream, "live", sizeof stream);
        if (!emk_name_ok(stream) || body_len == 0 || body_len > 256u * 1024u) {
            reply_err(c, 400, "invalid frame");
            return;
        }
        form_get(query, "codec", codec_s, sizeof codec_s);
        emk_codec codec = strcmp(codec_s, "h265") == 0 ? EMK_CODEC_H265 : EMK_CODEC_H264;
        int64_t pts = emk_now_ms();
        int key = 0;
        if (form_get(query, "pts", val, sizeof val) == 0 && val[0]) pts = (int64_t)strtoll(val, NULL, 10);
        if (form_get(query, "key", val, sizeof val) == 0) key = atoi(val) != 0;
        emk_stream *st = emk_stream_find(h->srv, stream);
        if (!st) st = emk_stream_create(h->srv, stream);
        ensure_tap(h, stream);
        emk_frame f = {codec, key, pts, (const uint8_t *)body, body_len};
        int rc = st ? deliver_frame(h, st, &f) : EMK_ERR_FULL;
        if (rc != EMK_OK) {
            reply_err(c, 503, emk_strerror(rc));
            return;
        }
        reply_raw(c, 204, "No Content", "text/plain", "", 0);
        return;
    }

    char *form = (char *)malloc(body_len + 1);
    if (!form) {
        reply_err(c, 500, "no memory");
        return;
    }
    memcpy(form, body, body_len);
    form[body_len] = 0;

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/input/sim") == 0) {
        char stream[64], codec_s[16], sc_s[16], fps_s[16], via_s[16];
        if (form_get(form, "stream", stream, sizeof stream) != 0 || !stream[0])
            emk_strlcpy(stream, "live", sizeof stream);
        form_get(form, "codec", codec_s, sizeof codec_s);
        form_get(form, "scene", sc_s, sizeof sc_s);
        form_get(form, "fps", fps_s, sizeof fps_s);
        form_get(form, "via_parser", via_s, sizeof via_s);
        emk_codec codec = strcmp(codec_s, "h265") == 0 ? EMK_CODEC_H265 : EMK_CODEC_H264;
        int rc = test_http_start_sim(h, stream, codec, atoi(sc_s), fps_s[0] ? atoi(fps_s) : 10, atoi(via_s));
        free(form);
        if (rc != EMK_OK) {
            reply_err(c, 400, emk_strerror(rc));
            return;
        }
        char ok[320];
        snprintf(ok, sizeof ok, "{\"ok\":true,\"message\":\"模拟视频帧已启动: %s\"}", h->source);
        reply_json(c, 200, ok);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/input/step") == 0) {
        char stream[64], codec_s[16], sc_s[16];
        if (form_get(form, "stream", stream, sizeof stream) != 0 || !stream[0])
            emk_strlcpy(stream, "live", sizeof stream);
        form_get(form, "codec", codec_s, sizeof codec_s);
        form_get(form, "scene", sc_s, sizeof sc_s);
        emk_codec codec = strcmp(codec_s, "h265") == 0 ? EMK_CODEC_H265 : EMK_CODEC_H264;
        int rc = push_sim_once(h, stream, codec, atoi(sc_s), h->sim_seq++, 0);
        free(form);
        if (rc != EMK_OK) {
            reply_err(c, 400, emk_strerror(rc));
            return;
        }
        char ok[256];
        snprintf(ok, sizeof ok, "{\"ok\":true,\"message\":\"已向 %s 单步推入第 %u 帧\"}", stream, (unsigned)h->sim_seq);
        reply_json(c, 200, ok);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/input/stream") == 0) {
        char stream[64], kind[32], url[480], fpath[320], codec_s[16], fps_s[16], loop_s[16];
        if (form_get(form, "stream", stream, sizeof stream) != 0 || !stream[0])
            emk_strlcpy(stream, "live", sizeof stream);
        form_get(form, "kind", kind, sizeof kind);
        form_get(form, "url", url, sizeof url);
        form_get(form, "path", fpath, sizeof fpath);
        form_get(form, "codec", codec_s, sizeof codec_s);
        form_get(form, "fps", fps_s, sizeof fps_s);
        form_get(form, "loopback", loop_s, sizeof loop_s);
        emk_codec codec = strcmp(codec_s, "h265") == 0 ? EMK_CODEC_H265 : EMK_CODEC_H264;
        int fps = fps_s[0] ? atoi(fps_s) : 12;
        int rc = EMK_ERR_PARAM;
        if (strcmp(kind, "rtsp") == 0 || !kind[0]) {
            rc = test_http_start_pull(h, stream, url, atoi(loop_s), codec);
        } else if (strcmp(kind, "annexb_builtin") == 0) {
            rc = start_builtin_annexb(h, stream, codec, fps);
        } else if (strcmp(kind, "annexb_file") == 0) {
            rc = test_http_start_annexb_file(h, stream, fpath, codec, fps, 1);
        }
        free(form);
        if (rc != EMK_OK) {
            reply_err(c, 400, emk_strerror(rc));
            return;
        }
        char esc[520], ok[720];
        json_escape(h->source, esc, sizeof esc);
        snprintf(ok, sizeof ok, "{\"ok\":true,\"url\":\"%s\",\"message\":\"视频流输入已启动: %s\"}", esc, esc);
        reply_json(c, 200, ok);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/input/stop") == 0) {
        char stream[64];
        if (form_get(form, "stream", stream, sizeof stream) != 0 || !stream[0])
            emk_strlcpy(stream, h->target, sizeof stream);
        stop_current_input(h, stream);
        free(form);
        reply_json(c, 200, "{\"ok\":true,\"message\":\"已停止当前输入源\"}");
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/callbacks/config") == 0) {
        char d_s[32], od_s[16], as_s[16], rj_s[16];
        if (form_get(form, "delay_ms", d_s, sizeof d_s) == 0 && d_s[0])
            emk_server_set_no_viewer_delay(h->srv, atoi(d_s));
        if (form_get(form, "on_demand", od_s, sizeof od_s) == 0 && od_s[0])
            h->cb_on_demand = atoi(od_s) != 0;
        if (form_get(form, "auto_stop", as_s, sizeof as_s) == 0 && as_s[0])
            h->cb_auto_stop = atoi(as_s) != 0;
        if (form_get(form, "reject", rj_s, sizeof rj_s) == 0 && rj_s[0])
            h->cb_reject = atoi(rj_s) != 0;
        free(form);
        char ok[256];
        snprintf(ok, sizeof ok,
                 "{\"ok\":true,\"message\":\"回调配置已生效：无人观看延迟 %.1fs，按需建流=%s，无人自动停流=%s\"}",
                 (double)h->srv->cfg.no_viewer_delay_ms / 1000.0,
                 h->cb_on_demand ? "开" : "关", h->cb_auto_stop ? "开" : "关");
        reply_json(c, 200, ok);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/record/config") == 0) {
        char stream[64], pre_s[32], dur_s[32];
        form_get(form, "stream", stream, sizeof stream);
        int pre_ms = -1, dur_ms = -1;
        if (form_get(form, "prerecord_ms", pre_s, sizeof pre_s) == 0 && pre_s[0]) pre_ms = atoi(pre_s);
        if (form_get(form, "record_duration_ms", dur_s, sizeof dur_s) == 0 && dur_s[0]) dur_ms = atoi(dur_s);
        emk_server_set_record_defaults(h->srv, pre_ms, dur_ms);
        if (stream[0]) {
            emk_stream *st = emk_stream_find(h->srv, stream);
            if (st && pre_ms >= 0) emk_stream_set_prerecord(st, pre_ms, 0);
        }
        free(form);
        char ok[256];
        snprintf(ok, sizeof ok,
                 "{\"ok\":true,\"message\":\"预录配置已更新：最大预录 %.1fs，默认续录 %.1fs\"}",
                 (double)h->srv->cfg.prerecord_ms / 1000.0,
                 (double)h->srv->cfg.record_duration_ms / 1000.0);
        reply_json(c, 200, ok);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/record/start") == 0) {
        char stream[64], fmt_s[16], pre_s[32], dur_s[32], fname[96];
        if (form_get(form, "stream", stream, sizeof stream) != 0 || !stream[0])
            emk_strlcpy(stream, h->target, sizeof stream);
        form_get(form, "format", fmt_s, sizeof fmt_s);
        int pre_ms = -1, dur_ms = -1;
        if (form_get(form, "pre_ms", pre_s, sizeof pre_s) == 0 && pre_s[0]) pre_ms = atoi(pre_s);
        if (form_get(form, "duration_ms", dur_s, sizeof dur_s) == 0 && dur_s[0]) dur_ms = atoi(dur_s);
        emk_record_format fmt = (strcmp(fmt_s, "annexb") == 0) ? EMK_RECORD_ANNEXB : EMK_RECORD_MP4;
        int rc = start_demo_record_file(h, stream, fmt, pre_ms, dur_ms, fname, sizeof fname);
        free(form);
        if (rc != EMK_OK) {
            reply_err(c, 400, emk_strerror(rc));
            return;
        }
        char ok[320];
        if (dur_ms == 0 || (dur_ms < 0 && h->srv->cfg.record_duration_ms == 0)) {
            snprintf(ok, sizeof ok, "{\"ok\":true,\"file\":\"%s\",\"message\":\"已导出预录视频: %s\"}", fname, fname);
        } else {
            snprintf(ok, sizeof ok, "{\"ok\":true,\"file\":\"%s\",\"message\":\"已写入预录段并继续录制: %s\"}", fname, fname);
        }
        reply_json(c, 200, ok);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/record/stop") == 0) {
        char stream[64];
        if (form_get(form, "stream", stream, sizeof stream) != 0 || !stream[0])
            emk_strlcpy(stream, h->target, sizeof stream);
        emk_stream *st = emk_stream_find(h->srv, stream);
        int rc = st ? emk_record_stop(st) : EMK_ERR_PARAM;
        free(form);
        if (rc != EMK_OK) {
            reply_err(c, 400, emk_strerror(rc));
            return;
        }
        reply_json(c, 200, "{\"ok\":true,\"message\":\"已停止录制并保存文件\"}");
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/osd/config") == 0) {
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
        char stream[64], pipe_s[16], lbl_s[16], clk_s[16], txt[192], ttf[240];
        char fpx_s[16], xs[16], ys[16], sc_s[16], kbps_s[16];
        form_get(form, "stream", stream, sizeof stream);
        if (stream[0] && emk_name_ok(stream)) emk_strlcpy(h->target, stream, sizeof h->target);
        int pipe_on = h->osd_pipe_on, lbl_on = h->osd_label_on, clk_on = h->osd_clock_on;
        int fpx = h->osd_font_px, ox = h->osd_x, oy = h->osd_y, osc = h->osd_scale, kbps = h->osd_bitrate_kbps;
        if (form_get(form, "pipe_on", pipe_s, sizeof pipe_s) == 0 && pipe_s[0]) pipe_on = atoi(pipe_s) != 0;
        if (form_get(form, "label_on", lbl_s, sizeof lbl_s) == 0 && lbl_s[0]) lbl_on = atoi(lbl_s) != 0;
        if (form_get(form, "clock_on", clk_s, sizeof clk_s) == 0 && clk_s[0]) clk_on = atoi(clk_s) != 0;
        if (form_get(form, "font_px", fpx_s, sizeof fpx_s) == 0 && fpx_s[0]) fpx = atoi(fpx_s);
        if (form_get(form, "x", xs, sizeof xs) == 0 && xs[0]) ox = atoi(xs);
        if (form_get(form, "y", ys, sizeof ys) == 0 && ys[0]) oy = atoi(ys);
        if (form_get(form, "scale", sc_s, sizeof sc_s) == 0 && sc_s[0]) osc = atoi(sc_s);
        if (form_get(form, "bitrate_kbps", kbps_s, sizeof kbps_s) == 0 && kbps_s[0]) kbps = atoi(kbps_s);
        int has_txt = (form_get(form, "text", txt, sizeof txt) == 0);
        int has_ttf = (form_get(form, "ttf_path", ttf, sizeof ttf) == 0);
        free(form);

        int rc = test_http_setup_osd(h, pipe_on, lbl_on, clk_on,
                                     has_ttf ? ttf : h->osd_ttf, fpx,
                                     has_txt ? txt : h->osd_text,
                                     ox, oy, osc, kbps);
        if (rc != EMK_OK) {
            reply_err(c, 400, pipe_on && !h->osd_caps.available ? "当前机器不具备硬件编解码/RGA能力" : "OSD 配置或 .ttf 文件加载失败");
            return;
        }
        char ok[320];
        snprintf(ok, sizeof ok, "{\"ok\":true,\"message\":\"硬件 OSD 配置已生效 (%s)\"}",
                 h->osd_pipe_on ? "硬件解码+叠加+再编码运行中" : "已切回零开销直通转发");
        reply_json(c, 200, ok);
        return;
#else
        free(form);
        reply_err(c, 501, "OSD not compiled in base edition");
        return;
#endif
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/test/run") == 0) {
        handle_test_run(c, form);
        free(form);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/test/call") == 0) {
        handle_test_call(h, c, form);
        free(form);
        return;
    }

    free(form);
    reply_err(c, 404, "not found");
}

test_http *test_http_start(emk_server *srv, const char *bind_ip, uint16_t http_port,
                           uint16_t rtsp_port, const char *default_stream, int quiet_console) {
    if (!srv || !http_port) return NULL;
    http_fd fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == HTTP_INVALID) return NULL;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(http_port);
    if (!bind_ip || !bind_ip[0] || strcmp(bind_ip, "0.0.0.0") == 0) addr.sin_addr.s_addr = htonl(INADDR_ANY);
    else if (inet_pton(AF_INET, bind_ip, &addr.sin_addr) != 1) {
        close_http_fd(fd);
        return NULL;
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(fd, 8) != 0) {
        close_http_fd(fd);
        return NULL;
    }
    set_nb_fd(fd);

    test_http *h = (test_http *)calloc(1, sizeof *h);
    if (!h) {
        close_http_fd(fd);
        return NULL;
    }
    h->srv = srv;
    h->listen_fd = fd;
    h->http_port = http_port;
    h->rtsp_port = rtsp_port;
    h->quiet_console = quiet_console;
    h->start_ms = emk_now_ms();
    h->rate_t0 = h->start_ms;
    emk_strlcpy(h->target, (default_stream && default_stream[0]) ? default_stream : "live", sizeof h->target);

    h->sim_cap = 96u * 1024u;
    h->sim_buf = (uint8_t *)malloc(h->sim_cap);
    if (!h->sim_buf) {
        close_http_fd(fd);
        free(h);
        return NULL;
    }

    for (int i = 0; i < HTTP_MAX_CLIENTS; i++) {
        h->clients[i].fd = HTTP_INVALID;
        h->clients[i].cap = (i == 0) ? (4u * 1024u * 1024u + 2048u) : (280u * 1024u);
        h->clients[i].buf = (char *)malloc(h->clients[i].cap);
        if (!h->clients[i].buf) {
            test_http_stop(h);
            return NULL;
        }
    }

    h->cb_on_demand = 1;
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    h->osd_out_cap = 1024u * 1024u;
    h->osd_out_buf = (uint8_t *)malloc(h->osd_out_cap);
    h->osd_caps.struct_size = sizeof h->osd_caps;
    emk_osd_probe(&h->osd_caps);
    h->osd_label_on = 1;
    h->osd_clock_on = 1;
    h->osd_x = 24;
    h->osd_y = 24;
    h->osd_scale = 1;
    h->osd_font_px = 28;
    h->osd_bitrate_kbps = 4000;
    emk_strlcpy(h->osd_text, "通道01 前门热像监控 正常", sizeof h->osd_text);
    {
        FILE *tf = fopen("plugins/osd/examples/sample_multilang.ttf", "rb");
        if (tf) {
            fclose(tf);
            emk_strlcpy(h->osd_ttf, "plugins/osd/examples/sample_multilang.ttf", sizeof h->osd_ttf);
        }
#ifdef EMK_OSD_DEFAULT_TTF
        else if ((tf = fopen(EMK_OSD_DEFAULT_TTF, "rb")) != NULL) {
            fclose(tf);
            emk_strlcpy(h->osd_ttf, EMK_OSD_DEFAULT_TTF, sizeof h->osd_ttf);
        }
#endif
    }
#endif
    emk_server_set_log(srv, on_srv_log, h);
    emk_server_set_stream_callbacks(srv, demo_on_request, demo_on_no_viewer, h);
    log_append(h, EMK_LOG_INFO, "测试页与接口服务已就绪");
    return h;
}

int test_http_setup_osd(test_http *h, int pipe_on, int label_on, int clock_on,
                        const char *ttf_path, int font_px, const char *label_text,
                        int x, int y, int scale, int bitrate_kbps) {
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    if (!h) return EMK_ERR_PARAM;
    if (font_px < 10) font_px = 10;
    if (font_px > 120) font_px = 120;
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (bitrate_kbps < 128) bitrate_kbps = 2000;

    int prev_pipe = h->osd_pipe_on;
    int need_reopen = (pipe_on && (!h->osd || h->osd_bitrate_kbps != bitrate_kbps));
    int font_changed = 0;

    if (ttf_path && ttf_path[0]) {
        if (!h->osd_font || strcmp(h->osd_ttf, ttf_path) != 0 || h->osd_font_px != font_px) {
            emk_osd_font *nf = emk_osd_font_load_file(ttf_path, font_px);
            if (!nf) return EMK_ERR_IO;
            emk_osd_font_free(h->osd_font);
            h->osd_font = nf;
            emk_strlcpy(h->osd_ttf, ttf_path, sizeof h->osd_ttf);
            h->osd_font_px = font_px;
            font_changed = 1;
        }
    } else {
        if (h->osd_font) {
            emk_osd_font_free(h->osd_font);
            h->osd_font = NULL;
            font_changed = 1;
        }
        h->osd_ttf[0] = 0;
        h->osd_font_px = font_px;
    }

    h->osd_label_on = label_on ? 1 : 0;
    h->osd_clock_on = clock_on ? 1 : 0;
    h->osd_x = x;
    h->osd_y = y;
    h->osd_scale = scale;
    h->osd_bitrate_kbps = bitrate_kbps;
    if (label_text) emk_strlcpy(h->osd_text, label_text, sizeof h->osd_text);

    if (!pipe_on) {
        h->osd_pipe_on = 0;
        if (h->osd) {
            emk_osd_close(h->osd);
            h->osd = NULL;
        }
        h->osd_rendered[0] = 0;
    } else {
        if (!h->osd_caps.available) return EMK_ERR_DISABLED;
        if (need_reopen) {
            if (h->osd) emk_osd_close(h->osd);
            emk_osd_config ocfg;
            emk_osd_config_init(&ocfg);
            ocfg.backend = EMK_OSD_BACKEND_AUTO;
            ocfg.bitrate_bps = (uint32_t)bitrate_kbps * 1000u;
            ocfg.fps = (h->mode == MODE_SIM_FRAME && h->sim_fps > 0) ? h->sim_fps : 25;
            ocfg.gop_sec = 2;
            h->osd = emk_osd_open(&ocfg);
            if (!h->osd) return EMK_ERR_IO;
            emk_osd_set_font(h->osd, h->osd_font);
            font_changed = 0;
        } else if (font_changed && h->osd) {
            emk_osd_set_font(h->osd, h->osd_font);
        }
        h->osd_pipe_on = 1;
        osd_refresh_banner(h, 1);
    }

    /* 若正在拉取 RTSP 流，无缝重挂拉流目标（直通流 <-> 内部隐藏流 + OSD） */
    if (prev_pipe != h->osd_pipe_on && h->mode == MODE_PULL_RTSP && h->last_pull_url[0] && h->target[0]) {
        char tgt[64], purl[480];
        emk_strlcpy(tgt, h->target, sizeof tgt);
        emk_strlcpy(purl, h->last_pull_url, sizeof purl);
        test_http_start_pull(h, tgt, purl, h->last_pull_loop, h->last_pull_codec);
    }

    log_append(h, EMK_LOG_INFO, h->osd_pipe_on ? "[OSD] 硬件解码+叠加+再编码管线已开启" : "[OSD] 已关闭硬件 OSD，恢复直通转发");
    return EMK_OK;
#else
    (void)h; (void)pipe_on; (void)label_on; (void)clock_on; (void)ttf_path;
    (void)font_px; (void)label_text; (void)x; (void)y; (void)scale; (void)bitrate_kbps;
    return EMK_ERR_DISABLED;
#endif
}

void test_http_stop(test_http *h) {
    if (!h) return;
    emk_server_set_stream_callbacks(h->srv, NULL, NULL, NULL);
    emk_server_set_log(h->srv, NULL, NULL);
    if (h->tap) emk_tap_close(h->tap);
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    if (h->osd_pull_tap) emk_tap_close(h->osd_pull_tap);
    if (h->osd) emk_osd_close(h->osd);
    if (h->osd_font) emk_osd_font_free(h->osd_font);
    free(h->osd_out_buf);
    free_hd_bars(h);
#endif
    free_ab(h);
    for (int i = 0; i < HTTP_MAX_CLIENTS; i++) {
        conn_drop(&h->clients[i]);
        free(h->clients[i].buf);
    }
    close_http_fd(h->listen_fd);
    free(h->sim_buf);
    free(h);
}

void test_http_poll(test_http *h, int timeout_ms) {
    if (!h) return;
    tick_sources(h);

    int wait = timeout_ms < 0 ? 0 : timeout_ms;
    int64_t now = emk_now_ms();
    if (h->mode == MODE_SIM_FRAME) {
        int64_t d = h->sim_next_ms - now;
        if (d < 0) d = 0;
        if (d < wait) wait = (int)d;
    } else if (h->mode == MODE_ANNEXB_STREAM && h->ab_count > 0) {
        int64_t d = h->ab_next_ms - now;
        if (d < 0) d = 0;
        if (d < wait) wait = (int)d;
    }
    if (h->loop_on) {
        int64_t d = h->loop_next_ms - now;
        if (d < 0) d = 0;
        if (d < wait) wait = (int)d;
    }
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    if (h->osd_pipe_on && h->osd && wait > 5) wait = 5;
#endif

#ifdef _WIN32
    WSAPOLLFD pf[1 + HTTP_MAX_CLIENTS];
#else
    struct pollfd pf[1 + HTTP_MAX_CLIENTS];
#endif
    int map[1 + HTTP_MAX_CLIENTS];
    int nfds = 0;
    pf[nfds].fd = h->listen_fd;
    pf[nfds].events = POLLIN;
    pf[nfds].revents = 0;
    map[nfds++] = -1;

    for (int i = 0; i < HTTP_MAX_CLIENTS; i++) {
        if (h->clients[i].fd == HTTP_INVALID) continue;
        if (now - h->clients[i].active_ms > 10000) {
            reply_err(&h->clients[i], 408, "request timeout");
            continue;
        }
        pf[nfds].fd = h->clients[i].fd;
        pf[nfds].events = POLLIN;
        pf[nfds].revents = 0;
        map[nfds++] = i;
    }

#ifdef _WIN32
    int rc = WSAPoll(pf, (ULONG)nfds, wait);
#else
    int rc = poll(pf, (nfds_t)nfds, wait);
#endif
    const short closed_mask = POLLERR | POLLHUP | POLLNVAL;

    if (rc > 0 && (pf[0].revents & (POLLIN | closed_mask))) {
        for (;;) {
            http_fd cfd = accept(h->listen_fd, NULL, NULL);
            if (cfd == HTTP_INVALID) break;
            set_nb_fd(cfd);
            int slot = -1;
            for (int i = 0; i < HTTP_MAX_CLIENTS; i++) {
                if (h->clients[i].fd == HTTP_INVALID) {
                    slot = i;
                    break;
                }
            }
            if (slot < 0) {
                const char *busy = "HTTP/1.1 503 Busy\r\nContent-Length: 4\r\nConnection: close\r\n\r\nbusy";
                send(cfd, busy, (int)strlen(busy), 0);
                close_http_fd(cfd);
            } else {
                h->clients[slot].fd = cfd;
                h->clients[slot].len = 0;
                h->clients[slot].active_ms = emk_now_ms();
            }
        }
    }

    for (int k = 1; k < nfds && rc > 0; k++) {
        if ((pf[k].revents & (POLLIN | closed_mask)) == 0) continue;
        http_conn *c = &h->clients[map[k]];
        if (c->fd == HTTP_INVALID) continue;
        for (;;) {
            int room = (int)(c->cap - 1 - c->len);
            if (room <= 0) break;
            if (room > 32768) room = 32768;
            int n = recv(c->fd, c->buf + c->len, room, 0);
            if (n == 0) {
                conn_drop(c);
                break;
            }
            if (n < 0) {
#ifdef _WIN32
                int err = WSAGetLastError();
                if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS) break;
#else
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
#endif
                conn_drop(c);
                break;
            }
            c->len += (size_t)n;
            c->buf[c->len] = 0;
            c->active_ms = emk_now_ms();
        }
        if (c->fd != HTTP_INVALID) handle_request(h, c);
    }

    tick_sources(h);
}
