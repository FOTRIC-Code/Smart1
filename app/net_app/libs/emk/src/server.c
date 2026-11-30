#include "internal.h"

void emk_config_init(emk_config *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof *cfg);
    cfg->rtsp_port = 8554;
    cfg->http_port = 0;
    cfg->rtp_port_min = 40000;
    cfg->rtp_port_max = 40200;
    cfg->max_streams = 4;
    cfg->max_rtsp_clients = 4;
    cfg->max_webrtc_peers = 2;
    cfg->max_pulls = 2;
    cfg->frame_bytes = 256 * 1024;
    cfg->gop_bytes = 256 * 1024;
    cfg->outbuf_bytes = 0; /* 0：按所播流的 SPS 宽高自动计算 TCP 发送环 */
    cfg->log_level = EMK_LOG_INFO;
    cfg->no_viewer_delay_ms = 15000;
    cfg->prerecord_ms = 60000;
    cfg->prerecord_max_bytes = 0;
    cfg->record_duration_ms = 60000;
}

void emk_gb28181_config_init(emk_gb28181_config *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof *cfg);
    cfg->server_port = 5060;
    cfg->expires_sec = 3600;
    cfg->keepalive_sec = 60;
    cfg->device_name = "emk";
}

const char *emk_version(void) { return EMK_VERSION; }

const char *emk_strerror(int err) {
    switch (err) {
    case EMK_OK: return "ok";
    case EMK_ERR: return "error";
    case EMK_ERR_NOMEM: return "out of memory";
    case EMK_ERR_PARAM: return "bad parameter";
    case EMK_ERR_FULL: return "capacity full";
    case EMK_ERR_STATE: return "bad state";
    case EMK_ERR_IO: return "io error";
    case EMK_ERR_PROTO: return "protocol error";
    case EMK_ERR_DISABLED: return "feature disabled";
    case EMK_ERR_TIMEOUT: return "timeout";
    case EMK_ERR_AUTH: return "auth failed";
    default: return "unknown";
    }
}

const char *emk_proto_name(emk_proto proto) {
    switch (proto) {
    case EMK_PROTO_RTSP: return "rtsp";
    case EMK_PROTO_WEBRTC: return "webrtc";
    case EMK_PROTO_GB28181: return "gb28181";
    default: return "none";
    }
}

int emk_has_rtsp(void) { return EMK_WITH_RTSP; }
int emk_has_gb28181(void) { return EMK_WITH_GB28181; }
int emk_has_webrtc(void) { return EMK_WITH_WEBRTC && EMK_HAVE_MBEDTLS; }
int emk_has_record(void) { return EMK_WITH_RECORD; }

static int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

emk_server *emk_server_create(const emk_config *cfg) {
    if (!cfg || cfg->max_streams < 1 || cfg->frame_bytes < 1024) return NULL;
    if (emk_net_startup() != EMK_OK) return NULL;
    emk_server *srv = (emk_server *)emk_calloc(1, sizeof *srv);
    if (!srv) {
        emk_net_cleanup();
        return NULL;
    }
    srv->cfg = *cfg;
    srv->cfg.max_streams = clamp_int(cfg->max_streams, 1, 32);
    srv->cfg.max_rtsp_clients = clamp_int(cfg->max_rtsp_clients, 1, 32);
    srv->cfg.max_webrtc_peers = clamp_int(cfg->max_webrtc_peers, 1, 8);
    srv->cfg.max_pulls = clamp_int(cfg->max_pulls, 0, 8);
    if (srv->cfg.no_viewer_delay_ms < 0) srv->cfg.no_viewer_delay_ms = 0;
    if (srv->cfg.prerecord_ms < 0) srv->cfg.prerecord_ms = 0;
    if (srv->cfg.prerecord_ms > 600000) srv->cfg.prerecord_ms = 600000;
    if (srv->cfg.record_duration_ms < 0) srv->cfg.record_duration_ms = 0;
    if (srv->cfg.frame_bytes > 2u * 1024u * 1024u) srv->cfg.frame_bytes = 2u * 1024u * 1024u;
    if (cfg->bind_ip && cfg->bind_ip[0]) emk_strlcpy(srv->bind_ip, cfg->bind_ip, sizeof srv->bind_ip);
    if (cfg->public_ip && cfg->public_ip[0])
        emk_strlcpy(srv->public_ip, cfg->public_ip, sizeof srv->public_ip);
    else if (emk_local_ipv4(srv->public_ip, sizeof srv->public_ip) != 0)
        emk_strlcpy(srv->public_ip, "127.0.0.1", sizeof srv->public_ip);
    srv->cfg.bind_ip = srv->bind_ip;
    srv->cfg.public_ip = srv->public_ip;
    srv->log_level = cfg->log_level;
    srv->nstreams = srv->cfg.max_streams;
    srv->next_rtp_port = srv->cfg.rtp_port_min;
    srv->streams = (emk_stream *)emk_calloc((size_t)srv->nstreams, sizeof(emk_stream));
    if (!srv->streams) {
        emk_server_destroy(srv);
        return NULL;
    }
    if (emk_rtsp_server_start(srv) != EMK_OK || emk_pull_init(srv) != EMK_OK ||
        emk_webrtc_init(srv) != EMK_OK) {
        emk_server_destroy(srv);
        return NULL;
    }
    return srv;
}

void emk_server_destroy(emk_server *srv) {
    if (!srv) return;
    srv->destroying = 1;
    emk_gb_stop(srv);
    emk_webrtc_free(srv);
    emk_rtsp_server_stop(srv);
    emk_pull_free(srv);
    if (srv->streams) {
        for (int i = 0; i < srv->nstreams; i++)
            if (srv->streams[i].used) emk_stream_close(&srv->streams[i]);
        emk_free(srv->streams);
    }
    emk_rtp_cache_free(&srv->rtp_cache);
    emk_free(srv);
    emk_net_cleanup();
}

void emk_server_set_log(emk_server *srv, emk_log_fn fn, void *user) {
    if (!srv) return;
    srv->log_fn = fn;
    srv->log_user = user;
}

void emk_server_set_stream_callbacks(emk_server *srv,
                                     emk_stream_request_fn on_request,
                                     emk_stream_no_viewer_fn on_no_viewer,
                                     void *user) {
    if (!srv) return;
    srv->on_request = on_request;
    srv->on_no_viewer = on_no_viewer;
    srv->cb_user = user;
    emk_streams_rearm_idle(srv);
}

void emk_server_set_no_viewer_delay(emk_server *srv, int delay_ms) {
    if (!srv) return;
    if (delay_ms < 0) delay_ms = 0;
    srv->cfg.no_viewer_delay_ms = delay_ms;
    emk_streams_rearm_idle(srv);
}

void emk_server_set_record_defaults(emk_server *srv, int prerecord_ms, int record_duration_ms) {
    if (!srv) return;
    if (prerecord_ms >= 0) {
        if (prerecord_ms > 600000) prerecord_ms = 600000;
        srv->cfg.prerecord_ms = prerecord_ms;
        for (int i = 0; srv->streams && i < srv->nstreams; i++) {
            if (srv->streams[i].used) emk_stream_set_prerecord(&srv->streams[i], prerecord_ms, 0);
        }
    }
    if (record_duration_ms >= 0) srv->cfg.record_duration_ms = record_duration_ms;
}

const char *emk_server_ip(const emk_server *srv) { return srv ? srv->public_ip : ""; }

int emk_server_poll(emk_server *srv, int timeout_ms) {
    if (!srv) return EMK_ERR_PARAM;
    emk_timers_run(srv);
    emk_streams_check_idle(srv);
    int wait = emk_timers_wait(srv, timeout_ms);
    int rc = emk_server_poll_fds(srv, wait);
    emk_timers_run(srv);
    emk_streams_check_idle(srv);
    return rc;
}

#if !EMK_WITH_WEBRTC || !EMK_HAVE_MBEDTLS
int emk_webrtc_init(emk_server *srv) {
    EMK_UNUSED(srv);
    return EMK_OK;
}
void emk_webrtc_free(emk_server *srv) { EMK_UNUSED(srv); }
int emk_webrtc_answer_for_ip(emk_server *srv, const char *stream_name,
                             const char *offer_sdp, const char *candidate_ip,
                             char *answer, size_t answer_len) {
    EMK_UNUSED(srv);
    EMK_UNUSED(stream_name);
    EMK_UNUSED(offer_sdp);
    EMK_UNUSED(candidate_ip);
    EMK_UNUSED(answer);
    EMK_UNUSED(answer_len);
    return EMK_ERR_DISABLED;
}
int emk_webrtc_answer(emk_server *srv, const char *stream_name,
                      const char *offer_sdp, char *answer, size_t answer_len) {
    return emk_webrtc_answer_for_ip(srv, stream_name, offer_sdp, NULL,
                                    answer, answer_len);
}
#endif
