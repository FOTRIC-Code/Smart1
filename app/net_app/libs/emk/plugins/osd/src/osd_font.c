/*
 * osd_font.c - 最小内置 ASCII 兜底 + 原生标准 TrueType (.ttf/.ttc) 直读抗锯齿光栅化引擎
 *
 * 设计准则：
 *   1. 库内不内置任何非 ASCII 多语言字库；多国语言由外部直接传入标准 .ttf/.ttc 文件，
 *      无需任何离线转换工具，也不链接外部 libfreetype.so 或 libm.so。
 *   2. 纯 C11 实现 sfnt/ttc 表安全解析、cmap (Format 4 & 12)、glyf (简单轮廓 + 复合字形)、
 *      二次贝塞尔曲线细分、4x 超采样非零环绕抗锯齿扫描线光栅化，以及 128 槽线程安全 LRU 缓存。
 */
#include "osd_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
typedef CRITICAL_SECTION font_mtx;
static void fmtx_init(font_mtx *m) { InitializeCriticalSection(m); }
static void fmtx_destroy(font_mtx *m) { DeleteCriticalSection(m); }
static void fmtx_lock(font_mtx *m) { EnterCriticalSection(m); }
static void fmtx_unlock(font_mtx *m) { LeaveCriticalSection(m); }
static LONG g_font_seq = 0;
static uint32_t next_font_id(void) { return (uint32_t)InterlockedIncrement(&g_font_seq); }
static void ref_inc(volatile int *r) { InterlockedIncrement((volatile LONG *)r); }
static int  ref_dec(volatile int *r) { return (int)InterlockedDecrement((volatile LONG *)r); }
#else
#include <pthread.h>
typedef pthread_mutex_t font_mtx;
static void fmtx_init(font_mtx *m) { pthread_mutex_init(m, NULL); }
static void fmtx_destroy(font_mtx *m) { pthread_mutex_destroy(m); }
static void fmtx_lock(font_mtx *m) { pthread_mutex_lock(m); }
static void fmtx_unlock(font_mtx *m) { pthread_mutex_unlock(m); }
static uint32_t g_font_seq = 0;
static uint32_t next_font_id(void) { return __atomic_add_fetch(&g_font_seq, 1u, __ATOMIC_RELAXED); }
static void ref_inc(volatile int *r) { __atomic_add_fetch(r, 1, __ATOMIC_SEQ_CST); }
static int  ref_dec(volatile int *r) { return __atomic_sub_fetch(r, 1, __ATOMIC_SEQ_CST); }
#endif

/* ---------------- 最小基础 ASCII 8x8 兜底字模 (0x20..0x7E，仅 760 字节) ---------------- */

static const uint8_t k_font8x8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00},
    {0x6C,0x6C,0x24,0x00,0x00,0x00,0x00,0x00}, {0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00},
    {0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}, {0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00},
    {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00},
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00},
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, {0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00},
    {0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}, {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00},
    {0x3C,0x66,0x06,0x1C,0x30,0x66,0x7E,0x00}, {0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00},
    {0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x1E,0x00}, {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00},
    {0x1C,0x30,0x60,0x7C,0x66,0x66,0x3C,0x00}, {0x7E,0x66,0x06,0x0C,0x18,0x18,0x18,0x00},
    {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}, {0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00},
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}, {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30},
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, {0x00,0x00,0x7E,0x00,0x00,0x7E,0x00,0x00},
    {0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}, {0x3C,0x66,0x06,0x0C,0x18,0x00,0x18,0x00},
    {0x3E,0x63,0x7B,0x7B,0x7B,0x60,0x3E,0x00}, {0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00},
    {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}, {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00},
    {0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}, {0x7E,0x62,0x68,0x78,0x68,0x62,0x7E,0x00},
    {0x7E,0x62,0x68,0x78,0x68,0x60,0xF0,0x00}, {0x3C,0x66,0x60,0x60,0x6E,0x66,0x3E,0x00},
    {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}, {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00},
    {0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}, {0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00},
    {0x60,0x60,0x60,0x60,0x60,0x62,0x7E,0x00}, {0xC6,0xEE,0xFE,0xFE,0xD6,0xC6,0xC6,0x00},
    {0xC6,0xE6,0xF6,0xDE,0xCE,0xC6,0xC6,0x00}, {0x38,0x6C,0xC6,0xC6,0xC6,0x6C,0x38,0x00},
    {0x7C,0x66,0x66,0x7C,0x60,0x60,0xF0,0x00}, {0x3C,0x66,0x66,0x66,0x6A,0x6C,0x36,0x00},
    {0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}, {0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00},
    {0x7E,0x5A,0x18,0x18,0x18,0x18,0x3C,0x00}, {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00},
    {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}, {0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00},
    {0xC6,0x6C,0x38,0x38,0x38,0x6C,0xC6,0x00}, {0x66,0x66,0x66,0x3C,0x18,0x18,0x3C,0x00},
    {0xFE,0xC6,0x8C,0x18,0x32,0x66,0xFE,0x00}, {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00},
    {0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00}, {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00},
    {0x10,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00}, {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF},
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x3C,0x06,0x3E,0x66,0x3B,0x00},
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x7C,0x00}, {0x00,0x00,0x3C,0x66,0x60,0x66,0x3C,0x00},
    {0x06,0x06,0x3E,0x66,0x66,0x66,0x3E,0x00}, {0x00,0x00,0x3C,0x66,0x7E,0x60,0x3C,0x00},
    {0x1C,0x36,0x30,0x78,0x30,0x30,0x78,0x00}, {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x7C},
    {0x60,0x60,0x6C,0x76,0x66,0x66,0x66,0x00}, {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00},
    {0x06,0x00,0x06,0x06,0x06,0x66,0x66,0x3C}, {0x60,0x60,0x66,0x6C,0x78,0x6C,0x66,0x00},
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, {0x00,0x00,0xEC,0xFE,0xD6,0xC6,0xC6,0x00},
    {0x00,0x00,0x7C,0x66,0x66,0x66,0x66,0x00}, {0x00,0x00,0x3C,0x66,0x66,0x66,0x3C,0x00},
    {0x00,0x00,0x7C,0x66,0x66,0x7C,0x60,0xF0}, {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x0F},
    {0x00,0x00,0x6E,0x76,0x60,0x60,0xF0,0x00}, {0x00,0x00,0x3E,0x60,0x3C,0x06,0x7C,0x00},
    {0x10,0x30,0x7C,0x30,0x30,0x34,0x18,0x00}, {0x00,0x00,0x66,0x66,0x66,0x66,0x3B,0x00},
    {0x00,0x00,0x66,0x66,0x66,0x3C,0x18,0x00}, {0x00,0x00,0xC6,0xC6,0xD6,0xFE,0x6C,0x00},
    {0x00,0x00,0xC6,0x6C,0x38,0x6C,0xC6,0x00}, {0x00,0x00,0x66,0x66,0x66,0x3E,0x06,0x7C},
    {0x00,0x00,0x7E,0x4C,0x18,0x32,0x7E,0x00}, {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00},
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00},
    {0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00}
};

/* ---------------- TrueType (.ttf / .ttc) 大端读取与安全结构 ---------------- */

#define TTF_MAX_FILE_BYTES (64u * 1024u * 1024u)
#define TTF_CACHE_SLOTS    128

static uint16_t be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static int16_t sbe16(const uint8_t *p) {
    return (int16_t)be16(p);
}
static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int floor_i(float v) {
    int i = (int)v;
    return (v < (float)i) ? (i - 1) : i;
}
static int ceil_i(float v) {
    int i = (int)v;
    return (v > (float)i) ? (i + 1) : i;
}

typedef struct ttf_cached_glyph {
    uint32_t codepoint;
    uint32_t use_tick;
    int valid;
    int advance;
    int xoff;
    int yoff;
    int w;
    int h;
    uint8_t *alpha; /* 8-bit 抗锯齿覆盖率 (w * h) */
} ttf_cached_glyph;

struct emk_osd_font {
    volatile int refs;
    uint32_t id;
    font_mtx mtx;

    uint8_t *data;
    size_t size;

    uint32_t cmap_sub_off;
    uint16_t cmap_fmt;
    uint32_t hmtx_off, hmtx_len;
    uint32_t loca_off, loca_len;
    uint32_t glyf_off, glyf_len;

    uint16_t num_glyphs;
    uint16_t num_hmetrics;
    int16_t loca_fmt; /* 0: short, 1: long */
    int16_t ascent;
    int16_t descent;
    int16_t line_gap;
    uint16_t units_per_em;

    int pixel_height;
    int ascent_px;
    int line_height_px;
    float scale;

    uint32_t tick;
    ttf_cached_glyph cache[TTF_CACHE_SLOTS];
};

static int find_sfnt_table(const uint8_t *d, size_t sz, uint32_t dir_off,
                           const char tag[4], uint32_t *out_off, uint32_t *out_len) {
    if ((uint64_t)dir_off + 12u > sz) return -1;
    uint16_t ntables = be16(d + dir_off + 4);
    if ((uint64_t)dir_off + 12u + (uint64_t)ntables * 16u > sz) return -1;

    uint32_t want = ((uint32_t)(uint8_t)tag[0] << 24) | ((uint32_t)(uint8_t)tag[1] << 16) |
                    ((uint32_t)(uint8_t)tag[2] << 8) | (uint32_t)(uint8_t)tag[3];
    for (uint16_t i = 0; i < ntables; i++) {
        const uint8_t *rec = d + dir_off + 12u + (size_t)i * 16u;
        if (be32(rec) == want) {
            uint32_t off = be32(rec + 8);
            uint32_t len = be32(rec + 12);
            if ((uint64_t)off + (uint64_t)len > sz || len == 0) return -1;
            *out_off = off;
            *out_len = len;
            return 0;
        }
    }
    return -1;
}

static int select_cmap_subtable(const uint8_t *d, size_t sz, uint32_t cmap_off, uint32_t cmap_len,
                                uint32_t *out_sub_off, uint16_t *out_fmt) {
    if (cmap_len < 4u || (uint64_t)cmap_off + cmap_len > sz) return -1;
    uint16_t num = be16(d + cmap_off + 2);
    if ((uint64_t)4u + (uint64_t)num * 8u > cmap_len) return -1;

    int best_score = 0;
    uint32_t best_off = 0;
    uint16_t best_fmt = 0;

    for (uint16_t i = 0; i < num; i++) {
        const uint8_t *er = d + cmap_off + 4u + (size_t)i * 8u;
        uint16_t pid = be16(er + 0);
        uint16_t eid = be16(er + 2);
        uint32_t rel = be32(er + 4);
        if (rel >= cmap_len || (uint64_t)cmap_off + rel + 6u > sz) continue;

        uint32_t sub = cmap_off + rel;
        uint16_t fmt = be16(d + sub);
        int score = 0;
        if (fmt == 12) {
            if ((uint64_t)sub + 16u > sz) continue;
            uint32_t slen = be32(d + sub + 4);
            if ((uint64_t)sub + slen > sz) continue;
            if ((pid == 3 && eid == 10) || pid == 0) score = 100;
        } else if (fmt == 4) {
            uint16_t slen = be16(d + sub + 2);
            if (slen < 16u || (uint64_t)sub + slen > sz) continue;
            if ((pid == 3 && eid == 1) || pid == 0) score = 50;
        }
        if (score > best_score) {
            best_score = score;
            best_off = sub;
            best_fmt = fmt;
        }
    }
    if (best_score == 0) return -1;
    *out_sub_off = best_off;
    *out_fmt = best_fmt;
    return 0;
}

static uint32_t ttf_find_glyph_index(const emk_osd_font *f, uint32_t cp) {
    const uint8_t *d = f->data;
    uint32_t sub = f->cmap_sub_off;

    if (f->cmap_fmt == 12) {
        uint32_t ngroups = be32(d + sub + 12);
        if ((uint64_t)sub + 16u + (uint64_t)ngroups * 12u > f->size) return 0;
        uint32_t lo = 0, hi = ngroups;
        while (lo < hi) {
            uint32_t mid = lo + ((hi - lo) >> 1);
            const uint8_t *g = d + sub + 16u + (size_t)mid * 12u;
            uint32_t s_cp = be32(g + 0);
            uint32_t e_cp = be32(g + 4);
            if (cp < s_cp) {
                hi = mid;
            } else if (cp > e_cp) {
                lo = mid + 1;
            } else {
                uint32_t gid = be32(g + 8) + (cp - s_cp);
                return (gid < f->num_glyphs) ? gid : 0;
            }
        }
        return 0;
    }

    if (f->cmap_fmt == 4 && cp <= 0xFFFFu) {
        uint16_t slen = be16(d + sub + 2);
        uint16_t seg_cnt2 = be16(d + sub + 6);
        uint16_t seg_cnt = seg_cnt2 >> 1;
        if (seg_cnt == 0 || (uint64_t)16u + (uint64_t)seg_cnt * 8u > slen) return 0;

        uint32_t end_arr = sub + 14u;
        uint32_t start_arr = end_arr + 2u + seg_cnt2;
        uint32_t delta_arr = start_arr + seg_cnt2;
        uint32_t roff_arr = delta_arr + seg_cnt2;

        uint16_t lo = 0, hi = seg_cnt;
        while (lo < hi) {
            uint16_t mid = (uint16_t)(lo + ((hi - lo) >> 1));
            uint16_t end_c = be16(d + end_arr + (size_t)mid * 2u);
            if (cp > end_c) lo = (uint16_t)(mid + 1);
            else hi = mid;
        }
        if (lo >= seg_cnt) return 0;
        uint16_t start_c = be16(d + start_arr + (size_t)lo * 2u);
        if (cp < start_c) return 0;

        int16_t delta = sbe16(d + delta_arr + (size_t)lo * 2u);
        uint16_t roff = be16(d + roff_arr + (size_t)lo * 2u);
        if (roff == 0) {
            uint32_t gid = ((uint32_t)cp + (uint32_t)(int32_t)delta) & 0xFFFFu;
            return (gid < f->num_glyphs) ? gid : 0;
        }
        uint32_t idx_addr = roff_arr + (uint32_t)lo * 2u + roff + (cp - start_c) * 2u;
        if ((uint64_t)idx_addr + 2u > sub + slen) return 0;
        uint16_t raw = be16(d + idx_addr);
        if (raw == 0) return 0;
        uint32_t gid = ((uint32_t)raw + (uint32_t)(int32_t)delta) & 0xFFFFu;
        return (gid < f->num_glyphs) ? gid : 0;
    }
    return 0;
}

static void ttf_get_hmetrics(const emk_osd_font *f, uint32_t gid, int *adv_fu, int *lsb_fu) {
    if (f->num_hmetrics == 0 || f->hmtx_len < 4u) {
        *adv_fu = f->units_per_em;
        *lsb_fu = 0;
        return;
    }
    if (gid < f->num_hmetrics) {
        uint32_t off = f->hmtx_off + gid * 4u;
        if ((uint64_t)off + 4u <= f->size) {
            *adv_fu = be16(f->data + off);
            *lsb_fu = sbe16(f->data + off + 2u);
            return;
        }
    }
    uint32_t last_off = f->hmtx_off + (uint32_t)(f->num_hmetrics - 1u) * 4u;
    *adv_fu = ((uint64_t)last_off + 2u <= f->size) ? be16(f->data + last_off) : f->units_per_em;
    uint32_t lsb_off = f->hmtx_off + (uint32_t)f->num_hmetrics * 4u + (gid - f->num_hmetrics) * 2u;
    *lsb_fu = ((uint64_t)lsb_off + 2u <= f->size) ? sbe16(f->data + lsb_off) : 0;
}

static int ttf_get_glyf_span(const emk_osd_font *f, uint32_t gid, uint32_t *g_off, uint32_t *g_len) {
    if (gid >= f->num_glyphs) return -1;
    uint32_t o0 = 0, o1 = 0;
    if (f->loca_fmt == 0) {
        if ((uint64_t)(gid + 2u) * 2u > f->loca_len) return -1;
        o0 = (uint32_t)be16(f->data + f->loca_off + gid * 2u) * 2u;
        o1 = (uint32_t)be16(f->data + f->loca_off + (gid + 1u) * 2u) * 2u;
    } else {
        if ((uint64_t)(gid + 2u) * 4u > f->loca_len) return -1;
        o0 = be32(f->data + f->loca_off + gid * 4u);
        o1 = be32(f->data + f->loca_off + (gid + 1u) * 4u);
    }
    if (o1 < o0 || o1 > f->glyf_len) return -1;
    *g_off = f->glyf_off + o0;
    *g_len = o1 - o0;
    return 0;
}

/* ---------------- 轮廓提取（简单字形 + 复合字形）与抗锯齿光栅化 ---------------- */

typedef struct ttf_edge {
    float x0, y0, x1, y1;
} ttf_edge;

typedef struct ttf_edge_list {
    ttf_edge *items;
    int count;
    int cap;
    float min_x, min_y, max_x, max_y;
} ttf_edge_list;

typedef struct ttf_xform {
    float a, b, c, d, tx, ty;
} ttf_xform;

static void add_edge(ttf_edge_list *el, float x0, float y0, float x1, float y1) {
    if (x0 < el->min_x) el->min_x = x0;
    if (x1 < el->min_x) el->min_x = x1;
    if (x0 > el->max_x) el->max_x = x0;
    if (x1 > el->max_x) el->max_x = x1;
    if (y0 < el->min_y) el->min_y = y0;
    if (y1 < el->min_y) el->min_y = y1;
    if (y0 > el->max_y) el->max_y = y0;
    if (y1 > el->max_y) el->max_y = y1;

    /* 水平边不跨越任何水平扫描线 */
    if (y0 == y1) return;
    if (el->count >= el->cap) {
        int ncap = el->cap ? (el->cap * 2) : 128;
        if (ncap > 16384) return;
        ttf_edge *np = (ttf_edge *)realloc(el->items, (size_t)ncap * sizeof(ttf_edge));
        if (!np) return;
        el->items = np;
        el->cap = ncap;
    }
    el->items[el->count].x0 = x0;
    el->items[el->count].y0 = y0;
    el->items[el->count].x1 = x1;
    el->items[el->count].y1 = y1;
    el->count++;
}

static void add_quad_bezier(ttf_edge_list *el, float x0, float y0,
                            float cx, float cy, float x2, float y2) {
    const int steps = 8;
    float px = x0, py = y0;
    for (int k = 1; k <= steps; k++) {
        float t = (float)k * (1.0f / (float)steps);
        float mt = 1.0f - t;
        float nx = mt * mt * x0 + 2.0f * mt * t * cx + t * t * x2;
        float ny = mt * mt * y0 + 2.0f * mt * t * cy + t * t * y2;
        add_edge(el, px, py, nx, ny);
        px = nx;
        py = ny;
    }
}

static void map_pt(const emk_osd_font *f, const ttf_xform *xf, int16_t gx, int16_t gy,
                   float *ox, float *oy) {
    float fx = (float)gx * xf->a + (float)gy * xf->c + xf->tx;
    float fy = (float)gx * xf->b + (float)gy * xf->d + xf->ty;
    *ox = fx * f->scale;
    *oy = ((float)f->ascent - fy) * f->scale;
}

static int collect_glyph_edges(const emk_osd_font *f, uint32_t gid, const ttf_xform *xf,
                               int depth, ttf_edge_list *el) {
    if (depth > 6) return -1;
    uint32_t goff = 0, glen = 0;
    if (ttf_get_glyf_span(f, gid, &goff, &glen) != 0) return -1;
    if (glen == 0) return 0; /* 空白字形 */
    if (glen < 10u || (uint64_t)goff + glen > f->size) return -1;

    const uint8_t *g = f->data + goff;
    int16_t ncontours = sbe16(g + 0);

    if (ncontours > 0) {
        if (ncontours > 512) return -1;
        uint32_t pos = 10u + (uint32_t)ncontours * 2u;
        if (pos + 2u > glen) return -1;

        uint16_t last_pt = be16(g + 10u + (size_t)(ncontours - 1) * 2u);
        uint32_t npts = (uint32_t)last_pt + 1u;
        if (npts == 0 || npts > 4096u) return -1;

        uint16_t insn_len = be16(g + pos);
        pos += 2u + insn_len;
        if (pos > glen) return -1;

        uint8_t *flags = (uint8_t *)malloc(npts);
        int16_t *xs = (int16_t *)malloc(npts * sizeof(int16_t));
        int16_t *ys = (int16_t *)malloc(npts * sizeof(int16_t));
        if (!flags || !xs || !ys) {
            free(flags); free(xs); free(ys);
            return -1;
        }

        uint32_t i = 0;
        while (i < npts) {
            if (pos >= glen) goto simple_fail;
            uint8_t fl = g[pos++];
            flags[i++] = fl;
            if (fl & 0x08u) {
                if (pos >= glen) goto simple_fail;
                uint8_t rep = g[pos++];
                while (rep-- > 0 && i < npts) flags[i++] = fl;
            }
        }

        int32_t cur_x = 0;
        for (i = 0; i < npts; i++) {
            uint8_t fl = flags[i];
            if (fl & 0x02u) {
                if (pos >= glen) goto simple_fail;
                int32_t dx = g[pos++];
                cur_x += (fl & 0x10u) ? dx : -dx;
            } else if (!(fl & 0x10u)) {
                if (pos + 2u > glen) goto simple_fail;
                cur_x += sbe16(g + pos);
                pos += 2u;
            }
            xs[i] = (int16_t)cur_x;
        }

        int32_t cur_y = 0;
        for (i = 0; i < npts; i++) {
            uint8_t fl = flags[i];
            if (fl & 0x04u) {
                if (pos >= glen) goto simple_fail;
                int32_t dy = g[pos++];
                cur_y += (fl & 0x20u) ? dy : -dy;
            } else if (!(fl & 0x20u)) {
                if (pos + 2u > glen) goto simple_fail;
                cur_y += sbe16(g + pos);
                pos += 2u;
            }
            ys[i] = (int16_t)cur_y;
        }

        uint32_t start = 0;
        for (int16_t c = 0; c < ncontours; c++) {
            uint32_t end = be16(g + 10u + (size_t)c * 2u);
            if (end >= npts || end < start) goto simple_fail;
            uint32_t cnt = end - start + 1u;
            if (cnt >= 2u) {
                float sx = 0, sy = 0;
                uint32_t idx = 0;
                int first_off = !(flags[start] & 0x01u);
                int last_off = !(flags[end] & 0x01u);

                float p0x, p0y, plx, ply;
                map_pt(f, xf, xs[start], ys[start], &p0x, &p0y);
                map_pt(f, xf, xs[end], ys[end], &plx, &ply);

                if (first_off) {
                    if (last_off) {
                        sx = 0.5f * (plx + p0x);
                        sy = 0.5f * (ply + p0y);
                    } else {
                        sx = plx;
                        sy = ply;
                    }
                    idx = 0;
                } else {
                    sx = p0x;
                    sy = p0y;
                    idx = 1;
                }

                float cur_px = sx, cur_py = sy;
                int have_ctrl = 0;
                float ctrl_x = 0, ctrl_y = 0;

                while (idx < cnt) {
                    uint32_t pi = start + idx;
                    float px, py;
                    map_pt(f, xf, xs[pi], ys[pi], &px, &py);
                    int on = (flags[pi] & 0x01u) != 0;

                    if (on) {
                        if (have_ctrl) {
                            add_quad_bezier(el, cur_px, cur_py, ctrl_x, ctrl_y, px, py);
                            have_ctrl = 0;
                        } else {
                            add_edge(el, cur_px, cur_py, px, py);
                        }
                        cur_px = px;
                        cur_py = py;
                    } else {
                        if (have_ctrl) {
                            float mx = 0.5f * (ctrl_x + px);
                            float my = 0.5f * (ctrl_y + py);
                            add_quad_bezier(el, cur_px, cur_py, ctrl_x, ctrl_y, mx, my);
                            cur_px = mx;
                            cur_py = my;
                        }
                        ctrl_x = px;
                        ctrl_y = py;
                        have_ctrl = 1;
                    }
                    idx++;
                }

                if (have_ctrl) {
                    add_quad_bezier(el, cur_px, cur_py, ctrl_x, ctrl_y, sx, sy);
                } else if (cur_px != sx || cur_py != sy) {
                    add_edge(el, cur_px, cur_py, sx, sy);
                }
            }
            start = end + 1u;
        }

        free(flags); free(xs); free(ys);
        return 0;

    simple_fail:
        free(flags); free(xs); free(ys);
        return -1;
    }

    /* 复合字形 (numberOfContours < 0) */
    uint32_t pos = 10u;
    uint16_t cflags = 0x0020u;
    while (cflags & 0x0020u) {
        if (pos + 4u > glen) return -1;
        cflags = be16(g + pos);
        uint16_t sub_gid = be16(g + pos + 2u);
        pos += 4u;

        float dx = 0.0f, dy = 0.0f;
        if (cflags & 0x0001u) {
            if (pos + 4u > glen) return -1;
            if (cflags & 0x0002u) {
                dx = (float)sbe16(g + pos);
                dy = (float)sbe16(g + pos + 2u);
            }
            pos += 4u;
        } else {
            if (pos + 2u > glen) return -1;
            if (cflags & 0x0002u) {
                dx = (float)(int8_t)g[pos];
                dy = (float)(int8_t)g[pos + 1u];
            }
            pos += 2u;
        }

        float ma = 1.0f, mb = 0.0f, mc = 0.0f, md = 1.0f;
        if (cflags & 0x0008u) {
            if (pos + 2u > glen) return -1;
            ma = md = (float)sbe16(g + pos) * (1.0f / 16384.0f);
            pos += 2u;
        } else if (cflags & 0x0040u) {
            if (pos + 4u > glen) return -1;
            ma = (float)sbe16(g + pos) * (1.0f / 16384.0f);
            md = (float)sbe16(g + pos + 2u) * (1.0f / 16384.0f);
            pos += 4u;
        } else if (cflags & 0x0080u) {
            if (pos + 8u > glen) return -1;
            ma = (float)sbe16(g + pos) * (1.0f / 16384.0f);
            mb = (float)sbe16(g + pos + 2u) * (1.0f / 16384.0f);
            mc = (float)sbe16(g + pos + 4u) * (1.0f / 16384.0f);
            md = (float)sbe16(g + pos + 6u) * (1.0f / 16384.0f);
            pos += 8u;
        }

        ttf_xform sub_xf;
        sub_xf.a = xf->a * ma + xf->c * mb;
        sub_xf.b = xf->b * ma + xf->d * mb;
        sub_xf.c = xf->a * mc + xf->c * md;
        sub_xf.d = xf->b * mc + xf->d * md;
        sub_xf.tx = xf->a * dx + xf->c * dy + xf->tx;
        sub_xf.ty = xf->b * dx + xf->d * dy + xf->ty;

        if (collect_glyph_edges(f, sub_gid, &sub_xf, depth + 1, el) != 0) return -1;
    }
    return 0;
}

typedef struct scan_hit {
    float x;
    int dir;
} scan_hit;

static const ttf_cached_glyph *rasterize_or_cache(emk_osd_font *f, uint32_t cp) {
    uint32_t now_tick = ++f->tick;
    int victim = 0;
    uint32_t oldest = 0xFFFFFFFFu;

    for (int i = 0; i < TTF_CACHE_SLOTS; i++) {
        if (f->cache[i].valid && f->cache[i].codepoint == cp) {
            f->cache[i].use_tick = now_tick;
            return &f->cache[i];
        }
        if (!f->cache[i].valid) {
            victim = i;
            oldest = 0;
        } else if (f->cache[i].use_tick < oldest) {
            oldest = f->cache[i].use_tick;
            victim = i;
        }
    }

    uint32_t gid = ttf_find_glyph_index(f, cp);
    if (gid == 0 && cp != 0 && cp != ' ') {
        return NULL; /* 当前 .ttf 不包含该字符 */
    }

    int adv_fu = 0, lsb_fu = 0;
    ttf_get_hmetrics(f, gid, &adv_fu, &lsb_fu);
    int adv_px = (int)(adv_fu * f->scale + 0.5f);
    if (adv_px < 1) adv_px = 1;
    if (adv_px > 160) adv_px = 160;

    ttf_edge_list el;
    memset(&el, 0, sizeof(el));
    el.min_x = 1e9f; el.min_y = 1e9f;
    el.max_x = -1e9f; el.max_y = -1e9f;

    ttf_xform id_xf = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    if (collect_glyph_edges(f, gid, &id_xf, 0, &el) != 0) {
        free(el.items);
        return NULL;
    }

    ttf_cached_glyph *slot = &f->cache[victim];
    free(slot->alpha);
    memset(slot, 0, sizeof(*slot));
    slot->codepoint = cp;
    slot->use_tick = now_tick;
    slot->valid = 1;
    slot->advance = adv_px;

    if (el.count == 0 || el.max_x <= el.min_x || el.max_y <= el.min_y) {
        free(el.items);
        return slot;
    }

    int x0 = floor_i(el.min_x);
    int y0 = floor_i(el.min_y);
    int x1 = ceil_i(el.max_x);
    int y1 = ceil_i(el.max_y);
    int bw = x1 - x0;
    int bh = y1 - y0;
    if (bw <= 0 || bh <= 0 || bw > 160 || bh > 160) {
        free(el.items);
        return slot;
    }

    uint8_t *alpha = (uint8_t *)calloc((size_t)bw * (size_t)bh, 1);
    float *row_cov = (float *)malloc((size_t)bw * sizeof(float));
    scan_hit hits[512];
    if (!alpha || !row_cov) {
        free(alpha); free(row_cov); free(el.items);
        return slot;
    }

    /* 4x 垂直子扫描线 + 水平亚像素解析覆盖率积分 */
    for (int ry = 0; ry < bh; ry++) {
        for (int x = 0; x < bw; x++) row_cov[x] = 0.0f;

        for (int sub = 0; sub < 4; sub++) {
            float sy = (float)(y0 + ry) + ((float)sub + 0.5f) * 0.25f;
            int nhits = 0;

            for (int e = 0; e < el.count && nhits < 512; e++) {
                float ey0 = el.items[e].y0;
                float ey1 = el.items[e].y1;
                int dir = 0;
                if (ey0 <= sy && ey1 > sy) dir = 1;
                else if (ey1 <= sy && ey0 > sy) dir = -1;
                else continue;

                float t = (sy - ey0) / (ey1 - ey0);
                hits[nhits].x = el.items[e].x0 + t * (el.items[e].x1 - el.items[e].x0);
                hits[nhits].dir = dir;
                nhits++;
            }

            /* 插入排序交点 */
            for (int i = 1; i < nhits; i++) {
                scan_hit key = hits[i];
                int j = i - 1;
                while (j >= 0 && hits[j].x > key.x) {
                    hits[j + 1] = hits[j];
                    j--;
                }
                hits[j + 1] = key;
            }

            int winding = 0;
            float span_start = 0.0f;
            for (int i = 0; i < nhits; i++) {
                int prev_w = winding;
                winding += hits[i].dir;
                if (prev_w == 0 && winding != 0) {
                    span_start = hits[i].x;
                } else if (prev_w != 0 && winding == 0) {
                    float xa = span_start - (float)x0;
                    float xb = hits[i].x - (float)x0;
                    if (xb > xa) {
                        int ix0 = floor_i(xa);
                        int ix1 = ceil_i(xb);
                        if (ix0 < 0) ix0 = 0;
                        if (ix1 > bw) ix1 = bw;
                        for (int px = ix0; px < ix1; px++) {
                            float left = (xa > (float)px) ? xa : (float)px;
                            float right = (xb < (float)(px + 1)) ? xb : (float)(px + 1);
                            if (right > left) row_cov[px] += (right - left) * 0.25f;
                        }
                    }
                }
            }
        }

        uint8_t *arow = alpha + (size_t)ry * (size_t)bw;
        for (int x = 0; x < bw; x++) {
            float c = row_cov[x];
            if (c > 1.0f) c = 1.0f;
            arow[x] = (uint8_t)(c * 255.0f + 0.5f);
        }
    }

    free(row_cov);
    free(el.items);

    slot->xoff = x0;
    slot->yoff = y0;
    slot->w = bw;
    slot->h = bh;
    slot->alpha = alpha;
    if (x0 + bw > slot->advance) slot->advance = x0 + bw;
    return slot;
}

/* ---------------- 公开 TrueType 字体加载与释放 API ---------------- */

emk_osd_font *emk_osd_font_load_mem(const void *ttf_data, size_t ttf_size, int pixel_height) {
    if (!ttf_data || ttf_size < 64u || ttf_size > TTF_MAX_FILE_BYTES) return NULL;
    if (pixel_height < 10 || pixel_height > 120) return NULL;

    const uint8_t *d = (const uint8_t *)ttf_data;
    uint32_t dir_off = 0;
    uint32_t tag = be32(d);
    if (tag == 0x74746366u) { /* 'ttcf' 字体集合：取第 0 个 TrueType 字体 */
        if (ttf_size < 16u || be32(d + 8) == 0) return NULL;
        dir_off = be32(d + 12);
        if ((uint64_t)dir_off + 12u > ttf_size) return NULL;
        tag = be32(d + dir_off);
    }
    if (tag != 0x00010000u && tag != 0x74727565u) return NULL;

    uint32_t head_off, head_len, hhea_off, hhea_len, maxp_off, maxp_len;
    uint32_t cmap_off, cmap_len, hmtx_off, hmtx_len, loca_off, loca_len, glyf_off, glyf_len;

    if (find_sfnt_table(d, ttf_size, dir_off, "head", &head_off, &head_len) != 0 || head_len < 54u) return NULL;
    if (find_sfnt_table(d, ttf_size, dir_off, "hhea", &hhea_off, &hhea_len) != 0 || hhea_len < 36u) return NULL;
    if (find_sfnt_table(d, ttf_size, dir_off, "maxp", &maxp_off, &maxp_len) != 0 || maxp_len < 6u) return NULL;
    if (find_sfnt_table(d, ttf_size, dir_off, "cmap", &cmap_off, &cmap_len) != 0) return NULL;
    if (find_sfnt_table(d, ttf_size, dir_off, "hmtx", &hmtx_off, &hmtx_len) != 0) return NULL;
    if (find_sfnt_table(d, ttf_size, dir_off, "loca", &loca_off, &loca_len) != 0) return NULL;
    if (find_sfnt_table(d, ttf_size, dir_off, "glyf", &glyf_off, &glyf_len) != 0) return NULL;

    uint16_t upem = be16(d + head_off + 18u);
    int16_t loca_fmt = sbe16(d + head_off + 50u);
    if (upem < 16u || upem > 16384u || (loca_fmt != 0 && loca_fmt != 1)) return NULL;

    int16_t asc = sbe16(d + hhea_off + 4u);
    int16_t desc = sbe16(d + hhea_off + 6u);
    int16_t lgap = sbe16(d + hhea_off + 8u);
    uint16_t nhm = be16(d + hhea_off + 34u);
    uint16_t nglyphs = be16(d + maxp_off + 4u);
    if (nglyphs == 0 || asc - desc <= 0) return NULL;

    uint32_t cmap_sub = 0;
    uint16_t cmap_fmt = 0;
    if (select_cmap_subtable(d, ttf_size, cmap_off, cmap_len, &cmap_sub, &cmap_fmt) != 0) {
        return NULL;
    }

    emk_osd_font *f = (emk_osd_font *)calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->data = (uint8_t *)malloc(ttf_size);
    if (!f->data) {
        free(f);
        return NULL;
    }
    memcpy(f->data, d, ttf_size);
    f->size = ttf_size;

    f->cmap_sub_off = cmap_sub;
    f->cmap_fmt = cmap_fmt;
    f->hmtx_off = hmtx_off; f->hmtx_len = hmtx_len;
    f->loca_off = loca_off; f->loca_len = loca_len;
    f->glyf_off = glyf_off; f->glyf_len = glyf_len;
    f->num_glyphs = nglyphs;
    f->num_hmetrics = nhm;
    f->loca_fmt = loca_fmt;
    f->ascent = asc;
    f->descent = desc;
    f->line_gap = lgap;
    f->units_per_em = upem;
    f->pixel_height = pixel_height;
    f->scale = (float)pixel_height / (float)(asc - desc);
    f->ascent_px = ceil_i((float)asc * f->scale);
    f->line_height_px = ceil_i((float)(asc - desc) * f->scale) + 2;
    if (f->line_height_px < pixel_height) f->line_height_px = pixel_height;

    f->refs = 1;
    f->id = next_font_id();
    fmtx_init(&f->mtx);
    return f;
}

emk_osd_font *emk_osd_font_load_file(const char *ttf_path, int pixel_height) {
    if (!ttf_path || !ttf_path[0]) return NULL;
    FILE *fp = fopen(ttf_path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long fsz = ftell(fp);
    if (fsz < 64 || (uint64_t)fsz > TTF_MAX_FILE_BYTES) { fclose(fp); return NULL; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }

    uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
    if (!buf) { fclose(fp); return NULL; }
    size_t got = fread(buf, 1, (size_t)fsz, fp);
    fclose(fp);
    if (got != (size_t)fsz) { free(buf); return NULL; }

    emk_osd_font *f = emk_osd_font_load_mem(buf, got, pixel_height);
    free(buf);
    return f;
}

emk_osd_font *emk_osd_font_retain(emk_osd_font *font) {
    if (font) ref_inc(&font->refs);
    return font;
}

void emk_osd_font_free(emk_osd_font *font) {
    if (!font) return;
    if (ref_dec(&font->refs) <= 0) {
        for (int i = 0; i < TTF_CACHE_SLOTS; i++) {
            free(font->cache[i].alpha);
        }
        fmtx_destroy(&font->mtx);
        free(font->data);
        free(font);
    }
}

uint32_t emk_osd_font_id(const emk_osd_font *font) {
    return font ? font->id : 0u;
}

int emk_osd_font_has_glyph(const emk_osd_font *font, uint32_t codepoint) {
    if (!font) return 0;
    if (codepoint == ' ') return 1;
    return ttf_find_glyph_index(font, codepoint) != 0 ? 1 : 0;
}

/* ---------------- UTF-8 解码与文本测量/抗锯齿合成 ---------------- */

static uint32_t utf8_next_cp(const char **p) {
    const uint8_t *s = (const uint8_t *)(*p);
    if (!*s) return 0;
    uint8_t c0 = s[0];
    if (c0 < 0x80u) { *p += 1; return c0; }
    if ((c0 & 0xE0u) == 0xC0u) {
        if ((s[1] & 0xC0u) != 0x80u) { *p += 1; return '?'; }
        uint32_t cp = ((uint32_t)(c0 & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
        if (cp < 0x80u) { *p += 1; return '?'; }
        *p += 2;
        return cp;
    }
    if ((c0 & 0xF0u) == 0xE0u) {
        if ((s[1] & 0xC0u) != 0x80u || (s[2] & 0xC0u) != 0x80u) { *p += 1; return '?'; }
        uint32_t cp = ((uint32_t)(c0 & 0x0Fu) << 12) |
                      ((uint32_t)(s[1] & 0x3Fu) << 6) | (uint32_t)(s[2] & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) { *p += 1; return '?'; }
        *p += 3;
        return cp;
    }
    if ((c0 & 0xF8u) == 0xF0u) {
        if ((s[1] & 0xC0u) != 0x80u || (s[2] & 0xC0u) != 0x80u || (s[3] & 0xC0u) != 0x80u) {
            *p += 1; return '?';
        }
        uint32_t cp = ((uint32_t)(c0 & 0x07u) << 18) | ((uint32_t)(s[1] & 0x3Fu) << 12) |
                      ((uint32_t)(s[2] & 0x3Fu) << 6) | (uint32_t)(s[3] & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) { *p += 1; return '?'; }
        *p += 4;
        return cp;
    }
    *p += 1;
    return '?';
}

static void store_bgra(uint8_t *p, uint32_t argb) {
    p[0] = (uint8_t)(argb & 0xffu);
    p[1] = (uint8_t)((argb >> 8) & 0xffu);
    p[2] = (uint8_t)((argb >> 16) & 0xffu);
    p[3] = (uint8_t)((argb >> 24) & 0xffu);
}

static void blend_cov_bgra(uint8_t *p, uint32_t col, uint32_t cov) {
    if (cov == 0) return;
    uint32_t sa = (((col >> 24) & 0xffu) * cov + 127u) / 255u;
    if (sa == 0) return;
    if (sa >= 255u) {
        store_bgra(p, col);
        return;
    }
    uint32_t sr = (col >> 16) & 0xffu;
    uint32_t sg = (col >> 8) & 0xffu;
    uint32_t sb = col & 0xffu;
    uint32_t db = p[0], dg = p[1], dr = p[2], da = p[3];
    uint32_t inv = 255u - sa;
    p[0] = (uint8_t)((sb * sa + db * inv + 127u) / 255u);
    p[1] = (uint8_t)((sg * sa + dg * inv + 127u) / 255u);
    p[2] = (uint8_t)((sr * sa + dr * inv + 127u) / 255u);
    p[3] = (uint8_t)(sa + (da * inv + 127u) / 255u);
}

static void put_cov_block(uint8_t *dst, int dst_w, int dst_h, int stride,
                          int x0, int y0, int bw, int bh, uint32_t argb, uint32_t cov) {
    for (int dy = 0; dy < bh; dy++) {
        int y = y0 + dy;
        if ((unsigned)y >= (unsigned)dst_h) continue;
        uint8_t *row = dst + (size_t)y * (size_t)stride;
        for (int dx = 0; dx < bw; dx++) {
            int x = x0 + dx;
            if ((unsigned)x >= (unsigned)dst_w) continue;
            blend_cov_bgra(row + (size_t)x * 4u, argb, cov);
        }
    }
}

int emk_osd_text_measure(emk_osd_font *font, const char *utf8_text,
                         int scale, int *out_w, int *out_h) {
    if (!utf8_text || !utf8_text[0]) return EMK_ERR_PARAM;
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;

    int line_h = font ? font->line_height_px : 8;
    int pad_x = 4 * scale;
    int pad_y = 3 * scale;
    int pen_x = 0;
    int count = 0;

    if (font) fmtx_lock(&font->mtx);
    const char *p = utf8_text;
    while (*p && count < 160) {
        uint32_t cp = utf8_next_cp(&p);
        if (!cp) break;
        const ttf_cached_glyph *cg = font ? rasterize_or_cache(font, cp) : NULL;
        if (!cg && font && cp >= 0x80u) cg = rasterize_or_cache(font, '?');
        if (cg) pen_x += cg->advance * scale;
        else pen_x += 9 * scale;
        count++;
    }
    if (font) fmtx_unlock(&font->mtx);

    if (count == 0) return EMK_ERR_PARAM;

    int w = pen_x + 2 * pad_x + 4;
    int h = line_h * scale + 2 * pad_y + 4;
    w = (w + 15) & ~15;
    h = (h + 1) & ~1;
    if (w > EMK_OSD_MAX_DIM || h > EMK_OSD_MAX_DIM) return EMK_ERR_PARAM;
    if ((size_t)w * (size_t)h * 4u > EMK_OSD_MAX_PLANE_BYTES) return EMK_ERR_PARAM;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return EMK_OK;
}

int emk_osd_text_render(emk_osd_font *font, const char *utf8_text,
                        int scale, uint32_t fg_argb, uint32_t bg_argb,
                        uint8_t *dst_bgra, int dst_w, int dst_h, int dst_stride) {
    if (!utf8_text || !dst_bgra || dst_w <= 0 || dst_h <= 0) return EMK_ERR_PARAM;
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;
    if (dst_stride <= 0) dst_stride = dst_w * 4;

    for (int y = 0; y < dst_h; y++) {
        uint8_t *row = dst_bgra + (size_t)y * (size_t)dst_stride;
        for (int x = 0; x < dst_w; x++) {
            store_bgra(row + (size_t)x * 4u, bg_argb);
        }
    }

    int line_h = font ? font->line_height_px : 8;
    int pad_x = 4 * scale;
    int pad_y = 3 * scale;
    uint32_t shadow_argb = 0xD0000000u;

    if (font) fmtx_lock(&font->mtx);
    for (int pass = 0; pass < 2; pass++) {
        uint32_t col = (pass == 0) ? shadow_argb : fg_argb;
        int off = (pass == 0) ? 1 : 0;
        if (pass == 0 && ((fg_argb & 0x00ffffffu) == 0)) continue;

        int pen_x = pad_x;
        int count = 0;
        const char *p = utf8_text;
        while (*p && count < 160) {
            uint32_t cp = utf8_next_cp(&p);
            if (!cp) break;
            count++;

            const ttf_cached_glyph *cg = font ? rasterize_or_cache(font, cp) : NULL;
            if (!cg && font && cp >= 0x80u) cg = rasterize_or_cache(font, '?');

            if (cg) {
                if (cg->w > 0 && cg->h > 0 && cg->alpha) {
                    int gx0 = pen_x + cg->xoff * scale + off;
                    int gy0 = pad_y + cg->yoff * scale + off;
                    for (int r = 0; r < cg->h; r++) {
                        const uint8_t *arow = cg->alpha + (size_t)r * (size_t)cg->w;
                        for (int c = 0; c < cg->w; c++) {
                            uint32_t a = arow[c];
                            if (a > 0) {
                                put_cov_block(dst_bgra, dst_w, dst_h, dst_stride,
                                              gx0 + c * scale, gy0 + r * scale,
                                              scale, scale, col, a);
                            }
                        }
                    }
                }
                pen_x += cg->advance * scale;
            } else {
                uint32_t ac = (cp >= 0x20u && cp <= 0x7Eu) ? cp : '?';
                const uint8_t *glyph8 = k_font8x8[ac - 0x20u];
                int y_center = (line_h > 8) ? ((line_h - 8) / 2) : 0;
                int gx0 = pen_x + off;
                int gy0 = pad_y + y_center * scale + off;
                for (int r = 0; r < 8; r++) {
                    uint8_t bits = glyph8[r];
                    if (!bits) continue;
                    for (int c = 0; c < 8; c++) {
                        if (bits & (uint8_t)(0x80u >> c)) {
                            put_cov_block(dst_bgra, dst_w, dst_h, dst_stride,
                                          gx0 + c * scale, gy0 + r * scale,
                                          scale, scale, col, 255u);
                        }
                    }
                }
                pen_x += 9 * scale;
            }
        }
    }
    if (font) fmtx_unlock(&font->mtx);
    return EMK_OK;
}
