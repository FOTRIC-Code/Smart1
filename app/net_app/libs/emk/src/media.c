#include "internal.h"

int emk_nal_type(emk_codec codec, const uint8_t *nal, size_t len) {
    if (!nal || !len) return -1;
    if (codec == EMK_CODEC_H264) return nal[0] & 0x1f;
    if (codec == EMK_CODEC_H265) {
        if (len < 2) return -1;
        return (nal[0] >> 1) & 0x3f;
    }
    return -1;
}

int emk_nal_is_vcl(emk_codec codec, int type) {
    if (type < 0) return 0;
    if (codec == EMK_CODEC_H264) return type >= 1 && type <= 5;
    if (codec == EMK_CODEC_H265) return type <= 31;
    return 0;
}

int emk_nal_is_key(emk_codec codec, const uint8_t *nal, size_t len) {
    int t = emk_nal_type(codec, nal, len);
    if (codec == EMK_CODEC_H264) return t == 5;
    if (codec == EMK_CODEC_H265) return t >= 16 && t <= 21;
    return 0;
}

int emk_hevc_parse_ptl(const uint8_t *nal, size_t len, int *profile_id, int *tier_flag, int *level_id) {
    if (!nal || len < 16) return -1;
    int t = emk_nal_type(EMK_CODEC_H265, nal, len);
    if (t != 32 && t != 33) return -1;
    uint8_t rbsp[64];
    size_t rlen = 0;
    for (size_t i = 2; i < len && rlen < sizeof rbsp; i++) {
        if (i + 2 < len && nal[i] == 0x00 && nal[i + 1] == 0x00 && nal[i + 2] == 0x03) {
            rbsp[rlen++] = 0x00;
            if (rlen < sizeof rbsp) rbsp[rlen++] = 0x00;
            i += 2;
        } else {
            rbsp[rlen++] = nal[i];
        }
    }
    /* VPS: vps_id(4)+base_flags(2)+max_layers(6)+max_sub_layers(3)+nesting(1)+0xffff(16) = 4 bytes before PTL
       SPS: vps_id(4)+max_sub_layers(3)+nesting(1) = 1 byte before PTL */
    size_t ptl = (t == 32) ? 4u : 1u;
    if (ptl + 12u > rlen) return -1;
    if (tier_flag) *tier_flag = (rbsp[ptl] >> 5) & 1;
    if (profile_id) *profile_id = rbsp[ptl] & 0x1f;
    if (level_id) *level_id = rbsp[ptl + 11];
    return 0;
}

static size_t find_start_code(const uint8_t *buf, size_t len, size_t from, size_t *sc) {
    if (len < 3) return len;
    size_t limit = len - 2;
    size_t i = from;
    while (i < limit) {
        const uint8_t *z = (const uint8_t *)memchr(buf + i, 0, limit - i);
        if (!z) return len;
        i = (size_t)(z - buf);
        if (buf[i + 1] == 0) {
            if (buf[i + 2] == 1) {
                *sc = 3;
                return i;
            }
            if (i + 3 < len && buf[i + 2] == 0 && buf[i + 3] == 1) {
                *sc = 4;
                return i;
            }
        }
        i++;
    }
    return len;
}

int emk_annexb_next(const uint8_t *buf, size_t len, size_t *pos,
                    const uint8_t **nal, size_t *nal_len, size_t *sc_at) {
    size_t sc = 0;
    size_t i = find_start_code(buf, len, *pos, &sc);
    if (i >= len) {
        *pos = len;
        return 0;
    }
    size_t nal_off = i + sc;
    size_t sc2 = 0;
    size_t j = find_start_code(buf, len, nal_off, &sc2);
    if (j >= len && sc_at) {
        /* 调用方用 sc_at 非空表示“必须看到下一起始码才算完整”。 */
        return 0;
    }
    *nal = buf + nal_off;
    *nal_len = j - nal_off;
    if (sc_at) *sc_at = i;
    *pos = j;
    return 1;
}

static int cache_set(emk_bytes *c, const uint8_t *nal, size_t len) {
    if (len > 2048) return -1;
    if (c->data && c->len == len && memcmp(c->data, nal, len) == 0) return 0;
    if (c->cap < len) {
        uint8_t *p = (uint8_t *)emk_malloc(len);
        if (!p) return -1;
        emk_free(c->data);
        c->data = p;
        c->cap = len;
    }
    memcpy(c->data, nal, len);
    c->len = len;
    return 1;
}

static void note_nal(emk_stream *st, const uint8_t *nal, size_t len) {
    int t = emk_nal_type(st->codec, nal, len);
    if (st->codec == EMK_CODEC_H264) {
        if (t == 7) cache_set(&st->sps, nal, len);
        else if (t == 8) cache_set(&st->pps, nal, len);
    } else if (st->codec == EMK_CODEC_H265) {
        if (t == 32) cache_set(&st->vps, nal, len);
        else if (t == 33) cache_set(&st->sps, nal, len);
        else if (t == 34) cache_set(&st->pps, nal, len);
    }
}

static int au_is_key(emk_codec codec, const uint8_t *au, size_t len) {
    size_t pos = 0;
    const uint8_t *nal;
    size_t nlen;
    while (emk_annexb_next(au, len, &pos, &nal, &nlen, NULL)) {
        if (emk_nal_is_key(codec, nal, nlen)) return 1;
    }
    return 0;
}

static void gop_reset(emk_gop *g) {
    g->len = 0;
    g->nframes = 0;
}

static void gop_append(emk_gop *g, const emk_frame *f) {
    if (!g->buf || g->cap == 0) return;
    if (f->keyframe) gop_reset(g);
    else if (g->nframes == 0) return;
    if (g->nframes >= 48 || g->len + f->size > g->cap) {
        if (!f->keyframe) gop_reset(g);
        return;
    }
    memcpy(g->buf + g->len, f->data, f->size);
    g->frames[g->nframes].off = g->len;
    g->frames[g->nframes].len = f->size;
    g->frames[g->nframes].keyframe = f->keyframe;
    g->frames[g->nframes].pts_ms = f->pts_ms;
    g->frames[g->nframes].codec = f->codec;
    g->len += f->size;
    g->nframes++;
}

static void gop_replay(emk_stream *st, emk_sink *sink) {
    emk_gop *g = &st->gop;
    for (int i = 0; i < g->nframes; i++) {
        if (st->sinks == NULL) break;
        emk_frame f;
        f.codec = g->frames[i].codec;
        f.keyframe = g->frames[i].keyframe;
        f.pts_ms = g->frames[i].pts_ms;
        f.data = g->buf + g->frames[i].off;
        f.size = g->frames[i].len;
        sink->on_frame(sink, &f);
        if (!sink->stream) break;
    }
    if (st->srv) st->srv->rtp_cache.active = 0;
}

static uint32_t g_stream_gen;

static void stream_arm_idle(emk_stream *st) {
    if (!st || !st->used || st->closing || !st->srv || st->srv->destroying) return;
    if (st->viewers > 0 || st->negotiating > 0) {
        st->no_viewer_armed = 0;
        st->no_viewer_fired = 0;
        return;
    }
    if (st->no_viewer_fired) return;
    int delay = st->srv->cfg.no_viewer_delay_ms;
    if (delay <= 0) {
        if (!st->had_viewer) {
            st->no_viewer_armed = 0;
            return;
        }
        st->no_viewer_armed = 1;
        st->no_viewer_at = emk_now_ms();
    } else if (!st->no_viewer_armed) {
        st->no_viewer_armed = 1;
        st->no_viewer_at = emk_now_ms() + delay;
    }
}

void emk_streams_rearm_idle(emk_server *srv) {
    if (!srv || !srv->streams) return;
    int64_t now = emk_now_ms();
    for (int i = 0; i < srv->nstreams; i++) {
        emk_stream *st = &srv->streams[i];
        if (!st->used || st->closing) continue;
        if (st->viewers == 0 && st->negotiating == 0) {
            st->no_viewer_fired = 0;
            st->no_viewer_armed = 0;
            if (srv->cfg.no_viewer_delay_ms > 0) {
                st->no_viewer_armed = 1;
                st->no_viewer_at = now + srv->cfg.no_viewer_delay_ms;
            } else if (st->had_viewer) {
                st->no_viewer_armed = 1;
                st->no_viewer_at = now;
            }
        }
    }
}

void emk_streams_check_idle(emk_server *srv) {
    if (!srv || srv->destroying || !srv->streams) return;
    int64_t now = emk_now_ms();
    for (int i = 0; i < srv->nstreams; i++) {
        emk_stream *st = &srv->streams[i];
        if (!st->used || st->closing) continue;
        emk_rec_stream_check_deadline(st, now);
        if (!st->used || st->closing) continue;
        if (st->viewers > 0 || st->negotiating > 0) continue;
        if (!st->no_viewer_armed || st->no_viewer_fired || now < st->no_viewer_at) continue;
        st->no_viewer_armed = 0;
        st->no_viewer_fired = 1;
        if (srv->on_no_viewer) {
            char name_copy[EMK_NAME];
            emk_strlcpy(name_copy, st->name, sizeof name_copy);
            srv->on_no_viewer(srv, st, name_copy, srv->cb_user);
        }
    }
}

void emk_stream_note_negotiating(emk_stream *st, int delta) {
    if (!st || !st->used) return;
    st->negotiating += delta;
    if (st->negotiating < 0) st->negotiating = 0;
    if (delta > 0) st->had_viewer = 1;
    stream_arm_idle(st);
}

int emk_stream_request(emk_server *srv, const char *name, emk_proto proto, emk_stream **out_st) {
    if (out_st) *out_st = NULL;
    if (!srv || !emk_name_ok(name)) return EMK_ERR_PARAM;
    if (srv->on_request) {
        int rc = srv->on_request(srv, name, proto, srv->cb_user);
        if (rc != EMK_OK) return rc;
    }
    emk_stream *st = emk_stream_find(srv, name);
    if (!st) return EMK_ERR_STATE;
    if (out_st) *out_st = st;
    return EMK_OK;
}

int emk_stream_viewers(const emk_stream *st) {
    if (!st || !st->used) return 0;
    return st->viewers;
}

void emk_stream_add_sink(emk_stream *st, emk_sink *sink) {
    sink->next = NULL;
    sink->stream = st;
    if (!st->sinks) {
        st->sinks = sink;
    } else {
        emk_sink *p = st->sinks;
        while (p->next) p = p->next;
        p->next = sink;
    }
    if (sink->is_viewer) {
        st->viewers++;
        st->had_viewer = 1;
        stream_arm_idle(st);
        if (st->gop.nframes == 0) st->idr_request = 1;
    }
    gop_replay(st, sink);
}

void emk_stream_del_sink(emk_stream *st, emk_sink *sink) {
    int found = 0;
    emk_sink **pp = &st->sinks;
    while (*pp) {
        if (*pp == sink) {
            *pp = sink->next;
            found = 1;
            break;
        }
        pp = &(*pp)->next;
    }
    sink->next = NULL;
    sink->stream = NULL;
    if (found && sink->is_viewer) {
        if (st->viewers > 0) st->viewers--;
        stream_arm_idle(st);
    }
}

void emk_stream_request_idr(emk_stream *st) {
    if (st) st->idr_request = 1;
}

static void tap_frame(emk_sink *sink, const emk_frame *frame) {
    emk_tap *t = EMK_CONTAINER(sink, emk_tap, sink);
    if (t->fn) t->fn(frame, t->user);
}

static void tap_detach(emk_sink *sink) {
    emk_tap *t = EMK_CONTAINER(sink, emk_tap, sink);
    if (sink->stream) emk_stream_del_sink(sink->stream, sink);
    t->alive = 0;
}

emk_stream *emk_stream_create(emk_server *srv, const char *name) {
    if (!srv || !emk_name_ok(name)) return NULL;
    if (emk_stream_find(srv, name)) return NULL;
    emk_stream *st = NULL;
    for (int i = 0; i < srv->nstreams; i++) {
        if (!srv->streams[i].used) {
            st = &srv->streams[i];
            break;
        }
    }
    if (!st) return NULL;
    memset(st, 0, sizeof *st);
    st->srv = srv;
    st->used = 1;
    st->gen = ++g_stream_gen ? g_stream_gen : ++g_stream_gen;
    emk_strlcpy(st->name, name, sizeof st->name);
    if (srv->cfg.gop_bytes) {
        st->gop.buf = (uint8_t *)emk_malloc(srv->cfg.gop_bytes);
        if (!st->gop.buf) {
            st->used = 0;
            return NULL;
        }
        st->gop.cap = srv->cfg.gop_bytes;
    }
    if (emk_rec_stream_init(st) != EMK_OK) {
        emk_free(st->gop.buf);
        memset(st, 0, sizeof *st);
        return NULL;
    }
    stream_arm_idle(st);
    return st;
}

emk_stream *emk_stream_find(emk_server *srv, const char *name) {
    if (!srv || !name) return NULL;
    for (int i = 0; i < srv->nstreams; i++) {
        if (srv->streams[i].used && strcmp(srv->streams[i].name, name) == 0)
            return &srv->streams[i];
    }
    return NULL;
}

void emk_stream_close(emk_stream *st) {
    if (!st || !st->used) return;
    st->closing = 1;
    emk_rec_stream_free(st);
    while (st->sinks) {
        emk_sink *s = st->sinks;
        if (s->on_detach) s->on_detach(s);
        if (st->sinks == s) st->sinks = s->next;
    }
    emk_free(st->vps.data);
    emk_free(st->sps.data);
    emk_free(st->pps.data);
    emk_free(st->gop.buf);
    memset(st, 0, sizeof *st);
}

static int rtp_cache_push_nal(emk_rtp_cache *c, const uint8_t *nal, size_t len) {
    if (c->nnals >= c->nal_cap) {
        if (c->nal_cap >= 1024) return -1;
        int ncap = c->nal_cap ? c->nal_cap * 2 : 16;
        if (ncap > 1024) ncap = 1024;
        emk_nal_span *p = (emk_nal_span *)emk_malloc((size_t)ncap * sizeof(*p));
        if (!p) return -1;
        if (c->nnals) memcpy(p, c->nals, (size_t)c->nnals * sizeof(*p));
        emk_free(c->nals);
        c->nals = p;
        c->nal_cap = ncap;
    }
    c->nals[c->nnals].data = nal;
    c->nals[c->nnals].len = len;
    c->nnals++;
    return 0;
}

static void rtp_cache_reset_plans(emk_rtp_cache *c) {
    for (int i = 0; i < EMK_RTP_PLAN_SLOTS; i++) {
        c->plans[i].ready = 0;
        c->plans[i].count = 0;
    }
}

static int rtp_cache_scan(emk_rtp_cache *c, emk_codec codec, const uint8_t *data, size_t size) {
    c->active = 0;
    c->nnals = 0;
    rtp_cache_reset_plans(c);
    size_t pos = 0;
    const uint8_t *nal = NULL;
    size_t nlen = 0;
    while (emk_annexb_next(data, size, &pos, &nal, &nlen, NULL)) {
        if (!nlen) continue;
        if (rtp_cache_push_nal(c, nal, nlen) != 0) return -1;
    }
    if (c->nnals <= 0) return -1;
    c->codec = codec;
    c->data = data;
    c->size = size;
    c->active = 1;
    return 0;
}

int emk_stream_push(emk_stream *st, const emk_frame *frame) {
    if (!st || !st->used || !frame || !frame->data || frame->size == 0) return EMK_ERR_PARAM;
    if (frame->codec != EMK_CODEC_H264 && frame->codec != EMK_CODEC_H265) return EMK_ERR_PARAM;
    if (frame->size > st->srv->cfg.frame_bytes) return EMK_ERR_PARAM;
    if (st->codec != EMK_CODEC_NONE && st->codec != frame->codec) {
        emk_log(st->srv, EMK_LOG_WARN, "stream %s codec changed", st->name);
        emk_rec_stream_codec_reset(st);
        emk_free(st->vps.data);
        emk_free(st->sps.data);
        emk_free(st->pps.data);
        memset(&st->vps, 0, sizeof st->vps);
        memset(&st->sps, 0, sizeof st->sps);
        memset(&st->pps, 0, sizeof st->pps);
        gop_reset(&st->gop);
        st->has_time = 0;
    }
    st->codec = frame->codec;
    int64_t now_ms = emk_now_ms();
    if (!st->has_time) {
        st->has_time = 1;
        st->mono_pts_ms = 0;
    } else {
        int64_t d_pts = frame->pts_ms - st->last_raw_pts;
        int64_t d_rx = now_ms - st->last_rx_ms;
        int64_t step = 40;
        if (d_pts > 0 && d_pts <= 10000) step = d_pts;
        else if (d_rx > 0 && d_rx <= 10000) step = d_rx;
        st->mono_pts_ms += step;
    }
    st->last_raw_pts = frame->pts_ms;
    st->last_rx_ms = now_ms;

    emk_rtp_cache *rcache = &st->srv->rtp_cache;
    rcache->active = 0;
    rcache->nnals = 0;
    rtp_cache_reset_plans(rcache);

    size_t pos = 0;
    const uint8_t *nal;
    size_t nlen;
    int key = frame->keyframe;
    int cache_ok = st->sinks != NULL;
    while (emk_annexb_next(frame->data, frame->size, &pos, &nal, &nlen, NULL)) {
        note_nal(st, nal, nlen);
        if (emk_nal_is_key(st->codec, nal, nlen)) key = 1;
        if (nlen && cache_ok) {
            if (rtp_cache_push_nal(rcache, nal, nlen) != 0) cache_ok = 0;
        }
    }
    emk_frame f = *frame;
    f.keyframe = key;
    f.codec = st->codec;
    if (cache_ok && rcache->nnals > 0) {
        rcache->codec = f.codec;
        rcache->data = f.data;
        rcache->size = f.size;
        rcache->active = 1;
    }
    gop_append(&st->gop, &f);
    emk_rec_stream_on_frame(st, &f, st->mono_pts_ms);
    for (emk_sink *s = st->sinks; s;) {
        emk_sink *next = s->next;
        if (s->on_frame) s->on_frame(s, &f);
        s = next;
    }
    rcache->active = 0;
    return EMK_OK;
}

int emk_stream_take_idr_request(emk_stream *st) {
    if (!st || !st->idr_request) return 0;
    st->idr_request = 0;
    return 1;
}

emk_tap *emk_stream_tap(emk_stream *st, emk_frame_fn fn, void *user) {
    if (!st || !fn) return NULL;
    emk_tap *t = (emk_tap *)emk_calloc(1, sizeof *t);
    if (!t) return NULL;
    t->fn = fn;
    t->user = user;
    t->alive = 1;
    t->sink.on_frame = tap_frame;
    t->sink.on_detach = tap_detach;
    emk_stream_add_sink(st, &t->sink);
    return t;
}

void emk_tap_close(emk_tap *t) {
    if (!t) return;
    if (t->alive && t->sink.stream) emk_stream_del_sink(t->sink.stream, &t->sink);
    emk_free(t);
}

/* ---- RTP ---- */

static void rtp_hdr(uint8_t *b, int marker, uint8_t pt, uint16_t seq, uint32_t ts, uint32_t ssrc) {
    b[0] = 0x80;
    b[1] = (uint8_t)((marker ? 0x80 : 0) | (pt & 0x7f));
    b[2] = (uint8_t)(seq >> 8);
    b[3] = (uint8_t)seq;
    b[4] = (uint8_t)(ts >> 24);
    b[5] = (uint8_t)(ts >> 16);
    b[6] = (uint8_t)(ts >> 8);
    b[7] = (uint8_t)ts;
    b[8] = (uint8_t)(ssrc >> 24);
    b[9] = (uint8_t)(ssrc >> 16);
    b[10] = (uint8_t)(ssrc >> 8);
    b[11] = (uint8_t)ssrc;
}

static int emit_pkt(emk_rtp_cb cb, void *user, uint8_t *pkt, size_t payload, int marker,
                    uint8_t pt, uint16_t *seq, uint32_t ts, uint32_t ssrc) {
    rtp_hdr(pkt, marker, pt, *seq, ts, ssrc);
    (*seq)++;
    return cb(user, pkt, 12 + payload);
}

int emk_rtp_pack_raw(const uint8_t *payload, size_t len,
                     uint16_t *seq, uint32_t ts, uint32_t ssrc, uint8_t pt,
                     size_t mtu, emk_rtp_cb cb, void *user) {
    if (mtu < 13 || !payload || !len) return EMK_ERR_PARAM;
    size_t maxp = mtu - 12;
    uint8_t pkt[1500];
    if (mtu > sizeof pkt) mtu = sizeof pkt;
    maxp = mtu - 12;
    size_t off = 0;
    while (off < len) {
        size_t n = len - off;
        int last = 1;
        if (n > maxp) {
            n = maxp;
            last = 0;
        }
        memcpy(pkt + 12, payload + off, n);
        if (emit_pkt(cb, user, pkt, n, last, pt, seq, ts, ssrc) != 0) return EMK_ERR_IO;
        off += n;
    }
    return EMK_OK;
}

void emk_rtp_cache_free(emk_rtp_cache *c) {
    if (!c) return;
    emk_free(c->nals);
    for (int i = 0; i < EMK_RTP_PLAN_SLOTS; i++) {
        emk_free(c->plans[i].frags);
    }
    memset(c, 0, sizeof *c);
}

static emk_rtp_frag *rtp_plan_push(emk_rtp_plan *pl, int need_hint) {
    if (pl->count >= pl->cap) {
        int ncap = pl->cap ? pl->cap * 2 : 32;
        if (ncap < need_hint) ncap = need_hint;
        emk_rtp_frag *p = (emk_rtp_frag *)emk_malloc((size_t)ncap * sizeof(*p));
        if (!p) return NULL;
        if (pl->count) memcpy(p, pl->frags, (size_t)pl->count * sizeof(*p));
        emk_free(pl->frags);
        pl->frags = p;
        pl->cap = ncap;
    }
    return &pl->frags[pl->count++];
}

static int rtp_plan_build(const emk_rtp_cache *c, size_t mtu, emk_rtp_plan *pl) {
    size_t maxp = mtu - 12u;
    pl->mtu = mtu;
    pl->count = 0;
    pl->ready = 0;
    if (c->nnals <= 0) return -1;

    int hint = c->nnals + (int)(c->size / (maxp > 3 ? maxp - 3 : 1)) + 4;
    for (int i = 0; i < c->nnals; i++) {
        const uint8_t *n = c->nals[i].data;
        size_t left = c->nals[i].len;
        int last_nal = (i + 1 == c->nnals);
        if (left <= maxp) {
            emk_rtp_frag *fg = rtp_plan_push(pl, hint);
            if (!fg) return -1;
            fg->pay = n;
            fg->pay_len = (uint16_t)left;
            fg->prefix_len = 0;
            fg->marker = (uint8_t)(last_nal ? 1 : 0);
            continue;
        }
        if (c->codec == EMK_CODEC_H264) {
            size_t frag = maxp - 2u;
            if (frag < 1) return -1;
            size_t off = 1;
            uint8_t fu_ind = (uint8_t)((n[0] & 0x60u) | 28u);
            uint8_t nal_t = (uint8_t)(n[0] & 0x1fu);
            while (off < left) {
                size_t ntake = left - off;
                int start = (off == 1);
                int end = ntake <= frag;
                if (!end) ntake = frag;
                emk_rtp_frag *fg = rtp_plan_push(pl, hint);
                if (!fg) return -1;
                fg->prefix[0] = fu_ind;
                fg->prefix[1] = (uint8_t)((start ? 0x80u : 0u) | (end ? 0x40u : 0u) | nal_t);
                fg->prefix_len = 2;
                fg->pay = n + off;
                fg->pay_len = (uint16_t)ntake;
                fg->marker = (uint8_t)((end && last_nal) ? 1 : 0);
                off += ntake;
            }
        } else {
            size_t frag = maxp - 3u;
            if (frag < 1 || left < 2) return -1;
            size_t off = 2;
            uint8_t p0 = (uint8_t)((n[0] & 0x81u) | (49u << 1));
            uint8_t p1 = n[1];
            uint8_t nal_t = (uint8_t)((n[0] >> 1) & 0x3fu);
            while (off < left) {
                size_t ntake = left - off;
                int start = (off == 2);
                int end = ntake <= frag;
                if (!end) ntake = frag;
                emk_rtp_frag *fg = rtp_plan_push(pl, hint);
                if (!fg) return -1;
                fg->prefix[0] = p0;
                fg->prefix[1] = p1;
                fg->prefix[2] = (uint8_t)((start ? 0x80u : 0u) | (end ? 0x40u : 0u) | nal_t);
                fg->prefix_len = 3;
                fg->pay = n + off;
                fg->pay_len = (uint16_t)ntake;
                fg->marker = (uint8_t)((end && last_nal) ? 1 : 0);
                off += ntake;
            }
        }
    }
    pl->ready = 1;
    return 0;
}

const emk_rtp_plan *emk_server_rtp_plan(emk_server *srv, const emk_frame *frame, size_t mtu) {
    if (!srv || !frame || !frame->data || !frame->size || mtu < 16) return NULL;
    if (mtu > 1500) mtu = 1500;
    emk_rtp_cache *c = &srv->rtp_cache;
    if (!c->active || c->codec != frame->codec || c->data != frame->data || c->size != frame->size) {
        if (rtp_cache_scan(c, frame->codec, frame->data, frame->size) != 0) return NULL;
    }
    int slot = -1;
    for (int i = 0; i < EMK_RTP_PLAN_SLOTS; i++) {
        if (c->plans[i].ready && c->plans[i].mtu == mtu) return &c->plans[i];
        if (!c->plans[i].ready && slot < 0) slot = i;
    }
    if (slot < 0) slot = EMK_RTP_PLAN_SLOTS - 1;
    if (rtp_plan_build(c, mtu, &c->plans[slot]) != 0) return NULL;
    return &c->plans[slot];
}

int emk_rtp_pack_annexb(emk_codec codec, const uint8_t *annexb, size_t len,
                        uint16_t *seq, uint32_t ts, uint32_t ssrc, uint8_t pt,
                        size_t mtu, emk_rtp_cb cb, void *user) {
    if (mtu < 16) return EMK_ERR_PARAM;
    uint8_t pkt[1500];
    if (mtu > sizeof pkt) mtu = sizeof pkt;
    size_t maxp = mtu - 12;
    size_t pos = 0;
    const uint8_t *nal = NULL;
    size_t nlen = 0;
    const uint8_t *nals[64];
    size_t nlens[64];
    int count = 0;
    while (count < 64 && emk_annexb_next(annexb, len, &pos, &nal, &nlen, NULL)) {
        if (!nlen) continue;
        nals[count] = nal;
        nlens[count] = nlen;
        count++;
    }
    if (!count) return EMK_ERR_PARAM;
    for (int i = 0; i < count; i++) {
        const uint8_t *n = nals[i];
        size_t left = nlens[i];
        int last_nal = (i + 1 == count);
        if (left <= maxp) {
            memcpy(pkt + 12, n, left);
            if (emit_pkt(cb, user, pkt, left, last_nal, pt, seq, ts, ssrc) != 0) return EMK_ERR_IO;
            continue;
        }
        if (codec == EMK_CODEC_H264) {
            size_t frag = maxp - 2;
            if (frag < 1) return EMK_ERR_PARAM;
            size_t off = 1;
            while (off < left) {
                size_t ntake = left - off;
                int start = (off == 1);
                int end = ntake <= frag;
                if (!end) ntake = frag;
                pkt[12] = (uint8_t)((n[0] & 0x60) | 28);
                pkt[13] = (uint8_t)((start ? 0x80 : 0) | (end ? 0x40 : 0) | (n[0] & 0x1f));
                memcpy(pkt + 14, n + off, ntake);
                if (emit_pkt(cb, user, pkt, 2 + ntake, end && last_nal, pt, seq, ts, ssrc) != 0)
                    return EMK_ERR_IO;
                off += ntake;
            }
        } else {
            size_t frag = maxp - 3;
            if (frag < 1 || left < 2) return EMK_ERR_PARAM;
            size_t off = 2;
            while (off < left) {
                size_t ntake = left - off;
                int start = (off == 2);
                int end = ntake <= frag;
                if (!end) ntake = frag;
                pkt[12] = (uint8_t)((n[0] & 0x81) | (49 << 1));
                pkt[13] = n[1];
                pkt[14] = (uint8_t)((start ? 0x80 : 0) | (end ? 0x40 : 0) | ((n[0] >> 1) & 0x3f));
                memcpy(pkt + 15, n + off, ntake);
                if (emit_pkt(cb, user, pkt, 3 + ntake, end && last_nal, pt, seq, ts, ssrc) != 0)
                    return EMK_ERR_IO;
                off += ntake;
            }
        }
    }
    return EMK_OK;
}

int emk_depay_init(emk_depay *d, emk_codec codec, size_t cap) {
    memset(d, 0, sizeof *d);
    d->buf = (uint8_t *)emk_malloc(cap);
    if (!d->buf) return EMK_ERR_NOMEM;
    d->cap = cap;
    d->codec = codec;
    return EMK_OK;
}

void emk_depay_free(emk_depay *d) {
    emk_free(d->buf);
    memset(d, 0, sizeof *d);
}

void emk_depay_reset(emk_depay *d) {
    d->len = 0;
    d->in_fu = 0;
    d->has_ts = 0;
    d->have_seq = 0;
    d->lost = 0;
}

static int depay_append(emk_depay *d, const uint8_t *p, size_t n, int start_code) {
    size_t need = n + (start_code ? 4 : 0);
    if (d->len + need > d->cap) {
        d->len = 0;
        d->in_fu = 0;
        return -1;
    }
    if (start_code) {
        d->buf[d->len++] = 0;
        d->buf[d->len++] = 0;
        d->buf[d->len++] = 0;
        d->buf[d->len++] = 1;
    }
    memcpy(d->buf + d->len, p, n);
    d->len += n;
    return 0;
}

static void depay_emit(emk_depay *d, uint32_t ts,
                       void (*on_au)(const uint8_t *, size_t, uint32_t, void *), void *user) {
    if (d->len && !d->in_fu && on_au) on_au(d->buf, d->len, ts, user);
    d->len = 0;
    d->in_fu = 0;
}

int emk_depay_packet(emk_depay *d, const uint8_t *pkt, size_t len,
                     void (*on_au)(const uint8_t *au, size_t len, uint32_t ts, void *user),
                     void *user) {
    if (len < 12 || (pkt[0] & 0xc0) != 0x80) return EMK_ERR_PROTO;
    int cc = pkt[0] & 0x0f;
    int ext = pkt[0] & 0x10;
    int pad = pkt[0] & 0x20;
    int marker = (pkt[1] & 0x80) != 0;
    size_t off = 12u + (size_t)cc * 4u;
    if (off > len) return EMK_ERR_PROTO;
    if (ext) {
        if (off + 4 > len) return EMK_ERR_PROTO;
        size_t elen = ((size_t)pkt[off + 2] << 8 | pkt[off + 3]) * 4u;
        off += 4 + elen;
        if (off > len) return EMK_ERR_PROTO;
    }
    size_t end = len;
    if (pad) {
        uint8_t pb = pkt[len - 1];
        if (pb == 0 || off + pb > end) return EMK_ERR_PROTO;
        end -= pb;
    }
    if (off >= end) return EMK_ERR_PROTO;
    uint16_t seq = (uint16_t)((pkt[2] << 8) | pkt[3]);
    uint32_t ts = ((uint32_t)pkt[4] << 24) | ((uint32_t)pkt[5] << 16) |
                  ((uint32_t)pkt[6] << 8) | pkt[7];
    const uint8_t *pay = pkt + off;
    size_t plen = end - off;

    if (d->have_seq && seq != d->expect_seq) {
        d->len = 0;
        d->in_fu = 0;
        d->lost = 1;
    }
    d->expect_seq = (uint16_t)(seq + 1);
    d->have_seq = 1;

    if (d->has_ts && ts != d->ts && d->len && !d->in_fu) depay_emit(d, d->ts, on_au, user);
    d->ts = ts;
    d->has_ts = 1;

    if (d->codec == EMK_CODEC_H264) {
        int t = pay[0] & 0x1f;
        if (t >= 1 && t <= 23) {
            if (depay_append(d, pay, plen, 1) != 0) return EMK_ERR_NOMEM;
        } else if (t == 24) {
            size_t o = 1;
            while (o + 2 <= plen) {
                size_t n = ((size_t)pay[o] << 8) | pay[o + 1];
                o += 2;
                if (o + n > plen) break;
                if (depay_append(d, pay + o, n, 1) != 0) return EMK_ERR_NOMEM;
                o += n;
            }
        } else if (t == 28 && plen >= 2) {
            int start = pay[1] & 0x80;
            int endb = pay[1] & 0x40;
            uint8_t hdr = (uint8_t)((pay[0] & 0xe0) | (pay[1] & 0x1f));
            if (start) {
                d->in_fu = 1;
                if (depay_append(d, &hdr, 1, 1) != 0) return EMK_ERR_NOMEM;
            }
            if (!d->in_fu) return EMK_OK;
            if (depay_append(d, pay + 2, plen - 2, 0) != 0) return EMK_ERR_NOMEM;
            if (endb) d->in_fu = 0;
        }
    } else {
        if (plen < 2) return EMK_ERR_PROTO;
        int t = (pay[0] >> 1) & 0x3f;
        if (t < 48) {
            if (depay_append(d, pay, plen, 1) != 0) return EMK_ERR_NOMEM;
        } else if (t == 48) {
            size_t o = 2;
            while (o + 2 <= plen) {
                size_t n = ((size_t)pay[o] << 8) | pay[o + 1];
                o += 2;
                if (o + n > plen) break;
                if (depay_append(d, pay + o, n, 1) != 0) return EMK_ERR_NOMEM;
                o += n;
            }
        } else if (t == 49 && plen >= 3) {
            int start = pay[2] & 0x80;
            int endb = pay[2] & 0x40;
            uint8_t hdr[2];
            hdr[0] = (uint8_t)((pay[0] & 0x81) | ((pay[2] & 0x3f) << 1));
            hdr[1] = pay[1];
            if (start) {
                d->in_fu = 1;
                if (depay_append(d, hdr, 2, 1) != 0) return EMK_ERR_NOMEM;
            }
            if (!d->in_fu) return EMK_OK;
            if (depay_append(d, pay + 3, plen - 3, 0) != 0) return EMK_ERR_NOMEM;
            if (endb) d->in_fu = 0;
        }
    }
    if (marker && !d->in_fu) depay_emit(d, ts, on_au, user);
    return EMK_OK;
}

static int bit_get(const uint8_t *p, size_t nbits, size_t *bit) {
    if (*bit >= nbits) return -1;
    int v = (p[*bit >> 3] >> (7 - (*bit & 7))) & 1;
    (*bit)++;
    return v;
}

static int bit_ue(const uint8_t *p, size_t nbits, size_t *bit) {
    int zeros = 0;
    int b;
    while ((b = bit_get(p, nbits, bit)) == 0) {
        zeros++;
        if (zeros > 31) return -1;
    }
    if (b < 0) return -1;
    int v = 1;
    for (int i = 0; i < zeros; i++) {
        int x = bit_get(p, nbits, bit);
        if (x < 0) return -1;
        v = (v << 1) | x;
    }
    return v - 1;
}

static int bit_se(const uint8_t *p, size_t nbits, size_t *bit) {
    int u = bit_ue(p, nbits, bit);
    if (u < 0) return 0;
    return (u & 1) ? ((u + 1) >> 1) : -(u >> 1);
}

static size_t strip_epb(const uint8_t *nal, size_t len, size_t hdr_skip, uint8_t *rbsp, size_t cap) {
    size_t rlen = 0;
    for (size_t i = hdr_skip; i < len && rlen < cap; i++) {
        if (i + 2 < len && nal[i] == 0x00 && nal[i + 1] == 0x00 && nal[i + 2] == 0x03) {
            rbsp[rlen++] = 0x00;
            if (rlen < cap) rbsp[rlen++] = 0x00;
            i += 2;
        } else {
            rbsp[rlen++] = nal[i];
        }
    }
    return rlen;
}

int emk_sps_dimensions(emk_codec codec, const uint8_t *sps, size_t len, int *width, int *height) {
    if (!sps || !width || !height) return -1;
    *width = 320;
    *height = 240;
    uint8_t rbsp[512];
    if (codec == EMK_CODEC_H265) {
        if (len < 15) return -1;
        size_t rlen = strip_epb(sps, len, 2, rbsp, sizeof rbsp);
        if (rlen < 13) return -1;
        size_t bit = 0;
        bit += 4; /* sps_video_parameter_set_id */
        int max_sub = 0;
        for (int i = 0; i < 3; i++) max_sub = (max_sub << 1) | (bit_get(rbsp, rlen * 8, &bit) & 1);
        bit += 1; /* temporal_id_nesting */
        bit += 96; /* general PTL (12 bytes) */
        if (max_sub > 0) {
            int sub_prof[8] = {0}, sub_lvl[8] = {0};
            for (int i = 0; i < max_sub; i++) {
                sub_prof[i] = bit_get(rbsp, rlen * 8, &bit) == 1;
                sub_lvl[i] = bit_get(rbsp, rlen * 8, &bit) == 1;
            }
            for (int i = max_sub; i < 8; i++) bit += 2;
            for (int i = 0; i < max_sub; i++) {
                if (sub_prof[i]) bit += 88;
                if (sub_lvl[i]) bit += 8;
            }
        }
        if (bit_ue(rbsp, rlen * 8, &bit) < 0) return -1; /* sps_id */
        int cf = bit_ue(rbsp, rlen * 8, &bit);
        if (cf < 0) return -1;
        if (cf == 3) bit_get(rbsp, rlen * 8, &bit);
        int w = bit_ue(rbsp, rlen * 8, &bit);
        int h = bit_ue(rbsp, rlen * 8, &bit);
        if (w <= 0 || h <= 0) return -1;
        if (bit_get(rbsp, rlen * 8, &bit) == 1) {
            int cl = bit_ue(rbsp, rlen * 8, &bit);
            int cr = bit_ue(rbsp, rlen * 8, &bit);
            int ct = bit_ue(rbsp, rlen * 8, &bit);
            int cb = bit_ue(rbsp, rlen * 8, &bit);
            int sw = (cf == 1 || cf == 2) ? 2 : 1;
            int sh = (cf == 1) ? 2 : 1;
            if (cl >= 0 && cr >= 0 && ct >= 0 && cb >= 0) {
                w -= (cl + cr) * sw;
                h -= (ct + cb) * sh;
            }
        }
        if (w > 0 && h > 0) {
            *width = w;
            *height = h;
            return 0;
        }
        return -1;
    }

    if (len < 4) return -1;
    size_t rlen = strip_epb(sps, len, 1, rbsp, sizeof rbsp);
    if (rlen < 4) return -1;
    int prof = rbsp[0];
    size_t bit = 24;
    if (bit_ue(rbsp, rlen * 8, &bit) < 0) return -1; /* sps_id */
    int cf = 1;
    if (prof == 100 || prof == 110 || prof == 122 || prof == 244 || prof == 44 ||
        prof == 83 || prof == 86 || prof == 118 || prof == 128 || prof == 138) {
        cf = bit_ue(rbsp, rlen * 8, &bit);
        if (cf == 3) bit_get(rbsp, rlen * 8, &bit);
        bit_ue(rbsp, rlen * 8, &bit);
        bit_ue(rbsp, rlen * 8, &bit);
        bit_get(rbsp, rlen * 8, &bit);
        if (bit_get(rbsp, rlen * 8, &bit) == 1) {
            int cnt = (cf != 3) ? 8 : 12;
            for (int i = 0; i < cnt; i++) {
                if (bit_get(rbsp, rlen * 8, &bit) == 1) {
                    int sz = (i < 6) ? 16 : 64;
                    int last = 8, next = 8;
                    for (int j = 0; j < sz; j++) {
                        if (next != 0) next = (last + bit_se(rbsp, rlen * 8, &bit) + 256) % 256;
                        last = (next == 0) ? last : next;
                    }
                }
            }
        }
    }
    bit_ue(rbsp, rlen * 8, &bit); /* log2_max_frame_num */
    int poc = bit_ue(rbsp, rlen * 8, &bit);
    if (poc == 0) {
        bit_ue(rbsp, rlen * 8, &bit);
    } else if (poc == 1) {
        bit_get(rbsp, rlen * 8, &bit);
        bit_se(rbsp, rlen * 8, &bit);
        bit_se(rbsp, rlen * 8, &bit);
        int nref = bit_ue(rbsp, rlen * 8, &bit);
        for (int i = 0; i < nref && i < 256; i++) bit_se(rbsp, rlen * 8, &bit);
    }
    bit_ue(rbsp, rlen * 8, &bit); /* max_num_ref_frames */
    bit_get(rbsp, rlen * 8, &bit); /* gaps_in_frame_num */
    int mb_w = bit_ue(rbsp, rlen * 8, &bit);
    int mb_h = bit_ue(rbsp, rlen * 8, &bit);
    int mbs_only = bit_get(rbsp, rlen * 8, &bit);
    if (mb_w < 0 || mb_h < 0 || mbs_only < 0) return -1;
    if (!mbs_only) bit_get(rbsp, rlen * 8, &bit);
    bit_get(rbsp, rlen * 8, &bit); /* direct_8x8 */
    int w = (mb_w + 1) * 16;
    int h = (mb_h + 1) * 16 * (2 - mbs_only);
    if (bit_get(rbsp, rlen * 8, &bit) == 1) {
        int cl = bit_ue(rbsp, rlen * 8, &bit);
        int cr = bit_ue(rbsp, rlen * 8, &bit);
        int ct = bit_ue(rbsp, rlen * 8, &bit);
        int cb = bit_ue(rbsp, rlen * 8, &bit);
        int ux = (cf == 0) ? 1 : ((cf == 3) ? 1 : 2);
        int uy = ((cf == 1) ? 2 : 1) * (2 - mbs_only);
        if (cl >= 0 && cr >= 0 && ct >= 0 && cb >= 0) {
            w -= (cl + cr) * ux;
            h -= (ct + cb) * uy;
        }
    }
    if (w > 0 && h > 0) {
        *width = w;
        *height = h;
        return 0;
    }
    return -1;
}

struct emk_au_parser {
    emk_codec codec;
    uint8_t *buf;
    size_t cap;
    size_t len;
    int has_vcl;
};

static int nal_starts_picture(emk_codec codec, const uint8_t *nal, size_t len) {
    int t = emk_nal_type(codec, nal, len);
    if (codec == EMK_CODEC_H264) {
        if (t == 6 || t == 7 || t == 8 || t == 9) return 1;
        if (!emk_nal_is_vcl(codec, t)) return 0;
        size_t bit = 8;
        int mb = bit_ue(nal, len * 8, &bit);
        return mb == 0;
    }
    if (t == 32 || t == 33 || t == 34 || t == 35 || t == 39) return 1;
    if (!emk_nal_is_vcl(codec, t)) return 0;
    size_t bit = 16;
    int flag = bit_get(nal, len * 8, &bit);
    return flag == 1;
}

static int parser_emit_until(emk_au_parser *p, size_t end, emk_au_cb cb, void *user) {
    if (end == 0) return EMK_OK;
    int key = au_is_key(p->codec, p->buf, end);
    if (cb) cb(p->buf, end, key, user);
    memmove(p->buf, p->buf + end, p->len - end);
    p->len -= end;
    p->has_vcl = 0;
    return EMK_OK;
}

emk_au_parser *emk_au_parser_create(emk_codec codec, size_t cap) {
    if (cap < 4096) cap = 4096;
    emk_au_parser *p = (emk_au_parser *)emk_calloc(1, sizeof *p);
    if (!p) return NULL;
    p->buf = (uint8_t *)emk_malloc(cap);
    if (!p->buf) {
        emk_free(p);
        return NULL;
    }
    p->cap = cap;
    p->codec = codec;
    return p;
}

void emk_au_parser_destroy(emk_au_parser *p) {
    if (!p) return;
    emk_free(p->buf);
    emk_free(p);
}

static int parser_consume(emk_au_parser *p, emk_au_cb cb, void *user, int flush) {
    size_t search = 0;
    p->has_vcl = 0;
    for (;;) {
        size_t sc = 0, sc2 = 0;
        size_t i = find_start_code(p->buf, p->len, search, &sc);
        if (i >= p->len) return EMK_OK;
        size_t nal_off = i + sc;
        if (!flush && nal_off >= p->len) return EMK_OK;
        size_t j = find_start_code(p->buf, p->len, nal_off, &sc2);
        int complete = j < p->len;
        size_t nal_end = complete ? j : p->len;
        if (!complete && !flush) {
            /* 去掉末尾可能属于下一起始码前缀的零字节 */
            while (nal_end > nal_off && p->buf[nal_end - 1] == 0) nal_end--;
        }
        size_t nlen = nal_end > nal_off ? nal_end - nal_off : 0;
        int need = p->codec == EMK_CODEC_H265 ? 3 : 2;
        if ((int)nlen < need && !complete && !flush) return EMK_OK;
        const uint8_t *nal = p->buf + nal_off;
        int type = emk_nal_type(p->codec, nal, nlen);
        int newpic = nlen ? nal_starts_picture(p->codec, nal, nlen) : 0;
        if (i > 0 && newpic && (p->has_vcl || type == 9 || type == 35)) {
            parser_emit_until(p, i, cb, user);
            search = 0;
            continue;
        }
        if (!complete && !flush) return EMK_OK;
        if (emk_nal_is_vcl(p->codec, type)) p->has_vcl = 1;
        if (!complete) return EMK_OK;
        search = j;
    }
}

int emk_au_parser_feed(emk_au_parser *p, const uint8_t *data, size_t len,
                       emk_au_cb cb, void *user) {
    if (!p || (!data && len)) return EMK_ERR_PARAM;
    size_t off = 0;
    while (off < len) {
        size_t room = p->cap - p->len;
        if (room == 0) {
            int rc = parser_consume(p, cb, user, 0);
            if (rc != EMK_OK) return rc;
            room = p->cap - p->len;
            if (room == 0) return EMK_ERR_FULL;
        }
        size_t n = len - off;
        if (n > room) n = room;
        memcpy(p->buf + p->len, data + off, n);
        p->len += n;
        off += n;
        int rc = parser_consume(p, cb, user, 0);
        if (rc != EMK_OK) return rc;
    }
    return EMK_OK;
}

int emk_au_parser_flush(emk_au_parser *p, emk_au_cb cb, void *user) {
    if (!p) return EMK_ERR_PARAM;
    int rc = parser_consume(p, cb, user, 1);
    if (rc != EMK_OK) return rc;
    if (p->len) parser_emit_until(p, p->len, cb, user);
    p->has_vcl = 0;
    return EMK_OK;
}
