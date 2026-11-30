#include "internal.h"

/* MPEG-2 PS，只封一路视频。GB28181 的 RTP 载荷用它。 */

typedef struct emk_bw {
    uint8_t *buf;
    size_t cap;
    size_t nbits;
} emk_bw;

static void bw_init(emk_bw *b, uint8_t *buf, size_t cap) {
    b->buf = buf;
    b->cap = cap;
    b->nbits = 0;
    if (cap) memset(buf, 0, cap);
}

static int bw_put(emk_bw *b, uint32_t v, int n) {
    if (n <= 0 || n > 32) return -1;
    if ((b->nbits + (size_t)n + 7) / 8 > b->cap) return -1;
    for (int i = n - 1; i >= 0; i--) {
        size_t bit = b->nbits++;
        if ((v >> i) & 1u) b->buf[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7));
    }
    return 0;
}

static size_t bw_bytes(const emk_bw *b) { return (b->nbits + 7) / 8; }

static int write_pack(uint8_t *out, size_t cap, uint64_t scr, uint32_t mux_rate) {
    emk_bw b;
    bw_init(&b, out, cap);
    scr &= 0x1ffffffffull;
    if (bw_put(&b, 0x000001ba, 32) ||
        bw_put(&b, 0x1, 2) ||
        bw_put(&b, (uint32_t)((scr >> 30) & 7), 3) ||
        bw_put(&b, 1, 1) ||
        bw_put(&b, (uint32_t)((scr >> 15) & 0x7fff), 15) ||
        bw_put(&b, 1, 1) ||
        bw_put(&b, (uint32_t)(scr & 0x7fff), 15) ||
        bw_put(&b, 1, 1) ||
        bw_put(&b, 0, 9) ||
        bw_put(&b, 1, 1) ||
        bw_put(&b, mux_rate & 0x3fffff, 22) ||
        bw_put(&b, 1, 1) ||
        bw_put(&b, 1, 1) ||
        bw_put(&b, 0x1f, 5) ||
        bw_put(&b, 0, 3))
        return -1;
    return (int)bw_bytes(&b);
}

static int write_system(uint8_t *out, size_t cap, uint32_t rate_bound) {
    emk_bw b;
    bw_init(&b, out, cap);
    if (bw_put(&b, 0x000001bb, 32)) return -1;
    /* length 先占位，写完再回填 */
    if (bw_put(&b, 0, 16)) return -1;
    size_t body = b.nbits;
    if (bw_put(&b, 1, 1) ||
        bw_put(&b, rate_bound & 0x3fffff, 22) ||
        bw_put(&b, 1, 1) ||
        bw_put(&b, 0, 6) ||          /* audio_bound */
        bw_put(&b, 0, 1) ||          /* fixed_flag */
        bw_put(&b, 1, 1) ||          /* CSPS */
        bw_put(&b, 1, 1) ||
        bw_put(&b, 1, 1) ||
        bw_put(&b, 1, 1) ||
        bw_put(&b, 1, 5) ||          /* video_bound */
        bw_put(&b, 0, 1) ||
        bw_put(&b, 0x7f, 7) ||
        bw_put(&b, 0xe0, 8) ||       /* video stream */
        bw_put(&b, 3, 2) ||          /* '11' */
        bw_put(&b, 1, 1) ||          /* P-STD scale: video */
        bw_put(&b, 512, 13))         /* buffer bound */
        return -1;
    uint32_t body_bytes = (uint32_t)((b.nbits - body) / 8);
    out[4] = (uint8_t)(body_bytes >> 8);
    out[5] = (uint8_t)body_bytes;
    return (int)bw_bytes(&b);
}

static int write_psm(uint8_t *out, size_t cap, emk_codec codec) {
    if (cap < 24) return -1;
    uint8_t stream_type = (codec == EMK_CODEC_H265) ? 0x24 : 0x1b;
    /* 00 00 01 BC | len | body | crc */
    out[0] = 0;
    out[1] = 0;
    out[2] = 1;
    out[3] = 0xbc;
    /* body: 2 + 2 + 2 + 4 + 4 crc = 14, length 字段不含自身前的 6 字节，含 crc */
    uint8_t *body = out + 6;
    body[0] = 0xe0; /* current_next=1, version=0 */
    body[1] = 0xff;
    body[2] = 0x00;
    body[3] = 0x00; /* program_stream_info_length */
    body[4] = 0x00;
    body[5] = 0x04; /* one ES, 4 bytes */
    body[6] = stream_type;
    body[7] = 0xe0;
    body[8] = 0x00;
    body[9] = 0x00;
    /* 长度含 CRC。先写长度再算 CRC，整段 20 字节的 MPEG CRC 才是 0。 */
    out[4] = 0;
    out[5] = 14;
    uint32_t crc = emk_crc32_mpeg(out, 16);
    body[10] = (uint8_t)(crc >> 24);
    body[11] = (uint8_t)(crc >> 16);
    body[12] = (uint8_t)(crc >> 8);
    body[13] = (uint8_t)crc;
    return 20;
}

static void write_pts(uint8_t *p, uint64_t pts) {
    pts &= 0x1ffffffffull;
    p[0] = (uint8_t)(0x21 | (((pts >> 29) & 0x0e)));
    p[1] = (uint8_t)(pts >> 22);
    p[2] = (uint8_t)(((pts >> 14) & 0xfe) | 1);
    p[3] = (uint8_t)(pts >> 7);
    p[4] = (uint8_t)(((pts << 1) & 0xfe) | 1);
}

static int write_pes(uint8_t *out, size_t cap, const uint8_t *payload, size_t len, uint64_t pts) {
    if (cap < 14 + len || len > 65535 - 8) return -1;
    out[0] = 0;
    out[1] = 0;
    out[2] = 1;
    out[3] = 0xe0;
    uint16_t pes_len = (uint16_t)(8 + len);
    out[4] = (uint8_t)(pes_len >> 8);
    out[5] = (uint8_t)pes_len;
    out[6] = 0x80;
    out[7] = 0x80;
    out[8] = 0x05;
    write_pts(out + 9, pts);
    memcpy(out + 14, payload, len);
    return (int)(14 + len);
}

int emk_ps_mux_frame(emk_codec codec, const emk_frame *frame, int with_sys,
                     uint8_t *out, size_t cap, size_t *out_len) {
    if (!frame || !frame->data || !frame->size || !out || !out_len) return EMK_ERR_PARAM;
    uint64_t pts = (uint64_t)(frame->pts_ms < 0 ? 0 : frame->pts_ms) * 90ull;
    size_t o = 0;
    int n = write_pack(out + o, cap - o, pts, 25200);
    if (n < 0) return EMK_ERR_NOMEM;
    o += (size_t)n;
    if (with_sys || frame->keyframe) {
        n = write_system(out + o, cap - o, 25200);
        if (n < 0) return EMK_ERR_NOMEM;
        o += (size_t)n;
        n = write_psm(out + o, cap - o, codec);
        if (n < 0) return EMK_ERR_NOMEM;
        o += (size_t)n;
    }
    /* 按 PES 长度上限切开。NAL 边界不用对齐，解码器看的是里面的 Annex-B。 */
    size_t off = 0;
    while (off < frame->size) {
        size_t chunk = frame->size - off;
        if (chunk > 60000) chunk = 60000;
        n = write_pes(out + o, cap - o, frame->data + off, chunk, pts);
        if (n < 0) return EMK_ERR_NOMEM;
        o += (size_t)n;
        off += chunk;
    }
    *out_len = o;
    return EMK_OK;
}
