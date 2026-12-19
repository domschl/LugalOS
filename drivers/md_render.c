/* drivers/md_render.c — Shared Restricted Markdown Layout & Rendering Engine
 *
 * Freestanding C, zero FPU, zero writable statics.
 * Renders Markdown blocks, wrapped inline spans, GFM pipe tables, and
 * Knuth Appendix G LaTeX math onto ugui_surface_t (1-bpp and/or GRAY8).
 */

#include "drivers/md_render.h"
#include "drivers/canvas1.h"
#include "drivers/font_noto_mono.h"
#if defined(CONFIG_FONT_HIDPI) || (defined(CONFIG_FONT_CELL_H) && (CONFIG_FONT_CELL_H == 32)) || defined(LUGALOS_HOST_UI)
#include "drivers/font_noto_serif.h"
#define MD_RENDER_HAS_NOTO_SERIF 1
#else
#define MD_RENDER_HAS_NOTO_SERIF 0
#endif
#include "drivers/font_serif.h"
#include "drivers/latex_layout.h"
#include "fs/latex_math.h"

#include <string.h>

#if defined(LUGALOS_HOST_UI) || defined(LUGALOS_HOST_TEST)
#include <stdio.h>
#include <stdlib.h>
#define md_snprintf snprintf
static inline uint8_t *md_alloc_pages(uint32_t pages) {
    return (uint8_t *)malloc((size_t)pages * 4096u);
}
static inline void md_free_pages(void *p, uint32_t pages) {
    (void)pages;
    free(p);
}
#else
#include "kernel/palloc.h"
#include "kernel/printk.h"
#define md_snprintf ksnprintf
static inline uint8_t *md_alloc_pages(uint32_t pages) {
    return (uint8_t *)palloc_pages_bulk(pages);
}
static inline void md_free_pages(void *p, uint32_t pages) {
    palloc_free(p, pages);
}
#endif

void md_render_fill(const md_render_cfg_t *cfg, int x0, int y0, int x1, int y1,
                    uint8_t gray, unsigned pat1) {
    if (!cfg || cfg->measure_only || !cfg->surf || x1 < x0 || y1 < y0) return;
    ugui_fill(cfg->surf,
              (ugui_rect_t){ (int16_t)x0, (int16_t)y0,
                             (int16_t)(x1 - x0 + 1), (int16_t)(y1 - y0 + 1) },
              gray, pat1);
}

static void md_render_hline(const md_render_cfg_t *cfg, int x0, int x1, int y,
                     uint8_t gray, unsigned pat1) {
    if (!cfg || cfg->measure_only || !cfg->surf) return;
    ugui_hline(cfg->surf, x0, x1, y, 1, gray, pat1);
}

static int md_render_serif_text(const md_render_cfg_t *cfg, int x, int y,
                         const char *s, uint32_t len, bool bold, bool italic) {
    if (!cfg || cfg->measure_only || !cfg->surf) return 0;
    return ugui_face_text(cfg->surf, cfg->face, x, y, s, len, bold, italic, false);
}

int md_render_mono_cell_w(const md_render_cfg_t *cfg) {
    if (!cfg) return 8;
    if (cfg->face && (cfg->has_aa || (cfg->surf && cfg->surf->aa_fb))) {
        int cw = (cfg->face->h + 1) / 2;
        return cw > 0 ? cw : (cfg->is_hidpi ? 16 : 8);
    }
    return cfg->is_hidpi ? 16 : 8;
}

static uint8_t noto_mono_aa_sample(const uint8_t *g, int sx, int sy) {
    uint8_t pair = g[(sy * 8) + (sx >> 1)];
    return (sx & 1) ? (uint8_t)(pair >> 4) : (uint8_t)(pair & 0x0Fu);
}

void md_render_mono_text(const md_render_cfg_t *cfg, int x, int y,
                         const char *s, uint32_t len, int max_chars) {
    if (!cfg || cfg->measure_only || !cfg->surf || max_chars <= 0) return;
    const ugui_surface_t *rd = cfg->surf;
    uint32_t n = 0;
    while (n < len && s[n] && (int)n < max_chars) n++;
    if (cfg->face && rd->aa_fb) {
        int ch = cfg->face->h;
        int cw = md_render_mono_cell_w(cfg);
        uint32_t stride = rd->aa_stride;
        for (uint32_t i = 0; i < n; i++) {
            uint8_t code = (uint8_t)s[i];
            if (code == ' ') continue;
            const uint8_t *g = font_noto_mono_get_aa_glyph(code);
            int gx = x + (int)i * cw;
            for (int dy = 0; dy < ch; dy++) {
                int py = y + dy;
                if (py < 0 || py >= rd->h) continue;
                uint8_t *dst = rd->aa_fb + (uint32_t)py * stride;
                uint32_t sy_q8 = (uint32_t)(dy * FONT_NOTO_MONO_H * 256) / (uint32_t)ch;
                int sy0 = (int)(sy_q8 >> 8);
                uint32_t fy = sy_q8 & 0xFFu;
                int sy1 = (sy0 + 1 < FONT_NOTO_MONO_H) ? sy0 + 1 : sy0;
                for (int dx = 0; dx < cw; dx++) {
                    int px = gx + dx;
                    if (px < 0 || px >= rd->w) continue;
                    uint32_t sx_q8 = (uint32_t)(dx * FONT_NOTO_MONO_W * 256) / (uint32_t)cw;
                    int sx0 = (int)(sx_q8 >> 8);
                    uint32_t fx = sx_q8 & 0xFFu;
                    int sx1 = (sx0 + 1 < FONT_NOTO_MONO_W) ? sx0 + 1 : sx0;
                    uint32_t a00 = noto_mono_aa_sample(g, sx0, sy0);
                    uint32_t a10 = noto_mono_aa_sample(g, sx1, sy0);
                    uint32_t a01 = noto_mono_aa_sample(g, sx0, sy1);
                    uint32_t a11 = noto_mono_aa_sample(g, sx1, sy1);
                    uint32_t a_top = a00 * (256u - fx) + a10 * fx;
                    uint32_t a_bot = a01 * (256u - fx) + a11 * fx;
                    uint32_t a_q16 = a_top * (256u - fy) + a_bot * fy;
                    uint32_t cov = (a_q16 + 15u * 128u) / (15u * 256u);
                    if (cov >= 255u) {
                        dst[px] = MD_RENDER_FG_GRAY8;
                    } else if (cov > 0u) {
                        uint32_t bg = dst[px];
                        dst[px] = (uint8_t)((MD_RENDER_FG_GRAY8 * cov + bg * (255u - cov) + 127u) / 255u);
                    }
                }
            }
        }
        return;
    }
    (void)ugui_text_mono(rd, x, y, s, n, false, false);
}

static bool span_has_non_ascii(const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if ((uint8_t)s[i] >= 0x80u) return true;
    }
    return false;
}

static unsigned md_render_text_width(const md_render_cfg_t *cfg, bool is_code_mono,
                              const char *s, size_t len) {
    if (!cfg) return 0;
    if (is_code_mono) {
        return (unsigned)len * (unsigned)md_render_mono_cell_w(cfg);
    }
    if (cfg->face) {
        return (unsigned)ugui_face_width(cfg->surf, cfg->face, s, (uint32_t)len);
    }
#if MD_RENDER_HAS_NOTO_SERIF
    if (cfg->is_hidpi) {
        return font_noto_serif_text_width(s, (uint32_t)len);
    }
#endif
    return font_serif_text_width(s, (uint32_t)len);
}

int md_render_wrapped_spans(const md_render_cfg_t *cfg, int x0, int max_w,
                            const char *text, int line_h, uint16_t extra_style,
                            int *inout_doc_y, int *inout_link_idx) {
    int local_link = 0;
    if (!inout_link_idx) inout_link_idx = &local_link;
    int cur_x = x0;
    int cur_y = *inout_doc_y;
    int base_scale = cfg->math_scale > 0 ? cfg->math_scale : (cfg->is_hidpi ? 2 : 1);

    md_span_iter_t iter;
    md_span_init(&iter, text);
    md_span_t span;

    while (md_span_next(&iter, &span)) {
        int link_num = 0;
        char target_url[128] = {0};
        bool is_link = false;

        if (span.style & MD_STYLE_LINK) {
            is_link = true;
            link_num = ++(*inout_link_idx);
            strncpy(target_url, span.link_url, sizeof(target_url) - 1);
        } else if (span.style & MD_STYLE_FOOTNOTE) {
            is_link = true;
            link_num = ++(*inout_link_idx);
            md_snprintf(target_url, sizeof(target_url), "#fn:%s", span.footnote_id);
        } else if (span.style & MD_STYLE_MATH) {
            char mbuf[128];
            size_t mlen = span.len < sizeof(mbuf) - 1 ? span.len : sizeof(mbuf) - 1;
            memcpy(mbuf, span.text, mlen);
            mbuf[mlen] = '\0';

            uint8_t arena_buf[2048];
            math_arena_t arena;
            math_arena_init(&arena, arena_buf, sizeof(arena_buf));
            math_box_t *box = latex_parse(mbuf, STYLE_TEXT, &arena);
            if (box) {
                latex_layout(box, base_scale);
                int math_w = box->w;

                if (cur_x + math_w > x0 + max_w && cur_x > x0) {
                    cur_x = x0;
                    cur_y += line_h;
                }

                int screen_y = cur_y - cfg->scroll_y;
                if (!cfg->measure_only && cfg->surf &&
                    screen_y + line_h >= 0 && screen_y < cfg->win_h) {
                    int baseline = screen_y + line_h - 4 * base_scale;
                    if (cfg->surf->c1) {
                        latex_render_canvas1(box, cur_x, baseline, cfg->surf->c1, 1);
                    }
                    if (cfg->surf->aa_fb) {
                        latex_render_gray8(box, cur_x, baseline, cfg->surf->aa_fb,
                                           cfg->surf->aa_stride, cfg->surf->w, cfg->surf->h,
                                           MD_RENDER_FG_GRAY8, MD_RENDER_BG_GRAY8);
                    }
                }
                cur_x += math_w + 4 * base_scale;
            }
            continue;
        }

        const char *p = span.text;
        size_t span_remaining = span.len;

        while (span_remaining > 0 && *p) {
            while (span_remaining > 0 && *p == ' ') {
                p++;
                span_remaining--;
            }
            if (span_remaining == 0 || !*p) break;

            const char *word_start = p;
            size_t word_len = 0;
            bool ended_at_tsheg = false;
            while (span_remaining > 0 && *p && *p != ' ') {
                /* Tibetan tsheg (U+0F0B, UTF-8 E0 BC 8B) is a visible syllable
                 * separator where lines may break without adding extra space. */
                if (span_remaining >= 3 &&
                    (uint8_t)p[0] == 0xE0 && (uint8_t)p[1] == 0xBC && (uint8_t)p[2] == 0x8B) {
                    word_len += 3;
                    p += 3;
                    span_remaining -= 3;
                    /* Keep an immediately following shad (U+0F0D/U+0F0E) attached. */
                    if (span_remaining >= 3 && (uint8_t)p[0] == 0xE0 && (uint8_t)p[1] == 0xBC &&
                        ((uint8_t)p[2] == 0x8D || (uint8_t)p[2] == 0x8E)) {
                        continue;
                    }
                    if (span_remaining > 0 && *p != ' ') {
                        ended_at_tsheg = true;
                    }
                    break;
                }
                word_len++;
                p++;
                span_remaining--;
            }

            bool is_code_mono = ((span.style & MD_STYLE_CODE) != 0) &&
                                !(cfg->face && span_has_non_ascii(word_start, word_len));
            unsigned word_w = md_render_text_width(cfg, is_code_mono, word_start, word_len);
            unsigned space_w = md_render_text_width(cfg, is_code_mono, " ", 1);

            if ((int)word_w > max_w && max_w > 0) {
                if (cur_x > x0) {
                    cur_x = x0;
                    cur_y += line_h;
                }
                size_t fit = 0;
                unsigned fit_w = 0;
                while (fit < word_len) {
                    size_t next = fit + 1;
                    while (next < word_len && ((uint8_t)word_start[next] & 0xC0u) == 0x80u) {
                        next++;
                    }
                    unsigned w_try = md_render_text_width(cfg, is_code_mono, word_start, next);
                    if (fit > 0 && (int)w_try > max_w) break;
                    fit = next;
                    fit_w = w_try;
                }
                if (fit < word_len) {
                    size_t rem = word_len - fit;
                    p -= rem;
                    span_remaining += rem;
                    word_len = fit;
                    word_w = fit_w;
                    ended_at_tsheg = true;
                }
            }

            if (cur_x + (int)word_w > x0 + max_w && cur_x > x0) {
                cur_x = x0;
                cur_y += line_h;
            }

            int screen_y = cur_y - cfg->scroll_y;
            if (!cfg->measure_only && cfg->surf &&
                screen_y + line_h >= 0 && screen_y < cfg->win_h) {
                if (is_code_mono) {
                    md_render_fill(cfg, cur_x - 2, screen_y + 1,
                                   cur_x + (int)word_w + 1, screen_y + line_h - 3,
                                   236, CANVAS1_GREY);
                    md_render_mono_text(cfg, cur_x, screen_y + 1,
                                        word_start, (uint32_t)word_len, (int)word_len);
                } else {
                    bool bold = ((span.style | extra_style) & MD_STYLE_BOLD) != 0;
                    bool italic = ((span.style | extra_style) & MD_STYLE_ITALIC) != 0;
                    md_render_serif_text(cfg, cur_x, screen_y,
                                         word_start, (uint32_t)word_len, bold, italic);
                    if (is_link) {
                        md_render_hline(cfg, cur_x, cur_x + (int)word_w,
                                        screen_y + line_h - 2,
                                        MD_RENDER_LINK_LINE_GRAY8, CANVAS1_BLACK);
                    }
                }

                if (is_link && cfg->on_link) {
                    cfg->on_link(cfg->link_user,
                                 (int16_t)cur_x, (int16_t)screen_y,
                                 (int16_t)(cur_x + (int)word_w), (int16_t)(screen_y + line_h),
                                 link_num, target_url);
                }
            }
            cur_x += (int)word_w + (ended_at_tsheg ? 0 : (int)space_w);
        }
    }

    cur_y += line_h;
    *inout_doc_y = cur_y;
    return cur_y;
}

void md_render_display_math(const md_render_cfg_t *cfg, const char *expr,
                            int *inout_doc_y) {
    if (!cfg || !expr || !*expr) return;
    int base_scale = cfg->math_scale > 0 ? cfg->math_scale : (cfg->is_hidpi ? 2 : 1);
#if (defined(__riscv) && (__riscv_xlen == 64))
    const uint32_t arena_pages = 4u;
#else
    const uint32_t arena_pages = cfg->is_hidpi ? 4u : 2u;
#endif
    uint8_t fallback[2048];
    uint8_t *heap_arena = md_alloc_pages(arena_pages);
    uint8_t *arena_buf = heap_arena ? heap_arena : fallback;
    size_t arena_sz = heap_arena ? (size_t)arena_pages * 4096u : sizeof(fallback);

    math_arena_t arena;
    math_arena_init(&arena, arena_buf, arena_sz);
    math_box_t *box = latex_parse(expr, STYLE_DISPLAY, &arena);
    if (box) {
        latex_layout(box, base_scale);
        int math_w = box->w;
        int total_h = box->h + box->d + 16 * base_scale;
        int cx = cfg->margin_x + (cfg->max_w - math_w) / 2;
        if (cx < cfg->margin_x) cx = cfg->margin_x;

        int my = *inout_doc_y - cfg->scroll_y;
        if (!cfg->measure_only && cfg->surf &&
            my + total_h >= 0 && my < cfg->win_h) {
            int baseline = my + box->h + 8 * base_scale;
            if (cfg->surf->c1) {
                latex_render_canvas1(box, cx, baseline, cfg->surf->c1, 1);
            }
            if (cfg->surf->aa_fb) {
                latex_render_gray8(box, cx, baseline, cfg->surf->aa_fb,
                                   cfg->surf->aa_stride, cfg->surf->w, cfg->surf->h,
                                   MD_RENDER_FG_GRAY8, MD_RENDER_BG_GRAY8);
            }
        }
        *inout_doc_y += total_h;
    } else {
        int line_len = (int)strlen(expr);
        int cw = md_render_mono_cell_w(cfg);
        int txt_w = line_len * cw;
        int cx = cfg->margin_x + (cfg->max_w - txt_w) / 2;
        if (cx < cfg->margin_x) cx = cfg->margin_x;
        int screen_y = *inout_doc_y - cfg->scroll_y;
        if (!cfg->measure_only && cfg->surf &&
            screen_y + cfg->line_h >= 0 && screen_y < cfg->win_h) {
            md_render_fill(cfg, cx - 8, screen_y - 2, cx + txt_w + 8,
                           screen_y + cfg->line_h, 244, CANVAS1_GREY);
            md_render_mono_text(cfg, cx, screen_y, expr, (uint32_t)line_len, cfg->max_w / cw);
        }
        *inout_doc_y += cfg->line_h + 8;
    }
    if (heap_arena) md_free_pages(heap_arena, arena_pages);
}

void md_render_line(const md_render_cfg_t *cfg, const md_line_t *md,
                    const char *raw_line, int *inout_doc_y, int *inout_link_idx) {
    if (!cfg || !md || !inout_doc_y) return;
    int local_link = 0;
    if (!inout_link_idx) inout_link_idx = &local_link;

    int margin_x = cfg->margin_x;
    int max_w = cfg->max_w;
    int line_h = cfg->line_h;
    int scroll_y = cfg->scroll_y;
    int h = cfg->win_h;
    int screen_y = *inout_doc_y - scroll_y;
    bool draw = !cfg->measure_only && cfg->surf != NULL;

    switch (md->type) {
    case MD_LINE_H1: {
        int h1_line_h = line_h + (cfg->is_hidpi ? 6 : 4);
        md_render_wrapped_spans(cfg, margin_x, max_w, md->text, h1_line_h,
                                MD_STYLE_BOLD, inout_doc_y, inout_link_idx);
        int rule_sy = *inout_doc_y - scroll_y - (cfg->is_hidpi ? 6 : 3);
        if (draw && rule_sy >= 0 && rule_sy < h) {
            md_render_hline(cfg, margin_x, margin_x + max_w, rule_sy,
                            MD_RENDER_RULE_GRAY8, CANVAS1_BLACK);
        }
        *inout_doc_y += (cfg->is_hidpi ? 8 : 4);
        break;
    }

    case MD_LINE_H2: {
        int h2_line_h = line_h + (cfg->is_hidpi ? 4 : 2);
        md_render_wrapped_spans(cfg, margin_x, max_w, md->text, h2_line_h,
                                MD_STYLE_BOLD, inout_doc_y, inout_link_idx);
        *inout_doc_y += (cfg->is_hidpi ? 8 : 4);
        break;
    }

    case MD_LINE_H3:
        md_render_wrapped_spans(cfg, margin_x, max_w, md->text, line_h,
                                MD_STYLE_BOLD, inout_doc_y, inout_link_idx);
        *inout_doc_y += (cfg->is_hidpi ? 6 : 4);
        break;

    case MD_LINE_H4:
        md_render_wrapped_spans(cfg, margin_x, max_w, md->text, line_h,
                                0, inout_doc_y, inout_link_idx);
        *inout_doc_y += (cfg->is_hidpi ? 4 : 2);
        break;

    case MD_LINE_BLANK:
        *inout_doc_y += cfg->is_hidpi ? 14 : 12;
        break;

    case MD_LINE_ULIST: {
        int indent_px = md->indent_level * 20;
        if (cfg->is_hidpi) {
            if (draw && screen_y + 30 >= 0 && screen_y < h) {
                md_render_fill(cfg, margin_x + indent_px + 8, screen_y + 12,
                               margin_x + indent_px + 14, screen_y + 18,
                               MD_RENDER_FG_GRAY8, CANVAS1_BLACK);
            }
            md_render_wrapped_spans(cfg, margin_x + indent_px + 24,
                                    max_w - indent_px - 24, md->text,
                                    line_h, 0, inout_doc_y, inout_link_idx);
        } else {
            if (draw && screen_y + 16 >= 0 && screen_y < h) {
                md_render_fill(cfg, margin_x + indent_px + 6, screen_y + 6,
                               margin_x + indent_px + 9, screen_y + 9,
                               MD_RENDER_FG_GRAY8, CANVAS1_BLACK);
            }
            md_render_wrapped_spans(cfg, margin_x + indent_px + 16,
                                    max_w - indent_px - 16, md->text,
                                    line_h, 0, inout_doc_y, inout_link_idx);
        }
        *inout_doc_y += 4;
        break;
    }

    case MD_LINE_OLIST: {
        int indent_px = md->indent_level * 20;
        char num_str[16];
        md_snprintf(num_str, sizeof(num_str), "%d.", md->order_num);
        int pfx_w = cfg->is_hidpi ? 32 : 20;
        if (draw && screen_y + line_h >= 0 && screen_y < h) {
            md_render_serif_text(cfg, margin_x + indent_px, screen_y,
                                 num_str, (uint32_t)strlen(num_str), true, false);
        }
        md_render_wrapped_spans(cfg, margin_x + indent_px + pfx_w,
                                max_w - indent_px - pfx_w, md->text,
                                line_h, 0, inout_doc_y, inout_link_idx);
        *inout_doc_y += 4;
        break;
    }

    case MD_LINE_QUOTE: {
        int q_start = *inout_doc_y;
        int q_pad = cfg->is_hidpi ? 24 : 16;
        md_render_wrapped_spans(cfg, margin_x + q_pad, max_w - q_pad,
                                md->text, line_h, MD_STYLE_ITALIC,
                                inout_doc_y, inout_link_idx);
        int q_h = *inout_doc_y - q_start;
        int q_sy = q_start - scroll_y;
        if (draw && q_sy + q_h >= 0 && q_sy < h) {
            if (cfg->is_hidpi) {
                md_render_fill(cfg, margin_x + 6, q_sy, margin_x + 10, q_sy + q_h - 4,
                               MD_RENDER_QUOTE_BAR_GRAY8, CANVAS1_GREY);
            } else {
                md_render_fill(cfg, margin_x + 4, q_sy, margin_x + 6, q_sy + q_h - 2,
                               MD_RENDER_QUOTE_BAR_GRAY8, CANVAS1_GREY);
            }
        }
        *inout_doc_y += cfg->is_hidpi ? 10 : 6;
        break;
    }

    case MD_LINE_ALERT: {
        const char *badge = "NOTE";
        uint8_t bar_gray = 120;
        if (md->alert_type == MD_ALERT_TIP) { badge = "TIP"; bar_gray = 90; }
        else if (md->alert_type == MD_ALERT_WARNING) { badge = "WARNING"; bar_gray = 40; }
        else if (md->alert_type == MD_ALERT_IMPORTANT) { badge = "IMPORTANT"; bar_gray = 50; }
        else if (md->alert_type == MD_ALERT_CAUTION) { badge = "CAUTION"; bar_gray = 20; }

        int q_start = *inout_doc_y;
        char full_badge[32];
        md_snprintf(full_badge, sizeof(full_badge), "[%s]", badge);
        if (draw && screen_y + line_h >= 0 && screen_y < h) {
            md_render_serif_text(cfg, margin_x + 16, screen_y,
                                 full_badge, (uint32_t)strlen(full_badge), true, false);
        }
        *inout_doc_y += line_h;
        md_render_wrapped_spans(cfg, margin_x + 16, max_w - 16, md->text,
                                line_h, 0, inout_doc_y, inout_link_idx);
        int q_h = *inout_doc_y - q_start;
        int q_sy = q_start - scroll_y;
        if (draw && q_sy + q_h >= 0 && q_sy < h) {
            md_render_fill(cfg, margin_x + 4, q_sy, margin_x + 8, q_sy + q_h - 2,
                           bar_gray, CANVAS1_BLACK);
        }
        *inout_doc_y += 8;
        break;
    }

    case MD_LINE_HRULE:
        if (draw && screen_y + 12 >= 0 && screen_y < h) {
            md_render_hline(cfg, margin_x, margin_x + max_w, screen_y + 6,
                            MD_RENDER_RULE_GRAY8, CANVAS1_BLACK);
        }
        *inout_doc_y += 18;
        break;

    case MD_LINE_TABLE_HDR:
    case MD_LINE_TABLE_ROW: {
        const char *row_src = raw_line ? raw_line : md->text;
        char cells[MD_TABLE_MAX_COLS][MD_CELL_MAX];
        int cols = md_parse_table_cells(row_src, cells);
        if (cols > 0) {
            bool is_hdr = (md->type == MD_LINE_TABLE_HDR);
            uint16_t cell_style = is_hdr ? MD_STYLE_BOLD : 0;
            int cell_w = max_w / cols;
            int cell_inner_w = cell_w - 12;
            if (cell_inner_w < 16) cell_inner_w = 16;

            md_render_cfg_t mcfg = *cfg;
            mcfg.measure_only = true;
            int row_h = line_h + 4;
            int dummy_link = *inout_link_idx;
            for (int c = 0; c < cols; c++) {
                int cell_end_y = *inout_doc_y + 2;
                int cx = margin_x + c * cell_w + 6;
                md_render_wrapped_spans(&mcfg, cx, cell_inner_w, cells[c],
                                        line_h, cell_style,
                                        &cell_end_y, &dummy_link);
                int ch = (cell_end_y - *inout_doc_y) + 2;
                if (ch > row_h) row_h = ch;
            }

            if (draw && screen_y + row_h >= 0 && screen_y < h) {
                uint8_t bg_gray = is_hdr ? 238 : 250;
                md_render_fill(cfg, margin_x, screen_y, margin_x + max_w,
                               screen_y + row_h - 1, bg_gray, CANVAS1_GREY);
                for (int c = 0; c < cols; c++) {
                    int cell_y = *inout_doc_y + 2;
                    int cx = margin_x + c * cell_w + 6;
                    md_render_wrapped_spans(cfg, cx, cell_inner_w, cells[c],
                                            line_h, cell_style,
                                            &cell_y, inout_link_idx);
                    if (c > 0) {
                        md_render_fill(cfg, margin_x + c * cell_w, screen_y,
                                       margin_x + c * cell_w, screen_y + row_h - 1,
                                       210, CANVAS1_BLACK);
                    }
                }
                md_render_hline(cfg, margin_x, margin_x + max_w, screen_y + row_h - 1,
                                is_hdr ? MD_RENDER_RULE_GRAY8 : 210, CANVAS1_BLACK);
            } else {
                *inout_link_idx = dummy_link;
            }
            *inout_doc_y += row_h;
        }
        break;
    }

    case MD_LINE_TABLE_SEP:
        break;

    case MD_LINE_FOOTNOTE_DEF: {
        char badge[32];
        md_snprintf(badge, sizeof(badge), "[^%s] ", md->footnote_id);
        int pfx_w = cfg->is_hidpi ? 48 : 32;
        if (draw && screen_y + line_h >= 0 && screen_y < h) {
            md_render_serif_text(cfg, margin_x, screen_y, badge,
                                 (uint32_t)strlen(badge), true, false);
        }
        md_render_wrapped_spans(cfg, margin_x + pfx_w, max_w - pfx_w,
                                md->text, line_h, 0, inout_doc_y, inout_link_idx);
        *inout_doc_y += 6;
        break;
    }

    case MD_LINE_MATH_TEXT: {
        /* Single-line $$ ... $$ or \[ ... \] block */
        const char *s = md->text;
        while (*s == ' ' || *s == '\t') s++;
        if ((s[0] == '$' && s[1] == '$') || (s[0] == '\\' && s[1] == '[')) s += 2;
        size_t slen = strlen(s);
        while (slen > 0 && (s[slen - 1] == ' ' || s[slen - 1] == '\t')) slen--;
        if (slen >= 2 && ((s[slen - 2] == '$' && s[slen - 1] == '$') ||
                          (s[slen - 2] == '\\' && s[slen - 1] == ']'))) {
            slen -= 2;
        }
        char math_buf[1024];
        size_t copy_len = slen < sizeof(math_buf) - 1 ? slen : sizeof(math_buf) - 1;
        memcpy(math_buf, s, copy_len);
        math_buf[copy_len] = '\0';
        md_render_display_math(cfg, math_buf, inout_doc_y);
        break;
    }

    case MD_LINE_CODE_TOGGLE:
        *inout_doc_y += (cfg->face && (cfg->has_aa || (cfg->surf && cfg->surf->aa_fb)))
                            ? (line_h / 2)
                            : (cfg->is_hidpi ? 16 : 8);
        break;

    case MD_LINE_CODE_TEXT: {
        int cw = md_render_mono_cell_w(cfg);
        int pad_x = cfg->is_hidpi ? 16 : 12;
        int code_h = (cfg->face && (cfg->has_aa || (cfg->surf && cfg->surf->aa_fb)))
                         ? line_h
                         : (cfg->is_hidpi ? 34 : 16);
        if (draw && screen_y + code_h >= 0 && screen_y < h) {
            md_render_mono_text(cfg, margin_x + pad_x, screen_y,
                                md->text, (uint32_t)strlen(md->text),
                                (max_w - pad_x) / cw);
        }
        *inout_doc_y += code_h;
        break;
    }

    case MD_LINE_GEM_LINK: {
        (*inout_link_idx)++;
        int lnk_h = cfg->is_hidpi ? 36 : 18;
        int row_adv = cfg->is_hidpi ? 42 : 22;
        int rule_off = cfg->is_hidpi ? 33 : 16;
        if (draw && screen_y + (cfg->is_hidpi ? 36 : 20) >= 0 && screen_y < h) {
            if (cfg->on_link) {
                cfg->on_link(cfg->link_user,
                             (int16_t)margin_x, (int16_t)screen_y,
                             (int16_t)(margin_x + max_w), (int16_t)(screen_y + lnk_h),
                             *inout_link_idx, md->url);
            }
            char prefix[16];
            md_snprintf(prefix, sizeof(prefix), "[%d] ", *inout_link_idx);
            int px_w = md_render_serif_text(cfg, margin_x, screen_y,
                                            prefix, (uint32_t)strlen(prefix), true, false);
            const char *lbl = md->label[0] ? md->label : md->url;
            int lbl_w = md_render_serif_text(cfg, margin_x + px_w, screen_y,
                                             lbl, (uint32_t)strlen(lbl), true, false);
            md_render_hline(cfg, margin_x + px_w, margin_x + px_w + lbl_w,
                            screen_y + rule_off, MD_RENDER_LINK_LINE_GRAY8, CANVAS1_BLACK);
        }
        *inout_doc_y += row_adv;
        break;
    }

    case MD_LINE_TOC:
        *inout_doc_y += 8;
        break;

    case MD_LINE_TEXT:
    default:
        md_render_wrapped_spans(cfg, margin_x, max_w, md->text, line_h,
                                0, inout_doc_y, inout_link_idx);
        *inout_doc_y += 4;
        break;
    }
}

int md_render_block(const md_render_cfg_t *cfg, const char *buf, size_t len,
                    int *inout_doc_y, int *inout_link_idx) {
    if (!cfg || !buf || !inout_doc_y) return 0;
    int local_link = 0;
    if (!inout_link_idx) inout_link_idx = &local_link;
    int start_y = *inout_doc_y;

    bool in_code = false;
    bool in_math = false;
    bool in_math_accum = false;
    char math_buf[1024];
    size_t math_len = 0;
    math_buf[0] = '\0';

    bool table_seen_sep = false;
    char pending_row[MD_LINE_MAX];
    bool has_pending_row = false;

    size_t pos = 0;
    while (pos < len) {
        size_t nl = pos;
        while (nl < len && buf[nl] != '\n') nl++;
        size_t raw_len = nl - pos;
        while (raw_len > 0 && buf[pos + raw_len - 1] == '\r') raw_len--;

        char line_buf[MD_LINE_MAX];
        size_t copy = raw_len < sizeof(line_buf) - 1 ? raw_len : sizeof(line_buf) - 1;
        memcpy(line_buf, buf + pos, copy);
        line_buf[copy] = '\0';

        pos = (nl < len) ? nl + 1 : len;

        md_line_t md;
        if (!md_parse_line(line_buf, &in_code, &in_math, &md)) continue;

        /* Detect GFM table header: first TABLE_ROW followed immediately by TABLE_SEP. */
        if (has_pending_row) {
            if (md.type == MD_LINE_TABLE_SEP) {
                bool dummy_c = false, dummy_m = false;
                md_line_t hdr_md;
                if (md_parse_line(pending_row, &dummy_c, &dummy_m, &hdr_md)) {
                    hdr_md.type = MD_LINE_TABLE_HDR;
                    md_render_line(cfg, &hdr_md, pending_row, inout_doc_y, inout_link_idx);
                }
                has_pending_row = false;
                table_seen_sep = true;
                continue;
            }
            bool dummy_c = false, dummy_m = false;
            md_line_t prev_md;
            if (md_parse_line(pending_row, &dummy_c, &dummy_m, &prev_md)) {
                md_render_line(cfg, &prev_md, pending_row, inout_doc_y, inout_link_idx);
            }
            has_pending_row = false;
        }

        if (md.type == MD_LINE_TABLE_ROW && !table_seen_sep) {
            strncpy(pending_row, line_buf, sizeof(pending_row) - 1);
            pending_row[sizeof(pending_row) - 1] = '\0';
            has_pending_row = true;
            continue;
        }
        if (md.type != MD_LINE_TABLE_ROW && md.type != MD_LINE_TABLE_SEP) {
            table_seen_sep = false;
        }

        if (md.type == MD_LINE_MATH_TOGGLE) {
            if (!in_math_accum) {
                in_math_accum = true;
                math_len = 0;
                math_buf[0] = '\0';
                *inout_doc_y += 8;
            } else {
                if (math_len > 0) {
                    md_render_display_math(cfg, math_buf, inout_doc_y);
                }
                in_math_accum = false;
                math_len = 0;
                *inout_doc_y += 8;
            }
            continue;
        }
        if (md.type == MD_LINE_MATH_TEXT && in_math_accum) {
            size_t tlen = strlen(md.text);
            if (math_len + tlen + 2 < sizeof(math_buf)) {
                if (math_len > 0) math_buf[math_len++] = ' ';
                memcpy(math_buf + math_len, md.text, tlen);
                math_len += tlen;
                math_buf[math_len] = '\0';
            }
            continue;
        }

        md_render_line(cfg, &md, line_buf, inout_doc_y, inout_link_idx);
    }

    if (has_pending_row) {
        bool dummy_c = false, dummy_m = false;
        md_line_t prev_md;
        if (md_parse_line(pending_row, &dummy_c, &dummy_m, &prev_md)) {
            md_render_line(cfg, &prev_md, pending_row, inout_doc_y, inout_link_idx);
        }
    }
    if (in_math_accum && math_len > 0) {
        md_render_display_math(cfg, math_buf, inout_doc_y);
    }

    return *inout_doc_y - start_y;
}
