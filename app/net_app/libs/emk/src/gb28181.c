#include "internal.h"

#if !EMK_WITH_GB28181

int emk_gb_start(emk_server *srv, emk_stream *stream, const emk_gb28181_config *cfg) {
    EMK_UNUSED(srv);
    EMK_UNUSED(stream);
    EMK_UNUSED(cfg);
    return EMK_ERR_DISABLED;
}
void emk_gb_stop(emk_server *srv) { EMK_UNUSED(srv); }
int emk_gb_registered(const emk_server *srv) {
    EMK_UNUSED(srv);
    return -1;
}
int emk_gb28181_start(emk_server *srv, emk_stream *stream, const emk_gb28181_config *cfg) {
    return emk_gb_start(srv, stream, cfg);
}
void emk_gb28181_stop(emk_server *srv) { emk_gb_stop(srv); }
int emk_gb28181_registered(const emk_server *srv) { return emk_gb_registered(srv); }

#else

typedef struct emk_gb {
    emk_server *srv;
    emk_stream *stream;
    char stream_name[EMK_NAME];
    char server_ip[64];
    char server_id[32];
    char domain[32];
    char device_id[32];
    char channel_id[32];
    char password[64];
    char local_ip[64];
    char name[64];
    uint16_t server_port;
    uint16_t local_port;
    int expires;
    int keepalive;
    emk_fd sip;
    int sip_slot;
    emk_fd rtp;
    uint16_t rtp_port;
    struct sockaddr_in server;
    struct sockaddr_in rtp_peer;
    int calling;
    int registered;
    int sink_on;
    emk_sink sink;
    uint32_t ssrc;
    uint16_t seq;
    uint32_t ts0;
    int64_t pts0;
    int have_pts;
    int cseq;
    uint32_t sn;
    char call_id[48];
    char from_tag[24];
    char realm[128];
    char nonce[128];
    char qop[32];
    char opaque[128];
    uint32_t nc;
    char regpkt[1500];
    int reglen;
    int reg_left;
    int64_t next_reg;
    int64_t next_refresh;
    int64_t next_ka;
    char invite_ok[1800];
    int invite_ok_len;
    int invite_left;
    int64_t next_invite;
    int keep_reply;
    char invite_call[128];
    int timer;
    uint8_t *ps;
    size_t ps_cap;
} emk_gb;

typedef struct sip_msg {
    int response;
    int status;
    char method[16];
    char via[512];
    char from[300];
    char to[300];
    char call_id[128];
    char cseq[64];
    char body[2048];
    size_t body_len;
} sip_msg;

static int hdr_copy(const char *msg, const char *key, char *out, size_t cap) {
    size_t klen = strlen(key);
    const char *p = msg;
    size_t used = 0;
    int found = 0;
    if (cap) out[0] = 0;
    int first = 1;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t linelen = nl ? (size_t)(nl - p) : strlen(p);
        size_t end = linelen;
        if (end && p[end - 1] == '\r') end--;
        if (first) {
            first = 0;
        } else if (end == 0) {
            break;
        } else if (end > klen && p[klen] == ':') {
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
                const char *v = p + klen + 1;
                size_t vend = end - (klen + 1);
                while (vend && (*v == ' ' || *v == '\t')) {
                    v++;
                    vend--;
                }
                if (found && used + 2 < cap) {
                    out[used++] = '\n';
                }
                if (used + vend >= cap) vend = cap - used - 1;
                memcpy(out + used, v, vend);
                used += vend;
                out[used] = 0;
                found = 1;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return found ? 0 : -1;
}

static int sip_parse(char *buf, size_t len, sip_msg *m) {
    memset(m, 0, sizeof *m);
    if (len + 1 > 8192) return -1;
    buf[len] = 0;
    char *nl = strchr(buf, '\n');
    if (!nl) return -1;
    char first[256];
    size_t fl = (size_t)(nl - buf);
    if (fl >= sizeof first) fl = sizeof first - 1;
    memcpy(first, buf, fl);
    first[fl] = 0;
    if (fl && first[fl - 1] == '\r') first[fl - 1] = 0;
    if (strncmp(first, "SIP/2.0", 7) == 0) {
        m->response = 1;
        sscanf(first, "SIP/2.0 %d", &m->status);
    } else {
        sscanf(first, "%15s", m->method);
    }
    hdr_copy(buf, "via", m->via, sizeof m->via);
    hdr_copy(buf, "from", m->from, sizeof m->from);
    hdr_copy(buf, "to", m->to, sizeof m->to);
    hdr_copy(buf, "call-id", m->call_id, sizeof m->call_id);
    hdr_copy(buf, "cseq", m->cseq, sizeof m->cseq);
    char *body = strstr(buf, "\r\n\r\n");
    if (body) {
        body += 4;
        m->body_len = strlen(body);
        if (m->body_len >= sizeof m->body) m->body_len = sizeof m->body - 1;
        memcpy(m->body, body, m->body_len);
        m->body[m->body_len] = 0;
    }
    return 0;
}

static int xml_get(const char *xml, const char *tag, char *out, size_t cap) {
    char open[48];
    snprintf(open, sizeof open, "<%s>", tag);
    const char *s = strstr(xml, open);
    if (!s) return -1;
    s += strlen(open);
    const char *e = strchr(s, '<');
    if (!e) return -1;
    size_t n = (size_t)(e - s);
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
    return 0;
}

static int gb_send(emk_gb *g, const char *msg, int len) {
    int n = emk_sendto_nb(g->sip, (const uint8_t *)msg, (size_t)len, &g->server);
    return n == len ? 0 : -1;
}

static void put_vias(char *dst, size_t cap, size_t *n, const char *vias) {
    const char *p = vias;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        while (len && (p[len - 1] == '\r' || p[len - 1] == ' ')) len--;
        if (len && *n + len + 8 < cap) {
            int w = snprintf(dst + *n, cap - *n, "Via: %.*s\r\n", (int)len, p);
            if (w > 0) *n += (size_t)w;
        }
        if (!nl) break;
        p = nl + 1;
    }
}

static int gb_reply(emk_gb *g, const sip_msg *req, int code, const char *text,
                    const char *extra, const char *body) {
    char msg[1800];
    size_t n = 0;
    int w = snprintf(msg, sizeof msg, "SIP/2.0 %d %s\r\n", code, text);
    if (w < 0) return -1;
    n = (size_t)w;
    put_vias(msg, sizeof msg, &n, req->via);
    char to[320];
    emk_strlcpy(to, req->to, sizeof to);
    if (!strstr(to, "tag=")) {
        char tag[16];
        snprintf(tag, sizeof tag, "%08x", emk_rand_u32());
        size_t tl = strlen(to);
        if (tl && to[tl - 1] == '>') {
            snprintf(to + tl - 1, sizeof to - (tl - 1), ">;tag=%s", tag);
        } else {
            snprintf(to + tl, sizeof to - tl, ";tag=%s", tag);
        }
    }
    size_t blen = body ? strlen(body) : 0;
    w = snprintf(msg + n, sizeof msg - n,
                 "From: %s\r\n"
                 "To: %s\r\n"
                 "Call-ID: %s\r\n"
                 "CSeq: %s\r\n"
                 "Contact: <sip:%s@%s:%u>\r\n"
                 "User-Agent: emk/%s\r\n"
                 "%s"
                 "Content-Length: %u\r\n\r\n",
                 req->from, to, req->call_id, req->cseq,
                 g->device_id, g->local_ip, (unsigned)g->local_port,
                 EMK_VERSION, extra ? extra : "", (unsigned)blen);
    if (w < 0 || n + (size_t)w >= sizeof msg) return -1;
    n += (size_t)w;
    if (body) {
        if (n + blen >= sizeof msg) return -1;
        memcpy(msg + n, body, blen);
        n += blen;
    }
    if (g->keep_reply && n <= sizeof g->invite_ok) {
        memcpy(g->invite_ok, msg, n);
        g->invite_ok_len = (int)n;
        g->invite_left = 5;
        g->next_invite = emk_now_ms() + 500;
    }
    return gb_send(g, msg, (int)n) == 0 ? (int)n : -1;
}

static int qop_is_auth(const char *qop) {
    const char *p = qop ? qop : "";
    while ((p = strstr(p, "auth")) != NULL) {
        int boundary = (p == qop) || p[-1] == ',' || p[-1] == ' ' || p[-1] == '"';
        if (boundary && p[4] != '-') return 1;
        p += 4;
    }
    return 0;
}

static void gb_auth_header(emk_gb *g, const char *method, const char *uri, char *out, size_t cap) {
    out[0] = 0;
    if (!g->nonce[0]) return;
    char resp[33];
    char nc[9] = "";
    char cnonce[17] = "";
    const char *qop = NULL;
    if (qop_is_auth(g->qop)) {
        qop = "auth";
        g->nc++;
        snprintf(nc, sizeof nc, "%08x", g->nc);
        emk_rand_token(cnonce, 16);
    }
    if (emk_digest_response(g->device_id, g->realm, g->password, method, uri, g->nonce,
                            qop, nc, cnonce, resp) != EMK_OK)
        return;
    if (qop) {
        snprintf(out, cap,
                 "Authorization: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", "
                 "response=\"%s\", algorithm=MD5, qop=auth, nc=%s, cnonce=\"%s\"%s%s%s\r\n",
                 g->device_id, g->realm, g->nonce, uri, resp, nc, cnonce,
                 g->opaque[0] ? ", opaque=\"" : "",
                 g->opaque[0] ? g->opaque : "",
                 g->opaque[0] ? "\"" : "");
    } else {
        snprintf(out, cap,
                 "Authorization: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", "
                 "response=\"%s\", algorithm=MD5\r\n",
                 g->device_id, g->realm, g->nonce, uri, resp);
    }
}

static int gb_request(emk_gb *g, const char *method, const char *uri, const char *body, char *save, int savecap) {
    char auth[700];
    gb_auth_header(g, method, uri, auth, sizeof auth);
    char branch[24], tag[16], cid[24];
    snprintf(branch, sizeof branch, "z9hG4bK%08x", emk_rand_u32());
    if (!g->from_tag[0]) snprintf(g->from_tag, sizeof g->from_tag, "%08x", emk_rand_u32());
    snprintf(tag, sizeof tag, "%s", g->from_tag);
    if (!g->call_id[0]) snprintf(g->call_id, sizeof g->call_id, "%08x%08x", emk_rand_u32(), emk_rand_u32());
    snprintf(cid, sizeof cid, "%s", g->call_id);
    if (strcmp(method, "MESSAGE") == 0) {
        snprintf(cid, sizeof cid, "%08x%08x", emk_rand_u32(), emk_rand_u32());
        snprintf(tag, sizeof tag, "%08x", emk_rand_u32());
    }
    size_t blen = body ? strlen(body) : 0;
    char msg[1600];
    int n;
    if (strcmp(method, "REGISTER") == 0) {
        n = snprintf(msg, sizeof msg,
                     "REGISTER %s SIP/2.0\r\n"
                     "Via: SIP/2.0/UDP %s:%u;rport;branch=%s\r\n"
                     "From: <sip:%s@%s>;tag=%s\r\n"
                     "To: <sip:%s@%s>\r\n"
                     "Call-ID: %s\r\n"
                     "CSeq: %d REGISTER\r\n"
                     "Contact: <sip:%s@%s:%u>\r\n"
                     "Max-Forwards: 70\r\n"
                     "Expires: %d\r\n"
                     "User-Agent: emk/%s\r\n"
                     "%s"
                     "Content-Length: 0\r\n\r\n",
                     uri, g->local_ip, (unsigned)g->local_port, branch,
                     g->device_id, g->domain, g->from_tag,
                     g->device_id, g->domain,
                     g->call_id, ++g->cseq,
                     g->device_id, g->local_ip, (unsigned)g->local_port,
                     g->expires, EMK_VERSION, auth);
    } else {
        n = snprintf(msg, sizeof msg,
                     "%s %s SIP/2.0\r\n"
                     "Via: SIP/2.0/UDP %s:%u;rport;branch=%s\r\n"
                     "From: <sip:%s@%s>;tag=%s\r\n"
                     "To: <sip:%s@%s>\r\n"
                     "Call-ID: %s\r\n"
                     "CSeq: %d %s\r\n"
                     "Contact: <sip:%s@%s:%u>\r\n"
                     "Max-Forwards: 70\r\n"
                     "User-Agent: emk/%s\r\n"
                     "Content-Type: Application/MANSCDP+xml\r\n"
                     "%s"
                     "Content-Length: %u\r\n\r\n"
                     "%s",
                     method, uri,
                     g->local_ip, (unsigned)g->local_port, branch,
                     g->device_id, g->domain, tag,
                     g->server_id, g->domain,
                     cid, ++g->cseq, method,
                     g->device_id, g->local_ip, (unsigned)g->local_port,
                     EMK_VERSION, auth, (unsigned)blen, body ? body : "");
    }
    if (n < 0 || (size_t)n >= sizeof msg) return -1;
    if (save && n < savecap) {
        memcpy(save, msg, (size_t)n);
        save[n] = 0;
    }
    return gb_send(g, msg, n) == 0 ? n : -1;
}

static void gb_register(emk_gb *g) {
    char uri[128];
    snprintf(uri, sizeof uri, "sip:%s@%s", g->server_id, g->domain);
    int n = gb_request(g, "REGISTER", uri, NULL, g->regpkt, (int)sizeof g->regpkt);
    if (n > 0) {
        g->reglen = n;
        g->reg_left = 5;
        g->next_reg = emk_now_ms() + 500;
    }
}

static void gb_message(emk_gb *g, const char *xml) {
    char uri[128];
    snprintf(uri, sizeof uri, "sip:%s@%s", g->server_id, g->domain);
    gb_request(g, "MESSAGE", uri, xml, NULL, 0);
}

static void answer_catalog(emk_gb *g, const char *sn) {
    char xml[900];
    snprintf(xml, sizeof xml,
             "<?xml version=\"1.0\" encoding=\"GB2312\"?>\r\n"
             "<Response>\r\n"
             "<CmdType>Catalog</CmdType>\r\n"
             "<SN>%s</SN>\r\n"
             "<DeviceID>%s</DeviceID>\r\n"
             "<SumNum>1</SumNum>\r\n"
             "<DeviceList Num=\"1\">\r\n"
             "<Item>\r\n"
             "<DeviceID>%s</DeviceID>\r\n"
             "<Name>%s</Name>\r\n"
             "<Manufacturer>emk</Manufacturer>\r\n"
             "<Model>emk</Model>\r\n"
             "<Status>ON</Status>\r\n"
             "</Item>\r\n"
             "</DeviceList>\r\n"
             "</Response>\r\n",
             sn, g->device_id, g->channel_id, g->name);
    gb_message(g, xml);
}

static void answer_info(emk_gb *g, const char *cmd, const char *sn) {
    char xml[700];
    if (strcmp(cmd, "DeviceInfo") == 0) {
        snprintf(xml, sizeof xml,
                 "<?xml version=\"1.0\" encoding=\"GB2312\"?>\r\n"
                 "<Response><CmdType>DeviceInfo</CmdType><SN>%s</SN><DeviceID>%s</DeviceID>"
                 "<Result>OK</Result><DeviceName>%s</DeviceName><Manufacturer>emk</Manufacturer>"
                 "<Model>emk</Model><Firmware>%s</Firmware></Response>\r\n",
                 sn, g->device_id, g->name, EMK_VERSION);
    } else if (strcmp(cmd, "DeviceStatus") == 0) {
        snprintf(xml, sizeof xml,
                 "<?xml version=\"1.0\" encoding=\"GB2312\"?>\r\n"
                 "<Response><CmdType>DeviceStatus</CmdType><SN>%s</SN><DeviceID>%s</DeviceID>"
                 "<Result>OK</Result><Online>ONLINE</Online><Status>OK</Status></Response>\r\n",
                 sn, g->device_id);
    } else {
        return;
    }
    gb_message(g, xml);
}

static int sdp_invite(const char *sdp, char *ip, size_t iplen, uint16_t *port, uint32_t *ssrc, int *is_tcp) {
    *port = 0;
    *ssrc = 1;
    *is_tcp = 0;
    ip[0] = 0;
    const char *p = sdp;
    while (*p) {
        const char *nl = strchr(p, '\n');
        char line[256];
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, p, n);
        line[n] = 0;
        if (strncmp(line, "c=IN IP4 ", 9) == 0) emk_strlcpy(ip, emk_trim(line + 9), iplen);
        else if (strncmp(line, "m=video ", 8) == 0) {
            unsigned po = 0;
            char proto[32];
            proto[0] = 0;
            sscanf(line + 8, "%u %31s", &po, proto);
            *port = (uint16_t)po;
            if (strstr(proto, "TCP") || strstr(proto, "tcp")) *is_tcp = 1;
        } else if (line[0] == 'y' && line[1] == '=') {
            *ssrc = (uint32_t)strtoul(line + 2, NULL, 10);
        }
        if (!nl) break;
        p = nl + 1;
    }
    return ip[0] && *port;
}

static void gb_on_frame(emk_sink *s, const emk_frame *frame);
static void stop_call(emk_gb *g);

static void gb_on_detach(emk_sink *s) {
    emk_gb *g = EMK_CONTAINER(s, emk_gb, sink);
    g->sink_on = 0;
    if (s->stream) emk_stream_del_sink(s->stream, s);
    g->stream = NULL;
    g->calling = 0;
    g->invite_ok_len = 0;
}

static void start_call(emk_gb *g, const sip_msg *req) {
    char ip[64];
    uint16_t port = 0;
    uint32_t ssrc = 1;
    int tcp = 0;
    if (!sdp_invite(req->body, ip, sizeof ip, &port, &ssrc, &tcp) || tcp) {
        gb_reply(g, req, tcp ? 488 : 400, tcp ? "Not Acceptable Here" : "Bad Request", NULL, NULL);
        return;
    }
    g->ssrc = ssrc ? ssrc : 1;
    memset(&g->rtp_peer, 0, sizeof g->rtp_peer);
    g->rtp_peer.sin_family = AF_INET;
    g->rtp_peer.sin_port = emk_htons(port);
    if (emk_ipv4_pton(ip, &g->rtp_peer.sin_addr.s_addr) != 0) {
        gb_reply(g, req, 400, "Bad Request", NULL, NULL);
        return;
    }
    emk_stream *st = NULL;
    int rrc = emk_stream_request(g->srv, g->stream_name, EMK_PROTO_GB28181, &st);
    if (rrc != EMK_OK) {
        gb_reply(g, req, rrc == EMK_ERR_STATE ? 404 : 403,
                 rrc == EMK_ERR_STATE ? "Not Found" : "Forbidden", NULL, NULL);
        return;
    }
    if (g->sink_on && g->stream && g->stream != st) stop_call(g);
    g->stream = st;
    emk_strlcpy(g->invite_call, req->call_id, sizeof g->invite_call);
    char sdp[400];
    int sl = snprintf(sdp, sizeof sdp,
                      "v=0\r\n"
                      "o=%s 0 0 IN IP4 %s\r\n"
                      "s=Play\r\n"
                      "c=IN IP4 %s\r\n"
                      "t=0 0\r\n"
                      "m=video %u RTP/AVP 96\r\n"
                      "a=sendonly\r\n"
                      "a=rtpmap:96 PS/90000\r\n"
                      "y=%010u\r\n",
                      g->device_id, g->local_ip, g->local_ip, (unsigned)g->rtp_port, g->ssrc);
    if (sl < 0) return;
    char extra[] = "Content-Type: Application/SDP\r\n";
    g->keep_reply = 1;
    gb_reply(g, req, 200, "OK", extra, sdp);
    g->keep_reply = 0;
    g->calling = 1;
    g->have_pts = 0;
    if (!g->sink_on && g->stream) {
        g->sink.on_frame = gb_on_frame;
        g->sink.on_detach = gb_on_detach;
        g->sink.is_viewer = 1;
        g->sink_on = 1;
        emk_stream_add_sink(g->stream, &g->sink);
    }
    emk_log(g->srv, EMK_LOG_INFO, "GB28181 invite %s:%u ssrc %u", ip, (unsigned)port, g->ssrc);
}

static void stop_call(emk_gb *g) {
    g->calling = 0;
    g->invite_ok_len = 0;
    if (g->sink_on && g->stream) {
        g->sink_on = 0;
        emk_stream_del_sink(g->stream, &g->sink);
    }
}

static int rtp_send(void *user, const uint8_t *pkt, size_t len) {
    emk_gb *g = (emk_gb *)user;
    emk_sendto_nb(g->rtp, pkt, len, &g->rtp_peer);
    return 0;
}

static void gb_on_frame(emk_sink *s, const emk_frame *frame) {
    emk_gb *g = EMK_CONTAINER(s, emk_gb, sink);
    if (!g->calling || !g->ps) return;
    size_t n = 0;
    if (emk_ps_mux_frame(frame->codec, frame, frame->keyframe, g->ps, g->ps_cap, &n) != EMK_OK) return;
    if (!g->have_pts) {
        g->have_pts = 1;
        g->pts0 = frame->pts_ms;
        g->ts0 = emk_rand_u32();
    }
    int64_t d = frame->pts_ms - g->pts0;
    if (d < 0) d = 0;
    uint32_t ts = g->ts0 + (uint32_t)(d * 90);
    emk_rtp_pack_raw(g->ps, n, &g->seq, ts, g->ssrc, 96, 1400, rtp_send, g);
}

static void gb_on_sip(emk_server *srv, int slot) {
    emk_gb *g = (emk_gb *)srv->polls[slot].user;
    char buf[8192];
    struct sockaddr_in from;
    for (;;) {
        int n = emk_recvfrom_nb(g->sip, (uint8_t *)buf, sizeof buf - 1, &from);
        if (n <= 0) break;
        sip_msg msg;
        if (sip_parse(buf, (size_t)n, &msg) != 0) continue;
        if (msg.response) {
            if (strstr(msg.cseq, "REGISTER")) {
                if (msg.status == 200) {
                    g->registered = 1;
                    g->reg_left = 0;
                    g->next_refresh = emk_now_ms() + (int64_t)g->expires * 500;
                    g->next_ka = emk_now_ms() + 1000;
                    emk_log(srv, EMK_LOG_INFO, "GB28181 registered %s", g->device_id);
                } else if (msg.status == 401) {
                    char www[400];
                    if (hdr_copy(buf, "www-authenticate", www, sizeof www) == 0) {
                        g->qop[0] = 0;
                        g->opaque[0] = 0;
                        emk_param_get(www, "realm", g->realm, sizeof g->realm);
                        emk_param_get(www, "nonce", g->nonce, sizeof g->nonce);
                        emk_param_get(www, "qop", g->qop, sizeof g->qop);
                        emk_param_get(www, "opaque", g->opaque, sizeof g->opaque);
                        g->nc = 0;
                        gb_register(g);
                    }
                } else {
                    emk_log(srv, EMK_LOG_WARN, "GB28181 REGISTER %d", msg.status);
                }
            }
            continue;
        }
        if (strcmp(msg.method, "INVITE") == 0) {
            start_call(g, &msg);
        } else if (strcmp(msg.method, "ACK") == 0) {
            g->invite_left = 0;
        } else if (strcmp(msg.method, "BYE") == 0 || strcmp(msg.method, "CANCEL") == 0) {
            gb_reply(g, &msg, 200, "OK", NULL, NULL);
            stop_call(g);
        } else if (strcmp(msg.method, "MESSAGE") == 0) {
            gb_reply(g, &msg, 200, "OK", NULL, NULL);
            char cmd[32], sn[32];
            if (xml_get(msg.body, "CmdType", cmd, sizeof cmd) == 0) {
                if (xml_get(msg.body, "SN", sn, sizeof sn) != 0) emk_strlcpy(sn, "1", sizeof sn);
                if (strcmp(cmd, "Catalog") == 0) answer_catalog(g, sn);
                else answer_info(g, cmd, sn);
            }
        } else {
            gb_reply(g, &msg, 200, "OK", NULL, NULL);
        }
    }
}

static void gb_keepalive(emk_gb *g) {
    char xml[300];
    snprintf(xml, sizeof xml,
             "<?xml version=\"1.0\" encoding=\"GB2312\"?>\r\n"
             "<Notify><CmdType>Keepalive</CmdType><SN>%u</SN><DeviceID>%s</DeviceID><Status>OK</Status></Notify>\r\n",
             ++g->sn, g->device_id);
    gb_message(g, xml);
}

static void gb_tick(emk_server *srv, void *user) {
    emk_gb *g = (emk_gb *)user;
    EMK_UNUSED(srv);
    int64_t now = emk_now_ms();
    if (g->invite_ok_len > 0 && g->invite_left > 0 && now >= g->next_invite) {
        gb_send(g, g->invite_ok, g->invite_ok_len);
        g->invite_left--;
        g->next_invite = now + 500;
    }
    if (!g->registered) {
        if (g->reg_left > 0 && now >= g->next_reg && g->reglen > 0) {
            gb_send(g, g->regpkt, g->reglen);
            g->reg_left--;
            g->next_reg = now + 500;
        } else if (g->reg_left == 0 && now >= g->next_reg) {
            gb_register(g);
        }
        return;
    }
    if (now >= g->next_ka) {
        gb_keepalive(g);
        g->next_ka = now + (int64_t)g->keepalive * 1000;
    }
    if (now >= g->next_refresh) {
        g->registered = 0;
        gb_register(g);
    }
}

int emk_gb_start(emk_server *srv, emk_stream *stream, const emk_gb28181_config *cfg) {
    if (!srv || !stream || !cfg || !cfg->server_ip || !cfg->server_id || !cfg->device_id || !cfg->password)
        return EMK_ERR_PARAM;
    if (srv->gb) emk_gb_stop(srv);
    emk_gb *g = (emk_gb *)emk_calloc(1, sizeof *g);
    if (!g) return EMK_ERR_NOMEM;
    g->srv = srv;
    g->stream = stream;
    emk_strlcpy(g->stream_name, stream->name, sizeof g->stream_name);
    g->sip = g->rtp = EMK_FD_INVALID;
    g->sip_slot = g->timer = -1;
    emk_strlcpy(g->server_ip, cfg->server_ip, sizeof g->server_ip);
    emk_strlcpy(g->server_id, cfg->server_id, sizeof g->server_id);
    if (cfg->server_domain && cfg->server_domain[0]) emk_strlcpy(g->domain, cfg->server_domain, sizeof g->domain);
    else {
        emk_strlcpy(g->domain, cfg->server_id, sizeof g->domain);
        if (strlen(g->domain) > 10) g->domain[10] = 0;
    }
    emk_strlcpy(g->device_id, cfg->device_id, sizeof g->device_id);
    emk_strlcpy(g->channel_id, (cfg->channel_id && cfg->channel_id[0]) ? cfg->channel_id : cfg->device_id,
                sizeof g->channel_id);
    emk_strlcpy(g->password, cfg->password, sizeof g->password);
    emk_strlcpy(g->name, (cfg->device_name && cfg->device_name[0]) ? cfg->device_name : "emk", sizeof g->name);
    if (cfg->local_ip && cfg->local_ip[0]) emk_strlcpy(g->local_ip, cfg->local_ip, sizeof g->local_ip);
    else emk_strlcpy(g->local_ip, srv->public_ip, sizeof g->local_ip);
    g->server_port = cfg->server_port ? cfg->server_port : 5060;
    g->local_port = cfg->local_sip_port ? cfg->local_sip_port : 5060;
    g->expires = cfg->expires_sec > 0 ? cfg->expires_sec : 3600;
    g->keepalive = cfg->keepalive_sec > 0 ? cfg->keepalive_sec : 60;
    g->ps_cap = srv->cfg.frame_bytes + 8192;
    g->ps = (uint8_t *)emk_malloc(g->ps_cap);
    g->sip = emk_udp_bind(srv->bind_ip, g->local_port);
    g->rtp_port = emk_alloc_udp_port(srv, &g->rtp);
    if (!g->ps || g->sip == EMK_FD_INVALID || !g->rtp_port) {
        emk_log(srv, EMK_LOG_ERROR, "GB28181 bind failed");
        emk_fd_close(g->sip);
        emk_fd_close(g->rtp);
        emk_free(g->ps);
        emk_free(g);
        return EMK_ERR_IO;
    }
    if (emk_resolve(g->server_ip, g->server_port, &g->server) != 0) {
        emk_fd_close(g->sip);
        emk_fd_close(g->rtp);
        emk_free(g->ps);
        emk_free(g);
        return EMK_ERR_PARAM;
    }
    g->sip_slot = emk_poll_add(srv, g->sip, 1, gb_on_sip, g);
    g->timer = emk_timer_add(srv, emk_now_ms() + 200, 200, gb_tick, g);
    srv->gb = g;
    gb_register(g);
    emk_log(srv, EMK_LOG_INFO, "GB28181 device %s -> %s:%u", g->device_id, g->server_ip, (unsigned)g->server_port);
    return EMK_OK;
}

void emk_gb_stop(emk_server *srv) {
    emk_gb *g = (emk_gb *)srv->gb;
    if (!g) return;
    stop_call(g);
    emk_timer_del(srv, g->timer);
    if (g->sip_slot >= 0) emk_poll_del(srv, g->sip_slot);
    emk_fd_close(g->sip);
    emk_fd_close(g->rtp);
    emk_free(g->ps);
    emk_free(g);
    srv->gb = NULL;
}

int emk_gb_registered(const emk_server *srv) {
    if (!srv || !srv->gb) return -1;
    return ((const emk_gb *)srv->gb)->registered;
}

int emk_gb28181_start(emk_server *srv, emk_stream *stream, const emk_gb28181_config *cfg) {
    return emk_gb_start(srv, stream, cfg);
}
void emk_gb28181_stop(emk_server *srv) { emk_gb_stop(srv); }
int emk_gb28181_registered(const emk_server *srv) { return emk_gb_registered(srv); }

#endif
