#include "internal.h"

#if !EMK_WITH_WEBRTC || !EMK_HAVE_MBEDTLS

struct emk_dtls {
    int unused;
};

emk_dtls *emk_dtls_create(int is_server) {
    EMK_UNUSED(is_server);
    return NULL;
}
void emk_dtls_destroy(emk_dtls *d) { EMK_UNUSED(d); }
int emk_dtls_fingerprint(emk_dtls *d, char *out, size_t cap) {
    EMK_UNUSED(d);
    EMK_UNUSED(out);
    EMK_UNUSED(cap);
    return EMK_ERR_DISABLED;
}
int emk_dtls_input(emk_dtls *d, const uint8_t *pkt, size_t len) {
    EMK_UNUSED(d);
    EMK_UNUSED(pkt);
    EMK_UNUSED(len);
    return EMK_ERR_DISABLED;
}
int emk_dtls_drive(emk_dtls *d) {
    EMK_UNUSED(d);
    return EMK_ERR_DISABLED;
}
int emk_dtls_take_output(emk_dtls *d, uint8_t *buf, size_t cap) {
    EMK_UNUSED(d);
    EMK_UNUSED(buf);
    EMK_UNUSED(cap);
    return 0;
}
int emk_dtls_done(const emk_dtls *d) {
    EMK_UNUSED(d);
    return 0;
}
int emk_dtls_handshake_error(const emk_dtls *d) {
    EMK_UNUSED(d);
    return 0;
}
int emk_dtls_copy_keys(const emk_dtls *d, emk_dtls_keys *keys) {
    EMK_UNUSED(d);
    EMK_UNUSED(keys);
    return EMK_ERR_DISABLED;
}

#else

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/x509_csr.h"
#include "mbedtls/version.h"

#if !defined(MBEDTLS_SSL_DTLS_SRTP) || !defined(MBEDTLS_SSL_EXPORT_KEYS)
#error "Enable MBEDTLS_SSL_DTLS_SRTP and MBEDTLS_SSL_EXPORT_KEYS in mbedtls"
#endif

struct emk_dtls {
    int is_server;
    int done;
    int failed;
    int hs_err;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_mpi serial;
    uint8_t in[8448];
    size_t in_len;
    uint8_t frag[8192];
    uint32_t frag_total;
    uint32_t frag_fill;
    uint16_t frag_seq;
    uint8_t frag_ver[2];
    uint8_t frag_recseq[6];
    int frag_on;
    uint8_t outq[6][1600];
    size_t out_len[6];
    int out_r, out_n;
    char fp[100];
    int have_secret;
    unsigned char master[48];
    unsigned char client_random[32];
    unsigned char server_random[32];
    mbedtls_tls_prf_types prf;
    emk_dtls_keys keys;
    int64_t timer_start;
    uint32_t timer_int_ms;
    uint32_t timer_fin_ms;
};

static int export_keys(void *p_expkey, const unsigned char *ms, const unsigned char *kb,
                       size_t maclen, size_t keylen, size_t ivlen,
                       const unsigned char client_random[32], const unsigned char server_random[32],
                       mbedtls_tls_prf_types tls_prf_type) {
    emk_dtls *d = (emk_dtls *)p_expkey;
    EMK_UNUSED(kb);
    EMK_UNUSED(maclen);
    EMK_UNUSED(keylen);
    EMK_UNUSED(ivlen);
    if (!ms) return 0;
    memcpy(d->master, ms, 48);
    memcpy(d->client_random, client_random, 32);
    memcpy(d->server_random, server_random, 32);
    d->prf = tls_prf_type;
    d->have_secret = 1;
    return 0;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    emk_dtls *d = (emk_dtls *)ctx;
    if (d->out_n >= 6) return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (len > sizeof d->outq[0]) return MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
    int idx = (d->out_r + d->out_n) % 6;
    memcpy(d->outq[idx], buf, len);
    d->out_len[idx] = len;
    d->out_n++;
    return (int)len;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
    emk_dtls *d = (emk_dtls *)ctx;
    if (!d->in_len) return MBEDTLS_ERR_SSL_WANT_READ;
    if (len < d->in_len) return MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
    memcpy(buf, d->in, d->in_len);
    int n = (int)d->in_len;
    d->in_len = 0;
    return n;
}

static void set_timer(void *ctx, uint32_t int_ms, uint32_t fin_ms) {
    emk_dtls *d = (emk_dtls *)ctx;
    d->timer_int_ms = int_ms;
    d->timer_fin_ms = fin_ms;
    d->timer_start = emk_now_ms();
}

static int get_timer(void *ctx) {
    emk_dtls *d = (emk_dtls *)ctx;
    if (d->timer_fin_ms == 0) return -1;
    int64_t elapsed = emk_now_ms() - d->timer_start;
    if (elapsed >= (int64_t)d->timer_fin_ms) return 2;
    if (d->timer_int_ms && elapsed >= (int64_t)d->timer_int_ms) return 1;
    return 0;
}

static mbedtls_pk_context g_pk;
static mbedtls_x509_crt g_crt;
static char g_fp[100];
static int g_cert_state;

static int make_cert(emk_dtls *d) {
    const char *pers = "emk-dtls";
    mbedtls_entropy_init(&d->entropy);
    mbedtls_ctr_drbg_init(&d->drbg);
    mbedtls_mpi_init(&d->serial);
    if (mbedtls_ctr_drbg_seed(&d->drbg, mbedtls_entropy_func, &d->entropy,
                              (const unsigned char *)pers, strlen(pers)) != 0)
        return -1;
    if (g_cert_state == 1) {
        emk_strlcpy(d->fp, g_fp, sizeof d->fp);
        return 0;
    }
    if (g_cert_state < 0) return -1;
    mbedtls_pk_init(&g_pk);
    mbedtls_x509_crt_init(&g_crt);
    if (mbedtls_pk_setup(&g_pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) return -1;
    if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(g_pk),
                            mbedtls_ctr_drbg_random, &d->drbg) != 0)
        return -1;
    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, &g_pk);
    mbedtls_x509write_crt_set_issuer_key(&crt, &g_pk);
    if (mbedtls_x509write_crt_set_subject_name(&crt, "CN=emk") != 0) return -1;
    if (mbedtls_x509write_crt_set_issuer_name(&crt, "CN=emk") != 0) return -1;
    if (mbedtls_x509write_crt_set_validity(&crt, "20240101000000", "20350101000000") != 0) return -1;
    mbedtls_mpi_fill_random(&d->serial, 8, mbedtls_ctr_drbg_random, &d->drbg);
    mbedtls_mpi_set_bit(&d->serial, 0, 1);
    mbedtls_x509write_crt_set_serial(&crt, &d->serial);
    mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1);
    mbedtls_x509write_crt_set_key_usage(&crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
    unsigned char der[1600];
    int n = mbedtls_x509write_crt_der(&crt, der, sizeof der, mbedtls_ctr_drbg_random, &d->drbg);
    mbedtls_x509write_crt_free(&crt);
    if (n < 0) return -1;
    const unsigned char *cert = der + sizeof der - n;
    if (mbedtls_x509_crt_parse_der(&g_crt, cert, (size_t)n) != 0) return -1;
    uint8_t hash[32];
    emk_sha256(cert, (size_t)n, hash);
    emk_hex_colon(hash, 32, g_fp, sizeof g_fp);
    emk_strlcpy(d->fp, g_fp, sizeof d->fp);
    g_cert_state = 1;
    return 0;
}

static int derive_keys(emk_dtls *d) {
    if (!d->have_secret) return -1;
    unsigned char seed[64];
    unsigned char km[60];
    memcpy(seed, d->client_random, 32);
    memcpy(seed + 32, d->server_random, 32);
    if (mbedtls_ssl_tls_prf(d->prf, d->master, 48, "EXTRACTOR-dtls_srtp", seed, 64, km, sizeof km) != 0)
        return -1;
    memcpy(d->keys.client_key, km, 16);
    memcpy(d->keys.server_key, km + 16, 16);
    memcpy(d->keys.client_salt, km + 32, 14);
    memcpy(d->keys.server_salt, km + 46, 14);
    return 0;
}

emk_dtls *emk_dtls_create(int is_server) {
    emk_dtls *d = (emk_dtls *)emk_calloc(1, sizeof *d);
    if (!d) return NULL;
    d->is_server = is_server;
    if (make_cert(d) != 0) {
        emk_dtls_destroy(d);
        return NULL;
    }
    mbedtls_ssl_init(&d->ssl);
    mbedtls_ssl_config_init(&d->conf);
    if (mbedtls_ssl_config_defaults(&d->conf,
                                    is_server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        emk_dtls_destroy(d);
        return NULL;
    }
    mbedtls_ssl_conf_authmode(&d->conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&d->conf, mbedtls_ctr_drbg_random, &d->drbg);
    mbedtls_ssl_conf_own_cert(&d->conf, &g_crt, &g_pk);
    static const mbedtls_ssl_srtp_profile profiles[] = {
        MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80,
        MBEDTLS_TLS_SRTP_UNSET
    };
    if (mbedtls_ssl_conf_dtls_srtp_protection_profiles(&d->conf, profiles) != 0) {
        emk_dtls_destroy(d);
        return NULL;
    }
    mbedtls_ssl_conf_srtp_mki_value_supported(&d->conf, MBEDTLS_SSL_DTLS_SRTP_MKI_UNSUPPORTED);
    mbedtls_ssl_conf_export_keys_ext_cb(&d->conf, export_keys, d);
    if (is_server) mbedtls_ssl_conf_dtls_cookies(&d->conf, NULL, NULL, NULL);
    if (mbedtls_ssl_setup(&d->ssl, &d->conf) != 0) {
        emk_dtls_destroy(d);
        return NULL;
    }
    mbedtls_ssl_set_bio(&d->ssl, d, bio_send, bio_recv, NULL);
    mbedtls_ssl_set_timer_cb(&d->ssl, d, set_timer, get_timer);
    mbedtls_ssl_set_mtu(&d->ssl, 1200);
    if (!is_server) mbedtls_ssl_set_hostname(&d->ssl, "emk");
    return d;
}

void emk_dtls_destroy(emk_dtls *d) {
    if (!d) return;
    mbedtls_ssl_free(&d->ssl);
    mbedtls_ssl_config_free(&d->conf);
    mbedtls_mpi_free(&d->serial);
    mbedtls_ctr_drbg_free(&d->drbg);
    mbedtls_entropy_free(&d->entropy);
    memset(d, 0, sizeof *d);
    emk_free(d);
}

int emk_dtls_fingerprint(emk_dtls *d, char *out, size_t cap) {
    if (!d || !d->fp[0]) return EMK_ERR_STATE;
    emk_strlcpy(out, d->fp, cap);
    return EMK_OK;
}

int emk_dtls_take_output(emk_dtls *d, uint8_t *buf, size_t cap) {
    if (!d || d->out_n == 0) return 0;
    size_t n = d->out_len[d->out_r];
    if (n > cap) return EMK_ERR_FULL;
    memcpy(buf, d->outq[d->out_r], n);
    d->out_r = (d->out_r + 1) % 6;
    d->out_n--;
    return (int)n;
}

static int drive(emk_dtls *d) {
    if (d->failed) return EMK_ERR_PROTO;
    if (d->done) {
        unsigned char trash[64];
        int r = mbedtls_ssl_read(&d->ssl, trash, sizeof trash);
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return EMK_ERR_IO;
        return EMK_OK;
    }
    int ret = mbedtls_ssl_handshake(&d->ssl);
    if (ret == 0) {
        d->done = 1;
        d->hs_err = 0;
        if (derive_keys(d) != 0) {
            d->failed = 1;
            d->hs_err = -1;
            return EMK_ERR_PROTO;
        }
        return EMK_OK;
    }
    if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) return EMK_OK;
    d->failed = 1;
    d->hs_err = ret;
    d->out_n = 0;
    d->out_r = 0;
    return EMK_ERR_PROTO;
}

static void dtls_reset(emk_dtls *d) {
    mbedtls_ssl_session_reset(&d->ssl);
    d->failed = 0;
    d->done = 0;
    d->have_secret = 0;
    d->in_len = 0;
    d->out_n = 0;
    d->out_r = 0;
    d->frag_on = 0;
}

static uint32_t rd24(const uint8_t *p) {
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

static void wr24(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 16);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)v;
}

/* mbedtls 2.28 不接受分片的 ClientHello。浏览器的握手经常超过一条 UDP，先拼成一整条再送进去。
   返回 0 表示 d->in 已是完整记录，1 表示还要等下一片，-1 表示原样送入。 */
static int dtls_reassemble(emk_dtls *d, const uint8_t *pkt, size_t len) {
    if (len < 25 || pkt[0] != 22 || pkt[3] != 0 || pkt[4] != 0) return -1;
    uint16_t rec_len = (uint16_t)((pkt[11] << 8) | pkt[12]);
    if ((size_t)rec_len + 13 > len || rec_len < 12) return -1;
    const uint8_t *hs = pkt + 13;
    if (hs[0] != 1) return -1;
    uint32_t total = rd24(hs + 1);
    uint16_t seq = (uint16_t)((hs[4] << 8) | hs[5]);
    uint32_t off = rd24(hs + 6);
    uint32_t flen = rd24(hs + 9);
    if (12u + flen > rec_len || off + flen > total || total == 0 || total > sizeof d->frag) return -1;
    if (off == 0 && flen == total) return -1;
    if (!d->frag_on || d->frag_seq != seq || off == 0) {
        if (off != 0) return 1;
        d->frag_on = 1;
        d->frag_seq = seq;
        d->frag_total = total;
        d->frag_fill = 0;
        memcpy(d->frag_ver, pkt + 1, 2);
        memcpy(d->frag_recseq, pkt + 5, 6);
    }
    if (off > d->frag_fill || off + flen > d->frag_total) return 1;
    memcpy(d->frag + off, hs + 12, flen);
    if (off + flen > d->frag_fill) d->frag_fill = off + flen;
    if (d->frag_fill < d->frag_total) return 1;
    size_t rec = 25u + d->frag_total;
    if (rec > sizeof d->in) return -1;
    uint8_t *o = d->in;
    o[0] = 22;
    memcpy(o + 1, d->frag_ver, 2);
    o[3] = 0;
    o[4] = 0;
    memcpy(o + 5, d->frag_recseq, 6);
    o[11] = (uint8_t)((12u + d->frag_total) >> 8);
    o[12] = (uint8_t)(12u + d->frag_total);
    o[13] = 1;
    wr24(o + 14, d->frag_total);
    o[17] = (uint8_t)(seq >> 8);
    o[18] = (uint8_t)seq;
    wr24(o + 19, 0);
    wr24(o + 22, d->frag_total);
    memcpy(o + 25, d->frag, d->frag_total);
    d->in_len = rec;
    d->frag_on = 0;
    return 0;
}

int emk_dtls_input(emk_dtls *d, const uint8_t *pkt, size_t len) {
    if (!d) return EMK_ERR_PROTO;
    if (d->failed) dtls_reset(d);
    if (d->done) {
        /* 握手完成后仍需把收到的 DTLS Alert (如 close_notify) 喂入 mbedtls，以便及时释放对端槽位 */
        if (len >= 13 && pkt[0] == 21 && len <= sizeof d->in) {
            memcpy(d->in, pkt, len);
            d->in_len = len;
            return drive(d);
        }
        return EMK_OK;
    }
    int prep = dtls_reassemble(d, pkt, len);
    if (prep > 0) return EMK_OK;
    if (prep < 0) {
        if (len > sizeof d->in) return EMK_ERR_FULL;
        memcpy(d->in, pkt, len);
        d->in_len = len;
    }
    return drive(d);
}

int emk_dtls_drive(emk_dtls *d) { return d ? drive(d) : EMK_ERR_PARAM; }
int emk_dtls_done(const emk_dtls *d) { return d && d->done; }
int emk_dtls_handshake_error(const emk_dtls *d) { return d ? d->hs_err : 0; }
int emk_dtls_copy_keys(const emk_dtls *d, emk_dtls_keys *keys) {
    if (!d || !d->done || !keys) return EMK_ERR_STATE;
    *keys = d->keys;
    return EMK_OK;
}

#endif
