#include "internal.h"

/* ---- MD5 (RFC 1321) ---- */

static uint32_t md5_rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void md5_block(uint32_t st[4], const uint8_t block[64]) {
    static const uint32_t T[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391
    };
    static const uint8_t S[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
    };
    uint32_t M[16];
    for (int i = 0; i < 16; i++) {
        M[i] = (uint32_t)block[i * 4] | ((uint32_t)block[i * 4 + 1] << 8) |
               ((uint32_t)block[i * 4 + 2] << 16) | ((uint32_t)block[i * 4 + 3] << 24);
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f, g;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = (uint32_t)i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (uint32_t)((5 * i + 1) & 15);
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (uint32_t)((3 * i + 5) & 15);
        } else {
            f = c ^ (b | ~d);
            g = (uint32_t)((7 * i) & 15);
        }
        uint32_t tmp = d;
        d = c;
        c = b;
        b = b + md5_rol(a + f + T[i] + M[g], S[i]);
        a = tmp;
    }
    st[0] += a;
    st[1] += b;
    st[2] += c;
    st[3] += d;
}

void emk_md5(const uint8_t *data, size_t len, uint8_t out[16]) {
    uint32_t st[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    uint8_t block[64];
    size_t off = 0;
    while (len - off >= 64) {
        md5_block(st, data + off);
        off += 64;
    }
    size_t rem = len - off;
    memset(block, 0, 64);
    if (rem) memcpy(block, data + off, rem);
    block[rem] = 0x80;
    if (rem >= 56) {
        md5_block(st, block);
        memset(block, 0, 64);
    }
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) block[56 + i] = (uint8_t)(bits >> (8 * i));
    md5_block(st, block);
    for (int i = 0; i < 4; i++) {
        out[i * 4] = (uint8_t)st[i];
        out[i * 4 + 1] = (uint8_t)(st[i] >> 8);
        out[i * 4 + 2] = (uint8_t)(st[i] >> 16);
        out[i * 4 + 3] = (uint8_t)(st[i] >> 24);
    }
}

/* ---- SHA-1 ---- */

static uint32_t sha_rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
static uint32_t rdbe32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void wrbe32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void sha1_block(uint32_t st[5], const uint8_t block[64]) {
    uint32_t w[16];
    for (int i = 0; i < 16; i++) w[i] = rdbe32(block + i * 4);
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3], e = st[4];

#define SHA1_W(i) (w[(i) & 15] = sha_rol(w[((i) - 3) & 15] ^ w[((i) - 8) & 15] ^ w[((i) - 14) & 15] ^ w[(i) & 15], 1))
#define SHA1_F0(x, y, z) ((z) ^ ((x) & ((y) ^ (z))))
#define SHA1_F1(x, y, z) ((x) ^ (y) ^ (z))
#define SHA1_F2(x, y, z) (((x) & (y)) | ((z) & ((x) ^ (y))))
#define SHA1_R0(v, w0, x, y, z, i) do { (z) += sha_rol((v), 5) + SHA1_F0(w0, x, y) + 0x5A827999u + w[i]; (w0) = sha_rol((w0), 30); } while (0)
#define SHA1_R1(v, w0, x, y, z, i) do { (z) += sha_rol((v), 5) + SHA1_F0(w0, x, y) + 0x5A827999u + SHA1_W(i); (w0) = sha_rol((w0), 30); } while (0)
#define SHA1_R2(v, w0, x, y, z, i) do { (z) += sha_rol((v), 5) + SHA1_F1(w0, x, y) + 0x6ED9EBA1u + SHA1_W(i); (w0) = sha_rol((w0), 30); } while (0)
#define SHA1_R3(v, w0, x, y, z, i) do { (z) += sha_rol((v), 5) + SHA1_F2(w0, x, y) + 0x8F1BBCDCu + SHA1_W(i); (w0) = sha_rol((w0), 30); } while (0)
#define SHA1_R4(v, w0, x, y, z, i) do { (z) += sha_rol((v), 5) + SHA1_F1(w0, x, y) + 0xCA62C1D6u + SHA1_W(i); (w0) = sha_rol((w0), 30); } while (0)

    SHA1_R0(a, b, c, d, e,  0); SHA1_R0(e, a, b, c, d,  1); SHA1_R0(d, e, a, b, c,  2); SHA1_R0(c, d, e, a, b,  3); SHA1_R0(b, c, d, e, a,  4);
    SHA1_R0(a, b, c, d, e,  5); SHA1_R0(e, a, b, c, d,  6); SHA1_R0(d, e, a, b, c,  7); SHA1_R0(c, d, e, a, b,  8); SHA1_R0(b, c, d, e, a,  9);
    SHA1_R0(a, b, c, d, e, 10); SHA1_R0(e, a, b, c, d, 11); SHA1_R0(d, e, a, b, c, 12); SHA1_R0(c, d, e, a, b, 13); SHA1_R0(b, c, d, e, a, 14);
    SHA1_R0(a, b, c, d, e, 15); SHA1_R1(e, a, b, c, d, 16); SHA1_R1(d, e, a, b, c, 17); SHA1_R1(c, d, e, a, b, 18); SHA1_R1(b, c, d, e, a, 19);

    SHA1_R2(a, b, c, d, e, 20); SHA1_R2(e, a, b, c, d, 21); SHA1_R2(d, e, a, b, c, 22); SHA1_R2(c, d, e, a, b, 23); SHA1_R2(b, c, d, e, a, 24);
    SHA1_R2(a, b, c, d, e, 25); SHA1_R2(e, a, b, c, d, 26); SHA1_R2(d, e, a, b, c, 27); SHA1_R2(c, d, e, a, b, 28); SHA1_R2(b, c, d, e, a, 29);
    SHA1_R2(a, b, c, d, e, 30); SHA1_R2(e, a, b, c, d, 31); SHA1_R2(d, e, a, b, c, 32); SHA1_R2(c, d, e, a, b, 33); SHA1_R2(b, c, d, e, a, 34);
    SHA1_R2(a, b, c, d, e, 35); SHA1_R2(e, a, b, c, d, 36); SHA1_R2(d, e, a, b, c, 37); SHA1_R2(c, d, e, a, b, 38); SHA1_R2(b, c, d, e, a, 39);

    SHA1_R3(a, b, c, d, e, 40); SHA1_R3(e, a, b, c, d, 41); SHA1_R3(d, e, a, b, c, 42); SHA1_R3(c, d, e, a, b, 43); SHA1_R3(b, c, d, e, a, 44);
    SHA1_R3(a, b, c, d, e, 45); SHA1_R3(e, a, b, c, d, 46); SHA1_R3(d, e, a, b, c, 47); SHA1_R3(c, d, e, a, b, 48); SHA1_R3(b, c, d, e, a, 49);
    SHA1_R3(a, b, c, d, e, 50); SHA1_R3(e, a, b, c, d, 51); SHA1_R3(d, e, a, b, c, 52); SHA1_R3(c, d, e, a, b, 53); SHA1_R3(b, c, d, e, a, 54);
    SHA1_R3(a, b, c, d, e, 55); SHA1_R3(e, a, b, c, d, 56); SHA1_R3(d, e, a, b, c, 57); SHA1_R3(c, d, e, a, b, 58); SHA1_R3(b, c, d, e, a, 59);

    SHA1_R4(a, b, c, d, e, 60); SHA1_R4(e, a, b, c, d, 61); SHA1_R4(d, e, a, b, c, 62); SHA1_R4(c, d, e, a, b, 63); SHA1_R4(b, c, d, e, a, 64);
    SHA1_R4(a, b, c, d, e, 65); SHA1_R4(e, a, b, c, d, 66); SHA1_R4(d, e, a, b, c, 67); SHA1_R4(c, d, e, a, b, 68); SHA1_R4(b, c, d, e, a, 69);
    SHA1_R4(a, b, c, d, e, 70); SHA1_R4(e, a, b, c, d, 71); SHA1_R4(d, e, a, b, c, 72); SHA1_R4(c, d, e, a, b, 73); SHA1_R4(b, c, d, e, a, 74);
    SHA1_R4(a, b, c, d, e, 75); SHA1_R4(e, a, b, c, d, 76); SHA1_R4(d, e, a, b, c, 77); SHA1_R4(c, d, e, a, b, 78); SHA1_R4(b, c, d, e, a, 79);

#undef SHA1_W
#undef SHA1_F0
#undef SHA1_F1
#undef SHA1_F2
#undef SHA1_R0
#undef SHA1_R1
#undef SHA1_R2
#undef SHA1_R3
#undef SHA1_R4

    st[0] += a;
    st[1] += b;
    st[2] += c;
    st[3] += d;
    st[4] += e;
}

typedef struct emk_sha1_ctx {
    uint32_t st[5];
    uint8_t block[64];
    size_t n;
    uint64_t bits;
} emk_sha1_ctx;

static void sha1_init(emk_sha1_ctx *c) {
    c->st[0] = 0x67452301u;
    c->st[1] = 0xEFCDAB89u;
    c->st[2] = 0x98BADCFEu;
    c->st[3] = 0x10325476u;
    c->st[4] = 0xC3D2E1F0u;
    c->n = 0;
    c->bits = 0;
}

static void sha1_update(emk_sha1_ctx *c, const uint8_t *data, size_t len) {
    if (!len) return;
    c->bits += (uint64_t)len * 8;
    if (c->n) {
        size_t room = 64 - c->n;
        if (len < room) {
            memcpy(c->block + c->n, data, len);
            c->n += len;
            return;
        }
        memcpy(c->block + c->n, data, room);
        sha1_block(c->st, c->block);
        c->n = 0;
        data += room;
        len -= room;
    }
    while (len >= 64) {
        sha1_block(c->st, data);
        data += 64;
        len -= 64;
    }
    if (len) {
        memcpy(c->block, data, len);
        c->n = len;
    }
}

static void sha1_final(emk_sha1_ctx *c, uint8_t out[20]) {
    c->block[c->n++] = 0x80;
    if (c->n > 56) {
        memset(c->block + c->n, 0, 64 - c->n);
        sha1_block(c->st, c->block);
        c->n = 0;
    }
    if (c->n < 56) memset(c->block + c->n, 0, 56 - c->n);
    wrbe32(c->block + 56, (uint32_t)(c->bits >> 32));
    wrbe32(c->block + 60, (uint32_t)c->bits);
    sha1_block(c->st, c->block);
    for (int i = 0; i < 5; i++) wrbe32(out + i * 4, c->st[i]);
}

void emk_sha1(const uint8_t *data, size_t len, uint8_t out[20]) {
    emk_sha1_ctx c;
    sha1_init(&c);
    sha1_update(&c, data, len);
    sha1_final(&c, out);
}

void emk_hmac_sha1_init_key(emk_hmac_sha1_key *hk, const uint8_t *key, size_t key_len) {
    uint8_t k[64], pad[64];
    memset(k, 0, 64);
    if (key_len > 64) emk_sha1(key, key_len, k);
    else if (key_len) memcpy(k, key, key_len);

    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x36u);
    hk->istate[0] = 0x67452301u;
    hk->istate[1] = 0xEFCDAB89u;
    hk->istate[2] = 0x98BADCFEu;
    hk->istate[3] = 0x10325476u;
    hk->istate[4] = 0xC3D2E1F0u;
    sha1_block(hk->istate, pad);

    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x5cu);
    hk->ostate[0] = 0x67452301u;
    hk->ostate[1] = 0xEFCDAB89u;
    hk->ostate[2] = 0x98BADCFEu;
    hk->ostate[3] = 0x10325476u;
    hk->ostate[4] = 0xC3D2E1F0u;
    sha1_block(hk->ostate, pad);
}

void emk_hmac_sha1_with_key(const emk_hmac_sha1_key *hk,
                            const uint8_t *a, size_t alen,
                            const uint8_t *b, size_t blen,
                            uint8_t out[20]) {
    emk_sha1_ctx c;
    c.st[0] = hk->istate[0];
    c.st[1] = hk->istate[1];
    c.st[2] = hk->istate[2];
    c.st[3] = hk->istate[3];
    c.st[4] = hk->istate[4];
    c.n = 0;
    c.bits = 512;
    if (alen) sha1_update(&c, a, alen);
    if (blen) sha1_update(&c, b, blen);

    uint8_t oblock[64];
    sha1_final(&c, oblock);
    oblock[20] = 0x80u;
    memset(oblock + 21, 0, 41);
    oblock[62] = 0x02u;
    oblock[63] = 0xa0u;

    uint32_t ost[5] = {
        hk->ostate[0], hk->ostate[1], hk->ostate[2], hk->ostate[3], hk->ostate[4]
    };
    sha1_block(ost, oblock);
    for (int i = 0; i < 5; i++) wrbe32(out + i * 4, ost[i]);
}

void emk_hmac_sha1(const uint8_t *key, size_t key_len,
                   const uint8_t *data, size_t len, uint8_t out[20]) {
    emk_hmac_sha1_key hk;
    emk_hmac_sha1_init_key(&hk, key, key_len);
    emk_hmac_sha1_with_key(&hk, data, len, NULL, 0, out);
}

void emk_hmac_sha1_2(const uint8_t *key, size_t key_len,
                     const uint8_t *a, size_t alen,
                     const uint8_t *b, size_t blen,
                     uint8_t out[20]) {
    emk_hmac_sha1_key hk;
    emk_hmac_sha1_init_key(&hk, key, key_len);
    emk_hmac_sha1_with_key(&hk, a, alen, b, blen, out);
}

/* ---- SHA-256 ---- */

static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(uint32_t st[8], const uint8_t block[64]) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    };
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = rdbe32(block + i * 4);
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3], e = st[4], f = st[5], g = st[6], h = st[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    st[0] += a;
    st[1] += b;
    st[2] += c;
    st[3] += d;
    st[4] += e;
    st[5] += f;
    st[6] += g;
    st[7] += h;
}

void emk_sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    uint32_t st[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                      0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    uint8_t block[64];
    size_t off = 0;
    while (len - off >= 64) {
        sha256_block(st, data + off);
        off += 64;
    }
    size_t rem = len - off;
    memset(block, 0, 64);
    if (rem) memcpy(block, data + off, rem);
    block[rem] = 0x80;
    if (rem >= 56) {
        sha256_block(st, block);
        memset(block, 0, 64);
    }
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) block[56 + i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_block(st, block);
    for (int i = 0; i < 8; i++) wrbe32(out + i * 4, st[i]);
}

/* ---- AES-128 (pre-expanded round keys + 32-bit T-table with barrel shifts) ---- */

static const uint8_t SB[256] = {
    0x63u, 0x7cu, 0x77u, 0x7bu, 0xf2u, 0x6bu, 0x6fu, 0xc5u, 0x30u, 0x01u, 0x67u, 0x2bu, 0xfeu, 0xd7u, 0xabu, 0x76u,
    0xcau, 0x82u, 0xc9u, 0x7du, 0xfau, 0x59u, 0x47u, 0xf0u, 0xadu, 0xd4u, 0xa2u, 0xafu, 0x9cu, 0xa4u, 0x72u, 0xc0u,
    0xb7u, 0xfdu, 0x93u, 0x26u, 0x36u, 0x3fu, 0xf7u, 0xccu, 0x34u, 0xa5u, 0xe5u, 0xf1u, 0x71u, 0xd8u, 0x31u, 0x15u,
    0x04u, 0xc7u, 0x23u, 0xc3u, 0x18u, 0x96u, 0x05u, 0x9au, 0x07u, 0x12u, 0x80u, 0xe2u, 0xebu, 0x27u, 0xb2u, 0x75u,
    0x09u, 0x83u, 0x2cu, 0x1au, 0x1bu, 0x6eu, 0x5au, 0xa0u, 0x52u, 0x3bu, 0xd6u, 0xb3u, 0x29u, 0xe3u, 0x2fu, 0x84u,
    0x53u, 0xd1u, 0x00u, 0xedu, 0x20u, 0xfcu, 0xb1u, 0x5bu, 0x6au, 0xcbu, 0xbeu, 0x39u, 0x4au, 0x4cu, 0x58u, 0xcfu,
    0xd0u, 0xefu, 0xaau, 0xfbu, 0x43u, 0x4du, 0x33u, 0x85u, 0x45u, 0xf9u, 0x02u, 0x7fu, 0x50u, 0x3cu, 0x9fu, 0xa8u,
    0x51u, 0xa3u, 0x40u, 0x8fu, 0x92u, 0x9du, 0x38u, 0xf5u, 0xbcu, 0xb6u, 0xdau, 0x21u, 0x10u, 0xffu, 0xf3u, 0xd2u,
    0xcdu, 0x0cu, 0x13u, 0xecu, 0x5fu, 0x97u, 0x44u, 0x17u, 0xc4u, 0xa7u, 0x7eu, 0x3du, 0x64u, 0x5du, 0x19u, 0x73u,
    0x60u, 0x81u, 0x4fu, 0xdcu, 0x22u, 0x2au, 0x90u, 0x88u, 0x46u, 0xeeu, 0xb8u, 0x14u, 0xdeu, 0x5eu, 0x0bu, 0xdbu,
    0xe0u, 0x32u, 0x3au, 0x0au, 0x49u, 0x06u, 0x24u, 0x5cu, 0xc2u, 0xd3u, 0xacu, 0x62u, 0x91u, 0x95u, 0xe4u, 0x79u,
    0xe7u, 0xc8u, 0x37u, 0x6du, 0x8du, 0xd5u, 0x4eu, 0xa9u, 0x6cu, 0x56u, 0xf4u, 0xeau, 0x65u, 0x7au, 0xaeu, 0x08u,
    0xbau, 0x78u, 0x25u, 0x2eu, 0x1cu, 0xa6u, 0xb4u, 0xc6u, 0xe8u, 0xddu, 0x74u, 0x1fu, 0x4bu, 0xbdu, 0x8bu, 0x8au,
    0x70u, 0x3eu, 0xb5u, 0x66u, 0x48u, 0x03u, 0xf6u, 0x0eu, 0x61u, 0x35u, 0x57u, 0xb9u, 0x86u, 0xc1u, 0x1du, 0x9eu,
    0xe1u, 0xf8u, 0x98u, 0x11u, 0x69u, 0xd9u, 0x8eu, 0x94u, 0x9bu, 0x1eu, 0x87u, 0xe9u, 0xceu, 0x55u, 0x28u, 0xdfu,
    0x8cu, 0xa1u, 0x89u, 0x0du, 0xbfu, 0xe6u, 0x42u, 0x68u, 0x41u, 0x99u, 0x2du, 0x0fu, 0xb0u, 0x54u, 0xbbu, 0x16u
};

static const uint32_t TE0[256] = {
    0xc66363a5u, 0xf87c7c84u, 0xee777799u, 0xf67b7b8du, 0xfff2f20du, 0xd66b6bbdu, 0xde6f6fb1u, 0x91c5c554u,
    0x60303050u, 0x02010103u, 0xce6767a9u, 0x562b2b7du, 0xe7fefe19u, 0xb5d7d762u, 0x4dababe6u, 0xec76769au,
    0x8fcaca45u, 0x1f82829du, 0x89c9c940u, 0xfa7d7d87u, 0xeffafa15u, 0xb25959ebu, 0x8e4747c9u, 0xfbf0f00bu,
    0x41adadecu, 0xb3d4d467u, 0x5fa2a2fdu, 0x45afafeau, 0x239c9cbfu, 0x53a4a4f7u, 0xe4727296u, 0x9bc0c05bu,
    0x75b7b7c2u, 0xe1fdfd1cu, 0x3d9393aeu, 0x4c26266au, 0x6c36365au, 0x7e3f3f41u, 0xf5f7f702u, 0x83cccc4fu,
    0x6834345cu, 0x51a5a5f4u, 0xd1e5e534u, 0xf9f1f108u, 0xe2717193u, 0xabd8d873u, 0x62313153u, 0x2a15153fu,
    0x0804040cu, 0x95c7c752u, 0x46232365u, 0x9dc3c35eu, 0x30181828u, 0x379696a1u, 0x0a05050fu, 0x2f9a9ab5u,
    0x0e070709u, 0x24121236u, 0x1b80809bu, 0xdfe2e23du, 0xcdebeb26u, 0x4e272769u, 0x7fb2b2cdu, 0xea75759fu,
    0x1209091bu, 0x1d83839eu, 0x582c2c74u, 0x341a1a2eu, 0x361b1b2du, 0xdc6e6eb2u, 0xb45a5aeeu, 0x5ba0a0fbu,
    0xa45252f6u, 0x763b3b4du, 0xb7d6d661u, 0x7db3b3ceu, 0x5229297bu, 0xdde3e33eu, 0x5e2f2f71u, 0x13848497u,
    0xa65353f5u, 0xb9d1d168u, 0x00000000u, 0xc1eded2cu, 0x40202060u, 0xe3fcfc1fu, 0x79b1b1c8u, 0xb65b5bedu,
    0xd46a6abeu, 0x8dcbcb46u, 0x67bebed9u, 0x7239394bu, 0x944a4adeu, 0x984c4cd4u, 0xb05858e8u, 0x85cfcf4au,
    0xbbd0d06bu, 0xc5efef2au, 0x4faaaae5u, 0xedfbfb16u, 0x864343c5u, 0x9a4d4dd7u, 0x66333355u, 0x11858594u,
    0x8a4545cfu, 0xe9f9f910u, 0x04020206u, 0xfe7f7f81u, 0xa05050f0u, 0x783c3c44u, 0x259f9fbau, 0x4ba8a8e3u,
    0xa25151f3u, 0x5da3a3feu, 0x804040c0u, 0x058f8f8au, 0x3f9292adu, 0x219d9dbcu, 0x70383848u, 0xf1f5f504u,
    0x63bcbcdfu, 0x77b6b6c1u, 0xafdada75u, 0x42212163u, 0x20101030u, 0xe5ffff1au, 0xfdf3f30eu, 0xbfd2d26du,
    0x81cdcd4cu, 0x180c0c14u, 0x26131335u, 0xc3ecec2fu, 0xbe5f5fe1u, 0x359797a2u, 0x884444ccu, 0x2e171739u,
    0x93c4c457u, 0x55a7a7f2u, 0xfc7e7e82u, 0x7a3d3d47u, 0xc86464acu, 0xba5d5de7u, 0x3219192bu, 0xe6737395u,
    0xc06060a0u, 0x19818198u, 0x9e4f4fd1u, 0xa3dcdc7fu, 0x44222266u, 0x542a2a7eu, 0x3b9090abu, 0x0b888883u,
    0x8c4646cau, 0xc7eeee29u, 0x6bb8b8d3u, 0x2814143cu, 0xa7dede79u, 0xbc5e5ee2u, 0x160b0b1du, 0xaddbdb76u,
    0xdbe0e03bu, 0x64323256u, 0x743a3a4eu, 0x140a0a1eu, 0x924949dbu, 0x0c06060au, 0x4824246cu, 0xb85c5ce4u,
    0x9fc2c25du, 0xbdd3d36eu, 0x43acacefu, 0xc46262a6u, 0x399191a8u, 0x319595a4u, 0xd3e4e437u, 0xf279798bu,
    0xd5e7e732u, 0x8bc8c843u, 0x6e373759u, 0xda6d6db7u, 0x018d8d8cu, 0xb1d5d564u, 0x9c4e4ed2u, 0x49a9a9e0u,
    0xd86c6cb4u, 0xac5656fau, 0xf3f4f407u, 0xcfeaea25u, 0xca6565afu, 0xf47a7a8eu, 0x47aeaee9u, 0x10080818u,
    0x6fbabad5u, 0xf0787888u, 0x4a25256fu, 0x5c2e2e72u, 0x381c1c24u, 0x57a6a6f1u, 0x73b4b4c7u, 0x97c6c651u,
    0xcbe8e823u, 0xa1dddd7cu, 0xe874749cu, 0x3e1f1f21u, 0x964b4bddu, 0x61bdbddcu, 0x0d8b8b86u, 0x0f8a8a85u,
    0xe0707090u, 0x7c3e3e42u, 0x71b5b5c4u, 0xcc6666aau, 0x904848d8u, 0x06030305u, 0xf7f6f601u, 0x1c0e0e12u,
    0xc26161a3u, 0x6a35355fu, 0xae5757f9u, 0x69b9b9d0u, 0x17868691u, 0x99c1c158u, 0x3a1d1d27u, 0x279e9eb9u,
    0xd9e1e138u, 0xebf8f813u, 0x2b9898b3u, 0x22111133u, 0xd26969bbu, 0xa9d9d970u, 0x078e8e89u, 0x339494a7u,
    0x2d9b9bb6u, 0x3c1e1e22u, 0x15878792u, 0xc9e9e920u, 0x87cece49u, 0xaa5555ffu, 0x50282878u, 0xa5dfdf7au,
    0x038c8c8fu, 0x59a1a1f8u, 0x09898980u, 0x1a0d0d17u, 0x65bfbfdau, 0xd7e6e631u, 0x844242c6u, 0xd06868b8u,
    0x824141c3u, 0x299999b0u, 0x5a2d2d77u, 0x1e0f0f11u, 0x7bb0b0cbu, 0xa85454fcu, 0x6dbbbbd6u, 0x2c16163au
};

void emk_aes128_init(emk_aes128 *ctx, const uint8_t key[16]) {
    static const uint8_t Rcon[10] = {0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u, 0x1bu, 0x36u};
    uint32_t *rk = ctx->rk;
    rk[0] = rdbe32(key);
    rk[1] = rdbe32(key + 4);
    rk[2] = rdbe32(key + 8);
    rk[3] = rdbe32(key + 12);
    for (int i = 0; i < 10; i++, rk += 4) {
        uint32_t t = rk[3];
        t = ((uint32_t)SB[(t >> 16) & 0xffu] << 24) |
            ((uint32_t)SB[(t >> 8) & 0xffu] << 16) |
            ((uint32_t)SB[t & 0xffu] << 8) |
            (uint32_t)SB[t >> 24];
        rk[4] = rk[0] ^ t ^ ((uint32_t)Rcon[i] << 24);
        rk[5] = rk[1] ^ rk[4];
        rk[6] = rk[2] ^ rk[5];
        rk[7] = rk[3] ^ rk[6];
    }
}

void emk_aes128_encrypt_words(const emk_aes128 *ctx,
                              uint32_t s0, uint32_t s1, uint32_t s2, uint32_t s3,
                              uint32_t out[4]) {
    const uint32_t *rk = ctx->rk;
    uint32_t t0, t1, t2, t3;
    s0 ^= rk[0];
    s1 ^= rk[1];
    s2 ^= rk[2];
    s3 ^= rk[3];

#define AES_ROUND(d0, d1, d2, d3, a0, a1, a2, a3, k) do { \
    (d0) = TE0[(a0) >> 24] ^ rotr(TE0[((a1) >> 16) & 0xffu], 8) ^ rotr(TE0[((a2) >> 8) & 0xffu], 16) ^ rotr(TE0[(a3) & 0xffu], 24) ^ rk[(k) + 0]; \
    (d1) = TE0[(a1) >> 24] ^ rotr(TE0[((a2) >> 16) & 0xffu], 8) ^ rotr(TE0[((a3) >> 8) & 0xffu], 16) ^ rotr(TE0[(a0) & 0xffu], 24) ^ rk[(k) + 1]; \
    (d2) = TE0[(a2) >> 24] ^ rotr(TE0[((a3) >> 16) & 0xffu], 8) ^ rotr(TE0[((a0) >> 8) & 0xffu], 16) ^ rotr(TE0[(a1) & 0xffu], 24) ^ rk[(k) + 2]; \
    (d3) = TE0[(a3) >> 24] ^ rotr(TE0[((a0) >> 16) & 0xffu], 8) ^ rotr(TE0[((a1) >> 8) & 0xffu], 16) ^ rotr(TE0[(a2) & 0xffu], 24) ^ rk[(k) + 3]; \
} while (0)

    AES_ROUND(t0, t1, t2, t3, s0, s1, s2, s3,  4);
    AES_ROUND(s0, s1, s2, s3, t0, t1, t2, t3,  8);
    AES_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, 12);
    AES_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, 16);
    AES_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, 20);
    AES_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, 24);
    AES_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, 28);
    AES_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, 32);
    AES_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, 36);

#undef AES_ROUND

    out[0] = (((uint32_t)SB[t0 >> 24] << 24) | ((uint32_t)SB[(t1 >> 16) & 0xffu] << 16) |
              ((uint32_t)SB[(t2 >> 8) & 0xffu] << 8) | (uint32_t)SB[t3 & 0xffu]) ^ rk[40];
    out[1] = (((uint32_t)SB[t1 >> 24] << 24) | ((uint32_t)SB[(t2 >> 16) & 0xffu] << 16) |
              ((uint32_t)SB[(t3 >> 8) & 0xffu] << 8) | (uint32_t)SB[t0 & 0xffu]) ^ rk[41];
    out[2] = (((uint32_t)SB[t2 >> 24] << 24) | ((uint32_t)SB[(t3 >> 16) & 0xffu] << 16) |
              ((uint32_t)SB[(t0 >> 8) & 0xffu] << 8) | (uint32_t)SB[t1 & 0xffu]) ^ rk[42];
    out[3] = (((uint32_t)SB[t3 >> 24] << 24) | ((uint32_t)SB[(t0 >> 16) & 0xffu] << 16) |
              ((uint32_t)SB[(t1 >> 8) & 0xffu] << 8) | (uint32_t)SB[t2 & 0xffu]) ^ rk[43];
}

void emk_aes128_encrypt(const emk_aes128 *ctx, const uint8_t in[16], uint8_t out[16]) {
    uint32_t w[4];
    emk_aes128_encrypt_words(ctx, rdbe32(in), rdbe32(in + 4), rdbe32(in + 8), rdbe32(in + 12), w);
    wrbe32(out, w[0]);
    wrbe32(out + 4, w[1]);
    wrbe32(out + 8, w[2]);
    wrbe32(out + 12, w[3]);
}

void emk_aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    emk_aes128 ctx;
    emk_aes128_init(&ctx, key);
    emk_aes128_encrypt(&ctx, in, out);
}

/* IEEE CRC-32，STUN fingerprint 再用结果异或 0x5354554e。 */
uint32_t emk_crc32_ieee(const uint8_t *data, size_t len) {
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        c ^= data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (c & 1u) ? 0xffffffffu : 0u;
            c = (c >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~c;
}

/* MPEG-2 CRC，PSM 用。覆盖到 CRC 字段本身时结果应为 0。 */
uint32_t emk_crc32_mpeg(const uint8_t *data, size_t len) {
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        c ^= (uint32_t)data[i] << 24;
        for (int b = 0; b < 8; b++) {
            if (c & 0x80000000u) c = (c << 1) ^ 0x04c11db7u;
            else c <<= 1;
        }
    }
    return c;
}
