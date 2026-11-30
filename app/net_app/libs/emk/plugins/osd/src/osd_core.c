/*
 * osd_core.c - libemk_osd 会话调度、ABI 兼容层、有界队列、双缓冲图层与测试桩后端
 */
#include "osd_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

typedef CRITICAL_SECTION osd_mutex;
typedef CONDITION_VARIABLE osd_cond;
typedef HANDLE osd_thread;

static void osd_mutex_init(osd_mutex *m) { InitializeCriticalSection(m); }
static void osd_mutex_destroy(osd_mutex *m) { DeleteCriticalSection(m); }
static void osd_mutex_lock(osd_mutex *m) { EnterCriticalSection(m); }
static void osd_mutex_unlock(osd_mutex *m) { LeaveCriticalSection(m); }
static void osd_cond_init(osd_cond *c) { InitializeConditionVariable(c); }
static void osd_cond_destroy(osd_cond *c) { (void)c; }
static void osd_cond_signal(osd_cond *c) { WakeConditionVariable(c); }
static void osd_cond_broadcast(osd_cond *c) { WakeAllConditionVariable(c); }
static void osd_cond_wait(osd_cond *c, osd_mutex *m) { SleepConditionVariableCS(c, m, INFINITE); }

typedef struct win_thread_arg {
    void (*fn)(void *);
    void *arg;
} win_thread_arg;

static DWORD WINAPI win_thread_entry(LPVOID p) {
    win_thread_arg a = *(win_thread_arg *)p;
    free(p);
    a.fn(a.arg);
    return 0;
}

static int osd_thread_create(osd_thread *t, void (*fn)(void *), void *arg) {
    win_thread_arg *a = (win_thread_arg *)malloc(sizeof(*a));
    if (!a) return -1;
    a->fn = fn;
    a->arg = arg;
    *t = CreateThread(NULL, 0, win_thread_entry, a, 0, NULL);
    if (!*t) {
        free(a);
        return -1;
    }
    return 0;
}

static void osd_thread_join(osd_thread t) {
    if (t) {
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
    }
}
#else
#include <pthread.h>

typedef pthread_mutex_t osd_mutex;
typedef pthread_cond_t osd_cond;
typedef pthread_t osd_thread;

static void osd_mutex_init(osd_mutex *m) { pthread_mutex_init(m, NULL); }
static void osd_mutex_destroy(osd_mutex *m) { pthread_mutex_destroy(m); }
static void osd_mutex_lock(osd_mutex *m) { pthread_mutex_lock(m); }
static void osd_mutex_unlock(osd_mutex *m) { pthread_mutex_unlock(m); }
static void osd_cond_init(osd_cond *c) { pthread_cond_init(c, NULL); }
static void osd_cond_destroy(osd_cond *c) { pthread_cond_destroy(c); }
static void osd_cond_signal(osd_cond *c) { pthread_cond_signal(c); }
static void osd_cond_broadcast(osd_cond *c) { pthread_cond_broadcast(c); }
static void osd_cond_wait(osd_cond *c, osd_mutex *m) { pthread_cond_wait(c, m); }

typedef struct posix_thread_arg {
    void (*fn)(void *);
    void *arg;
} posix_thread_arg;

static void *posix_thread_entry(void *p) {
    posix_thread_arg a = *(posix_thread_arg *)p;
    free(p);
    a.fn(a.arg);
    return NULL;
}

static int osd_thread_create(osd_thread *t, void (*fn)(void *), void *arg) {
    posix_thread_arg *a = (posix_thread_arg *)malloc(sizeof(*a));
    if (!a) return -1;
    a->fn = fn;
    a->arg = arg;
    if (pthread_create(t, NULL, posix_thread_entry, a) != 0) {
        free(a);
        return -1;
    }
    return 0;
}

static void osd_thread_join(osd_thread t) {
    pthread_join(t, NULL);
}
#endif

/* ---------------- 全局活跃会话上限保护（最多 2 路） ---------------- */

#if defined(_WIN32)
static INIT_ONCE g_slot_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_slot_mtx;
static BOOL CALLBACK init_slot_mtx(PINIT_ONCE o, PVOID p, PVOID *c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_slot_mtx);
    return TRUE;
}
static void slot_lock(void) {
    InitOnceExecuteOnce(&g_slot_once, init_slot_mtx, NULL, NULL);
    EnterCriticalSection(&g_slot_mtx);
}
static void slot_unlock(void) { LeaveCriticalSection(&g_slot_mtx); }
#else
static pthread_mutex_t g_slot_mtx = PTHREAD_MUTEX_INITIALIZER;
static void slot_lock(void) { pthread_mutex_lock(&g_slot_mtx); }
static void slot_unlock(void) { pthread_mutex_unlock(&g_slot_mtx); }
#endif

static int g_active_sessions = 0;

/* ---------------- Annex-B 工具函数 ---------------- */

static int sc_at(const uint8_t *b, size_t n, size_t i, size_t *sc) {
    if (i + 3 <= n && b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) {
        *sc = 3;
        return 1;
    }
    if (i + 4 <= n && b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 0 && b[i + 3] == 1) {
        *sc = 4;
        return 1;
    }
    return 0;
}

static int next_nal(const uint8_t *b, size_t n, size_t *pos, const uint8_t **nal, size_t *nlen) {
    size_t i = *pos, sc = 0;
    while (i < n && !sc_at(b, n, i, &sc)) i++;
    if (i >= n) {
        *pos = n;
        return 0;
    }
    size_t off = i + sc;
    size_t j = off, sc2 = 0;
    while (j < n && !sc_at(b, n, j, &sc2)) j++;
    *nal = b + off;
    *nlen = j - off;
    *pos = j;
    return 1;
}

int emk_osd_annexb_is_key(emk_codec codec, const uint8_t *data, size_t len) {
    if (!data || !len) return 0;
    size_t pos = 0, nlen = 0;
    const uint8_t *nal = NULL;
    while (next_nal(data, len, &pos, &nal, &nlen)) {
        if (!nlen) continue;
        if (codec == EMK_CODEC_H264) {
            int t = nal[0] & 0x1f;
            if (t == 5) return 1;
        } else if (codec == EMK_CODEC_H265 && nlen >= 2) {
            int t = (nal[0] >> 1) & 0x3f;
            if (t >= 16 && t <= 21) return 1;
        }
    }
    return 0;
}

int emk_osd_annexb_has_param_sets(emk_codec codec, const uint8_t *data, size_t len) {
    if (!data || !len) return 0;
    size_t pos = 0, nlen = 0;
    const uint8_t *nal = NULL;
    int has_sps = 0, has_pps = 0;
    while (next_nal(data, len, &pos, &nal, &nlen)) {
        if (!nlen) continue;
        if (codec == EMK_CODEC_H264) {
            int t = nal[0] & 0x1f;
            if (t == 7) has_sps = 1;
            else if (t == 8) has_pps = 1;
        } else if (codec == EMK_CODEC_H265 && nlen >= 2) {
            int t = (nal[0] >> 1) & 0x3f;
            if (t == 33) has_sps = 1;
            else if (t == 34) has_pps = 1;
        }
    }
    return has_sps && has_pps;
}

void emk_osd_logf(const emk_osd_config *cfg, int level, const char *fmt, ...) {
    if (!cfg || !cfg->log_fn) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    cfg->log_fn(level, buf, cfg->log_user);
}

/* ---------------- 仅单元测试显式调用的 MOCK 后端 ---------------- */

typedef struct mock_backend_ctx {
    emk_codec codec;
    int width;
    int height;
    int configured;
} mock_backend_ctx;

static int mock_probe(emk_osd_caps *caps) {
    caps->available = 1;
    caps->backend = EMK_OSD_BACKEND_MOCK;
    caps->max_width = EMK_OSD_MAX_DIM;
    caps->max_height = EMK_OSD_MAX_DIM;
    caps->max_sessions = EMK_OSD_MAX_SESSIONS;
    caps->has_h264 = 1;
    caps->has_h265 = 1;
    snprintf(caps->mpp_lib, sizeof(caps->mpp_lib), "mock-vpu");
    snprintf(caps->rga_lib, sizeof(caps->rga_lib), "mock-2d");
    snprintf(caps->detail, sizeof(caps->detail), "unit-test mock backend");
    return EMK_OK;
}

static int mock_open(const emk_osd_config *cfg, void **out_ctx, char *err_buf, size_t err_cap) {
    (void)cfg;
    mock_backend_ctx *m = (mock_backend_ctx *)calloc(1, sizeof(*m));
    if (!m) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "out of memory");
        return EMK_ERR_NOMEM;
    }
    *out_ctx = m;
    return EMK_OK;
}

static void mock_close(void *ctx) {
    free(ctx);
}

static int mock_process(void *ctx, const emk_frame *in, int force_idr,
                        const emk_osd_plane_buf *plane,
                        emk_osd_emit_fn emit, void *emit_user,
                        char *err_buf, size_t err_cap) {
    mock_backend_ctx *m = (mock_backend_ctx *)ctx;
    (void)plane;
    (void)err_buf;
    (void)err_cap;

    int reconf = 0;
    if (!m->configured || m->codec != in->codec) {
        if (m->configured) reconf = 1;
        m->configured = 1;
        m->codec = in->codec;
        m->width = 256;
        m->height = 144;
    }
    int is_key = in->keyframe || force_idr || emk_osd_annexb_is_key(in->codec, in->data, in->size);
    emit(emit_user, in->codec, is_key, in->pts_ms, in->data, in->size, m->width, m->height, reconf);
    return EMK_OK;
}

static const emk_osd_backend_ops g_mock_ops = {
    "mock",
    EMK_OSD_BACKEND_MOCK,
    mock_probe,
    mock_open,
    mock_close,
    mock_process
};

/* ---------------- 有界帧队列与会话内部结构 ---------------- */

#define OSD_QUEUE_MAX 8

typedef struct osd_pkt_slot {
    emk_codec codec;
    int keyframe;
    int64_t pts_ms;
    size_t size;
    size_t cap;
    uint8_t *data;
} osd_pkt_slot;

typedef struct osd_pkt_queue {
    osd_pkt_slot slots[OSD_QUEUE_MAX];
    int head;
    int count;
    int cap;
} osd_pkt_queue;

struct emk_osd_session {
    emk_osd_config cfg;
    const emk_osd_backend_ops *ops;
    void *backend_ctx;

    osd_mutex mtx;
    osd_cond cv;
    osd_thread worker;
    int worker_started;
    int stop;
    int healthy;
    int last_err;
    char err_msg[160];

    /* 待解码队列与待取走队列 */
    osd_pkt_queue in_q;
    osd_pkt_queue out_q;
    int wait_in_key;
    int wait_out_key;
    int pending_idr;

    /* OSD 位图双缓冲：0/1 两个槽，poll 线程写背面槽，随后持锁原子翻转 front_plane */
    emk_osd_plane_buf planes[2];
    int front_plane;
    uint32_t plane_seq;
    emk_osd_plane_buf worker_plane;

    /* 外部标准 .ttf 字体引用、文本样式与去重缓存 */
    emk_osd_font *font;
    uint32_t label_fg;
    uint32_t label_bg;
    int label_scale;
    int last_label_x;
    int last_label_y;
    uint32_t last_label_fg;
    uint32_t last_label_bg;
    int last_label_scale;
    uint32_t last_label_font_id;
    int last_label_valid;
    char last_label_text[384];

    /* 运行统计 */
    emk_codec cur_codec;
    int cur_width;
    int cur_height;
    uint64_t in_frames;
    uint64_t out_frames;
    uint64_t dropped_in;
    uint64_t dropped_out;
    uint64_t idr_requests;
    uint32_t reconfigs;
};

static int slot_store(osd_pkt_slot *sl, emk_codec codec, int keyframe,
                      int64_t pts_ms, const uint8_t *data, size_t size) {
    if (sl->cap < size) {
        uint8_t *p = (uint8_t *)realloc(sl->data, size);
        if (!p) return EMK_ERR_NOMEM;
        sl->data = p;
        sl->cap = size;
    }
    memcpy(sl->data, data, size);
    sl->codec = codec;
    sl->keyframe = keyframe;
    sl->pts_ms = pts_ms;
    sl->size = size;
    return EMK_OK;
}

static void queue_free(osd_pkt_queue *q) {
    for (int i = 0; i < OSD_QUEUE_MAX; i++) {
        free(q->slots[i].data);
        q->slots[i].data = NULL;
        q->slots[i].cap = 0;
        q->slots[i].size = 0;
    }
    q->head = 0;
    q->count = 0;
}

static void plane_buf_free(emk_osd_plane_buf *p) {
    free(p->pixels);
    memset(p, 0, sizeof(*p));
}

static int plane_buf_copy(emk_osd_plane_buf *dst, const emk_osd_plane_buf *src) {
    dst->enable = src->enable;
    dst->x = src->x;
    dst->y = src->y;
    dst->width = src->width;
    dst->height = src->height;
    dst->seq = src->seq;
    if (!src->enable || src->width <= 0 || src->height <= 0 || !src->pixels) {
        return EMK_OK;
    }
    size_t need = (size_t)src->width * (size_t)src->height * 4u;
    if (dst->cap < need) {
        uint8_t *p = (uint8_t *)realloc(dst->pixels, need);
        if (!p) return EMK_ERR_NOMEM;
        dst->pixels = p;
        dst->cap = need;
    }
    memcpy(dst->pixels, src->pixels, need);
    return EMK_OK;
}

/* ---------------- 工作线程编码完成入队回调 ---------------- */

static void on_backend_emit(void *emit_user, emk_codec codec, int keyframe,
                            int64_t pts_ms, const uint8_t *data, size_t size,
                            int width, int height, int reconfigured) {
    emk_osd_session *s = (emk_osd_session *)emit_user;
    if (!data || !size || size > s->cfg.max_packet_bytes) return;

    osd_mutex_lock(&s->mtx);
    s->cur_codec = codec;
    if (width > 0) s->cur_width = width;
    if (height > 0) s->cur_height = height;
    if (reconfigured) s->reconfigs++;

    if (s->wait_out_key && !keyframe) {
        s->dropped_out++;
        s->pending_idr = 1;
        s->idr_requests++;
        osd_mutex_unlock(&s->mtx);
        return;
    }

    if (s->out_q.count >= s->out_q.cap) {
        if (keyframe) {
            /* 新来的是关键帧：丢弃未取走的旧帧，写入最新 IDR 立即恢复 */
            s->dropped_out += (uint64_t)s->out_q.count;
            s->out_q.head = 0;
            s->out_q.count = 0;
        } else {
            /* 队列满且新帧为 P 帧：丢弃并要求下一帧出 IDR */
            s->dropped_out++;
            s->wait_out_key = 1;
            s->pending_idr = 1;
            s->idr_requests++;
            osd_mutex_unlock(&s->mtx);
            return;
        }
    }

    int idx = (s->out_q.head + s->out_q.count) % s->out_q.cap;
    if (slot_store(&s->out_q.slots[idx], codec, keyframe, pts_ms, data, size) == EMK_OK) {
        s->out_q.count++;
        s->out_frames++;
        if (keyframe) s->wait_out_key = 0;
    } else {
        s->dropped_out++;
        s->wait_out_key = 1;
        s->pending_idr = 1;
    }
    osd_mutex_unlock(&s->mtx);
}

static void worker_loop(void *arg) {
    emk_osd_session *s = (emk_osd_session *)arg;
    osd_pkt_slot cur = {0};

    for (;;) {
        int force_idr = 0;
        osd_mutex_lock(&s->mtx);
        while (!s->stop && s->in_q.count == 0) {
            osd_cond_wait(&s->cv, &s->mtx);
        }
        if (s->stop) {
            osd_mutex_unlock(&s->mtx);
            break;
        }

        osd_pkt_slot *head = &s->in_q.slots[s->in_q.head];
        int rc = slot_store(&cur, head->codec, head->keyframe, head->pts_ms, head->data, head->size);
        s->in_q.head = (s->in_q.head + 1) % s->in_q.cap;
        s->in_q.count--;

        force_idr = s->pending_idr;
        s->pending_idr = 0;

        /* 若双缓冲图层有更新（seq 变化），快照一份供后端无锁使用 */
        const emk_osd_plane_buf *front = &s->planes[s->front_plane];
        if (s->worker_plane.seq != front->seq) {
            plane_buf_copy(&s->worker_plane, front);
        }
        osd_mutex_unlock(&s->mtx);

        if (rc != EMK_OK) {
            osd_mutex_lock(&s->mtx);
            s->healthy = 0;
            s->last_err = rc;
            osd_mutex_unlock(&s->mtx);
            break;
        }

        emk_frame in_frame;
        in_frame.codec = cur.codec;
        in_frame.keyframe = cur.keyframe;
        in_frame.pts_ms = cur.pts_ms;
        in_frame.data = cur.data;
        in_frame.size = cur.size;

        char err_buf[160] = {0};
        rc = s->ops->process_au(s->backend_ctx, &in_frame, force_idr,
                                &s->worker_plane, on_backend_emit, s,
                                err_buf, sizeof(err_buf));
        if (rc != EMK_OK) {
            osd_mutex_lock(&s->mtx);
            s->healthy = 0;
            s->last_err = rc;
            if (err_buf[0]) {
                snprintf(s->err_msg, sizeof(s->err_msg), "%s", err_buf);
            }
            osd_mutex_unlock(&s->mtx);
            emk_osd_logf(&s->cfg, EMK_LOG_ERROR, "emk_osd hardware error (%d): %s",
                         rc, err_buf[0] ? err_buf : "backend failed");
            break;
        }
    }

    free(cur.data);
}

/* ---------------- 公开 API 实现 ---------------- */

const char *emk_osd_version(void) {
    return EMK_OSD_VERSION;
}

void emk_osd_config_init(emk_osd_config *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->struct_size = (uint32_t)sizeof(*cfg);
    cfg->backend = EMK_OSD_BACKEND_AUTO;
    cfg->bitrate_bps = 2000000u;
    cfg->fps = 25;
    cfg->gop_sec = 2;
    cfg->in_queue_frames = 3;
    cfg->out_queue_frames = 3;
    cfg->dec_buf_limit = 8;
    cfg->max_packet_bytes = 512u * 1024u;
}

void emk_osd_plane_init(emk_osd_plane *plane) {
    if (!plane) return;
    memset(plane, 0, sizeof(*plane));
    plane->struct_size = (uint32_t)sizeof(*plane);
}

int emk_osd_probe(emk_osd_caps *out_caps) {
    emk_osd_caps local;
    memset(&local, 0, sizeof(local));
    local.struct_size = (uint32_t)sizeof(local);

    int rc = g_emk_osd_rk_ops.probe(&local);
    if (out_caps) {
        size_t usr_sz = out_caps->struct_size ? (size_t)out_caps->struct_size : sizeof(local);
        if (usr_sz < sizeof(uint32_t)) return EMK_ERR_PARAM;
        if (usr_sz > sizeof(local)) {
            memset(out_caps, 0, usr_sz);
            usr_sz = sizeof(local);
        }
        uint32_t keep_sz = (uint32_t)usr_sz;
        memcpy(out_caps, &local, usr_sz);
        out_caps->struct_size = keep_sz;
    }
    return rc;
}

static const emk_osd_backend_ops *select_backend(emk_osd_backend id) {
    if (id == EMK_OSD_BACKEND_AUTO || id == EMK_OSD_BACKEND_RK_MPP) {
        return &g_emk_osd_rk_ops;
    }
    if (id == EMK_OSD_BACKEND_MOCK) {
        return &g_mock_ops;
    }
    return NULL;
}

emk_osd_session *emk_osd_open(const emk_osd_config *usr_cfg) {
    emk_osd_config cfg;
    emk_osd_config_init(&cfg);
    if (usr_cfg) {
        size_t n = usr_cfg->struct_size ? (size_t)usr_cfg->struct_size : sizeof(cfg);
        if (n < sizeof(uint32_t)) return NULL;
        if (n > sizeof(cfg)) n = sizeof(cfg);
        memcpy(&cfg, usr_cfg, n);
        cfg.struct_size = (uint32_t)sizeof(cfg);
    }

    if (cfg.bitrate_bps < 64000u || cfg.bitrate_bps > 100000000u) return NULL;
    if (cfg.fps <= 0) cfg.fps = 25;
    if (cfg.fps > 120) cfg.fps = 120;
    if (cfg.gop_sec <= 0) cfg.gop_sec = 2;
    if (cfg.gop_sec > 30) cfg.gop_sec = 30;
    if (cfg.in_queue_frames <= 0) cfg.in_queue_frames = 3;
    if (cfg.in_queue_frames > OSD_QUEUE_MAX) cfg.in_queue_frames = OSD_QUEUE_MAX;
    if (cfg.out_queue_frames <= 0) cfg.out_queue_frames = 3;
    if (cfg.out_queue_frames > OSD_QUEUE_MAX) cfg.out_queue_frames = OSD_QUEUE_MAX;
    if (cfg.dec_buf_limit <= 0) cfg.dec_buf_limit = 8;
    if (cfg.dec_buf_limit < 4) cfg.dec_buf_limit = 4;
    if (cfg.dec_buf_limit > 16) cfg.dec_buf_limit = 16;
    if (cfg.max_packet_bytes < 16384u) cfg.max_packet_bytes = 512u * 1024u;
    if (cfg.max_packet_bytes > 4u * 1024u * 1024u) cfg.max_packet_bytes = 4u * 1024u * 1024u;

    const emk_osd_backend_ops *ops = select_backend(cfg.backend);
    if (!ops) {
        emk_osd_logf(&cfg, EMK_LOG_ERROR, "emk_osd_open: unsupported backend %d", (int)cfg.backend);
        return NULL;
    }

    slot_lock();
    if (g_active_sessions >= EMK_OSD_MAX_SESSIONS) {
        slot_unlock();
        emk_osd_logf(&cfg, EMK_LOG_ERROR, "emk_osd_open: max sessions (%d) reached", EMK_OSD_MAX_SESSIONS);
        return NULL;
    }
    g_active_sessions++;
    slot_unlock();

    emk_osd_session *s = (emk_osd_session *)calloc(1, sizeof(*s));
    if (!s) {
        slot_lock();
        g_active_sessions--;
        slot_unlock();
        return NULL;
    }

    s->cfg = cfg;
    s->ops = ops;
    s->healthy = 1;
    s->in_q.cap = cfg.in_queue_frames;
    s->out_q.cap = cfg.out_queue_frames;
    s->wait_in_key = 1;
    s->label_fg = 0xFFFFFFFFu; /* 不透明白字 */
    s->label_bg = 0x90101820u; /* 半透明深色底框 */
    s->label_scale = 2;

    osd_mutex_init(&s->mtx);
    osd_cond_init(&s->cv);

    char err_buf[160] = {0};
    int rc = ops->open(&s->cfg, &s->backend_ctx, err_buf, sizeof(err_buf));
    if (rc != EMK_OK) {
        emk_osd_logf(&s->cfg, EMK_LOG_ERROR, "emk_osd_open failed (%d): %s",
                     rc, err_buf[0] ? err_buf : "hardware unavailable");
        osd_cond_destroy(&s->cv);
        osd_mutex_destroy(&s->mtx);
        free(s);
        slot_lock();
        g_active_sessions--;
        slot_unlock();
        return NULL;
    }

    if (osd_thread_create(&s->worker, worker_loop, s) != 0) {
        ops->close(s->backend_ctx);
        osd_cond_destroy(&s->cv);
        osd_mutex_destroy(&s->mtx);
        free(s);
        slot_lock();
        g_active_sessions--;
        slot_unlock();
        return NULL;
    }
    s->worker_started = 1;
    return s;
}

void emk_osd_close(emk_osd_session *s) {
    if (!s) return;
    if (s->worker_started) {
        osd_mutex_lock(&s->mtx);
        s->stop = 1;
        osd_cond_broadcast(&s->cv);
        osd_mutex_unlock(&s->mtx);
        osd_thread_join(s->worker);
        s->worker_started = 0;
    }
    if (s->backend_ctx && s->ops && s->ops->close) {
        s->ops->close(s->backend_ctx);
        s->backend_ctx = NULL;
    }
    queue_free(&s->in_q);
    queue_free(&s->out_q);
    plane_buf_free(&s->planes[0]);
    plane_buf_free(&s->planes[1]);
    plane_buf_free(&s->worker_plane);
    if (s->font) {
        emk_osd_font_free(s->font);
        s->font = NULL;
    }
    osd_cond_destroy(&s->cv);
    osd_mutex_destroy(&s->mtx);
    free(s);

    slot_lock();
    if (g_active_sessions > 0) g_active_sessions--;
    slot_unlock();
}

int emk_osd_push(emk_osd_session *s, const emk_frame *in) {
    if (!s || !in || !in->data || in->size == 0) return EMK_ERR_PARAM;
    if (in->codec != EMK_CODEC_H264 && in->codec != EMK_CODEC_H265) return EMK_ERR_PARAM;
    if (in->size > s->cfg.max_packet_bytes) return EMK_ERR_PARAM;

    int is_key = in->keyframe || emk_osd_annexb_is_key(in->codec, in->data, in->size);

    osd_mutex_lock(&s->mtx);
    if (!s->healthy) {
        int err = s->last_err ? s->last_err : EMK_ERR_STATE;
        osd_mutex_unlock(&s->mtx);
        return err;
    }

    if (s->wait_in_key && !is_key) {
        s->dropped_in++;
        osd_mutex_unlock(&s->mtx);
        return EMK_OK;
    }

    if (s->in_q.count >= s->in_q.cap) {
        if (is_key) {
            /* 队列满但收到了新关键帧：淘汰旧积压帧，送入最新 IDR 并要求编码器同步出 IDR */
            s->dropped_in += (uint64_t)s->in_q.count;
            s->in_q.head = 0;
            s->in_q.count = 0;
            s->pending_idr = 1;
            s->idr_requests++;
        } else {
            /* 队列满且新帧是非关键帧：丢弃它，开启 wait_in_key 防参考链断裂，并记需要 IDR */
            s->dropped_in++;
            s->wait_in_key = 1;
            s->pending_idr = 1;
            s->idr_requests++;
            osd_mutex_unlock(&s->mtx);
            return EMK_OK;
        }
    }

    int idx = (s->in_q.head + s->in_q.count) % s->in_q.cap;
    int rc = slot_store(&s->in_q.slots[idx], in->codec, is_key, in->pts_ms, in->data, in->size);
    if (rc != EMK_OK) {
        osd_mutex_unlock(&s->mtx);
        return rc;
    }
    s->in_q.count++;
    s->in_frames++;
    if (is_key) s->wait_in_key = 0;
    osd_cond_signal(&s->cv);
    osd_mutex_unlock(&s->mtx);
    return EMK_OK;
}

int emk_osd_take(emk_osd_session *s, emk_frame *out, uint8_t *buf, size_t cap) {
    if (!s || !out || !buf || cap == 0) return EMK_ERR_PARAM;

    osd_mutex_lock(&s->mtx);
    if (s->out_q.count == 0) {
        if (!s->healthy) {
            int err = s->last_err ? s->last_err : EMK_ERR_STATE;
            osd_mutex_unlock(&s->mtx);
            return err;
        }
        osd_mutex_unlock(&s->mtx);
        return EMK_OSD_EMPTY;
    }

    osd_pkt_slot *head = &s->out_q.slots[s->out_q.head];
    if (cap < head->size) {
        osd_mutex_unlock(&s->mtx);
        return EMK_ERR_NOMEM;
    }

    memcpy(buf, head->data, head->size);
    out->codec = head->codec;
    out->keyframe = head->keyframe;
    out->pts_ms = head->pts_ms;
    out->data = buf;
    out->size = head->size;

    s->out_q.head = (s->out_q.head + 1) % s->out_q.cap;
    s->out_q.count--;
    osd_mutex_unlock(&s->mtx);
    return EMK_OK;
}

void emk_osd_request_idr(emk_osd_session *s) {
    if (!s) return;
    osd_mutex_lock(&s->mtx);
    s->pending_idr = 1;
    s->idr_requests++;
    osd_mutex_unlock(&s->mtx);
}

int emk_osd_set_plane(emk_osd_session *s, const emk_osd_plane *usr_plane) {
    if (!s || !usr_plane) return EMK_ERR_PARAM;

    emk_osd_plane p;
    emk_osd_plane_init(&p);
    size_t n = usr_plane->struct_size ? (size_t)usr_plane->struct_size : sizeof(p);
    if (n < sizeof(uint32_t)) return EMK_ERR_PARAM;
    if (n > sizeof(p)) n = sizeof(p);
    memcpy(&p, usr_plane, n);

    s->last_label_valid = 0;

    if (!p.enable) {
        osd_mutex_lock(&s->mtx);
        int back = s->front_plane ^ 1;
        s->planes[back].enable = 0;
        s->planes[back].seq = ++s->plane_seq;
        s->front_plane = back;
        osd_mutex_unlock(&s->mtx);
        return EMK_OK;
    }

    if (p.x < 0 || p.y < 0 || p.width < 2 || p.height < 2) return EMK_ERR_PARAM;
    if ((p.width & 1) || (p.height & 1)) return EMK_ERR_PARAM;
    if (p.width > EMK_OSD_MAX_DIM || p.height > EMK_OSD_MAX_DIM) return EMK_ERR_PARAM;
    if (!p.argb8888) return EMK_ERR_PARAM;

    size_t row_bytes = (size_t)p.width * 4u;
    size_t total_bytes = row_bytes * (size_t)p.height;
    if (total_bytes > EMK_OSD_MAX_PLANE_BYTES) return EMK_ERR_PARAM;

    int stride = (p.stride_bytes > 0) ? p.stride_bytes : (int)row_bytes;
    if ((size_t)stride < row_bytes) return EMK_ERR_PARAM;

    int ax = p.x & ~1;
    int ay = p.y & ~1;

    osd_mutex_lock(&s->mtx);
    int back = s->front_plane ^ 1;
    emk_osd_plane_buf *dst = &s->planes[back];
    if (dst->cap < total_bytes) {
        uint8_t *mem = (uint8_t *)realloc(dst->pixels, total_bytes);
        if (!mem) {
            osd_mutex_unlock(&s->mtx);
            return EMK_ERR_NOMEM;
        }
        dst->pixels = mem;
        dst->cap = total_bytes;
    }

    if ((size_t)stride == row_bytes) {
        memcpy(dst->pixels, p.argb8888, total_bytes);
    } else {
        for (int r = 0; r < p.height; r++) {
            memcpy(dst->pixels + (size_t)r * row_bytes,
                   p.argb8888 + (size_t)r * (size_t)stride, row_bytes);
        }
    }
    dst->enable = 1;
    dst->x = ax;
    dst->y = ay;
    dst->width = p.width;
    dst->height = p.height;
    dst->seq = ++s->plane_seq;
    s->front_plane = back;
    osd_mutex_unlock(&s->mtx);
    return EMK_OK;
}

int emk_osd_set_font(emk_osd_session *s, emk_osd_font *font) {
    if (!s) return EMK_ERR_PARAM;
    if (font) emk_osd_font_retain(font);

    osd_mutex_lock(&s->mtx);
    emk_osd_font *old = s->font;
    s->font = font;
    s->last_label_valid = 0;
    osd_mutex_unlock(&s->mtx);

    if (old) emk_osd_font_free(old);
    return EMK_OK;
}

int emk_osd_set_label_style(emk_osd_session *s, uint32_t fg_argb, uint32_t bg_argb, int scale) {
    if (!s || scale < 1 || scale > 4) return EMK_ERR_PARAM;
    osd_mutex_lock(&s->mtx);
    s->label_fg = fg_argb;
    s->label_bg = bg_argb;
    s->label_scale = scale;
    s->last_label_valid = 0;
    osd_mutex_unlock(&s->mtx);
    return EMK_OK;
}

int emk_osd_set_label(emk_osd_session *s, int x, int y, const char *text) {
    if (!s) return EMK_ERR_PARAM;
    if (!text || !text[0]) {
        emk_osd_plane off;
        emk_osd_plane_init(&off);
        off.enable = 0;
        return emk_osd_set_plane(s, &off);
    }
    if (x < 0 || y < 0 || x >= EMK_OSD_MAX_DIM || y >= EMK_OSD_MAX_DIM) {
        return EMK_ERR_PARAM;
    }

    int ax = x & ~1;
    int ay = y & ~1;

    osd_mutex_lock(&s->mtx);
    uint32_t fg = s->label_fg;
    uint32_t bg = s->label_bg;
    int scale = s->label_scale;
    emk_osd_font *font = emk_osd_font_retain(s->font);
    uint32_t font_id = emk_osd_font_id(font);
    if (s->last_label_valid &&
        s->last_label_x == ax && s->last_label_y == ay &&
        s->last_label_fg == fg && s->last_label_bg == bg &&
        s->last_label_scale == scale &&
        s->last_label_font_id == font_id &&
        strncmp(s->last_label_text, text, sizeof(s->last_label_text) - 1) == 0) {
        /* 文本、位置、样式与字体均未改变：不在 CPU 上重绘位图 */
        osd_mutex_unlock(&s->mtx);
        if (font) emk_osd_font_free(font);
        return EMK_OK;
    }
    osd_mutex_unlock(&s->mtx);

    int w = 0, h = 0;
    int rc = emk_osd_text_measure(font, text, scale, &w, &h);
    if (rc != EMK_OK) {
        if (font) emk_osd_font_free(font);
        return rc;
    }

    size_t total_bytes = (size_t)w * (size_t)h * 4u;
    osd_mutex_lock(&s->mtx);
    int back = s->front_plane ^ 1;
    emk_osd_plane_buf *dst = &s->planes[back];
    if (dst->cap < total_bytes) {
        uint8_t *mem = (uint8_t *)realloc(dst->pixels, total_bytes);
        if (!mem) {
            osd_mutex_unlock(&s->mtx);
            if (font) emk_osd_font_free(font);
            return EMK_ERR_NOMEM;
        }
        dst->pixels = mem;
        dst->cap = total_bytes;
    }

    emk_osd_text_render(font, text, scale, fg, bg, dst->pixels, w, h, w * 4);
    dst->enable = 1;
    dst->x = ax;
    dst->y = ay;
    dst->width = w;
    dst->height = h;
    dst->seq = ++s->plane_seq;
    s->front_plane = back;

    s->last_label_valid = 1;
    s->last_label_x = ax;
    s->last_label_y = ay;
    s->last_label_fg = fg;
    s->last_label_bg = bg;
    s->last_label_scale = scale;
    s->last_label_font_id = font_id;
    snprintf(s->last_label_text, sizeof(s->last_label_text), "%s", text);
    osd_mutex_unlock(&s->mtx);
    if (font) emk_osd_font_free(font);
    return EMK_OK;
}

int emk_osd_get_stats(const emk_osd_session *s, emk_osd_stats *out_stats) {
    if (!s || !out_stats) return EMK_ERR_PARAM;
    emk_osd_session *ms = (emk_osd_session *)(uintptr_t)s;

    emk_osd_stats st;
    memset(&st, 0, sizeof(st));
    st.struct_size = (uint32_t)sizeof(st);

    osd_mutex_lock(&ms->mtx);
    st.healthy = ms->healthy;
    st.last_err = ms->last_err;
    st.codec = ms->cur_codec;
    st.width = ms->cur_width;
    st.height = ms->cur_height;
    st.in_frames = ms->in_frames;
    st.out_frames = ms->out_frames;
    st.dropped_in = ms->dropped_in;
    st.dropped_out = ms->dropped_out;
    st.idr_requests = ms->idr_requests;
    st.reconfigs = ms->reconfigs;
    osd_mutex_unlock(&ms->mtx);

    size_t usr_sz = out_stats->struct_size ? (size_t)out_stats->struct_size : sizeof(st);
    if (usr_sz < sizeof(uint32_t)) return EMK_ERR_PARAM;
    if (usr_sz > sizeof(st)) {
        memset(out_stats, 0, usr_sz);
        usr_sz = sizeof(st);
    }
    uint32_t keep_sz = (uint32_t)usr_sz;
    memcpy(out_stats, &st, usr_sz);
    out_stats->struct_size = keep_sz;
    return EMK_OK;
}
