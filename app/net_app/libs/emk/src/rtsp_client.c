#include "internal.h"

#if !EMK_WITH_RTSP

int emk_pull_init(emk_server *srv) {
    EMK_UNUSED(srv);
    return EMK_OK;
}
void emk_pull_free(emk_server *srv) { EMK_UNUSED(srv); }
int emk_pull_start(emk_server *srv, const char *url, emk_stream *stream) {
    EMK_UNUSED(srv);
    EMK_UNUSED(url);
    EMK_UNUSED(stream);
    return EMK_ERR_DISABLED;
}
int emk_pull_state_of(emk_server *srv, const char *name) {
    EMK_UNUSED(srv);
    EMK_UNUSED(name);
    return -1;
}
int emk_pull_rtsp(emk_server *srv, const char *url, const char *stream_name) {
    EMK_UNUSED(srv);
    EMK_UNUSED(url);
    EMK_UNUSED(stream_name);
    return EMK_ERR_DISABLED;
}
int emk_pull_stop(emk_server *srv, const char *stream_name) {
    EMK_UNUSED(srv);
    EMK_UNUSED(stream_name);
    return EMK_ERR_DISABLED;
}
int emk_pull_state(emk_server *srv, const char *stream_name) {
    EMK_UNUSED(srv);
    EMK_UNUSED(stream_name);
    return -1;
}

#else

enum {
    PULL_CONNECT = 1,
    PULL_RUN = 2,
    PULL_STREAM = 3,
    PULL_RETRY = 4
};

typedef struct emk_pull {
    int used;
    emk_server *srv;
    emk_stream *stream;
    char user[64];
    char pass[64];
    char host[128];
    char path[256];
    char url_full[384];
    uint16_t port;
    int phase;
    emk_fd fd;
    int slot;
    emk_fd rtp_fd;
    emk_fd rtcp_fd;
    int rtp_slot;
    int rtcp_slot;
    uint16_t client_rtp;
    uint16_t client_rtcp;
    int tcp;
    int channel;
    int udp_fallback;
    uint8_t pt;
    emk_codec codec;
    char control[384];
    char session[80];
    char base[384];
    int cseq;
    char auth[512];
    int auth_tried;
    char realm[128];
    char nonce[128];
    char qop[64];
    char wait_method[16];
    char wait_uri[384];
    char wait_extra[160];
    emk_depay depay;
    uint8_t *pkt;
    size_t pkt_cap;
    size_t pkt_len;
    size_t pkt_need;
    int rd;
    uint8_t ihdr[4];
    int ihdr_n;
    char *resp;
    size_t resp_len;
    size_t resp_cap;
    int resp_hdr;
    size_t resp_need;
    int timer;
    int ka_ticks;
    int64_t last_rx;
    uint32_t ts0;
    int64_t pts0;
    int have_ts;
} emk_pull;

static int hdr_get(const char *hdr, size_t hdr_len, const char *key, char *out, size_t cap) {
    size_t klen = strlen(key);
    size_t i = 0;
    while (i < hdr_len) {
        size_t line = i;
        while (i < hdr_len && hdr[i] != '\n') i++;
        size_t end = i;
        if (end > line && hdr[end - 1] == '\r') end--;
        if (end > line + klen && hdr[line + klen] == ':') {
            int match = 1;
            for (size_t k = 0; k < klen; k++) {
                unsigned char a = (unsigned char)hdr[line + k];
                unsigned char b = (unsigned char)key[k];
                if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
                if (a != b) {
                    match = 0;
                    break;
                }
            }
            if (match) {
                size_t vs = line + klen + 1;
                while (vs < end && (hdr[vs] == ' ' || hdr[vs] == '\t')) vs++;
                size_t vn = end - vs;
                if (vn >= cap) vn = cap - 1;
                memcpy(out, hdr + vs, vn);
                out[vn] = 0;
                return 0;
            }
        }
        if (i < hdr_len && hdr[i] == '\n') i++;
    }
    return -1;
}

static int parse_url(emk_pull *p, const char *url) {
    if (!url || strncmp(url, "rtsp://", 7) != 0) return -1;
    const char *s = url + 7;
    const char *slash = strchr(s, '/');
    const char *at = NULL;
    const char *limit = slash ? slash : s + strlen(s);
    for (const char *q = s; q < limit; q++)
        if (*q == '@') at = q;
    const char *host = s;
    if (at) {
        const char *colon = NULL;
        for (const char *q = s; q < at; q++)
            if (*q == ':') {
                colon = q;
                break;
            }
        if (colon) {
            size_t n = (size_t)(colon - s);
            if (n >= sizeof p->user) return -1;
            memcpy(p->user, s, n);
            p->user[n] = 0;
            n = (size_t)(at - colon - 1);
            if (n >= sizeof p->pass) return -1;
            memcpy(p->pass, colon + 1, n);
            p->pass[n] = 0;
        } else {
            size_t n = (size_t)(at - s);
            if (n >= sizeof p->user) return -1;
            memcpy(p->user, s, n);
            p->user[n] = 0;
        }
        host = at + 1;
    }
    const char *hend = slash ? slash : host + strlen(host);
    const char *colon = NULL;
    for (const char *q = host; q < hend; q++)
        if (*q == ':') colon = q;
    if (colon) {
        size_t n = (size_t)(colon - host);
        if (n >= sizeof p->host) return -1;
        memcpy(p->host, host, n);
        p->host[n] = 0;
        p->port = (uint16_t)atoi(colon + 1);
        if (!p->port) return -1;
    } else {
        size_t n = (size_t)(hend - host);
        if (n == 0 || n >= sizeof p->host) return -1;
        memcpy(p->host, host, n);
        p->host[n] = 0;
        p->port = 554;
    }
    if (slash) emk_strlcpy(p->path, slash, sizeof p->path);
    else emk_strlcpy(p->path, "/", sizeof p->path);
    snprintf(p->url_full, sizeof p->url_full, "rtsp://%s:%u%s", p->host, (unsigned)p->port, p->path);
    return 0;
}

static void pull_close_sockets(emk_pull *p) {
    if (p->slot >= 0) emk_poll_del(p->srv, p->slot);
    if (p->rtp_slot >= 0) emk_poll_del(p->srv, p->rtp_slot);
    if (p->rtcp_slot >= 0) emk_poll_del(p->srv, p->rtcp_slot);
    emk_fd_close(p->fd);
    emk_fd_close(p->rtp_fd);
    emk_fd_close(p->rtcp_fd);
    p->fd = p->rtp_fd = p->rtcp_fd = EMK_FD_INVALID;
    p->slot = p->rtp_slot = p->rtcp_slot = -1;
}

static void pull_connect(emk_pull *p);
static void pull_udp(emk_server *srv, int slot);
static void pull_timer_retry(emk_server *srv, void *user);

static void pull_fail(emk_pull *p, const char *why) {
    emk_log(p->srv, EMK_LOG_WARN, "RTSP pull %s: %s", p->stream ? p->stream->name : "?", why);
    pull_close_sockets(p);
    emk_depay_reset(&p->depay);
    p->rd = 0;
    p->resp_len = 0;
    p->resp_hdr = 0;
    p->have_ts = 0;
    p->phase = PULL_RETRY;
    emk_timer_del(p->srv, p->timer);
    p->timer = emk_timer_add(p->srv, emk_now_ms() + 3000, 0, pull_timer_retry, p);
}

static void on_au(const uint8_t *au, size_t len, uint32_t ts, void *user) {
    emk_pull *p = (emk_pull *)user;
    if (!p->stream || !p->stream->used) return;
    if (!p->have_ts) {
        p->have_ts = 1;
        p->ts0 = ts;
        p->pts0 = emk_now_ms();
    }
    int32_t delta = (int32_t)(ts - p->ts0);
    emk_frame f;
    f.codec = p->codec ? p->codec : EMK_CODEC_H264;
    f.keyframe = 0;
    f.pts_ms = p->pts0 + (int64_t)delta / 90;
    f.data = au;
    f.size = len;
    emk_stream_push(p->stream, &f);
}

static void pull_keepalive(emk_server *srv, void *user);

static int pull_send(emk_pull *p, const char *method, const char *uri, const char *extra) {
    emk_strlcpy(p->wait_method, method, sizeof p->wait_method);
    emk_strlcpy(p->wait_uri, uri, sizeof p->wait_uri);
    emk_strlcpy(p->wait_extra, extra ? extra : "", sizeof p->wait_extra);
    p->auth[0] = 0;
    if (p->user[0] && p->nonce[0]) {
        char response[33], cnonce[17];
        const char *qop = NULL;
        if (strstr(p->qop, "auth") && !strstr(p->qop, "auth-int")) qop = "auth";
        emk_rand_token(cnonce, 8);
        if (emk_digest_response(p->user, p->realm, p->pass, method, uri, p->nonce,
                                qop, qop ? "00000001" : NULL, qop ? cnonce : NULL, response) != EMK_OK)
            return -1;
        if (qop) {
            snprintf(p->auth, sizeof p->auth,
                     "Authorization: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", "
                     "response=\"%s\", qop=auth, nc=00000001, cnonce=\"%s\"\r\n",
                     p->user, p->realm, p->nonce, uri, response, cnonce);
        } else {
            snprintf(p->auth, sizeof p->auth,
                     "Authorization: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", response=\"%s\"\r\n",
                     p->user, p->realm, p->nonce, uri, response);
        }
    }
    char buf[1200];
    int n = snprintf(buf, sizeof buf,
                     "%s %s RTSP/1.0\r\n"
                     "CSeq: %d\r\n"
                     "User-Agent: emk/%s\r\n"
                     "%s%s"
                     "\r\n",
                     method, uri, ++p->cseq, EMK_VERSION, p->auth, extra ? extra : "");
    if (n < 0 || (size_t)n >= sizeof buf) return -1;
    int sent = emk_send_nb(p->fd, (const uint8_t *)buf, (size_t)n);
    if (sent != n) return -1;
    return 0;
}

static int control_uri(emk_pull *p, char *out, size_t cap) {
    if (p->control[0] == 0 || strcmp(p->control, "*") == 0) {
        emk_strlcpy(out, p->url_full, cap);
        return 0;
    }
    if (strncmp(p->control, "rtsp://", 7) == 0) {
        emk_strlcpy(out, p->control, cap);
        return 0;
    }
    if (p->control[0] == '/') {
        snprintf(out, cap, "rtsp://%s:%u%s", p->host, (unsigned)p->port, p->control);
        return 0;
    }
    const char *base = p->base[0] ? p->base : p->url_full;
    size_t bl = strlen(base);
    int slash = bl && base[bl - 1] == '/';
    snprintf(out, cap, "%s%s%s", base, slash ? "" : "/", p->control);
    return 0;
}

static int parse_sdp(emk_pull *p, const char *sdp, size_t len) {
    char *buf = (char *)emk_malloc(len + 1);
    if (!buf) return -1;
    memcpy(buf, sdp, len);
    buf[len] = 0;
    int in_video = 0, got = 0;
    char session_ctl[256];
    session_ctl[0] = 0;
    p->control[0] = 0;
    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) {
            if (nl > line && nl[-1] == '\r') nl[-1] = 0;
            *nl = 0;
        }
        if (strncmp(line, "m=", 2) == 0) {
            if (got) break;
            in_video = strncmp(line, "m=video", 7) == 0;
        } else if (!in_video && strncmp(line, "a=control:", 10) == 0) {
            emk_strlcpy(session_ctl, emk_trim(line + 10), sizeof session_ctl);
        } else if (in_video && strncmp(line, "a=rtpmap:", 9) == 0) {
            int pt = 0;
            char enc[32];
            enc[0] = 0;
            if (sscanf(line + 9, "%d %31[^/\r\n]", &pt, enc) >= 2 && !got) {
                if (emk_strcasecmp(enc, "H264") == 0 || emk_strcasecmp(enc, "H265") == 0) {
                    p->pt = (uint8_t)pt;
                    p->codec = emk_strcasecmp(enc, "H265") == 0 ? EMK_CODEC_H265 : EMK_CODEC_H264;
                    got = 1;
                }
            }
        } else if (in_video && strncmp(line, "a=control:", 10) == 0) {
            emk_strlcpy(p->control, emk_trim(line + 10), sizeof p->control);
        }
        if (!nl) break;
        line = nl + 1;
    }
    emk_free(buf);
    if (!got) return -1;
    if (!p->control[0]) emk_strlcpy(p->control, session_ctl[0] ? session_ctl : "*", sizeof p->control);
    return 0;
}

static int pull_setup(emk_pull *p) {
    char uri[384];
    char extra[160];
    control_uri(p, uri, sizeof uri);
    if (!p->udp_fallback) {
        p->tcp = 1;
        p->channel = 0;
        snprintf(extra, sizeof extra, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n");
    } else {
        p->tcp = 0;
        if (p->rtp_fd == EMK_FD_INVALID) {
            p->client_rtp = emk_alloc_udp_port(p->srv, &p->rtp_fd);
            p->client_rtcp = emk_alloc_udp_port(p->srv, &p->rtcp_fd);
            if (!p->client_rtp || !p->client_rtcp) return -1;
            p->rtp_slot = emk_poll_add(p->srv, p->rtp_fd, 1, pull_udp, p);
            p->rtcp_slot = emk_poll_add(p->srv, p->rtcp_fd, 1, pull_udp, p);
        }
        snprintf(extra, sizeof extra, "Transport: RTP/AVP;unicast;client_port=%u-%u\r\n",
                 (unsigned)p->client_rtp, (unsigned)p->client_rtcp);
    }
    return pull_send(p, "SETUP", uri, extra);
}

static void pull_on_response(emk_pull *p) {
    if (p->resp_len < 12 || strncmp(p->resp, "RTSP/", 5) != 0) {
        pull_fail(p, "bad response");
        return;
    }
    int status = 0;
    sscanf(p->resp, "RTSP/%*s %d", &status);
    char *split = strstr(p->resp, "\r\n\r\n");
    size_t hlen = split ? (size_t)(split - p->resp) : p->resp_len;
    const char *body = split ? split + 4 : p->resp + p->resp_len;
    size_t blen = split ? p->resp_len - (hlen + 4) : 0;
    if (status == 401) {
        char www[512];
        if (p->auth_tried || hdr_get(p->resp, hlen, "WWW-Authenticate", www, sizeof www) != 0) {
            pull_fail(p, "auth failed");
            return;
        }
        emk_param_get(www, "realm", p->realm, sizeof p->realm);
        emk_param_get(www, "nonce", p->nonce, sizeof p->nonce);
        emk_param_get(www, "qop", p->qop, sizeof p->qop);
        p->auth_tried = 1;
        if (pull_send(p, p->wait_method, p->wait_uri, p->wait_extra[0] ? p->wait_extra : NULL) != 0)
            pull_fail(p, "auth resend failed");
        return;
    }
    p->auth_tried = 0;
    if (status == 461 && strcmp(p->wait_method, "SETUP") == 0 && !p->udp_fallback) {
        p->udp_fallback = 1;
        if (pull_setup(p) != 0) pull_fail(p, "udp setup failed");
        return;
    }
    if (status < 200 || status >= 300) {
        pull_fail(p, "status");
        return;
    }
    char sess[80];
    if (hdr_get(p->resp, hlen, "Session", sess, sizeof sess) == 0) {
        char *semi = strchr(sess, ';');
        if (semi) *semi = 0;
        emk_strlcpy(p->session, emk_trim(sess), sizeof p->session);
    }
    if (strcmp(p->wait_method, "OPTIONS") == 0) {
        if (pull_send(p, "DESCRIBE", p->url_full, "Accept: application/sdp\r\n") != 0)
            pull_fail(p, "describe send");
        return;
    }
    if (strcmp(p->wait_method, "DESCRIBE") == 0) {
        char base[384];
        if (hdr_get(p->resp, hlen, "Content-Base", base, sizeof base) == 0)
            emk_strlcpy(p->base, base, sizeof p->base);
        else
            p->base[0] = 0;
        if (parse_sdp(p, body, blen) != 0) {
            pull_fail(p, "no h264/h265 in sdp");
            return;
        }
        if (!p->depay.buf) {
            if (emk_depay_init(&p->depay, p->codec, p->srv->cfg.frame_bytes) != EMK_OK) {
                pull_fail(p, "depay");
                return;
            }
        } else {
            p->depay.codec = p->codec;
        }
        if (pull_setup(p) != 0) pull_fail(p, "setup send");
        return;
    }
    if (strcmp(p->wait_method, "SETUP") == 0) {
        char transport[300];
        if (hdr_get(p->resp, hlen, "Transport", transport, sizeof transport) != 0) {
            pull_fail(p, "no transport");
            return;
        }
        if (strstr(transport, "TCP") || strstr(transport, "tcp")) {
            char inter[32];
            p->tcp = 1;
            if (emk_param_get(transport, "interleaved", inter, sizeof inter) == 0)
                p->channel = atoi(inter);
        } else {
            p->tcp = 0;
        }
        char extra[120];
        snprintf(extra, sizeof extra, "Session: %s\r\nRange: npt=0.000-\r\n", p->session);
        if (pull_send(p, "PLAY", p->url_full, extra) != 0) pull_fail(p, "play send");
        return;
    }
    if (strcmp(p->wait_method, "PLAY") == 0) {
        p->phase = PULL_STREAM;
        p->last_rx = emk_now_ms();
        p->ka_ticks = 0;
        emk_timer_del(p->srv, p->timer);
        p->timer = emk_timer_add(p->srv, emk_now_ms() + 5000, 5000, pull_keepalive, p);
        emk_log(p->srv, EMK_LOG_INFO, "RTSP playing %s -> %s (%s)", p->url_full, p->stream->name,
                p->tcp ? "tcp" : "udp");
        return;
    }
}

static void pull_feed(emk_pull *p, const uint8_t *data, size_t len) {
    size_t i = 0;
    while (i < len && p->phase != PULL_RETRY) {
        if (p->rd == 0) {
            if (data[i] == '\r' || data[i] == '\n') {
                i++;
                continue;
            }
            if (data[i] == '$') {
                p->rd = 1;
                p->ihdr[0] = '$';
                p->ihdr_n = 1;
                i++;
                continue;
            }
            p->rd = 3;
            p->resp_len = 0;
            p->resp_hdr = 0;
            p->resp_need = 0;
            continue;
        }
        if (p->rd == 1) {
            while (i < len && p->ihdr_n < 4) p->ihdr[p->ihdr_n++] = data[i++];
            if (p->ihdr_n < 4) return;
            p->pkt_need = ((size_t)p->ihdr[2] << 8) | p->ihdr[3];
            p->pkt_len = 0;
            if (p->pkt_need > p->pkt_cap) {
                pull_fail(p, "rtp packet too large");
                return;
            }
            p->rd = 2;
            continue;
        }
        if (p->rd == 2) {
            size_t n = p->pkt_need - p->pkt_len;
            if (n > len - i) n = len - i;
            memcpy(p->pkt + p->pkt_len, data + i, n);
            p->pkt_len += n;
            i += n;
            if (p->pkt_len < p->pkt_need) return;
            int ch = p->ihdr[1];
            p->last_rx = emk_now_ms();
            if (p->tcp && ch == p->channel && p->phase == PULL_STREAM)
                emk_depay_packet(&p->depay, p->pkt, p->pkt_len, on_au, p);
            p->rd = 0;
            continue;
        }
        if (p->resp_len + 1 >= p->resp_cap) {
            pull_fail(p, "response too large");
            return;
        }
        p->resp[p->resp_len++] = (char)data[i++];
        if (!p->resp_hdr && p->resp_len >= 4 &&
            memcmp(p->resp + p->resp_len - 4, "\r\n\r\n", 4) == 0) {
            p->resp_hdr = 1;
            char cl[32];
            size_t body = 0;
            if (hdr_get(p->resp, p->resp_len, "Content-Length", cl, sizeof cl) == 0)
                body = (size_t)atoi(cl);
            p->resp_need = p->resp_len + body;
        }
        if (p->resp_hdr && p->resp_len >= p->resp_need) {
            p->resp[p->resp_len] = 0;
            pull_on_response(p);
            p->resp_len = 0;
            p->resp_hdr = 0;
            p->rd = 0;
        }
    }
}

static void pull_udp(emk_server *srv, int slot) {
    emk_pull *p = (emk_pull *)srv->polls[slot].user;
    if (!p || p->phase == PULL_RETRY) return;
    emk_fd fd = srv->polls[slot].fd;
    struct sockaddr_in from;
    for (;;) {
        int n = emk_recvfrom_nb(fd, p->pkt, p->pkt_cap, &from);
        if (n <= 0) break;
        p->last_rx = emk_now_ms();
        if (fd == p->rtp_fd && p->phase == PULL_STREAM)
            emk_depay_packet(&p->depay, p->pkt, (size_t)n, on_au, p);
    }
}

static void pull_io(emk_server *srv, int slot) {
    emk_pull *p = (emk_pull *)srv->polls[slot].user;
    if (!p || !p->used || p->phase == PULL_RETRY) return;
    if (p->phase == PULL_CONNECT) {
        if (emk_socket_error(p->fd) != 0) {
            pull_fail(p, "connect");
            return;
        }
        p->phase = PULL_RUN;
        emk_poll_set(srv, p->slot, 1);
        if (pull_send(p, "OPTIONS", p->url_full, NULL) != 0) {
            pull_fail(p, "options send");
            return;
        }
    }
    uint8_t tmp[2048];
    for (;;) {
        int n = emk_recv_nb(p->fd, tmp, sizeof tmp);
        if (n == 0) break;
        if (n < 0) {
            pull_fail(p, "recv");
            return;
        }
        pull_feed(p, tmp, (size_t)n);
        if (p->phase == PULL_RETRY) return;
    }
}

static void pull_keepalive(emk_server *srv, void *user) {
    emk_pull *p = (emk_pull *)user;
    EMK_UNUSED(srv);
    if (!p->used || p->phase != PULL_STREAM) return;
    if (emk_now_ms() - p->last_rx > 20000) {
        pull_fail(p, "media timeout");
        return;
    }
    if (++p->ka_ticks >= 5) {
        p->ka_ticks = 0;
        char extra[100];
        snprintf(extra, sizeof extra, "Session: %s\r\n", p->session);
        if (pull_send(p, "GET_PARAMETER", p->url_full, extra) != 0) pull_fail(p, "keepalive");
    }
}

static void pull_timer_retry(emk_server *srv, void *user) {
    emk_pull *p = (emk_pull *)user;
    EMK_UNUSED(srv);
    if (p->used && p->phase == PULL_RETRY) pull_connect(p);
}

static void pull_connect(emk_pull *p) {
    pull_close_sockets(p);
    p->udp_fallback = 0;
    p->tcp = 1;
    p->rd = 0;
    p->auth_tried = 0;
    p->have_ts = 0;
    int immediate = 0;
    p->fd = emk_tcp_connect_nb(p->host, p->port, &immediate);
    if (p->fd == EMK_FD_INVALID) {
        pull_fail(p, "resolve/connect");
        return;
    }
    p->phase = immediate ? PULL_RUN : PULL_CONNECT;
    p->slot = emk_poll_add(p->srv, p->fd, immediate ? 1 : 2, pull_io, p);
    if (p->slot < 0) {
        pull_fail(p, "poll");
        return;
    }
    p->last_rx = emk_now_ms();
    if (immediate && pull_send(p, "OPTIONS", p->url_full, NULL) != 0)
        pull_fail(p, "options send");
}

int emk_pull_init(emk_server *srv) {
    int n = srv->cfg.max_pulls > 0 ? srv->cfg.max_pulls : 2;
    emk_pull *arr = (emk_pull *)emk_calloc((size_t)n, sizeof(emk_pull));
    if (!arr) return EMK_ERR_NOMEM;
    srv->pulls = arr;
    srv->npulls = n;
    return EMK_OK;
}

void emk_pull_free(emk_server *srv) {
    emk_pull *arr = (emk_pull *)srv->pulls;
    if (!arr) return;
    for (int i = 0; i < srv->npulls; i++) {
        if (!arr[i].used) continue;
        emk_timer_del(srv, arr[i].timer);
        pull_close_sockets(&arr[i]);
        emk_depay_free(&arr[i].depay);
        emk_free(arr[i].pkt);
        emk_free(arr[i].resp);
    }
    emk_free(arr);
    srv->pulls = NULL;
}

int emk_pull_start(emk_server *srv, const char *url, emk_stream *stream) {
    if (!srv || !stream) return EMK_ERR_PARAM;
    emk_pull *arr = (emk_pull *)srv->pulls;
    if (!arr) return EMK_ERR_STATE;
    for (int i = 0; i < srv->npulls; i++) {
        if (arr[i].used && arr[i].stream == stream) return EMK_ERR_STATE;
    }
    emk_pull *p = NULL;
    for (int i = 0; i < srv->npulls; i++) {
        if (!arr[i].used) {
            p = &arr[i];
            break;
        }
    }
    if (!p) return EMK_ERR_FULL;
    memset(p, 0, sizeof *p);
    p->used = 1;
    p->srv = srv;
    p->stream = stream;
    p->fd = p->rtp_fd = p->rtcp_fd = EMK_FD_INVALID;
    p->slot = p->rtp_slot = p->rtcp_slot = p->timer = -1;
    p->pkt_cap = EMK_RTP_PKT_MAX;
    p->pkt = (uint8_t *)emk_malloc(p->pkt_cap);
    p->resp_cap = 16384;
    p->resp = (char *)emk_malloc(p->resp_cap);
    if (!p->pkt || !p->resp || parse_url(p, url) != 0) {
        emk_free(p->pkt);
        emk_free(p->resp);
        memset(p, 0, sizeof *p);
        return EMK_ERR_PARAM;
    }
    pull_connect(p);
    return EMK_OK;
}

int emk_pull_state_of(emk_server *srv, const char *name) {
    if (!srv || !name) return -1;
    emk_pull *arr = (emk_pull *)srv->pulls;
    if (!arr) return -1;
    for (int i = 0; i < srv->npulls; i++) {
        if (!arr[i].used || !arr[i].stream) continue;
        if (strcmp(arr[i].stream->name, name) != 0) continue;
        if (arr[i].phase == PULL_STREAM) return 3;
        if (arr[i].phase == PULL_RUN) return 2;
        return 1;
    }
    return -1;
}

static void pull_release(emk_pull *p) {
    if (!p || !p->used) return;
    emk_timer_del(p->srv, p->timer);
    pull_close_sockets(p);
    emk_depay_free(&p->depay);
    emk_free(p->pkt);
    emk_free(p->resp);
    memset(p, 0, sizeof *p);
    p->fd = p->rtp_fd = p->rtcp_fd = EMK_FD_INVALID;
    p->slot = p->rtp_slot = p->rtcp_slot = p->timer = -1;
}

int emk_pull_stop(emk_server *srv, const char *stream_name) {
    if (!srv || !stream_name) return EMK_ERR_PARAM;
    emk_pull *arr = (emk_pull *)srv->pulls;
    if (!arr) return EMK_OK;
    for (int i = 0; i < srv->npulls; i++) {
        if (!arr[i].used || !arr[i].stream) continue;
        if (strcmp(arr[i].stream->name, stream_name) != 0) continue;
        pull_release(&arr[i]);
        return EMK_OK;
    }
    return EMK_OK;
}

int emk_pull_rtsp(emk_server *srv, const char *url, const char *stream_name) {
    if (!srv || !url || !stream_name) return EMK_ERR_PARAM;
    emk_stream *st = emk_stream_find(srv, stream_name);
    if (!st) st = emk_stream_create(srv, stream_name);
    if (!st) return EMK_ERR_FULL;
    return emk_pull_start(srv, url, st);
}

int emk_pull_state(emk_server *srv, const char *stream_name) {
    return emk_pull_state_of(srv, stream_name);
}

#endif
