#include "test_sim.h"

#include <stdio.h>
#include <string.h>

typedef struct sim_bw {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    uint8_t cur;
    int nb;
    int err;
} sim_bw;

static void bw_init(sim_bw *w, uint8_t *buf, size_t cap) {
    w->buf = buf;
    w->cap = cap;
    w->pos = 0;
    w->cur = 0;
    w->nb = 0;
    w->err = 0;
}

static void bw_bit(sim_bw *w, int v) {
    if (w->err) return;
    w->cur = (uint8_t)((w->cur << 1) | (v & 1));
    if (++w->nb == 8) {
        if (w->pos >= w->cap) {
            w->err = 1;
            return;
        }
        w->buf[w->pos++] = w->cur;
        w->cur = 0;
        w->nb = 0;
    }
}

static void bw_bits(sim_bw *w, uint32_t v, int n) {
    for (int i = n - 1; i >= 0; i--) bw_bit(w, (int)((v >> i) & 1u));
}

static void bw_ue(sim_bw *w, uint32_t v) {
    uint32_t x = v + 1u;
    int n = 0;
    while ((1u << (n + 1)) <= x && n < 24) n++;
    for (int i = 0; i < n; i++) bw_bit(w, 0);
    bw_bits(w, x, n + 1);
}

static void bw_se(sim_bw *w, int v) {
    uint32_t u = (v <= 0) ? (uint32_t)(-2 * v) : (uint32_t)(2 * v - 1);
    bw_ue(w, u);
}

static void bw_align0(sim_bw *w) {
    while (w->nb) bw_bit(w, 0);
}

static void bw_bytes(sim_bw *w, const uint8_t *p, size_t n) {
    bw_align0(w);
    if (w->err || w->pos + n > w->cap) {
        w->err = 1;
        return;
    }
    memcpy(w->buf + w->pos, p, n);
    w->pos += n;
}

static size_t bw_trail(sim_bw *w) {
    bw_bit(w, 1);
    bw_align0(w);
    return w->err ? 0 : w->pos;
}

static size_t append_nal(uint8_t *dst, size_t cap, size_t off, uint8_t hdr,
                         const uint8_t *rbsp, size_t rlen) {
    if (off + 5 > cap) return 0;
    dst[off++] = 0;
    dst[off++] = 0;
    dst[off++] = 0;
    dst[off++] = 1;
    dst[off++] = hdr;
    int zeros = 0;
    for (size_t i = 0; i < rlen; i++) {
        uint8_t b = rbsp[i];
        if (zeros >= 2 && b <= 3) {
            if (off >= cap) return 0;
            dst[off++] = 0x03;
            zeros = 0;
        }
        if (off >= cap) return 0;
        dst[off++] = b;
        zeros = (b == 0) ? (zeros + 1) : 0;
    }
    return off;
}

static uint8_t clamp_u8(int v, int lo, int hi) {
    if (v < lo) return (uint8_t)lo;
    if (v > hi) return (uint8_t)hi;
    return (uint8_t)v;
}

static void rgb_to_yuv(int r, int g, int b, uint8_t *y, uint8_t *u, uint8_t *v) {
    int yy = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
    int uu = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
    int vv = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
    *y = clamp_u8(yy, 16, 235);
    *u = clamp_u8(uu, 16, 240);
    *v = clamp_u8(vv, 16, 240);
}

typedef struct sim_canvas {
    uint8_t y[SIM_WIDTH * SIM_HEIGHT];
    uint8_t u[(SIM_WIDTH / 2) * (SIM_HEIGHT / 2)];
    uint8_t v[(SIM_WIDTH / 2) * (SIM_HEIGHT / 2)];
} sim_canvas;

static void put_px(sim_canvas *c, int x, int y, uint8_t yy, uint8_t uu, uint8_t vv) {
    if ((unsigned)x >= SIM_WIDTH || (unsigned)y >= SIM_HEIGHT) return;
    c->y[y * SIM_WIDTH + x] = yy;
    int ci = (y >> 1) * (SIM_WIDTH >> 1) + (x >> 1);
    c->u[ci] = uu;
    c->v[ci] = vv;
}

static void fill_rect(sim_canvas *c, int x0, int y0, int w, int h, int r, int g, int b) {
    uint8_t yy, uu, vv;
    rgb_to_yuv(r, g, b, &yy, &uu, &vv);
    int x1 = x0 + w, y1 = y0 + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > SIM_WIDTH) x1 = SIM_WIDTH;
    if (y1 > SIM_HEIGHT) y1 = SIM_HEIGHT;
    for (int y = y0; y < y1; y++) {
        memset(&c->y[y * SIM_WIDTH + x0], yy, (size_t)(x1 - x0));
        if ((y & 1) == 0) {
            int cx0 = x0 >> 1, cx1 = (x1 + 1) >> 1;
            int row = (y >> 1) * (SIM_WIDTH >> 1);
            for (int cx = cx0; cx < cx1; cx++) {
                c->u[row + cx] = uu;
                c->v[row + cx] = vv;
            }
        }
    }
}

static const uint8_t *glyph_5x7(char ch) {
    static const struct {
        char c;
        uint8_t r[7];
    } font[] = {
        {'0', {0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e}},
        {'1', {0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e}},
        {'2', {0x0e, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1f}},
        {'3', {0x1f, 0x02, 0x04, 0x06, 0x01, 0x11, 0x0e}},
        {'4', {0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02}},
        {'5', {0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e}},
        {'6', {0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e}},
        {'7', {0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
        {'8', {0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e}},
        {'9', {0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c}},
        {'A', {0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}},
        {'B', {0x1e, 0x11, 0x11, 0x1e, 0x11, 0x11, 0x1e}},
        {'C', {0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e}},
        {'D', {0x1c, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1c}},
        {'E', {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f}},
        {'F', {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10}},
        {'G', {0x0e, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0f}},
        {'H', {0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}},
        {'I', {0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e}},
        {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
        {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f}},
        {'M', {0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11}},
        {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
        {'O', {0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}},
        {'P', {0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10}},
        {'R', {0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11}},
        {'S', {0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e}},
        {'T', {0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
        {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}},
        {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04}},
        {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1b, 0x11}},
        {'X', {0x11, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x11}},
        {'#', {0x0a, 0x1f, 0x0a, 0x0a, 0x1f, 0x0a, 0x00}},
        {':', {0x00, 0x0c, 0x0c, 0x00, 0x0c, 0x0c, 0x00}},
        {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x0c}},
        {'-', {0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00}},
        {'/', {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}}
    };
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    for (size_t i = 0; i < sizeof(font) / sizeof(font[0]); i++) {
        if (font[i].c == ch) return font[i].r;
    }
    return NULL;
}

static void draw_text(sim_canvas *c, int x, int y, int scale, const char *s, int r, int g, int b) {
    uint8_t yy, uu, vv;
    rgb_to_yuv(r, g, b, &yy, &uu, &vv);
    if (scale < 1) scale = 1;
    for (; *s; s++, x += 6 * scale) {
        const uint8_t *gl = glyph_5x7(*s);
        if (!gl) continue;
        for (int row = 0; row < 7; row++) {
            uint8_t bits = gl[row];
            for (int col = 0; col < 5; col++) {
                if ((bits & (0x10 >> col)) == 0) continue;
                for (int dy = 0; dy < scale; dy++)
                    for (int dx = 0; dx < scale; dx++)
                        put_px(c, x + col * scale + dx, y + row * scale + dy, yy, uu, vv);
            }
        }
    }
}

static void ironbow_rgb(int val, int *r, int *g, int *b) {
    if (val < 0) val = 0;
    if (val > 255) val = 255;
    if (val < 64) {
        *r = val * 2;
        *g = 0;
        *b = 40 + val * 2;
    } else if (val < 128) {
        int t = val - 64;
        *r = 128 + t * 2;
        *g = t;
        *b = 168 - t * 2;
    } else if (val < 192) {
        int t = val - 128;
        *r = 255;
        *g = 64 + t * 3;
        *b = 40 - (t * 40) / 64;
    } else {
        int t = val - 192;
        *r = 255;
        *g = 255;
        *b = t * 4 > 255 ? 255 : t * 4;
    }
}

static void paint_thermal(sim_canvas *c, uint32_t seq) {
    int phase = (int)(seq * 5u);
    int tri_x = phase % 320;
    int hx = 48 + (tri_x < 160 ? tri_x : 320 - tri_x);
    int tri_y = (phase * 3 / 4) % 140;
    int hy = 30 + (tri_y < 70 ? tri_y : 140 - tri_y);
    for (int y = 0; y < SIM_HEIGHT - 22; y++) {
        for (int x = 0; x < SIM_WIDTH; x++) {
            int dx = x - hx, dy = y - hy;
            int d2 = dx * dx + dy * dy;
            int heat = 35 + (x * 40) / SIM_WIDTH + ((SIM_HEIGHT - y) * 25) / SIM_HEIGHT;
            if (d2 < 3600) heat += (3600 - d2) / 18;
            int dx2 = x - (SIM_WIDTH - hx), dy2 = y - (SIM_HEIGHT - 24 - hy / 2);
            int d2b = dx2 * dx2 + dy2 * dy2;
            if (d2b < 1800) heat += (1800 - d2b) / 22;
            int r, g, b;
            ironbow_rgb(heat, &r, &g, &b);
            uint8_t yy, uu, vv;
            rgb_to_yuv(r, g, b, &yy, &uu, &vv);
            c->y[y * SIM_WIDTH + x] = yy;
            if (((x | y) & 1) == 0) {
                int ci = (y >> 1) * (SIM_WIDTH >> 1) + (x >> 1);
                c->u[ci] = uu;
                c->v[ci] = vv;
            }
        }
    }
    fill_rect(c, hx - 10, hy - 1, 7, 2, 255, 255, 255);
    fill_rect(c, hx + 4, hy - 1, 7, 2, 255, 255, 255);
    fill_rect(c, hx - 1, hy - 10, 2, 7, 255, 255, 255);
    fill_rect(c, hx - 1, hy + 4, 2, 7, 255, 255, 255);

    fill_rect(c, 6, 6, 114, 24, 18, 22, 30);
    char tbuf[48];
    int tmax = 435 + (int)(seq % 28u);
    snprintf(tbuf, sizeof tbuf, "MAX %d.%dC", tmax / 10, tmax % 10);
    draw_text(c, 10, 9, 1, tbuf, 255, 220, 90);
    draw_text(c, 10, 19, 1, "MIN 27.4C", 130, 210, 255);

    fill_rect(c, 0, SIM_HEIGHT - 22, SIM_WIDTH, 22, 16, 18, 24);
    snprintf(tbuf, sizeof tbuf, "EMK THERMAL #%05u", (unsigned)(seq + 1u));
    draw_text(c, 8, SIM_HEIGHT - 15, 1, tbuf, 240, 245, 255);
}

static void paint_bars(sim_canvas *c, uint32_t seq) {
    static const int cols[8][3] = {
        {215, 215, 215}, {215, 215, 24}, {24, 215, 215}, {24, 215, 24},
        {215, 24, 215},  {215, 24, 24},  {24, 24, 215},  {36, 36, 36}
    };
    int bar_w = SIM_WIDTH / 8;
    for (int i = 0; i < 8; i++) {
        fill_rect(c, i * bar_w, 0, bar_w, SIM_HEIGHT - 28, cols[i][0], cols[i][1], cols[i][2]);
    }
    int scan_x = (int)((seq * 8u) % (uint32_t)(SIM_WIDTH - 12));
    fill_rect(c, scan_x, 0, 12, SIM_HEIGHT - 28, 250, 250, 250);

    fill_rect(c, 0, SIM_HEIGHT - 28, SIM_WIDTH, 28, 20, 24, 32);
    int prog = (int)((seq * 6u) % (uint32_t)(SIM_WIDTH - 16));
    fill_rect(c, 8, SIM_HEIGHT - 8, prog, 4, 60, 210, 120);
    char label[48];
    snprintf(label, sizeof label, "EMK BARS 256X144 #%05u", (unsigned)(seq + 1u));
    draw_text(c, 8, SIM_HEIGHT - 22, 1, label, 245, 245, 245);
}

static void paint_radar(sim_canvas *c, uint32_t seq) {
    fill_rect(c, 0, 0, SIM_WIDTH, SIM_HEIGHT - 22, 18, 30, 44);
    for (int x = 32; x < SIM_WIDTH; x += 32) fill_rect(c, x, 0, 1, SIM_HEIGHT - 22, 32, 54, 72);
    for (int y = 24; y < SIM_HEIGHT - 22; y += 24) fill_rect(c, 0, y, SIM_WIDTH, 1, 32, 54, 72);

    int cx = SIM_WIDTH / 2, cy = (SIM_HEIGHT - 22) / 2;
    fill_rect(c, cx - 36, cy, 72, 2, 90, 235, 120);
    fill_rect(c, cx, cy - 30, 2, 60, 90, 235, 120);

    int sweep = (int)((seq * 7u) % (uint32_t)(SIM_WIDTH - 24)) + 12;
    fill_rect(c, sweep, 8, 3, SIM_HEIGHT - 38, 70, 200, 255);

    int bx = 32 + (int)((seq * 9u) % 192u);
    int by = 18 + (int)((seq * 5u) % 80u);
    fill_rect(c, bx - 4, by - 4, 9, 9, 255, 95, 70);

    fill_rect(c, 0, SIM_HEIGHT - 22, SIM_WIDTH, 22, 14, 20, 28);
    char label[48];
    snprintf(label, sizeof label, "EMK RADAR #%05u", (unsigned)(seq + 1u));
    draw_text(c, 8, SIM_HEIGHT - 15, 1, label, 130, 245, 160);
}

static void render_scene(sim_canvas *c, int scene, uint32_t seq) {
    int eff = scene;
    if (eff == SIM_SCENE_CYCLE) eff = (int)((seq / 25u) % 3u);
    if (eff == SIM_SCENE_BARS) paint_bars(c, seq);
    else if (eff == SIM_SCENE_RADAR) paint_radar(c, seq);
    else paint_thermal(c, seq);
}

const char *test_sim_scene_name(int scene) {
    switch (scene) {
    case SIM_SCENE_THERMAL: return "thermal";
    case SIM_SCENE_BARS: return "bars";
    case SIM_SCENE_RADAR: return "radar";
    default: return "cycle";
    }
}

static int build_h264(int scene, uint32_t seq_no, uint8_t *out, size_t cap, size_t *out_len) {
    enum { MB_W = SIM_WIDTH / 16, MB_H = SIM_HEIGHT / 16 };
    sim_canvas cv;
    render_scene(&cv, scene, seq_no);

    uint8_t sps_rbsp[32], pps_rbsp[32];
    sim_bw w;

    /* Baseline profile (66), level 3.0, POC type 2 */
    bw_init(&w, sps_rbsp, sizeof sps_rbsp);
    bw_bits(&w, 66, 8);
    bw_bits(&w, 0x80, 8);
    bw_bits(&w, 30, 8);
    bw_ue(&w, 0);
    bw_ue(&w, 0);
    bw_ue(&w, 2);
    bw_ue(&w, 1);
    bw_bit(&w, 0);
    bw_ue(&w, MB_W - 1);
    bw_ue(&w, MB_H - 1);
    bw_bit(&w, 1);
    bw_bit(&w, 1);
    bw_bit(&w, 0);
    bw_bit(&w, 0);
    size_t sps_len = bw_trail(&w);

    bw_init(&w, pps_rbsp, sizeof pps_rbsp);
    bw_ue(&w, 0);
    bw_ue(&w, 0);
    bw_bit(&w, 0);
    bw_bit(&w, 0);
    bw_ue(&w, 0);
    bw_ue(&w, 0);
    bw_ue(&w, 0);
    bw_bit(&w, 0);
    bw_bits(&w, 0, 2);
    bw_se(&w, 0);
    bw_se(&w, 0);
    bw_se(&w, 0);
    bw_bit(&w, 1);
    bw_bit(&w, 0);
    bw_bit(&w, 0);
    size_t pps_len = bw_trail(&w);
    if (!sps_len || !pps_len) return EMK_ERR_NOMEM;

    static uint8_t slice_rbsp[60000];
    bw_init(&w, slice_rbsp, sizeof slice_rbsp);
    bw_ue(&w, 0);                   /* first_mb_in_slice */
    bw_ue(&w, 7);                   /* slice_type = I */
    bw_ue(&w, 0);                   /* pps_id */
    bw_bits(&w, 0, 4);              /* frame_num */
    bw_ue(&w, seq_no & 0xffu);      /* idr_pic_id */
    bw_bit(&w, 0);                  /* no_output_of_prior_pics_flag */
    bw_bit(&w, 0);                  /* long_term_reference_flag */
    bw_se(&w, 0);                   /* slice_qp_delta */
    bw_ue(&w, 1);                   /* disable_deblocking_filter_idc = 1 */

    uint8_t mb_pixels[384];
    for (int my = 0; my < MB_H; my++) {
        for (int mx = 0; mx < MB_W; mx++) {
            bw_ue(&w, 25);          /* I_PCM */
            uint8_t *dst = mb_pixels;
            for (int r = 0; r < 16; r++) {
                memcpy(dst, &cv.y[(my * 16 + r) * SIM_WIDTH + mx * 16], 16);
                dst += 16;
            }
            for (int r = 0; r < 8; r++) {
                memcpy(dst, &cv.u[(my * 8 + r) * (SIM_WIDTH / 2) + mx * 8], 8);
                dst += 8;
            }
            for (int r = 0; r < 8; r++) {
                memcpy(dst, &cv.v[(my * 8 + r) * (SIM_WIDTH / 2) + mx * 8], 8);
                dst += 8;
            }
            bw_bytes(&w, mb_pixels, sizeof mb_pixels);
        }
    }
    size_t sl_len = bw_trail(&w);
    if (!sl_len) return EMK_ERR_NOMEM;

    size_t off = 0;
    off = append_nal(out, cap, off, 0x67, sps_rbsp, sps_len);
    if (!off) return EMK_ERR_NOMEM;
    off = append_nal(out, cap, off, 0x68, pps_rbsp, pps_len);
    if (!off) return EMK_ERR_NOMEM;
    off = append_nal(out, cap, off, 0x65, slice_rbsp, sl_len);
    if (!off) return EMK_ERR_NOMEM;
    *out_len = off;
    return EMK_OK;
}

static size_t append_nal2(uint8_t *dst, size_t cap, size_t off, uint8_t h0, uint8_t h1,
                          const uint8_t *rbsp, size_t rlen) {
    if (off + 6 > cap) return 0;
    dst[off++] = 0;
    dst[off++] = 0;
    dst[off++] = 0;
    dst[off++] = 1;
    dst[off++] = h0;
    dst[off++] = h1;
    int zeros = 0;
    for (size_t i = 0; i < rlen; i++) {
        uint8_t b = rbsp[i];
        if (zeros >= 2 && b <= 3) {
            if (off >= cap) return 0;
            dst[off++] = 0x03;
            zeros = 0;
        }
        if (off >= cap) return 0;
        dst[off++] = b;
        zeros = (b == 0) ? (zeros + 1) : 0;
    }
    return off;
}

static void hevc_write_ptl(sim_bw *w) {
    /* Main profile (1), Main tier (0), Level 3.1 (93) */
    bw_bits(w, 0, 2);
    bw_bit(w, 0);
    bw_bits(w, 1, 5);
    bw_bits(w, 0x60000000u, 32); /* compat flags: Main (1) + Main 10 (2) */
    bw_bit(w, 1);                /* progressive */
    bw_bit(w, 0);                /* interlaced */
    bw_bit(w, 1);                /* non_packed */
    bw_bit(w, 1);                /* frame_only */
    bw_bits(w, 0, 7);
    bw_bit(w, 0);                /* one_picture_only = 0 */
    bw_bits(w, 0, 32);
    bw_bits(w, 0, 3);
    bw_bit(w, 0);                /* inbld = 0 */
    bw_bits(w, 93, 8);           /* level_idc = 93 (3.1) */
}

/* ITU-T H.265 §9.3.5 CABAC 算术编码引擎（用于标准 I_PCM 帧生成） */
typedef struct hevc_cabac {
    uint32_t low;
    uint32_t range;
    int first_bit;
    uint32_t outstanding;
    uint8_t p_state;
    uint8_t mps;
} hevc_cabac;

static void cabac_reinit(hevc_cabac *c) {
    c->low = 0;
    c->range = 510;
    c->first_bit = 1;
    c->outstanding = 0;
}

static void cabac_put_bit(hevc_cabac *c, sim_bw *w, int b) {
    if (c->first_bit) c->first_bit = 0;
    else bw_bit(w, b);
    while (c->outstanding > 0) {
        bw_bit(w, 1 - b);
        c->outstanding--;
    }
}

static void cabac_renorm(hevc_cabac *c, sim_bw *w) {
    while (c->range < 256) {
        if (c->low >= 512) {
            c->low -= 512;
            cabac_put_bit(c, w, 1);
        } else if (c->low < 256) {
            cabac_put_bit(c, w, 0);
        } else {
            c->low -= 256;
            c->outstanding++;
        }
        c->range <<= 1;
        c->low <<= 1;
    }
}

static void cabac_encode_decision(hevc_cabac *c, sim_bw *w, int bin) {
    static const uint8_t LPS[64][4] = {
        {128, 176, 208, 240}, {128, 167, 197, 227}, {128, 158, 187, 216}, {123, 150, 178, 205},
        {116, 142, 169, 195}, {111, 135, 160, 185}, {105, 128, 152, 175}, {100, 122, 144, 166},
        { 95, 116, 137, 158}, { 90, 110, 130, 150}, { 85, 104, 123, 142}, { 81,  99, 117, 135},
        { 77,  94, 111, 128}, { 73,  89, 105, 122}, { 69,  85, 100, 116}, { 66,  80,  95, 110},
        { 62,  76,  90, 104}, { 59,  72,  86,  99}, { 56,  69,  81,  94}, { 53,  65,  77,  89},
        { 51,  62,  73,  85}, { 48,  59,  69,  80}, { 46,  56,  66,  76}, { 43,  53,  63,  72},
        { 41,  50,  59,  69}, { 39,  48,  56,  65}, { 37,  45,  54,  62}, { 35,  43,  51,  59},
        { 33,  41,  48,  56}, { 32,  39,  46,  53}, { 30,  37,  43,  50}, { 29,  35,  41,  48},
        { 27,  33,  39,  45}, { 26,  31,  37,  43}, { 24,  30,  35,  41}, { 23,  28,  33,  39},
        { 22,  27,  32,  37}, { 21,  26,  30,  35}, { 20,  24,  29,  33}, { 19,  23,  27,  31},
        { 18,  22,  26,  30}, { 17,  21,  25,  28}, { 16,  20,  23,  27}, { 15,  19,  22,  25},
        { 14,  18,  21,  24}, { 14,  17,  20,  23}, { 13,  16,  19,  22}, { 12,  15,  18,  21},
        { 12,  14,  17,  20}, { 11,  14,  16,  19}, { 11,  13,  15,  18}, { 10,  12,  15,  17},
        { 10,  12,  14,  16}, {  9,  11,  13,  15}, {  9,  11,  12,  14}, {  8,  10,  12,  14},
        {  8,   9,  11,  13}, {  7,   9,  11,  12}, {  7,   9,  10,  12}, {  7,   8,  10,  11},
        {  6,   8,   9,  11}, {  6,   7,   9,  10}, {  6,   7,   8,   9}, {  2,   2,   2,   2}
    };
    static const uint8_t TLPS[64] = {
         0,  0,  1,  2,  2,  4,  4,  5,  6,  7,  8,  9,  9, 11, 11, 12,
        13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22, 23, 24,
        24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33,
        33, 33, 34, 34, 35, 35, 35, 36, 36, 36, 37, 37, 37, 38, 38, 63
    };
    static const uint8_t TMPS[64] = {
         1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15, 16,
        17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32,
        33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48,
        49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 62, 63
    };
    uint32_t q = (c->range >> 6) & 3u;
    uint32_t lps = LPS[c->p_state][q];
    c->range -= lps;
    if ((uint8_t)bin != c->mps) {
        c->low += c->range;
        c->range = lps;
        if (c->p_state == 0) c->mps = (uint8_t)(1u - c->mps);
        c->p_state = TLPS[c->p_state];
    } else {
        c->p_state = TMPS[c->p_state];
    }
    cabac_renorm(c, w);
}

static void cabac_encode_terminate(hevc_cabac *c, sim_bw *w, int bin) {
    c->range -= 2;
    if (bin) {
        c->low += c->range;
        c->range = 2;
        cabac_renorm(c, w);
        cabac_put_bit(c, w, (int)((c->low >> 9) & 1u));
        bw_bits(w, ((c->low >> 7) & 3u) | 1u, 2);
    } else {
        cabac_renorm(c, w);
    }
}

static int build_h265(int scene, uint32_t seq_no, uint8_t *out, size_t cap, size_t *out_len) {
    /* 纯 C 标准 ITU-T H.265 / ISO 23008-2 I_PCM 关键帧编码（256x144 4:2:0 8-bit），
       可被 Chrome WebRTC / VLC / FFmpeg 等标准 HEVC 解码器直接硬件/软件解码播放。 */
    enum { CTB_W = SIM_WIDTH / 16, CTB_H = SIM_HEIGHT / 16, TOT_CTB = CTB_W * CTB_H };
    sim_canvas cv;
    render_scene(&cv, scene, seq_no);

    uint8_t vps_rbsp[64], sps_rbsp[64], pps_rbsp[32];
    sim_bw w;

    /* VPS (NAL type 32) */
    bw_init(&w, vps_rbsp, sizeof vps_rbsp);
    bw_bits(&w, 0, 4);          /* vps_id */
    bw_bit(&w, 1);              /* base_layer_internal */
    bw_bit(&w, 1);              /* base_layer_available */
    bw_bits(&w, 0, 6);          /* max_layers_minus1 */
    bw_bits(&w, 0, 3);          /* max_sub_layers_minus1 */
    bw_bit(&w, 1);              /* temporal_id_nesting */
    bw_bits(&w, 0xffffu, 16);
    hevc_write_ptl(&w);
    bw_bit(&w, 1);              /* sub_layer_ordering_info_present */
    bw_ue(&w, 1);               /* max_dec_pic_buffering_minus1 */
    bw_ue(&w, 0);               /* max_num_reorder_pics */
    bw_ue(&w, 0);               /* max_latency_increase_plus1 */
    bw_bits(&w, 0, 6);          /* max_layer_id */
    bw_ue(&w, 0);               /* num_layer_sets_minus1 */
    bw_bit(&w, 0);              /* timing_info_present */
    bw_bit(&w, 0);              /* vps_extension */
    size_t vps_len = bw_trail(&w);

    /* SPS (NAL type 33): CTB=16x16, PCM enabled (8-bit, 16x16) */
    bw_init(&w, sps_rbsp, sizeof sps_rbsp);
    bw_bits(&w, 0, 4);          /* vps_id */
    bw_bits(&w, 0, 3);          /* max_sub_layers_minus1 */
    bw_bit(&w, 1);              /* temporal_id_nesting */
    hevc_write_ptl(&w);
    bw_ue(&w, 0);               /* sps_id */
    bw_ue(&w, 1);               /* chroma_format_idc = 4:2:0 */
    bw_ue(&w, SIM_WIDTH);
    bw_ue(&w, SIM_HEIGHT);
    bw_bit(&w, 0);              /* conformance_window_flag */
    bw_ue(&w, 0);               /* bit_depth_luma_minus8 */
    bw_ue(&w, 0);               /* bit_depth_chroma_minus8 */
    bw_ue(&w, 4);               /* log2_max_pic_order_cnt_lsb_minus4 */
    bw_bit(&w, 1);              /* sub_layer_ordering_info_present */
    bw_ue(&w, 1);               /* max_dec_pic_buffering_minus1 */
    bw_ue(&w, 0);               /* max_num_reorder_pics */
    bw_ue(&w, 0);               /* max_latency_increase_plus1 */
    bw_ue(&w, 1);               /* log2_min_luma_coding_block_size_minus3 (16) */
    bw_ue(&w, 0);               /* log2_diff_max_min_luma_coding_block_size (CTB=16) */
    bw_ue(&w, 0);               /* log2_min_luma_transform_block_size_minus2 (4) */
    bw_ue(&w, 2);               /* log2_diff_max_min_luma_transform_block_size (16) */
    bw_ue(&w, 0);               /* max_transform_hierarchy_depth_inter */
    bw_ue(&w, 0);               /* max_transform_hierarchy_depth_intra */
    bw_bit(&w, 0);              /* scaling_list_enabled */
    bw_bit(&w, 0);              /* amp_enabled */
    bw_bit(&w, 0);              /* sao_enabled = 0 */
    bw_bit(&w, 1);              /* pcm_enabled_flag = 1 */
    bw_bits(&w, 7, 4);          /* pcm_sample_bit_depth_luma_minus1 = 7 */
    bw_bits(&w, 7, 4);          /* pcm_sample_bit_depth_chroma_minus1 = 7 */
    bw_ue(&w, 1);               /* log2_min_pcm_luma_coding_block_size_minus3 (16) */
    bw_ue(&w, 0);               /* log2_diff_max_min_pcm_luma_coding_block_size */
    bw_bit(&w, 1);              /* pcm_loop_filter_disabled_flag = 1 */
    bw_ue(&w, 0);               /* num_short_term_ref_pic_sets */
    bw_bit(&w, 0);              /* long_term_ref_pics_present */
    bw_bit(&w, 0);              /* sps_temporal_mvp_enabled */
    bw_bit(&w, 0);              /* strong_intra_smoothing_enabled */
    bw_bit(&w, 0);              /* vui_parameters_present */
    bw_bit(&w, 0);              /* sps_extension_present */
    size_t sps_len = bw_trail(&w);

    /* PPS (NAL type 34): deblocking disabled */
    bw_init(&w, pps_rbsp, sizeof pps_rbsp);
    bw_ue(&w, 0);               /* pps_id */
    bw_ue(&w, 0);               /* sps_id */
    bw_bit(&w, 0);              /* dependent_slice_segments_enabled */
    bw_bit(&w, 0);              /* output_flag_present */
    bw_bits(&w, 0, 3);          /* num_extra_slice_header_bits */
    bw_bit(&w, 0);              /* sign_data_hiding_enabled */
    bw_bit(&w, 0);              /* cabac_init_present */
    bw_ue(&w, 0);               /* num_ref_idx_l0_default_active_minus1 */
    bw_ue(&w, 0);               /* num_ref_idx_l1_default_active_minus1 */
    bw_se(&w, 0);               /* init_qp_minus26 = 0 (SliceQpY = 26) */
    bw_bit(&w, 0);              /* constrained_intra_pred */
    bw_bit(&w, 0);              /* transform_skip_enabled */
    bw_bit(&w, 0);              /* cu_qp_delta_enabled */
    bw_se(&w, 0);               /* pps_cb_qp_offset */
    bw_se(&w, 0);               /* pps_cr_qp_offset */
    bw_bit(&w, 0);              /* pps_slice_chroma_qp_offsets_present */
    bw_bit(&w, 0);              /* weighted_pred */
    bw_bit(&w, 0);              /* weighted_bipred */
    bw_bit(&w, 0);              /* transquant_bypass_enabled */
    bw_bit(&w, 0);              /* tiles_enabled */
    bw_bit(&w, 0);              /* entropy_coding_sync_enabled */
    bw_bit(&w, 1);              /* pps_loop_filter_across_slices_enabled */
    bw_bit(&w, 1);              /* deblocking_filter_control_present = 1 */
    bw_bit(&w, 0);              /* deblocking_filter_override_enabled = 0 */
    bw_bit(&w, 1);              /* pps_deblocking_filter_disabled_flag = 1 */
    bw_bit(&w, 0);              /* pps_scaling_list_data_present */
    bw_bit(&w, 0);              /* lists_modification_present */
    bw_ue(&w, 0);               /* log2_parallel_merge_level_minus2 */
    bw_bit(&w, 0);              /* slice_segment_header_extension_present */
    bw_bit(&w, 0);              /* pps_extension_present */
    size_t pps_len = bw_trail(&w);
    if (!vps_len || !sps_len || !pps_len) return EMK_ERR_NOMEM;

    /* IDR_W_RADL slice (NAL type 19) */
    static uint8_t slice_rbsp[62000];
    bw_init(&w, slice_rbsp, sizeof slice_rbsp);
    bw_bit(&w, 1);              /* first_slice_segment_in_pic_flag = 1 */
    bw_bit(&w, 0);              /* no_output_of_prior_pics_flag = 0 */
    bw_ue(&w, 0);               /* slice_pic_parameter_set_id = 0 */
    bw_ue(&w, 2);               /* slice_type = I (2) */
    bw_se(&w, 0);               /* slice_qp_delta = 0 */
    bw_trail(&w);               /* byte_alignment() before slice_segment_data */

    /* CABAC init for I-slice part_mode[0]: initValue = 184, SliceQpY = 26 -> mps = 1, pStateIdx = 0 */
    hevc_cabac cabac;
    cabac_reinit(&cabac);
    cabac.p_state = 0;
    cabac.mps = 1;

    uint8_t ctb_pixels[384];
    int ctb_idx = 0;
    for (int cy = 0; cy < CTB_H; cy++) {
        for (int cx = 0; cx < CTB_W; cx++) {
            cabac_encode_decision(&cabac, &w, 1);   /* part_mode = PART_2Nx2N */
            cabac_encode_terminate(&cabac, &w, 1);  /* pcm_flag = 1 (flush) */
            uint8_t *dst = ctb_pixels;
            for (int r = 0; r < 16; r++) {
                memcpy(dst, &cv.y[(cy * 16 + r) * SIM_WIDTH + cx * 16], 16);
                dst += 16;
            }
            for (int r = 0; r < 8; r++) {
                memcpy(dst, &cv.u[(cy * 8 + r) * (SIM_WIDTH / 2) + cx * 8], 8);
                dst += 8;
            }
            for (int r = 0; r < 8; r++) {
                memcpy(dst, &cv.v[(cy * 8 + r) * (SIM_WIDTH / 2) + cx * 8], 8);
                dst += 8;
            }
            bw_bytes(&w, ctb_pixels, sizeof ctb_pixels);
            cabac_reinit(&cabac);
            ctb_idx++;
            cabac_encode_terminate(&cabac, &w, ctb_idx == TOT_CTB ? 1 : 0);
        }
    }
    bw_align0(&w);
    if (w.err || !w.pos) return EMK_ERR_NOMEM;

    size_t off = 0;
    off = append_nal2(out, cap, off, (uint8_t)(32 << 1), 0x01, vps_rbsp, vps_len);
    if (!off) return EMK_ERR_NOMEM;
    off = append_nal2(out, cap, off, (uint8_t)(33 << 1), 0x01, sps_rbsp, sps_len);
    if (!off) return EMK_ERR_NOMEM;
    off = append_nal2(out, cap, off, (uint8_t)(34 << 1), 0x01, pps_rbsp, pps_len);
    if (!off) return EMK_ERR_NOMEM;
    off = append_nal2(out, cap, off, (uint8_t)(19 << 1), 0x01, slice_rbsp, w.pos);
    if (!off) return EMK_ERR_NOMEM;
    *out_len = off;
    return EMK_OK;
}

int test_sim_build_frame(emk_codec codec, int scene, uint32_t seq_no, int keyframe,
                         uint8_t *out, size_t cap, size_t *out_len) {
    (void)keyframe;
    if (!out || !out_len || cap < 64000) return EMK_ERR_PARAM;
    if (codec == EMK_CODEC_H265) return build_h265(scene, seq_no, out, cap, out_len);
    return build_h264(scene, seq_no, out, cap, out_len);
}
