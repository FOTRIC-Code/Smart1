#include "internal.h"

/* SRTP_AES128_CM_HMAC_SHA1_80，按 RFC 3711。DTLS 导出的是 master key/salt，还要再做 KDF。 */

static uint32_t load32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void store32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void prf_block(const emk_aes128 *master_aes, const uint8_t master_salt[14],
                      uint8_t label, uint8_t block, uint8_t out[16]) {
    uint8_t x[16];
    memset(x, 0, sizeof x);
    memcpy(x, master_salt, 14);
    x[7] = (uint8_t)(x[7] ^ label);
    x[15] = block;
    emk_aes128_encrypt(master_aes, x, out);
}

int emk_srtp_derive(const uint8_t master_key[16], const uint8_t master_salt[14],
                   int srtcp, emk_srtp_keys *out) {
    if (!master_key || !master_salt || !out) return EMK_ERR_PARAM;
    emk_aes128 master_aes;
    emk_aes128_init(&master_aes, master_key);
    uint8_t label_e = srtcp ? 0x03 : 0x00;
    uint8_t label_a = srtcp ? 0x04 : 0x01;
    uint8_t label_s = srtcp ? 0x05 : 0x02;
    uint8_t block[16];
    prf_block(&master_aes, master_salt, label_e, 0, out->key);
    prf_block(&master_aes, master_salt, label_a, 0, block);
    memcpy(out->auth, block, 16);
    prf_block(&master_aes, master_salt, label_a, 1, block);
    memcpy(out->auth + 16, block, 4);
    prf_block(&master_aes, master_salt, label_s, 0, block);
    memcpy(out->salt, block, 14);

    out->salt_w[0] = load32(out->salt);
    out->salt_w[1] = load32(out->salt + 4);
    out->salt_w[2] = load32(out->salt + 8);
    out->salt_w3 = (uint16_t)(((uint16_t)out->salt[12] << 8) | out->salt[13]);
    emk_aes128_init(&out->aes, out->key);
    emk_hmac_sha1_init_key(&out->hmac, out->auth, 20);
    return EMK_OK;
}

void emk_srtp_keystream_block(const uint8_t session_key[16], const uint8_t session_salt[14],
                              uint32_t ssrc, uint32_t roc, uint16_t seq, uint32_t block,
                              uint8_t out[16]) {
    emk_aes128 aes;
    emk_aes128_init(&aes, session_key);
    uint32_t w0 = load32(session_salt);
    uint32_t w1 = load32(session_salt + 4) ^ ssrc;
    uint32_t w2 = load32(session_salt + 8) ^ roc;
    uint16_t sw3 = (uint16_t)(((uint16_t)session_salt[12] << 8) | session_salt[13]);
    uint32_t w3 = (((uint32_t)(sw3 ^ seq)) << 16) | (block & 0xffffu);
    uint32_t kw[4];
    emk_aes128_encrypt_words(&aes, w0, w1, w2, w3, kw);
    store32(out, kw[0]);
    store32(out + 4, kw[1]);
    store32(out + 8, kw[2]);
    store32(out + 12, kw[3]);
}

static void xor_ks_copy(const emk_srtp_keys *k, uint32_t ssrc, uint32_t roc, uint16_t seq,
                        uint8_t *dst, const uint8_t *src, size_t n, uint32_t *pblock) {
    uint32_t w0 = k->salt_w[0];
    uint32_t w1 = k->salt_w[1] ^ ssrc;
    uint32_t w2 = k->salt_w[2] ^ roc;
    uint32_t w3_hi = ((uint32_t)(k->salt_w3 ^ seq)) << 16;
    uint32_t block = *pblock;
    uint32_t kw[4];

    while (n >= 16) {
        emk_aes128_encrypt_words(&k->aes, w0, w1, w2, w3_hi | (block & 0xffffu), kw);
        store32(dst, load32(src) ^ kw[0]);
        store32(dst + 4, load32(src + 4) ^ kw[1]);
        store32(dst + 8, load32(src + 8) ^ kw[2]);
        store32(dst + 12, load32(src + 12) ^ kw[3]);
        src += 16;
        dst += 16;
        n -= 16;
        block++;
    }
    if (n) {
        uint8_t ks[16];
        emk_aes128_encrypt_words(&k->aes, w0, w1, w2, w3_hi | (block & 0xffffu), kw);
        store32(ks, kw[0]);
        store32(ks + 4, kw[1]);
        store32(ks + 8, kw[2]);
        store32(ks + 12, kw[3]);
        for (size_t i = 0; i < n; i++) dst[i] = (uint8_t)(src[i] ^ ks[i]);
        block++;
    }
    *pblock = block;
}

static void xor_ks(const emk_srtp_keys *k, uint32_t ssrc, uint32_t roc, uint16_t seq,
                   uint8_t *p, size_t n) {
    uint32_t block = 0;
    xor_ks_copy(k, ssrc, roc, seq, p, p, n, &block);
}

static int rtp_off(const uint8_t *pkt, size_t len, size_t *off) {
    if (len < 12 || (pkt[0] & 0xc0) != 0x80) return -1;
    size_t o = 12u + (size_t)(pkt[0] & 0x0f) * 4u;
    if (o > len) return -1;
    if (pkt[0] & 0x10) {
        if (o + 4 > len) return -1;
        o += 4u + ((size_t)((pkt[o + 2] << 8) | pkt[o + 3]) * 4u);
        if (o > len) return -1;
    }
    *off = o;
    return 0;
}

static int ct_eq(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}

static uint32_t guess_roc(uint32_t roc, uint16_t s_l, uint16_t seq) {
    if (s_l < 32768) {
        if ((int)seq - (int)s_l > 32768) return roc - 1;
        return roc;
    }
    if ((int)s_l - 32768 > (int)seq) return roc + 1;
    return roc;
}

int emk_srtp_init(emk_srtp *ctx, const uint8_t master_key[16], const uint8_t master_salt[14], int srtcp) {
    memset(ctx, 0, sizeof *ctx);
    return emk_srtp_derive(master_key, master_salt, srtcp, &ctx->keys);
}

static void auth_tag(const emk_srtp *ctx, const uint8_t *pkt, size_t len, uint32_t roc, uint8_t tag[10]) {
    uint8_t rocbe[4];
    uint8_t mac[20];
    store32(rocbe, roc);
    emk_hmac_sha1_with_key(&ctx->keys.hmac, pkt, len, rocbe, 4, mac);
    memcpy(tag, mac, 10);
}

int emk_srtp_protect(emk_srtp *ctx, uint8_t *pkt, size_t *len, size_t cap) {
    size_t off = 0;
    if (!ctx || !pkt || !len || rtp_off(pkt, *len, &off) != 0) return EMK_ERR_PROTO;
    if (*len + 10 > cap) return EMK_ERR_FULL;
    uint16_t seq = (uint16_t)((pkt[2] << 8) | pkt[3]);
    uint32_t ssrc = load32(pkt + 8);
    if (!ctx->inited) {
        ctx->roc = 0;
        ctx->inited = 1;
    } else if (seq < ctx->s_l) {
        ctx->roc++;
    }
    ctx->s_l = seq;
    if (*len > off) xor_ks(&ctx->keys, ssrc, ctx->roc, seq, pkt + off, *len - off);
    auth_tag(ctx, pkt, *len, ctx->roc, pkt + *len);
    *len += 10;
    return EMK_OK;
}

int emk_srtp_protect_frag(emk_srtp *ctx, uint8_t *out_pkt, size_t cap,
                          const uint8_t hdr12[12],
                          const uint8_t *prefix, size_t prefix_len,
                          const uint8_t *pay, size_t pay_len,
                          size_t *out_len) {
    if (!ctx || !out_pkt || !hdr12 || !out_len || (hdr12[0] & 0xdfu) != 0x80u) return EMK_ERR_PROTO;
    size_t clen = 12u + prefix_len + pay_len;
    if (clen + 10u > cap) return EMK_ERR_FULL;

    memcpy(out_pkt, hdr12, 12);
    uint16_t seq = (uint16_t)(((uint16_t)hdr12[2] << 8) | hdr12[3]);
    uint32_t ssrc = load32(hdr12 + 8);
    if (!ctx->inited) {
        ctx->roc = 0;
        ctx->inited = 1;
    } else if (seq < ctx->s_l) {
        ctx->roc++;
    }
    ctx->s_l = seq;

    uint8_t *dst = out_pkt + 12;
    uint32_t block = 0;
    if (prefix_len) {
        size_t full = prefix_len & ~(size_t)15u;
        if (full) {
            xor_ks_copy(&ctx->keys, ssrc, ctx->roc, seq, dst, prefix, full, &block);
            dst += full;
            prefix += full;
            prefix_len -= full;
        }
        if (prefix_len) {
            uint32_t kw[4];
            uint8_t ks[16];
            uint32_t w3 = (((uint32_t)(ctx->keys.salt_w3 ^ seq)) << 16) | (block & 0xffffu);
            emk_aes128_encrypt_words(&ctx->keys.aes,
                                     ctx->keys.salt_w[0],
                                     ctx->keys.salt_w[1] ^ ssrc,
                                     ctx->keys.salt_w[2] ^ ctx->roc,
                                     w3, kw);
            store32(ks, kw[0]);
            store32(ks + 4, kw[1]);
            store32(ks + 8, kw[2]);
            store32(ks + 12, kw[3]);
            for (size_t i = 0; i < prefix_len; i++) dst[i] = (uint8_t)(prefix[i] ^ ks[i]);
            dst += prefix_len;
            size_t take = 16u - prefix_len;
            if (take > pay_len) take = pay_len;
            for (size_t i = 0; i < take; i++) dst[i] = (uint8_t)(pay[i] ^ ks[prefix_len + i]);
            dst += take;
            pay += take;
            pay_len -= take;
            block++;
        }
    }
    if (pay_len) xor_ks_copy(&ctx->keys, ssrc, ctx->roc, seq, dst, pay, pay_len, &block);

    auth_tag(ctx, out_pkt, clen, ctx->roc, out_pkt + clen);
    *out_len = clen + 10u;
    return EMK_OK;
}

int emk_srtp_unprotect(emk_srtp *ctx, uint8_t *pkt, size_t *len) {
    if (!ctx || !pkt || !len || *len < 12 + 10) return EMK_ERR_PROTO;
    size_t clen = *len - 10;
    size_t off = 0;
    if (rtp_off(pkt, clen, &off) != 0) return EMK_ERR_PROTO;
    uint16_t seq = (uint16_t)((pkt[2] << 8) | pkt[3]);
    uint32_t ssrc = load32(pkt + 8);
    uint32_t roc = ctx->inited ? guess_roc(ctx->roc, ctx->s_l, seq) : 0;
    uint8_t tag[10], expect[10];
    memcpy(expect, pkt + clen, 10);
    auth_tag(ctx, pkt, clen, roc, tag);
    if (!ct_eq(tag, expect, 10)) return EMK_ERR_AUTH;
    if (clen > off) xor_ks(&ctx->keys, ssrc, roc, seq, pkt + off, clen - off);
    if (!ctx->inited) {
        ctx->inited = 1;
        ctx->roc = 0;
        ctx->s_l = seq;
        ctx->replay = 1;
    } else {
        uint64_t index = ((uint64_t)roc << 16) | seq;
        uint64_t high = ((uint64_t)ctx->roc << 16) | ctx->s_l;
        int64_t delta = (int64_t)index - (int64_t)high;
        if (delta > 0) {
            if (delta >= 64) ctx->replay = 0;
            else ctx->replay <<= (unsigned)delta;
            ctx->replay |= 1;
            ctx->roc = roc;
            ctx->s_l = seq;
        } else if (delta < -63) {
            return EMK_ERR_PROTO;
        } else {
            uint64_t bit = 1ull << (unsigned)(-delta);
            if (ctx->replay & bit) return EMK_ERR_PROTO;
            ctx->replay |= bit;
        }
    }
    *len = clen;
    return EMK_OK;
}

int emk_srtcp_unprotect(emk_srtp *ctx, uint8_t *pkt, size_t *len) {
    if (!ctx || !pkt || !len || *len < 8 + 4 + 10) return EMK_ERR_PROTO;
    size_t n = *len;
    uint32_t word = load32(pkt + n - 14);
    int encrypt = (word & 0x80000000u) != 0;
    uint32_t index = word & 0x7fffffffu;
    uint8_t mac[20];
    emk_hmac_sha1_with_key(&ctx->keys.hmac, pkt, n - 10, NULL, 0, mac);
    if (!ct_eq(mac, pkt + n - 10, 10)) return EMK_ERR_AUTH;
    if (ctx->inited && index <= ctx->roc) return EMK_ERR_PROTO;
    if (encrypt) {
        uint32_t ssrc = load32(pkt + 4);
        size_t enc_len = n - 10 - 4 - 8;
        xor_ks(&ctx->keys, ssrc, index >> 16, (uint16_t)index, pkt + 8, enc_len);
    }
    ctx->inited = 1;
    ctx->roc = index;
    *len = n - 10 - 4;
    return EMK_OK;
}
