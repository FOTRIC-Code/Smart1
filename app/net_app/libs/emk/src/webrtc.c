#include "internal.h"

#if EMK_WITH_WEBRTC && EMK_HAVE_MBEDTLS

#include "mbedtls/error.h"

#define EMK_NACK_CACHE_PACKETS 128
#define EMK_NACK_PACKET_BYTES 1500
#define EMK_RTP_MTU 1360

typedef struct emk_rtp_cache_entry {
    uint16_t seq;
    uint16_t len;
    int valid;
    uint8_t data[EMK_NACK_PACKET_BYTES];
} emk_rtp_cache_entry;

typedef struct emk_peer {
    int used;
    emk_server *srv;
    emk_stream *stream;
    uint32_t stream_gen;
    int neg_on;
    struct sockaddr_in peer;
    int have_peer;
    char ufrag[12];
    char pwd[28];
    int dtls_server;
    emk_dtls *dtls;
    int ready;
    emk_srtp tx;
    emk_srtp rx;
    uint16_t seq;
    uint32_t ssrc;
    uint32_t ts0;
    int64_t pts0;
    int have_pts;
    uint8_t pt;
    int sink_on;
    emk_sink sink;
    int64_t last_ms;
    emk_rtp_cache_entry nack_cache[EMK_NACK_CACHE_PACKETS];
} emk_peer;

typedef struct emk_webrtc {
    emk_server *srv;
    emk_peer *peers;
    int npeers;
    emk_fd fd;
    int slot;
    uint16_t port;
    int timer;
} emk_webrtc;

static emk_fd peer_fd(emk_peer *p) {
    emk_webrtc *w = p && p->srv ? (emk_webrtc *)p->srv->webrtc : NULL;
    return w ? w->fd : EMK_FD_INVALID;
}

static emk_stream *peer_stream(emk_peer *p) {
    if (!p->stream || !p->stream->used || p->stream->gen != p->stream_gen) {
        p->stream = NULL;
        p->neg_on = 0;
    }
    return p->stream;
}

static void peer_close(emk_peer *p) {
    if (!p || !p->used) return;
    emk_stream *st = peer_stream(p);
    if (p->neg_on && st) {
        p->neg_on = 0;
        emk_stream_note_negotiating(st, -1);
    }
    if (p->sink_on && st) {
        p->sink_on = 0;
        emk_stream_del_sink(st, &p->sink);
    }
    emk_dtls_destroy(p->dtls);
    memset(p, 0, sizeof *p);
}

static void flush_dtls(emk_peer *p) {
    if (!p->dtls || !p->have_peer) return;
    uint8_t buf[1600];
    for (;;) {
        int n = emk_dtls_take_output(p->dtls, buf, sizeof buf);
        if (n <= 0) break;
        emk_sendto_nb(peer_fd(p), buf, (size_t)n, &p->peer);
    }
}

static int send_rtp(void *user, const uint8_t *pkt, size_t len) {
    emk_peer *p = (emk_peer *)user;
    uint8_t buf[1500];
    uint16_t seq;
    emk_rtp_cache_entry *entry;

    if (len + 10 > sizeof buf) return -1;
    if (len < 4) return -1;
    seq = (uint16_t)(((uint16_t)pkt[2] << 8) | pkt[3]);
    memcpy(buf, pkt, len);
    size_t n = len;
    if (emk_srtp_protect(&p->tx, buf, &n, sizeof buf) != EMK_OK) return -1;
    entry = &p->nack_cache[seq % EMK_NACK_CACHE_PACKETS];
    entry->seq = seq;
    entry->len = (uint16_t)n;
    entry->valid = 1;
    memcpy(entry->data, buf, n);
    emk_sendto_nb(peer_fd(p), buf, n, &p->peer);
    return 0;
}

static void resend_cached_rtp(emk_peer *p, uint16_t seq) {
    emk_rtp_cache_entry *entry;

    if (!p || !p->have_peer) return;
    entry = &p->nack_cache[seq % EMK_NACK_CACHE_PACKETS];
    if (!entry->valid || entry->seq != seq || entry->len == 0) return;
    emk_sendto_nb(peer_fd(p), entry->data, entry->len, &p->peer);
}

void emk_rtcp_nack_foreach(const uint8_t *pkt, size_t len,
                           emk_nack_seq_fn fn, void *user) {
    size_t off;

    if (!pkt || !fn || len < 12) return;
    for (off = 12; off + 4 <= len; off += 4) {
        uint16_t pid = (uint16_t)(((uint16_t)pkt[off] << 8) | pkt[off + 1]);
        uint16_t blp = (uint16_t)(((uint16_t)pkt[off + 2] << 8) | pkt[off + 3]);
        int bit;

        fn(pid, user);
        for (bit = 0; bit < 16; bit++) {
            if (blp & (uint16_t)(1u << bit))
                fn((uint16_t)(pid + bit + 1), user);
        }
    }
}

static void resend_nack_seq(uint16_t seq, void *user) {
    resend_cached_rtp((emk_peer *)user, seq);
}

static void on_frame(emk_sink *s, const emk_frame *frame) {
    emk_peer *p = EMK_CONTAINER(s, emk_peer, sink);
    if (!p->ready || !p->have_peer) return;
    if (p->stream && frame->codec != p->stream->codec && p->stream->codec != EMK_CODEC_NONE) return;
    if (!p->have_pts) {
        p->have_pts = 1;
        p->pts0 = frame->pts_ms;
        p->ts0 = emk_rand_u32();
    }
    int64_t d = frame->pts_ms - p->pts0;
    if (d < 0) d = 0;
    uint32_t ts = p->ts0 + (uint32_t)(d * 90);
    const emk_rtp_plan *plan = emk_server_rtp_plan(p->srv, frame, EMK_RTP_MTU);
    if (plan) {
        uint8_t hdr[12];
        emk_fd fd = peer_fd(p);
        emk_io io[16];
        emk_dgram dg[16];
        int batch = 0;
        hdr[0] = 0x80u;
        hdr[4] = (uint8_t)(ts >> 24);
        hdr[5] = (uint8_t)(ts >> 16);
        hdr[6] = (uint8_t)(ts >> 8);
        hdr[7] = (uint8_t)ts;
        hdr[8] = (uint8_t)(p->ssrc >> 24);
        hdr[9] = (uint8_t)(p->ssrc >> 16);
        hdr[10] = (uint8_t)(p->ssrc >> 8);
        hdr[11] = (uint8_t)p->ssrc;
        for (int i = 0; i < plan->count; i++) {
            const emk_rtp_frag *fg = &plan->frags[i];
            uint16_t seq = p->seq++;
            emk_rtp_cache_entry *entry = &p->nack_cache[seq % EMK_NACK_CACHE_PACKETS];
            size_t n = 0;
            hdr[1] = (uint8_t)((fg->marker ? 0x80u : 0u) | (p->pt & 0x7fu));
            hdr[2] = (uint8_t)(seq >> 8);
            hdr[3] = (uint8_t)seq;
            if (emk_srtp_protect_frag(&p->tx, entry->data, sizeof entry->data, hdr,
                                      fg->prefix, fg->prefix_len,
                                      fg->pay, fg->pay_len, &n) != EMK_OK) {
                entry->valid = 0;
                break;
            }
            entry->seq = seq;
            entry->len = (uint16_t)n;
            entry->valid = 1;
            io[batch].base = entry->data;
            io[batch].len = n;
            dg[batch].io = &io[batch];
            dg[batch].nio = 1;
            batch++;
            if (batch == 16) {
                emk_sendm_nb(fd, dg, batch, &p->peer);
                batch = 0;
            }
        }
        if (batch) emk_sendm_nb(fd, dg, batch, &p->peer);
        return;
    }
    emk_rtp_pack_annexb(frame->codec, frame->data, frame->size, &p->seq, ts, p->ssrc, p->pt, EMK_RTP_MTU,
                        send_rtp, p);
}

static void on_detach(emk_sink *s) {
    emk_peer *p = EMK_CONTAINER(s, emk_peer, sink);
    p->sink_on = 0;
    p->neg_on = 0;
    if (s->stream) emk_stream_del_sink(s->stream, s);
    p->stream = NULL;
    peer_close(p);
}

static void arm_media(emk_peer *p) {
    if (p->ready || !emk_dtls_done(p->dtls)) return;
    emk_dtls_keys keys;
    if (emk_dtls_copy_keys(p->dtls, &keys) != EMK_OK) return;
    if (p->dtls_server) {
        emk_srtp_init(&p->tx, keys.server_key, keys.server_salt, 0);
        emk_srtp_init(&p->rx, keys.client_key, keys.client_salt, 1);
    } else {
        emk_srtp_init(&p->tx, keys.client_key, keys.client_salt, 0);
        emk_srtp_init(&p->rx, keys.server_key, keys.server_salt, 1);
    }
    p->ready = 1;
    p->seq = (uint16_t)emk_rand_u32();
    emk_stream *st = peer_stream(p);
    if (!p->sink_on && st) {
        p->sink.on_frame = on_frame;
        p->sink.on_detach = on_detach;
        p->sink.is_viewer = 1;
        p->sink_on = 1;
        emk_stream_add_sink(st, &p->sink);
        if (p->neg_on) {
            p->neg_on = 0;
            emk_stream_note_negotiating(st, -1);
        }
    }
    emk_log(p->srv, EMK_LOG_INFO, "WebRTC DTLS ready on %s", st ? st->name : "?");
}

static int same_endpoint(const struct sockaddr_in *a, const struct sockaddr_in *b) {
    return a->sin_addr.s_addr == b->sin_addr.s_addr &&
           a->sin_port == b->sin_port;
}

static void on_peer_packet(emk_peer *p, uint8_t *buf, size_t n) {
    emk_server *srv = p->srv;
    p->last_ms = emk_now_ms();
    if (buf[0] >= 20 && buf[0] <= 63) {
        int before = emk_dtls_handshake_error(p->dtls);
        int drc = emk_dtls_input(p->dtls, buf, n);
        if (drc == EMK_ERR_IO) {
            emk_log(srv, EMK_LOG_INFO, "WebRTC peer closed");
            peer_close(p);
            return;
        }
        int err = emk_dtls_handshake_error(p->dtls);
        if (err && err != before) {
            char msg[160];
            mbedtls_strerror(err, msg, sizeof msg);
            emk_log(srv, EMK_LOG_WARN, "DTLS handshake failed: %s", msg);
        }
        if (!p->used) return;
        flush_dtls(p);
        arm_media(p);
        return;
    }
    if ((buf[0] & 0xc0) == 0x80 && n > 2 && buf[1] >= 192 && buf[1] <= 223) {
        size_t len = n;
        if (p->ready && emk_srtcp_unprotect(&p->rx, buf, &len) == EMK_OK) {
            size_t o = 0;
            emk_stream *st = peer_stream(p);
            while (o + 4 <= len) {
                int pt = buf[o + 1];
                int fmt = buf[o] & 0x1f;
                size_t bytes = ((size_t)((buf[o + 2] << 8) | buf[o + 3]) + 1u) * 4u;
                if (bytes < 4 || o + bytes > len) break;
                if (pt == 205 && fmt == 1)
                    emk_rtcp_nack_foreach(buf + o, bytes, resend_nack_seq, p);
                else if (pt == 206 && (fmt == 1 || fmt == 4) && st)
                    emk_stream_request_idr(st);
                o += bytes;
            }
        }
    }
}

static void on_udp(emk_server *srv, int slot) {
    emk_webrtc *w = (emk_webrtc *)srv->polls[slot].user;
    uint8_t buf[4096];
    struct sockaddr_in from;
    if (!w) return;
    for (;;) {
        int n = emk_recvfrom_nb(w->fd, buf, sizeof buf, &from);
        if (n <= 0) break;
        if (emk_stun_is(buf, (size_t)n)) {
            for (int i = 0; i < w->npeers; i++) {
                emk_peer *p = &w->peers[i];
                uint8_t txid[12], resp[128];
                int use = 0;
                if (!p->used ||
                    emk_stun_binding_request(buf, (size_t)n, p->ufrag,
                                             p->pwd, txid, &use) != EMK_OK)
                    continue;
                int rn = emk_stun_binding_response(resp, sizeof resp, txid,
                                                   from.sin_addr.s_addr,
                                                   emk_ntohs(from.sin_port),
                                                   p->pwd);
                p->peer = from;
                p->have_peer = 1;
                p->last_ms = emk_now_ms();
                if (rn > 0) emk_sendto_nb(w->fd, resp, (size_t)rn, &from);
                break;
            }
            continue;
        }
        for (int i = 0; i < w->npeers; i++) {
            emk_peer *p = &w->peers[i];
            if (p->used && p->have_peer && same_endpoint(&from, &p->peer)) {
                on_peer_packet(p, buf, (size_t)n);
                break;
            }
        }
    }
}

static void webrtc_tick(emk_server *srv, void *user) {
    emk_webrtc *w = (emk_webrtc *)user;
    EMK_UNUSED(srv);
    int64_t now = emk_now_ms();
    for (int i = 0; i < w->npeers; i++) {
        emk_peer *p = &w->peers[i];
        if (!p->used) continue;
        if (p->dtls && !p->ready) {
            emk_dtls_drive(p->dtls);
            flush_dtls(p);
            arm_media(p);
        }
        if (now - p->last_ms > (p->have_peer ? 15000 : 10000)) {
            emk_log(w->srv, EMK_LOG_INFO, "WebRTC peer timeout");
            peer_close(p);
        }
    }
}

int emk_webrtc_init(emk_server *srv) {
    int n = srv->cfg.max_webrtc_peers > 0 ? srv->cfg.max_webrtc_peers : 2;
    emk_webrtc *w = (emk_webrtc *)emk_calloc(1, sizeof *w);
    emk_peer *peers = (emk_peer *)emk_calloc((size_t)n, sizeof(emk_peer));
    if (!w || !peers) {
        emk_free(w);
        emk_free(peers);
        return EMK_ERR_NOMEM;
    }
    w->srv = srv;
    w->peers = peers;
    w->npeers = n;
    w->fd = EMK_FD_INVALID;
    w->slot = -1;
    w->port = emk_alloc_udp_port(srv, &w->fd);
    if (!w->port) {
        emk_free(peers);
        emk_free(w);
        return EMK_ERR_IO;
    }
    w->slot = emk_poll_add(srv, w->fd, 1, on_udp, w);
    if (w->slot < 0) {
        emk_fd_close(w->fd);
        emk_free(peers);
        emk_free(w);
        return EMK_ERR_FULL;
    }
    w->timer = emk_timer_add(srv, emk_now_ms() + 100, 100, webrtc_tick, w);
    if (w->timer < 0) {
        emk_poll_del(srv, w->slot);
        emk_fd_close(w->fd);
        emk_free(peers);
        emk_free(w);
        return EMK_ERR_FULL;
    }
    srv->webrtc = w;
    emk_log(srv, EMK_LOG_INFO, "WebRTC UDP shared port %u", (unsigned)w->port);
    return EMK_OK;
}

void emk_webrtc_free(emk_server *srv) {
    emk_webrtc *w = (emk_webrtc *)srv->webrtc;
    if (!w) return;
    emk_timer_del(srv, w->timer);
    for (int i = 0; i < w->npeers; i++)
        if (w->peers[i].used) peer_close(&w->peers[i]);
    if (w->slot >= 0) emk_poll_del(srv, w->slot);
    emk_fd_close(w->fd);
    emk_free(w->peers);
    emk_free(w);
    srv->webrtc = NULL;
}

int emk_webrtc_answer_for_ip(emk_server *srv, const char *stream_name,
                             const char *offer, const char *candidate_ip,
                             char *answer, size_t cap) {
    if (!srv || !offer || !answer) return EMK_ERR_PARAM;
    emk_webrtc *w = (emk_webrtc *)srv->webrtc;
    if (!w) return EMK_ERR_STATE;
    emk_stream *st = NULL;
    int rrc = emk_stream_request(srv, stream_name, EMK_PROTO_WEBRTC, &st);
    if (rrc != EMK_OK) return (rrc == EMK_ERR_STATE) ? EMK_ERR_PARAM : rrc;
    emk_peer *p = NULL;
    for (int i = 0; i < w->npeers; i++) {
        if (!w->peers[i].used) {
            p = &w->peers[i];
            break;
        }
    }
    if (!p) return EMK_ERR_FULL;
    memset(p, 0, sizeof *p);
    p->used = 1;
    p->srv = srv;
    p->stream = st;
    p->stream_gen = st->gen;
    p->pt = 96;
    p->ssrc = emk_rand_u32();
    emk_rand_token(p->ufrag, 8);
    emk_rand_token(p->pwd, 24);
    char rufrag[160], rpwd[160], prof[8];
    emk_sdp_local local;
    memset(&local, 0, sizeof local);
    local.ip = (candidate_ip && candidate_ip[0]) ? candidate_ip : srv->public_ip;
    {
        uint32_t addr;
        if (emk_ipv4_pton(local.ip, &addr) != 0) {
            peer_close(p);
            return EMK_ERR_PARAM;
        }
    }
    local.ufrag = p->ufrag;
    local.pwd = p->pwd;
    local.ssrc = p->ssrc;
    local.stream = st->name;
    local.codec = st->codec == EMK_CODEC_NONE ? EMK_CODEC_H264 : st->codec;
    if (st->codec == EMK_CODEC_H265) {
        int pid = 1, tier = 0, lid = 93;
        if (st->sps.len && emk_hevc_parse_ptl(st->sps.data, st->sps.len, &pid, &tier, &lid) == 0) {
            local.h265_profile_id = pid;
            local.h265_tier_flag = tier;
            local.h265_level_id = lid;
        } else if (st->vps.len && emk_hevc_parse_ptl(st->vps.data, st->vps.len, &pid, &tier, &lid) == 0) {
            local.h265_profile_id = pid;
            local.h265_tier_flag = tier;
            local.h265_level_id = lid;
        }
    } else if (st->sps.len >= 4) {
        snprintf(prof, sizeof prof, "%02x%02x%02x", st->sps.data[1], st->sps.data[2], st->sps.data[3]);
        local.profile_level_id = prof;
    }
    int dtls_server = 1;
    /* 先探一次 offer，确定 DTLS 角色，再造证书。指纹要写进 answer。 */
    local.port = 9;
    local.fingerprint = "00";
    local.setup = "passive";
    if (emk_sdp_answer(offer, &local, answer, cap, rufrag, sizeof rufrag, rpwd, sizeof rpwd, &dtls_server) != EMK_OK) {
        memset(p, 0, sizeof *p);
        return EMK_ERR_PROTO;
    }
    p->dtls_server = dtls_server;
    p->dtls = emk_dtls_create(dtls_server);
    if (!p->dtls) {
        peer_close(p);
        return EMK_ERR_DISABLED;
    }
    char fp[100];
    if (emk_dtls_fingerprint(p->dtls, fp, sizeof fp) != EMK_OK) {
        peer_close(p);
        return EMK_ERR_PROTO;
    }
    local.port = w->port;
    local.fingerprint = fp;
    local.setup = dtls_server ? "passive" : "active";
    if (emk_sdp_answer(offer, &local, answer, cap, rufrag, sizeof rufrag, rpwd, sizeof rpwd, &dtls_server) != EMK_OK) {
        peer_close(p);
        return EMK_ERR_PROTO;
    }
    if (local.payload_type >= 0 && local.payload_type <= 127) p->pt = (uint8_t)local.payload_type;
    p->last_ms = emk_now_ms();
    p->neg_on = 1;
    emk_stream_note_negotiating(st, 1);
    emk_log(srv, EMK_LOG_INFO, "WebRTC answer %s shared port %u",
            st->name, (unsigned)w->port);
    return EMK_OK;
}

int emk_webrtc_answer(emk_server *srv, const char *stream_name, const char *offer,
                      char *answer, size_t cap) {
    return emk_webrtc_answer_for_ip(srv, stream_name, offer, NULL, answer, cap);
}

#endif
