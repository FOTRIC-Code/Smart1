#include "internal.h"

#if !EMK_WITH_RTSP

int emk_rtsp_server_start(emk_server *srv) {
    if (srv && srv->cfg.rtsp_port)
        emk_log(srv, EMK_LOG_ERROR, "RTSP was disabled at build time");
    return EMK_OK;
}
void emk_rtsp_server_stop(emk_server *srv) { EMK_UNUSED(srv); }

#else

typedef struct emk_rtsp_conn emk_rtsp_conn;
typedef struct emk_rtsp_srv emk_rtsp_srv;

struct emk_rtsp_conn {
    int used;
    emk_server *srv;
    emk_rtsp_srv *owner;
    emk_fd fd;
    int slot;
    emk_lin in;
    emk_ring out;
    char session[20];
    emk_stream *stream;
    uint32_t stream_gen;
    int req_checked;
    int neg_on;
    int playing;
    int tcp;
    int ch_rtp;
    uint16_t client_rtp;
    emk_fd rtp_fd;
    emk_fd rtcp_fd;
    int rtp_slot;
    int rtcp_slot;
    struct sockaddr_in peer_rtp;
    uint16_t seq;
    uint32_t ssrc;
    uint32_t ts0;
    int64_t pts0;
    int have_pts;
    int sink_on;
    emk_sink sink;
    int64_t last_ms;
    int cseq;
    int wait_idr;
};

struct emk_rtsp_srv {
    emk_server *srv;
    emk_fd listen_fd;
    int listen_slot;
    emk_rtsp_conn *conns;
    int nconns;
    int sweep;
};

static void conn_close(emk_rtsp_conn *c);
static void udp_io(emk_server *srv, int slot);

static void rtsp_flush(emk_rtsp_conn *c) {
    if (!c->used) return;
    int rc = emk_ring_send(&c->out, c->fd);
    if (rc < 0) {
        conn_close(c);
        return;
    }
    emk_poll_set(c->srv, c->slot, c->out.len ? 3 : 1);
}

static int ring_put(emk_rtsp_conn *c, const void *p, size_t n) {
    if (emk_ring_space(&c->out) < n) {
        rtsp_flush(c);
        if (!c->used || emk_ring_space(&c->out) < n) return -1;
    }
    return emk_ring_write(&c->out, (const uint8_t *)p, n);
}

static void reply(emk_rtsp_conn *c, int code, const char *extra, const void *body, size_t blen) {
    const char *text = "OK";
    if (code == 400) text = "Bad Request";
    else if (code == 403) text = "Forbidden";
    else if (code == 404) text = "Not Found";
    else if (code == 454) text = "Session Not Found";
    else if (code == 461) text = "Unsupported Transport";
    else if (code == 500) text = "Internal Server Error";
    char hdr[1400];
    int n = snprintf(hdr, sizeof hdr,
                     "RTSP/1.0 %d %s\r\n"
                     "CSeq: %d\r\n"
                     "Server: emk/%s\r\n"
                     "%s%s%s"
                     "%s"
                     "Content-Length: %u\r\n\r\n",
                     code, text, c->cseq, EMK_VERSION,
                     c->session[0] ? "Session: " : "",
                     c->session[0] ? c->session : "",
                     c->session[0] ? "\r\n" : "",
                     extra ? extra : "",
                     (unsigned)blen);
    if (n < 0 || (size_t)n >= sizeof hdr) {
        conn_close(c);
        return;
    }
    if (ring_put(c, hdr, (size_t)n) != 0 || (blen && ring_put(c, body, blen) != 0)) {
        conn_close(c);
        return;
    }
    rtsp_flush(c);
}

static int hdr_get(const char *hdr, const char *key, char *out, size_t cap) {
    size_t klen = strlen(key);
    const char *p = hdr;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t linelen = nl ? (size_t)(nl - p) : strlen(p);
        if (linelen && p[linelen - 1] == '\r') linelen--;
        if (linelen > klen && p[klen] == ':') {
            int match = 1;
            for (size_t i = 0; i < klen; i++) {
                unsigned char a = (unsigned char)p[i];
                unsigned char b = (unsigned char)key[i];
                if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
                if (a != b) {
                    match = 0;
                    break;
                }
            }
            if (match) {
                size_t vs = klen + 1;
                while (vs < linelen && (p[vs] == ' ' || p[vs] == '\t')) vs++;
                size_t vn = linelen - vs;
                if (vn >= cap) vn = cap - 1;
                memcpy(out, p + vs, vn);
                out[vn] = 0;
                return 0;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return -1;
}

static void stream_name_from_url(const char *url, char *name, size_t cap) {
    const char *path = url ? url : "";
    const char *end;
    const char *last;
    const char *prev;
    size_t len;

    if (strncmp(path, "rtsp://", 7) == 0) {
        const char *s = strchr(path + 7, '/');
        path = s ? s : "";
    }
    while (*path == '/') path++;
    end = strchr(path, '?');
    if (!end) end = path + strlen(path);
    while (end > path && end[-1] == '/') end--;

    last = end;
    while (last > path && last[-1] != '/') last--;
    if ((size_t)(end - last) >= 8 && strncmp(last, "trackID=", 8) == 0) {
        prev = last;
        while (prev > path && prev[-1] == '/') prev--;
        last = prev;
        while (last > path && last[-1] != '/') last--;
        end = prev;
    }

    len = (size_t)(end - last);
    if (len >= cap) len = cap ? cap - 1 : 0;
    if (cap) {
        memcpy(name, last, len);
        name[len] = 0;
    }
}

static emk_stream *conn_stream(emk_rtsp_conn *c) {
    if (!c->stream || !c->stream->used || c->stream->gen != c->stream_gen) {
        c->stream = NULL;
        c->neg_on = 0;
    }
    return c->stream;
}

static int resolve_rtsp_stream(emk_rtsp_conn *c, const char *url, emk_stream **out_st) {
    emk_stream *st = conn_stream(c);
    if (st) {
        *out_st = st;
        return 200;
    }
    char name[EMK_NAME];
    stream_name_from_url(url, name, sizeof name);
    if (!c->req_checked) {
        c->req_checked = 1;
        int rc = emk_stream_request(c->srv, name, EMK_PROTO_RTSP, &st);
        if (rc != EMK_OK) return (rc == EMK_ERR_STATE || rc == EMK_ERR_PARAM) ? 404 : 403;
    } else {
        st = emk_stream_find(c->srv, name);
        if (!st) return 404;
    }
    c->stream = st;
    c->stream_gen = st->gen;
    if (!c->neg_on && !c->sink_on) {
        c->neg_on = 1;
        emk_stream_note_negotiating(st, 1);
    }
    *out_st = st;
    return 200;
}

static int ip_is_unusable(const char *ip) {
    return !ip || !ip[0] || strcmp(ip, "0.0.0.0") == 0 || strcmp(ip, "127.0.0.1") == 0;
}

/* Content-Base 必须是客户端刚连上的地址。自动猜本机 IP 失败时 public_ip
 * 会落成 127.0.0.1，播放器按它去 SETUP 就会连到自己的本机。 */
static const char *sdp_ip(emk_rtsp_conn *c, char *tmp, size_t cap) {
    struct sockaddr_in la;
    if (ip_is_unusable(c->srv->public_ip) &&
        emk_getsockname(c->fd, &la) == 0 &&
        inet_ntop(AF_INET, &la.sin_addr, tmp, (emk_socklen)cap) &&
        !ip_is_unusable(tmp))
        return tmp;
    return c->srv->public_ip;
}

static int make_sdp(emk_rtsp_conn *c, char *out, size_t cap) {
    emk_stream *st = c->stream;
    const char *codec = (st && st->codec == EMK_CODEC_H265) ? "H265" : "H264";
    char ipbuf[64];
    const char *ip = sdp_ip(c, ipbuf, sizeof ipbuf);
    int n = snprintf(out, cap,
                     "v=0\r\n"
                     "o=- 0 1 IN IP4 %s\r\n"
                     "s=emk\r\n"
                     "c=IN IP4 %s\r\n"
                     "t=0 0\r\n"
                     "m=video 0 RTP/AVP 96\r\n"
                     "a=rtpmap:96 %s/90000\r\n"
                     "a=control:trackID=0\r\n",
                     ip, ip, codec);
    if (n < 0 || (size_t)n >= cap) return -1;
    if (st && st->codec != EMK_CODEC_H265 && st->sps.len >= 4) {
        char sps[600], pps[400];
        sps[0] = pps[0] = 0;
        if (emk_b64_encode(st->sps.data, st->sps.len, sps, sizeof sps) > 0) {
            int m = snprintf(out + n, cap - (size_t)n,
                             "a=fmtp:96 packetization-mode=1;profile-level-id=%02x%02x%02x",
                             st->sps.data[1], st->sps.data[2], st->sps.data[3]);
            if (m < 0 || (size_t)m >= cap - (size_t)n) return -1;
            n += m;
            if (st->pps.len && emk_b64_encode(st->pps.data, st->pps.len, pps, sizeof pps) > 0) {
                m = snprintf(out + n, cap - (size_t)n, ";sprop-parameter-sets=%s,%s", sps, pps);
                if (m < 0 || (size_t)m >= cap - (size_t)n) return -1;
                n += m;
            }
            m = snprintf(out + n, cap - (size_t)n, "\r\n");
            if (m < 0 || (size_t)m >= cap - (size_t)n) return -1;
            n += m;
        }
    } else if (st && st->codec == EMK_CODEC_H265 && st->sps.len) {
        char vps[400], sps[600], pps[400];
        int pid = 1, tier = 0, lid = 93;
        vps[0] = sps[0] = pps[0] = 0;
        emk_hevc_parse_ptl(st->sps.data, st->sps.len, &pid, &tier, &lid);
        emk_b64_encode(st->vps.data, st->vps.len, vps, sizeof vps);
        emk_b64_encode(st->sps.data, st->sps.len, sps, sizeof sps);
        emk_b64_encode(st->pps.data, st->pps.len, pps, sizeof pps);
        int m = snprintf(out + n, cap - (size_t)n,
                         "a=fmtp:96 profile-id=%d;tier-flag=%d;level-id=%d;tx-mode=SRST;"
                         "sprop-vps=%s;sprop-sps=%s;sprop-pps=%s\r\n",
                         pid, tier, lid, vps, sps, pps);
        if (m > 0 && (size_t)m < cap - (size_t)n) n += m;
    }
    return n;
}

static int rtp_out(void *user, const uint8_t *pkt, size_t len) {
    emk_rtsp_conn *c = (emk_rtsp_conn *)user;
    if (c->tcp) {
        uint8_t h[4];
        h[0] = '$';
        h[1] = (uint8_t)c->ch_rtp;
        h[2] = (uint8_t)(len >> 8);
        h[3] = (uint8_t)len;
        if (emk_ring_space(&c->out) < len + 4) return -1;
        if (emk_ring_write(&c->out, h, 4) || emk_ring_write(&c->out, pkt, len)) return -1;
        return 0;
    }
    emk_sendto_nb(c->rtp_fd, pkt, len, &c->peer_rtp);
    return 0;
}

static size_t picture_outbuf(unsigned width, unsigned height, size_t limit) {
    size_t need;
    if (!width || !height) return 64u * 1024u;
    need = (size_t)width * (size_t)height / 2u;
    if (need < 64u * 1024u) {
        need = 64u * 1024u;
    } else {
        need += need / 16u;
        need = (need + 4095u) & ~(size_t)4095u;
    }
    if (limit && need > limit) {
        need = limit & ~(size_t)4095u;
        if (need < 64u * 1024u) need = 64u * 1024u;
    }
    return need;
}

static int ring_grow(emk_ring *b, size_t cap) {
    emk_ring neu;
    size_t left;
    size_t off;
    if (!b || cap <= b->cap) return 0;
    if (b->len > cap) return -1;
    if (emk_ring_init(&neu, cap) != EMK_OK) return -1;
    left = b->len;
    off = b->r;
    while (left) {
        size_t n = b->cap - off;
        if (n > left) n = left;
        if (emk_ring_write(&neu, b->data + off, n)) {
            emk_ring_free(&neu);
            return -1;
        }
        off = (off + n) % b->cap;
        left -= n;
    }
    emk_ring_free(b);
    *b = neu;
    return 0;
}

/* outbuf_bytes == 0：按这条连接正在播的画面放大 TCP 环，使一帧 IDR 放得下。
 * 应用显式设置了 outbuf_bytes 时保持原值，拥塞丢帧行为不变。 */
static void conn_fit_picture(emk_rtsp_conn *c) {
    emk_stream *st;
    int w = 0;
    int h = 0;
    size_t limit;
    size_t need;
    if (!c || !c->tcp || !c->srv || c->srv->cfg.outbuf_bytes) return;
    st = conn_stream(c);
    if (!st || !st->sps.len || st->codec == EMK_CODEC_NONE) return;
    if (emk_sps_dimensions(st->codec, st->sps.data, st->sps.len, &w, &h) != 0) return;
    limit = c->srv->cfg.frame_bytes;
    if (limit < 64u * 1024u) limit = 64u * 1024u;
    limit += limit / 16u;
    need = picture_outbuf((unsigned)w, (unsigned)h, limit);
    if (need <= c->out.cap) return;
    rtsp_flush(c);
    if (!c->used) return;
    if (ring_grow(&c->out, need) != 0) {
        emk_log(c->srv, EMK_LOG_WARN, "RTSP TCP ring grow to %u failed", (unsigned)need);
        return;
    }
    emk_log(c->srv, EMK_LOG_INFO, "RTSP TCP ring %u bytes for %dx%d", (unsigned)need, w, h);
}

static int ring_keep_rest(emk_ring *b, const emk_io *io, int n, size_t skip) {
    for (int i = 0; i < n; i++) {
        if (skip >= io[i].len) {
            skip -= io[i].len;
            continue;
        }
        if (emk_ring_write(b, io[i].base + skip, io[i].len - skip)) return -1;
        skip = 0;
    }
    return 0;
}

static void rtp_store_hdr(uint8_t h[12], int marker, uint8_t pt, uint16_t seq, uint32_t ts, uint32_t ssrc) {
    h[0] = 0x80u;
    h[1] = (uint8_t)((marker ? 0x80u : 0u) | (pt & 0x7fu));
    h[2] = (uint8_t)(seq >> 8);
    h[3] = (uint8_t)seq;
    h[4] = (uint8_t)(ts >> 24);
    h[5] = (uint8_t)(ts >> 16);
    h[6] = (uint8_t)(ts >> 8);
    h[7] = (uint8_t)ts;
    h[8] = (uint8_t)(ssrc >> 24);
    h[9] = (uint8_t)(ssrc >> 16);
    h[10] = (uint8_t)(ssrc >> 8);
    h[11] = (uint8_t)ssrc;
}

/* 0：已经发出或排进发送环。1：调用方改走原来的逐包拷贝。-1：连接出错。 */
static int rtsp_send_plan(emk_rtsp_conn *c, const emk_rtp_plan *plan, uint32_t ts) {
    if (c->tcp) {
        size_t need = 0;
        int queued = 0;
        int at = 0;
        uint16_t seq0 = c->seq;
        for (int i = 0; i < plan->count; i++)
            need += 16u + plan->frags[i].prefix_len + plan->frags[i].pay_len;
        if (c->out.len != 0 || emk_ring_space(&c->out) < need) return 1;
        while (at < plan->count) {
            enum { N = 8 };
            uint8_t hdrs[N][16];
            emk_io io[N * 3];
            int nio = 0;
            int batch = plan->count - at;
            size_t full = 0;
            if (batch > N) batch = N;
            for (int i = 0; i < batch; i++) {
                const emk_rtp_frag *fg = &plan->frags[at + i];
                size_t rtp_len = 12u + fg->prefix_len + fg->pay_len;
                uint16_t seq = c->seq++;
                uint8_t *h = hdrs[i];
                h[0] = '$';
                h[1] = (uint8_t)c->ch_rtp;
                h[2] = (uint8_t)(rtp_len >> 8);
                h[3] = (uint8_t)rtp_len;
                rtp_store_hdr(h + 4, fg->marker, 96, seq, ts, c->ssrc);
                if (queued) {
                    if (emk_ring_write(&c->out, h, 16) ||
                        (fg->prefix_len && emk_ring_write(&c->out, fg->prefix, fg->prefix_len)) ||
                        (fg->pay_len && emk_ring_write(&c->out, fg->pay, fg->pay_len)))
                        return -1;
                    continue;
                }
                io[nio].base = h;
                io[nio].len = 16;
                full += 16;
                nio++;
                if (fg->prefix_len) {
                    io[nio].base = fg->prefix;
                    io[nio].len = fg->prefix_len;
                    full += fg->prefix_len;
                    nio++;
                }
                if (fg->pay_len) {
                    io[nio].base = fg->pay;
                    io[nio].len = fg->pay_len;
                    full += fg->pay_len;
                    nio++;
                }
            }
            if (!queued) {
                int r = emk_sendv_nb(c->fd, io, nio);
                if (r < 0) {
                    if (c->seq == (uint16_t)(seq0 + at + batch) && at == 0) {
                        c->seq = seq0;
                        return 1;
                    }
                    return -1;
                }
                if ((size_t)r < full) {
                    if (ring_keep_rest(&c->out, io, nio, (size_t)r)) return -1;
                    queued = 1;
                }
            }
            at += batch;
        }
        return 0;
    }

    {
        int at = 0;
        while (at < plan->count) {
            enum { N = 16 };
            uint8_t hdrs[N][16];
            emk_io io[N][2];
            emk_dgram dg[N];
            int batch = plan->count - at;
            if (batch > N) batch = N;
            for (int i = 0; i < batch; i++) {
                const emk_rtp_frag *fg = &plan->frags[at + i];
                uint16_t seq = c->seq++;
                size_t hlen = 12;
                rtp_store_hdr(hdrs[i], fg->marker, 96, seq, ts, c->ssrc);
                if (fg->prefix_len) {
                    memcpy(hdrs[i] + 12, fg->prefix, fg->prefix_len);
                    hlen += fg->prefix_len;
                }
                io[i][0].base = hdrs[i];
                io[i][0].len = hlen;
                dg[i].io = io[i];
                dg[i].nio = 1;
                if (fg->pay_len) {
                    io[i][1].base = fg->pay;
                    io[i][1].len = fg->pay_len;
                    dg[i].nio = 2;
                }
            }
            if (emk_sendm_nb(c->rtp_fd, dg, batch, &c->peer_rtp) < 0 && at == 0) {
                c->seq = (uint16_t)(c->seq - batch);
                return 1;
            }
            at += batch;
        }
    }
    return 0;
}

static void rtsp_on_frame(emk_sink *s, const emk_frame *frame) {
    emk_rtsp_conn *c = EMK_CONTAINER(s, emk_rtsp_conn, sink);
    if (!c->used || !c->playing) return;
    conn_fit_picture(c);
    if (!c->used) return;
    if (!c->have_pts) {
        c->have_pts = 1;
        c->pts0 = frame->pts_ms;
        c->ts0 = emk_rand_u32();
    }
    int64_t d = frame->pts_ms - c->pts0;
    if (d < 0) d = 0;
    uint32_t ts = c->ts0 + (uint32_t)(d * 90);
    if (c->tcp) rtsp_flush(c);
    if (!c->used) return;
    if (c->wait_idr && !frame->keyframe) return;
    size_t mark = c->out.len;
    int rc = EMK_OK;
    const emk_rtp_plan *plan = emk_server_rtp_plan(c->srv, frame, 1400);
    if (plan) {
        int direct = rtsp_send_plan(c, plan, ts);
        if (direct < 0) {
            rc = EMK_ERR_IO;
        } else if (direct > 0) {
            if (c->tcp) {
                uint8_t thdr[16];
                thdr[0] = '$';
                thdr[1] = (uint8_t)c->ch_rtp;
                thdr[4] = 0x80u;
                thdr[8] = (uint8_t)(ts >> 24);
                thdr[9] = (uint8_t)(ts >> 16);
                thdr[10] = (uint8_t)(ts >> 8);
                thdr[11] = (uint8_t)ts;
                thdr[12] = (uint8_t)(c->ssrc >> 24);
                thdr[13] = (uint8_t)(c->ssrc >> 16);
                thdr[14] = (uint8_t)(c->ssrc >> 8);
                thdr[15] = (uint8_t)c->ssrc;
                for (int i = 0; i < plan->count; i++) {
                    const emk_rtp_frag *fg = &plan->frags[i];
                    size_t rtp_len = 12u + fg->prefix_len + fg->pay_len;
                    uint16_t seq = c->seq++;
                    if (emk_ring_space(&c->out) < rtp_len + 4u) {
                        rc = EMK_ERR_IO;
                        break;
                    }
                    thdr[2] = (uint8_t)(rtp_len >> 8);
                    thdr[3] = (uint8_t)rtp_len;
                    thdr[5] = (uint8_t)((fg->marker ? 0x80u : 0u) | 96u);
                    thdr[6] = (uint8_t)(seq >> 8);
                    thdr[7] = (uint8_t)seq;
                    if (emk_ring_write(&c->out, thdr, 16) ||
                        (fg->prefix_len && emk_ring_write(&c->out, fg->prefix, fg->prefix_len)) ||
                        (fg->pay_len && emk_ring_write(&c->out, fg->pay, fg->pay_len))) {
                        rc = EMK_ERR_IO;
                        break;
                    }
                }
            } else {
                uint8_t pkt[1500];
                pkt[0] = 0x80u;
                pkt[4] = (uint8_t)(ts >> 24);
                pkt[5] = (uint8_t)(ts >> 16);
                pkt[6] = (uint8_t)(ts >> 8);
                pkt[7] = (uint8_t)ts;
                pkt[8] = (uint8_t)(c->ssrc >> 24);
                pkt[9] = (uint8_t)(c->ssrc >> 16);
                pkt[10] = (uint8_t)(c->ssrc >> 8);
                pkt[11] = (uint8_t)c->ssrc;
                for (int i = 0; i < plan->count; i++) {
                    const emk_rtp_frag *fg = &plan->frags[i];
                    uint16_t seq = c->seq++;
                    pkt[1] = (uint8_t)((fg->marker ? 0x80u : 0u) | 96u);
                    pkt[2] = (uint8_t)(seq >> 8);
                    pkt[3] = (uint8_t)seq;
                    if (fg->prefix_len) memcpy(pkt + 12, fg->prefix, fg->prefix_len);
                    if (fg->pay_len) memcpy(pkt + 12 + fg->prefix_len, fg->pay, fg->pay_len);
                    emk_sendto_nb(c->rtp_fd, pkt, 12u + fg->prefix_len + fg->pay_len, &c->peer_rtp);
                }
            }
        }
    } else {
        rc = emk_rtp_pack_annexb(frame->codec, frame->data, frame->size, &c->seq, ts,
                                 c->ssrc, 96, 1400, rtp_out, c);
    }
    if (rc != EMK_OK && c->tcp) {
        emk_ring_rollback(&c->out, mark);
        c->wait_idr = 1;
        if (c->stream) emk_stream_request_idr(c->stream);
        return;
    }
    c->wait_idr = 0;
    if (c->tcp && c->used) rtsp_flush(c);
}

static void rtsp_on_detach(emk_sink *s) {
    emk_rtsp_conn *c = EMK_CONTAINER(s, emk_rtsp_conn, sink);
    c->sink_on = 0;
    c->neg_on = 0;
    c->playing = 0;
    if (s->stream) emk_stream_del_sink(s->stream, s);
    c->stream = NULL;
    conn_close(c);
}

static void conn_close(emk_rtsp_conn *c) {
    if (!c || !c->used) return;
    c->used = 0;
    c->playing = 0;
    emk_stream *st = conn_stream(c);
    if (c->neg_on && st) {
        c->neg_on = 0;
        emk_stream_note_negotiating(st, -1);
    }
    if (c->sink_on && st) {
        c->sink_on = 0;
        emk_stream_del_sink(st, &c->sink);
    }
    if (c->slot >= 0) emk_poll_del(c->srv, c->slot);
    if (c->rtp_slot >= 0) emk_poll_del(c->srv, c->rtp_slot);
    if (c->rtcp_slot >= 0) emk_poll_del(c->srv, c->rtcp_slot);
    emk_fd_close(c->fd);
    emk_fd_close(c->rtp_fd);
    emk_fd_close(c->rtcp_fd);
    c->fd = c->rtp_fd = c->rtcp_fd = EMK_FD_INVALID;
    c->slot = c->rtp_slot = c->rtcp_slot = -1;
    emk_lin_free(&c->in);
    emk_ring_free(&c->out);
}

static void note_rtcp(emk_rtsp_conn *c, const uint8_t *p, size_t n) {
    c->last_ms = emk_now_ms();
    size_t o = 0;
    while (o + 4 <= n) {
        int pt = p[o + 1];
        int fmt = p[o] & 0x1f;
        size_t bytes = ((size_t)((p[o + 2] << 8) | p[o + 3]) + 1u) * 4u;
        if (bytes < 4 || o + bytes > n) break;
        if (pt == 206 && (fmt == 1 || fmt == 4) && c->stream)
            emk_stream_request_idr(c->stream);
        o += bytes;
    }
}

static int bind_udp_pair(emk_rtsp_conn *c, uint16_t *rtp_port, uint16_t *rtcp_port) {
    *rtp_port = emk_alloc_udp_port(c->srv, &c->rtp_fd);
    if (!*rtp_port) return -1;
    *rtcp_port = emk_alloc_udp_port(c->srv, &c->rtcp_fd);
    if (!*rtcp_port) {
        emk_fd_close(c->rtp_fd);
        c->rtp_fd = EMK_FD_INVALID;
        return -1;
    }
    c->rtp_slot = emk_poll_add(c->srv, c->rtp_fd, 1, udp_io, c);
    c->rtcp_slot = emk_poll_add(c->srv, c->rtcp_fd, 1, udp_io, c);
    if (c->rtp_slot < 0 || c->rtcp_slot < 0) return -1;
    return 0;
}

static void handle(emk_rtsp_conn *c, char *hdr) {
    char *line_end = strstr(hdr, "\n");
    char line[256];
    if (!line_end) {
        reply(c, 400, NULL, NULL, 0);
        return;
    }
    size_t ln = (size_t)(line_end - hdr);
    if (ln >= sizeof line) ln = sizeof line - 1;
    memcpy(line, hdr, ln);
    line[ln] = 0;
    if (ln && line[ln - 1] == '\r') line[ln - 1] = 0;
    char method[16], url[300], ver[16];
    if (sscanf(line, "%15s %299s %15s", method, url, ver) != 3) {
        reply(c, 400, NULL, NULL, 0);
        return;
    }
    char cseq[32];
    c->cseq = 0;
    if (hdr_get(hdr, "CSeq", cseq, sizeof cseq) == 0) c->cseq = atoi(cseq);
    c->last_ms = emk_now_ms();

    if (strcmp(method, "OPTIONS") == 0) {
        reply(c, 200, "Public: OPTIONS, DESCRIBE, SETUP, PLAY, PAUSE, TEARDOWN, GET_PARAMETER\r\n", NULL, 0);
        return;
    }
    if (strcmp(method, "GET_PARAMETER") == 0 || strcmp(method, "SET_PARAMETER") == 0) {
        if (!c->session[0]) {
            reply(c, 454, NULL, NULL, 0);
            return;
        }
        reply(c, 200, NULL, NULL, 0);
        return;
    }
    if (strcmp(method, "DESCRIBE") == 0) {
        emk_stream *st = NULL;
        int code = resolve_rtsp_stream(c, url, &st);
        if (code != 200) {
            reply(c, code, NULL, NULL, 0);
            return;
        }
        char sdp[1200];
        int n = make_sdp(c, sdp, sizeof sdp);
        if (n < 0) {
            reply(c, 500, NULL, NULL, 0);
            return;
        }
        char extra[256];
        char ipbuf[64];
        const char *ip = sdp_ip(c, ipbuf, sizeof ipbuf);
        snprintf(extra, sizeof extra,
                 "Content-Type: application/sdp\r\n"
                 "Content-Base: rtsp://%s:%u/%s/\r\n",
                 ip, (unsigned)c->srv->cfg.rtsp_port, st->name);
        reply(c, 200, extra, sdp, (size_t)n);
        return;
    }
    if (strcmp(method, "SETUP") == 0) {
        emk_stream *st = NULL;
        int code = resolve_rtsp_stream(c, url, &st);
        if (code != 200) {
            reply(c, code, NULL, NULL, 0);
            return;
        }
        char transport[300];
        if (hdr_get(hdr, "Transport", transport, sizeof transport) != 0) {
            reply(c, 461, NULL, NULL, 0);
            return;
        }
        if (!c->session[0]) {
            snprintf(c->session, sizeof c->session, "%08x", emk_rand_u32());
            c->ssrc = emk_rand_u32();
            c->seq = (uint16_t)emk_rand_u32();
        }
        char extra[320];
        if (strstr(transport, "TCP") || strstr(transport, "tcp")) {
            char inter[32];
            c->tcp = 1;
            c->ch_rtp = 0;
            if (emk_param_get(transport, "interleaved", inter, sizeof inter) == 0)
                c->ch_rtp = atoi(inter);
            snprintf(extra, sizeof extra,
                     "Transport: RTP/AVP/TCP;unicast;interleaved=%d-%d;ssrc=%08X\r\n",
                     c->ch_rtp, c->ch_rtp + 1, c->ssrc);
            reply(c, 200, extra, NULL, 0);
            return;
        }
        char pair[32];
        if (emk_param_get(transport, "client_port", pair, sizeof pair) != 0) {
            reply(c, 461, NULL, NULL, 0);
            return;
        }
        unsigned a = 0, b = 0;
        if (sscanf(pair, "%u-%u", &a, &b) < 1) {
            reply(c, 461, NULL, NULL, 0);
            return;
        }
        uint16_t sp = 0, sc = 0;
        if (c->rtp_fd == EMK_FD_INVALID && bind_udp_pair(c, &sp, &sc) != 0) {
            reply(c, 500, NULL, NULL, 0);
            return;
        }
        c->tcp = 0;
        c->client_rtp = (uint16_t)a;
        memset(&c->peer_rtp, 0, sizeof c->peer_rtp);
        c->peer_rtp.sin_family = AF_INET;
        c->peer_rtp.sin_port = emk_htons(c->client_rtp);
        struct sockaddr_in peer;
        if (emk_getpeername(c->fd, &peer) == 0) c->peer_rtp.sin_addr = peer.sin_addr;
        if (!sp) {
            struct sockaddr_in la;
            if (emk_getsockname(c->rtp_fd, &la) == 0) sp = emk_ntohs(la.sin_port);
            if (emk_getsockname(c->rtcp_fd, &la) == 0) sc = emk_ntohs(la.sin_port);
        }
        snprintf(extra, sizeof extra,
                 "Transport: RTP/AVP;unicast;client_port=%u-%u;server_port=%u-%u;ssrc=%08X\r\n",
                 a, b ? b : a + 1, (unsigned)sp, (unsigned)sc, c->ssrc);
        reply(c, 200, extra, NULL, 0);
        return;
    }
    if (strcmp(method, "PLAY") == 0) {
        emk_stream *st = conn_stream(c);
        if (!c->session[0] || !st) {
            reply(c, 454, NULL, NULL, 0);
            return;
        }
        c->playing = 1;
        conn_fit_picture(c);
        if (!c->used) return;
        char extra[400];
        snprintf(extra, sizeof extra, "Range: npt=now-\r\nRTP-Info: url=%s;seq=%u;rtptime=%u\r\n",
                 url, (unsigned)c->seq, c->have_pts ? c->ts0 : 0);
        reply(c, 200, extra, NULL, 0);
        if (c->used && !c->sink_on) {
            c->sink.on_frame = rtsp_on_frame;
            c->sink.on_detach = rtsp_on_detach;
            c->sink.is_viewer = 1;
            c->sink_on = 1;
            emk_stream_add_sink(st, &c->sink);
            if (c->neg_on) {
                c->neg_on = 0;
                emk_stream_note_negotiating(st, -1);
            }
        }
        return;
    }
    if (strcmp(method, "PAUSE") == 0) {
        c->playing = 0;
        reply(c, 200, NULL, NULL, 0);
        return;
    }
    if (strcmp(method, "TEARDOWN") == 0) {
        reply(c, 200, NULL, NULL, 0);
        conn_close(c);
        return;
    }
    reply(c, 400, NULL, NULL, 0);
}

static void parse_in(emk_rtsp_conn *c) {
    while (c->used && c->in.len > 0) {
        if (c->in.data[0] == '$') {
            if (c->in.len < 4) return;
            size_t plen = ((size_t)c->in.data[2] << 8) | c->in.data[3];
            if (c->in.len < 4 + plen) return;
            if ((int)c->in.data[1] == c->ch_rtp + 1) note_rtcp(c, c->in.data + 4, plen);
            emk_lin_consume(&c->in, 4 + plen);
            continue;
        }
        size_t i;
        int found = 0;
        for (i = 0; i + 3 < c->in.len; i++) {
            if (c->in.data[i] == '\r' && c->in.data[i + 1] == '\n' &&
                c->in.data[i + 2] == '\r' && c->in.data[i + 3] == '\n') {
                found = 1;
                break;
            }
        }
        if (!found) {
            if (c->in.len > 12000) conn_close(c);
            return;
        }
        size_t header = i;
        char tmp[2048];
        if (header >= sizeof tmp) {
            conn_close(c);
            return;
        }
        memcpy(tmp, c->in.data, header);
        tmp[header] = 0;
        char cl[32];
        size_t body = 0;
        if (hdr_get(tmp, "Content-Length", cl, sizeof cl) == 0) body = (size_t)atoi(cl);
        /* hdr_get 会改写 tmp，所以在取 Content-Length 之前拷一份给 handle。 */
        if (c->in.len < header + 4 + body) return;
        char raw[2048];
        memcpy(raw, c->in.data, header);
        raw[header] = 0;
        handle(c, raw);
        if (!c->used) return;
        emk_lin_consume(&c->in, header + 4 + body);
    }
}

static void udp_io(emk_server *srv, int slot) {
    emk_rtsp_conn *c = (emk_rtsp_conn *)srv->polls[slot].user;
    if (!c || !c->used) return;
    uint8_t buf[1500];
    struct sockaddr_in from;
    emk_fd fd = srv->polls[slot].fd;
    for (;;) {
        int n = emk_recvfrom_nb(fd, buf, sizeof buf, &from);
        if (n <= 0) break;
        c->last_ms = emk_now_ms();
        if (fd == c->rtp_fd) {
            c->peer_rtp = from;
        } else {
            note_rtcp(c, buf, (size_t)n);
        }
    }
}

static void tcp_io(emk_server *srv, int slot) {
    emk_rtsp_conn *c = (emk_rtsp_conn *)srv->polls[slot].user;
    if (!c || !c->used) return;
    if (c->out.len) rtsp_flush(c);
    if (!c->used) return;
    uint8_t tmp[2048];
    for (;;) {
        int n = emk_recv_nb(c->fd, tmp, sizeof tmp);
        if (n == 0) break;
        if (n < 0) {
            conn_close(c);
            return;
        }
        if (c->in.len + (size_t)n > c->in.cap) {
            conn_close(c);
            return;
        }
        memcpy(c->in.data + c->in.len, tmp, (size_t)n);
        c->in.len += (size_t)n;
    }
    parse_in(c);
}

static void on_listen(emk_server *srv, int slot) {
    emk_rtsp_srv *rs = (emk_rtsp_srv *)srv->polls[slot].user;
    for (;;) {
        emk_fd fd = EMK_FD_INVALID;
        char ip[64];
        uint16_t port = 0;
        int rc = emk_tcp_accept(rs->listen_fd, &fd, ip, sizeof ip, &port);
        if (rc <= 0) break;
        emk_rtsp_conn *c = NULL;
        for (int i = 0; i < rs->nconns; i++) {
            if (!rs->conns[i].used) {
                c = &rs->conns[i];
                break;
            }
        }
        if (!c) {
            emk_fd_close(fd);
            emk_log(srv, EMK_LOG_WARN, "RTSP client limit reached");
            continue;
        }
        memset(c, 0, sizeof *c);
        c->used = 1;
        c->srv = srv;
        c->owner = rs;
        c->fd = fd;
        c->rtp_fd = c->rtcp_fd = EMK_FD_INVALID;
        c->slot = c->rtp_slot = c->rtcp_slot = -1;
        c->last_ms = emk_now_ms();
        size_t in_cap = 16 * 1024;
        size_t out_cap = srv->cfg.outbuf_bytes ? srv->cfg.outbuf_bytes : 65536;
        if (emk_lin_init(&c->in, in_cap) != EMK_OK || emk_ring_init(&c->out, out_cap) != EMK_OK) {
            emk_lin_free(&c->in);
            emk_ring_free(&c->out);
            emk_fd_close(fd);
            c->used = 0;
            continue;
        }
        c->slot = emk_poll_add(srv, fd, 1, tcp_io, c);
        if (c->slot < 0) {
            conn_close(c);
            continue;
        }
        emk_log(srv, EMK_LOG_INFO, "RTSP client %s:%u", ip, (unsigned)port);
    }
}

static void sweep(emk_server *srv, void *user) {
    emk_rtsp_srv *rs = (emk_rtsp_srv *)user;
    EMK_UNUSED(srv);
    int64_t now = emk_now_ms();
    for (int i = 0; i < rs->nconns; i++) {
        emk_rtsp_conn *c = &rs->conns[i];
        if (!c->used) continue;
        if (now - c->last_ms > 90000) {
            emk_log(srv, EMK_LOG_INFO, "RTSP session %s timeout", c->session);
            conn_close(c);
        }
    }
}

int emk_rtsp_server_start(emk_server *srv) {
    if (!srv->cfg.rtsp_port) return EMK_OK;
    emk_rtsp_srv *rs = (emk_rtsp_srv *)emk_calloc(1, sizeof *rs);
    if (!rs) return EMK_ERR_NOMEM;
    rs->srv = srv;
    rs->nconns = srv->cfg.max_rtsp_clients > 0 ? srv->cfg.max_rtsp_clients : 4;
    rs->conns = (emk_rtsp_conn *)emk_calloc((size_t)rs->nconns, sizeof(emk_rtsp_conn));
    rs->listen_fd = emk_tcp_listen(srv->bind_ip, srv->cfg.rtsp_port);
    if (!rs->conns || rs->listen_fd == EMK_FD_INVALID) {
        emk_log(srv, EMK_LOG_ERROR, "RTSP listen %u failed", (unsigned)srv->cfg.rtsp_port);
        emk_fd_close(rs->listen_fd);
        emk_free(rs->conns);
        emk_free(rs);
        return EMK_ERR_IO;
    }
    rs->listen_slot = emk_poll_add(srv, rs->listen_fd, 1, on_listen, rs);
    if (rs->listen_slot < 0) {
        emk_fd_close(rs->listen_fd);
        emk_free(rs->conns);
        emk_free(rs);
        return EMK_ERR_FULL;
    }
    rs->sweep = emk_timer_add(srv, emk_now_ms() + 10000, 10000, sweep, rs);
    srv->rtsp = rs;
    emk_log(srv, EMK_LOG_INFO, "RTSP listen %s:%u", srv->public_ip, (unsigned)srv->cfg.rtsp_port);
    return EMK_OK;
}

void emk_rtsp_server_stop(emk_server *srv) {
    emk_rtsp_srv *rs = (emk_rtsp_srv *)srv->rtsp;
    if (!rs) return;
    emk_timer_del(srv, rs->sweep);
    for (int i = 0; i < rs->nconns; i++)
        if (rs->conns[i].used) conn_close(&rs->conns[i]);
    emk_poll_del(srv, rs->listen_slot);
    emk_fd_close(rs->listen_fd);
    emk_free(rs->conns);
    emk_free(rs);
    srv->rtsp = NULL;
}

#endif
