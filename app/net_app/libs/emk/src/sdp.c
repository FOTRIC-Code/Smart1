#include "internal.h"

/* 只回答一路视频。其它 m-line 用端口 0 拒绝，好让浏览器的 offer 仍然合法。 */

typedef struct sdp_cand {
    int pt;
    int mode;      /* H.264: -1 未声明 packetization-mode, 0 非 1, 1 可用 */
    char profile[8];
    int h265_prof; /* H.265 RFC 7798: 默认 1 (Main) */
    int h265_tier; /* 默认 0 (Main tier) */
    int h265_lvl;  /* 默认 93 (Level 3.1) */
    int h265_srst; /* 1 表示 tx-mode 兼容 SRST */
    char fmtp_raw[160];
} sdp_cand;

typedef struct sdp_sect {
    int video;
    char type[16];
    char proto[64];
    char mid[32];
    char dir[16];
    char ufrag[160];
    char pwd[160];
    char setup[16];
    sdp_cand cand[12];
    int ncand;
    int pt;
    char profile[8];
    int h265_prof;
    int h265_tier;
    int h265_lvl;
    char fmtp_raw[160];
} sdp_sect;

static void apply_session(sdp_sect *s, const sdp_sect *session) {
    if (!s->ufrag[0]) emk_strlcpy(s->ufrag, session->ufrag, sizeof s->ufrag);
    if (!s->pwd[0]) emk_strlcpy(s->pwd, session->pwd, sizeof s->pwd);
    if (!s->setup[0]) emk_strlcpy(s->setup, session->setup, sizeof s->setup);
    if (!s->dir[0]) emk_strlcpy(s->dir, session->dir, sizeof s->dir);
}

static int append(char *out, size_t cap, size_t *n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(out + *n, cap > *n ? cap - *n : 0, fmt, ap);
    va_end(ap);
    if (w < 0 || *n + (size_t)w >= cap) return -1;
    *n += (size_t)w;
    return 0;
}

int emk_sdp_answer(const char *offer, emk_sdp_local *local, char *out, size_t cap,
                   char *remote_ufrag, size_t remote_ufrag_cap,
                   char *remote_pwd, size_t remote_pwd_cap,
                   int *dtls_server) {
    if (!offer || !local || !out || cap < 64) return EMK_ERR_PARAM;
    sdp_sect session;
    sdp_sect sects[4];
    int nsect = 0;
    memset(&session, 0, sizeof session);
    memset(sects, 0, sizeof sects);
    const char *p = offer;
    sdp_sect *cur = &session;
    while (*p && nsect < 4) {
        const char *nl = strchr(p, '\n');
        char line[512];
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = 0;
        if (len && line[len - 1] == '\r') line[len - 1] = 0;
        if (strncmp(line, "m=", 2) == 0) {
            cur = &sects[nsect++];
            memset(cur, 0, sizeof *cur);
            sscanf(line + 2, "%15s %*s %63s", cur->type, cur->proto);
            cur->video = strcmp(cur->type, "video") == 0;
            cur->pt = -1;
            apply_session(cur, &session);
        } else if (strncmp(line, "a=ice-ufrag:", 12) == 0) {
            emk_strlcpy(cur->ufrag, emk_trim(line + 12), sizeof cur->ufrag);
        } else if (strncmp(line, "a=ice-pwd:", 10) == 0) {
            emk_strlcpy(cur->pwd, emk_trim(line + 10), sizeof cur->pwd);
        } else if (strncmp(line, "a=setup:", 8) == 0) {
            emk_strlcpy(cur->setup, emk_trim(line + 8), sizeof cur->setup);
        } else if (strncmp(line, "a=mid:", 6) == 0) {
            emk_strlcpy(cur->mid, emk_trim(line + 6), sizeof cur->mid);
        } else if (strncmp(line, "a=recvonly", 10) == 0 || strncmp(line, "a=sendrecv", 10) == 0 ||
                   strncmp(line, "a=sendonly", 10) == 0 || strncmp(line, "a=inactive", 10) == 0) {
            emk_strlcpy(cur->dir, line + 2, sizeof cur->dir);
        } else if (cur != &session && strncmp(line, "a=rtpmap:", 9) == 0) {
            int pt = -1;
            char enc[32];
            enc[0] = 0;
            if (sscanf(line + 9, "%d %31[^/]", &pt, enc) >= 2 && cur->ncand < 12) {
                int want264 = local->codec != EMK_CODEC_H265 && emk_strcasecmp(enc, "H264") == 0;
                int want265 = local->codec == EMK_CODEC_H265 && emk_strcasecmp(enc, "H265") == 0;
                if (want264 || want265) {
                    sdp_cand *c = &cur->cand[cur->ncand++];
                    memset(c, 0, sizeof *c);
                    c->pt = pt;
                    c->mode = -1;
                    c->h265_prof = 1;
                    c->h265_tier = 0;
                    c->h265_lvl = 93;
                    c->h265_srst = 1;
                }
            }
        } else if (cur != &session && strncmp(line, "a=fmtp:", 7) == 0) {
            int pt = atoi(line + 7);
            const char *sp = strchr(line + 7, ' ');
            for (int i = 0; i < cur->ncand; i++) {
                sdp_cand *c = &cur->cand[i];
                if (c->pt != pt) continue;
                if (sp) emk_strlcpy(c->fmtp_raw, emk_trim((char *)(sp + 1)), sizeof c->fmtp_raw);
                if (local->codec == EMK_CODEC_H265) {
                    char val[32];
                    if (emk_param_get(line, "profile-id", val, sizeof val) == 0) c->h265_prof = atoi(val);
                    if (emk_param_get(line, "tier-flag", val, sizeof val) == 0) c->h265_tier = atoi(val);
                    if (emk_param_get(line, "level-id", val, sizeof val) == 0) c->h265_lvl = atoi(val);
                    if (emk_param_get(line, "tx-mode", val, sizeof val) == 0)
                        c->h265_srst = (emk_strcasecmp(val, "SRST") == 0);
                } else {
                    char prof[16];
                    if (emk_param_get(line, "profile-level-id", prof, sizeof prof) == 0 && strlen(prof) == 6)
                        emk_strlcpy(c->profile, prof, sizeof c->profile);
                    char mode[8];
                    if (emk_param_get(line, "packetization-mode", mode, sizeof mode) == 0)
                        c->mode = strcmp(mode, "1") == 0 ? 1 : 0;
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }

    for (int i = 0; i < nsect; i++) {
        sdp_sect *s = &sects[i];
        int pick = -1;
        if (local->codec == EMK_CODEC_H265) {
            int want_prof = local->h265_profile_id > 0 ? local->h265_profile_id : 1;
            int want_tier = local->h265_tier_flag >= 0 ? local->h265_tier_flag : 0;
            for (int k = 0; k < s->ncand; k++) {
                if (!s->cand[k].h265_srst) continue;
                if (s->cand[k].h265_prof == want_prof && s->cand[k].h265_tier == want_tier) {
                    pick = k;
                    break;
                }
            }
            if (pick < 0) {
                for (int k = 0; k < s->ncand; k++) {
                    if (s->cand[k].h265_srst) {
                        pick = k;
                        break;
                    }
                }
            }
        } else {
            const char *want = local->profile_level_id;
            if (want && want[0]) {
                for (int k = 0; k < s->ncand; k++) {
                    if (s->cand[k].mode == 0) continue;
                    if (s->cand[k].profile[0] && emk_strcasecmp(s->cand[k].profile, want) == 0) {
                        pick = k;
                        break;
                    }
                }
            }
            if (pick < 0) {
                for (int k = 0; k < s->ncand; k++) {
                    if (s->cand[k].mode == 1) {
                        pick = k;
                        break;
                    }
                }
            }
            if (pick < 0) {
                for (int k = 0; k < s->ncand; k++) {
                    if (s->cand[k].mode < 0) {
                        pick = k;
                        break;
                    }
                }
            }
        }
        if (pick < 0) {
            s->pt = -1;
            continue;
        }
        s->pt = s->cand[pick].pt;
        emk_strlcpy(s->profile, s->cand[pick].profile[0] ? s->cand[pick].profile : "42e01f", sizeof s->profile);
        s->h265_prof = s->cand[pick].h265_prof;
        s->h265_tier = s->cand[pick].h265_tier;
        s->h265_lvl = local->h265_level_id > 0 ? local->h265_level_id : s->cand[pick].h265_lvl;
        emk_strlcpy(s->fmtp_raw, s->cand[pick].fmtp_raw, sizeof s->fmtp_raw);
    }

    int chosen = -1;
    for (int i = 0; i < nsect; i++) {
        if (!sects[i].video || sects[i].pt < 0) continue;
        if (strcmp(sects[i].dir, "sendonly") == 0 || strcmp(sects[i].dir, "inactive") == 0) continue;
        chosen = i;
        break;
    }
    if (chosen < 0) return EMK_ERR_PROTO;
    sdp_sect *v = &sects[chosen];
    if (remote_ufrag && remote_ufrag_cap) emk_strlcpy(remote_ufrag, v->ufrag, remote_ufrag_cap);
    if (remote_pwd && remote_pwd_cap) emk_strlcpy(remote_pwd, v->pwd, remote_pwd_cap);
    int server = 1;
    if (strcmp(v->setup, "passive") == 0) server = 0;
    if (dtls_server) *dtls_server = server;

    const char *profile = v->profile[0] ? v->profile : "42e01f";
    int pt = v->pt;
    local->payload_type = pt;
    const char *codec = local->codec == EMK_CODEC_H265 ? "H265" : "H264";
    const char *mid = v->mid[0] ? v->mid : "0";
    size_t n = 0;
    out[0] = 0;
    uint32_t sess = emk_rand_u32();
    if (append(out, cap, &n,
               "v=0\r\n"
               "o=- %u 2 IN IP4 %s\r\n"
               "s=emk\r\n"
               "t=0 0\r\n"
               "a=group:BUNDLE %s\r\n"
               "a=msid-semantic: WMS emk\r\n"
               "a=ice-lite\r\n",
               sess, local->ip, mid) != 0)
        return EMK_ERR_FULL;
    for (int i = 0; i < nsect; i++) {
        if (i != chosen) {
            const char *proto = sects[i].proto[0] ? sects[i].proto : "UDP/TLS/RTP/SAVPF";
            const char *smid = sects[i].mid[0] ? sects[i].mid : "x";
            if (append(out, cap, &n,
                       "m=%s 0 %s 0\r\n"
                       "c=IN IP4 0.0.0.0\r\n"
                       "a=mid:%s\r\n",
                       sects[i].type[0] ? sects[i].type : "audio", proto, smid) != 0)
                return EMK_ERR_FULL;
            continue;
        }
        if (append(out, cap, &n,
                   "m=video %u UDP/TLS/RTP/SAVPF %d\r\n"
                   "c=IN IP4 %s\r\n"
                   "a=rtcp:%u IN IP4 %s\r\n"
                   "a=ice-ufrag:%s\r\n"
                   "a=ice-pwd:%s\r\n"
                   "a=ice-options:trickle\r\n"
                   "a=fingerprint:sha-256 %s\r\n"
                   "a=setup:%s\r\n"
                   "a=mid:%s\r\n"
                   "a=sendonly\r\n"
                   "a=rtcp-mux\r\n"
                   "a=rtpmap:%d %s/90000\r\n"
                   "a=rtcp-fb:%d nack\r\n"
                   "a=rtcp-fb:%d nack pli\r\n",
                   (unsigned)local->port, pt, local->ip, (unsigned)local->port, local->ip,
                   local->ufrag, local->pwd, local->fingerprint ? local->fingerprint : "",
                   server ? "passive" : "active", mid, pt, codec, pt, pt) != 0)
            return EMK_ERR_FULL;
        if (local->codec == EMK_CODEC_H265) {
            /* 按 RFC 7798 §7.2.2 与 WebRTC/ZLMediaKit 规范回填完整 H.265 参数 */
            if (append(out, cap, &n,
                       "a=fmtp:%d level-id=%d;profile-id=%d;tier-flag=%d;tx-mode=SRST\r\n",
                       pt, v->h265_lvl > 0 ? v->h265_lvl : 93,
                       v->h265_prof > 0 ? v->h265_prof : 1,
                       v->h265_tier ? 1 : 0) != 0)
                return EMK_ERR_FULL;
        } else if (append(out, cap, &n,
                          "a=fmtp:%d level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=%s\r\n",
                          pt, profile) != 0)
            return EMK_ERR_FULL;
        if (append(out, cap, &n,
                   "a=candidate:1 1 udp 2130706431 %s %u typ host\r\n"
                   "a=end-of-candidates\r\n"
                   "a=ssrc:%u cname:emk\r\n"
                   "a=ssrc:%u msid:emk %s\r\n",
                   local->ip, (unsigned)local->port, local->ssrc, local->ssrc,
                   local->stream ? local->stream : "video") != 0)
            return EMK_ERR_FULL;
    }
    return EMK_OK;
}
