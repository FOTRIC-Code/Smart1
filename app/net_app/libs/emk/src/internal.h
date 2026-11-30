#ifndef EMK_INTERNAL_H
#define EMK_INTERNAL_H

#include "emk/emk.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emk/emk_net.h"

#ifndef EMK_WITH_RTSP
#define EMK_WITH_RTSP 1
#endif
#ifndef EMK_WITH_GB28181
#define EMK_WITH_GB28181 1
#endif
#ifndef EMK_WITH_WEBRTC
#define EMK_WITH_WEBRTC 1
#endif
#ifndef EMK_WITH_RECORD
#define EMK_WITH_RECORD 1
#endif
#ifndef EMK_HAVE_MBEDTLS
#define EMK_HAVE_MBEDTLS 0
#endif

#define EMK_NAME 64
#ifndef EMK_MAX_POLL
#define EMK_MAX_POLL 96
#endif
#ifndef EMK_MAX_TIMER
#define EMK_MAX_TIMER 48
#endif
#define EMK_RTP_PKT_MAX 16384

#define EMK_UNUSED(x) ((void)(x))
#define EMK_CONTAINER(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))

typedef struct emk_sink emk_sink;
typedef struct emk_server emk_server;

struct emk_sink {
    void (*on_frame)(emk_sink *sink, const emk_frame *frame);
    void (*on_detach)(emk_sink *sink);
    emk_sink *next;
    emk_stream *stream;
    int is_viewer;
};

typedef struct emk_bytes {
    uint8_t *data;
    size_t len;
    size_t cap;
} emk_bytes;

typedef struct emk_gop {
    uint8_t *buf;
    size_t cap;
    size_t len;
    int nframes;
    struct {
        size_t off;
        size_t len;
        int keyframe;
        int64_t pts_ms;
        emk_codec codec;
    } frames[48];
} emk_gop;

struct emk_stream {
    emk_server *srv;
    char name[EMK_NAME];
    int used;
    int closing;
    uint32_t gen;
    emk_codec codec;
    emk_bytes vps, sps, pps;
    emk_sink *sinks;
    emk_gop gop;
    int idr_request;
    int viewers;
    int negotiating;
    int had_viewer;
    int no_viewer_armed;
    int no_viewer_fired;
    int64_t no_viewer_at;
    int has_time;
    int64_t last_raw_pts;
    int64_t last_rx_ms;
    int64_t mono_pts_ms;
    void *rec;
};

typedef void (*emk_io_fn)(emk_server *srv, int slot);
typedef struct emk_poll_slot {
    emk_fd fd;
    int events; /* 1 read, 2 write */
    int used;
    emk_io_fn fn;
    void *user;
} emk_poll_slot;

typedef void (*emk_timer_fn)(emk_server *srv, void *user);
typedef struct emk_timer {
    int used;
    int64_t when_ms;
    int repeat_ms;
    emk_timer_fn fn;
    void *user;
} emk_timer;

typedef struct emk_nal_span {
    const uint8_t *data;
    size_t len;
} emk_nal_span;

typedef struct emk_rtp_frag {
    const uint8_t *pay;
    uint16_t pay_len;
    uint8_t prefix[3];
    uint8_t prefix_len;
    uint8_t marker;
} emk_rtp_frag;

typedef struct emk_rtp_plan {
    size_t mtu;
    int ready;
    emk_rtp_frag *frags;
    int count;
    int cap;
} emk_rtp_plan;

#define EMK_RTP_PLAN_SLOTS 2

typedef struct emk_rtp_cache {
    int active;
    emk_codec codec;
    const uint8_t *data;
    size_t size;
    emk_nal_span *nals;
    int nnals;
    int nal_cap;
    emk_rtp_plan plans[EMK_RTP_PLAN_SLOTS];
} emk_rtp_cache;

struct emk_server {
    emk_config cfg;
    char bind_ip[64];
    char public_ip[64];
    emk_stream *streams;
    int nstreams;
    emk_poll_slot polls[EMK_MAX_POLL];
    emk_timer timers[EMK_MAX_TIMER];
    emk_log_fn log_fn;
    void *log_user;
    int log_level;
    int destroying;
    emk_stream_request_fn on_request;
    emk_stream_no_viewer_fn on_no_viewer;
    void *cb_user;
    uint16_t next_rtp_port;
    void *rtsp;
    void *pulls;
    int npulls;
    void *gb;
    void *webrtc;
    emk_rtp_cache rtp_cache;
};

struct emk_tap {
    emk_sink sink;
    emk_frame_fn fn;
    void *user;
    int alive;
};

void emk_log(emk_server *srv, int level, const char *fmt, ...);

int64_t emk_now_ms(void);
int emk_random(void *buf, size_t len);
uint32_t emk_rand_u32(void);
void emk_rand_token(char *out, size_t nchars);
void emk_hex(const uint8_t *in, size_t n, char *out);
void emk_hex_colon(const uint8_t *in, size_t n, char *out, size_t cap);
void emk_strlcpy(char *dst, const char *src, size_t cap);
int emk_strcasecmp(const char *a, const char *b);
char *emk_trim(char *s);
int emk_name_ok(const char *name);
int emk_param_get(const char *s, const char *key, char *out, size_t cap);

int emk_net_startup(void);
void emk_net_cleanup(void);
void emk_fd_close(emk_fd fd);
int emk_net_wait(emk_fd *fds, int *events, int n, int timeout_ms);
int emk_getpeername(emk_fd fd, struct sockaddr_in *addr);
int emk_getsockname(emk_fd fd, struct sockaddr_in *addr);
uint16_t emk_htons(uint16_t v);
uint16_t emk_ntohs(uint16_t v);
int emk_ipv4_pton(const char *s, uint32_t *out_be);
void *emk_malloc(size_t n);
void *emk_calloc(size_t n, size_t sz);
void emk_free(void *p);
emk_fd emk_tcp_listen(const char *ip, uint16_t port);
emk_fd emk_udp_bind(const char *ip, uint16_t port);
emk_fd emk_tcp_connect_nb(const char *host, uint16_t port, int *immediate);
int emk_tcp_accept(emk_fd srv, emk_fd *out, char *ip, size_t iplen, uint16_t *port);
int emk_socket_error(emk_fd fd);
int emk_send_nb(emk_fd fd, const uint8_t *buf, size_t len);
int emk_recv_nb(emk_fd fd, uint8_t *buf, size_t cap);
int emk_sendto_nb(emk_fd fd, const uint8_t *buf, size_t len, const struct sockaddr_in *addr);
int emk_recvfrom_nb(emk_fd fd, uint8_t *buf, size_t cap, struct sockaddr_in *addr);
int emk_sendv_nb(emk_fd fd, const emk_io *io, int n);
int emk_sendm_nb(emk_fd fd, const emk_dgram *pkts, int n, const struct sockaddr_in *addr);
int emk_send_timeout(emk_fd fd, const void *buf, size_t len, int timeout_ms);
int emk_resolve(const char *host, uint16_t port, struct sockaddr_in *addr);
int emk_local_ipv4(char *out, size_t cap);
uint16_t emk_alloc_udp_port(emk_server *srv, emk_fd *fd);

int emk_poll_add(emk_server *srv, emk_fd fd, int events, emk_io_fn fn, void *user);
void emk_poll_del(emk_server *srv, int slot);
void emk_poll_set(emk_server *srv, int slot, int events);
int emk_timer_add(emk_server *srv, int64_t when_ms, int repeat_ms, emk_timer_fn fn, void *user);
void emk_timer_del(emk_server *srv, int id);
void emk_timers_run(emk_server *srv);
int emk_timers_wait(emk_server *srv, int timeout_ms);
int emk_server_poll_fds(emk_server *srv, int timeout_ms);

typedef struct emk_lin {
    uint8_t *data;
    size_t cap;
    size_t len;
} emk_lin;

typedef struct emk_ring {
    uint8_t *data;
    size_t cap;
    size_t r;
    size_t len;
} emk_ring;

int emk_lin_init(emk_lin *b, size_t cap);
void emk_lin_free(emk_lin *b);
void emk_lin_consume(emk_lin *b, size_t n);
int emk_ring_init(emk_ring *b, size_t cap);
void emk_ring_free(emk_ring *b);
size_t emk_ring_space(const emk_ring *b);
int emk_ring_write(emk_ring *b, const uint8_t *p, size_t n);
void emk_ring_rollback(emk_ring *b, size_t old_len);
int emk_ring_send(emk_ring *b, emk_fd fd);

int emk_b64_encode(const uint8_t *in, size_t len, char *out, size_t cap);
int emk_digest_response(const char *user, const char *realm, const char *pass,
                        const char *method, const char *uri, const char *nonce,
                        const char *qop, const char *nc, const char *cnonce,
                        char response_hex[33]);

typedef struct emk_aes128 {
    uint32_t rk[44];
} emk_aes128;

typedef struct emk_hmac_sha1_key {
    uint32_t istate[5];
    uint32_t ostate[5];
} emk_hmac_sha1_key;

void emk_md5(const uint8_t *data, size_t len, uint8_t out[16]);
void emk_sha1(const uint8_t *data, size_t len, uint8_t out[20]);
void emk_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
void emk_hmac_sha1_init_key(emk_hmac_sha1_key *hk, const uint8_t *key, size_t key_len);
void emk_hmac_sha1_with_key(const emk_hmac_sha1_key *hk,
                            const uint8_t *a, size_t alen,
                            const uint8_t *b, size_t blen, uint8_t out[20]);
void emk_hmac_sha1(const uint8_t *key, size_t key_len,
                   const uint8_t *data, size_t len, uint8_t out[20]);
void emk_hmac_sha1_2(const uint8_t *key, size_t key_len,
                     const uint8_t *a, size_t alen,
                     const uint8_t *b, size_t blen, uint8_t out[20]);
void emk_aes128_init(emk_aes128 *ctx, const uint8_t key[16]);
void emk_aes128_encrypt_words(const emk_aes128 *ctx,
                              uint32_t s0, uint32_t s1, uint32_t s2, uint32_t s3,
                              uint32_t out[4]);
void emk_aes128_encrypt(const emk_aes128 *ctx, const uint8_t in[16], uint8_t out[16]);
void emk_aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
uint32_t emk_crc32_ieee(const uint8_t *data, size_t len);
uint32_t emk_crc32_mpeg(const uint8_t *data, size_t len);

int emk_nal_type(emk_codec codec, const uint8_t *nal, size_t len);
int emk_nal_is_vcl(emk_codec codec, int type);
int emk_nal_is_key(emk_codec codec, const uint8_t *nal, size_t len);
int emk_annexb_next(const uint8_t *buf, size_t len, size_t *pos,
                    const uint8_t **nal, size_t *nal_len, size_t *sc_at);
int emk_hevc_parse_ptl(const uint8_t *nal, size_t len, int *profile_id, int *tier_flag, int *level_id);
int emk_sps_dimensions(emk_codec codec, const uint8_t *sps, size_t len, int *width, int *height);

void emk_stream_add_sink(emk_stream *st, emk_sink *sink);
void emk_stream_del_sink(emk_stream *st, emk_sink *sink);
void emk_stream_note_negotiating(emk_stream *st, int delta);
int emk_stream_request(emk_server *srv, const char *name, emk_proto proto, emk_stream **out_st);
void emk_streams_rearm_idle(emk_server *srv);
void emk_streams_check_idle(emk_server *srv);
void emk_stream_request_idr(emk_stream *st);

int emk_rec_stream_init(emk_stream *st);
void emk_rec_stream_free(emk_stream *st);
void emk_rec_stream_codec_reset(emk_stream *st);
void emk_rec_stream_on_frame(emk_stream *st, const emk_frame *f, int64_t mono_ms);
int64_t emk_rec_stream_next_deadline(const emk_stream *st);
void emk_rec_stream_check_deadline(emk_stream *st, int64_t now_ms);

typedef int (*emk_rtp_cb)(void *user, const uint8_t *pkt, size_t len);
int emk_rtp_pack_annexb(emk_codec codec, const uint8_t *annexb, size_t len,
                        uint16_t *seq, uint32_t ts, uint32_t ssrc, uint8_t pt,
                        size_t mtu, emk_rtp_cb cb, void *user);
int emk_rtp_pack_raw(const uint8_t *payload, size_t len,
                     uint16_t *seq, uint32_t ts, uint32_t ssrc, uint8_t pt,
                     size_t mtu, emk_rtp_cb cb, void *user);
void emk_rtp_cache_free(emk_rtp_cache *c);
const emk_rtp_plan *emk_server_rtp_plan(emk_server *srv, const emk_frame *frame, size_t mtu);

typedef struct emk_depay {
    emk_codec codec;
    uint8_t *buf;
    size_t len;
    size_t cap;
    uint32_t ts;
    int has_ts;
    int in_fu;
    uint16_t expect_seq;
    int have_seq;
    int lost;
} emk_depay;

int emk_depay_init(emk_depay *d, emk_codec codec, size_t cap);
void emk_depay_free(emk_depay *d);
void emk_depay_reset(emk_depay *d);
int emk_depay_packet(emk_depay *d, const uint8_t *pkt, size_t len,
                     void (*on_au)(const uint8_t *au, size_t len, uint32_t ts, void *user),
                     void *user);

int emk_ps_mux_frame(emk_codec codec, const emk_frame *frame, int with_sys,
                     uint8_t *out, size_t cap, size_t *out_len);

typedef struct emk_srtp_keys {
    uint8_t key[16];
    uint8_t salt[14];
    uint8_t auth[20];
    uint32_t salt_w[3];
    uint16_t salt_w3;
    emk_aes128 aes;
    emk_hmac_sha1_key hmac;
} emk_srtp_keys;

int emk_srtp_derive(const uint8_t master_key[16], const uint8_t master_salt[14],
                   int srtcp, emk_srtp_keys *out);
void emk_srtp_keystream_block(const uint8_t session_key[16], const uint8_t session_salt[14],
                              uint32_t ssrc, uint32_t roc, uint16_t seq, uint32_t block,
                              uint8_t out[16]);

typedef struct emk_srtp {
    emk_srtp_keys keys;
    uint32_t roc;
    uint16_t s_l;
    int inited;
    uint64_t replay;
    int is_recv;
} emk_srtp;

int emk_srtp_init(emk_srtp *ctx, const uint8_t master_key[16], const uint8_t master_salt[14], int srtcp);
int emk_srtp_protect(emk_srtp *ctx, uint8_t *pkt, size_t *len, size_t cap);
int emk_srtp_protect_frag(emk_srtp *ctx, uint8_t *out_pkt, size_t cap,
                          const uint8_t hdr12[12],
                          const uint8_t *prefix, size_t prefix_len,
                          const uint8_t *pay, size_t pay_len,
                          size_t *out_len);
int emk_srtp_unprotect(emk_srtp *ctx, uint8_t *pkt, size_t *len);
int emk_srtcp_unprotect(emk_srtp *ctx, uint8_t *pkt, size_t *len);
typedef void (*emk_nack_seq_fn)(uint16_t seq, void *user);
void emk_rtcp_nack_foreach(const uint8_t *pkt, size_t len,
                           emk_nack_seq_fn fn, void *user);

int emk_stun_is(const uint8_t *pkt, size_t len);
int emk_stun_binding_request(const uint8_t *pkt, size_t len, const char *local_ufrag,
                             const char *local_pwd, uint8_t txid[12], int *use_candidate);
int emk_stun_binding_response(uint8_t *out, size_t cap, const uint8_t txid[12],
                              uint32_t addr_be, uint16_t port, const char *local_pwd);

typedef struct emk_sdp_local {
    const char *ip;
    uint16_t port;
    const char *ufrag;
    const char *pwd;
    const char *fingerprint;
    const char *setup;
    uint32_t ssrc;
    const char *stream;
    emk_codec codec;
    const char *profile_level_id;
    int h265_profile_id;
    int h265_tier_flag;
    int h265_level_id;
    int payload_type;
} emk_sdp_local;

int emk_sdp_answer(const char *offer, emk_sdp_local *local, char *out, size_t cap,
                   char *remote_ufrag, size_t remote_ufrag_cap,
                   char *remote_pwd, size_t remote_pwd_cap,
                   int *dtls_server);

typedef struct emk_dtls emk_dtls;
typedef struct emk_dtls_keys {
    uint8_t client_key[16];
    uint8_t server_key[16];
    uint8_t client_salt[14];
    uint8_t server_salt[14];
} emk_dtls_keys;

emk_dtls *emk_dtls_create(int is_server);
void emk_dtls_destroy(emk_dtls *d);
int emk_dtls_fingerprint(emk_dtls *d, char *out, size_t cap);
int emk_dtls_input(emk_dtls *d, const uint8_t *pkt, size_t len);
int emk_dtls_drive(emk_dtls *d);
int emk_dtls_take_output(emk_dtls *d, uint8_t *buf, size_t cap);
int emk_dtls_done(const emk_dtls *d);
int emk_dtls_handshake_error(const emk_dtls *d);
int emk_dtls_copy_keys(const emk_dtls *d, emk_dtls_keys *keys);

int emk_rtsp_server_start(emk_server *srv);
void emk_rtsp_server_stop(emk_server *srv);
int emk_pull_init(emk_server *srv);
void emk_pull_free(emk_server *srv);
int emk_pull_start(emk_server *srv, const char *url, emk_stream *stream);
int emk_pull_state_of(emk_server *srv, const char *stream_name);

int emk_gb_start(emk_server *srv, emk_stream *stream, const emk_gb28181_config *cfg);
void emk_gb_stop(emk_server *srv);
int emk_gb_registered(const emk_server *srv);

int emk_webrtc_init(emk_server *srv);
void emk_webrtc_free(emk_server *srv);

#endif
