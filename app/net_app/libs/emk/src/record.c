#include "internal.h"

#include <limits.h>

#if !EMK_WITH_RECORD

int emk_rec_stream_init(emk_stream *st) {
    EMK_UNUSED(st);
    return EMK_OK;
}
void emk_rec_stream_free(emk_stream *st) { EMK_UNUSED(st); }
void emk_rec_stream_codec_reset(emk_stream *st) { EMK_UNUSED(st); }
void emk_rec_stream_on_frame(emk_stream *st, const emk_frame *f, int64_t mono_ms) {
    EMK_UNUSED(st);
    EMK_UNUSED(f);
    EMK_UNUSED(mono_ms);
}
int64_t emk_rec_stream_next_deadline(const emk_stream *st) {
    EMK_UNUSED(st);
    return 0;
}
void emk_rec_stream_check_deadline(emk_stream *st, int64_t now_ms) {
    EMK_UNUSED(st);
    EMK_UNUSED(now_ms);
}
int emk_stream_set_prerecord(emk_stream *stream, int max_prerecord_ms, size_t max_bytes) {
    EMK_UNUSED(stream);
    EMK_UNUSED(max_prerecord_ms);
    EMK_UNUSED(max_bytes);
    return EMK_ERR_DISABLED;
}
int emk_record_start(emk_stream *stream, emk_record_format fmt, int pre_ms, int duration_ms,
                     emk_record_write_fn write_fn, emk_record_done_fn done_fn, void *user) {
    EMK_UNUSED(stream);
    EMK_UNUSED(fmt);
    EMK_UNUSED(pre_ms);
    EMK_UNUSED(duration_ms);
    EMK_UNUSED(write_fn);
    EMK_UNUSED(done_fn);
    EMK_UNUSED(user);
    return EMK_ERR_DISABLED;
}
int emk_record_start_file(emk_stream *stream, const char *file_path, emk_record_format fmt,
                          int pre_ms, int duration_ms, emk_record_done_fn done_fn, void *user) {
    EMK_UNUSED(stream);
    EMK_UNUSED(file_path);
    EMK_UNUSED(fmt);
    EMK_UNUSED(pre_ms);
    EMK_UNUSED(duration_ms);
    EMK_UNUSED(done_fn);
    EMK_UNUSED(user);
    return EMK_ERR_DISABLED;
}
int emk_record_stop(emk_stream *stream) {
    EMK_UNUSED(stream);
    return EMK_ERR_DISABLED;
}
int emk_record_status(const emk_stream *stream, emk_record_info *info) {
    EMK_UNUSED(stream);
    if (info) memset(info, 0, sizeof *info);
    return EMK_ERR_DISABLED;
}
int emk_record_set_mp4_cover(const char *file_path, const void *jpeg_data, size_t jpeg_size) {
    EMK_UNUSED(file_path);
    EMK_UNUSED(jpeg_data);
    EMK_UNUSED(jpeg_size);
    return EMK_ERR_DISABLED;
}

#else

#define EMK_REC_CONTINUOUS 0x7fffffff

typedef struct rec_node {
    struct rec_node *next;
    struct rec_node *next_key;
    int64_t mono_ms;
    emk_codec codec;
    int keyframe;
    size_t size;
    uint8_t data[1];
} rec_node;

typedef struct emk_record_task emk_record_task;

typedef struct mp4_sample {
    uint32_t size;
    uint32_t duration;
    int keyframe;
    uint8_t *payload;
} mp4_sample;

typedef struct emk_recorder {
    emk_stream *st;
    int max_pre_ms;
    size_t max_bytes;
    rec_node *head;
    rec_node *tail;
    rec_node *last_key;
    int buf_frames;
    size_t buf_bytes;
    int buf_step_ms;
    emk_record_task *tasks;
    uint32_t recent_frames;
    uint64_t recent_bytes;
    int recent_elapsed_ms;
} emk_recorder;

struct emk_record_task {
    emk_record_task *next;
    emk_recorder *owner;
    emk_record_format fmt;
    emk_record_write_fn write_fn;
    emk_record_done_fn done_fn;
    void *user;
    FILE *fp;

    int post_ms;
    int64_t trigger_mono_ms;
    int64_t stop_wall_ms;
    int wait_key;
    int hdr_done;
    uint64_t dts_90k;
    uint64_t mdat_payload;
    size_t chunk_offset;
    size_t mdat_size_pos;
    mp4_sample *samples;
    uint32_t sample_count;
    uint32_t sample_cap;
    emk_codec mp4_codec;
    int last_step_ms;
    rec_node *pending;

    int64_t first_mono_ms;
    int64_t last_mono_ms;
    int have_first;
    uint32_t written_frames;
    uint64_t written_bytes;
    int elapsed_ms;

    uint8_t *scratch;
    size_t scratch_cap;
};

static size_t default_prerecord_bytes(void) {
    return (sizeof(void *) >= 8) ? (64u * 1024u * 1024u) : (4u * 1024u * 1024u);
}

static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void wr64(uint8_t *p, uint64_t v) {
    wr32(p, (uint32_t)(v >> 32));
    wr32(p + 4, (uint32_t)v);
}

static size_t box_open(uint8_t *b, size_t *p, const char fourcc[4]) {
    size_t m = *p;
    wr32(b + m, 0);
    memcpy(b + m + 4, fourcc, 4);
    *p += 8;
    return m;
}

static void box_close(uint8_t *b, size_t p, size_t m) {
    wr32(b + m, (uint32_t)(p - m));
}

static void put_u8(uint8_t *b, size_t *p, uint8_t v) { b[(*p)++] = v; }
static void put_u16(uint8_t *b, size_t *p, uint16_t v) { wr16(b + *p, v); *p += 2; }
static void put_u32(uint8_t *b, size_t *p, uint32_t v) { wr32(b + *p, v); *p += 4; }
static void put_zero(uint8_t *b, size_t *p, size_t n) { memset(b + *p, 0, n); *p += n; }
static void put_mem(uint8_t *b, size_t *p, const void *s, size_t n) {
    if (n) memcpy(b + *p, s, n);
    *p += n;
}

static void put_unity_matrix(uint8_t *b, size_t *p) {
    put_zero(b, p, 36);
    wr32(b + *p - 36, 0x00010000u);
    wr32(b + *p - 20, 0x00010000u);
    wr32(b + *p - 4, 0x40000000u);
}

static rec_node *node_alloc(const uint8_t *data, size_t size, emk_codec codec, int keyframe, int64_t mono_ms) {
    rec_node *n = (rec_node *)emk_malloc(offsetof(rec_node, data) + size);
    if (!n) return NULL;
    n->next = NULL;
    n->next_key = NULL;
    n->mono_ms = mono_ms;
    n->codec = codec;
    n->keyframe = keyframe;
    n->size = size;
    memcpy(n->data, data, size);
    return n;
}

static void pop_head(emk_recorder *r) {
    rec_node *n = r->head;
    if (!n) return;
    r->head = n->next;
    if (!r->head) r->tail = NULL;
    if (r->last_key == n) r->last_key = NULL;
    if (r->buf_frames > 0) r->buf_frames--;
    size_t cost = offsetof(rec_node, data) + n->size;
    r->buf_bytes = (r->buf_bytes >= cost) ? (r->buf_bytes - cost) : 0;
    emk_free(n);
}

static void prerecord_clear(emk_recorder *r) {
    while (r->head) pop_head(r);
    r->last_key = NULL;
    r->buf_frames = 0;
    r->buf_bytes = 0;
}

static void prerecord_trim(emk_recorder *r, int64_t newest_mono_ms, size_t extra_bytes) {
    if (r->max_pre_ms <= 0) {
        prerecord_clear(r);
        return;
    }
    int64_t cutoff = newest_mono_ms - (int64_t)r->max_pre_ms;
    while (r->head && !r->head->keyframe) pop_head(r);
    while (r->head && r->head->next_key && r->head->next_key->mono_ms <= cutoff) {
        rec_node *target = r->head->next_key;
        while (r->head && r->head != target) pop_head(r);
    }
    while (r->head && r->buf_bytes + extra_bytes > r->max_bytes) {
        pop_head(r);
    }
}

static int file_write_cb(const void *data, size_t len, void *user) {
    emk_record_task *t = (emk_record_task *)user;
    if (!t || !t->fp) return -1;
    return fwrite(data, 1, len, t->fp) == len ? 0 : -1;
}

static int rec_emit_bytes(emk_record_task *r, const void *data, size_t len) {
    if (!len) return 0;
    void *cb_user = r->fp ? (void *)r : r->user;
    if (r->write_fn(data, len, cb_user) != 0) return -1;
    r->written_bytes += len;
    return 0;
}

static void mp4_samples_free(emk_record_task *r) {
    if (!r || !r->samples) return;
    for (uint32_t i = 0; i < r->sample_count; i++) emk_free(r->samples[i].payload);
    emk_free(r->samples);
    r->samples = NULL;
    r->sample_count = 0;
    r->sample_cap = 0;
}

static int mp4_note_sample(emk_record_task *r, const uint8_t *payload, uint32_t size,
                           uint32_t duration, int keyframe, int copy_payload) {
    if (r->sample_count == r->sample_cap) {
        uint32_t cap = r->sample_cap ? r->sample_cap * 2u : 64u;
        mp4_sample *n = (mp4_sample *)emk_malloc((size_t)cap * sizeof *n);
        if (!n) return -1;
        if (r->sample_count) memcpy(n, r->samples, (size_t)r->sample_count * sizeof *n);
        emk_free(r->samples);
        r->samples = n;
        r->sample_cap = cap;
    }
    mp4_sample *s = &r->samples[r->sample_count];
    s->size = size;
    s->duration = duration;
    s->keyframe = keyframe;
    s->payload = NULL;
    if (copy_payload) {
        s->payload = (uint8_t *)emk_malloc(size ? size : 1u);
        if (!s->payload) return -1;
        if (size) memcpy(s->payload, payload, size);
    }
    r->sample_count++;
    r->mdat_payload += size;
    r->dts_90k += duration;
    return 0;
}

/* 普通 MP4 的 ftyp。兼容品牌不含 iso5/iso6，播放器不会按分片去加时长。 */
static size_t build_ftyp(uint8_t *b, size_t cap) {
    size_t p = 0;
    if (cap < 32) return 0;
    size_t m = box_open(b, &p, "ftyp");
    put_mem(b, &p, "isom", 4);
    put_u32(b, &p, 0x00000200u);
    put_mem(b, &p, "isom", 4);
    put_mem(b, &p, "iso2", 4);
    put_mem(b, &p, "mp41", 4);
    box_close(b, p, m);
    return p;
}

/* 文件可 seek：先写 ftyp 和长度占位的 mdat，样本直接追加，关文件时回写长度并追加 moov。 */
static int open_mp4_mdat(emk_record_task *r) {
    uint8_t ftyp[32];
    size_t n = build_ftyp(ftyp, sizeof ftyp);
    if (!n || rec_emit_bytes(r, ftyp, n) != 0) return -1;
    uint8_t mdat[8];
    wr32(mdat, 0);
    memcpy(mdat + 4, "mdat", 4);
    if (rec_emit_bytes(r, mdat, sizeof mdat) != 0) return -1;
    r->mdat_size_pos = r->written_bytes - sizeof mdat;
    r->chunk_offset = r->written_bytes;
    r->hdr_done = 1;
    return 0;
}

/*
 * 关文件时写 moov。样本都在前面的 mdat 里，mvhd/tkhd/mdhd 的 duration
 * 与 stts 累计值相同。没有 moof，也没有 mehd。
 */
static int write_moov(emk_record_task *r) {
    emk_stream *st = r->owner ? r->owner->st : NULL;
    emk_codec codec = r->mp4_codec;
    if (!st || !st->sps.len || !st->pps.len) return -1;
    if (st->sps.len > 1024 || st->pps.len > 1024 || st->vps.len > 1024) return -1;
    if (r->dts_90k > UINT32_MAX || r->chunk_offset > UINT32_MAX) return -1;

    int width = 320, height = 240;
    emk_sps_dimensions(codec, st->sps.data, st->sps.len, &width, &height);
    if (width < 16 || width > 8192) width = 320;
    if (height < 16 || height > 8192) height = 240;

    size_t cap = 8192u + st->sps.len + st->pps.len + st->vps.len + (size_t)r->sample_count * 16u;
    uint8_t *b = (uint8_t *)emk_malloc(cap);
    if (!b) return -1;
    size_t p = 0;
    uint32_t duration = (uint32_t)r->dts_90k;

    /* moov */
    size_t m_moov = box_open(b, &p, "moov");

    /* moov -> mvhd */
    size_t m_mvhd = box_open(b, &p, "mvhd");
    put_u32(b, &p, 0);          /* version 0, flags 0 */
    put_u32(b, &p, 0);          /* creation_time */
    put_u32(b, &p, 0);          /* modification_time */
    put_u32(b, &p, 90000u);     /* timescale = 90kHz */
    put_u32(b, &p, duration);
    put_u32(b, &p, 0x00010000u);/* rate = 1.0 */
    put_u16(b, &p, 0x0100u);    /* volume = 1.0 */
    put_zero(b, &p, 10);
    put_unity_matrix(b, &p);
    put_zero(b, &p, 24);
    put_u32(b, &p, 2u);         /* next_track_ID */
    box_close(b, p, m_mvhd);

    /* moov -> trak */
    size_t m_trak = box_open(b, &p, "trak");

    /* trak -> tkhd */
    size_t m_tkhd = box_open(b, &p, "tkhd");
    put_u32(b, &p, 0x00000007u);/* version 0, enabled | in_movie | in_preview */
    put_u32(b, &p, 0);
    put_u32(b, &p, 0);
    put_u32(b, &p, 1u);         /* track_ID = 1 */
    put_u32(b, &p, 0);
    put_u32(b, &p, duration);
    put_zero(b, &p, 16);
    put_unity_matrix(b, &p);
    put_u32(b, &p, (uint32_t)width << 16);
    put_u32(b, &p, (uint32_t)height << 16);
    box_close(b, p, m_tkhd);

    /* trak -> mdia */
    size_t m_mdia = box_open(b, &p, "mdia");

    size_t m_mdhd = box_open(b, &p, "mdhd");
    put_u32(b, &p, 0);
    put_u32(b, &p, 0);
    put_u32(b, &p, 0);
    put_u32(b, &p, 90000u);
    put_u32(b, &p, duration);
    put_u16(b, &p, 0x55c4u);
    put_u16(b, &p, 0);
    box_close(b, p, m_mdhd);

    size_t m_hdlr = box_open(b, &p, "hdlr");
    put_u32(b, &p, 0);
    put_u32(b, &p, 0);
    put_mem(b, &p, "vide", 4);
    put_zero(b, &p, 12);
    put_mem(b, &p, "VideoHandler\0", 13);
    box_close(b, p, m_hdlr);

    /* mdia -> minf */
    size_t m_minf = box_open(b, &p, "minf");

    size_t m_vmhd = box_open(b, &p, "vmhd");
    put_u32(b, &p, 0x00000001u);
    put_zero(b, &p, 8);
    box_close(b, p, m_vmhd);

    size_t m_dinf = box_open(b, &p, "dinf");
    size_t m_dref = box_open(b, &p, "dref");
    put_u32(b, &p, 0);
    put_u32(b, &p, 1u);
    size_t m_url = box_open(b, &p, "url ");
    put_u32(b, &p, 0x00000001u);
    box_close(b, p, m_url);
    box_close(b, p, m_dref);
    box_close(b, p, m_dinf);

    /* minf -> stbl */
    size_t m_stbl = box_open(b, &p, "stbl");

    size_t m_stsd = box_open(b, &p, "stsd");
    put_u32(b, &p, 0);
    put_u32(b, &p, 1u);

    size_t m_vse = box_open(b, &p, codec == EMK_CODEC_H265 ? "hvc1" : "avc1");
    put_zero(b, &p, 6);
    put_u16(b, &p, 1u);         /* data_reference_index */
    put_zero(b, &p, 16);
    put_u16(b, &p, (uint16_t)width);
    put_u16(b, &p, (uint16_t)height);
    put_u32(b, &p, 0x00480000u);
    put_u32(b, &p, 0x00480000u);
    put_u32(b, &p, 0);
    put_u16(b, &p, 1u);         /* frame_count */
    put_zero(b, &p, 32);        /* compressorname */
    put_u16(b, &p, 0x0018u);    /* depth = 24 */
    put_u16(b, &p, 0xffffu);

    if (codec == EMK_CODEC_H265) {
        uint8_t rbsp[32];
        memset(rbsp, 0, sizeof rbsp);
        size_t rlen = 0;
        for (size_t i = 2; i < st->sps.len && rlen < sizeof rbsp; i++) {
            if (i + 2 < st->sps.len && st->sps.data[i] == 0 && st->sps.data[i + 1] == 0 && st->sps.data[i + 2] == 3) {
                rbsp[rlen++] = 0;
                if (rlen < sizeof rbsp) rbsp[rlen++] = 0;
                i += 2;
            } else {
                rbsp[rlen++] = st->sps.data[i];
            }
        }
        size_t m_hvcc = box_open(b, &p, "hvcC");
        put_u8(b, &p, 1);       /* configurationVersion = 1 */
        put_mem(b, &p, rbsp + 1, 12); /* general_profile_tier_level (12 bytes) */
        put_u16(b, &p, 0xf000u);
        put_u8(b, &p, 0xfcu);
        put_u8(b, &p, 0xfdu);   /* chromaFormat = 1 (4:2:0) */
        put_u8(b, &p, 0xf8u);   /* bitDepthLumaMinus8 = 0 */
        put_u8(b, &p, 0xf8u);   /* bitDepthChromaMinus8 = 0 */
        put_u16(b, &p, 0);      /* avgFrameRate */
        put_u8(b, &p, 0x0fu);   /* numTemporalLayers=1, nested=1, lengthSizeMinusOne=3 */
        uint8_t narr = (uint8_t)((st->vps.len ? 1 : 0) + 2);
        put_u8(b, &p, narr);
        if (st->vps.len) {
            put_u8(b, &p, 0x80u | 32u);
            put_u16(b, &p, 1u);
            put_u16(b, &p, (uint16_t)st->vps.len);
            put_mem(b, &p, st->vps.data, st->vps.len);
        }
        put_u8(b, &p, 0x80u | 33u);
        put_u16(b, &p, 1u);
        put_u16(b, &p, (uint16_t)st->sps.len);
        put_mem(b, &p, st->sps.data, st->sps.len);
        put_u8(b, &p, 0x80u | 34u);
        put_u16(b, &p, 1u);
        put_u16(b, &p, (uint16_t)st->pps.len);
        put_mem(b, &p, st->pps.data, st->pps.len);
        box_close(b, p, m_hvcc);
    } else {
        uint8_t prof = st->sps.len >= 4 ? st->sps.data[1] : 0x42u;
        uint8_t comp = st->sps.len >= 4 ? st->sps.data[2] : 0x80u;
        uint8_t lvl  = st->sps.len >= 4 ? st->sps.data[3] : 0x1eu;
        size_t m_avcc = box_open(b, &p, "avcC");
        put_u8(b, &p, 1);
        put_u8(b, &p, prof);
        put_u8(b, &p, comp);
        put_u8(b, &p, lvl);
        put_u8(b, &p, 0xffu);   /* 4-byte NAL length */
        put_u8(b, &p, 0xe1u);   /* 1 SPS */
        put_u16(b, &p, (uint16_t)st->sps.len);
        put_mem(b, &p, st->sps.data, st->sps.len);
        put_u8(b, &p, 1u);      /* 1 PPS */
        put_u16(b, &p, (uint16_t)st->pps.len);
        put_mem(b, &p, st->pps.data, st->pps.len);
        if (prof == 100 || prof == 110 || prof == 122 || prof == 244) {
            put_u8(b, &p, 0xfdu);
            put_u8(b, &p, 0xf8u);
            put_u8(b, &p, 0xf8u);
            put_u8(b, &p, 0x00u);
        }
        box_close(b, p, m_avcc);
    }
    box_close(b, p, m_vse);
    box_close(b, p, m_stsd);

    if (p > cap) {
        emk_free(b);
        return -1;
    }

    uint32_t runs = 0;
    for (uint32_t i = 0; i < r->sample_count; ) {
        uint32_t delta = r->samples[i].duration;
        uint32_t count = 1;
        while (i + count < r->sample_count && r->samples[i + count].duration == delta) count++;
        runs++;
        i += count;
    }
    uint32_t keys = 0;
    for (uint32_t i = 0; i < r->sample_count; i++) {
        if (r->samples[i].keyframe) keys++;
    }
    size_t table_need = 16u + (size_t)runs * 8u + 16u + (size_t)keys * 4u + 28u +
                        20u + (size_t)r->sample_count * 4u + 16u + 40u;
    if (table_need > cap - p) {
        emk_free(b);
        return -1;
    }

    size_t m_stts = box_open(b, &p, "stts");
    put_u32(b, &p, 0);
    put_u32(b, &p, runs);
    for (uint32_t i = 0; i < r->sample_count; ) {
        uint32_t delta = r->samples[i].duration;
        uint32_t count = 1;
        while (i + count < r->sample_count && r->samples[i + count].duration == delta) count++;
        put_u32(b, &p, count);
        put_u32(b, &p, delta);
        i += count;
    }
    box_close(b, p, m_stts);

    size_t m_stss = box_open(b, &p, "stss");
    put_u32(b, &p, 0);
    put_u32(b, &p, keys);
    for (uint32_t i = 0; i < r->sample_count; i++) {
        if (r->samples[i].keyframe) put_u32(b, &p, i + 1u);
    }
    box_close(b, p, m_stss);

    size_t m_stsc = box_open(b, &p, "stsc");
    put_u32(b, &p, 0);
    if (r->sample_count) {
        put_u32(b, &p, 1u);
        put_u32(b, &p, 1u);                  /* first_chunk */
        put_u32(b, &p, r->sample_count);     /* 全部样本在同一个 chunk */
        put_u32(b, &p, 1u);
    } else {
        put_u32(b, &p, 0);
    }
    box_close(b, p, m_stsc);

    size_t m_stsz = box_open(b, &p, "stsz");
    put_u32(b, &p, 0);
    put_u32(b, &p, 0);                       /* sample_size = 0，逐样本给长度 */
    put_u32(b, &p, r->sample_count);
    for (uint32_t i = 0; i < r->sample_count; i++) put_u32(b, &p, r->samples[i].size);
    box_close(b, p, m_stsz);

    size_t m_stco = box_open(b, &p, "stco");
    put_u32(b, &p, 0);
    if (r->sample_count) {
        put_u32(b, &p, 1u);
        put_u32(b, &p, (uint32_t)r->chunk_offset);
    } else {
        put_u32(b, &p, 0);
    }
    box_close(b, p, m_stco);

    box_close(b, p, m_stbl);
    box_close(b, p, m_minf);
    box_close(b, p, m_mdia);
    box_close(b, p, m_trak);
    box_close(b, p, m_moov);

    if (p > cap) {
        emk_free(b);
        return -1;
    }
    int rc = rec_emit_bytes(r, b, p);
    emk_free(b);
    return rc;
}

static int ensure_scratch(emk_record_task *r, size_t need) {
    if (r->scratch_cap >= need) return 0;
    uint8_t *p = (uint8_t *)emk_malloc(need);
    if (!p) return -1;
    emk_free(r->scratch);
    r->scratch = p;
    r->scratch_cap = need;
    return 0;
}

static int write_one_sample(emk_record_task *r, const rec_node *n, int dur_ms) {
    emk_stream *st = r->owner->st;
    if (dur_ms < 5) dur_ms = 5;
    if (dur_ms > 5000) dur_ms = 5000;

    if (r->fmt == EMK_RECORD_ANNEXB) {
        if (!r->hdr_done) {
            static const uint8_t sc[4] = {0, 0, 0, 1};
            int has_sps = 0;
            size_t pos = 0, nlen = 0;
            const uint8_t *nal = NULL;
            while (emk_annexb_next(n->data, n->size, &pos, &nal, &nlen, NULL)) {
                int t = emk_nal_type(n->codec, nal, nlen);
                if ((n->codec == EMK_CODEC_H264 && t == 7) || (n->codec == EMK_CODEC_H265 && t == 33))
                    has_sps = 1;
            }
            if (!has_sps && st) {
                if (n->codec == EMK_CODEC_H265 && st->vps.len) {
                    if (rec_emit_bytes(r, sc, 4) || rec_emit_bytes(r, st->vps.data, st->vps.len)) return -1;
                }
                if (st->sps.len) {
                    if (rec_emit_bytes(r, sc, 4) || rec_emit_bytes(r, st->sps.data, st->sps.len)) return -1;
                }
                if (st->pps.len) {
                    if (rec_emit_bytes(r, sc, 4) || rec_emit_bytes(r, st->pps.data, st->pps.len)) return -1;
                }
            }
            r->hdr_done = 1;
        }
        if (rec_emit_bytes(r, n->data, n->size) != 0) return -1;
    } else {
        if (!r->hdr_done) {
            r->mp4_codec = n->codec;
            if (r->fp) {
                if (open_mp4_mdat(r) != 0) return -1;
            } else {
                r->hdr_done = 1;
            }
        }
        if (ensure_scratch(r, n->size + 256u) != 0) return -1;

        /* 将 Annex-B 转换为 4 字节长度前缀 MP4 Sample（剥离已在 avcC/hvcC 中的参数集） */
        size_t pay_len = 0;
        size_t pos = 0, nlen = 0;
        const uint8_t *nal = NULL;
        while (emk_annexb_next(n->data, n->size, &pos, &nal, &nlen, NULL)) {
            if (!nlen) continue;
            int t = emk_nal_type(n->codec, nal, nlen);
            if (n->codec == EMK_CODEC_H264 && (t == 7 || t == 8 || t == 9)) continue;
            if (n->codec == EMK_CODEC_H265 && (t == 32 || t == 33 || t == 34 || t == 35)) continue;
            if (pay_len + 4u + nlen > r->scratch_cap) return -1;
            wr32(r->scratch + pay_len, (uint32_t)nlen);
            memcpy(r->scratch + pay_len + 4, nal, nlen);
            pay_len += 4u + nlen;
        }
        if (pay_len == 0 || pay_len > UINT32_MAX) return 0;

        uint32_t dur_ticks = (uint32_t)dur_ms * 90u;
        if (r->fp) {
            if (rec_emit_bytes(r, r->scratch, pay_len) != 0) return -1;
            if (mp4_note_sample(r, NULL, (uint32_t)pay_len, dur_ticks, n->keyframe, 0) != 0)
                return -1;
        } else if (mp4_note_sample(r, r->scratch, (uint32_t)pay_len, dur_ticks, n->keyframe, 1) != 0) {
            return -1;
        }
    }

    if (!r->have_first) {
        r->have_first = 1;
        r->first_mono_ms = n->mono_ms;
    }
    r->last_mono_ms = n->mono_ms + dur_ms;
    r->elapsed_ms = (int)(r->last_mono_ms - r->first_mono_ms);
    r->written_frames++;
    return 0;
}

/*
 * 文件：回写 mdat 长度，再把 moov 追加到文件末尾。
 * 回调不能 seek，关文件时一次写出 ftyp + mdat + 样本 + moov。
 */
static int finalize_mp4(emk_record_task *r) {
    if (!r || r->fmt != EMK_RECORD_MP4 || !r->hdr_done) return 0;
    if (r->mdat_payload > UINT32_MAX - 8u) return -1;

    if (r->fp) {
        uint8_t sz[4];
        wr32(sz, (uint32_t)(8u + r->mdat_payload));
        if (fflush(r->fp) != 0) return -1;
        if (r->mdat_size_pos > (size_t)LONG_MAX) return -1;
        if (fseek(r->fp, (long)r->mdat_size_pos, SEEK_SET) != 0 ||
            fwrite(sz, 1, sizeof sz, r->fp) != sizeof sz ||
            fseek(r->fp, 0, SEEK_END) != 0)
            return -1;
        if (write_moov(r) != 0) return -1;
        return fflush(r->fp) == 0 ? 0 : -1;
    }

    uint8_t ftyp[32];
    size_t ftyp_n = build_ftyp(ftyp, sizeof ftyp);
    if (!ftyp_n) return -1;
    r->chunk_offset = ftyp_n + 8u;
    uint8_t mdat[8];
    wr32(mdat, (uint32_t)(8u + r->mdat_payload));
    memcpy(mdat + 4, "mdat", 4);
    if (rec_emit_bytes(r, ftyp, ftyp_n) != 0 || rec_emit_bytes(r, mdat, sizeof mdat) != 0)
        return -1;
    for (uint32_t i = 0; i < r->sample_count; i++) {
        if (rec_emit_bytes(r, r->samples[i].payload, r->samples[i].size) != 0) return -1;
    }
    return write_moov(r);
}

static void finish_record(emk_record_task *r, int status) {
    if (!r || !r->owner) return;
    emk_recorder *owner = r->owner;
    if (r->pending) {
        if (status == EMK_OK) {
            if (write_one_sample(r, r->pending, r->last_step_ms) != 0) status = EMK_ERR_IO;
        }
        emk_free(r->pending);
        r->pending = NULL;
    }
    if (status == EMK_OK && finalize_mp4(r) != 0)
        status = EMK_ERR_IO;
    mp4_samples_free(r);
    if (r->fp) {
        fclose(r->fp);
        r->fp = NULL;
    }
    emk_free(r->scratch);
    r->scratch = NULL;
    r->scratch_cap = 0;

    r->stop_wall_ms = 0;
    emk_record_done_fn done = r->done_fn;
    void *user = r->user;
    uint32_t frames = r->written_frames;
    uint64_t bytes = r->written_bytes;
    emk_record_task **link = &owner->tasks;
    while (*link && *link != r) link = &(*link)->next;
    if (*link == r) *link = r->next;
    owner->recent_frames = frames;
    owner->recent_bytes = bytes;
    owner->recent_elapsed_ms = r->elapsed_ms;
    r->owner = NULL;
    if (done) done(owner->st, status, frames, bytes, user);
    emk_free(r);
}

static int feed_active_frame(emk_record_task *r, emk_codec codec, int keyframe,
                             const uint8_t *data, size_t size, int64_t mono_ms) {
    if (r->wait_key) {
        if (!keyframe) return 0;
        r->wait_key = 0;
    }
    if (r->pending) {
        int step = (int)(mono_ms - r->pending->mono_ms);
        if (step > 0 && step <= 5000) r->last_step_ms = step;
        if (write_one_sample(r, r->pending, r->last_step_ms) != 0) {
            finish_record(r, EMK_ERR_IO);
            return -1;
        }
        emk_free(r->pending);
        r->pending = NULL;
    }
    r->pending = node_alloc(data, size, codec, keyframe, mono_ms);
    if (!r->pending) {
        finish_record(r, EMK_ERR_NOMEM);
        return -1;
    }
    if (r->post_ms > 0 && r->post_ms < EMK_REC_CONTINUOUS) {
        if (mono_ms - r->trigger_mono_ms >= (int64_t)r->post_ms) {
            finish_record(r, EMK_OK);
        }
    }
    return 0;
}

int emk_rec_stream_init(emk_stream *st) {
    if (!st) return EMK_ERR_PARAM;
    emk_recorder *r = (emk_recorder *)emk_calloc(1, sizeof *r);
    if (!r) return EMK_ERR_NOMEM;
    r->st = st;
    r->max_pre_ms = st->srv ? st->srv->cfg.prerecord_ms : 60000;
    r->max_bytes = (st->srv && st->srv->cfg.prerecord_max_bytes)
                       ? st->srv->cfg.prerecord_max_bytes
                       : default_prerecord_bytes();
    r->buf_step_ms = 100;
    st->rec = r;
    return EMK_OK;
}

void emk_rec_stream_free(emk_stream *st) {
    if (!st || !st->rec) return;
    emk_recorder *r = (emk_recorder *)st->rec;
    while (r->tasks) finish_record(r->tasks, EMK_OK);
    prerecord_clear(r);
    emk_free(r);
    st->rec = NULL;
}

void emk_rec_stream_codec_reset(emk_stream *st) {
    if (!st || !st->rec) return;
    emk_recorder *r = (emk_recorder *)st->rec;
    while (r->tasks) finish_record(r->tasks, EMK_OK);
    prerecord_clear(r);
}

void emk_rec_stream_on_frame(emk_stream *st, const emk_frame *f, int64_t mono_ms) {
    if (!st || !st->rec || !f || !f->data || !f->size) return;
    emk_recorder *r = (emk_recorder *)st->rec;

    if (r->tail) {
        int step = (int)(mono_ms - r->tail->mono_ms);
        if (step > 0 && step <= 5000) r->buf_step_ms = step;
    }

    /* 1. 维护环形预录缓冲 */
    if (r->max_pre_ms > 0) {
        size_t cost = offsetof(rec_node, data) + f->size;
        if (cost <= r->max_bytes) {
            prerecord_trim(r, mono_ms, cost);
            if (!r->head && !f->keyframe) {
                /* 预录缓冲始终从关键帧起存，确保回溯录像首帧即可解码 */
            } else {
                rec_node *n = node_alloc(f->data, f->size, f->codec, f->keyframe, mono_ms);
                if (n) {
                    if (!r->tail) r->head = r->tail = n;
                    else {
                        r->tail->next = n;
                        r->tail = n;
                    }
                    if (f->keyframe) {
                        if (r->last_key) r->last_key->next_key = n;
                        r->last_key = n;
                    }
                    r->buf_frames++;
                    r->buf_bytes += cost;
                }
            }
        }
    }

    /* 2. 向当前所有活动任务分别追加后续帧 */
    emk_record_task *task = r->tasks;
    while (task) {
        emk_record_task *next = task->next;
        feed_active_frame(task, f->codec, f->keyframe, f->data, f->size, mono_ms);
        task = next;
    }
}

int64_t emk_rec_stream_next_deadline(const emk_stream *st) {
    if (!st || !st->rec) return 0;
    const emk_recorder *r = (const emk_recorder *)st->rec;
    int64_t deadline = 0;
    for (const emk_record_task *task = r->tasks; task; task = task->next) {
        if (task->stop_wall_ms > 0 && (!deadline || task->stop_wall_ms < deadline))
            deadline = task->stop_wall_ms;
    }
    return deadline;
}

void emk_rec_stream_check_deadline(emk_stream *st, int64_t now_ms) {
    if (!st || !st->rec) return;
    emk_recorder *r = (emk_recorder *)st->rec;
    emk_record_task *task = r->tasks;
    while (task) {
        emk_record_task *next = task->next;
        if (task->stop_wall_ms > 0 && now_ms >= task->stop_wall_ms)
            finish_record(task, EMK_OK);
        task = next;
    }
}

int emk_stream_set_prerecord(emk_stream *stream, int max_prerecord_ms, size_t max_bytes) {
    if (!stream || !stream->used || !stream->rec) return EMK_ERR_PARAM;
    emk_recorder *r = (emk_recorder *)stream->rec;
    if (max_prerecord_ms < 0) max_prerecord_ms = 0;
    if (max_prerecord_ms > 600000) max_prerecord_ms = 600000;
    r->max_pre_ms = max_prerecord_ms;
    if (max_bytes > 0) r->max_bytes = max_bytes;
    if (r->tail) prerecord_trim(r, r->tail->mono_ms, 0);
    else if (max_prerecord_ms == 0) prerecord_clear(r);
    return EMK_OK;
}

static int start_record_internal(emk_stream *stream, FILE *fp, emk_record_format fmt,
                                 int pre_ms, int duration_ms,
                                 emk_record_write_fn write_fn, emk_record_done_fn done_fn, void *user) {
    if (!stream || !stream->used || !stream->rec || !write_fn) {
        if (fp) fclose(fp);
        return EMK_ERR_PARAM;
    }
    emk_recorder *r = (emk_recorder *)stream->rec;
    if (fmt != EMK_RECORD_MP4 && fmt != EMK_RECORD_ANNEXB) {
        if (fp) fclose(fp);
        return EMK_ERR_PARAM;
    }

    int eff_pre = (pre_ms < 0) ? r->max_pre_ms : pre_ms;
    if (eff_pre > r->max_pre_ms) eff_pre = r->max_pre_ms;
    int eff_dur = (duration_ms < 0) ? stream->srv->cfg.record_duration_ms : duration_ms;

    rec_node *start_node = NULL;
    if (eff_pre > 0 && r->head && r->tail) {
        int64_t want_mono = r->tail->mono_ms - (int64_t)eff_pre;
        rec_node *k = NULL;
        for (rec_node *cur = r->head; cur; cur = cur->next_key) {
            if (!cur->keyframe) continue;
            if (cur->mono_ms <= want_mono) k = cur;
            else {
                if (!k) k = cur;
                break;
            }
        }
        start_node = k;
    } else if (eff_pre == 0 && r->last_key) {
        /* pre_ms == 0 时从最近一个关键帧起步，确保录制立刻就有完整 GOP 可播 */
        if (eff_dur == 0) start_node = r->last_key;
    }

    if (eff_dur == 0 && !start_node) {
        if (fp) fclose(fp);
        return EMK_ERR_STATE;
    }

    emk_record_task *task = (emk_record_task *)emk_calloc(1, sizeof *task);
    if (!task) {
        if (fp) fclose(fp);
        return EMK_ERR_NOMEM;
    }
    task->owner = r;
    task->fmt = fmt;
    task->write_fn = write_fn;
    task->done_fn = done_fn;
    task->user = user;
    task->fp = fp;
    task->post_ms = eff_dur;
    task->trigger_mono_ms = stream->has_time ? stream->mono_pts_ms : 0;
    task->stop_wall_ms = (eff_dur > 0 && eff_dur < EMK_REC_CONTINUOUS)
                          ? (emk_now_ms() + (int64_t)eff_dur + 400)
                          : 0;
    task->wait_key = 1;
    task->last_step_ms = r->buf_step_ms;
    task->next = r->tasks;
    r->tasks = task;

    if (start_node) {
        for (rec_node *cur = start_node; cur && task->owner; cur = cur->next) {
            if (cur->next) {
                int step = (int)(cur->next->mono_ms - cur->mono_ms);
                if (step > 0 && step <= 5000) task->last_step_ms = step;
            }
            /* 先把 post_ms 暂置为持续态，防止回放历史帧时误触发自动停止 */
            int saved_post = task->post_ms;
            task->post_ms = EMK_REC_CONTINUOUS;
            int frc = feed_active_frame(task, cur->codec, cur->keyframe, cur->data, cur->size, cur->mono_ms);
            if (frc != 0) return EMK_ERR_IO;
            task->post_ms = saved_post;
        }
    }

    if (eff_dur == 0 && task->owner) {
        finish_record(task, EMK_OK);
    }
    return EMK_OK;
}

int emk_record_start(emk_stream *stream, emk_record_format fmt,
                     int pre_ms, int duration_ms,
                     emk_record_write_fn write_fn, emk_record_done_fn done_fn, void *user) {
    return start_record_internal(stream, NULL, fmt, pre_ms, duration_ms, write_fn, done_fn, user);
}

int emk_record_start_file(emk_stream *stream, const char *file_path, emk_record_format fmt,
                          int pre_ms, int duration_ms, emk_record_done_fn done_fn, void *user) {
    if (!stream || !file_path || !file_path[0]) return EMK_ERR_PARAM;
    FILE *fp = fopen(file_path, "wb");
    if (!fp) return EMK_ERR_IO;
    return start_record_internal(stream, fp, fmt, pre_ms, duration_ms, file_write_cb, done_fn, user);
}

int emk_record_stop(emk_stream *stream) {
    if (!stream || !stream->used || !stream->rec) return EMK_ERR_PARAM;
    emk_recorder *r = (emk_recorder *)stream->rec;
    while (r->tasks) finish_record(r->tasks, EMK_OK);
    return EMK_OK;
}

int emk_record_status(const emk_stream *stream, emk_record_info *info) {
    if (!stream || !stream->used || !stream->rec || !info) return EMK_ERR_PARAM;
    const emk_recorder *r = (const emk_recorder *)stream->rec;
    memset(info, 0, sizeof *info);
    for (const emk_record_task *task = r->tasks; task; task = task->next) {
        info->active_tasks++;
        info->written_frames += task->written_frames;
        info->written_bytes += task->written_bytes;
        if (task->elapsed_ms > info->elapsed_ms) info->elapsed_ms = task->elapsed_ms;
    }
    info->recording = info->active_tasks > 0;
    info->prerecord_max_ms = r->max_pre_ms;
    if (r->head && r->tail) {
        int span = (int)(r->tail->mono_ms - r->head->mono_ms) + r->buf_step_ms;
        info->buffered_ms = span > 0 ? span : 0;
    }
    info->buffered_frames = r->buf_frames;
    info->buffered_bytes = r->buf_bytes;
    if (!info->active_tasks) {
        info->written_frames = r->recent_frames;
        info->written_bytes = r->recent_bytes;
        info->elapsed_ms = r->recent_elapsed_ms;
    }
    return EMK_OK;
}

static uint32_t rd32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t rd64(const uint8_t *p) {
    return ((uint64_t)rd32(p) << 32) | rd32(p + 4);
}

static int copy_file_bytes(FILE *src, FILE *dst, uint64_t count) {
    uint8_t buf[16384];
    while (count) {
        size_t chunk = count > sizeof buf ? sizeof buf : (size_t)count;
        if (fread(buf, 1, chunk, src) != chunk) return -1;
        if (fwrite(buf, 1, chunk, dst) != chunk) return -1;
        count -= chunk;
    }
    return 0;
}

static int build_cover_box(const void *jpeg_data, size_t jpeg_size, uint8_t **out, size_t *out_size) {
    if (jpeg_size > UINT32_MAX - 96u) return -1;
    size_t cap = jpeg_size + 96u;
    uint8_t *b = (uint8_t *)emk_malloc(cap);
    if (!b) return -1;
    size_t p = 0;
    size_t udta = box_open(b, &p, "udta");
    size_t meta = box_open(b, &p, "meta");
    put_u32(b, &p, 0); /* FullBox version/flags */
    size_t hdlr = box_open(b, &p, "hdlr");
    put_u32(b, &p, 0);
    put_u32(b, &p, 0);
    put_mem(b, &p, "mdir", 4);
    put_zero(b, &p, 12);
    put_u8(b, &p, 0);
    box_close(b, p, hdlr);
    size_t ilst = box_open(b, &p, "ilst");
    size_t covr = box_open(b, &p, "covr");
    size_t data = box_open(b, &p, "data");
    put_u32(b, &p, 13u); /* JPEG data type */
    put_u32(b, &p, 0);   /* locale */
    put_mem(b, &p, jpeg_data, jpeg_size);
    box_close(b, p, data);
    box_close(b, p, covr);
    box_close(b, p, ilst);
    box_close(b, p, meta);
    box_close(b, p, udta);
    *out = b;
    *out_size = p;
    return 0;
}

int emk_record_set_mp4_cover(const char *file_path, const void *jpeg_data, size_t jpeg_size) {
    if (!file_path || !file_path[0] || !jpeg_data || jpeg_size < 4) return EMK_ERR_PARAM;
    const uint8_t *jpg = (const uint8_t *)jpeg_data;
    if (jpg[0] != 0xff || jpg[1] != 0xd8 || jpg[jpeg_size - 2] != 0xff || jpg[jpeg_size - 1] != 0xd9)
        return EMK_ERR_PARAM;

    FILE *src = fopen(file_path, "rb");
    if (!src) return EMK_ERR_IO;
    if (fseek(src, 0, SEEK_END) != 0) {
        fclose(src);
        return EMK_ERR_IO;
    }
    long end_pos = ftell(src);
    if (end_pos < 0) {
        fclose(src);
        return EMK_ERR_IO;
    }
    uint64_t file_size = (uint64_t)(unsigned long)end_pos;
    uint64_t pos = 0, moov_pos = 0, moov_size = 0;
    size_t moov_header = 0;
    int saw_ftyp = 0;
    while (pos + 8u <= file_size) {
        uint8_t hdr[16];
        if (fseek(src, (long)pos, SEEK_SET) != 0 || fread(hdr, 1, 8, src) != 8) break;
        uint64_t box_size = rd32(hdr);
        size_t header_size = 8;
        if (box_size == 1) {
            if (pos + 16u > file_size || fread(hdr + 8, 1, 8, src) != 8) break;
            box_size = rd64(hdr + 8);
            header_size = 16;
        } else if (box_size == 0) {
            box_size = file_size - pos;
        }
        if (box_size < header_size || box_size > file_size - pos) break;
        if (memcmp(hdr + 4, "ftyp", 4) == 0) saw_ftyp = 1;
        if (memcmp(hdr + 4, "moov", 4) == 0) {
            moov_pos = pos;
            moov_size = box_size;
            moov_header = header_size;
            break;
        }
        pos += box_size;
    }
    if (!saw_ftyp || !moov_size) {
        fclose(src);
        return EMK_ERR_PROTO;
    }

    uint8_t *cover = NULL;
    size_t cover_size = 0;
    if (build_cover_box(jpeg_data, jpeg_size, &cover, &cover_size) != 0) {
        fclose(src);
        return EMK_ERR_NOMEM;
    }
    uint64_t new_moov_size = moov_size + cover_size;
    if ((moov_header == 8 && new_moov_size > UINT32_MAX) || new_moov_size < moov_size) {
        emk_free(cover);
        fclose(src);
        return EMK_ERR_FULL;
    }

    size_t path_len = strlen(file_path);
    char *tmp_path = (char *)emk_malloc(path_len + 64u);
    FILE *dst = NULL;
    if (tmp_path) {
        for (int i = 0; i < 100 && !dst; i++) {
            snprintf(tmp_path, path_len + 64u, "%s.emk-cover-%lld-%d.tmp",
                     file_path, (long long)emk_now_ms(), i);
            FILE *exists = fopen(tmp_path, "rb");
            if (exists) {
                fclose(exists);
                continue;
            }
            dst = fopen(tmp_path, "wb");
        }
    }
    if (!dst) {
        emk_free(tmp_path);
        emk_free(cover);
        fclose(src);
        return EMK_ERR_IO;
    }

    int failed = 0;
    uint8_t moov_hdr[16];
    if (fseek(src, 0, SEEK_SET) != 0 || copy_file_bytes(src, dst, moov_pos) != 0)
        failed = 1;
    if (!failed) {
        memset(moov_hdr, 0, sizeof moov_hdr);
        if (moov_header == 8) {
            wr32(moov_hdr, (uint32_t)new_moov_size);
            memcpy(moov_hdr + 4, "moov", 4);
        } else {
            wr32(moov_hdr, 1);
            memcpy(moov_hdr + 4, "moov", 4);
            wr64(moov_hdr + 8, new_moov_size);
        }
        if (fwrite(moov_hdr, 1, moov_header, dst) != moov_header ||
            fseek(src, (long)(moov_pos + moov_header), SEEK_SET) != 0 ||
            copy_file_bytes(src, dst, moov_size - moov_header) != 0 ||
            fwrite(cover, 1, cover_size, dst) != cover_size ||
            fseek(src, (long)(moov_pos + moov_size), SEEK_SET) != 0 ||
            copy_file_bytes(src, dst, file_size - moov_pos - moov_size) != 0)
            failed = 1;
    }
    if (!failed && fflush(dst) != 0) failed = 1;
    if (fclose(dst) != 0) failed = 1;
    fclose(src);
    emk_free(cover);

    if (!failed && rename(tmp_path, file_path) != 0) failed = 1;
    if (failed) remove(tmp_path);
    emk_free(tmp_path);
    return failed ? EMK_ERR_IO : EMK_OK;
}

#endif
