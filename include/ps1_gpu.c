#include "ps1_gpu.h"
#include <string.h>

typedef struct {
    int32_t x;
    int32_t y;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    int32_t u;
    int32_t v;
} GpuVert;

static uint16_t vram[PS1_VRAM_HEIGHT][PS1_VRAM_WIDTH] __attribute__((aligned(64)));

static uint32_t gp0_buf[16];
static int gp0_len = 0;
static int gp0_expected = 0;
static int gp0_polyline = 0;
static uint8_t gp0_polyline_cmd = 0;

static int vram_write_active = 0;
static uint32_t vw_x = 0, vw_y = 0, vw_w = 0, vw_h = 0;
static uint32_t vw_cur_x = 0, vw_cur_y = 0;

static int vram_read_active = 0;
static uint32_t vr_x = 0, vr_y = 0, vr_w = 0, vr_h = 0;
static uint32_t vr_cur_x = 0, vr_cur_y = 0;

static uint32_t gpu_read_latch = 0;
static uint32_t draw_mode = 0;
static uint32_t tex_window = 0;
static int32_t draw_x1 = 0, draw_y1 = 0;
static int32_t draw_x2 = 1023, draw_y2 = 511;
static int32_t draw_off_x = 0, draw_off_y = 0;
static uint32_t mask_bits = 0;

static int display_disabled = 1;
static uint32_t disp_x = 0, disp_y = 0;
static uint32_t disp_mode = 0;
static uint32_t disp_h_range = 0;
static uint32_t disp_v_range = 0;
static uint32_t dma_dir = 0;
static uint32_t irq_active = 0;
static uint32_t vblank_odd = 0;

static uint32_t stat_gp0_count = 0;
static uint32_t stat_gp1_count = 0;

static int32_t sign11(uint32_t v) {
    return ((int32_t)(v << 21)) >> 21;
}

static uint16_t rgb888_to_555(int r, int g, int b) {
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return (uint16_t)(((uint16_t)(r >> 3))
                    | ((uint16_t)(g >> 3) << 5)
                    | ((uint16_t)(b >> 3) << 10));
}

static uint16_t blend_pixel(uint16_t dst, uint16_t src, int semi_trans, uint32_t abr) {
    if (!semi_trans) return src;

    int dr = (dst & 0x1F);
    int dg = ((dst >> 5) & 0x1F);
    int db = ((dst >> 10) & 0x1F);

    int sr = (src & 0x1F);
    int sg = ((src >> 5) & 0x1F);
    int sb = ((src >> 10) & 0x1F);

    int rr, rg, rb;
    switch (abr & 3U) {
        case 0:
            rr = (dr + sr) >> 1;
            rg = (dg + sg) >> 1;
            rb = (db + sb) >> 1;
            break;
        case 1:
            rr = dr + sr;
            rg = dg + sg;
            rb = db + sb;
            break;
        case 2:
            rr = dr - sr;
            rg = dg - sg;
            rb = db - sb;
            break;
        default:
            rr = dr + (sr >> 2);
            rg = dg + (sg >> 2);
            rb = db + (sb >> 2);
            break;
    }

    if (rr < 0) rr = 0; else if (rr > 31) rr = 31;
    if (rg < 0) rg = 0; else if (rg > 31) rg = 31;
    if (rb < 0) rb = 0; else if (rb > 31) rb = 31;

    return (uint16_t)(rr | (rg << 5) | (rb << 10) | (src & 0x8000U));
}

static void put_pixel(int32_t x, int32_t y, uint16_t color, int semi_trans, uint32_t abr) {
    if (x < draw_x1 || x > draw_x2 || y < draw_y1 || y > draw_y2) return;
    if (x < 0 || x >= PS1_VRAM_WIDTH || y < 0 || y >= PS1_VRAM_HEIGHT) return;

    if ((mask_bits & 2U) && (vram[y][x] & 0x8000U)) return;

    uint16_t out = blend_pixel(vram[y][x], color, semi_trans, abr);
    if (mask_bits & 1U) out |= 0x8000U;
    vram[y][x] = out;
}

static uint16_t sample_tex(uint32_t tpage, uint32_t clut, int32_t u, int32_t v) {
    uint32_t mask_x = (tex_window & 0x1FU) * 8U;
    uint32_t mask_y = ((tex_window >> 5) & 0x1FU) * 8U;
    uint32_t off_x  = ((tex_window >> 10) & 0x1FU) * 8U;
    uint32_t off_y  = ((tex_window >> 15) & 0x1FU) * 8U;

    uint32_t tu = ((uint32_t)u & 0xFFU);
    uint32_t tv = ((uint32_t)v & 0xFFU);
    tu = (tu & ~mask_x) | (off_x & mask_x);
    tv = (tv & ~mask_y) | (off_y & mask_y);

    uint32_t px = (tpage & 0x0FU) * 64U;
    uint32_t py = ((tpage >> 4) & 0x01U) * 256U;
    uint32_t depth = (tpage >> 7) & 0x03U;

    uint32_t clut_x = (clut & 0x3FU) * 16U;
    uint32_t clut_y = (clut >> 6) & 0x1FFU;

    if (depth == 0U) {
        uint16_t word = vram[(py + tv) & 511U][(px + (tu >> 2)) & 1023U];
        uint32_t idx = (word >> ((tu & 3U) * 4U)) & 0x0FU;
        return vram[clut_y][(clut_x + idx) & 1023U];
    } else if (depth == 1U) {
        uint16_t word = vram[(py + tv) & 511U][(px + (tu >> 1)) & 1023U];
        uint32_t idx = (word >> ((tu & 1U) * 8U)) & 0xFFU;
        return vram[clut_y][(clut_x + idx) & 1023U];
    } else {
        return vram[(py + tv) & 511U][(px + tu) & 1023U];
    }
}

static uint16_t modulate_tex(uint16_t texel, uint8_t r, uint8_t g, uint8_t b, int raw_tex) {
    if (raw_tex) return texel;

    int tr = (int)(texel & 0x1FU);
    int tg = (int)((texel >> 5) & 0x1FU);
    int tb = (int)((texel >> 10) & 0x1FU);

    int rr = (tr * (int)r) >> 7;
    int rg = (tg * (int)g) >> 7;
    int rb = (tb * (int)b) >> 7;

    if (rr > 31) rr = 31;
    if (rg > 31) rg = 31;
    if (rb > 31) rb = 31;

    return (uint16_t)(rr | (rg << 5) | (rb << 10) | (texel & 0x8000U));
}

static int64_t edge_fn(int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t px, int32_t py) {
    return (int64_t)(px - ax) * (int64_t)(by - ay) - (int64_t)(py - ay) * (int64_t)(bx - ax);
}

static void draw_triangle(GpuVert v0, GpuVert v1, GpuVert v2,
                          int shaded, int textured, int raw_tex,
                          int semi_trans, uint32_t tpage, uint32_t clut) {
    uint32_t abr = (tpage >> 5) & 3U;

    int64_t area = edge_fn(v0.x, v0.y, v1.x, v1.y, v2.x, v2.y);
    if (area == 0) return;
    if (area < 0) {
        GpuVert tmp = v1;
        v1 = v2;
        v2 = tmp;
        area = -area;
    }

    int32_t min_x = v0.x;
    if (v1.x < min_x) min_x = v1.x;
    if (v2.x < min_x) min_x = v2.x;
    int32_t max_x = v0.x;
    if (v1.x > max_x) max_x = v1.x;
    if (v2.x > max_x) max_x = v2.x;

    int32_t min_y = v0.y;
    if (v1.y < min_y) min_y = v1.y;
    if (v2.y < min_y) min_y = v2.y;
    int32_t max_y = v0.y;
    if (v1.y > max_y) max_y = v1.y;
    if (v2.y > max_y) max_y = v2.y;

    if (min_x < draw_x1) min_x = draw_x1;
    if (min_y < draw_y1) min_y = draw_y1;
    if (max_x > draw_x2) max_x = draw_x2;
    if (max_y > draw_y2) max_y = draw_y2;

    if (min_x > max_x || min_y > max_y) return;

    uint16_t flat_col = rgb888_to_555(v0.r, v0.g, v0.b);

    for (int32_t y = min_y; y <= max_y; y++) {
        for (int32_t x = min_x; x <= max_x; x++) {
            int64_t w0 = edge_fn(v1.x, v1.y, v2.x, v2.y, x, y);
            int64_t w1 = edge_fn(v2.x, v2.y, v0.x, v0.y, x, y);
            int64_t w2 = edge_fn(v0.x, v0.y, v1.x, v1.y, x, y);

            if (w0 < 0 || w1 < 0 || w2 < 0) continue;

            uint8_t cr = v0.r;
            uint8_t cg = v0.g;
            uint8_t cb = v0.b;

            if (shaded) {
                cr = (uint8_t)((w0 * v0.r + w1 * v1.r + w2 * v2.r) / area);
                cg = (uint8_t)((w0 * v0.g + w1 * v1.g + w2 * v2.g) / area);
                cb = (uint8_t)((w0 * v0.b + w1 * v1.b + w2 * v2.b) / area);
            }

            if (textured) {
                int32_t u = (int32_t)((w0 * v0.u + w1 * v1.u + w2 * v2.u) / area);
                int32_t tv = (int32_t)((w0 * v0.v + w1 * v1.v + w2 * v2.v) / area);
                uint16_t texel = sample_tex(tpage, clut, u, tv);
                if (texel == 0x0000U) continue;
                uint16_t col = modulate_tex(texel, cr, cg, cb, raw_tex);
                int st = semi_trans && (texel & 0x8000U);
                put_pixel(x, y, col, st, abr);
            } else {
                uint16_t col = shaded ? rgb888_to_555(cr, cg, cb) : flat_col;
                put_pixel(x, y, col, semi_trans, abr);
            }
        }
    }
}

static void draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                      uint8_t r0, uint8_t g0, uint8_t b0,
                      uint8_t r1, uint8_t g1, uint8_t b1,
                      int shaded, int semi_trans) {
    uint32_t abr = (draw_mode >> 5) & 3U;
    int32_t dx = x1 - x0;
    int32_t dy = y1 - y0;
    int32_t adx = (dx < 0) ? -dx : dx;
    int32_t ady = (dy < 0) ? -dy : dy;
    int32_t steps = (adx > ady) ? adx : ady;

    if (steps == 0) {
        put_pixel(x0, y0, rgb888_to_555(r0, g0, b0), semi_trans, abr);
        return;
    }

    if (steps > 2048) steps = 2048;

    for (int32_t i = 0; i <= steps; i++) {
        int32_t x = x0 + (dx * i) / steps;
        int32_t y = y0 + (dy * i) / steps;
        uint8_t r = shaded ? (uint8_t)(r0 + ((int32_t)(r1 - r0) * i) / steps) : r0;
        uint8_t g = shaded ? (uint8_t)(g0 + ((int32_t)(g1 - g0) * i) / steps) : g0;
        uint8_t b = shaded ? (uint8_t)(b0 + ((int32_t)(b1 - b0) * i) / steps) : b0;
        put_pixel(x, y, rgb888_to_555(r, g, b), semi_trans, abr);
    }
}

static void draw_rect_prim(int32_t x, int32_t y, int32_t w, int32_t h,
                           uint8_t r, uint8_t g, uint8_t b,
                           int textured, int raw_tex, int semi_trans,
                           int32_t u0, int32_t v0, uint32_t clut) {
    uint32_t abr = (draw_mode >> 5) & 3U;
    uint16_t mono = rgb888_to_555(r, g, b);

    for (int32_t dy = 0; dy < h; dy++) {
        int32_t py = y + dy;
        if (py < draw_y1 || py > draw_y2) continue;
        for (int32_t dx = 0; dx < w; dx++) {
            int32_t px = x + dx;
            if (px < draw_x1 || px > draw_x2) continue;

            if (textured) {
                uint16_t texel = sample_tex(draw_mode, clut, u0 + dx, v0 + dy);
                if (texel == 0x0000U) continue;
                uint16_t col = modulate_tex(texel, r, g, b, raw_tex);
                int st = semi_trans && (texel & 0x8000U);
                put_pixel(px, py, col, st, abr);
            } else {
                put_pixel(px, py, mono, semi_trans, abr);
            }
        }
    }
}

static void parse_vert_xy(uint32_t word, GpuVert *v) {
    v->x = sign11(word & 0xFFFFU) + draw_off_x;
    v->y = sign11(word >> 16) + draw_off_y;
}

static void parse_vert_col(uint32_t word, GpuVert *v) {
    v->r = (uint8_t)(word & 0xFFU);
    v->g = (uint8_t)((word >> 8) & 0xFFU);
    v->b = (uint8_t)((word >> 16) & 0xFFU);
}

static void parse_vert_uv(uint32_t word, GpuVert *v) {
    v->u = (int32_t)(word & 0xFFU);
    v->v = (int32_t)((word >> 8) & 0xFFU);
}

static int gp0_cmd_len(uint8_t cmd) {
    if (cmd == 0x00U || cmd == 0x01U || cmd == 0x1FU) return 1;
    if (cmd == 0x02U) return 3;
    if (cmd >= 0xE1U && cmd <= 0xE6U) return 1;
    if (cmd >= 0x80U && cmd <= 0x9FU) return 4;
    if (cmd >= 0xA0U && cmd <= 0xDFU) return 3;

    if ((cmd & 0xE0U) == 0x20U) {
        int is_quad = (cmd & 0x08U) != 0;
        int is_shaded = (cmd & 0x10U) != 0;
        int is_tex = (cmd & 0x04U) != 0;
        int count = is_quad ? 4 : 3;
        return 1 + count * (1 + (is_tex ? 1 : 0)) + (is_shaded ? (count - 1) : 0);
    }

    if ((cmd & 0xE0U) == 0x40U) {
        int is_shaded = (cmd & 0x10U) != 0;
        return is_shaded ? 4 : 3;
    }

    if ((cmd & 0xE0U) == 0x60U) {
        int is_tex = (cmd & 0x04U) != 0;
        int sz = (cmd >> 3) & 3;
        return 2 + (is_tex ? 1 : 0) + ((sz == 0) ? 1 : 0);
    }

    return 1;
}

static void execute_gp0_command(void) {
    uint32_t c0 = gp0_buf[0];
    uint8_t cmd = (uint8_t)(c0 >> 24);

    if (cmd == 0x00U || cmd == 0x01U) return;

    if (cmd == 0x1FU) {
        irq_active = 1;
        return;
    }

    if (cmd == 0x02U) {
        uint16_t fill = rgb888_to_555((int)(c0 & 0xFFU), (int)((c0 >> 8) & 0xFFU), (int)((c0 >> 16) & 0xFFU));
        uint32_t x = gp0_buf[1] & 0x3F0U;
        uint32_t y = (gp0_buf[1] >> 16) & 0x1FFU;
        uint32_t w = (((gp0_buf[2] & 0x3FFU) + 0x0FU) & ~0x0FU);
        uint32_t h = (gp0_buf[2] >> 16) & 0x1FFU;

        for (uint32_t dy = 0; dy < h; dy++) {
            uint32_t py = (y + dy) & 511U;
            for (uint32_t dx = 0; dx < w; dx++) {
                vram[py][(x + dx) & 1023U] = fill;
            }
        }
        return;
    }

    if (cmd == 0xE1U) {
        draw_mode = c0 & 0x00FFFFFFU;
        return;
    }
    if (cmd == 0xE2U) {
        tex_window = c0 & 0x000FFFFFU;
        return;
    }
    if (cmd == 0xE3U) {
        draw_x1 = (int32_t)(c0 & 0x3FFU);
        draw_y1 = (int32_t)((c0 >> 10) & 0x3FFU);
        return;
    }
    if (cmd == 0xE4U) {
        draw_x2 = (int32_t)(c0 & 0x3FFU);
        draw_y2 = (int32_t)((c0 >> 10) & 0x3FFU);
        return;
    }
    if (cmd == 0xE5U) {
        draw_off_x = sign11(c0 & 0x7FFU);
        draw_off_y = sign11((c0 >> 11) & 0x7FFU);
        return;
    }
    if (cmd == 0xE6U) {
        mask_bits = c0 & 3U;
        return;
    }

    if (cmd >= 0xA0U && cmd <= 0xBFU) {
        vw_x = gp0_buf[1] & 0x3FFU;
        vw_y = (gp0_buf[1] >> 16) & 0x1FFU;
        vw_w = ((gp0_buf[2] & 0xFFFFU) - 1U) & 0x3FFU;
        vw_h = (((gp0_buf[2] >> 16) & 0xFFFFU) - 1U) & 0x1FFU;
        vw_w += 1U;
        vw_h += 1U;
        vw_cur_x = 0;
        vw_cur_y = 0;
        vram_write_active = 1;
        return;
    }

    if (cmd >= 0xC0U && cmd <= 0xDFU) {
        vr_x = gp0_buf[1] & 0x3FFU;
        vr_y = (gp0_buf[1] >> 16) & 0x1FFU;
        vr_w = ((gp0_buf[2] & 0xFFFFU) - 1U) & 0x3FFU;
        vr_h = (((gp0_buf[2] >> 16) & 0xFFFFU) - 1U) & 0x1FFU;
        vr_w += 1U;
        vr_h += 1U;
        vr_cur_x = 0;
        vr_cur_y = 0;
        vram_read_active = 1;
        return;
    }

    if (cmd >= 0x80U && cmd <= 0x9FU) {
        uint32_t sx = gp0_buf[1] & 0x3FFU;
        uint32_t sy = (gp0_buf[1] >> 16) & 0x1FFU;
        uint32_t dx = gp0_buf[2] & 0x3FFU;
        uint32_t dy = (gp0_buf[2] >> 16) & 0x1FFU;
        uint32_t w = (((gp0_buf[3] & 0xFFFFU) - 1U) & 0x3FFU) + 1U;
        uint32_t h = ((((gp0_buf[3] >> 16) & 0xFFFFU) - 1U) & 0x1FFU) + 1U;

        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                vram[(dy + y) & 511U][(dx + x) & 1023U] = vram[(sy + y) & 511U][(sx + x) & 1023U];
            }
        }
        return;
    }

    if ((cmd & 0xE0U) == 0x20U) {
        int is_quad = (cmd & 0x08U) != 0;
        int is_shaded = (cmd & 0x10U) != 0;
        int is_tex = (cmd & 0x04U) != 0;
        int semi_trans = (cmd & 0x02U) != 0;
        int raw_tex = (cmd & 0x01U) != 0;
        int count = is_quad ? 4 : 3;

        GpuVert v[4];
        memset(v, 0, sizeof(v));

        uint32_t clut = 0;
        uint32_t tpage = draw_mode;
        int idx = 0;

        for (int i = 0; i < count; i++) {
            if (i == 0 || is_shaded) {
                parse_vert_col(gp0_buf[idx++], &v[i]);
            } else {
                v[i].r = v[0].r;
                v[i].g = v[0].g;
                v[i].b = v[0].b;
            }
            parse_vert_xy(gp0_buf[idx++], &v[i]);
            if (is_tex) {
                uint32_t uv_word = gp0_buf[idx++];
                parse_vert_uv(uv_word, &v[i]);
                if (i == 0) clut = uv_word >> 16;
                else if (i == 1) {
                    uint32_t tp = uv_word >> 16;
                    tpage = (draw_mode & ~0x1FFU) | (tp & 0x1FFU);
                    draw_mode = (draw_mode & ~0x9FFU) | (tp & 0x9FFU);
                }
            }
        }

        draw_triangle(v[0], v[1], v[2], is_shaded, is_tex, raw_tex, semi_trans, tpage, clut);
        if (is_quad) {
            draw_triangle(v[1], v[3], v[2], is_shaded, is_tex, raw_tex, semi_trans, tpage, clut);
        }
        return;
    }

    if ((cmd & 0xE0U) == 0x40U) {
        int is_shaded = (cmd & 0x10U) != 0;
        int semi_trans = (cmd & 0x02U) != 0;

        GpuVert v0, v1;
        parse_vert_col(gp0_buf[0], &v0);
        parse_vert_xy(gp0_buf[1], &v0);
        if (is_shaded) {
            parse_vert_col(gp0_buf[2], &v1);
            parse_vert_xy(gp0_buf[3], &v1);
        } else {
            v1.r = v0.r; v1.g = v0.g; v1.b = v0.b;
            parse_vert_xy(gp0_buf[2], &v1);
        }

        draw_line(v0.x, v0.y, v1.x, v1.y, v0.r, v0.g, v0.b, v1.r, v1.g, v1.b, is_shaded, semi_trans);
        return;
    }

    if ((cmd & 0xE0U) == 0x60U) {
        int is_tex = (cmd & 0x04U) != 0;
        int semi_trans = (cmd & 0x02U) != 0;
        int raw_tex = (cmd & 0x01U) != 0;
        int sz = (cmd >> 3) & 3;

        uint8_t r = (uint8_t)(c0 & 0xFFU);
        uint8_t g = (uint8_t)((c0 >> 8) & 0xFFU);
        uint8_t b = (uint8_t)((c0 >> 16) & 0xFFU);

        int idx = 1;
        int32_t x = sign11(gp0_buf[idx] & 0xFFFFU) + draw_off_x;
        int32_t y = sign11(gp0_buf[idx] >> 16) + draw_off_y;
        idx++;

        int32_t u0 = 0, v0 = 0;
        uint32_t clut = 0;
        if (is_tex) {
            uint32_t uv_word = gp0_buf[idx++];
            u0 = (int32_t)(uv_word & 0xFFU);
            v0 = (int32_t)((uv_word >> 8) & 0xFFU);
            clut = uv_word >> 16;
        }

        int32_t w = 1, h = 1;
        if (sz == 0) {
            w = (int32_t)(gp0_buf[idx] & 0x3FFU);
            h = (int32_t)((gp0_buf[idx] >> 16) & 0x1FFU);
        } else if (sz == 1) {
            w = 1; h = 1;
        } else if (sz == 2) {
            w = 8; h = 8;
        } else {
            w = 16; h = 16;
        }

        draw_rect_prim(x, y, w, h, r, g, b, is_tex, raw_tex, semi_trans, u0, v0, clut);
        return;
    }
}

void ps1_gpu_init(void) {
    memset(vram, 0, sizeof(vram));
    gp0_len = 0;
    gp0_expected = 0;
    gp0_polyline = 0;
    vram_write_active = 0;
    vram_read_active = 0;
    gpu_read_latch = 0;
    draw_mode = 0;
    tex_window = 0;
    draw_x1 = 0;
    draw_y1 = 0;
    draw_x2 = 1023;
    draw_y2 = 511;
    draw_off_x = 0;
    draw_off_y = 0;
    mask_bits = 0;
    display_disabled = 1;
    disp_x = 0;
    disp_y = 0;
    disp_mode = 0;
    disp_h_range = 0;
    disp_v_range = 0;
    dma_dir = 0;
    irq_active = 0;
    vblank_odd = 0;
    stat_gp0_count = 0;
    stat_gp1_count = 0;
}

void ps1_gpu_write_gp0(uint32_t val) {
    stat_gp0_count++;

    if (vram_write_active) {
        uint16_t p0 = (uint16_t)(val & 0xFFFFU);
        uint16_t p1 = (uint16_t)(val >> 16);

        uint32_t py = (vw_y + vw_cur_y) & 511U;
        vram[py][(vw_x + vw_cur_x) & 1023U] = p0;
        vw_cur_x++;
        if (vw_cur_x >= vw_w) {
            vw_cur_x = 0;
            vw_cur_y++;
        }

        if (vw_cur_y < vw_h) {
            py = (vw_y + vw_cur_y) & 511U;
            vram[py][(vw_x + vw_cur_x) & 1023U] = p1;
            vw_cur_x++;
            if (vw_cur_x >= vw_w) {
                vw_cur_x = 0;
                vw_cur_y++;
            }
        }

        if (vw_cur_y >= vw_h) {
            vram_write_active = 0;
        }
        return;
    }

    if (gp0_polyline) {
        if ((val & 0xF000F000U) == 0x50005000U) {
            gp0_polyline = 0;
            gp0_len = 0;
            gp0_expected = 0;
        } else if ((gp0_polyline_cmd & 0x10U) != 0) {
            gp0_buf[0] = gp0_buf[2];
            gp0_buf[1] = gp0_buf[3];
            gp0_buf[2] = val;
            gp0_polyline = 2;
        }
        return;
    }

    if (gp0_len == 0) {
        uint8_t cmd = (uint8_t)(val >> 24);
        gp0_expected = gp0_cmd_len(cmd);
        if ((cmd & 0xE8U) == 0x48U) {
            gp0_polyline_cmd = cmd;
        } else {
            gp0_polyline_cmd = 0;
        }
    }

    if (gp0_len < 16) {
        gp0_buf[gp0_len++] = val;
    }

    if (gp0_len >= gp0_expected) {
        execute_gp0_command();
        gp0_len = 0;
        gp0_expected = 0;
        if (gp0_polyline_cmd != 0) {
            gp0_polyline = 1;
            gp0_polyline_cmd = 0;
        }
    }
}

void ps1_gpu_write_gp1(uint32_t val) {
    uint8_t cmd = (uint8_t)(val >> 24);
    uint32_t param = val & 0x00FFFFFFU;
    stat_gp1_count++;

    switch (cmd) {
        case 0x00U:
            ps1_gpu_init();
            break;
        case 0x01U:
            gp0_len = 0;
            gp0_expected = 0;
            gp0_polyline = 0;
            vram_write_active = 0;
            break;
        case 0x02U:
            irq_active = 0;
            break;
        case 0x03U:
            display_disabled = (int)(param & 1U);
            break;
        case 0x04U:
            dma_dir = param & 3U;
            break;
        case 0x05U:
            disp_x = param & 0x3FFU;
            disp_y = (param >> 10) & 0x1FFU;
            break;
        case 0x06U:
            disp_h_range = param;
            break;
        case 0x07U:
            disp_v_range = param;
            break;
        case 0x08U:
            disp_mode = param & 0xFFU;
            break;
        case 0x10U:
            switch (param & 7U) {
                case 2: gpu_read_latch = tex_window; break;
                case 3: gpu_read_latch = (uint32_t)(draw_x1 & 0x3FF) | ((uint32_t)(draw_y1 & 0x3FF) << 10); break;
                case 4: gpu_read_latch = (uint32_t)(draw_x2 & 0x3FF) | ((uint32_t)(draw_y2 & 0x3FF) << 10); break;
                case 5: gpu_read_latch = (uint32_t)(draw_off_x & 0x7FF) | ((uint32_t)(draw_off_y & 0x7FF) << 11); break;
                default: break;
            }
            break;
        default:
            break;
    }
}

uint32_t ps1_gpu_read_gpuread(void) {
    if (vram_read_active) {
        uint16_t p0 = vram[(vr_y + vr_cur_y) & 511U][(vr_x + vr_cur_x) & 1023U];
        vr_cur_x++;
        if (vr_cur_x >= vr_w) {
            vr_cur_x = 0;
            vr_cur_y++;
        }

        uint16_t p1 = 0;
        if (vr_cur_y < vr_h) {
            p1 = vram[(vr_y + vr_cur_y) & 511U][(vr_x + vr_cur_x) & 1023U];
            vr_cur_x++;
            if (vr_cur_x >= vr_w) {
                vr_cur_x = 0;
                vr_cur_y++;
            }
        }

        if (vr_cur_y >= vr_h) {
            vram_read_active = 0;
        }
        gpu_read_latch = (uint32_t)p0 | ((uint32_t)p1 << 16);
    }
    return gpu_read_latch;
}

uint32_t ps1_gpu_read_gpustat(void) {
    uint32_t st = draw_mode & 0x000007FFU;
    st |= (mask_bits & 1U) << 11;
    st |= ((mask_bits >> 1) & 1U) << 12;
    st |= 1U << 13;
    st |= (disp_mode & 0x3FU) << 17;
    st |= ((disp_mode >> 6) & 1U) << 16;
    st |= ((disp_mode >> 7) & 1U) << 14;
    st |= (uint32_t)(display_disabled ? 1U : 0U) << 23;
    st |= (irq_active ? 1U : 0U) << 24;
    st |= (dma_dir & 3U) << 29;

    // Ready flags (cmd word, VRAM->CPU, DMA block)
    st |= (1U << 26) | (1U << 27) | (1U << 28);
    if (dma_dir == 2U) st |= (1U << 25);
    else if (dma_dir == 3U) st |= (1U << 25);

    if (vblank_odd) st |= (1U << 31);
    return st;
}

void ps1_gpu_vblank(void) {
    vblank_odd ^= 1U;
    (void)disp_h_range;
    (void)disp_v_range;
}

uint32_t ps1_gpu_get_gp0_count(void) {
    return stat_gp0_count;
}

uint32_t ps1_gpu_get_gp1_count(void) {
    return stat_gp1_count;
}

int ps1_gpu_is_display_disabled(void) {
    return display_disabled;
}

void ps1_gpu_blit_to_gs512x256(uint16_t *dst_512x256, int *out_w, int *out_h) {
    int disp_w = 320;
    if (disp_mode & 0x40U) {
        disp_w = 368;
    } else {
        switch (disp_mode & 3U) {
            case 0: disp_w = 256; break;
            case 1: disp_w = 320; break;
            case 2: disp_w = 512; break;
            case 3: disp_w = 640; break;
        }
    }

    int disp_h = (disp_mode & 0x04U) ? 480 : 240;
    int is_24bit = (disp_mode & 0x10U) != 0;

    int w_out = (disp_w > 512) ? 512 : disp_w;
    int h_out = (disp_h > 256) ? 256 : disp_h;

    if (out_w) *out_w = w_out;
    if (out_h) *out_h = h_out;

    if (display_disabled) {
        for (int y = 0; y < h_out; y++) {
            uint16_t *row = dst_512x256 + (y * 512);
            for (int x = 0; x < w_out; x++) {
                row[x] = 0x8000U;
            }
        }
        return;
    }

    for (int y = 0; y < h_out; y++) {
        uint32_t sy = (disp_y + (uint32_t)((y * disp_h) / h_out)) & 511U;
        uint16_t *dst_row = dst_512x256 + (y * 512);
        const uint16_t *src_row = vram[sy];

        if (!is_24bit) {
            for (int x = 0; x < w_out; x++) {
                uint32_t sx = (disp_x + (uint32_t)((x * disp_w) / w_out)) & 1023U;
                dst_row[x] = (uint16_t)(src_row[sx] | 0x8000U);
            }
        } else {
            const uint8_t *src_bytes = (const uint8_t *)src_row;
            for (int x = 0; x < w_out; x++) {
                uint32_t sx = (uint32_t)((x * disp_w) / w_out);
                uint32_t byte_off = ((disp_x * 2U) + (sx * 3U)) & 2047U;
                uint8_t r = src_bytes[byte_off];
                uint8_t g = src_bytes[(byte_off + 1U) & 2047U];
                uint8_t b = src_bytes[(byte_off + 2U) & 2047U];
                dst_row[x] = (uint16_t)(rgb888_to_555(r, g, b) | 0x8000U);
            }
        }
    }
}
