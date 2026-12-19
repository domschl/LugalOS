/* drivers/latex_layout.c — Knuth Appendix G Pure Integer Box-and-Glue Layout Engine.
 *
 * Computes bounding boxes (w, h, d) and (x, y) coordinates for mathematical
 * formulas. Pure integer arithmetic with Zero Floating-Point in Kernel / M-Mode.
 */

#ifndef LUGALOS_HOST_TEST
#include "lugalos_config.h"
#endif

#include "drivers/latex_layout.h"
#include "drivers/font_math.h"
#include "drivers/font_serif.h"
#if defined(CONFIG_FONT_HIDPI) || (defined(CONFIG_FONT_CELL_H) && (CONFIG_FONT_CELL_H == 32)) || defined(CONFIG_BOARD_VISIONFIVE2) || defined(LUGALOS_HOST_TEST) || defined(LUGALOS_HOST_UI)
#include "drivers/font_noto_serif.h"
#define MATH_USE_HIDPI 1
#else
#define MATH_USE_HIDPI 0
#endif
#include "drivers/canvas1.h"
#ifndef LUGALOS_HOST_TEST
#include "drivers/ttf_cache.h"
#define MATH_USE_TTF 1
#else
#define MATH_USE_TTF 0
#endif

static bool math_char_is_italic(const math_box_t *b) {
    if (b->u.ch.font_family != MATH_FONT_ITALIC) return false;
    uint16_t cp = b->u.ch.codepoint;
    if ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z')) return true;
    /* Lowercase Greek letters are italic in standard LaTeX math mode. */
    return (cp >= 0x03B1u && cp <= 0x03C9u) || cp == 0x03D1u || cp == 0x03D6u || cp == 0x03F1u;
}

static bool math_char_is_bold(const math_box_t *b) {
    return b->u.ch.font_family == MATH_FONT_BOLD || b->u.ch.font_family == MATH_FONT_BBOLD;
}

#if MATH_USE_TTF
static int math_ttf_cell_h(uint8_t style, int base_scale) {
    int main_h = 16 * base_scale;
    if (style == STYLE_SCRIPT) return (main_h * 7 + 5) / 10;
    if (style == STYLE_SCRIPTSCRIPT) return (main_h * 5 + 5) / 10;
    return main_h;
}

static inline unsigned math_ttf_cov(const uint8_t *row, int col) {
    uint8_t pair = row[col >> 1];
    return (col & 1) ? (unsigned)(pair >> 4) : (unsigned)(pair & 0x0Fu);
}
#endif

static int16_t math_clamp_i16(int32_t v) {
    if (v > 16384) return 16384;
    if (v < -16384) return -16384;
    return (int16_t)v;
}

static int latex_layout_depth(math_box_t *b, int base_scale, int depth) {
    if (!b || depth > MATH_MAX_DEPTH + 8) return 0;
    if (base_scale <= 0) base_scale = 1;
    b->scale = (uint8_t)base_scale;

    switch (b->type) {
    case MATH_BOX_CHAR: {
        bool italic = math_char_is_italic(b);
        bool bold = math_char_is_bold(b);
        (void)italic;
        (void)bold;
#if MATH_USE_TTF
        if (ttf_cache_ensure_default()) {
            int cell_h = math_ttf_cell_h(b->style, base_scale);
            const uint8_t *aa = NULL;
            const ttf_glyph_metrics_t *m = ttf_cache_get_exact(cell_h, b->u.ch.codepoint, &aa);
            if (m) {
                int bl = ttf_cache_baseline_px(cell_h);
                b->w = (int16_t)m->advance;
                if (m->h > 0) {
                    int asc = bl - m->yoff;
                    int desc = (m->yoff + (int)m->h) - bl;
                    b->h = (int16_t)(asc > 0 ? asc : 0);
                    b->d = (int16_t)(desc > 0 ? desc : 0);
                } else {
                    b->h = (int16_t)(bl > 0 ? bl : (cell_h * 3) / 4);
                    b->d = 0;
                }
                if (bold) b->w = (int16_t)(b->w + 1);
                if (italic) {
                    int corr = (b->h + 4) / 5;
                    if (corr < 1) corr = 1;
                    b->w = (int16_t)(b->w + corr);
                }
                break;
            }
        }
#endif
        const math_glyph_t *g = font_math_lookup(b->u.ch.codepoint, (math_style_t)b->style);
        if (g) {
            if (base_scale > 1) {
                int scale = (b->style == STYLE_SCRIPT || b->style == STYLE_SCRIPTSCRIPT) ? 1 : base_scale;
                if (scale < 1) scale = 1;
                b->w = (int16_t)(g->advance * scale);
                b->h = (int16_t)(g->bearing_y * scale);
                b->d = (int16_t)((g->h - g->bearing_y) * scale);
            } else {
                if (b->style == STYLE_SCRIPT) {
                    b->w = (int16_t)((g->advance * 7 + 5) / 10);
                    if (b->w < 3) b->w = 3;
                    b->h = (int16_t)((g->bearing_y * 7 + 5) / 10);
                    b->d = (int16_t)(((g->h - g->bearing_y) * 7 + 5) / 10);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    b->w = (int16_t)((g->advance * 5 + 5) / 10);
                    if (b->w < 2) b->w = 2;
                    b->h = (int16_t)((g->bearing_y * 5 + 5) / 10);
                    b->d = (int16_t)(((g->h - g->bearing_y) * 5 + 5) / 10);
                } else {
                    b->w = (int16_t)g->advance;
                    b->h = (int16_t)g->bearing_y;
                    b->d = (int16_t)(g->h - g->bearing_y);
                }
            }
            if (b->d < 0) b->d = 0;
        } else {
            bool italic = (b->u.ch.font_family == 0 &&
                           ((b->u.ch.codepoint >= 'a' && b->u.ch.codepoint <= 'z') ||
                            (b->u.ch.codepoint >= 'A' && b->u.ch.codepoint <= 'Z')));
            /* Standard serif font metrics fallback */
#if MATH_USE_HIDPI
            if (base_scale > 1) {
                if (b->style == STYLE_SCRIPT) {
                    /* ~70% of main Noto serif size (22px at base_scale=2) */
                    uint8_t nw = font_noto_serif_char_width((char)b->u.ch.codepoint);
                    int dst_h = (32 * base_scale * 7 + 10) / 20;
                    b->w = (int16_t)((nw * dst_h + 16) / 32);
                    b->h = (int16_t)((24 * dst_h + 16) / 32);
                    b->d = (int16_t)((6 * dst_h + 16) / 32);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    /* ~50% of main Noto serif size (16px at base_scale=2) */
                    uint8_t sw = font_serif_char_width((char)b->u.ch.codepoint);
                    b->w = (int16_t)((sw * base_scale + 1) / 2);
                    b->h = (int16_t)((12 * base_scale + 1) / 2);
                    b->d = (int16_t)((4 * base_scale + 1) / 2);
                } else {
                    /* Main text in HiDPI uses 32px Noto serif font, scaled if base_scale > 2 */
                    uint8_t nw = font_noto_serif_char_width((char)b->u.ch.codepoint);
                    b->w = (int16_t)((nw * base_scale + 1) / 2);
                    b->h = (int16_t)((24 * base_scale + 1) / 2);
                    b->d = (int16_t)((6 * base_scale + 1) / 2);
                }
            } else
#endif
            {
                uint8_t sw = font_serif_char_width((char)b->u.ch.codepoint);
                if (b->style == STYLE_SCRIPT) {
                    b->w = (int16_t)((sw * 7 + 5) / 10);
                    if (b->w < 3) b->w = 3;
                    b->h = 8;
                    b->d = 2;
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    b->w = (int16_t)((sw * 5 + 5) / 10);
                    if (b->w < 2) b->w = 2;
                    b->h = 5;
                    b->d = 2;
                } else {
                    b->w = (int16_t)sw;
                    b->h = 12;
                    b->d = 4;
                }
            }
            if (italic) {
                /* Reserve horizontal overhang for the top-right italic slant */
                int corr = (b->h + 4) / 5;
                if (corr < 1) corr = 1;
                b->w = (int16_t)(b->w + corr);
            }
        }
        break;
    }

    case MATH_BOX_HLIST: {
        int16_t cur_x = 0;
        int16_t max_h = 0;
        int16_t max_d = 0;

        math_box_t *child = b->u.list.head;
        while (child) {
            latex_layout_depth(child, base_scale, depth + 1);
            child->x = cur_x;
            child->y = 0;
            cur_x = (int16_t)(cur_x + child->w);
            if (child->h > max_h) max_h = child->h;
            if (child->d > max_d) max_d = child->d;
            child = child->next;
        }
        b->w = cur_x;
        b->h = max_h;
        b->d = max_d;
        break;
    }

    case MATH_BOX_FRAC: {
        math_box_t *num = b->u.frac.num;
        math_box_t *den = b->u.frac.den;
        latex_layout_depth(num, base_scale, depth + 1);
        latex_layout_depth(den, base_scale, depth + 1);

        int16_t pad = (int16_t)(2 * base_scale);
        int16_t content_w = (num && den) ? ((num->w > den->w) ? num->w : den->w) :
                            (num ? num->w : (den ? den->w : 8));
        b->w = (int16_t)(content_w + pad * 2);

        int16_t axis = (int16_t)(font_math_axis_height((math_style_t)b->style) * base_scale);
        int16_t clearance = (int16_t)(2 * base_scale);

        if (num) {
            num->x = (int16_t)((b->w - num->w) / 2);
            num->y = (int16_t)(axis + clearance + num->d);
        }
        if (den) {
            den->x = (int16_t)((b->w - den->w) / 2);
            den->y = (int16_t)(axis - clearance - den->h);
        }

        b->h = (num) ? (int16_t)(num->y + num->h - axis + 6 * base_scale) : (int16_t)(10 * base_scale);
        b->d = (den) ? (int16_t)(axis - den->y + den->d) : (int16_t)(6 * base_scale);
        break;
    }

    case MATH_BOX_RADICAL: {
        math_box_t *body = b->u.radical.body;
        latex_layout_depth(body, base_scale, depth + 1);

        int16_t surd_w = (int16_t)(9 * base_scale);
        int16_t pad = (int16_t)(2 * base_scale);
        b->w = (int16_t)(surd_w + (body ? body->w : 8) + pad);

        if (body) {
            body->x = (int16_t)(surd_w + pad);
            body->y = 0;
            b->h = (int16_t)(body->h + 3 * base_scale);
            b->d = body->d;
        } else {
            b->h = (int16_t)(14 * base_scale);
            b->d = (int16_t)(3 * base_scale);
        }
        break;
    }

    case MATH_BOX_SCRIPT: {
        math_box_t *nuc = b->u.script.nucleus;
        math_box_t *sup = b->u.script.sup;
        math_box_t *sub = b->u.script.sub;

        latex_layout_depth(nuc, base_scale, depth + 1);
        if (nuc) {
            nuc->x = 0;
            nuc->y = 0;
            b->h = nuc->h;
            b->d = nuc->d;
        }

        int16_t sup_w = 0;
        int16_t sub_w = 0;

        if (sup) {
            latex_layout_depth(sup, base_scale, depth + 1);
            sup->x = nuc ? nuc->w : 0;
            int16_t shift = (int16_t)(nuc ? ((nuc->h * 45) / 100) : (4 * base_scale));
            if (shift < 3 * base_scale) shift = (int16_t)(3 * base_scale);
            sup->y = shift;
            sup_w = sup->w;
            if (sup->y + sup->h > b->h) b->h = (int16_t)(sup->y + sup->h);
        }
        if (sub) {
            latex_layout_depth(sub, base_scale, depth + 1);
            sub->x = nuc ? nuc->w : 0;
            int16_t shift = (int16_t)(nuc ? ((nuc->d * 50) / 100 + 2 * base_scale) : (2 * base_scale));
            sub->y = (int16_t)(-shift);
            sub_w = sub->w;
            if (-sub->y + sub->d > b->d) b->d = (int16_t)(-sub->y + sub->d);
        }

        int16_t script_w = (sup_w > sub_w) ? sup_w : sub_w;
        b->w = (int16_t)((nuc ? nuc->w : 0) + script_w);
        break;
    }

    case MATH_BOX_BIGOP: {
        uint16_t op_cp = (b->u.bigop.op == BIGOP_SUM) ? 0x2211 :
                         (b->u.bigop.op == BIGOP_PROD) ? 0x220F : 0x222B;
        const math_glyph_t *g = font_math_lookup(op_cp, (math_style_t)b->style);
        int16_t op_w = (int16_t)((g ? g->advance : 14) * base_scale);
        int16_t op_h = (int16_t)((g ? g->bearing_y : 14) * base_scale);
        int16_t op_d = (int16_t)((g && g->h > g->bearing_y ? (g->h - g->bearing_y) : 2) * base_scale);

        math_box_t *sup = b->u.bigop.sup;
        math_box_t *sub = b->u.bigop.sub;

        if (b->style == STYLE_DISPLAY && b->u.bigop.op != BIGOP_INT) {
            latex_layout_depth(sup, base_scale, depth + 1);
            latex_layout_depth(sub, base_scale, depth + 1);

            int16_t max_w = op_w;
            if (sup && sup->w > max_w) max_w = sup->w;
            if (sub && sub->w > max_w) max_w = sub->w;

            b->w = max_w;
            if (sup) {
                sup->x = (int16_t)((max_w - sup->w) / 2);
                sup->y = (int16_t)(op_h + 2 * base_scale + sup->d);
            }
            if (sub) {
                sub->x = (int16_t)((max_w - sub->w) / 2);
                sub->y = (int16_t)(-op_d - 2 * base_scale - sub->h);
            }
            b->h = (sup) ? (int16_t)(sup->y + sup->h) : op_h;
            b->d = (sub) ? (int16_t)(-sub->y + sub->d) : op_d;
        } else {
            /* Integrals and text-style bigops: limits to the right of the operator */
            latex_layout_depth(sup, base_scale, depth + 1);
            latex_layout_depth(sub, base_scale, depth + 1);
            if (sup) {
                sup->x = (int16_t)(op_w + base_scale);
                sup->y = (int16_t)((op_h * 55) / 100);
            }
            if (sub) {
                sub->x = (int16_t)(op_w);
                sub->y = (int16_t)(-op_d - 2 * base_scale);
            }
            int16_t script_w = 0;
            if (sup && sup->x + sup->w > op_w + script_w) script_w = (int16_t)(sup->x + sup->w - op_w);
            if (sub && sub->x + sub->w > op_w + script_w) script_w = (int16_t)(sub->x + sub->w - op_w);
            b->w = (int16_t)(op_w + script_w);
            b->h = (sup && sup->y + sup->h > op_h) ? (int16_t)(sup->y + sup->h) : op_h;
            b->d = (sub && -sub->y + sub->d > op_d) ? (int16_t)(-sub->y + sub->d) : op_d;
        }
        break;
    }

    case MATH_BOX_DELIM: {
        b->w = (int16_t)(6 * base_scale);
        b->h = (b->u.delim.target_h > 0) ? b->u.delim.target_h : (int16_t)(14 * base_scale);
        b->d = (b->u.delim.target_d > 0) ? b->u.delim.target_d : (int16_t)(3 * base_scale);
        break;
    }

    case MATH_BOX_SPACE: {
        b->w = (int16_t)(b->u.space.width * base_scale);
        b->h = 0;
        b->d = 0;
        break;
    }

    case MATH_BOX_MATRIX: {
        uint8_t rows = b->u.matrix.rows > MATH_MATRIX_MAX_ROWS ? MATH_MATRIX_MAX_ROWS : b->u.matrix.rows;
        uint8_t cols = b->u.matrix.cols > MATH_MATRIX_MAX_COLS ? MATH_MATRIX_MAX_COLS : b->u.matrix.cols;
        int32_t total_w = 0;
        int32_t total_h = 0;
        int16_t gap = (int16_t)(8 * base_scale);
        int16_t row_gap = (int16_t)(4 * base_scale);
        int16_t lpad = (b->u.matrix.left_delim != DELIM_NONE) ? (int16_t)(8 * base_scale) : (int16_t)(2 * base_scale);
        int16_t rpad = (b->u.matrix.right_delim != DELIM_NONE) ? (int16_t)(8 * base_scale) : (int16_t)(2 * base_scale);

        for (uint8_t r = 0; r < rows; r++) {
            b->u.matrix.row_h[r] = (int16_t)(12 * base_scale);
            b->u.matrix.row_d[r] = (int16_t)(4 * base_scale);
        }

        for (uint8_t c = 0; c < cols; c++) {
            b->u.matrix.col_w[c] = (int16_t)(8 * base_scale);
            for (uint8_t r = 0; r < rows; r++) {
                math_box_t *cell = b->u.matrix.cells ? b->u.matrix.cells[r * MATH_MATRIX_MAX_COLS + c] : NULL;
                if (cell) {
                    latex_layout_depth(cell, base_scale, depth + 1);
                    if (cell->w > b->u.matrix.col_w[c]) b->u.matrix.col_w[c] = cell->w;
                    if (cell->h > b->u.matrix.row_h[r]) b->u.matrix.row_h[r] = cell->h;
                    if (cell->d > b->u.matrix.row_d[r]) b->u.matrix.row_d[r] = cell->d;
                }
            }
            total_w += b->u.matrix.col_w[c];
            if (c > 0) total_w += gap;
        }

        for (uint8_t r = 0; r < rows; r++) {
            total_h += b->u.matrix.row_h[r] + b->u.matrix.row_d[r] + row_gap;
        }

        b->w = math_clamp_i16(total_w + lpad + rpad);
        b->h = math_clamp_i16(total_h / 2 + 2 * base_scale);
        b->d = math_clamp_i16(total_h / 2 - 2 * base_scale);
        if (b->d < 0) b->d = 0;
        break;
    }

    default:
        b->w = (int16_t)(8 * base_scale);
        b->h = (int16_t)(12 * base_scale);
        b->d = (int16_t)(2 * base_scale);
        break;
    }

    b->w = math_clamp_i16(b->w);
    b->h = math_clamp_i16(b->h);
    b->d = math_clamp_i16(b->d);
    return (int)b->w;
}

int latex_layout(math_box_t *b, int base_scale) {
    return latex_layout_depth(b, base_scale, 0);
}

/* --- Canvas 1-bpp Bilevel Renderer --- */

static inline void canvas1_put_pixel(const canvas1_t *c, int x, int y) {
    canvas1_hline(c, x, x, y, CANVAS1_BLACK);
}

static void draw_line_canvas1(const canvas1_t *c, int x0, int y0, int x1, int y1, int width) {
    if (width <= 1) {
        canvas1_line(c, x0, y0, x1, y1, CANVAS1_BLACK);
    } else {
        for (int wy = 0; wy < width; wy++) {
            for (int wx = 0; wx < width; wx++) {
                canvas1_line(c, x0 + wx, y0 + wy, x1 + wx, y1 + wy, CANVAS1_BLACK);
            }
        }
    }
}

static uint32_t math_isqrt32(uint32_t n) {
    if (n == 0) return 0;
    uint32_t x = n;
    uint32_t y = (x + 1u) >> 1;
    while (y < x) {
        x = y;
        y = (x + n / x) >> 1;
    }
    return x;
}

static void draw_line_gray8(uint8_t *fb, uint32_t stride, int clip_w, int clip_h,
                            int x0, int y0, int x1, int y1, uint8_t fg, int width) {
    if (width < 1) width = 1;
    int32_t dx = x1 - x0;
    int32_t dy = y1 - y0;
    uint32_t len2 = (uint32_t)(dx * dx + dy * dy);
    if (len2 == 0) {
        if (x0 >= 0 && x0 < clip_w && y0 >= 0 && y0 < clip_h) {
            fb[(uint32_t)y0 * stride + x0] = fg;
        }
        return;
    }
    int32_t len = (int32_t)math_isqrt32(len2);
    if (len < 1) len = 1;
    /* Half-width in Q4 (1/16 px); pad bounding box by ceil(width/2) + 1 */
    int32_t half_q4 = width * 8;
    int32_t pad = (width + 1) / 2 + 1;
    int min_x = (x0 < x1 ? x0 : x1) - pad;
    int max_x = (x0 > x1 ? x0 : x1) + pad;
    int min_y = (y0 < y1 ? y0 : y1) - pad;
    int max_y = (y0 > y1 ? y0 : y1) + pad;
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x >= clip_w) max_x = clip_w - 1;
    if (max_y >= clip_h) max_y = clip_h - 1;

    for (int py = min_y; py <= max_y; py++) {
        uint8_t *dst = fb + (uint32_t)py * stride;
        int32_t ry = py - y0;
        for (int px = min_x; px <= max_x; px++) {
            int32_t rx = px - x0;
            int32_t dot = rx * dx + ry * dy;
            int32_t dist_q4;
            if (dot <= 0) {
                uint64_t d2 = ((uint64_t)(int64_t)rx * (uint64_t)(int64_t)rx +
                               (uint64_t)(int64_t)ry * (uint64_t)(int64_t)ry) * 256ull;
                dist_q4 = (int32_t)math_isqrt32(d2 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)d2);
            } else if ((uint32_t)dot >= len2) {
                int64_t ex = (int64_t)px - x1;
                int64_t ey = (int64_t)py - y1;
                uint64_t d2 = ((uint64_t)(ex * ex) + (uint64_t)(ey * ey)) * 256ull;
                dist_q4 = (int32_t)math_isqrt32(d2 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)d2);
            } else {
                int32_t cross = rx * dy - ry * dx;
                if (cross < 0) cross = -cross;
                dist_q4 = (cross * 16 + len / 2) / len;
            }
            int32_t cov = half_q4 + 8 - dist_q4;
            if (cov <= 0) continue;
            if (cov >= 16) {
                dst[px] = fg;
            } else {
                uint32_t bg = dst[px];
                dst[px] = (uint8_t)((fg * (uint32_t)cov + bg * (16u - (uint32_t)cov) + 8u) >> 4);
            }
        }
    }
}

static void draw_line_rgb565(uint16_t *fb, uint32_t stride_pixels, int clip_w, int clip_h,
                             int x0, int y0, int x1, int y1, uint16_t fg, int width) {
    int dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    int dy = (y1 >= y0) ? (y1 - y0) : (y0 - y1);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;

    while (1) {
        for (int wy = 0; wy < width; wy++) {
            for (int wx = 0; wx < width; wx++) {
                int px = x0 + wx;
                int py = y0 + wy;
                if (px >= 0 && px < clip_w && py >= 0 && py < clip_h) {
                    fb[(uint32_t)py * stride_pixels + px] = fg;
                }
            }
        }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -dy) {
            err -= dy;
            x0 += sx;
        }
        if (e2 < dx) {
            err += dx;
            y0 += sy;
        }
    }
}

static void render_serif_scaled_canvas1(const canvas1_t *c, int abs_x, int abs_y, char ch,
                                        int dst_w, int dst_h, int base_offset, bool italic) {
    if (dst_w <= 0 || dst_h <= 0) return;
    uint8_t src_w = font_serif_char_width(ch);
    const uint16_t *g = font_serif_get_glyph(ch);
    int top_y = abs_y - base_offset;

    for (int dy = 0; dy < dst_h; dy++) {
        int py = top_y + dy;
        if (py < 0 || py >= (int)c->h) continue;
        int slant = italic ? ((dst_h - 1 - dy) / 4) : 0;

        int sy0 = (dy * 16) / dst_h;
        int sy1 = ((dy + 1) * 16 + dst_h - 1) / dst_h;
        if (sy1 > 16) sy1 = 16;
        if (sy1 <= sy0) sy1 = sy0 + 1;

        for (int dx = 0; dx < dst_w; dx++) {
            int px = abs_x + dx + slant;
            if (px < 0 || px >= (int)c->w) continue;

            int sx0 = (dx * (int)src_w) / dst_w;
            int sx1 = ((dx + 1) * (int)src_w + dst_w - 1) / dst_w;
            if (sx1 > (int)src_w) sx1 = (int)src_w;
            if (sx1 <= sx0) sx1 = sx0 + 1;

            bool lit = false;
            for (int sy = sy0; sy < sy1 && !lit; sy++) {
                uint16_t bits = g[sy];
                for (int sc = sx0; sc < sx1; sc++) {
                    if ((bits >> sc) & 1) {
                        lit = true;
                        break;
                    }
                }
            }
            if (lit) {
                canvas1_put_pixel(c, px, py);
            }
        }
    }
}

#if MATH_USE_HIDPI
static void render_noto_serif_scaled_gray8(uint8_t *fb, uint32_t stride, int clip_w, int clip_h,
                                           int abs_x, int abs_y, char ch, uint8_t fg,
                                           int dst_w, int dst_h, int ascent, bool italic) {
    int src_w = (int)font_noto_serif_char_width(ch);
    int top_y = abs_y - ascent;
    const uint8_t *g = font_noto_serif_get_aa_glyph(ch);
    if (src_w <= 0 || dst_w <= 0 || dst_h <= 0) return;

    for (int dy = 0; dy < dst_h; dy++) {
        int py = top_y + dy;
        if (py < 0 || py >= clip_h) continue;
        uint8_t *dst = fb + (uint32_t)py * stride;
        int slant = italic ? ((dst_h - 1 - dy) / 5) : 0;
        uint32_t sy_q8 = (uint32_t)(dy * 32 * 256) / (uint32_t)dst_h;
        int sy0 = (int)(sy_q8 >> 8);
        int sy1 = (sy0 + 1 < 32) ? sy0 + 1 : sy0;
        uint32_t fy = sy_q8 & 0xFFu;
        for (int dx = 0; dx < dst_w; dx++) {
            int px = abs_x + dx + slant;
            if (px < 0 || px >= clip_w) continue;
            uint32_t sx_q8 = (uint32_t)(dx * src_w * 256) / (uint32_t)dst_w;
            int sx0 = (int)(sx_q8 >> 8);
            int sx1 = (sx0 + 1 < src_w) ? sx0 + 1 : sx0;
            uint32_t fx = sx_q8 & 0xFFu;
            uint8_t p00 = g[(sy0 * 16) + (sx0 >> 1)];
            uint8_t p10 = g[(sy0 * 16) + (sx1 >> 1)];
            uint8_t p01 = g[(sy1 * 16) + (sx0 >> 1)];
            uint8_t p11 = g[(sy1 * 16) + (sx1 >> 1)];
            uint32_t a00 = (sx0 & 1) ? (p00 >> 4) : (p00 & 0x0Fu);
            uint32_t a10 = (sx1 & 1) ? (p10 >> 4) : (p10 & 0x0Fu);
            uint32_t a01 = (sx0 & 1) ? (p01 >> 4) : (p01 & 0x0Fu);
            uint32_t a11 = (sx1 & 1) ? (p11 >> 4) : (p11 & 0x0Fu);
            uint32_t a_top = a00 * (256u - fx) + a10 * fx;
            uint32_t a_bot = a01 * (256u - fx) + a11 * fx;
            uint32_t cov = (a_top * (256u - fy) + a_bot * fy + 15u * 128u) / (15u * 256u);
            if (cov >= 255u) {
                dst[px] = fg;
            } else if (cov > 0u) {
                uint32_t bg = dst[px];
                dst[px] = (uint8_t)((fg * cov + bg * (255u - cov) + 127u) / 255u);
            }
        }
    }
}
#endif

static void render_serif_scaled_gray8(uint8_t *fb, uint32_t stride, int clip_w, int clip_h,
                                      int abs_x, int abs_y, char ch, uint8_t fg, uint8_t bg,
                                      int dst_w, int dst_h, int base_offset, bool italic) {
    if (dst_w <= 0 || dst_h <= 0) return;
    uint8_t src_w = font_serif_char_width(ch);
    const uint8_t *g_aa = font_serif_get_aa_glyph(ch);
    int delta = (int)fg - (int)bg;
    int top_y = abs_y - base_offset;

    for (int dy = 0; dy < dst_h; dy++) {
        int py = top_y + dy;
        if (py < 0 || py >= clip_h) continue;
        int slant = italic ? ((dst_h - 1 - dy) / 4) : 0;

        int sy0 = (dy * 16) / dst_h;
        int sy1 = ((dy + 1) * 16 + dst_h - 1) / dst_h;
        if (sy1 > 16) sy1 = 16;
        if (sy1 <= sy0) sy1 = sy0 + 1;

        for (int dx = 0; dx < dst_w; dx++) {
            int px = abs_x + dx + slant;
            if (px < 0 || px >= clip_w) continue;

            int sx0 = (dx * (int)src_w) / dst_w;
            int sx1 = ((dx + 1) * (int)src_w + dst_w - 1) / dst_w;
            if (sx1 > (int)src_w) sx1 = (int)src_w;
            if (sx1 <= sx0) sx1 = sx0 + 1;

            uint32_t sum_a = 0;
            uint32_t cnt = 0;
            for (int sy = sy0; sy < sy1; sy++) {
                const uint8_t *src_row = g_aa + sy * 8;
                for (int sc = sx0; sc < sx1 && sc < 16; sc++) {
                    uint8_t a = (sc & 1) ? (src_row[sc >> 1] >> 4) : (src_row[sc >> 1] & 0x0f);
                    sum_a += a;
                    cnt++;
                }
            }
            uint8_t max_a = cnt ? (uint8_t)((sum_a + cnt / 2u) / cnt) : 0;

            if (max_a == 15) {
                fb[(uint32_t)py * stride + px] = fg;
            } else if (max_a > 0) {
                fb[(uint32_t)py * stride + px] = (uint8_t)(bg + ((delta * (int)max_a + 8) >> 4));
            }
        }
    }
}

static void render_serif_scaled_rgb565(uint16_t *fb, uint32_t stride_pixels, int clip_w, int clip_h,
                                       int abs_x, int abs_y, char ch, uint16_t fg, uint16_t bg,
                                       int dst_w, int dst_h, int base_offset, bool italic) {
    if (dst_w <= 0 || dst_h <= 0) return;
    uint8_t src_w = font_serif_char_width(ch);
    const uint8_t *g_aa = font_serif_get_aa_glyph(ch);
    int top_y = abs_y - base_offset;

    int fg_r = (fg >> 11) & 0x1f;
    int fg_g = (fg >> 5) & 0x3f;
    int fg_b = fg & 0x1f;

    int bg_r = (bg >> 11) & 0x1f;
    int bg_g = (bg >> 5) & 0x3f;
    int bg_b = bg & 0x1f;

    int dr = fg_r - bg_r;
    int dg = fg_g - bg_g;
    int db = fg_b - bg_b;

    for (int dy = 0; dy < dst_h; dy++) {
        int py = top_y + dy;
        if (py < 0 || py >= clip_h) continue;
        int slant = italic ? ((dst_h - 1 - dy) / 4) : 0;

        int sy0 = (dy * 16) / dst_h;
        int sy1 = ((dy + 1) * 16 + dst_h - 1) / dst_h;
        if (sy1 > 16) sy1 = 16;
        if (sy1 <= sy0) sy1 = sy0 + 1;

        for (int dx = 0; dx < dst_w; dx++) {
            int px = abs_x + dx + slant;
            if (px < 0 || px >= clip_w) continue;

            int sx0 = (dx * (int)src_w) / dst_w;
            int sx1 = ((dx + 1) * (int)src_w + dst_w - 1) / dst_w;
            if (sx1 > (int)src_w) sx1 = (int)src_w;
            if (sx1 <= sx0) sx1 = sx0 + 1;

            uint32_t sum_a = 0;
            uint32_t cnt = 0;
            for (int sy = sy0; sy < sy1; sy++) {
                const uint8_t *src_row = g_aa + sy * 8;
                for (int sc = sx0; sc < sx1 && sc < 16; sc++) {
                    uint8_t a = (sc & 1) ? (src_row[sc >> 1] >> 4) : (src_row[sc >> 1] & 0x0f);
                    sum_a += a;
                    cnt++;
                }
            }
            uint8_t max_a = cnt ? (uint8_t)((sum_a + cnt / 2u) / cnt) : 0;

            if (max_a == 15) {
                fb[(uint32_t)py * stride_pixels + px] = fg;
            } else if (max_a > 0) {
                int r_val = bg_r + ((dr * (int)max_a + 8) >> 4);
                int g_val = bg_g + ((dg * (int)max_a + 8) >> 4);
                int b_val = bg_b + ((db * (int)max_a + 8) >> 4);
                fb[(uint32_t)py * stride_pixels + px] = (uint16_t)((r_val << 11) | (g_val << 5) | b_val);
            }
        }
    }
}

static void render_glyph_scaled_1bpp(const canvas1_t *c, int abs_x, int abs_y,
                                     const uint16_t *rows, int src_w, int src_h,
                                     int dst_w, int dst_h, int bearing_y_scaled) {
    if (dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return;
    int top_y = abs_y - bearing_y_scaled;
    for (int dy = 0; dy < dst_h; dy++) {
        int py = top_y + dy;
        if (py < 0 || py >= (int)c->h) continue;

        int sy0 = (dy * src_h) / dst_h;
        int sy1 = ((dy + 1) * src_h + dst_h - 1) / dst_h;
        if (sy1 > src_h) sy1 = src_h;
        if (sy1 <= sy0) sy1 = sy0 + 1;

        for (int dx = 0; dx < dst_w; dx++) {
            int px = abs_x + dx;
            if (px < 0 || px >= (int)c->w) continue;

            int sx0 = (dx * src_w) / dst_w;
            int sx1 = ((dx + 1) * src_w + dst_w - 1) / dst_w;
            if (sx1 > src_w) sx1 = src_w;
            if (sx1 <= sx0) sx1 = sx0 + 1;

            bool lit = false;
            for (int sy = sy0; sy < sy1 && !lit; sy++) {
                uint16_t bits = rows[sy];
                for (int sc = sx0; sc < sx1; sc++) {
                    if (bits & (0x8000 >> sc)) {
                        lit = true;
                        break;
                    }
                }
            }
            if (lit) {
                canvas1_put_pixel(c, px, py);
            }
        }
    }
}

static void render_1bpp_bilinear_gray8(uint8_t *fb, uint32_t stride, int clip_w, int clip_h,
                                       int abs_x, int gy, const uint16_t *rows,
                                       int src_w, int src_h, int scale, uint8_t fg) {
    int dst_w = src_w * scale;
    int dst_h = src_h * scale;
    if (dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return;
    for (int dy = 0; dy < dst_h; dy++) {
        int py = gy + dy;
        if (py < 0 || py >= clip_h) continue;
        uint8_t *dst = fb + (uint32_t)py * stride;
        /* Center-aligned fixed-point Q8 source coordinate */
        int sy_q8 = ((dy * 2 + 1) * src_h * 128) / dst_h - 128;
        if (sy_q8 < 0) sy_q8 = 0;
        int sy0 = sy_q8 >> 8;
        int sy1 = (sy0 + 1 < src_h) ? sy0 + 1 : sy0;
        uint32_t fy = (uint32_t)(sy_q8 & 0xFF);
        uint16_t r0 = rows[sy0];
        uint16_t r1 = rows[sy1];
        for (int dx = 0; dx < dst_w; dx++) {
            int px = abs_x + dx;
            if (px < 0 || px >= clip_w) continue;
            int sx_q8 = ((dx * 2 + 1) * src_w * 128) / dst_w - 128;
            if (sx_q8 < 0) sx_q8 = 0;
            int sx0 = sx_q8 >> 8;
            int sx1 = (sx0 + 1 < src_w) ? sx0 + 1 : sx0;
            uint32_t fx = (uint32_t)(sx_q8 & 0xFF);
            uint32_t p00 = (r0 & (0x8000u >> sx0)) ? 255u : 0u;
            uint32_t p10 = (r0 & (0x8000u >> sx1)) ? 255u : 0u;
            uint32_t p01 = (r1 & (0x8000u >> sx0)) ? 255u : 0u;
            uint32_t p11 = (r1 & (0x8000u >> sx1)) ? 255u : 0u;
            uint32_t top = p00 * (256u - fx) + p10 * fx;
            uint32_t bot = p01 * (256u - fx) + p11 * fx;
            uint32_t cov = (top * (256u - fy) + bot * fy + 32768u) >> 16;
            if (cov >= 255u) {
                dst[px] = fg;
            } else if (cov > 0u) {
                uint32_t bg = dst[px];
                dst[px] = (uint8_t)((fg * cov + bg * (255u - cov) + 127u) / 255u);
            }
        }
    }
}

static void render_glyph_scaled_gray8(uint8_t *fb, uint32_t stride, int clip_w, int clip_h,
                                      int abs_x, int abs_y, const uint16_t *rows,
                                      int src_w, int src_h, int dst_w, int dst_h,
                                      int bearing_y_scaled, uint8_t fg) {
    if (dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return;
    int top_y = abs_y - bearing_y_scaled;
    for (int dy = 0; dy < dst_h; dy++) {
        int py = top_y + dy;
        if (py < 0 || py >= clip_h) continue;

        int sy0 = (dy * src_h) / dst_h;
        int sy1 = ((dy + 1) * src_h + dst_h - 1) / dst_h;
        if (sy1 > src_h) sy1 = src_h;
        if (sy1 <= sy0) sy1 = sy0 + 1;

        for (int dx = 0; dx < dst_w; dx++) {
            int px = abs_x + dx;
            if (px < 0 || px >= clip_w) continue;

            int sx0 = (dx * src_w) / dst_w;
            int sx1 = ((dx + 1) * src_w + dst_w - 1) / dst_w;
            if (sx1 > src_w) sx1 = src_w;
            if (sx1 <= sx0) sx1 = sx0 + 1;

            bool lit = false;
            for (int sy = sy0; sy < sy1 && !lit; sy++) {
                uint16_t bits = rows[sy];
                for (int sc = sx0; sc < sx1; sc++) {
                    if (bits & (0x8000 >> sc)) {
                        lit = true;
                        break;
                    }
                }
            }
            if (lit) {
                fb[(uint32_t)py * stride + px] = fg;
            }
        }
    }
}

static void render_glyph_scaled_rgb565(uint16_t *fb, uint32_t stride_pixels, int clip_w, int clip_h,
                                       int abs_x, int abs_y, const uint16_t *rows,
                                       int src_w, int src_h, int dst_w, int dst_h,
                                       int bearing_y_scaled, uint16_t fg) {
    if (dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return;
    int top_y = abs_y - bearing_y_scaled;
    for (int dy = 0; dy < dst_h; dy++) {
        int py = top_y + dy;
        if (py < 0 || py >= clip_h) continue;

        int sy0 = (dy * src_h) / dst_h;
        int sy1 = ((dy + 1) * src_h + dst_h - 1) / dst_h;
        if (sy1 > src_h) sy1 = src_h;
        if (sy1 <= sy0) sy1 = sy0 + 1;

        for (int dx = 0; dx < dst_w; dx++) {
            int px = abs_x + dx;
            if (px < 0 || px >= clip_w) continue;

            int sx0 = (dx * src_w) / dst_w;
            int sx1 = ((dx + 1) * src_w + dst_w - 1) / dst_w;
            if (sx1 > src_w) sx1 = src_w;
            if (sx1 <= sx0) sx1 = sx0 + 1;

            bool lit = false;
            for (int sy = sy0; sy < sy1 && !lit; sy++) {
                uint16_t bits = rows[sy];
                for (int sc = sx0; sc < sx1; sc++) {
                    if (bits & (0x8000 >> sc)) {
                        lit = true;
                        break;
                    }
                }
            }
            if (lit) {
                fb[(uint32_t)py * stride_pixels + px] = fg;
            }
        }
    }
}

static void render_glyph_1bpp(const canvas1_t *c, int px, int py,
                              const uint16_t *rows, int w, int h, int scale) {
    if (!c || !rows) return;
    for (int r = 0; r < h; r++) {
        uint16_t bits = rows[r];
        for (int col = 0; col < w; col++) {
            if (bits & (0x8000 >> col)) {
                for (int dy = 0; dy < scale; dy++) {
                    for (int dx = 0; dx < scale; dx++) {
                        canvas1_put_pixel(c, px + col * scale + dx, py + r * scale + dy);
                    }
                }
            }
        }
    }
}

static void latex_render_canvas1_depth(const math_box_t *b, int origin_x, int baseline_y,
                                       const canvas1_t *c, uint8_t fg, int depth) {
    (void)fg;
    if (!b || !c || depth > MATH_MAX_DEPTH + 8) return;

    int abs_x = origin_x + b->x;
    int abs_y = baseline_y - b->y;

    switch (b->type) {
    case MATH_BOX_CHAR: {
        int scale = (b->scale > 0) ? b->scale : 1;
        bool italic = math_char_is_italic(b);
        bool bold = math_char_is_bold(b);
        (void)bold;
#if MATH_USE_TTF
        if (ttf_cache_ensure_default()) {
            int cell_h = math_ttf_cell_h(b->style, scale);
            const uint8_t *aa = NULL;
            const ttf_glyph_metrics_t *m = ttf_cache_get_exact(cell_h, b->u.ch.codepoint, &aa);
            if (m) {
                if (aa && m->w > 0 && m->h > 0) {
                    int bl = ttf_cache_baseline_px(cell_h);
                    int gx0 = abs_x + m->xoff;
                    int gy0 = abs_y - bl + m->yoff;
                    for (int r = 0; r < (int)m->h; r++) {
                        int py = gy0 + r;
                        const uint8_t *row = aa + (uint32_t)r * m->stride;
                        int cell_r = m->yoff + r;
                        int slant = italic ? (cell_h - 1 - cell_r) / 5 : 0;
                        for (int col = 0; col < (int)m->w; col++) {
                            unsigned a = math_ttf_cov(row, col);
                            if (bold && col + 1 < (int)m->w) {
                                unsigned bcov = math_ttf_cov(row, col + 1);
                                if (bcov > a) a = bcov;
                            }
                            if (a >= 6u) canvas1_put_pixel(c, gx0 + col + slant, py);
                        }
                    }
                }
                return;
            }
        }
#endif
        const math_glyph_t *g = font_math_lookup(b->u.ch.codepoint, (math_style_t)b->style);
        if (g && g->rows) {
            if (scale > 1) {
                int glyph_scale = (b->style == STYLE_SCRIPT || b->style == STYLE_SCRIPTSCRIPT) ? 1 : scale;
                int gy = abs_y - g->bearing_y * glyph_scale;
                render_glyph_1bpp(c, abs_x, gy, g->rows, g->w, g->h, glyph_scale);
            } else {
                if (b->style == STYLE_SCRIPT) {
                    render_glyph_scaled_1bpp(c, abs_x, abs_y, g->rows, g->w, g->h,
                                             b->w, (g->h * 7 + 5) / 10, (g->bearing_y * 7 + 5) / 10);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    render_glyph_scaled_1bpp(c, abs_x, abs_y, g->rows, g->w, g->h,
                                             b->w, (g->h * 5 + 5) / 10, (g->bearing_y * 5 + 5) / 10);
                } else {
                    int gy = abs_y - g->bearing_y;
                    render_glyph_1bpp(c, abs_x, gy, g->rows, g->w, g->h, 1);
                }
            }
        } else {
#if MATH_USE_HIDPI
            if (scale > 1) {
                if (b->style == STYLE_SCRIPT) {
                    canvas1_serif_glyph(c, abs_x, abs_y - 12, (char)b->u.ch.codepoint, false, italic);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    render_serif_scaled_canvas1(c, abs_x, abs_y, (char)b->u.ch.codepoint,
                                                b->w, 10, 8, italic);
                } else {
                    canvas1_noto_serif_glyph(c, abs_x, abs_y - 24, (char)b->u.ch.codepoint, false, italic);
                }
            } else
#endif
            {
                if (b->style == STYLE_SCRIPT) {
                    render_serif_scaled_canvas1(c, abs_x, abs_y, (char)b->u.ch.codepoint,
                                                b->w, 10, 8, italic);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    render_serif_scaled_canvas1(c, abs_x, abs_y, (char)b->u.ch.codepoint,
                                                b->w, 7, 5, italic);
                } else {
                    canvas1_serif_glyph(c, abs_x, abs_y - 12, (char)b->u.ch.codepoint, false, italic);
                }
            }
        }
        break;
    }

    case MATH_BOX_HLIST: {
        const math_box_t *child = b->u.list.head;
        while (child) {
            latex_render_canvas1_depth(child, abs_x, abs_y, c, fg, depth + 1);
            child = child->next;
        }
        break;
    }

    case MATH_BOX_FRAC: {
        if (b->u.frac.num) latex_render_canvas1_depth(b->u.frac.num, abs_x, abs_y, c, fg, depth + 1);
        if (b->u.frac.den) latex_render_canvas1_depth(b->u.frac.den, abs_x, abs_y, c, fg, depth + 1);

        /* Draw fraction rule bar */
        if (b->u.frac.has_bar) {
            int scale = (b->scale > 0) ? b->scale : 1;
            int axis = font_math_axis_height((math_style_t)b->style) * scale;
            int bar_y = abs_y - axis;
            for (int dy = 0; dy < scale; dy++) {
                canvas1_hline(c, abs_x, abs_x + b->w - 1, bar_y + dy, CANVAS1_BLACK);
            }
        }
        break;
    }

    case MATH_BOX_RADICAL: {
        int scale = (b->scale > 0) ? b->scale : 1;
        if (b->u.radical.body) {
            latex_render_canvas1_depth(b->u.radical.body, abs_x, abs_y, c, fg, depth + 1);
        }
        int top_y = abs_y - b->h;
        int bot_y = abs_y + b->d;
        int mid_y = bot_y - (b->h + b->d) / 3;

        /* Vinculum overbar */
        for (int dy = 0; dy < scale; dy++) {
            canvas1_hline(c, abs_x + 8 * scale, abs_x + b->w - 1, top_y + dy, CANVAS1_BLACK);
        }
        /* Left entry tick */
        for (int dy = 0; dy < scale; dy++) {
            canvas1_hline(c, abs_x, abs_x + 1 * scale, mid_y + dy, CANVAS1_BLACK);
        }
        /* Hook down to bottom */
        draw_line_canvas1(c, abs_x + 1 * scale, mid_y, abs_x + 4 * scale, bot_y, scale);
        /* Main diagonal stem up to vinculum */
        draw_line_canvas1(c, abs_x + 4 * scale, bot_y, abs_x + 8 * scale, top_y, scale);
        break;
    }

    case MATH_BOX_SCRIPT: {
        if (b->u.script.nucleus) latex_render_canvas1_depth(b->u.script.nucleus, abs_x, abs_y, c, fg, depth + 1);
        if (b->u.script.sup) latex_render_canvas1_depth(b->u.script.sup, abs_x, abs_y, c, fg, depth + 1);
        if (b->u.script.sub) latex_render_canvas1_depth(b->u.script.sub, abs_x, abs_y, c, fg, depth + 1);
        break;
    }

    case MATH_BOX_BIGOP: {
        int scale = (b->scale > 0) ? b->scale : 1;
        uint16_t op_cp = (b->u.bigop.op == BIGOP_SUM) ? 0x2211 :
                         (b->u.bigop.op == BIGOP_PROD) ? 0x220F : 0x222B;
        const math_glyph_t *g = font_math_lookup(op_cp, (math_style_t)b->style);
        if (g && g->rows) {
            render_glyph_1bpp(c, abs_x, abs_y - g->bearing_y * scale, g->rows, g->w, g->h, scale);
        }
        if (b->u.bigop.sup) latex_render_canvas1_depth(b->u.bigop.sup, abs_x, abs_y, c, fg, depth + 1);
        if (b->u.bigop.sub) latex_render_canvas1_depth(b->u.bigop.sub, abs_x, abs_y, c, fg, depth + 1);
        break;
    }

    case MATH_BOX_DELIM: {
        int scale = (b->scale > 0) ? b->scale : 1;
        int top = abs_y - b->h;
        int bot = abs_y + b->d;
        for (int dy = 0; dy < scale; dy++) {
            canvas1_vline(c, abs_x + 2 * scale + dy, top, bot, CANVAS1_BLACK);
        }
        canvas1_put_pixel(c, abs_x + 3 * scale, top);
        canvas1_put_pixel(c, abs_x + 3 * scale, bot);
        break;
    }

    case MATH_BOX_MATRIX: {
        int scale = (b->scale > 0) ? b->scale : 1;
        int gap = 8 * scale;
        int row_gap = 4 * scale;
        int lpad = (b->u.matrix.left_delim != DELIM_NONE) ? 8 * scale : 2 * scale;
        int cur_x = abs_x + lpad;
        uint8_t cols = b->u.matrix.cols > MATH_MATRIX_MAX_COLS ? MATH_MATRIX_MAX_COLS : b->u.matrix.cols;
        uint8_t rows = b->u.matrix.rows > MATH_MATRIX_MAX_ROWS ? MATH_MATRIX_MAX_ROWS : b->u.matrix.rows;
        for (uint8_t col = 0; col < cols; col++) {
            int cur_y = abs_y - b->h;
            for (uint8_t row = 0; row < rows; row++) {
                const math_box_t *cell = b->u.matrix.cells ? b->u.matrix.cells[row * MATH_MATRIX_MAX_COLS + col] : NULL;
                if (cell) {
                    int cx = cur_x;
                    uint8_t align = b->u.matrix.col_align[col];
                    if (align == MATH_ALIGN_CENTER) cx += (b->u.matrix.col_w[col] - cell->w) / 2;
                    else if (align == MATH_ALIGN_RIGHT) cx += (b->u.matrix.col_w[col] - cell->w);
                    latex_render_canvas1_depth(cell, cx, cur_y + b->u.matrix.row_h[row], c, fg, depth + 1);
                }
                cur_y += b->u.matrix.row_h[row] + b->u.matrix.row_d[row] + row_gap;
            }
            cur_x += b->u.matrix.col_w[col] + gap;
        }
        break;
    }

    default:
        break;
    }
}

void latex_render_canvas1(const math_box_t *b, int origin_x, int baseline_y,
                          const canvas1_t *c, uint8_t fg) {
    latex_render_canvas1_depth(b, origin_x, baseline_y, c, fg, 0);
}

/* --- Gray8 & RGB565 Framebuffer Renderers --- */

static void latex_render_gray8_depth(const math_box_t *b, int origin_x, int baseline_y,
                                     uint8_t *fb, uint32_t stride, int clip_w, int clip_h,
                                     uint8_t fg, uint8_t bg, int depth) {
    (void)bg;
    if (!b || !fb || clip_w <= 0 || clip_h <= 0 || depth > MATH_MAX_DEPTH + 8) return;

    int abs_x = origin_x + b->x;
    int abs_y = baseline_y - b->y;

    switch (b->type) {
    case MATH_BOX_CHAR: {
        int scale = (b->scale > 0) ? b->scale : 1;
        bool italic = math_char_is_italic(b);
        bool bold = math_char_is_bold(b);
        (void)bold;
#if MATH_USE_TTF
        if (ttf_cache_ensure_default()) {
            int cell_h = math_ttf_cell_h(b->style, scale);
            const uint8_t *aa = NULL;
            const ttf_glyph_metrics_t *m = ttf_cache_get_exact(cell_h, b->u.ch.codepoint, &aa);
            if (m) {
                if (aa && m->w > 0 && m->h > 0) {
                    int bl = ttf_cache_baseline_px(cell_h);
                    int gx0 = abs_x + m->xoff;
                    int gy0 = abs_y - bl + m->yoff;
                    for (int r = 0; r < (int)m->h; r++) {
                        int py = gy0 + r;
                        if (py < 0 || py >= clip_h) continue;
                        const uint8_t *row = aa + (uint32_t)r * m->stride;
                        int cell_r = m->yoff + r;
                        int slant = italic ? (cell_h - 1 - cell_r) / 5 : 0;
                        uint8_t *dst = fb + (uint32_t)py * stride;
                        for (int col = 0; col < (int)m->w; col++) {
                            unsigned a = math_ttf_cov(row, col);
                            if (bold && col + 1 < (int)m->w) {
                                unsigned bcov = math_ttf_cov(row, col + 1);
                                if (bcov > a) a = bcov;
                            }
                            if (a == 0) continue;
                            int px = gx0 + col + slant;
                            if (px >= 0 && px < clip_w) {
                                dst[px] = (a == 15u) ? fg : (uint8_t)(((uint32_t)fg * a + (uint32_t)dst[px] * (15u - a) + 7u) / 15u);
                            }
                        }
                    }
                }
                return;
            }
        }
#endif
        const math_glyph_t *g = font_math_lookup(b->u.ch.codepoint, (math_style_t)b->style);
        if (g && g->rows) {
            if (scale > 1) {
                int glyph_scale = (b->style == STYLE_SCRIPT || b->style == STYLE_SCRIPTSCRIPT) ? 1 : scale;
                int gy = abs_y - g->bearing_y * glyph_scale;
                if (glyph_scale > 1) {
                    render_1bpp_bilinear_gray8(fb, stride, clip_w, clip_h, abs_x, gy,
                                               g->rows, g->w, g->h, glyph_scale, fg);
                } else {
                    for (int r = 0; r < g->h; r++) {
                        uint16_t bits = g->rows[r];
                        for (int col = 0; col < g->w; col++) {
                            if (bits & (0x8000 >> col)) {
                                int py = gy + r;
                                if (py >= 0 && py < clip_h) {
                                    int px = abs_x + col;
                                    if (px >= 0 && px < clip_w) {
                                        fb[(uint32_t)py * stride + px] = fg;
                                    }
                                }
                            }
                        }
                    }
                }
            } else {
                if (b->style == STYLE_SCRIPT) {
                    render_glyph_scaled_gray8(fb, stride, clip_w, clip_h, abs_x, abs_y,
                                              g->rows, g->w, g->h, b->w, (g->h * 7 + 5) / 10,
                                              (g->bearing_y * 7 + 5) / 10, fg);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    render_glyph_scaled_gray8(fb, stride, clip_w, clip_h, abs_x, abs_y,
                                              g->rows, g->w, g->h, b->w, (g->h * 5 + 5) / 10,
                                              (g->bearing_y * 5 + 5) / 10, fg);
                } else {
                    int gy = abs_y - g->bearing_y;
                    for (int r = 0; r < g->h; r++) {
                        uint16_t bits = g->rows[r];
                        for (int col = 0; col < g->w; col++) {
                            if (bits & (0x8000 >> col)) {
                                int py = gy + r;
                                if (py >= 0 && py < clip_h) {
                                    int px = abs_x + col;
                                    if (px >= 0 && px < clip_w) {
                                        fb[(uint32_t)py * stride + px] = fg;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        } else {
#if MATH_USE_HIDPI
            if (scale > 1) {
                if (b->style == STYLE_SCRIPT) {
                    int dst_h = (32 * scale * 7 + 10) / 20;
                    int dst_w = (font_noto_serif_char_width((char)b->u.ch.codepoint) * dst_h + 16) / 32;
                    render_noto_serif_scaled_gray8(fb, stride, clip_w, clip_h,
                                                   abs_x, abs_y, (char)b->u.ch.codepoint, fg,
                                                   dst_w, dst_h, (24 * dst_h + 16) / 32, italic);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    if (scale > 2) {
                        int dst_h = (16 * scale + 1) / 2;
                        int dst_w = (font_serif_char_width((char)b->u.ch.codepoint) * scale + 1) / 2;
                        render_serif_scaled_gray8(fb, stride, clip_w, clip_h,
                                                  abs_x, abs_y, (char)b->u.ch.codepoint, fg, bg,
                                                  dst_w, dst_h, (12 * scale + 1) / 2, italic);
                    } else {
                        font_serif_aa_glyph_gray8(fb, stride, clip_w, clip_h,
                                                  abs_x, abs_y - 12, (char)b->u.ch.codepoint, fg, bg, false, italic);
                    }
                } else if (scale > 2) {
                    int dst_h = (32 * scale + 1) / 2;
                    int dst_w = (font_noto_serif_char_width((char)b->u.ch.codepoint) * scale + 1) / 2;
                    render_noto_serif_scaled_gray8(fb, stride, clip_w, clip_h,
                                                   abs_x, abs_y, (char)b->u.ch.codepoint, fg,
                                                   dst_w, dst_h, (24 * scale + 1) / 2, italic);
                } else {
                    font_noto_serif_aa_glyph_gray8(fb, stride, clip_w, clip_h,
                                                   abs_x, abs_y - 24, (char)b->u.ch.codepoint, fg, bg, false, italic);
                }
            } else
#endif
            {
                if (b->style == STYLE_SCRIPT) {
                    int sw = (int)font_serif_char_width((char)b->u.ch.codepoint);
                    int dst_w = (sw * 7 + 5) / 10;
                    if (dst_w < 3) dst_w = 3;
                    render_serif_scaled_gray8(fb, stride, clip_w, clip_h,
                                              abs_x, abs_y, (char)b->u.ch.codepoint, fg, bg,
                                              dst_w, 10, 8, italic);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    int sw = (int)font_serif_char_width((char)b->u.ch.codepoint);
                    int dst_w = (sw * 5 + 5) / 10;
                    if (dst_w < 2) dst_w = 2;
                    render_serif_scaled_gray8(fb, stride, clip_w, clip_h,
                                              abs_x, abs_y, (char)b->u.ch.codepoint, fg, bg,
                                              dst_w, 7, 5, italic);
                } else {
                    font_serif_aa_glyph_gray8(fb, stride, clip_w, clip_h,
                                              abs_x, abs_y - 12, (char)b->u.ch.codepoint, fg, bg, false, italic);
                }
            }
        }
        return;
    }

    case MATH_BOX_HLIST: {
        const math_box_t *child = b->u.list.head;
        while (child) {
            latex_render_gray8_depth(child, abs_x, abs_y, fb, stride, clip_w, clip_h, fg, bg, depth + 1);
            child = child->next;
        }
        return;
    }

    case MATH_BOX_FRAC: {
        if (b->u.frac.num) latex_render_gray8_depth(b->u.frac.num, abs_x, abs_y, fb, stride, clip_w, clip_h, fg, bg, depth + 1);
        if (b->u.frac.den) latex_render_gray8_depth(b->u.frac.den, abs_x, abs_y, fb, stride, clip_w, clip_h, fg, bg, depth + 1);
        if (b->u.frac.has_bar) {
            int scale = (b->scale > 0) ? b->scale : 1;
            int axis = font_math_axis_height((math_style_t)b->style) * scale;
            int bar_y = abs_y - axis;
            for (int dy = 0; dy < scale; dy++) {
                int py = bar_y + dy;
                if (py >= 0 && py < clip_h) {
                    for (int k = abs_x; k < abs_x + b->w && k < clip_w; k++) {
                        if (k >= 0) fb[(uint32_t)py * stride + k] = fg;
                    }
                }
            }
        }
        return;
    }

    case MATH_BOX_RADICAL: {
        int scale = (b->scale > 0) ? b->scale : 1;
        if (b->u.radical.body) latex_render_gray8_depth(b->u.radical.body, abs_x, abs_y, fb, stride, clip_w, clip_h, fg, bg, depth + 1);
        int top_y = abs_y - b->h;
        int bot_y = abs_y + b->d;
        int mid_y = bot_y - (b->h + b->d) / 3;

        /* Vinculum overbar */
        for (int dy = 0; dy < scale; dy++) {
            int py = top_y + dy;
            if (py >= 0 && py < clip_h) {
                for (int k = abs_x + 8 * scale; k < abs_x + b->w && k < clip_w; k++) {
                    if (k >= 0) fb[(uint32_t)py * stride + k] = fg;
                }
            }
        }
        /* Left entry tick */
        for (int dy = 0; dy < scale; dy++) {
            int py = mid_y + dy;
            if (py >= 0 && py < clip_h) {
                for (int k = abs_x; k < abs_x + 1 * scale && k < clip_w; k++) {
                    if (k >= 0) fb[(uint32_t)py * stride + k] = fg;
                }
            }
        }
        /* Hook down to bottom */
        draw_line_gray8(fb, stride, clip_w, clip_h, abs_x + 1 * scale, mid_y, abs_x + 4 * scale, bot_y, fg, scale);
        /* Main diagonal stem up to vinculum */
        draw_line_gray8(fb, stride, clip_w, clip_h, abs_x + 4 * scale, bot_y, abs_x + 8 * scale, top_y, fg, scale);
        return;
    }

    case MATH_BOX_SCRIPT: {
        if (b->u.script.nucleus) latex_render_gray8_depth(b->u.script.nucleus, abs_x, abs_y, fb, stride, clip_w, clip_h, fg, bg, depth + 1);
        if (b->u.script.sup) latex_render_gray8_depth(b->u.script.sup, abs_x, abs_y, fb, stride, clip_w, clip_h, fg, bg, depth + 1);
        if (b->u.script.sub) latex_render_gray8_depth(b->u.script.sub, abs_x, abs_y, fb, stride, clip_w, clip_h, fg, bg, depth + 1);
        return;
    }

    case MATH_BOX_BIGOP: {
        int scale = (b->scale > 0) ? b->scale : 1;
        uint16_t op_cp = (b->u.bigop.op == BIGOP_SUM) ? 0x2211 :
                         (b->u.bigop.op == BIGOP_PROD) ? 0x220F : 0x222B;
        const math_glyph_t *g = font_math_lookup(op_cp, (math_style_t)b->style);
        if (g && g->rows) {
            int op_w = (int)g->advance * scale;
            int op_x = (b->style == STYLE_DISPLAY && b->u.bigop.op != BIGOP_INT && b->w > op_w)
                       ? abs_x + (b->w - op_w) / 2
                       : abs_x;
            int gy = abs_y - g->bearing_y * scale;
            if (scale > 1) {
                render_1bpp_bilinear_gray8(fb, stride, clip_w, clip_h, op_x, gy,
                                           g->rows, g->w, g->h, scale, fg);
            } else {
                for (int r = 0; r < g->h; r++) {
                    uint16_t bits = g->rows[r];
                    for (int col = 0; col < g->w; col++) {
                        if (bits & (0x8000 >> col)) {
                            int py = gy + r;
                            if (py >= 0 && py < clip_h) {
                                int px = op_x + col;
                                if (px >= 0 && px < clip_w) {
                                    fb[(uint32_t)py * stride + px] = fg;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (b->u.bigop.sup) latex_render_gray8_depth(b->u.bigop.sup, abs_x, abs_y, fb, stride, clip_w, clip_h, fg, bg, depth + 1);
        if (b->u.bigop.sub) latex_render_gray8_depth(b->u.bigop.sub, abs_x, abs_y, fb, stride, clip_w, clip_h, fg, bg, depth + 1);
        return;
    }

    case MATH_BOX_DELIM: {
        int scale = (b->scale > 0) ? b->scale : 1;
        int top = abs_y - b->h;
        int bot = abs_y + b->d;
        for (int y = top; y <= bot && y < clip_h; y++) {
            if (y >= 0) {
                for (int dx = 0; dx < scale; dx++) {
                    int px = abs_x + 2 * scale + dx;
                    if (px >= 0 && px < clip_w) fb[(uint32_t)y * stride + px] = fg;
                }
            }
        }
        return;
    }

    case MATH_BOX_MATRIX: {
        int scale = (b->scale > 0) ? b->scale : 1;
        int gap = 8 * scale;
        int row_gap = 4 * scale;
        int lpad = (b->u.matrix.left_delim != DELIM_NONE) ? 8 * scale : 2 * scale;
        int top = abs_y - b->h;
        int bot = abs_y + b->d;
        int lw = scale > 1 ? scale - 1 : 1;
        int mid = (top + bot) / 2;
        int lx = abs_x + 2 * scale;
        int rx = abs_x + b->w - 2 * scale - 1;

        if (b->u.matrix.left_delim == DELIM_PAREN_L) {
            int dx = 3 * scale;
            draw_line_gray8(fb, stride, clip_w, clip_h, lx + dx, top, lx, top + 6 * scale, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, lx, top + 6 * scale, lx, bot - 6 * scale, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, lx, bot - 6 * scale, lx + dx, bot, fg, lw);
        } else if (b->u.matrix.left_delim == DELIM_BRACKET_L) {
            draw_line_gray8(fb, stride, clip_w, clip_h, lx, top, lx + 3 * scale, top, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, lx, top, lx, bot, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, lx, bot, lx + 3 * scale, bot, fg, lw);
        } else if (b->u.matrix.left_delim == DELIM_BRACE_L) {
            int x_in = lx;
            int x_stem = lx + 2 * scale;
            int x_out = lx + 4 * scale;
            draw_line_gray8(fb, stride, clip_w, clip_h, x_out, top, x_stem, top + 3 * scale, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, x_stem, top + 3 * scale, x_stem, mid - 2 * scale, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, x_stem, mid - 2 * scale, x_in, mid, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, x_in, mid, x_stem, mid + 2 * scale, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, x_stem, mid + 2 * scale, x_stem, bot - 3 * scale, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, x_stem, bot - 3 * scale, x_out, bot, fg, lw);
        }

        if (b->u.matrix.right_delim == DELIM_PAREN_R) {
            int dx = 3 * scale;
            draw_line_gray8(fb, stride, clip_w, clip_h, rx - dx, top, rx, top + 6 * scale, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, rx, top + 6 * scale, rx, bot - 6 * scale, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, rx, bot - 6 * scale, rx - dx, bot, fg, lw);
        } else if (b->u.matrix.right_delim == DELIM_BRACKET_R) {
            draw_line_gray8(fb, stride, clip_w, clip_h, rx - 3 * scale, top, rx, top, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, rx, top, rx, bot, fg, lw);
            draw_line_gray8(fb, stride, clip_w, clip_h, rx - 3 * scale, bot, rx, bot, fg, lw);
        }

        int cur_x = abs_x + lpad;
        uint8_t cols = b->u.matrix.cols > MATH_MATRIX_MAX_COLS ? MATH_MATRIX_MAX_COLS : b->u.matrix.cols;
        uint8_t rows = b->u.matrix.rows > MATH_MATRIX_MAX_ROWS ? MATH_MATRIX_MAX_ROWS : b->u.matrix.rows;
        for (uint8_t col = 0; col < cols; col++) {
            int cur_y = top;
            for (uint8_t row = 0; row < rows; row++) {
                const math_box_t *cell = b->u.matrix.cells ? b->u.matrix.cells[row * MATH_MATRIX_MAX_COLS + col] : NULL;
                if (cell) {
                    int cx = cur_x;
                    uint8_t align = b->u.matrix.col_align[col];
                    if (align == MATH_ALIGN_CENTER) cx += (b->u.matrix.col_w[col] - cell->w) / 2;
                    else if (align == MATH_ALIGN_RIGHT) cx += (b->u.matrix.col_w[col] - cell->w);
                    latex_render_gray8_depth(cell, cx, cur_y + b->u.matrix.row_h[row], fb, stride, clip_w, clip_h, fg, bg, depth + 1);
                }
                cur_y += b->u.matrix.row_h[row] + b->u.matrix.row_d[row] + row_gap;
            }
            cur_x += b->u.matrix.col_w[col] + gap;
        }
        return;
    }

    default:
        break;
    }
}

void latex_render_gray8(const math_box_t *b, int origin_x, int baseline_y,
                        uint8_t *fb, uint32_t stride, int clip_w, int clip_h,
                        uint8_t fg, uint8_t bg) {
    latex_render_gray8_depth(b, origin_x, baseline_y, fb, stride, clip_w, clip_h, fg, bg, 0);
}

static void latex_render_rgb565_depth(const math_box_t *b, int origin_x, int baseline_y,
                                      uint16_t *fb, uint32_t stride_pixels, int clip_w, int clip_h,
                                      uint16_t fg, uint16_t bg, int depth) {
    (void)bg;
    if (!b || !fb || clip_w <= 0 || clip_h <= 0 || depth > MATH_MAX_DEPTH + 8) return;

    int abs_x = origin_x + b->x;
    int abs_y = baseline_y - b->y;

    switch (b->type) {
    case MATH_BOX_CHAR: {
        int scale = (b->scale > 0) ? b->scale : 1;
        bool italic = math_char_is_italic(b);
        bool bold = math_char_is_bold(b);
        (void)bold;
#if MATH_USE_TTF
        if (ttf_cache_ensure_default()) {
            int cell_h = math_ttf_cell_h(b->style, scale);
            const uint8_t *aa = NULL;
            const ttf_glyph_metrics_t *m = ttf_cache_get_exact(cell_h, b->u.ch.codepoint, &aa);
            if (m) {
                if (aa && m->w > 0 && m->h > 0) {
                    int bl = ttf_cache_baseline_px(cell_h);
                    int gx0 = abs_x + m->xoff;
                    int gy0 = abs_y - bl + m->yoff;
                    uint32_t fg_r = (fg >> 11) & 0x1Fu;
                    uint32_t fg_g = (fg >> 5) & 0x3Fu;
                    uint32_t fg_b = fg & 0x1Fu;
                    for (int r = 0; r < (int)m->h; r++) {
                        int py = gy0 + r;
                        if (py < 0 || py >= clip_h) continue;
                        const uint8_t *row = aa + (uint32_t)r * m->stride;
                        int cell_r = m->yoff + r;
                        int slant = italic ? (cell_h - 1 - cell_r) / 5 : 0;
                        uint16_t *dst = fb + (uint32_t)py * stride_pixels;
                        for (int col = 0; col < (int)m->w; col++) {
                            unsigned a = math_ttf_cov(row, col);
                            if (bold && col + 1 < (int)m->w) {
                                unsigned bcov = math_ttf_cov(row, col + 1);
                                if (bcov > a) a = bcov;
                            }
                            if (a == 0) continue;
                            int px = gx0 + col + slant;
                            if (px >= 0 && px < clip_w) {
                                if (a == 15u) {
                                    dst[px] = fg;
                                } else {
                                    uint16_t d = dst[px];
                                    uint32_t dr = (d >> 11) & 0x1Fu;
                                    uint32_t dg = (d >> 5) & 0x3Fu;
                                    uint32_t db = d & 0x1Fu;
                                    uint32_t nr = (fg_r * a + dr * (15u - a) + 7u) / 15u;
                                    uint32_t ng = (fg_g * a + dg * (15u - a) + 7u) / 15u;
                                    uint32_t nb = (fg_b * a + db * (15u - a) + 7u) / 15u;
                                    dst[px] = (uint16_t)((nr << 11) | (ng << 5) | nb);
                                }
                            }
                        }
                    }
                }
                return;
            }
        }
#endif
        const math_glyph_t *g = font_math_lookup(b->u.ch.codepoint, (math_style_t)b->style);
        if (g && g->rows) {
            if (scale > 1) {
                int glyph_scale = (b->style == STYLE_SCRIPT || b->style == STYLE_SCRIPTSCRIPT) ? 1 : scale;
                int gy = abs_y - g->bearing_y * glyph_scale;
                for (int r = 0; r < g->h; r++) {
                    uint16_t bits = g->rows[r];
                    for (int col = 0; col < g->w; col++) {
                        if (bits & (0x8000 >> col)) {
                            for (int dy = 0; dy < glyph_scale; dy++) {
                                int py = gy + r * glyph_scale + dy;
                                if (py < 0 || py >= clip_h) continue;
                                for (int dx = 0; dx < glyph_scale; dx++) {
                                    int px = abs_x + col * glyph_scale + dx;
                                    if (px >= 0 && px < clip_w) {
                                        fb[(uint32_t)py * stride_pixels + px] = fg;
                                    }
                                }
                            }
                        }
                    }
                }
            } else {
                if (b->style == STYLE_SCRIPT) {
                    render_glyph_scaled_rgb565(fb, stride_pixels, clip_w, clip_h, abs_x, abs_y,
                                               g->rows, g->w, g->h, b->w, (g->h * 7 + 5) / 10,
                                               (g->bearing_y * 7 + 5) / 10, fg);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    render_glyph_scaled_rgb565(fb, stride_pixels, clip_w, clip_h, abs_x, abs_y,
                                               g->rows, g->w, g->h, b->w, (g->h * 5 + 5) / 10,
                                               (g->bearing_y * 5 + 5) / 10, fg);
                } else {
                    int gy = abs_y - g->bearing_y;
                    for (int r = 0; r < g->h; r++) {
                        uint16_t bits = g->rows[r];
                        for (int col = 0; col < g->w; col++) {
                            if (bits & (0x8000 >> col)) {
                                int py = gy + r;
                                if (py >= 0 && py < clip_h) {
                                    int px = abs_x + col;
                                    if (px >= 0 && px < clip_w) {
                                        fb[(uint32_t)py * stride_pixels + px] = fg;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        } else {
#if MATH_USE_HIDPI
            if (scale > 1) {
                if (b->style == STYLE_SCRIPT) {
                    font_serif_aa_glyph_rgb565(fb, stride_pixels, clip_w, clip_h,
                                               abs_x, abs_y - 12, (char)b->u.ch.codepoint, fg, bg, false, italic);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    render_serif_scaled_rgb565(fb, stride_pixels, clip_w, clip_h,
                                               abs_x, abs_y, (char)b->u.ch.codepoint, fg, bg,
                                               b->w, 10, 8, italic);
                } else {
                    font_noto_serif_aa_glyph_rgb565(fb, stride_pixels, clip_w, clip_h,
                                                    abs_x, abs_y - 24, (char)b->u.ch.codepoint, fg, bg, false, italic);
                }
            } else
#endif
            {
                if (b->style == STYLE_SCRIPT) {
                    render_serif_scaled_rgb565(fb, stride_pixels, clip_w, clip_h,
                                               abs_x, abs_y, (char)b->u.ch.codepoint, fg, bg,
                                               b->w, 10, 8, italic);
                } else if (b->style == STYLE_SCRIPTSCRIPT) {
                    render_serif_scaled_rgb565(fb, stride_pixels, clip_w, clip_h,
                                               abs_x, abs_y, (char)b->u.ch.codepoint, fg, bg,
                                               b->w, 7, 5, italic);
                } else {
                    font_serif_aa_glyph_rgb565(fb, stride_pixels, clip_w, clip_h,
                                               abs_x, abs_y - 12, (char)b->u.ch.codepoint, fg, bg, false, italic);
                }
            }
        }
        return;
    }

    case MATH_BOX_HLIST: {
        const math_box_t *child = b->u.list.head;
        while (child) {
            latex_render_rgb565_depth(child, abs_x, abs_y, fb, stride_pixels, clip_w, clip_h, fg, bg, depth + 1);
            child = child->next;
        }
        return;
    }

    case MATH_BOX_FRAC: {
        if (b->u.frac.num) latex_render_rgb565_depth(b->u.frac.num, abs_x, abs_y, fb, stride_pixels, clip_w, clip_h, fg, bg, depth + 1);
        if (b->u.frac.den) latex_render_rgb565_depth(b->u.frac.den, abs_x, abs_y, fb, stride_pixels, clip_w, clip_h, fg, bg, depth + 1);
        if (b->u.frac.has_bar) {
            int scale = (b->scale > 0) ? b->scale : 1;
            int axis = font_math_axis_height((math_style_t)b->style) * scale;
            int bar_y = abs_y - axis;
            for (int dy = 0; dy < scale; dy++) {
                int py = bar_y + dy;
                if (py >= 0 && py < clip_h) {
                    for (int k = abs_x; k < abs_x + b->w && k < clip_w; k++) {
                        if (k >= 0) fb[(uint32_t)py * stride_pixels + k] = fg;
                    }
                }
            }
        }
        return;
    }

    case MATH_BOX_RADICAL: {
        int scale = (b->scale > 0) ? b->scale : 1;
        if (b->u.radical.body) latex_render_rgb565_depth(b->u.radical.body, abs_x, abs_y, fb, stride_pixels, clip_w, clip_h, fg, bg, depth + 1);
        int top_y = abs_y - b->h;
        int bot_y = abs_y + b->d;
        int mid_y = bot_y - (b->h + b->d) / 3;

        /* Vinculum overbar */
        for (int dy = 0; dy < scale; dy++) {
            int py = top_y + dy;
            if (py >= 0 && py < clip_h) {
                for (int k = abs_x + 8 * scale; k < abs_x + b->w && k < clip_w; k++) {
                    if (k >= 0) fb[(uint32_t)py * stride_pixels + k] = fg;
                }
            }
        }
        /* Left entry tick */
        for (int dy = 0; dy < scale; dy++) {
            int py = mid_y + dy;
            if (py >= 0 && py < clip_h) {
                for (int k = abs_x; k < abs_x + 1 * scale && k < clip_w; k++) {
                    if (k >= 0) fb[(uint32_t)py * stride_pixels + k] = fg;
                }
            }
        }
        /* Hook down to bottom */
        draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, abs_x + 1 * scale, mid_y, abs_x + 4 * scale, bot_y, fg, scale);
        /* Main diagonal stem up to vinculum */
        draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, abs_x + 4 * scale, bot_y, abs_x + 8 * scale, top_y, fg, scale);
        return;
    }

    case MATH_BOX_SCRIPT: {
        if (b->u.script.nucleus) latex_render_rgb565_depth(b->u.script.nucleus, abs_x, abs_y, fb, stride_pixels, clip_w, clip_h, fg, bg, depth + 1);
        if (b->u.script.sup) latex_render_rgb565_depth(b->u.script.sup, abs_x, abs_y, fb, stride_pixels, clip_w, clip_h, fg, bg, depth + 1);
        if (b->u.script.sub) latex_render_rgb565_depth(b->u.script.sub, abs_x, abs_y, fb, stride_pixels, clip_w, clip_h, fg, bg, depth + 1);
        return;
    }

    case MATH_BOX_BIGOP: {
        int scale = (b->scale > 0) ? b->scale : 1;
        uint16_t op_cp = (b->u.bigop.op == BIGOP_SUM) ? 0x2211 :
                         (b->u.bigop.op == BIGOP_PROD) ? 0x220F : 0x222B;
        const math_glyph_t *g = font_math_lookup(op_cp, (math_style_t)b->style);
        if (g && g->rows) {
            int gy = abs_y - g->bearing_y * scale;
            for (int r = 0; r < g->h; r++) {
                uint16_t bits = g->rows[r];
                for (int col = 0; col < g->w; col++) {
                    if (bits & (0x8000 >> col)) {
                        for (int dy = 0; dy < scale; dy++) {
                            int py = gy + r * scale + dy;
                            if (py < 0 || py >= clip_h) continue;
                            for (int dx = 0; dx < scale; dx++) {
                                int px = abs_x + col * scale + dx;
                                if (px >= 0 && px < clip_w) {
                                    fb[(uint32_t)py * stride_pixels + px] = fg;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (b->u.bigop.sup) latex_render_rgb565_depth(b->u.bigop.sup, abs_x, abs_y, fb, stride_pixels, clip_w, clip_h, fg, bg, depth + 1);
        if (b->u.bigop.sub) latex_render_rgb565_depth(b->u.bigop.sub, abs_x, abs_y, fb, stride_pixels, clip_w, clip_h, fg, bg, depth + 1);
        return;
    }

    case MATH_BOX_DELIM: {
        int scale = (b->scale > 0) ? b->scale : 1;
        int top = abs_y - b->h;
        int bot = abs_y + b->d;
        for (int y = top; y <= bot && y < clip_h; y++) {
            if (y >= 0) {
                for (int dx = 0; dx < scale; dx++) {
                    int px = abs_x + 2 * scale + dx;
                    if (px >= 0 && px < clip_w) fb[(uint32_t)y * stride_pixels + px] = fg;
                }
            }
        }
        return;
    }

    case MATH_BOX_MATRIX: {
        int scale = (b->scale > 0) ? b->scale : 1;
        int gap = 8 * scale;
        int row_gap = 4 * scale;
        int lpad = (b->u.matrix.left_delim != DELIM_NONE) ? 8 * scale : 2 * scale;
        int top = abs_y - b->h;
        int bot = abs_y + b->d;
        int lw = scale > 1 ? scale - 1 : 1;
        int mid = (top + bot) / 2;
        int lx = abs_x + 2 * scale;
        int rx = abs_x + b->w - 2 * scale - 1;

        if (b->u.matrix.left_delim == DELIM_PAREN_L) {
            int dx = 3 * scale;
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, lx + dx, top, lx, top + 6 * scale, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, lx, top + 6 * scale, lx, bot - 6 * scale, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, lx, bot - 6 * scale, lx + dx, bot, fg, lw);
        } else if (b->u.matrix.left_delim == DELIM_BRACKET_L) {
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, lx, top, lx + 3 * scale, top, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, lx, top, lx, bot, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, lx, bot, lx + 3 * scale, bot, fg, lw);
        } else if (b->u.matrix.left_delim == DELIM_BRACE_L) {
            int x_in = lx;
            int x_stem = lx + 2 * scale;
            int x_out = lx + 4 * scale;
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, x_out, top, x_stem, top + 3 * scale, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, x_stem, top + 3 * scale, x_stem, mid - 2 * scale, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, x_stem, mid - 2 * scale, x_in, mid, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, x_in, mid, x_stem, mid + 2 * scale, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, x_stem, mid + 2 * scale, x_stem, bot - 3 * scale, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, x_stem, bot - 3 * scale, x_out, bot, fg, lw);
        }

        if (b->u.matrix.right_delim == DELIM_PAREN_R) {
            int dx = 3 * scale;
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, rx - dx, top, rx, top + 6 * scale, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, rx, top + 6 * scale, rx, bot - 6 * scale, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, rx, bot - 6 * scale, rx - dx, bot, fg, lw);
        } else if (b->u.matrix.right_delim == DELIM_BRACKET_R) {
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, rx - 3 * scale, top, rx, top, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, rx, top, rx, bot, fg, lw);
            draw_line_rgb565(fb, stride_pixels, clip_w, clip_h, rx - 3 * scale, bot, rx, bot, fg, lw);
        }

        int cur_x = abs_x + lpad;
        uint8_t cols = b->u.matrix.cols > MATH_MATRIX_MAX_COLS ? MATH_MATRIX_MAX_COLS : b->u.matrix.cols;
        uint8_t rows = b->u.matrix.rows > MATH_MATRIX_MAX_ROWS ? MATH_MATRIX_MAX_ROWS : b->u.matrix.rows;
        for (uint8_t col = 0; col < cols; col++) {
            int cur_y = top;
            for (uint8_t row = 0; row < rows; row++) {
                const math_box_t *cell = b->u.matrix.cells ? b->u.matrix.cells[row * MATH_MATRIX_MAX_COLS + col] : NULL;
                if (cell) {
                    int cx = cur_x;
                    uint8_t align = b->u.matrix.col_align[col];
                    if (align == MATH_ALIGN_CENTER) cx += (b->u.matrix.col_w[col] - cell->w) / 2;
                    else if (align == MATH_ALIGN_RIGHT) cx += (b->u.matrix.col_w[col] - cell->w);
                    latex_render_rgb565_depth(cell, cx, cur_y + b->u.matrix.row_h[row], fb, stride_pixels, clip_w, clip_h, fg, bg, depth + 1);
                }
                cur_y += b->u.matrix.row_h[row] + b->u.matrix.row_d[row] + row_gap;
            }
            cur_x += b->u.matrix.col_w[col] + gap;
        }
        return;
    }

    default:
        break;
    }
}

void latex_render_rgb565(const math_box_t *b, int origin_x, int baseline_y,
                         uint16_t *fb, uint32_t stride_pixels, int clip_w, int clip_h,
                         uint16_t fg, uint16_t bg) {
    latex_render_rgb565_depth(b, origin_x, baseline_y, fb, stride_pixels, clip_w, clip_h, fg, bg, 0);
}
