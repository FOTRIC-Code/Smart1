#include "test_suite.h"

#include "internal.h"
#include "test_http.h"
#include "test_sim.h"

#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
#include "emk/emk_osd.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks;
static int g_fails;
static char g_detail[160];

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        g_checks++;                                                                         \
        if (!(cond)) {                                                                      \
            if (g_fails == 0) snprintf(g_detail, sizeof g_detail, "line %d: %s", __LINE__, #cond); \
            g_fails++;                                                                      \
        }                                                                                   \
    } while (0)

static int unhex(const char *s, uint8_t *out, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned v = 0;
        if (sscanf(s + i * 2, "%2x", &v) != 1) return -1;
        out[i] = (uint8_t)v;
    }
    return 0;
}

static void expect_hex(const char *name, const uint8_t *got, const char *hex, size_t n) {
    uint8_t want[64];
    g_checks++;
    if (n > sizeof want) {
        if (g_fails == 0) snprintf(g_detail, sizeof g_detail, "%s length overflow", name);
        g_fails++;
        return;
    }
    unhex(hex, want, n);
    if (memcmp(got, want, n) != 0) {
        if (g_fails == 0) snprintf(g_detail, sizeof g_detail, "%s mismatch", name);
        g_fails++;
    }
}

/* 1. 基础哈希、AES 与 SIP Digest 鉴权向量 */
static void case_crypto(void) {
    uint8_t out[32];
    emk_md5((const uint8_t *)"abc", 3, out);
    expect_hex("md5 abc", out, "900150983cd24fb0d6963f7d28e17f72", 16);
    emk_sha1((const uint8_t *)"abc", 3, out);
    expect_hex("sha1 abc", out, "a9993e364706816aba3e25717850c26c9cd0d89d", 20);
    emk_sha256((const uint8_t *)"abc", 3, out);
    expect_hex("sha256 abc", out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 32);

    uint8_t key[20];
    memset(key, 0x0b, sizeof key);
    emk_hmac_sha1(key, 20, (const uint8_t *)"Hi There", 8, out);
    expect_hex("hmac 2202-1", out, "b617318655057264e28bc0b6fb378c8ef146be00", 20);
    emk_hmac_sha1((const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, out);
    expect_hex("hmac 2202-2", out, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79", 20);

    uint8_t long_key[80];
    memset(long_key, 0xaa, sizeof long_key);
    static const char d6[] = "Test Using Larger Than Block-Size Key - Hash Key First";
    static const char d7[] = "Test Using Larger Than Block-Size Key and Larger Than One Block-Size Data";
    emk_hmac_sha1_key hk;
    emk_hmac_sha1_init_key(&hk, long_key, sizeof long_key);
    emk_hmac_sha1_with_key(&hk, (const uint8_t *)d6, sizeof(d6) - 1, NULL, 0, out);
    expect_hex("hmac 2202-6", out, "aa4ae5e15272d00e95705637ce8a3b55ed402112", 20);
    for (size_t sp = 0; sp <= sizeof(d7) - 1; sp += 7) {
        emk_hmac_sha1_with_key(&hk, (const uint8_t *)d7, sp,
                               (const uint8_t *)d7 + sp, (sizeof(d7) - 1) - sp, out);
        expect_hex("hmac 2202-7 split", out, "e8e99d0f45237d786d6bbaa7965c7808bbff1a91", 20);
    }

    uint8_t aes_key[16], pt[16], ct[16], ct2[16];
    unhex("000102030405060708090a0b0c0d0e0f", aes_key, 16);
    unhex("00112233445566778899aabbccddeeff", pt, 16);
    emk_aes128_encrypt_block(aes_key, pt, ct);
    expect_hex("aes-128", ct, "69c4e0d86a7b0430d8cdb78070b4c55a", 16);
    emk_aes128 aes_ctx;
    emk_aes128_init(&aes_ctx, aes_key);
    emk_aes128_encrypt(&aes_ctx, pt, ct2);
    CHECK(memcmp(ct, ct2, 16) == 0);

    CHECK(emk_crc32_ieee((const uint8_t *)"123456789", 9) == 0xCBF43926u);

    char resp[33];
    CHECK(emk_digest_response("Mufasa", "testrealm@host.com", "Circle Of Life", "GET", "/dir/index.html",
                              "dcd98b7102dd2f0e8b11d0f600bfb0c093", "auth", "00000001", "0a4f113b",
                              resp) == EMK_OK);
    CHECK(strcmp(resp, "6629fae49393a05397450978507c4ef1") == 0);
}

/* 2. SRTP RFC 3711 派生、加解密与重放保护 */
static void case_srtp(void) {
    uint8_t mk[16], ms[14], sk[16], ss[14], ks[16];
    emk_srtp_keys keys;
    unhex("E1F97A0D3E018BE0D64FA32C06DE4139", mk, 16);
    unhex("0EC675AD498AFEEBB6960B3AABE6", ms, 14);
    CHECK(emk_srtp_derive(mk, ms, 0, &keys) == EMK_OK);
    expect_hex("srtp cipher", keys.key, "C61E7A93744F39EE10734AFE3FF7A087", 16);
    expect_hex("srtp salt", keys.salt, "30CBBC08863D8C85D49DB34A9AE1", 14);
    expect_hex("srtp auth", keys.auth, "CEBE321F6FF7716B6FD4AB49AF256A156D38BAA4", 20);

    unhex("2B7E151628AED2A6ABF7158809CF4F3C", sk, 16);
    unhex("F0F1F2F3F4F5F6F7F8F9FAFBFCFD", ss, 14);
    emk_srtp_keystream_block(sk, ss, 0, 0, 0, 0, ks);
    expect_hex("srtp ks", ks, "E03EAD0935C95E80E166B16DD92B4EB4", 16);

    emk_srtp tx, rx;
    uint8_t pkt[64], replay_copy[64];
    memset(pkt, 0, sizeof pkt);
    pkt[0] = 0x80;
    pkt[1] = 96;
    pkt[2] = 0;
    pkt[3] = 10;
    memcpy(pkt + 12, "payload-bytes!!", 16);
    size_t len = 28;
    CHECK(emk_srtp_init(&tx, mk, ms, 0) == EMK_OK);
    CHECK(emk_srtp_init(&rx, mk, ms, 0) == EMK_OK);
    CHECK(emk_srtp_protect(&tx, pkt, &len, sizeof pkt) == EMK_OK);
    CHECK(len == 38);
    memcpy(replay_copy, pkt, len);
    CHECK(emk_srtp_unprotect(&rx, pkt, &len) == EMK_OK);
    CHECK(len == 28);
    CHECK(memcmp(pkt + 12, "payload-bytes!!", 16) == 0);
    size_t rlen = 38;
    CHECK(emk_srtp_unprotect(&rx, replay_copy, &rlen) == EMK_ERR_PROTO);

    /* 验证缓存 round-key/HMAC 状态的 emk_srtp_protect_frag 与整包 emk_srtp_protect 逐字节一致 */
    emk_srtp tx_ref, tx_frag, rx_frag;
    CHECK(emk_srtp_init(&tx_ref, mk, ms, 0) == EMK_OK);
    CHECK(emk_srtp_init(&tx_frag, mk, ms, 0) == EMK_OK);
    CHECK(emk_srtp_init(&rx_frag, mk, ms, 0) == EMK_OK);
    static const size_t plen_cases[] = {0, 1, 13, 14, 15, 16, 17, 48, 1166};
    static const size_t pfx_cases[] = {0, 2, 3};
    uint8_t *ref_buf = (uint8_t *)malloc(1500);
    uint8_t *frg_buf = (uint8_t *)malloc(1500);
    uint8_t *raw_pay = (uint8_t *)malloc(1200);
    CHECK(ref_buf && frg_buf && raw_pay);
    if (ref_buf && frg_buf && raw_pay) {
        for (size_t i = 0; i < 1200; i++) raw_pay[i] = (uint8_t)(i * 131u + 7u);
        uint16_t sseq = 65530u; /* 同时覆盖跨 65535->0 的 ROC 递增 */
        for (size_t pi = 0; pi < sizeof(pfx_cases) / sizeof(pfx_cases[0]); pi++) {
            for (size_t li = 0; li < sizeof(plen_cases) / sizeof(plen_cases[0]); li++) {
                size_t pfx_len = pfx_cases[pi];
                size_t pay_len = plen_cases[li];
                uint8_t hdr[12] = {0x80, 0x60, (uint8_t)(sseq >> 8), (uint8_t)sseq,
                                   0x00, 0x01, 0x5f, 0x90, 0x12, 0x34, 0x56, 0x78};
                uint8_t pfx[3] = {0x7c, 0x85, 0x13};
                memcpy(ref_buf, hdr, 12);
                if (pfx_len) memcpy(ref_buf + 12, pfx, pfx_len);
                if (pay_len) memcpy(ref_buf + 12 + pfx_len, raw_pay, pay_len);
                size_t ref_len = 12 + pfx_len + pay_len;
                size_t frg_len = 0;
                CHECK(emk_srtp_protect(&tx_ref, ref_buf, &ref_len, 1500) == EMK_OK);
                CHECK(emk_srtp_protect_frag(&tx_frag, frg_buf, 1500, hdr,
                                            pfx, pfx_len, raw_pay, pay_len, &frg_len) == EMK_OK);
                CHECK(frg_len == ref_len);
                CHECK(memcmp(frg_buf, ref_buf, ref_len) == 0);
                CHECK(emk_srtp_unprotect(&rx_frag, frg_buf, &frg_len) == EMK_OK);
                CHECK(frg_len == 12 + pfx_len + pay_len);
                if (pay_len) CHECK(memcmp(frg_buf + 12 + pfx_len, raw_pay, pay_len) == 0);
                sseq++;
            }
        }
    }
    free(raw_pay);
    free(frg_buf);
    free(ref_buf);
}

typedef struct pkt_cap {
    uint8_t pkt[128][1500];
    size_t len[128];
    int n;
} pkt_cap;

static int capture_rtp(void *user, const uint8_t *pkt, size_t len) {
    pkt_cap *c = (pkt_cap *)user;
    if (c->n >= 128 || len > 1500) return -1;
    memcpy(c->pkt[c->n], pkt, len);
    c->len[c->n] = len;
    c->n++;
    return 0;
}

typedef struct au_cap {
    uint8_t *buf;
    size_t cap;
    size_t n;
    int hits;
} au_cap;

static void on_depay(const uint8_t *au, size_t len, uint32_t ts, void *user) {
    au_cap *c = (au_cap *)user;
    EMK_UNUSED(ts);
    c->hits++;
    if (len <= c->cap) {
        memcpy(c->buf, au, len);
        c->n = len;
    }
}

static void roundtrip(emk_codec codec, const uint8_t *au, size_t n, size_t mtu) {
    pkt_cap *cap = (pkt_cap *)calloc(1, sizeof *cap);
    uint8_t *out_buf = (uint8_t *)malloc(n + 1024);
    CHECK(cap != NULL && out_buf != NULL);
    if (!cap || !out_buf) {
        free(cap);
        free(out_buf);
        return;
    }
    uint16_t seq = 1;
    CHECK(emk_rtp_pack_annexb(codec, au, n, &seq, 90000, 0x11223344, 96, mtu, capture_rtp, cap) == EMK_OK);
    CHECK(cap->n > 0);
    emk_depay d;
    CHECK(emk_depay_init(&d, codec, n + 4096) == EMK_OK);
    au_cap got = {out_buf, n + 1024, 0, 0};
    for (int i = 0; i < cap->n; i++)
        CHECK(emk_depay_packet(&d, cap->pkt[i], cap->len[i], on_depay, &got) == EMK_OK);
    CHECK(got.hits == 1);
    CHECK(got.n == n);
    CHECK(memcmp(got.buf, au, n) == 0);
    emk_depay_free(&d);
    free(out_buf);
    free(cap);
}

typedef struct au_count {
    int n;
    int keys;
} au_count;

static void on_au_count(const uint8_t *au, size_t len, int key, void *user) {
    au_count *c = (au_count *)user;
    EMK_UNUSED(au);
    EMK_UNUSED(len);
    c->n++;
    if (key) c->keys++;
}

/* 3. H.264 / H.265 模拟帧生成、Annex-B 切分与 RTP 封包/解包 */
static void case_media_rtp(void) {
    uint8_t *sim = (uint8_t *)malloc(96 * 1024);
    CHECK(sim != NULL);
    if (!sim) return;
    size_t h264_len = 0, h265_len = 0;
    CHECK(test_sim_build_frame(EMK_CODEC_H264, SIM_SCENE_THERMAL, 0, 1, sim, 96 * 1024, &h264_len) == EMK_OK);
    CHECK(h264_len > 1000 && h264_len < 70000);
    roundtrip(EMK_CODEC_H264, sim, h264_len, 1180);

    CHECK(test_sim_build_frame(EMK_CODEC_H265, SIM_SCENE_BARS, 1, 1, sim, 96 * 1024, &h265_len) == EMK_OK);
    CHECK(h265_len > 50000 && h265_len < 70000);
    roundtrip(EMK_CODEC_H265, sim, h265_len, 1180);

    /* 验证多观看者共享 RTP 分片计划指针复用及与 emk_rtp_pack_annexb 逐包一致 */
    {
        emk_config cfg;
        emk_config_init(&cfg);
        cfg.rtsp_port = 0;
        emk_server *srv = emk_server_create(&cfg);
        pkt_cap *ref_cap = (pkt_cap *)calloc(1, sizeof *ref_cap);
        CHECK(srv != NULL && ref_cap != NULL);
        if (srv && ref_cap) {
            emk_codec codecs[2] = {EMK_CODEC_H264, EMK_CODEC_H265};
            for (int ci = 0; ci < 2; ci++) {
                size_t flen = 0;
                CHECK(test_sim_build_frame(codecs[ci], SIM_SCENE_BARS, 2, 1, sim, 96 * 1024, &flen) == EMK_OK);
                emk_frame f = {codecs[ci], 1, 100, sim, flen};
                const emk_rtp_plan *p1 = emk_server_rtp_plan(srv, &f, 1180);
                const emk_rtp_plan *p2 = emk_server_rtp_plan(srv, &f, 1180);
                const emk_rtp_plan *p_rtsp = emk_server_rtp_plan(srv, &f, 1400);
                const emk_rtp_plan *p3 = emk_server_rtp_plan(srv, &f, 1180);
                CHECK(p1 != NULL && p1 == p2 && p1 == p3);
                CHECK(p_rtsp != NULL && p_rtsp != p1);

                ref_cap->n = 0;
                uint16_t seq_ref = 100;
                CHECK(emk_rtp_pack_annexb(codecs[ci], sim, flen, &seq_ref, 9000,
                                          0xaabbccddu, 96, 1180, capture_rtp, ref_cap) == EMK_OK);
                CHECK(p1 && p1->count == ref_cap->n);
                if (p1 && p1->count == ref_cap->n) {
                    uint16_t seq_pl = 100;
                    for (int i = 0; i < p1->count; i++) {
                        const emk_rtp_frag *fg = &p1->frags[i];
                        uint8_t built[1500];
                        built[0] = 0x80u;
                        built[1] = (uint8_t)((fg->marker ? 0x80u : 0u) | 96u);
                        built[2] = (uint8_t)(seq_pl >> 8);
                        built[3] = (uint8_t)seq_pl++;
                        built[4] = 0; built[5] = 0; built[6] = (uint8_t)(9000 >> 8); built[7] = (uint8_t)9000;
                        built[8] = 0xaa; built[9] = 0xbb; built[10] = 0xcc; built[11] = 0xdd;
                        if (fg->prefix_len) memcpy(built + 12, fg->prefix, fg->prefix_len);
                        if (fg->pay_len) memcpy(built + 12 + fg->prefix_len, fg->pay, fg->pay_len);
                        size_t blen = 12u + fg->prefix_len + fg->pay_len;
                        CHECK(blen == ref_cap->len[i]);
                        CHECK(memcmp(built, ref_cap->pkt[i], blen) == 0);
                    }
                }
            }
        }
        free(ref_cap);
        emk_server_destroy(srv);
    }

    size_t pos = 0, nlen = 0;
    const uint8_t *nal = NULL;
    int got_ptl = 0;
    while (emk_annexb_next(sim, h265_len, &pos, &nal, &nlen, NULL)) {
        if (emk_nal_type(EMK_CODEC_H265, nal, nlen) == 33) {
            int pid = 0, tier = -1, lid = 0;
            CHECK(emk_hevc_parse_ptl(nal, nlen, &pid, &tier, &lid) == 0);
            CHECK(pid == 1 && tier == 0 && lid == 93);
            got_ptl = 1;
        }
    }
    CHECK(got_ptl == 1);

    /* STAP-A 聚合包解包校验 */
    uint8_t stap[32];
    uint8_t sbuf[64];
    memset(stap, 0, sizeof stap);
    stap[0] = 0x80;
    stap[1] = 0x80 | 96;
    stap[12] = 24;
    stap[14] = 2;
    stap[15] = 0x67;
    stap[16] = 0x42;
    stap[18] = 2;
    stap[19] = 0x68;
    stap[20] = 0xce;
    emk_depay d;
    CHECK(emk_depay_init(&d, EMK_CODEC_H264, 256) == EMK_OK);
    au_cap got = {sbuf, sizeof sbuf, 0, 0};
    CHECK(emk_depay_packet(&d, stap, 21, on_depay, &got) == EMK_OK);
    static const uint8_t want[] = {0, 0, 0, 1, 0x67, 0x42, 0, 0, 0, 1, 0x68, 0xce};
    CHECK(got.hits == 1 && got.n == sizeof want && memcmp(got.buf, want, sizeof want) == 0);
    emk_depay_free(&d);

    /* emk_au_parser_feed + emk_au_parser_flush 逐字节碎片切分 */
    static const uint8_t bytes[] = {
        0, 0, 0, 1, 0x67, 0x42, 0x80, 0x1e,
        0, 0, 0, 1, 0x65, 0x80, 0x00,
        0, 0, 0, 1, 0x65, 0x80, 0x11, 0x22
    };
    emk_au_parser *p = emk_au_parser_create(EMK_CODEC_H264, 4096);
    au_count c = {0, 0};
    CHECK(p != NULL);
    for (size_t i = 0; i < sizeof bytes; i++)
        CHECK(emk_au_parser_feed(p, bytes + i, 1, on_au_count, &c) == EMK_OK);
    CHECK(c.n == 1);
    CHECK(emk_au_parser_flush(p, on_au_count, &c) == EMK_OK);
    CHECK(c.n == 2 && c.keys == 2);
    emk_au_parser_destroy(p);
    /* 多帧带 VPS/SPS/PPS 的 H.265 裸流切分校验 */
    uint8_t *multi265 = (uint8_t *)malloc(3 * 65536);
    CHECK(multi265 != NULL);
    if (multi265) {
        size_t tot = 0, flen = 0;
        for (uint32_t k = 0; k < 3; k++) {
            CHECK(test_sim_build_frame(EMK_CODEC_H265, SIM_SCENE_THERMAL, k, 1, multi265 + tot, 3 * 65536 - tot, &flen) == EMK_OK);
            tot += flen;
        }
        emk_au_parser *p265 = emk_au_parser_create(EMK_CODEC_H265, 196608);
        au_count c265 = {0, 0};
        CHECK(p265 != NULL);
        CHECK(emk_au_parser_feed(p265, multi265, tot, on_au_count, &c265) == EMK_OK);
        CHECK(emk_au_parser_flush(p265, on_au_count, &c265) == EMK_OK);
        CHECK(c265.n == 3 && c265.keys == 3);
        emk_au_parser_destroy(p265);
        free(multi265);
    }
    free(sim);
}

static uint64_t read_pts(const uint8_t *p) {
    uint64_t pts = 0;
    pts |= ((uint64_t)(p[0] >> 1) & 7) << 30;
    pts |= ((uint64_t)p[1]) << 22;
    pts |= ((uint64_t)(p[2] >> 1)) << 15;
    pts |= ((uint64_t)p[3]) << 7;
    pts |= ((uint64_t)p[4]) >> 1;
    return pts;
}

/* 4. MPEG-2 PS 封装（H.264 / H.265 PSM CRC 与 PTS） */
static void case_ps_mux(void) {
    static const uint8_t nal[] = {0, 0, 0, 1, 0x65, 0x80, 0x11};
    emk_frame f = {EMK_CODEC_H264, 1, 1000, nal, sizeof nal};
    uint8_t out[512];
    size_t n = 0;
    CHECK(emk_ps_mux_frame(EMK_CODEC_H264, &f, 1, out, sizeof out, &n) == EMK_OK);
    int found = 0, pes = 0;
    for (size_t i = 0; i + 20 <= n; i++) {
        if (out[i] == 0 && out[i + 1] == 0 && out[i + 2] == 1 && out[i + 3] == 0xbc) {
            CHECK(emk_crc32_mpeg(out + i, 20) == 0);
            CHECK(out[i + 12] == 0x1b);
            found = 1;
            break;
        }
    }
    for (size_t i = 0; i + 14 <= n; i++) {
        if (out[i] == 0 && out[i + 1] == 0 && out[i + 2] == 1 && out[i + 3] == 0xe0) {
            CHECK(read_pts(out + i + 9) == 90000);
            pes = 1;
            break;
        }
    }
    CHECK(found && pes);

    f.codec = EMK_CODEC_H265;
    CHECK(emk_ps_mux_frame(EMK_CODEC_H265, &f, 1, out, sizeof out, &n) == EMK_OK);
}

static void put16(uint8_t *p, unsigned v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

#if EMK_WITH_WEBRTC && EMK_HAVE_MBEDTLS
typedef struct nack_box {
    uint16_t seq[20];
    int count;
} nack_box;

static void on_nack_seq(uint16_t seq, void *user) {
    nack_box *box = (nack_box *)user;
    if (box->count < (int)(sizeof box->seq / sizeof box->seq[0]))
        box->seq[box->count++] = seq;
}
#endif

/* 5. ICE-lite STUN 与 WebRTC SDP 协商 */
static void case_stun_sdp(void) {
    uint8_t req[128];
    memset(req, 0, sizeof req);
    req[0] = 0x00;
    req[1] = 0x01;
    req[4] = 0x21;
    req[5] = 0x12;
    req[6] = 0xa4;
    req[7] = 0x42;
    for (int i = 0; i < 12; i++) req[8 + i] = (uint8_t)(i + 1);
    const char *user = "ufrag:peer";
    size_t ulen = strlen(user);
    size_t n = 20;
    put16(req + n, 0x0006);
    put16(req + n + 2, (unsigned)ulen);
    memcpy(req + n + 4, user, ulen);
    n += 4 + ((ulen + 3) & ~3u);
    uint16_t mac_len = (uint16_t)((n - 20) + 24);
    put16(req + 2, mac_len);
    uint8_t mac[20];
    emk_hmac_sha1((const uint8_t *)"password", 8, req, n, mac);
    put16(req + n, 0x0008);
    put16(req + n + 2, 20);
    memcpy(req + n + 4, mac, 20);
    n += 24;
    put16(req + 2, (unsigned)(n - 20));
    uint8_t txid[12];
    int use = 0;
    CHECK(emk_stun_binding_request(req, n, "ufrag", "password", txid, &use) == EMK_OK);
    CHECK(memcmp(txid, req + 8, 12) == 0);

    uint8_t resp[128];
    struct in_addr addr;
    inet_pton(AF_INET, "192.0.2.10", &addr);
    int rn = emk_stun_binding_response(resp, sizeof resp, txid, addr.s_addr, 50000, "password");
    CHECK(rn > 32 && emk_stun_is(resp, (size_t)rn));

    const char *multi =
        "v=0\r\n"
        "o=- 1 1 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=ice-ufrag:ofrag\r\n"
        "a=ice-pwd:opwdopwdopwdopwdopwdop\r\n"
        "a=setup:actpass\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96 102\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtpmap:96 H264/90000\r\n"
        "a=fmtp:96 packetization-mode=1;profile-level-id=42e01f\r\n"
        "a=rtpmap:102 H264/90000\r\n"
        "a=fmtp:102 packetization-mode=1;profile-level-id=64001f\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=mid:1\r\n"
        "a=recvonly\r\n";
    emk_sdp_local local;
    memset(&local, 0, sizeof local);
    local.ip = "127.0.0.1";
    local.port = 14000;
    local.ufrag = "uf";
    local.pwd = "pwdpwdpwdpwdpwdpwdpwd";
    local.fingerprint = "AA:BB";
    local.ssrc = 7;
    local.stream = "cam";
    local.codec = EMK_CODEC_H264;
    local.profile_level_id = "64001f";
    char answer[2000], ru[64], rp[80];
    int dtls_server = 0;
    CHECK(emk_sdp_answer(multi, &local, answer, sizeof answer, ru, sizeof ru, rp, sizeof rp, &dtls_server) == EMK_OK);
    CHECK(dtls_server == 1);
    CHECK(local.payload_type == 102);
    CHECK(strstr(answer, "a=ice-lite") != NULL);
    CHECK(strstr(answer, "a=rtpmap:102 H264/90000") != NULL);
    CHECK(strstr(answer, "a=rtcp-fb:102 nack\r\n") != NULL);
    CHECK(strstr(answer, "m=audio 0 ") != NULL);

#if EMK_WITH_WEBRTC && EMK_HAVE_MBEDTLS
    /* Generic NACK: PID=100，BLP bit0/bit3 对应 101/104。 */
    uint8_t nack[16] = {
        0x81, 205, 0, 3,
        0, 0, 0, 1,
        0, 0, 0, 2,
        0, 100, 0, 9
    };
    nack_box nbox;
    memset(&nbox, 0, sizeof nbox);
    emk_rtcp_nack_foreach(nack, sizeof nack, on_nack_seq, &nbox);
    CHECK(nbox.count == 3);
    CHECK(nbox.seq[0] == 100 && nbox.seq[1] == 101 &&
          nbox.seq[2] == 104);
#endif

    /* H.265 RFC 7798 SDP 协商校验（匹配 profile-id=1 / tier-flag=0 / tx-mode=SRST） */
    const char *h265_offer =
        "v=0\r\n"
        "o=- 1 1 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=ice-ufrag:ofrag\r\n"
        "a=ice-pwd:opwdopwdopwdopwdopwdop\r\n"
        "a=setup:actpass\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 49 51\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtpmap:49 H265/90000\r\n"
        "a=fmtp:49 level-id=180;profile-id=2;tier-flag=0;tx-mode=SRST\r\n"
        "a=rtpmap:51 H265/90000\r\n"
        "a=fmtp:51 level-id=180;profile-id=1;tier-flag=0;tx-mode=SRST\r\n";
    local.codec = EMK_CODEC_H265;
    local.h265_profile_id = 1;
    local.h265_tier_flag = 0;
    local.h265_level_id = 93;
    CHECK(emk_sdp_answer(h265_offer, &local, answer, sizeof answer, ru, sizeof ru, rp, sizeof rp, &dtls_server) == EMK_OK);
    CHECK(local.payload_type == 51);
    CHECK(strstr(answer, "a=rtpmap:51 H265/90000") != NULL);
    CHECK(strstr(answer, "a=fmtp:51 level-id=93;profile-id=1;tier-flag=0;tx-mode=SRST") != NULL);
}

static int sdp_attr_value(const char *sdp, const char *name,
                          char *out, size_t cap) {
    const char *p = strstr(sdp, name);
    const char *end;
    size_t n;
    if (!p || !out || cap == 0) return -1;
    p += strlen(name);
    end = strstr(p, "\r\n");
    if (!end) return -1;
    n = (size_t)(end - p);
    if (n >= cap) return -1;
    memcpy(out, p, n);
    out[n] = 0;
    return 0;
}

static size_t make_stun_request(uint8_t *req, size_t cap,
                                const char *ufrag, const char *pwd,
                                uint8_t tx_tag) {
    char user[64];
    uint8_t mac[20];
    size_t ulen, n;
    if (!req || cap < 128 || !ufrag || !pwd) return 0;
    memset(req, 0, cap);
    req[0] = 0x00;
    req[1] = 0x01;
    req[4] = 0x21;
    req[5] = 0x12;
    req[6] = 0xa4;
    req[7] = 0x42;
    for (int i = 0; i < 12; i++) req[8 + i] = (uint8_t)(tx_tag + i);
    snprintf(user, sizeof user, "%s:remote", ufrag);
    ulen = strlen(user);
    n = 20;
    put16(req + n, 0x0006);
    put16(req + n + 2, (unsigned)ulen);
    memcpy(req + n + 4, user, ulen);
    n += 4 + ((ulen + 3) & ~3u);
    put16(req + 2, (unsigned)((n - 20) + 24));
    emk_hmac_sha1((const uint8_t *)pwd, strlen(pwd), req, n, mac);
    put16(req + n, 0x0008);
    put16(req + n + 2, 20);
    memcpy(req + n + 4, mac, 20);
    n += 24;
    put16(req + 2, (unsigned)(n - 20));
    return n;
}

typedef struct tap_box {
    uint8_t buf[1024];
    size_t n;
    int hits;
    int key;
} tap_box;

static void on_tap(const emk_frame *f, void *user) {
    tap_box *t = (tap_box *)user;
    t->hits++;
    t->key = f->keyframe;
    if (f->size <= sizeof t->buf) {
        memcpy(t->buf, f->data, f->size);
        t->n = f->size;
    }
}

/* 6. 流生命周期、GOP 回放、旁路 Tap 与 IDR 请求接口 */
static void case_stream_api(void) {
    emk_config cfg;
    emk_config_init(&cfg);
    cfg.bind_ip = "127.0.0.1";
    cfg.public_ip = "127.0.0.1";
    cfg.rtsp_port = 0;
    cfg.log_level = EMK_LOG_ERROR;
    emk_server *srv = emk_server_create(&cfg);
    CHECK(srv != NULL);
    if (!srv) return;

    CHECK(emk_stream_create(srv, "../bad") == NULL);
    emk_stream *st = emk_stream_create(srv, "sensor0");
    CHECK(st != NULL);
    CHECK(emk_stream_create(srv, "sensor0") == NULL);
    CHECK(emk_stream_find(srv, "sensor0") == st);

    static const uint8_t idr[] = {
        0, 0, 0, 1, 0x67, 0x42, 0x80, 0x1e, 0x96, 0x54,
        0, 0, 0, 1, 0x68, 0xce, 0x38, 0x80,
        0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21
    };
    static const uint8_t pframe[] = {0, 0, 0, 1, 0x41, 0x9a, 0x22, 0x33};
    emk_frame f = {EMK_CODEC_H264, 0, 10, idr, sizeof idr};
    CHECK(emk_stream_push(st, &f) == EMK_OK);
    f.data = pframe;
    f.size = sizeof pframe;
    f.pts_ms = 50;
    CHECK(emk_stream_push(st, &f) == EMK_OK);

    /* 后加入的 tap 应立即收到 GOP 缓存里的 2 帧 */
    tap_box box;
    memset(&box, 0, sizeof box);
    emk_tap *tap = emk_stream_tap(st, on_tap, &box);
    CHECK(tap != NULL);
    CHECK(box.hits == 2);

    emk_stream_request_idr(st);
    CHECK(emk_stream_take_idr_request(st) == 1);
    CHECK(emk_stream_take_idr_request(st) == 0);

    emk_tap_close(tap);
    emk_stream_close(st);
    CHECK(emk_stream_find(srv, "sensor0") == NULL);
    emk_server_destroy(srv);
}

static int contains(const void *buf, size_t n, const char *lit) {
    size_t m = strlen(lit);
    if (!m || n < m) return 0;
    const char *p = (const char *)buf;
    for (size_t i = 0; i + m <= n; i++) {
        if (memcmp(p + i, lit, m) == 0) return 1;
    }
    return 0;
}

static void drain_tcp(emk_fd fd, char *buf, size_t cap, size_t *n) {
    while (*n + 1 < cap) {
        int r = emk_recv_nb(fd, (uint8_t *)buf + *n, cap - 1 - *n);
        if (r <= 0) break;
        *n += (size_t)r;
        buf[*n] = 0;
    }
}

static int rtsp_talk(emk_fd fd, emk_server *srv, const char *req, char *buf, size_t cap, size_t *n, const char *until) {
    if (emk_send_timeout(fd, req, strlen(req), 1000) < 0) return -1;
    for (int i = 0; i < 40; i++) {
        emk_server_poll(srv, 10);
        drain_tcp(fd, buf, cap, n);
        if (until && contains(buf, *n, until)) return 0;
        if (!until && contains(buf, *n, "\r\n\r\n")) return 0;
    }
    return -1;
}

/* 7. RTSP 服务端 + RTSP 拉流客户端回环 + 发送缓冲满丢帧等 IDR */
static void case_rtsp(void) {
    static const uint8_t au[] = {
        0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1e, 0x96, 0x54, 0x05, 0x01,
        0, 0, 0, 1, 0x68, 0xce, 0x38, 0x80,
        0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21, 0x00, 0x01, 0x02, 0x03
    };
    emk_server *srv = NULL;
    uint16_t port = 0;
    for (uint16_t p = 19554; p < 19580 && !srv; p++) {
        emk_config cfg;
        emk_config_init(&cfg);
        cfg.bind_ip = "127.0.0.1";
        cfg.public_ip = "127.0.0.1";
        cfg.rtsp_port = p;
        cfg.log_level = EMK_LOG_ERROR;
        cfg.outbuf_bytes = 1024;
        cfg.rtp_port_min = 22000;
        cfg.rtp_port_max = 22060;
        srv = emk_server_create(&cfg);
        if (srv) port = p;
    }
    CHECK(srv != NULL);
    if (!srv) return;

    emk_stream *cam = emk_stream_create(srv, "cam");
    CHECK(cam != NULL);
    emk_frame f = {EMK_CODEC_H264, 1, 0, au, sizeof au};
    CHECK(emk_stream_push(cam, &f) == EMK_OK);

    emk_stream *copy = emk_stream_create(srv, "copy");
    tap_box box;
    memset(&box, 0, sizeof box);
    emk_tap *tap = emk_stream_tap(copy, on_tap, &box);
    char url[80];
    snprintf(url, sizeof url, "rtsp://127.0.0.1:%u/cam", (unsigned)port);
    CHECK(emk_pull_rtsp(srv, url, "copy") == EMK_OK);
    for (int i = 0; i < 150 && box.hits == 0; i++) emk_server_poll(srv, 15);
    CHECK(box.hits >= 1 && box.key == 1 && box.n == sizeof au);
    CHECK(emk_pull_stop(srv, "copy") == EMK_OK);
    emk_tap_close(tap);

    /* TCP 背压丢非关键帧直至下一个 IDR */
    static const uint8_t idr1[] = {
        0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1e, 0x96, 0x54, 0x05, 0x01,
        0, 0, 0, 1, 0x68, 0xce, 0x38, 0x80,
        0, 0, 0, 1, 0x65, 0x88, 'F', 'I', 'R', 'S', 'T', '-', 'I', 'D', 'R'
    };
    uint8_t big[4096], smallp[32], next_idr[40];
    memset(big, 0x11, sizeof big);
    big[0] = big[1] = big[2] = 0;
    big[3] = 1;
    big[4] = 0x41;
    memcpy(big + 5, "BIG-P-FRAME", 11);
    memset(smallp, 0, sizeof smallp);
    smallp[3] = 1;
    smallp[4] = 0x41;
    memcpy(smallp + 5, "PFRAME-SKIP", 11);
    memset(next_idr, 0, sizeof next_idr);
    next_idr[3] = 1;
    next_idr[4] = 0x65;
    memcpy(next_idr + 5, "IDR-AFTER", 9);

    emk_stream *st = emk_stream_create(srv, "bp");
    f.data = idr1;
    f.size = sizeof idr1;
    CHECK(emk_stream_push(st, &f) == EMK_OK);

    int imm = 0;
    emk_fd fd = emk_tcp_connect_nb("127.0.0.1", port, &imm);
    CHECK(fd != EMK_FD_INVALID);
    if (fd != EMK_FD_INVALID) {
        char *buf = (char *)malloc(65536);
        size_t n = 0;
        char req[400];
        buf[0] = 0;
        snprintf(req, sizeof req, "DESCRIBE rtsp://127.0.0.1:%u/video/bp RTSP/1.0\r\nCSeq: 1\r\nAccept: application/sdp\r\n\r\n", (unsigned)port);
        CHECK(rtsp_talk(fd, srv, req, buf, 65536, &n, "RTSP/1.0 200") == 0);
        n = 0;
        snprintf(req, sizeof req, "SETUP rtsp://127.0.0.1:%u/video/bp/trackID=0 RTSP/1.0\r\nCSeq: 2\r\nTransport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n\r\n", (unsigned)port);
        CHECK(rtsp_talk(fd, srv, req, buf, 65536, &n, "interleaved=0-1") == 0);
        n = 0;
        snprintf(req, sizeof req, "PLAY rtsp://127.0.0.1:%u/video/bp RTSP/1.0\r\nCSeq: 3\r\nRange: npt=0.000-\r\n\r\n", (unsigned)port);
        CHECK(rtsp_talk(fd, srv, req, buf, 65536, &n, "FIRST-IDR") == 0);

        n = 0;
        f.data = big;
        f.size = sizeof big;
        f.pts_ms = 40;
        f.keyframe = 0;
        CHECK(emk_stream_push(st, &f) == EMK_OK);
        CHECK(emk_stream_take_idr_request(st) == 1);
        f.data = smallp;
        f.size = sizeof smallp;
        f.pts_ms = 80;
        CHECK(emk_stream_push(st, &f) == EMK_OK);
        f.data = next_idr;
        f.size = sizeof next_idr;
        f.pts_ms = 120;
        f.keyframe = 1;
        CHECK(emk_stream_push(st, &f) == EMK_OK);
        int saw = 0;
        for (int i = 0; i < 20 && !saw; i++) {
            emk_server_poll(srv, 10);
            drain_tcp(fd, buf, 65536, &n);
            saw = contains(buf, n, "IDR-AFTER");
        }
        CHECK(saw);
        CHECK(!contains(buf, n, "BIG-P-FRAME"));
        CHECK(!contains(buf, n, "PFRAME-SKIP"));
        free(buf);
        emk_fd_close(fd);
    }
    emk_server_destroy(srv);
}

static int udp_wait(emk_fd fd, emk_server *srv, const char *need, char *msg, size_t cap, struct sockaddr_in *from) {
    for (int i = 0; i < 50; i++) {
        emk_server_poll(srv, 15);
        struct sockaddr_in src;
        memset(&src, 0, sizeof src);
        int r = emk_recvfrom_nb(fd, (uint8_t *)msg, cap - 1, &src);
        if (r <= 0) continue;
        msg[r] = 0;
        if (need && !strstr(msg, need)) continue;
        if (from) *from = src;
        return r;
    }
    return -1;
}

static void send_401(emk_fd fd, const struct sockaddr_in *to, const char *req,
                     const char *qop, const char *nonce, const char *opaque) {
    char cseq[80];
    emk_strlcpy(cseq, "1 REGISTER", sizeof cseq);
    const char *p = strstr(req, "CSeq:");
    if (p) {
        p += 5;
        while (*p == ' ') p++;
        size_t n = 0;
        while (*p && *p != '\r' && *p != '\n' && n + 1 < sizeof cseq) cseq[n++] = *p++;
        cseq[n] = 0;
    }
    char pkt[900];
    int n = snprintf(pkt, sizeof pkt,
                     "SIP/2.0 401 Unauthorized\r\n"
                     "CSeq: %s\r\n"
                     "Call-ID: gb-test\r\n"
                     "WWW-Authenticate: Digest realm=\"3402000000\", nonce=\"%s\", opaque=\"%s\"%s%s%s\r\n"
                     "Content-Length: 0\r\n\r\n",
                     cseq, nonce, opaque ? opaque : "",
                     qop ? ", qop=\"" : "", qop ? qop : "", qop ? "\"" : "");
    if (n > 0) emk_sendto_nb(fd, (const uint8_t *)pkt, (size_t)n, to);
}

/* 8. GB28181 设备注册 Digest 鉴权与 INVITE 媒体协商 */
static void case_gb28181(void) {
    const char *user = "34020000001320000001";
    const char *pass = "12345678";
    const char *uri = "sip:34020000002000000001@3402000000";
    emk_config cfg;
    emk_config_init(&cfg);
    cfg.bind_ip = "127.0.0.1";
    cfg.public_ip = "127.0.0.1";
    cfg.rtsp_port = 0;
    cfg.log_level = EMK_LOG_ERROR;
    cfg.rtp_port_min = 22200;
    cfg.rtp_port_max = 22240;
    emk_server *srv = emk_server_create(&cfg);
    CHECK(srv != NULL);
    if (!srv) return;
    emk_fd plat = emk_udp_bind("127.0.0.1", 0);
    CHECK(plat != EMK_FD_INVALID);
    if (plat == EMK_FD_INVALID) {
        emk_server_destroy(srv);
        return;
    }
    struct sockaddr_in local;
    CHECK(emk_getsockname(plat, &local) == 0);
    uint16_t plat_port = emk_ntohs(local.sin_port);

    emk_stream *st = emk_stream_create(srv, "cam");
    emk_gb28181_config gb;
    emk_gb28181_config_init(&gb);
    gb.server_ip = "127.0.0.1";
    gb.server_port = plat_port;
    gb.server_id = "34020000002000000001";
    gb.server_domain = "3402000000";
    gb.device_id = user;
    gb.channel_id = "34020000001320000002";
    gb.password = pass;
    gb.local_ip = "127.0.0.1";
    int started = 0;
    for (uint16_t sp = 26200; sp < 26230; sp++) {
        gb.local_sip_port = sp;
        if (emk_gb28181_start(srv, st, &gb) == EMK_OK) {
            started = 1;
            break;
        }
    }
    CHECK(started);
    if (started) {
        char msg[2000];
        struct sockaddr_in dev;
        memset(&dev, 0, sizeof dev);
        CHECK(udp_wait(plat, srv, "REGISTER", msg, sizeof msg, &dev) > 0);
        send_401(plat, &dev, msg, "auth", "nonce-auth", "opq1");
        CHECK(udp_wait(plat, srv, "nonce-auth", msg, sizeof msg, &dev) > 0);

        const char *auth = strstr(msg, "Digest ");
        char response[40], nc[16], cnonce[40], expect[33];
        CHECK(auth != NULL);
        if (auth) {
            CHECK(emk_param_get(auth + 7, "response", response, sizeof response) == 0);
            CHECK(emk_param_get(auth + 7, "nc", nc, sizeof nc) == 0);
            CHECK(emk_param_get(auth + 7, "cnonce", cnonce, sizeof cnonce) == 0);
            CHECK(emk_digest_response(user, "3402000000", pass, "REGISTER", uri, "nonce-auth",
                                      "auth", nc, cnonce, expect) == EMK_OK);
            CHECK(strcmp(response, expect) == 0);
        }

        const char *invite_tcp =
            "INVITE sip:34020000001320000001@3402000000 SIP/2.0\r\n"
            "Via: SIP/2.0/UDP 127.0.0.1:9;branch=z9hG4bKtcp\r\n"
            "From: <sip:34020000002000000001@3402000000>;tag=plat\r\n"
            "To: <sip:34020000001320000001@3402000000>\r\n"
            "Call-ID: gb-tcp\r\n"
            "CSeq: 8 INVITE\r\n"
            "Content-Type: Application/SDP\r\n"
            "Content-Length: 64\r\n\r\n"
            "v=0\r\nc=IN IP4 127.0.0.1\r\nm=video 20000 TCP/RTP/AVP 96\r\n";
        emk_sendto_nb(plat, (const uint8_t *)invite_tcp, strlen(invite_tcp), &dev);
        CHECK(udp_wait(plat, srv, "488", msg, sizeof msg, &dev) > 0);
    }
    emk_gb28181_stop(srv);
    emk_server_destroy(srv);
    emk_fd_close(plat);
}

static int g_live_allocs;
static void *count_alloc(size_t n) {
    void *p = malloc(n);
    if (p) g_live_allocs++;
    return p;
}
static void count_free(void *p) {
    if (!p) return;
    g_live_allocs--;
    free(p);
}
static int64_t fixed_now(void) { return 1000; }

/* 9. RTOS / 单片机系统移植层（时钟与自定义堆零泄漏检查） */
static void case_port_sys(void) {
    struct in_addr addr;
    uint32_t be = 0;
    CHECK(inet_pton(AF_INET, "192.0.2.10", &addr) == 1);
    CHECK(emk_ipv4_pton("192.0.2.10", &be) == 0);
    CHECK(be == addr.s_addr);
    CHECK(emk_ipv4_pton("192.0.2.10 ", &be) != 0);
    CHECK(emk_ntohs(emk_htons(50000)) == 50000);

    emk_sys sys;
    memset(&sys, 0, sizeof sys);
    sys.now_ms = fixed_now;
    sys.mem_alloc = count_alloc;
    sys.mem_free = count_free;
    g_live_allocs = 0;
    emk_sys_set(&sys);

    emk_config cfg;
    emk_config_init(&cfg);
    cfg.bind_ip = "127.0.0.1";
    cfg.public_ip = "127.0.0.1";
    cfg.rtsp_port = 0;
    cfg.log_level = EMK_LOG_ERROR;
    emk_server *srv = emk_server_create(&cfg);
    CHECK(srv != NULL);
    CHECK(g_live_allocs > 0);
    CHECK(emk_server_poll(srv, 0) == EMK_OK);
    emk_server_destroy(srv);
    CHECK(g_live_allocs == 0);
    emk_sys_set(NULL);
}

static int http_req_n(test_http *http, uint16_t port, const void *req, size_t req_len, char *resp, size_t cap) {
    int imm = 0;
    emk_fd fd = emk_tcp_connect_nb("127.0.0.1", port, &imm);
    if (fd == EMK_FD_INVALID) return -1;
    if (!imm) {
        for (int i = 0; i < 30; i++) {
            test_http_poll(http, 5);
            emk_fd one = fd;
            int ev = 2;
            if (emk_net_wait(&one, &ev, 1, 5) > 0 && (ev & 2)) break;
        }
    }
    if (emk_send_timeout(fd, req, req_len, 1000) < 0) {
        emk_fd_close(fd);
        return -1;
    }
    size_t n = 0;
    resp[0] = 0;
    for (int i = 0; i < 60 && n + 1 < cap; i++) {
        test_http_poll(http, 10);
        int r = emk_recv_nb(fd, (uint8_t *)resp + n, cap - 1 - n);
        if (r > 0) {
            n += (size_t)r;
            resp[n] = 0;
        }
        const char *end = strstr(resp, "\r\n\r\n");
        const char *cl = strstr(resp, "Content-Length:");
        if (end && cl) {
            size_t have = n - (size_t)(end + 4 - resp);
            if (have >= (size_t)atoi(cl + 15)) break;
        }
    }
    emk_fd_close(fd);
    return (int)n;
}

/* 10. 测试网页与 HTTP 控制/接口调试 API */
static void case_web_api(void) {
    emk_config cfg;
    emk_config_init(&cfg);
    cfg.bind_ip = "127.0.0.1";
    cfg.public_ip = "127.0.0.1";
    cfg.rtsp_port = 0;
    cfg.log_level = EMK_LOG_ERROR;
    emk_server *srv = emk_server_create(&cfg);
    CHECK(srv != NULL);
    if (!srv) return;

    test_http *http = NULL;
    uint16_t port = 0;
    for (uint16_t p = 19780; p < 19800 && !http; p++) {
        http = test_http_start(srv, "127.0.0.1", p, 0, "live", 1);
        if (http) port = p;
    }
    CHECK(http != NULL);
    if (http) {
        size_t rcap = 65536;
        char *resp = (char *)malloc(rcap);
        CHECK(resp != NULL);
        if (resp) {
            const char *get_idx = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
            CHECK(http_req_n(http, port, get_idx, strlen(get_idx), resp, rcap) > 0);
            CHECK(strstr(resp, "HTTP/1.1 200") != NULL);
            CHECK(strstr(resp, "emk 流媒体与接口测试台") != NULL);
            CHECK(strstr(resp, "</script></body></html>") != NULL);

            const char *post_body = "stream=live&scene=0&codec=h264&fps=10";
            char post_sim[256];
            snprintf(post_sim, sizeof post_sim,
                     "POST /api/input/sim HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                     "Content-Type: application/x-www-form-urlencoded\r\n"
                     "Content-Length: %u\r\n\r\n%s",
                     (unsigned)strlen(post_body), post_body);
            CHECK(http_req_n(http, port, post_sim, strlen(post_sim), resp, rcap) > 0);
            CHECK(strstr(resp, "\"ok\":true") != NULL);

            const char *get_st = "GET /api/status?stream=live HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
            CHECK(http_req_n(http, port, get_st, strlen(get_st), resp, rcap) > 0);
            CHECK(strstr(resp, "\"mode\":\"sim_frame\"") != NULL);
            CHECK(strstr(resp, "\"codec\":\"h264\"") != NULL);

            const char *call_body = "api=au_parser&codec=h265";
            char call_api[256];
            snprintf(call_api, sizeof call_api,
                     "POST /api/test/call HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                     "Content-Type: application/x-www-form-urlencoded\r\n"
                     "Content-Length: %u\r\n\r\n%s",
                     (unsigned)strlen(call_body), call_body);
            CHECK(http_req_n(http, port, call_api, strlen(call_api), resp, rcap) > 0);
            CHECK(strstr(resp, "\"parsed_access_units\":3") != NULL);

            const char *rec_body = "stream=live&format=mp4&pre_ms=-1&duration_ms=0";
            char rec_req[256];
            snprintf(rec_req, sizeof rec_req,
                     "POST /api/record/start HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                     "Content-Type: application/x-www-form-urlencoded\r\n"
                     "Content-Length: %u\r\n\r\n%s",
                     (unsigned)strlen(rec_body), rec_body);
            CHECK(http_req_n(http, port, rec_req, strlen(rec_req), resp, rcap) > 0);
            CHECK(strstr(resp, "\"ok\":true") != NULL && strstr(resp, ".mp4") != NULL);
            free(resp);
        }
        test_http_stop(http);
    }
    emk_server_destroy(srv);
}

typedef struct cb_test_ctx {
    int req_hits;
    int no_viewer_hits;
    int reject;
    int close_on_idle;
    emk_proto last_proto;
    char last_req[64];
    char last_idle[64];
} cb_test_ctx;

static int on_test_req(emk_server *srv, const char *name, emk_proto proto, void *user) {
    cb_test_ctx *ctx = (cb_test_ctx *)user;
    ctx->req_hits++;
    ctx->last_proto = proto;
    emk_strlcpy(ctx->last_req, name, sizeof ctx->last_req);
    if (ctx->reject) return EMK_ERR_AUTH;
    emk_stream *st = emk_stream_find(srv, name);
    if (!st) {
        st = emk_stream_create(srv, name);
        static const uint8_t au[] = {
            0, 0, 0, 1, 0x67, 0x42, 0x80, 0x1e, 0x96, 0x54,
            0, 0, 0, 1, 0x68, 0xce, 0x38, 0x80,
            0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21
        };
        if (st) {
            emk_frame f = {EMK_CODEC_H264, 1, 0, au, sizeof au};
            emk_stream_push(st, &f);
        }
    }
    return EMK_OK;
}

static void on_test_no_viewer(emk_server *srv, emk_stream *st, const char *name, void *user) {
    cb_test_ctx *ctx = (cb_test_ctx *)user;
    EMK_UNUSED(srv);
    ctx->no_viewer_hits++;
    emk_strlcpy(ctx->last_idle, name, sizeof ctx->last_idle);
    if (ctx->close_on_idle && st) emk_stream_close(st);
}

/* 11. 视频流请求回调（按需建流/鉴权拒绝）与流未观看回调验证 */
static void case_callbacks(void) {
    emk_server *srv = NULL;
    uint16_t port = 0;
    uint16_t rtc_port = 0;
    for (uint16_t p = 19610; p < 19640 && !srv; p++) {
        emk_config cfg;
        emk_config_init(&cfg);
        cfg.bind_ip = "127.0.0.1";
        cfg.public_ip = "127.0.0.1";
        cfg.rtsp_port = p;
        cfg.rtp_port_min = (uint16_t)(p + 3000);
        cfg.rtp_port_max = cfg.rtp_port_min;
        cfg.no_viewer_delay_ms = 0; /* 观看端断开后立即触发 */
        cfg.log_level = EMK_LOG_ERROR;
        srv = emk_server_create(&cfg);
        if (srv) {
            port = p;
            rtc_port = cfg.rtp_port_min;
        }
    }
    CHECK(srv != NULL);
    if (!srv) return;

    cb_test_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.close_on_idle = 1;
    emk_server_set_stream_callbacks(srv, on_test_req, on_test_no_viewer, &ctx);

    /* 请求尚不存在的 ondemand 流：回调中按需建流，RTSP DESCRIBE/SETUP/PLAY 全链路接通 */
    CHECK(emk_stream_find(srv, "ondemand") == NULL);
    int imm = 0;
    emk_fd fd = emk_tcp_connect_nb("127.0.0.1", port, &imm);
    CHECK(fd != EMK_FD_INVALID);
    if (fd != EMK_FD_INVALID) {
        char buf[8192], req[320];
        size_t n = 0;
        buf[0] = 0;
        snprintf(req, sizeof req, "DESCRIBE rtsp://127.0.0.1:%u/ondemand RTSP/1.0\r\nCSeq: 1\r\nAccept: application/sdp\r\n\r\n", (unsigned)port);
        CHECK(rtsp_talk(fd, srv, req, buf, sizeof buf, &n, "RTSP/1.0 200") == 0);
        CHECK(ctx.req_hits == 1 && ctx.last_proto == EMK_PROTO_RTSP && strcmp(ctx.last_req, "ondemand") == 0);
        emk_stream *st = emk_stream_find(srv, "ondemand");
        CHECK(st != NULL);

        /* 挂一个内部 tap 不应计入外部观看端人数 */
        tap_box tbox;
        memset(&tbox, 0, sizeof tbox);
        emk_tap *tap = st ? emk_stream_tap(st, on_tap, &tbox) : NULL;
        CHECK(tap != NULL && emk_stream_viewers(st) == 0 && ctx.no_viewer_hits == 0);

        n = 0;
        snprintf(req, sizeof req, "SETUP rtsp://127.0.0.1:%u/ondemand/trackID=0 RTSP/1.0\r\nCSeq: 2\r\nTransport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n\r\n", (unsigned)port);
        CHECK(rtsp_talk(fd, srv, req, buf, sizeof buf, &n, "RTSP/1.0 200") == 0);
        CHECK(ctx.req_hits == 1); /* 同一 RTSP 会话不会重复触发请求回调 */

        n = 0;
        snprintf(req, sizeof req, "PLAY rtsp://127.0.0.1:%u/ondemand RTSP/1.0\r\nCSeq: 3\r\nRange: npt=0.000-\r\n\r\n", (unsigned)port);
        CHECK(rtsp_talk(fd, srv, req, buf, sizeof buf, &n, "RTSP/1.0 200") == 0);
        CHECK(emk_stream_viewers(st) == 1);

        /* 客户端 TEARDOWN 断开 -> viewers 归零 -> 触发 on_no_viewer 并在回调内安全关闭流 */
        n = 0;
        snprintf(req, sizeof req, "TEARDOWN rtsp://127.0.0.1:%u/ondemand RTSP/1.0\r\nCSeq: 4\r\n\r\n", (unsigned)port);
        rtsp_talk(fd, srv, req, buf, sizeof buf, &n, "RTSP/1.0 200");
        emk_fd_close(fd);
        for (int i = 0; i < 10 && ctx.no_viewer_hits == 0; i++) emk_server_poll(srv, 5);
        CHECK(ctx.no_viewer_hits == 1 && strcmp(ctx.last_idle, "ondemand") == 0);
        CHECK(emk_stream_find(srv, "ondemand") == NULL);
        emk_tap_close(tap);
    }

    /* 鉴权拒绝测试（RTSP 返回 403，WebRTC 返回 EMK_ERR_AUTH） */
    ctx.reject = 1;
    fd = emk_tcp_connect_nb("127.0.0.1", port, &imm);
    if (fd != EMK_FD_INVALID) {
        char buf[2048], req[320];
        size_t n = 0;
        buf[0] = 0;
        snprintf(req, sizeof req, "DESCRIBE rtsp://127.0.0.1:%u/ denied_cam RTSP/1.0\r\n", (unsigned)port);
        snprintf(req, sizeof req, "DESCRIBE rtsp://127.0.0.1:%u/denied_cam RTSP/1.0\r\nCSeq: 1\r\n\r\n", (unsigned)port);
        CHECK(rtsp_talk(fd, srv, req, buf, sizeof buf, &n, "RTSP/1.0 403") == 0);
        emk_fd_close(fd);
    }
    if (emk_has_webrtc()) {
        char ans[256];
        CHECK(emk_webrtc_answer(srv, "denied_cam", "v=0\r\n", ans, sizeof ans) == EMK_ERR_AUTH);
    }

    /* 单次 Answer 覆盖 candidate IP，不改变 server 的默认 public_ip。 */
    ctx.reject = 0;
    if (emk_has_webrtc()) {
        static const char offer[] =
            "v=0\r\n"
            "o=- 1 1 IN IP4 127.0.0.1\r\n"
            "s=-\r\n"
            "t=0 0\r\n"
            "a=ice-ufrag:remote\r\n"
            "a=ice-pwd:remotepasswordremotepass\r\n"
            "a=setup:actpass\r\n"
            "m=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
            "a=mid:0\r\n"
            "a=recvonly\r\n"
            "a=rtpmap:96 H264/90000\r\n"
            "a=fmtp:96 packetization-mode=1;profile-level-id=42801e\r\n";
        char ans[4096], ans2[4096], candidate[128];
        CHECK(emk_webrtc_answer_for_ip(srv, "rtc_cam", offer,
                                       "192.168.4.1", ans,
                                       sizeof ans) == EMK_OK);
        snprintf(candidate, sizeof candidate,
                 "a=candidate:1 1 udp 2130706431 192.168.4.1 %u typ host",
                 (unsigned)rtc_port);
        CHECK(strstr(ans, candidate) != NULL);
        CHECK(emk_webrtc_answer_for_ip(srv, "rtc_cam", offer,
                                       "192.168.4.1", ans2,
                                       sizeof ans2) == EMK_OK);
        CHECK(strstr(ans2, candidate) != NULL);
        {
            char ufrag1[24], pwd1[40], ufrag2[24], pwd2[40];
            uint8_t req1[128], req2[128], resp[256];
            size_t req1_len, req2_len;
            struct sockaddr_in dst, from;
            emk_fd c1 = emk_udp_bind("127.0.0.1", 0);
            emk_fd c2 = emk_udp_bind("127.0.0.1", 0);
            int got1 = 0, got2 = 0;
            CHECK(sdp_attr_value(ans, "a=ice-ufrag:", ufrag1,
                                 sizeof ufrag1) == 0);
            CHECK(sdp_attr_value(ans, "a=ice-pwd:", pwd1,
                                 sizeof pwd1) == 0);
            CHECK(sdp_attr_value(ans2, "a=ice-ufrag:", ufrag2,
                                 sizeof ufrag2) == 0);
            CHECK(sdp_attr_value(ans2, "a=ice-pwd:", pwd2,
                                 sizeof pwd2) == 0);
            CHECK(c1 != EMK_FD_INVALID && c2 != EMK_FD_INVALID);
            CHECK(emk_resolve("127.0.0.1", rtc_port, &dst) == 0);
            req1_len = make_stun_request(req1, sizeof req1, ufrag1,
                                         pwd1, 1);
            req2_len = make_stun_request(req2, sizeof req2, ufrag2,
                                         pwd2, 33);
            CHECK(req1_len > 0 && req2_len > 0);
            CHECK(emk_sendto_nb(c1, req1, req1_len, &dst) > 0);
            CHECK(emk_sendto_nb(c2, req2, req2_len, &dst) > 0);
            for (int i = 0; i < 20 && (!got1 || !got2); i++) {
                int n;
                emk_server_poll(srv, 5);
                n = emk_recvfrom_nb(c1, resp, sizeof resp, &from);
                if (n > 0) got1 = emk_stun_is(resp, (size_t)n);
                n = emk_recvfrom_nb(c2, resp, sizeof resp, &from);
                if (n > 0) got2 = emk_stun_is(resp, (size_t)n);
            }
            CHECK(got1 && got2);
            emk_fd_close(c1);
            emk_fd_close(c2);
        }
        CHECK(strcmp(emk_server_ip(srv), "127.0.0.1") == 0);
    }

    /* 延时触发模式验证（新建流持续 30ms 无人观看自动通知） */
    ctx.close_on_idle = 0;
    ctx.no_viewer_hits = 0;
    emk_server_set_no_viewer_delay(srv, 30);
    emk_stream *idle_st = emk_stream_create(srv, "idle_cam");
    CHECK(idle_st != NULL);
    for (int i = 0; i < 15 && ctx.no_viewer_hits == 0; i++) emk_server_poll(srv, 10);
    CHECK(ctx.no_viewer_hits == 1 && strcmp(ctx.last_idle, "idle_cam") == 0);

    emk_server_destroy(srv);
}

typedef struct mem_sink {
    uint8_t *buf;
    size_t cap;
    size_t len;
    int done;
    int status;
    uint32_t frames;
    uint64_t bytes;
} mem_sink;

static int on_mem_write(const void *data, size_t len, void *user) {
    mem_sink *m = (mem_sink *)user;
    if (m->len + len > m->cap) return -1;
    memcpy(m->buf + m->len, data, len);
    m->len += len;
    return 0;
}

static void on_mem_done(emk_stream *st, int status, uint32_t frames, uint64_t bytes, void *user) {
    mem_sink *m = (mem_sink *)user;
    EMK_UNUSED(st);
    m->done = 1;
    m->status = status;
    m->frames = frames;
    m->bytes = bytes;
}

static uint32_t test_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static int test_find_box(const uint8_t *buf, size_t begin, size_t end, const char type[4],
                         size_t *box_pos, size_t *box_size) {
    size_t p = begin;
    while (p + 8 <= end) {
        uint32_t n = test_be32(buf + p);
        if (n < 8 || (size_t)n > end - p) return 0;
        if (memcmp(buf + p + 4, type, 4) == 0) {
            if (box_pos) *box_pos = p;
            if (box_size) *box_size = n;
            return 1;
        }
        p += n;
    }
    return 0;
}

static uint64_t test_stts_duration(const uint8_t *buf, size_t len) {
    size_t moov = 0, moov_n = 0, trak = 0, trak_n = 0, mdia = 0, mdia_n = 0;
    size_t minf = 0, minf_n = 0, stbl = 0, stbl_n = 0, stts = 0, stts_n = 0;
    if (!test_find_box(buf, 0, len, "moov", &moov, &moov_n) ||
        !test_find_box(buf, moov + 8, moov + moov_n, "trak", &trak, &trak_n) ||
        !test_find_box(buf, trak + 8, trak + trak_n, "mdia", &mdia, &mdia_n) ||
        !test_find_box(buf, mdia + 8, mdia + mdia_n, "minf", &minf, &minf_n) ||
        !test_find_box(buf, minf + 8, minf + minf_n, "stbl", &stbl, &stbl_n) ||
        !test_find_box(buf, stbl + 8, stbl + stbl_n, "stts", &stts, &stts_n) ||
        stts_n < 16)
        return 0;
    uint32_t entries = test_be32(buf + stts + 12);
    size_t q = stts + 16;
    uint64_t total = 0;
    for (uint32_t i = 0; i < entries; i++) {
        if (q + 8 > stts + stts_n) return 0;
        total += (uint64_t)test_be32(buf + q) * test_be32(buf + q + 4);
        q += 8;
    }
    return total;
}

static uint32_t test_mp4_declared_duration(const uint8_t *buf, size_t len,
                                           const char type[4]) {
    size_t moov = 0, moov_n = 0, box = 0, box_n = 0;
    if (!test_find_box(buf, 0, len, "moov", &moov, &moov_n)) return 0;
    if (memcmp(type, "mvhd", 4) == 0) {
        if (!test_find_box(buf, moov + 8, moov + moov_n, "mvhd", &box, &box_n) ||
            box_n < 28)
            return 0;
        return test_be32(buf + box + 24);
    }
    if (memcmp(type, "tkhd", 4) == 0 || memcmp(type, "mdhd", 4) == 0) {
        size_t trak = 0, trak_n = 0;
        if (!test_find_box(buf, moov + 8, moov + moov_n, "trak", &trak, &trak_n))
            return 0;
        if (memcmp(type, "tkhd", 4) == 0) {
            if (!test_find_box(buf, trak + 8, trak + trak_n, "tkhd", &box, &box_n) ||
                box_n < 32)
                return 0;
            return test_be32(buf + box + 28);
        }
        size_t mdia = 0, mdia_n = 0;
        if (!test_find_box(buf, trak + 8, trak + trak_n, "mdia", &mdia, &mdia_n) ||
            !test_find_box(buf, mdia + 8, mdia + mdia_n, "mdhd", &box, &box_n) ||
            box_n < 28)
            return 0;
        return test_be32(buf + box + 24);
    }
    return 0;
}

static uint8_t *test_read_file(const char *path, size_t *size) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *buf = n > 0 ? (uint8_t *)malloc((size_t)n) : NULL;
    if (!buf || fread(buf, 1, (size_t)n, fp) != (size_t)n) {
        free(buf);
        buf = NULL;
        n = 0;
    }
    fclose(fp);
    *size = (size_t)n;
    return buf;
}

/* 12. 提前预录（默认 60 秒窗口裁剪 + 动态调时长）与 MP4 / Annex-B 录制验证 */
static void case_prerecord(void) {
    emk_config cfg;
    emk_config_init(&cfg);
    /* 验证默认最长预录为 60 秒（60000ms），默认续录时长为 60 秒 */
    CHECK(cfg.prerecord_ms == 60000);
    CHECK(cfg.record_duration_ms == 60000);
    cfg.bind_ip = "127.0.0.1";
    cfg.public_ip = "127.0.0.1";
    cfg.rtsp_port = 0;
    cfg.log_level = EMK_LOG_ERROR;
    emk_server *srv = emk_server_create(&cfg);
    CHECK(srv != NULL);
    if (!srv) return;

    emk_stream *st = emk_stream_create(srv, "dvr");
    CHECK(st != NULL);

    static const uint8_t idr_au[] = {
        0, 0, 0, 1, 0x67, 0x42, 0x80, 0x1e, 0x96, 0x54, 0x0f, 0x08, 0x80,
        0, 0, 0, 1, 0x68, 0xce, 0x38, 0x80,
        0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21, 0x11, 0x22, 0x33, 0x44
    };
    static const uint8_t p_au[] = {
        0, 0, 0, 1, 0x41, 0x9a, 0x22, 0x33, 0x44, 0x55
    };

    /* 推入 90 秒视频（每秒 1 帧，每 5 秒 1 个关键帧），验证默认最长保留最近 60 秒 */
    for (int sec = 0; sec < 90; sec++) {
        int is_key = (sec % 5) == 0;
        emk_frame f = {
            EMK_CODEC_H264, is_key, (int64_t)sec * 1000,
            is_key ? idr_au : p_au, is_key ? sizeof idr_au : sizeof p_au
        };
        CHECK(emk_stream_push(st, &f) == EMK_OK);
    }

    emk_record_info info;
    CHECK(emk_record_status(st, &info) == EMK_OK);
    CHECK(info.prerecord_max_ms == 60000);
    CHECK(info.buffered_ms >= 60000 && info.buffered_ms <= 66000);
    CHECK(info.buffered_frames >= 60 && info.buffered_frames <= 66);

    /* 动态调小最大预录窗口到 20 秒，验证环形缓冲立即裁剪生效 */
    CHECK(emk_stream_set_prerecord(st, 20000, 0) == EMK_OK);
    CHECK(emk_record_status(st, &info) == EMK_OK);
    CHECK(info.prerecord_max_ms == 20000);
    CHECK(info.buffered_ms >= 20000 && info.buffered_ms <= 26000);

    /* 启动「预录回溯 + 3 秒续录」输出为标准 MP4 */
    mem_sink sink;
    memset(&sink, 0, sizeof sink);
    sink.cap = 256 * 1024;
    sink.buf = (uint8_t *)malloc(sink.cap);
    CHECK(sink.buf != NULL);
    if (sink.buf) {
        emk_server_set_record_defaults(srv, 20000, 3000);
        CHECK(emk_record_start(st, EMK_RECORD_MP4, -1, -1, on_mem_write, on_mem_done, &sink) == EMK_OK);
        CHECK(!sink.done);
        for (int sec = 90; sec <= 93; sec++) {
            emk_frame f = {EMK_CODEC_H264, (sec % 5) == 0, (int64_t)sec * 1000, p_au, sizeof p_au};
            emk_stream_push(st, &f);
        }
        CHECK(sink.done && sink.status == EMK_OK);
        CHECK(sink.frames >= 24 && sink.bytes == sink.len);
        CHECK(contains(sink.buf, sink.len, "ftyp"));
        CHECK(contains(sink.buf, sink.len, "moov"));
        CHECK(contains(sink.buf, sink.len, "avc1"));
        CHECK(contains(sink.buf, sink.len, "avcC"));
        CHECK(contains(sink.buf, sink.len, "stts"));
        CHECK(contains(sink.buf, sink.len, "mdat"));
        CHECK(!contains(sink.buf, sink.len, "moof"));

        /* 同一路流可同时启动多个任务，每个任务都独立收到输出与完成回调。 */
        mem_sink parallel[2];
        memset(parallel, 0, sizeof parallel);
        for (int i = 0; i < 2; i++) {
            parallel[i].cap = 256 * 1024;
            parallel[i].buf = (uint8_t *)malloc(parallel[i].cap);
            CHECK(parallel[i].buf != NULL);
        }
        if (parallel[0].buf && parallel[1].buf) {
            CHECK(emk_record_start(st, EMK_RECORD_MP4, 5000, 10000,
                                   on_mem_write, on_mem_done, &parallel[0]) == EMK_OK);
            CHECK(emk_record_start(st, EMK_RECORD_ANNEXB, 5000, 10000,
                                   on_mem_write, on_mem_done, &parallel[1]) == EMK_OK);
            CHECK(emk_record_status(st, &info) == EMK_OK);
            CHECK(info.recording == 1 && info.active_tasks == 2);
            for (int sec = 94; sec <= 96; sec++) {
                emk_frame f = {EMK_CODEC_H264, sec == 95, (int64_t)sec * 1000,
                               sec == 95 ? idr_au : p_au,
                               sec == 95 ? sizeof idr_au : sizeof p_au};
                CHECK(emk_stream_push(st, &f) == EMK_OK);
            }
            CHECK(emk_record_stop(st) == EMK_OK);
            CHECK(parallel[0].done && parallel[1].done);
            CHECK(parallel[0].status == EMK_OK && parallel[1].status == EMK_OK);
            CHECK(parallel[0].len > 0 && parallel[1].len > 0);
            CHECK(contains(parallel[0].buf, parallel[0].len, "stts"));
            CHECK(!contains(parallel[0].buf, parallel[0].len, "moof"));
            CHECK(emk_record_status(st, &info) == EMK_OK);
            CHECK(info.recording == 0 && info.active_tasks == 0);
        }
        free(parallel[0].buf);
        free(parallel[1].buf);

        /* 普通 MP4：时长在 stts，并同样写入 mvhd/tkhd/mdhd。没有 moof。 */
        const char *duration_path = "emk-duration-self-test.mp4";
        remove(duration_path);
        emk_stream *duration_st = emk_stream_create(srv, "duration");
        CHECK(duration_st != NULL);
        if (duration_st) {
            const int64_t pts[] = {0, 6, 129, 169};
            for (size_t i = 0; i < sizeof pts / sizeof pts[0]; i++) {
                emk_frame f = {
                    EMK_CODEC_H264, i == 0, pts[i],
                    i == 0 ? idr_au : p_au,
                    i == 0 ? sizeof idr_au : sizeof p_au
                };
                CHECK(emk_stream_push(duration_st, &f) == EMK_OK);
            }
            CHECK(emk_record_start_file(duration_st, duration_path, EMK_RECORD_MP4,
                                        -1, 0, NULL, NULL) == EMK_OK);
            size_t duration_len = 0;
            uint8_t *duration_mp4 = test_read_file(duration_path, &duration_len);
            CHECK(duration_mp4 != NULL);
            if (duration_mp4) {
                uint64_t ticks = test_stts_duration(duration_mp4, duration_len);
                CHECK(ticks == 18810u); /* (6 + 123 + 40 + 40) ms * 90 */
                CHECK(test_mp4_declared_duration(duration_mp4, duration_len, "mvhd") == ticks);
                CHECK(test_mp4_declared_duration(duration_mp4, duration_len, "tkhd") == ticks);
                CHECK(test_mp4_declared_duration(duration_mp4, duration_len, "mdhd") == ticks);
                CHECK(!test_find_box(duration_mp4, 0, duration_len, "moof", NULL, NULL));
                CHECK(!test_find_box(duration_mp4, 0, duration_len, "mvex", NULL, NULL));
            }
            free(duration_mp4);
        }
        remove(duration_path);

        /* 封面写入 moov 末尾。moov 在 mdat 之后，前面的 ftyp/mdat 逐字节不变。 */
        const char *cover_path = "emk-cover-self-test.mp4";
        remove(cover_path);
        CHECK(emk_record_start_file(st, cover_path, EMK_RECORD_MP4, 5000, 0, NULL, NULL) == EMK_OK);
        size_t before_len = 0, after_len = 0;
        uint8_t *before = test_read_file(cover_path, &before_len);
        CHECK(before != NULL);
        size_t old_moov = 0, old_moov_n = 0;
        CHECK(before && test_find_box(before, 0, before_len, "moov", &old_moov, &old_moov_n));
        static const uint8_t jpeg[] = {0xff, 0xd8, 0xff, 0xe0, 0x00, 0x02, 0xff, 0xd9};
        CHECK(emk_record_set_mp4_cover(cover_path, jpeg, sizeof jpeg) == EMK_OK);
        uint8_t *after = test_read_file(cover_path, &after_len);
        CHECK(after != NULL && after_len > before_len);
        size_t moov = 0, moov_n = 0, udta = 0, udta_n = 0;
        size_t meta = 0, meta_n = 0, ilst = 0, ilst_n = 0, covr = 0, covr_n = 0;
        CHECK(after && test_find_box(after, 0, after_len, "moov", &moov, &moov_n));
        CHECK(after && test_find_box(after, moov + 8, moov + moov_n, "udta", &udta, &udta_n));
        CHECK(after && test_find_box(after, udta + 8, udta + udta_n, "meta", &meta, &meta_n));
        CHECK(after && test_find_box(after, meta + 12, meta + meta_n, "ilst", &ilst, &ilst_n));
        CHECK(after && test_find_box(after, ilst + 8, ilst + ilst_n, "covr", &covr, &covr_n));
        if (before && after && old_moov_n && moov_n) {
            size_t old_suffix = old_moov + old_moov_n;
            size_t new_suffix = moov + moov_n;
            CHECK(before_len - old_suffix == after_len - new_suffix);
            CHECK(memcmp(before + old_suffix, after + new_suffix, before_len - old_suffix) == 0);
            CHECK(old_moov > 0 && moov == old_moov);
            CHECK(memcmp(before, after, old_moov) == 0);
            CHECK(test_find_box(before, 0, old_moov, "mdat", NULL, NULL));
        }
        free(before);
        free(after);
        remove(cover_path);

        /* H.265 真实模拟帧预录立即导出 MP4 校验 (hvc1 / hvcC) */
        emk_stream *st265 = emk_stream_create(srv, "dvr265");
        uint8_t *sim = (uint8_t *)malloc(96 * 1024);
        size_t slen = 0;
        if (st265 && sim && test_sim_build_frame(EMK_CODEC_H265, SIM_SCENE_THERMAL, 0, 1, sim, 96 * 1024, &slen) == EMK_OK) {
            emk_frame f265 = {EMK_CODEC_H265, 1, 0, sim, slen};
            emk_stream_push(st265, &f265);
            f265.pts_ms = 100;
            emk_stream_push(st265, &f265);
            sink.len = 0;
            sink.done = 0;
            CHECK(emk_record_start(st265, EMK_RECORD_MP4, -1, 0, on_mem_write, on_mem_done, &sink) == EMK_OK);
            CHECK(sink.done && sink.status == EMK_OK && sink.frames == 2);
            CHECK(contains(sink.buf, sink.len, "hvc1"));
            CHECK(contains(sink.buf, sink.len, "hvcC"));
        }
        free(sim);
        free(sink.buf);
    }

    emk_server_destroy(srv);
}

#if EMK_WITH_WEBRTC && EMK_HAVE_MBEDTLS
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/ssl.h"

typedef struct {
    uint8_t pkt[12][2048];
    int len[12];
    int r, n;
} dtls_q;

typedef struct {
    dtls_q in;
    dtls_q out;
} dtls_pipe;

static int pipe_send(void *ctx, const unsigned char *buf, size_t len) {
    dtls_pipe *p = (dtls_pipe *)ctx;
    if (len > sizeof p->out.pkt[0] || p->out.n >= 12) return MBEDTLS_ERR_SSL_WANT_WRITE;
    int i = (p->out.r + p->out.n) % 12;
    memcpy(p->out.pkt[i], buf, len);
    p->out.len[i] = (int)len;
    p->out.n++;
    return (int)len;
}

static int pipe_recv(void *ctx, unsigned char *buf, size_t len) {
    dtls_pipe *p = (dtls_pipe *)ctx;
    if (!p->in.n) return MBEDTLS_ERR_SSL_WANT_READ;
    int n = p->in.len[p->in.r];
    if ((size_t)n > len) return MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
    memcpy(buf, p->in.pkt[p->in.r], (size_t)n);
    p->in.r = (p->in.r + 1) % 12;
    p->in.n--;
    return n;
}

static void pipe_push(dtls_q *q, const uint8_t *buf, int n) {
    if (n <= 0 || q->n >= 12 || (size_t)n > sizeof q->pkt[0]) return;
    int i = (q->r + q->n) % 12;
    memcpy(q->pkt[i], buf, (size_t)n);
    q->len[i] = n;
    q->n++;
}

typedef struct {
    uint32_t int_ms, fin_ms;
} dtls_tm;

static void tm_set(void *ctx, uint32_t int_ms, uint32_t fin_ms) {
    dtls_tm *t = (dtls_tm *)ctx;
    t->int_ms = int_ms;
    t->fin_ms = fin_ms;
}

static int tm_get(void *ctx) {
    dtls_tm *t = (dtls_tm *)ctx;
    if (t->fin_ms == 0) return -1;
    (void)t->int_ms;
    return 0;
}

static int write_hello_frag(uint8_t *out, int cap, const uint8_t *orig, uint32_t total, uint32_t frag_off,
                            uint32_t frag_len, int seq_add) {
    int rec = 12 + (int)frag_len;
    if (13 + rec > cap) return -1;
    memcpy(out, orig, 13);
    if (seq_add) {
        unsigned carry = 1;
        for (int i = 10; i >= 5 && carry; i--) {
            unsigned v = out[i] + carry;
            out[i] = (uint8_t)v;
            carry = v >> 8;
        }
    }
    out[11] = (uint8_t)(rec >> 8);
    out[12] = (uint8_t)rec;
    uint8_t *hs = out + 13;
    hs[0] = 1;
    hs[1] = (uint8_t)(total >> 16);
    hs[2] = (uint8_t)(total >> 8);
    hs[3] = (uint8_t)total;
    hs[4] = orig[17];
    hs[5] = orig[18];
    hs[6] = (uint8_t)(frag_off >> 16);
    hs[7] = (uint8_t)(frag_off >> 8);
    hs[8] = (uint8_t)frag_off;
    hs[9] = (uint8_t)(frag_len >> 16);
    hs[10] = (uint8_t)(frag_len >> 8);
    hs[11] = (uint8_t)frag_len;
    memcpy(hs + 12, orig + 25 + frag_off, frag_len);
    return 13 + rec;
}

static int split_client_hello(const uint8_t *pkt, int n, uint8_t *a, int *an, uint8_t *b, int *bn) {
    if (n < 25 || pkt[0] != 22) return 0;
    int rec = (pkt[11] << 8) | pkt[12];
    if (13 + rec != n || rec < 14) return 0;
    const uint8_t *hs = pkt + 13;
    if (hs[0] != 1) return 0;
    uint32_t total = ((uint32_t)hs[1] << 16) | ((uint32_t)hs[2] << 8) | hs[3];
    uint32_t off = ((uint32_t)hs[6] << 16) | ((uint32_t)hs[7] << 8) | hs[8];
    uint32_t flen = ((uint32_t)hs[9] << 16) | ((uint32_t)hs[10] << 8) | hs[11];
    if (off != 0 || flen != total || total < 2 || 12 + total != (uint32_t)rec) return 0;
    uint32_t mid = total / 2;
    *an = write_hello_frag(a, 2048, pkt, total, 0, mid, 0);
    *bn = write_hello_frag(b, 2048, pkt, total, mid, total - mid, 1);
    return *an > 0 && *bn > 0;
}

/* 11. DTLS-SRTP 分片 ClientHello 重组握手与证书指纹校验 */
static void case_dtls(void) {
    emk_dtls *srv = emk_dtls_create(1);
    CHECK(srv != NULL);
    if (!srv) return;

    mbedtls_entropy_context ent;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ssl_config conf;
    mbedtls_ssl_context cli;
    mbedtls_entropy_init(&ent);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_ssl_init(&cli);
    mbedtls_ssl_config_init(&conf);
    const char *pers = "emk-cli";
    int ok = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const unsigned char *)pers, strlen(pers)) == 0;
    ok = ok && mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                           MBEDTLS_SSL_PRESET_DEFAULT) == 0;
    static const mbedtls_ssl_srtp_profile profiles[] = {MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80, MBEDTLS_TLS_SRTP_UNSET};
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
    ok = ok && mbedtls_ssl_conf_dtls_srtp_protection_profiles(&conf, profiles) == 0;
    mbedtls_ssl_conf_srtp_mki_value_supported(&conf, MBEDTLS_SSL_DTLS_SRTP_MKI_UNSUPPORTED);
    ok = ok && mbedtls_ssl_setup(&cli, &conf) == 0;
    mbedtls_ssl_set_hostname(&cli, "emk");

    dtls_pipe pipe;
    dtls_tm tm;
    memset(&pipe, 0, sizeof pipe);
    memset(&tm, 0, sizeof tm);
    mbedtls_ssl_set_bio(&cli, &pipe, pipe_send, pipe_recv, NULL);
    mbedtls_ssl_set_timer_cb(&cli, &tm, tm_set, tm_get);
    int cret = MBEDTLS_ERR_SSL_WANT_READ;
    int split_done = 0;
    for (int i = 0; i < 40 && ok && (cret != 0 || !emk_dtls_done(srv)); i++) {
        if (cret != 0) cret = mbedtls_ssl_handshake(&cli);
        while (pipe.out.n) {
            uint8_t *pkt = pipe.out.pkt[pipe.out.r];
            int n = pipe.out.len[pipe.out.r];
            pipe.out.r = (pipe.out.r + 1) % 12;
            pipe.out.n--;
            uint8_t fa[2048], fb[2048];
            int an = 0, bn = 0;
            if (!split_done && split_client_hello(pkt, n, fa, &an, fb, &bn)) {
                split_done = 1;
                emk_dtls_input(srv, fa, (size_t)an);
                emk_dtls_input(srv, fb, (size_t)bn);
            } else {
                emk_dtls_input(srv, pkt, (size_t)n);
            }
            uint8_t ob[2048];
            for (;;) {
                int m = emk_dtls_take_output(srv, ob, sizeof ob);
                if (m <= 0) break;
                pipe_push(&pipe.in, ob, m);
            }
        }
        if (cret != 0 && cret != MBEDTLS_ERR_SSL_WANT_READ && cret != MBEDTLS_ERR_SSL_WANT_WRITE) break;
    }
    CHECK(split_done);
    CHECK(emk_dtls_done(srv));
    CHECK(cret == 0);
    const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&cli);
    char fp[100];
    CHECK(peer != NULL && emk_dtls_fingerprint(srv, fp, sizeof fp) == EMK_OK);
    if (peer) {
        uint8_t hash[32];
        char got[100];
        emk_sha256(peer->raw.p, peer->raw.len, hash);
        emk_hex_colon(hash, 32, got, sizeof got);
        CHECK(strcmp(fp, got) == 0);
    }
    mbedtls_ssl_free(&cli);
    mbedtls_ssl_config_free(&conf);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&ent);
    emk_dtls_destroy(srv);
}
#endif

#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
static void case_hw_osd(void) {
    CHECK(emk_osd_version() != NULL);

    emk_osd_caps caps;
    memset(&caps, 0, sizeof caps);
    caps.struct_size = sizeof caps;
    int prc = emk_osd_probe(&caps);

    emk_osd_config cfg;
    emk_osd_config_init(&cfg);
    CHECK(cfg.struct_size == sizeof cfg);
    cfg.backend = (prc == EMK_OK && caps.available) ? EMK_OSD_BACKEND_AUTO : EMK_OSD_BACKEND_MOCK;
    cfg.bitrate_bps = 1500000u;
    cfg.fps = 25;

    emk_osd_session *s = emk_osd_open(&cfg);
    CHECK(s != NULL);
    if (!s) return;

    /* 校验外部标准 .ttf 直读与多语言字形映射 */
    const char *tpath = "plugins/osd/examples/sample_multilang.ttf";
    emk_osd_font *fnt = emk_osd_font_load_file(tpath, 24);
#ifdef EMK_OSD_DEFAULT_TTF
    if (!fnt) fnt = emk_osd_font_load_file(EMK_OSD_DEFAULT_TTF, 24);
#endif
    if (fnt) {
        CHECK(emk_osd_font_has_glyph(fnt, 0x901Au) == 1);
        CHECK(emk_osd_font_has_glyph(fnt, 0x30ABu) == 1);
        CHECK(emk_osd_font_has_glyph(fnt, 0x041Au) == 1);
        CHECK(emk_osd_set_font(s, fnt) == EMK_OK);
        emk_osd_font_free(fnt);
    }

    CHECK(emk_osd_set_label_style(s, 0xFFFFFFFFu, 0x90101824u, 1) == EMK_OK);
    CHECK(emk_osd_set_label(s, 16, 16, "通道01 OSD OK 12:00:00") == EMK_OK);

    uint8_t *in_buf = (uint8_t *)malloc(65536);
    uint8_t *out_buf = (uint8_t *)malloc(262144);
    CHECK(in_buf != NULL && out_buf != NULL);
    if (in_buf && out_buf) {
        size_t flen = 0;
        CHECK(test_sim_build_frame(EMK_CODEC_H264, SIM_SCENE_BARS, 0, 1, in_buf, 65536, &flen) == EMK_OK);
        emk_frame inf = {EMK_CODEC_H264, 1, 1234, in_buf, flen};
        emk_frame outf = {0};
        CHECK(emk_osd_push(s, &inf) == EMK_OK);

        int got = 0;
        for (int w = 0; w < 100; w++) {
            if (emk_osd_take(s, &outf, out_buf, 262144) == EMK_OK) {
                got = 1;
                break;
            }
            int64_t t0 = emk_now_ms();
            while (emk_now_ms() - t0 < 2) {}
        }
        CHECK(got == 1);
        CHECK(outf.pts_ms == 1234 && outf.keyframe == 1 && outf.size > 0);
    }
    free(in_buf);
    free(out_buf);
    emk_osd_close(s);
}
#endif

typedef struct case_entry {
    const char *id;
    const char *title;
    const char *apis;
    void (*fn)(void);
} case_entry;

static const case_entry CASES[] = {
    {"crypto", "密码学与摘要向量", "emk_md5 / sha1 / sha256 / hmac / aes128 / digest", case_crypto},
    {"srtp", "SRTP 密钥派生与防重放", "emk_srtp_derive / protect / unprotect", case_srtp},
    {"media_rtp", "模拟帧 / Annex-B 切分 / RTP 封解包", "emk_au_parser_* / emk_rtp_pack_annexb / depay", case_media_rtp},
    {"ps_mux", "GB28181 MPEG-PS 封装", "emk_ps_mux_frame / emk_crc32_mpeg", case_ps_mux},
    {"stun_sdp", "ICE-lite STUN 与 SDP 协商", "emk_stun_* / emk_sdp_answer", case_stun_sdp},
    {"stream_api", "流生命周期、GOP 回放与 IDR 标志", "emk_stream_create / push / tap / take_idr_request", case_stream_api},
    {"rtsp", "RTSP 推拉回环与 TCP 拥塞丢帧恢复", "emk_pull_rtsp / emk_pull_stop / RTSP server", case_rtsp},
    {"gb28181", "GB28181 注册鉴权与 INVITE 应答", "emk_gb28181_start / stop / registered", case_gb28181},
    {"port_sys", "RTOS 系统时钟与自定义堆零泄漏", "emk_sys_set / emk_server_create / poll", case_port_sys},
    {"callbacks", "流请求回调与流未观看回调", "emk_server_set_stream_callbacks / viewers", case_callbacks},
    {"prerecord", "提前预录(默认60s可调)与MP4录制", "emk_record_start / stop / set_prerecord", case_prerecord},
    {"web_api", "测试网页与 HTTP 接口服务", "GET / · /api/status · /api/record/start", case_web_api},
#if EMK_WITH_WEBRTC && EMK_HAVE_MBEDTLS
    {"dtls", "DTLS-SRTP 分片 ClientHello 握手", "emk_dtls_create / input / fingerprint / copy_keys", case_dtls},
#endif
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
    {"hw_osd", "硬件编解码 OSD 叠加与外部 TTF 多语言", "emk_osd_probe / open / push / take / font_load_file", case_hw_osd},
#endif
};

int test_suite_count(void) {
    return (int)(sizeof(CASES) / sizeof(CASES[0]));
}

const char *test_suite_id(int index) {
    return (index >= 0 && index < test_suite_count()) ? CASES[index].id : "";
}

const char *test_suite_title(int index) {
    return (index >= 0 && index < test_suite_count()) ? CASES[index].title : "";
}

const char *test_suite_apis(int index) {
    return (index >= 0 && index < test_suite_count()) ? CASES[index].apis : "";
}

int test_suite_run(const char *case_id, test_case_result *results, int max_results, int *out_count) {
    int want_all = (!case_id || !case_id[0] || strcmp(case_id, "all") == 0);
    int n = 0;
    int fail_cases = 0;
    int total = test_suite_count();

    /* 确保网络子系统已引用，防止单个测试提前 cleanup */
    emk_net_startup();
    for (int i = 0; i < total && n < max_results; i++) {
        if (!want_all && strcmp(CASES[i].id, case_id) != 0) continue;
        g_checks = 0;
        g_fails = 0;
        g_detail[0] = 0;
        int64_t t0 = emk_now_ms();
        CASES[i].fn();
        int elapsed = (int)(emk_now_ms() - t0);

        results[n].id = CASES[i].id;
        results[n].title = CASES[i].title;
        results[n].apis = CASES[i].apis;
        results[n].passed = (g_fails == 0);
        results[n].checks = g_checks;
        results[n].fails = g_fails;
        results[n].elapsed_ms = elapsed;
        if (g_fails == 0) snprintf(results[n].detail, sizeof results[n].detail, "ok");
        else {
            snprintf(results[n].detail, sizeof results[n].detail, "%s", g_detail[0] ? g_detail : "failed");
            fail_cases++;
        }
        n++;
    }
    emk_net_cleanup();
    if (out_count) *out_count = n;
    return fail_cases;
}

int test_suite_cli(const char *case_id) {
    test_case_result res[EMK_TEST_MAX_CASES];
    int count = 0;
    int64_t t0 = emk_now_ms();
    int failed = test_suite_run(case_id, res, EMK_TEST_MAX_CASES, &count);
    int elapsed = (int)(emk_now_ms() - t0);
    if (count == 0) {
        fprintf(stderr, "未知测试模块: %s\n", case_id ? case_id : "");
        return 2;
    }
    int checks = 0;
    for (int i = 0; i < count; i++) {
        checks += res[i].checks;
        printf("  [%s] %-11s %-34s (%3d 项, %3d ms)%s%s\n",
               res[i].passed ? "PASS" : "FAIL",
               res[i].id, res[i].title, res[i].checks, res[i].elapsed_ms,
               res[i].passed ? "" : " -> ", res[i].passed ? "" : res[i].detail);
    }
    if (failed) {
        fprintf(stderr, "%d/%d 模块失败 (共校验 %d 项)\n", failed, count, checks);
        return 1;
    }
    printf("emk tests ok (%d 模块, %d 项校验, %d ms)\n", count, checks, elapsed);
    return 0;
}
