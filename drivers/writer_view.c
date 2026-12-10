/* drivers/writer_view.c — Obsidian-Style WYSIWYG Markdown Writer View
 *
 * Implements view_ops_t (g_writer_view) sharing md_render for rendered blocks
 * and providing a soft-wrapped raw monospace editor for the active block.
 * Single-task ownership: all mutations and draws run on the views task.
 */

#include "drivers/writer_view.h"
#include "drivers/lcdterm.h"
#include "drivers/md_render.h"
#include "drivers/ramscreen.h"
#include "drivers/screen.h"
#include "drivers/ugui.h"
#include "kernel/clipboard.h"
#include "kernel/console.h"
#include "kernel/keyseq.h"
#include "kernel/palloc.h"
#include "kernel/printk.h"
#include "kernel/settings.h"

#include <string.h>

#if WRITER_MAX_INSTANCES > 0

#if defined(LUGALOS_HOST_UI)
extern bool host_is_hidpi(void);
extern bool host_is_bilevel(void);
#define WRITER_IS_HIDPI    host_is_hidpi()
#define WRITER_MARGIN_X    (host_is_hidpi() ? 36 : 24)
#define WRITER_LINE_H_BASE (host_is_hidpi() ? 30 : 18)
#elif defined(CONFIG_FONT_HIDPI) || (defined(CONFIG_FONT_CELL_H) && (CONFIG_FONT_CELL_H == 32))
#define WRITER_IS_HIDPI    1
#define WRITER_MARGIN_X    36
#define WRITER_LINE_H_BASE 30
#else
#define WRITER_IS_HIDPI    0
#define WRITER_MARGIN_X    24
#define WRITER_LINE_H_BASE 18
#endif

enum {
    WID_SAVE = 1,
    WID_MODE = 2,
};

typedef struct {
    bool          active;
    writer_doc_t  doc;
    char          path[256];
    char          title[64];
    char          status[32];

    uint32_t      caret;
    uint32_t      sel_anchor;
    bool          has_sel;
    int           goal_x;

    int           active_block;
    writer_mode_t mode;

    int           scroll_y;
    int           total_h;
    int           win_w;
    int           win_h;
    bool          layout_valid;
    int           layout_w;
    int           layout_tsize;

    uint8_t      *aa_buf;
    uint32_t      aa_pages;
    uint32_t      aa_stride;
    int           aa_w;
    int           aa_h;

    ugui_ctx_t    ui_ctx;
} writer_state_t;

/* single task: views */
static writer_state_t s_writers[WRITER_MAX_INSTANCES] BULK_BSS;
/* single task: views */
static uint32_t s_writer_seq[WRITER_MAX_INSTANCES] BULK_BSS;

/* single task: views */
static struct {
    const ugui_face_t *face;
    int                line_h;
    int                size;
} s_wm BULK_BSS;

static void writer_metrics(void) {
    int fpx = settings_get("ui.font_size");
    int size = settings_get("ui.text_size");
    if (size < 0) size = 1;
    const ugui_face_t *f = (fpx >= 16) ? ugui_face_px(fpx) : NULL;
    if (!f) f = ugui_face(size);
    int base_h = WRITER_IS_HIDPI ? 32 : 16;
    s_wm.face = f;
    s_wm.size = f ? (f->h + (size << 8)) : size;
    s_wm.line_h = f ? (f->h * WRITER_LINE_H_BASE + base_h / 2) / base_h : WRITER_LINE_H_BASE;
}

static int writer_line_h(void) {
    return s_wm.line_h ? s_wm.line_h : WRITER_LINE_H_BASE;
}

static int writer_bar_h(void) {
    int sc = (int)CHROME_SCALE;
    return 24 * sc;
}

static canvas1_t *get_writer_canvas(uint8_t wid) {
    (void)wid;
    return ramscreen_get_reader_backing(wid);
}

static bool block_is_raw(const writer_state_t *ws, int bi) {
    if (ws->mode == WRITER_MODE_RAW) return true;
    if (ws->mode == WRITER_MODE_PREVIEW) return false;
    return bi == ws->active_block;
}

static int raw_cols_for_width(const md_render_cfg_t *cfg, int max_w) {
    int cw = md_render_mono_cell_w(cfg);
    if (cw <= 0) cw = 8;
    int cols = max_w / cw;
    return (cols < 8) ? 8 : cols;
}

/* Count soft-wrapped visual lines in [start, end) of doc->buf. */
static int count_raw_rows(const writer_doc_t *doc, uint32_t start, uint32_t end,
                          int cols, int *out_line_starts, int max_rows) {
    if (end > start && doc->buf[end - 1u] == '\n') {
        end--;
    }
    int rows = 0;
    uint32_t p = start;
    for (;;) {
        if (out_line_starts && rows < max_rows) {
            out_line_starts[rows] = (int)p;
        }
        rows++;
        int col = 0;
        while (p < end && doc->buf[p] != '\n') {
            uint32_t np = writer_utf8_next(doc, p);
            if (col >= cols) break;
            p = np;
            col++;
        }
        if (p < end && doc->buf[p] == '\n') {
            p++;
            continue;
        }
        if (p >= end) break;
    }
    return rows;
}

static int measure_raw_block(const writer_state_t *ws, const md_render_cfg_t *cfg,
                             int bi, int line_h) {
    const writer_block_t *b = &ws->doc.blocks[bi];
    int cols = raw_cols_for_width(cfg, cfg->max_w);
    int rows = count_raw_rows(&ws->doc, b->byte_start, b->byte_end, cols, NULL, 0);
    int pad = WRITER_IS_HIDPI ? 8 : 4;
    return rows * line_h + pad;
}

static void make_md_cfg(writer_state_t *ws, const ugui_surface_t *surf,
                        int w, int h, int scroll_y, bool measure_only,
                        md_render_cfg_t *out) {
    (void)ws;
    int margin_x = WRITER_MARGIN_X;
    int max_w = w - 2 * margin_x;
    if (max_w < 60) max_w = 60;

    out->surf = surf;
    out->face = s_wm.face;
    out->line_h = writer_line_h();
    out->math_scale = WRITER_IS_HIDPI ? 2 : 1;
    out->is_hidpi = WRITER_IS_HIDPI;
    out->margin_x = margin_x;
    out->max_w = max_w;
    out->scroll_y = scroll_y;
    out->win_h = h;
    out->measure_only = measure_only;
    out->on_link = NULL;
    out->link_user = NULL;
}

static void relayout_all(writer_state_t *ws, int w, int h, bool anchor_active) {
    writer_metrics();
    int sc = (int)CHROME_SCALE;
    int bar_h = writer_bar_h();
    int line_h = writer_line_h();

    int old_screen_y = 0;
    bool had_anchor = false;
    if (anchor_active && ws->layout_valid && ws->active_block >= 0 &&
        (uint32_t)ws->active_block < ws->doc.block_count) {
        old_screen_y = ws->doc.blocks[ws->active_block].y - ws->scroll_y;
        had_anchor = true;
    }

    md_render_cfg_t cfg;
    make_md_cfg(ws, NULL, w, h, 0, true, &cfg);

    int cur_y = bar_h + 12 * sc;
    for (uint32_t i = 0; i < ws->doc.block_count; i++) {
        writer_block_t *b = &ws->doc.blocks[i];
        bool raw = block_is_raw(ws, (int)i);
        uint8_t want_mode = raw ? WBLK_MODE_RAW : WBLK_MODE_RENDERED;

        b->y = cur_y;
        if (b->dirty || b->rendered_mode != want_mode ||
            !ws->layout_valid || ws->layout_w != w || ws->layout_tsize != s_wm.size) {
            if (raw) {
                b->h = measure_raw_block(ws, &cfg, (int)i, line_h);
            } else if (b->type == WBLK_BLANK) {
                b->h = line_h;
            } else {
                int dy = cur_y;
                uint32_t blen = b->byte_end - b->byte_start;
                md_render_block(&cfg, ws->doc.buf + b->byte_start, blen, &dy, NULL);
                int bh = dy - cur_y;
                b->h = (bh < line_h) ? line_h : bh;
            }
            b->rendered_mode = want_mode;
            b->dirty = 0;
        }
        cur_y += b->h;
    }

    ws->total_h = cur_y + 24 * sc;
    ws->layout_valid = true;
    ws->layout_w = w;
    ws->layout_tsize = s_wm.size;

    if (had_anchor && ws->active_block >= 0 &&
        (uint32_t)ws->active_block < ws->doc.block_count) {
        int new_y = ws->doc.blocks[ws->active_block].y;
        ws->scroll_y = new_y - old_screen_y;
    }

    int max_scroll = ws->total_h - h;
    if (max_scroll < 0) max_scroll = 0;
    if (ws->scroll_y < 0) ws->scroll_y = 0;
    if (ws->scroll_y > max_scroll) ws->scroll_y = max_scroll;
}

/* Compute caret (doc_x, doc_y) inside its raw block. */
static void caret_doc_pos(writer_state_t *ws, const md_render_cfg_t *cfg,
                          int *out_x, int *out_y) {
    int bi = writer_doc_block_at(&ws->doc, ws->caret);
    if (bi < 0) {
        *out_x = cfg->margin_x;
        *out_y = writer_bar_h() + 12 * (int)CHROME_SCALE;
        return;
    }
    const writer_block_t *b = &ws->doc.blocks[bi];
    int cols = raw_cols_for_width(cfg, cfg->max_w);
    int cw = md_render_mono_cell_w(cfg);
    if (cw <= 0) cw = 8;
    int line_h = writer_line_h();
    int pad_top = WRITER_IS_HIDPI ? 4 : 2;

    uint32_t end = b->byte_end;
    if (end > b->byte_start && ws->doc.buf[end - 1u] == '\n') end--;

    uint32_t p = b->byte_start;
    int row = 0;
    int col = 0;
    while (p < ws->caret && p < end) {
        if (ws->doc.buf[p] == '\n') {
            p++;
            row++;
            col = 0;
            continue;
        }
        if (col >= cols) {
            row++;
            col = 0;
        }
        p = writer_utf8_next(&ws->doc, p);
        col++;
    }
    *out_x = cfg->margin_x + col * cw;
    *out_y = b->y + pad_top + row * line_h;
}

static void ensure_caret_visible(writer_state_t *ws) {
    if (ws->win_w <= 0 || ws->win_h <= 0) return;
    if (!ws->layout_valid) relayout_all(ws, ws->win_w, ws->win_h, false);

    md_render_cfg_t cfg;
    make_md_cfg(ws, NULL, ws->win_w, ws->win_h, 0, true, &cfg);
    int cx = 0, cy = 0;
    caret_doc_pos(ws, &cfg, &cx, &cy);

    int bar_h = writer_bar_h();
    int line_h = writer_line_h();
    int top_vis = ws->scroll_y + bar_h + 4;
    int bot_vis = ws->scroll_y + ws->win_h - line_h - 4;
    if (cy < top_vis) {
        ws->scroll_y = cy - bar_h - 4;
    } else if (cy > bot_vis) {
        ws->scroll_y = cy - ws->win_h + line_h + 4;
    }
    int max_scroll = ws->total_h - ws->win_h;
    if (max_scroll < 0) max_scroll = 0;
    if (ws->scroll_y < 0) ws->scroll_y = 0;
    if (ws->scroll_y > max_scroll) ws->scroll_y = max_scroll;
}

static void draw_raw_block(writer_state_t *ws, const md_render_cfg_t *cfg,
                           int bi, int clip_y0, int clip_y1) {
    const writer_block_t *b = &ws->doc.blocks[bi];
    int sc = (int)CHROME_SCALE;
    int line_h = writer_line_h();
    int cols = raw_cols_for_width(cfg, cfg->max_w);
    int cw = md_render_mono_cell_w(cfg);
    if (cw <= 0) cw = 8;
    int pad_top = WRITER_IS_HIDPI ? 4 : 2;

    int sy0 = b->y - cfg->scroll_y;
    int sy1 = sy0 + b->h;
    if (sy1 <= clip_y0 || sy0 >= clip_y1) return;

    /* Active block subtle tint + left gutter bar */
    if (bi == ws->active_block) {
        int gx = cfg->margin_x - 8 * sc;
        if (gx < 2) gx = 2;
        md_render_fill(cfg, gx, sy0, gx + 3 * sc, sy1 - 2, 120u, 1u);
    }

    uint32_t sel_lo = 0, sel_hi = 0;
    if (ws->has_sel) {
        sel_lo = (ws->sel_anchor < ws->caret) ? ws->sel_anchor : ws->caret;
        sel_hi = (ws->sel_anchor > ws->caret) ? ws->sel_anchor : ws->caret;
    }

    uint32_t end = b->byte_end;
    if (end > b->byte_start && ws->doc.buf[end - 1u] == '\n') end--;

    uint32_t p = b->byte_start;
    int row = 0;
    for (;;) {
        uint32_t row_start = p;
        int col = 0;
        while (p < end && ws->doc.buf[p] != '\n' && col < cols) {
            p = writer_utf8_next(&ws->doc, p);
            col++;
        }
        uint32_t row_end = p;

        int ry = sy0 + pad_top + row * line_h;
        if (ry + line_h > clip_y0 && ry < clip_y1) {
            /* Selection highlight on this visual row */
            if (ws->has_sel && sel_hi > sel_lo && sel_hi > row_start && sel_lo < row_end) {
                uint32_t s0 = (sel_lo > row_start) ? sel_lo : row_start;
                uint32_t s1 = (sel_hi < row_end) ? sel_hi : row_end;
                int c0 = 0, c1 = 0;
                for (uint32_t q = row_start; q < s0; q = writer_utf8_next(&ws->doc, q)) c0++;
                for (uint32_t q = row_start; q < s1; q = writer_utf8_next(&ws->doc, q)) c1++;
                if (c1 > c0) {
                    md_render_fill(cfg, cfg->margin_x + c0 * cw, ry,
                                   cfg->margin_x + c1 * cw, ry + line_h,
                                   215u, 2u);
                }
            }

            if (row_end > row_start) {
                md_render_mono_text(cfg, cfg->margin_x, ry,
                                    ws->doc.buf + row_start,
                                    row_end - row_start, cols);
            }

            /* Caret on this visual row */
            if (ws->caret >= row_start && ws->caret <= row_end) {
                /* Avoid double caret on exact soft-wrap boundary */
                bool on_next_wrap = (ws->caret == row_end && row_end < end &&
                                     ws->doc.buf[row_end] != '\n' && col == cols);
                if (!on_next_wrap) {
                    int ccol = 0;
                    for (uint32_t q = row_start; q < ws->caret; q = writer_utf8_next(&ws->doc, q)) {
                        ccol++;
                    }
                    int cx = cfg->margin_x + ccol * cw;
                    int cw_bar = WRITER_IS_HIDPI ? 2 : 1;
                    md_render_fill(cfg, cx, ry, cx + cw_bar, ry + line_h - 1,
                                   MD_RENDER_FG_GRAY8, 1u);
                }
            }
        }

        if (p < end && ws->doc.buf[p] == '\n') {
            p++;
            row++;
            continue;
        }
        if (p >= end) break;
        row++;
    }
}

static void draw_writer_action_bar(writer_state_t *ws, ugui_surface_t *rd, int w) {
    int sc = (int)CHROME_SCALE;
    int bar_h = writer_bar_h();
    int btn_h = 18 * sc;
    int btn_y = (bar_h - btn_h) / 2;

    ugui_rect_t bar = { 0, 0, (int16_t)w, (int16_t)bar_h };
    ugui_fill(rd, bar, 240u, 0u);
    ugui_hline(rd, 0, w - 1, bar_h - 1, 1, 140u, 1u);

    int rx = w - 6 * sc;
    const char *mode_lbl = (ws->mode == WRITER_MODE_LIVE) ? "Live" :
                           (ws->mode == WRITER_MODE_RAW)  ? "Raw" : "View";
    int mode_w = 46 * sc;
    rx -= mode_w;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)rx, (int16_t)btn_y, (int16_t)mode_w, (int16_t)btn_h },
                        mode_lbl, WID_MODE, false);

    rx -= 4 * sc;
    int save_w = 48 * sc;
    rx -= save_w;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)rx, (int16_t)btn_y, (int16_t)save_w, (int16_t)btn_h },
                        writer_doc_is_dirty(&ws->doc) ? "Save*" : "Save",
                        WID_SAVE, writer_doc_is_dirty(&ws->doc));

    char hdr[96];
    ksnprintf(hdr, sizeof(hdr), "%s%s%s%s",
              ws->title[0] ? ws->title : "untitled.md",
              writer_doc_is_dirty(&ws->doc) ? " *" : "",
              ws->status[0] ? "  [" : "",
              ws->status[0] ? ws->status : "");
    if (ws->status[0]) {
        size_t hl = strlen(hdr);
        if (hl + 2u < sizeof(hdr)) {
            hdr[hl] = ']';
            hdr[hl + 1u] = '\0';
        }
    }

    int tx = 8 * sc;
    int ty = (bar_h - ugui_mono_cell_h(rd)) / 2;
    if (ty < 2) ty = 2;
    ugui_text_mono(rd, tx, ty, hdr, (uint32_t)strlen(hdr), false, false);
}

static void writer_draw_band(uint8_t wid, const canvas1_t *c, int w, int full_h,
                             int clip_y0, int clip_y1) {
    if (wid >= WRITER_MAX_INSTANCES || !c || w <= 0 || full_h <= 0) return;
    writer_state_t *ws = &s_writers[wid];
    if (!ws->active) return;

    int bar_h = writer_bar_h();
    if (clip_y0 < 0) clip_y0 = 0;
    if (clip_y1 > full_h) clip_y1 = full_h;
    if (clip_y0 >= clip_y1) return;

    bool full = (clip_y0 == 0 && clip_y1 == full_h);
    if (!ws->layout_valid || ws->layout_w != w) {
        relayout_all(ws, w, full_h, false);
        full = true;
        clip_y0 = 0;
        clip_y1 = full_h;
    }

    if (full) ugui_begin(&ws->ui_ctx);

    ugui_surface_t rd = {
        .c1 = c,
        .aa_fb = ws->aa_buf,
        .aa_stride = ws->aa_stride,
        .w = w,
        .h = full_h,
        .scale = (int)CHROME_SCALE,
    };

    md_render_cfg_t cfg;
    make_md_cfg(ws, &rd, w, full_h, ws->scroll_y, false, &cfg);

    /* Clear the band to paper background */
    md_render_fill(&cfg, 0, clip_y0, w, clip_y1, MD_RENDER_BG_GRAY8, 0u);

    int doc_clip0 = (clip_y0 < bar_h) ? bar_h : clip_y0;
    for (uint32_t i = 0; i < ws->doc.block_count; i++) {
        const writer_block_t *b = &ws->doc.blocks[i];
        int sy0 = b->y - ws->scroll_y;
        int sy1 = sy0 + b->h;
        if (sy1 <= doc_clip0) continue;
        if (sy0 >= clip_y1) break;

        if (block_is_raw(ws, (int)i)) {
            draw_raw_block(ws, &cfg, (int)i, doc_clip0, clip_y1);
        } else if (b->type != WBLK_BLANK) {
            int dy = b->y;
            uint32_t blen = b->byte_end - b->byte_start;
            md_render_block(&cfg, ws->doc.buf + b->byte_start, blen, &dy, NULL);
        }
    }

    int sc = (int)CHROME_SCALE;
    if (ws->total_h > full_h) {
        int sb_w = 4 * sc;
        ugui_rect_t track = {
            .x = (int16_t)(w - sb_w - 2 * sc),
            .y = (int16_t)bar_h,
            .w = (int16_t)sb_w,
            .h = (int16_t)(full_h - bar_h),
        };
        ugui_scrollbar(&rd, track, ws->scroll_y, ws->total_h, full_h);
    }

    if (clip_y0 < bar_h) {
        draw_writer_action_bar(ws, &rd, w);
    }

    s_writer_seq[wid]++;
}

void writer_draw(uint8_t wid, const canvas1_t *c, int w, int h) {
    writer_draw_band(wid, c, w, h, 0, h);
}

static void writer_redraw(uint8_t wid, int clip_y0, int clip_y1) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return;
    writer_state_t *ws = &s_writers[wid];
    canvas1_t *c = get_writer_canvas(wid);
    if (!c) return;
    int w = ws->win_w > 0 ? ws->win_w : (int)c->w;
    int h = ws->win_h > 0 ? ws->win_h : (int)c->h;
    writer_draw_band(wid, c, w, h, clip_y0, clip_y1);
}

static void writer_apply_edit(uint8_t wid, uint32_t pos, uint32_t del_len,
                              const char *ins, uint32_t ins_len,
                              uint32_t new_caret, bool coalescible) {
    writer_state_t *ws = &s_writers[wid];
    int old_bi = ws->active_block;
    int old_h = (old_bi >= 0 && (uint32_t)old_bi < ws->doc.block_count)
                ? ws->doc.blocks[old_bi].h : -1;
    uint32_t old_blocks = ws->doc.block_count;
    bool was_dirty = writer_doc_is_dirty(&ws->doc);

    if (!writer_doc_replace(&ws->doc, pos, del_len, ins, ins_len,
                            ws->caret, new_caret, coalescible)) {
        ksnprintf(ws->status, sizeof(ws->status), "Doc full");
        writer_redraw(wid, 0, ws->win_h);
        return;
    }

    ws->status[0] = '\0';
    ws->caret = writer_utf8_clamp(&ws->doc, new_caret);
    ws->has_sel = false;
    ws->active_block = writer_doc_block_at(&ws->doc, ws->caret);

    int w = ws->win_w > 0 ? ws->win_w : 800;
    int h = ws->win_h > 0 ? ws->win_h : 480;
    int old_scroll = ws->scroll_y;
    relayout_all(ws, w, h, true);
    ensure_caret_visible(ws);

    bool dirty_flipped = (was_dirty != writer_doc_is_dirty(&ws->doc));
    if (!dirty_flipped && ws->scroll_y == old_scroll &&
        ws->doc.block_count == old_blocks && ws->active_block == old_bi &&
        old_bi >= 0 && ws->doc.blocks[old_bi].h == old_h) {
        int y0 = ws->doc.blocks[old_bi].y - ws->scroll_y;
        int y1 = y0 + ws->doc.blocks[old_bi].h;
        writer_redraw(wid, y0, y1);
    } else {
        writer_redraw(wid, 0, h);
    }
}

static uint32_t hit_test_raw_block(const writer_state_t *ws, const md_render_cfg_t *cfg,
                                   int bi, int x, int y) {
    const writer_block_t *b = &ws->doc.blocks[bi];
    int cols = raw_cols_for_width(cfg, cfg->max_w);
    int cw = md_render_mono_cell_w(cfg);
    if (cw <= 0) cw = 8;
    int line_h = writer_line_h();
    int pad_top = WRITER_IS_HIDPI ? 4 : 2;

    int target_row = (y - (b->y + pad_top)) / line_h;
    if (target_row < 0) target_row = 0;
    int target_col = (x - cfg->margin_x + cw / 2) / cw;
    if (target_col < 0) target_col = 0;

    uint32_t end = b->byte_end;
    if (end > b->byte_start && ws->doc.buf[end - 1u] == '\n') end--;

    uint32_t p = b->byte_start;
    int row = 0;
    for (;;) {
        uint32_t row_start = p;
        int col = 0;
        while (p < end && ws->doc.buf[p] != '\n' && col < cols) {
            p = writer_utf8_next(&ws->doc, p);
            col++;
        }
        uint32_t row_end = p;

        if (row == target_row || p >= end) {
            uint32_t q = row_start;
            int c = 0;
            while (q < row_end && c < target_col) {
                q = writer_utf8_next(&ws->doc, q);
                c++;
            }
            return q;
        }

        if (p < end && ws->doc.buf[p] == '\n') p++;
        row++;
    }
}

static void move_caret_vertical(writer_state_t *ws, int dir, bool shift) {
    if (!ws->layout_valid && ws->win_w > 0 && ws->win_h > 0) {
        relayout_all(ws, ws->win_w, ws->win_h, false);
    }
    md_render_cfg_t cfg;
    make_md_cfg(ws, NULL, ws->win_w > 0 ? ws->win_w : 800,
                ws->win_h > 0 ? ws->win_h : 480, 0, true, &cfg);

    int cx = 0, cy = 0;
    caret_doc_pos(ws, &cfg, &cx, &cy);
    if (ws->goal_x < 0) ws->goal_x = cx;

    int bi = writer_doc_block_at(&ws->doc, ws->caret);
    if (bi < 0) return;

    int line_h = writer_line_h();
    int target_y = cy + dir * line_h;
    const writer_block_t *b = &ws->doc.blocks[bi];
    int pad_top = WRITER_IS_HIDPI ? 4 : 2;

    uint32_t next_pos = ws->caret;
    if (target_y < b->y + pad_top) {
        if (bi > 0) {
            int pbi = bi - 1;
            const writer_block_t *pb = &ws->doc.blocks[pbi];
            int cols = raw_cols_for_width(&cfg, cfg.max_w);
            int rows = count_raw_rows(&ws->doc, pb->byte_start, pb->byte_end, cols, NULL, 0);
            int fake_y = pb->y + pad_top + (rows - 1) * line_h;
            next_pos = hit_test_raw_block(ws, &cfg, pbi, ws->goal_x, fake_y);
        } else {
            next_pos = 0;
        }
    } else if (target_y >= b->y + b->h) {
        if ((uint32_t)(bi + 1) < ws->doc.block_count) {
            int nbi = bi + 1;
            const writer_block_t *nb = &ws->doc.blocks[nbi];
            next_pos = hit_test_raw_block(ws, &cfg, nbi, ws->goal_x, nb->y + pad_top);
        } else {
            next_pos = ws->doc.len;
        }
    } else {
        next_pos = hit_test_raw_block(ws, &cfg, bi, ws->goal_x, target_y);
    }

    if (shift) {
        if (!ws->has_sel) {
            ws->sel_anchor = ws->caret;
            ws->has_sel = true;
        }
    } else {
        ws->has_sel = false;
    }
    ws->caret = writer_utf8_clamp(&ws->doc, next_pos);
}

static void save_doc(uint8_t wid) {
    writer_state_t *ws = &s_writers[wid];
    if (!ws->path[0]) {
        ksnprintf(ws->status, sizeof(ws->status), "No path");
        writer_redraw(wid, 0, writer_bar_h());
        return;
    }
    if (writer_doc_save_file(&ws->doc, ws->path)) {
        ksnprintf(ws->status, sizeof(ws->status), "Saved");
    } else {
        ksnprintf(ws->status, sizeof(ws->status), "Save failed");
    }
    writer_redraw(wid, 0, writer_bar_h());
}

void writer_set_mode(uint8_t wid, writer_mode_t mode) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return;
    writer_state_t *ws = &s_writers[wid];
    ws->mode = mode;
    if (mode == WRITER_MODE_LIVE && ws->active_block < 0) {
        ws->active_block = writer_doc_block_at(&ws->doc, ws->caret);
    }
    if (ws->win_w > 0 && ws->win_h > 0) {
        relayout_all(ws, ws->win_w, ws->win_h, true);
        writer_redraw(wid, 0, ws->win_h);
    }
}

static void writer_key(uint8_t wid, uint32_t key, uint8_t mods) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return;
    writer_state_t *ws = &s_writers[wid];
    int old_active = ws->active_block;
    bool ctrl = (mods & (KMOD_CTRL | KMOD_SUPER)) != 0;
    bool shift = (mods & KMOD_SHIFT) != 0;

    if (ctrl) {
        uint32_t lc = (key >= 'A' && key <= 'Z') ? (key + 32u) : key;
        if (lc == 's') { save_doc(wid); return; }
        if (lc == 'z' && !shift) {
            uint32_t c = ws->caret;
            if (writer_doc_undo(&ws->doc, &c)) {
                ws->caret = writer_utf8_clamp(&ws->doc, c);
                ws->has_sel = false;
                ws->active_block = writer_doc_block_at(&ws->doc, ws->caret);
                relayout_all(ws, ws->win_w > 0 ? ws->win_w : 800,
                             ws->win_h > 0 ? ws->win_h : 480, true);
                ensure_caret_visible(ws);
                writer_redraw(wid, 0, ws->win_h);
            }
            return;
        }
        if (lc == 'y' || (lc == 'z' && shift)) {
            uint32_t c = ws->caret;
            if (writer_doc_redo(&ws->doc, &c)) {
                ws->caret = writer_utf8_clamp(&ws->doc, c);
                ws->has_sel = false;
                ws->active_block = writer_doc_block_at(&ws->doc, ws->caret);
                relayout_all(ws, ws->win_w > 0 ? ws->win_w : 800,
                             ws->win_h > 0 ? ws->win_h : 480, true);
                ensure_caret_visible(ws);
                writer_redraw(wid, 0, ws->win_h);
            }
            return;
        }
        if (lc == 'a') {
            ws->sel_anchor = 0;
            ws->caret = ws->doc.len;
            ws->has_sel = (ws->doc.len > 0);
            ws->active_block = writer_doc_block_at(&ws->doc, ws->caret);
            writer_redraw(wid, 0, ws->win_h);
            return;
        }
        if ((lc == 'c' || lc == 'x') && ws->has_sel) {
            uint32_t lo = (ws->sel_anchor < ws->caret) ? ws->sel_anchor : ws->caret;
            uint32_t hi = (ws->sel_anchor > ws->caret) ? ws->sel_anchor : ws->caret;
            uint32_t n = hi - lo;
            if (n > CLIPBOARD_MAX) n = CLIPBOARD_MAX;
            clipboard_set(ws->doc.buf + lo, n);
            if (lc == 'x' && hi > lo) {
                writer_apply_edit(wid, lo, hi - lo, NULL, 0, lo, false);
            }
            return;
        }
        if (lc == 'v') {
            uint32_t cn = 0;
            const char *cb = clipboard_data(&cn);
            if (cb && cn > 0) {
                uint32_t lo = ws->caret, del = 0;
                if (ws->has_sel) {
                    lo = (ws->sel_anchor < ws->caret) ? ws->sel_anchor : ws->caret;
                    uint32_t hi = (ws->sel_anchor > ws->caret) ? ws->sel_anchor : ws->caret;
                    del = hi - lo;
                }
                writer_apply_edit(wid, lo, del, cb, cn, lo + cn, false);
            }
            return;
        }
        if (key == KEY_LEFT) {
            if (!shift) ws->has_sel = false;
            else if (!ws->has_sel) { ws->sel_anchor = ws->caret; ws->has_sel = true; }
            ws->caret = writer_word_prev(&ws->doc, ws->caret);
            ws->goal_x = -1;
            goto nav_done;
        }
        if (key == KEY_RIGHT) {
            if (!shift) ws->has_sel = false;
            else if (!ws->has_sel) { ws->sel_anchor = ws->caret; ws->has_sel = true; }
            ws->caret = writer_word_next(&ws->doc, ws->caret);
            ws->goal_x = -1;
            goto nav_done;
        }
        if (key == KEY_HOME) {
            if (!shift) ws->has_sel = false;
            else if (!ws->has_sel) { ws->sel_anchor = ws->caret; ws->has_sel = true; }
            ws->caret = 0;
            ws->goal_x = -1;
            goto nav_done;
        }
        if (key == KEY_END) {
            if (!shift) ws->has_sel = false;
            else if (!ws->has_sel) { ws->sel_anchor = ws->caret; ws->has_sel = true; }
            ws->caret = ws->doc.len;
            ws->goal_x = -1;
            goto nav_done;
        }
        return;
    }

    /* Esc in Live mode collapses active block to rendered preview */
    if (key == 0x1Bu) {
        if (ws->mode == WRITER_MODE_LIVE && ws->active_block >= 0) {
            ws->active_block = -1;
            ws->has_sel = false;
            relayout_all(ws, ws->win_w > 0 ? ws->win_w : 800,
                         ws->win_h > 0 ? ws->win_h : 480, false);
            writer_redraw(wid, 0, ws->win_h);
        }
        return;
    }

    if (key == KEY_LEFT || key == KEY_RIGHT || key == KEY_UP || key == KEY_DOWN ||
        key == KEY_HOME || key == KEY_END || key == KEY_PGUP || key == KEY_PGDN) {
        if (ws->mode == WRITER_MODE_LIVE && ws->active_block < 0) {
            ws->active_block = writer_doc_block_at(&ws->doc, ws->caret);
        }
        if (key == KEY_UP) {
            move_caret_vertical(ws, -1, shift);
        } else if (key == KEY_DOWN) {
            move_caret_vertical(ws, 1, shift);
        } else if (key == KEY_PGUP || key == KEY_PGDN) {
            int step = (ws->win_h > 0 ? ws->win_h : 480) / writer_line_h();
            if (step < 2) step = 2;
            move_caret_vertical(ws, (key == KEY_PGUP) ? -(step - 1) : (step - 1), shift);
        } else {
            if (!shift) ws->has_sel = false;
            else if (!ws->has_sel) { ws->sel_anchor = ws->caret; ws->has_sel = true; }
            if (key == KEY_LEFT) ws->caret = writer_utf8_prev(&ws->doc, ws->caret);
            else if (key == KEY_RIGHT) ws->caret = writer_utf8_next(&ws->doc, ws->caret);
            else if (key == KEY_HOME) ws->caret = writer_line_start(&ws->doc, ws->caret);
            else if (key == KEY_END) ws->caret = writer_line_end(&ws->doc, ws->caret);
            ws->goal_x = -1;
        }
    nav_done:
        writer_doc_break_undo(&ws->doc);
        if (ws->mode == WRITER_MODE_LIVE) {
            ws->active_block = writer_doc_block_at(&ws->doc, ws->caret);
        }
        if (ws->active_block != old_active) {
            relayout_all(ws, ws->win_w > 0 ? ws->win_w : 800,
                         ws->win_h > 0 ? ws->win_h : 480, true);
        }
        ensure_caret_visible(ws);
        writer_redraw(wid, 0, ws->win_h);
        return;
    }

    if (ws->mode == WRITER_MODE_PREVIEW) return;

    if (key == '\b' || key == 0x7Fu) {
        if (ws->has_sel && ws->sel_anchor != ws->caret) {
            uint32_t lo = (ws->sel_anchor < ws->caret) ? ws->sel_anchor : ws->caret;
            uint32_t hi = (ws->sel_anchor > ws->caret) ? ws->sel_anchor : ws->caret;
            writer_apply_edit(wid, lo, hi - lo, NULL, 0, lo, false);
        } else if (ws->caret > 0) {
            uint32_t prev = writer_utf8_prev(&ws->doc, ws->caret);
            writer_apply_edit(wid, prev, ws->caret - prev, NULL, 0, prev, false);
        }
        ws->goal_x = -1;
        return;
    }

    if (key == KEY_DELETE) {
        if (ws->has_sel && ws->sel_anchor != ws->caret) {
            uint32_t lo = (ws->sel_anchor < ws->caret) ? ws->sel_anchor : ws->caret;
            uint32_t hi = (ws->sel_anchor > ws->caret) ? ws->sel_anchor : ws->caret;
            writer_apply_edit(wid, lo, hi - lo, NULL, 0, lo, false);
        } else if (ws->caret < ws->doc.len) {
            uint32_t next = writer_utf8_next(&ws->doc, ws->caret);
            writer_apply_edit(wid, ws->caret, next - ws->caret, NULL, 0, ws->caret, false);
        }
        ws->goal_x = -1;
        return;
    }

    if (key == '\r' || key == '\n') {
        uint32_t lo = ws->caret, del = 0;
        if (ws->has_sel) {
            lo = (ws->sel_anchor < ws->caret) ? ws->sel_anchor : ws->caret;
            uint32_t hi = (ws->sel_anchor > ws->caret) ? ws->sel_anchor : ws->caret;
            del = hi - lo;
        }
        writer_doc_break_undo(&ws->doc);
        writer_apply_edit(wid, lo, del, "\n", 1u, lo + 1u, false);
        ws->goal_x = -1;
        return;
    }

    if (key == '\t') {
        uint32_t lo = ws->caret, del = 0;
        if (ws->has_sel) {
            lo = (ws->sel_anchor < ws->caret) ? ws->sel_anchor : ws->caret;
            uint32_t hi = (ws->sel_anchor > ws->caret) ? ws->sel_anchor : ws->caret;
            del = hi - lo;
        }
        writer_apply_edit(wid, lo, del, "  ", 2u, lo + 2u, false);
        ws->goal_x = -1;
        return;
    }

    /* Printable ASCII or Unicode code point */
    if (key >= 0x20u && key < 0x110000u) {
        char utf8[4];
        uint32_t ulen = 0;
        if (key < 0x80u) {
            utf8[0] = (char)key;
            ulen = 1u;
        } else if (key < 0x800u) {
            utf8[0] = (char)(0xC0u | (key >> 6));
            utf8[1] = (char)(0x80u | (key & 0x3Fu));
            ulen = 2u;
        } else if (key < 0x10000u) {
            utf8[0] = (char)(0xE0u | (key >> 12));
            utf8[1] = (char)(0x80u | ((key >> 6) & 0x3Fu));
            utf8[2] = (char)(0x80u | (key & 0x3Fu));
            ulen = 3u;
        } else {
            utf8[0] = (char)(0xF0u | (key >> 18));
            utf8[1] = (char)(0x80u | ((key >> 12) & 0x3Fu));
            utf8[2] = (char)(0x80u | ((key >> 6) & 0x3Fu));
            utf8[3] = (char)(0x80u | (key & 0x3Fu));
            ulen = 4u;
        }
        uint32_t lo = ws->caret, del = 0;
        if (ws->has_sel) {
            lo = (ws->sel_anchor < ws->caret) ? ws->sel_anchor : ws->caret;
            uint32_t hi = (ws->sel_anchor > ws->caret) ? ws->sel_anchor : ws->caret;
            del = hi - lo;
        }
        writer_apply_edit(wid, lo, del, utf8, ulen, lo + ulen, del == 0);
        ws->goal_x = -1;
    }
}

static void writer_tap(uint8_t wid, int x, int y) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return;
    writer_state_t *ws = &s_writers[wid];

    int bar_h = writer_bar_h();
    if (y < bar_h) {
        int16_t idx = -1;
        uint16_t hit = ugui_hit_test(&ws->ui_ctx, x, y, &idx);
        if (hit == WID_SAVE) {
            save_doc(wid);
            return;
        }
        if (hit == WID_MODE) {
            writer_mode_t next = (ws->mode == WRITER_MODE_LIVE) ? WRITER_MODE_RAW :
                                 (ws->mode == WRITER_MODE_RAW)  ? WRITER_MODE_PREVIEW :
                                                                  WRITER_MODE_LIVE;
            writer_set_mode(wid, next);
            return;
        }
        return;
    }

    if (ws->mode == WRITER_MODE_PREVIEW) return;
    if (!ws->layout_valid && ws->win_w > 0 && ws->win_h > 0) {
        relayout_all(ws, ws->win_w, ws->win_h, false);
    }

    int doc_y = y + ws->scroll_y;
    int hit_bi = (int)ws->doc.block_count - 1;
    for (uint32_t i = 0; i < ws->doc.block_count; i++) {
        const writer_block_t *b = &ws->doc.blocks[i];
        if (doc_y < b->y + b->h) {
            hit_bi = (int)i;
            break;
        }
    }
    if (hit_bi < 0) return;

    int old_active = ws->active_block;
    ws->active_block = hit_bi;
    if (ws->active_block != old_active) {
        relayout_all(ws, ws->win_w > 0 ? ws->win_w : 800,
                     ws->win_h > 0 ? ws->win_h : 480, true);
    }

    md_render_cfg_t cfg;
    make_md_cfg(ws, NULL, ws->win_w > 0 ? ws->win_w : 800,
                ws->win_h > 0 ? ws->win_h : 480, 0, true, &cfg);
    ws->caret = writer_utf8_clamp(&ws->doc, hit_test_raw_block(ws, &cfg, hit_bi, x, doc_y));
    ws->has_sel = false;
    ws->goal_x = -1;
    writer_doc_break_undo(&ws->doc);
    writer_redraw(wid, 0, ws->win_h);
}

static void writer_scroll_by(uint8_t wid, int delta_y) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return;
    writer_state_t *ws = &s_writers[wid];
    int h = ws->win_h > 0 ? ws->win_h : 480;
    int max_scroll = ws->total_h - h;
    if (max_scroll < 0) max_scroll = 0;
    int ny = ws->scroll_y + delta_y;
    if (ny < 0) ny = 0;
    if (ny > max_scroll) ny = max_scroll;
    if (ny != ws->scroll_y) {
        ws->scroll_y = ny;
        writer_redraw(wid, 0, h);
    }
}

static void writer_view_event(uint8_t wid, const win_event_t *ev) {
    if (!ev || wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return;
    switch (ev->type) {
    case WIN_EV_POINTER_DOWN:
        if (ev->button == 1 && (ev->flags & WIN_EVF_PRESS)) {
            if (ugui_arm(&s_writers[wid].ui_ctx, ev->x, ev->y)) {
                writer_redraw(wid, 0, writer_bar_h());
            }
        }
        return;
    case WIN_EV_POINTER_UP:
        if (ev->button == 2) return;
        if (ev->flags & WIN_EVF_TAP) writer_tap(wid, ev->x, ev->y);
        else if (ev->flags & WIN_EVF_PRESS) {
            if (ugui_disarm(&s_writers[wid].ui_ctx)) {
                writer_redraw(wid, 0, writer_bar_h());
            }
        }
        return;
    case WIN_EV_POINTER_MOVE:
        if (ev->button == 0 && ugui_hover(&s_writers[wid].ui_ctx, ev->x, ev->y)) {
            writer_redraw(wid, 0, writer_bar_h());
        }
        return;
    case WIN_EV_DRAG:
        writer_scroll_by(wid, -ev->dy);
        return;
    case WIN_EV_SCROLL:
        if (ev->flags & WIN_EVF_WHEEL) {
            writer_scroll_by(wid, -(int)ev->dy * 3 * writer_line_h());
        } else {
            writer_scroll_by(wid, ev->dy > 0 ? -160 : 160);
        }
        return;
    case WIN_EV_KEY_DOWN:
        writer_key(wid, ev->key, ev->mods);
        return;
    case WIN_EV_SETTINGS:
        s_writers[wid].layout_valid = false;
        writer_redraw(wid, 0, s_writers[wid].win_h);
        return;
    default:
        return;
    }
}

static bool writer_instance_is_active(uint8_t wid) {
    return wid < WRITER_MAX_INSTANCES && s_writers[wid].active;
}

static void writer_view_resize(uint8_t wid, int w, int h) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active || w <= 0 || h <= 0) return;
    writer_state_t *ws = &s_writers[wid];
    ws->win_w = w;
    ws->win_h = h;
    ws->layout_valid = false;

#if WRITER_HAS_AA
#if defined(LUGALOS_HOST_UI)
    if (!host_is_bilevel()) {
#endif
    if (ws->aa_buf && (w > ws->aa_w || h > ws->aa_h)) {
        palloc_free(ws->aa_buf, ws->aa_pages);
        ws->aa_buf = NULL;
        ws->aa_pages = 0;
        ws->aa_w = 0;
        ws->aa_h = 0;
        ws->aa_stride = 0;
    }
    if (!ws->aa_buf) {
        uint32_t aa_w = (w > 1280) ? (uint32_t)w : 1280u;
        uint32_t aa_h = (h > 1280) ? (uint32_t)h : 1280u;
        uint32_t pages = (aa_w * aa_h + 4095u) / 4096u;
        ws->aa_buf = (uint8_t *)palloc_pages_bulk(pages);
        if (ws->aa_buf) {
            ws->aa_pages = pages;
            ws->aa_stride = aa_w;
            ws->aa_w = (int)aa_w;
            ws->aa_h = (int)aa_h;
        }
    }
#if defined(LUGALOS_HOST_UI)
    }
#endif
#endif

    relayout_all(ws, w, h, false);
    writer_redraw(wid, 0, h);
}

static uint8_t *writer_get_aa_backing(uint8_t wid, uint32_t *stride, int *w, int *h) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active || !s_writers[wid].aa_buf) {
        return NULL;
    }
    if (stride) *stride = s_writers[wid].aa_stride;
    if (w) *w = s_writers[wid].win_w;
    if (h) *h = s_writers[wid].win_h;
    return s_writers[wid].aa_buf;
}

uint32_t writer_get_seq(uint8_t wid) {
    if (wid >= WRITER_MAX_INSTANCES) return 0;
    return s_writer_seq[wid];
}

const char *writer_get_title_instance(uint8_t wid) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return "Writer";
    return s_writers[wid].title[0] ? s_writers[wid].title : "Writer";
}

void writer_init(void) {
    memset(s_writers, 0, sizeof(s_writers));
    memset(s_writer_seq, 0, sizeof(s_writer_seq));
}

bool writer_open_instance(uint8_t wid, const char *path) {
    if (wid >= WRITER_MAX_INSTANCES) return false;
    writer_close_instance(wid);

    writer_state_t *ws = &s_writers[wid];
    if (!writer_doc_init(&ws->doc)) return false;

    if (path && path[0]) {
        ksnprintf(ws->path, sizeof(ws->path), "%s", path);
        if (!writer_doc_load_file(&ws->doc, path)) {
            /* New file on disk if not found yet */
            writer_doc_load_mem(&ws->doc, "", 0);
        }
        const char *slash = strrchr(path, '/');
        const char *name = slash ? slash + 1 : path;
        ksnprintf(ws->title, sizeof(ws->title), "%s", name);
    } else {
        ws->path[0] = '\0';
        ksnprintf(ws->title, sizeof(ws->title), "untitled.md");
        writer_doc_load_mem(&ws->doc, "", 0);
    }

    ws->active = true;
    ws->caret = 0;
    ws->has_sel = false;
    ws->goal_x = -1;
    ws->active_block = 0;
    ws->mode = WRITER_MODE_LIVE;
    ws->scroll_y = 0;
    ws->layout_valid = false;
    ws->status[0] = '\0';
    return true;
}

bool writer_open(const char *path) {
    return writer_open_instance(0, path);
}

void writer_close_instance(uint8_t wid) {
    if (wid >= WRITER_MAX_INSTANCES) return;
    writer_state_t *ws = &s_writers[wid];
    writer_doc_free(&ws->doc);
    if (ws->aa_buf) {
        palloc_free(ws->aa_buf, ws->aa_pages);
        ws->aa_buf = NULL;
        ws->aa_pages = 0;
    }
    ws->active = false;
}

bool writer_is_active(void) {
    for (uint8_t i = 0; i < WRITER_MAX_INSTANCES; i++) {
        if (s_writers[i].active) return true;
    }
    return false;
}

const view_ops_t g_writer_view = {
    .name = "writer",
    .active = writer_instance_is_active,
    .event = writer_view_event,
    .captures = NULL,
    .resize = writer_view_resize,
    .close = writer_close_instance,
    .surface = writer_get_aa_backing,
    .seq = writer_get_seq,
};

#else /* WRITER_MAX_INSTANCES == 0 */

void writer_init(void) {}
bool writer_open(const char *path) { (void)path; return false; }
bool writer_open_instance(uint8_t wid, const char *path) { (void)wid; (void)path; return false; }
void writer_close_instance(uint8_t wid) { (void)wid; }
bool writer_is_active(void) { return false; }
void writer_draw(uint8_t wid, const canvas1_t *c, int w, int h) { (void)wid; (void)c; (void)w; (void)h; }
const char *writer_get_title_instance(uint8_t wid) { (void)wid; return "Writer"; }
uint32_t writer_get_seq(uint8_t wid) { (void)wid; return 0; }
void writer_set_mode(uint8_t wid, writer_mode_t mode) { (void)wid; (void)mode; }

const view_ops_t g_writer_view = {
    .name = "writer",
    .active = NULL,
    .event = NULL,
    .captures = NULL,
    .resize = NULL,
    .close = NULL,
    .surface = NULL,
    .seq = NULL,
};

#endif /* WRITER_MAX_INSTANCES > 0 */
