#include "internal.h"

int emk_stun_is(const uint8_t *pkt, size_t len) {
    if (!pkt || len < 20) return 0;
    if (pkt[0] & 0xc0) return 0;
    uint32_t cookie = ((uint32_t)pkt[4] << 24) | ((uint32_t)pkt[5] << 16) |
                      ((uint32_t)pkt[6] << 8) | pkt[7];
    return cookie == 0x2112a442u;
}

static int ct_eq(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}

int emk_stun_binding_request(const uint8_t *pkt, size_t len, const char *local_ufrag,
                             const char *local_pwd, uint8_t txid[12], int *use_candidate) {
    if (!emk_stun_is(pkt, len) || !local_pwd || !txid) return EMK_ERR_PROTO;
    if (((pkt[0] << 8) | pkt[1]) != 0x0001) return EMK_ERR_PROTO;
    uint16_t mlen = (uint16_t)((pkt[2] << 8) | pkt[3]);
    if ((size_t)mlen + 20 > len) return EMK_ERR_PROTO;
    memcpy(txid, pkt + 8, 12);
    if (use_candidate) *use_candidate = 0;
    size_t p = 20;
    size_t end = 20u + mlen;
    size_t mi = 0;
    int have_user = 0;
    char user[256];
    user[0] = 0;
    while (p + 4 <= end) {
        uint16_t at = (uint16_t)((pkt[p] << 8) | pkt[p + 1]);
        uint16_t al = (uint16_t)((pkt[p + 2] << 8) | pkt[p + 3]);
        size_t padded = ((size_t)al + 3u) & ~3u;
        if (p + 4 + padded > end) return EMK_ERR_PROTO;
        if (at == 0x0006 && al < sizeof user) {
            memcpy(user, pkt + p + 4, al);
            user[al] = 0;
            have_user = 1;
        } else if (at == 0x0008 && al == 20) {
            mi = p;
        } else if (at == 0x0025 && use_candidate) {
            *use_candidate = 1;
        } else if (at == 0x8028 && al == 4) {
            uint8_t tmp[1500];
            if (p > sizeof tmp) return EMK_ERR_PROTO;
            memcpy(tmp, pkt, p);
            uint16_t adj = (uint16_t)((p - 20) + 8);
            tmp[2] = (uint8_t)(adj >> 8);
            tmp[3] = (uint8_t)adj;
            uint32_t crc = emk_crc32_ieee(tmp, p) ^ 0x5354554eu;
            uint32_t got = ((uint32_t)pkt[p + 4] << 24) | ((uint32_t)pkt[p + 5] << 16) |
                           ((uint32_t)pkt[p + 6] << 8) | pkt[p + 7];
            if (crc != got) return EMK_ERR_AUTH;
        }
        p += 4 + padded;
    }
    if (!mi) return EMK_ERR_AUTH;
    if (local_ufrag && local_ufrag[0]) {
        size_t ul = strlen(local_ufrag);
        if (!have_user || strlen(user) < ul + 1 || memcmp(user, local_ufrag, ul) != 0 || user[ul] != ':')
            return EMK_ERR_AUTH;
    }
    uint8_t tmp[1500];
    if (mi > sizeof tmp) return EMK_ERR_PROTO;
    memcpy(tmp, pkt, mi);
    uint16_t adj = (uint16_t)((mi - 20) + 24);
    tmp[2] = (uint8_t)(adj >> 8);
    tmp[3] = (uint8_t)adj;
    uint8_t mac[20];
    emk_hmac_sha1((const uint8_t *)local_pwd, strlen(local_pwd), tmp, mi, mac);
    if (!ct_eq(mac, pkt + mi + 4, 20)) return EMK_ERR_AUTH;
    return EMK_OK;
}

int emk_stun_binding_response(uint8_t *out, size_t cap, const uint8_t txid[12],
                              uint32_t addr_be, uint16_t port, const char *local_pwd) {
    if (!out || cap < 64 || !txid || !local_pwd) return EMK_ERR_PARAM;
    memset(out, 0, 20);
    out[0] = 0x01;
    out[1] = 0x01;
    out[4] = 0x21;
    out[5] = 0x12;
    out[6] = 0xa4;
    out[7] = 0x42;
    memcpy(out + 8, txid, 12);
    size_t n = 20;
    out[n] = 0x00;
    out[n + 1] = 0x20;
    out[n + 2] = 0;
    out[n + 3] = 8;
    out[n + 4] = 0;
    out[n + 5] = 0x01;
    uint16_t xport = (uint16_t)(port ^ 0x2112);
    out[n + 6] = (uint8_t)(xport >> 8);
    out[n + 7] = (uint8_t)xport;
    uint32_t ip = ntohl(addr_be) ^ 0x2112a442u;
    out[n + 8] = (uint8_t)(ip >> 24);
    out[n + 9] = (uint8_t)(ip >> 16);
    out[n + 10] = (uint8_t)(ip >> 8);
    out[n + 11] = (uint8_t)ip;
    n += 12;
    uint16_t body_for_mac = (uint16_t)((n - 20) + 24);
    out[2] = (uint8_t)(body_for_mac >> 8);
    out[3] = (uint8_t)body_for_mac;
    uint8_t mac[20];
    emk_hmac_sha1((const uint8_t *)local_pwd, strlen(local_pwd), out, n, mac);
    out[n] = 0x00;
    out[n + 1] = 0x08;
    out[n + 2] = 0;
    out[n + 3] = 20;
    memcpy(out + n + 4, mac, 20);
    n += 24;
    uint16_t body_for_fp = (uint16_t)((n - 20) + 8);
    out[2] = (uint8_t)(body_for_fp >> 8);
    out[3] = (uint8_t)body_for_fp;
    uint32_t crc = emk_crc32_ieee(out, n) ^ 0x5354554eu;
    out[n] = 0x80;
    out[n + 1] = 0x28;
    out[n + 2] = 0;
    out[n + 3] = 4;
    out[n + 4] = (uint8_t)(crc >> 24);
    out[n + 5] = (uint8_t)(crc >> 16);
    out[n + 6] = (uint8_t)(crc >> 8);
    out[n + 7] = (uint8_t)crc;
    n += 8;
    if (n > cap) return EMK_ERR_FULL;
    return (int)n;
}
