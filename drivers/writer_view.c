/* drivers/writer_view.c — Obsidian-Style WYSIWYG Markdown Writer View
 *
 * Implements view_ops_t (g_writer_view) sharing md_render for rendered blocks,
 * a soft-wrapped raw monospace editor for the active block, and a collapsible
 * directory-tree vault sidebar with quick-switcher and intra-vault links.
 * Single-task ownership: all mutations and draws run on the views task.
 */

#include "drivers/writer_view.h"
#include "drivers/writer_vault.h"
#include "drivers/file_dialog.h"
#include "drivers/lcdterm.h"
#include "drivers/md_render.h"
#include "drivers/ramscreen.h"
#include "drivers/screen.h"
#include "drivers/ugui.h"
#include "fs/vfs.h"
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
    WID_FILES = 1,
    WID_BACK,
    WID_FWD,
    WID_FIND,
    WID_SAVE,
    WID_MODE,
    WID_OPEN,

    WID_SIDEBAR_NEW_NOTE = 10,
    WID_SIDEBAR_NEW_DIR,
    WID_SIDEBAR_RENAME,
    WID_SIDEBAR_DELETE,
    WID_VAULT_ROW = 20,

    WID_MODAL_OK = 30,
    WID_MODAL_CANCEL,
    WID_MODAL_DISCARD,
    WID_MODAL_TEXT,
    WID_QS_ROW = 40,
    WID_FDIALOG_BASE = 100,
};

typedef enum {
    WMODAL_NONE = 0,
    WMODAL_UNSAVED,
    WMODAL_NEW_NOTE,
    WMODAL_NEW_FOLDER,
    WMODAL_RENAME,
    WMODAL_DELETE_CONFIRM,
    WMODAL_QUICK_SWITCH,
} writer_modal_t;

enum {
    WPEND_NONE = 0,
    WPEND_OPEN_PATH,
    WPEND_CLOSE,
    WPEND_HIST_BACK,
    WPEND_HIST_FWD,
};

#define WRITER_HIST_MAX  16
#define WRITER_LINKS_MAX 32

typedef struct {
    int16_t x0, y0, x1, y1;
    char    url[128];
} writer_link_box_t;

typedef struct {
    bool              active;
    writer_doc_t      doc;
    writer_vault_t    vault;
    char              path[256];
    char              title[64];
    char              status[32];

    uint32_t          caret;
    uint32_t          sel_anchor;
    bool              has_sel;
    int               goal_x;

    int               active_block;
    writer_mode_t     mode;

    int               scroll_y;
    int               total_h;
    int               win_w;
    int               win_h;
    bool              layout_valid;
    int               layout_w;
    int               layout_tsize;

    bool              sidebar_open;
    bool              sidebar_focus;
    int               sidebar_scroll;
    int               sidebar_sel;

    char              hist[WRITER_HIST_MAX][256];
    int               hist_len;
    int               hist_pos;

    writer_modal_t    modal;
    char              modal_buf[128];
    ugui_text_t       modal_tf;
    uint16_t          qs_matches[64];
    int               qs_count;
    int               qs_sel;
    int               qs_scroll;
    char              pending_path[256];
    uint8_t           pending_act;
    file_dialog_t     fdialog;

    writer_link_box_t links[WRITER_LINKS_MAX];
    int               link_count;

    uint8_t          *aa_buf;
    uint32_t          aa_pages;
    uint32_t          aa_stride;
    int               aa_w;
    int               aa_h;

    uint8_t           slot;
    bool              osk_want;
    ugui_ctx_t        ui_ctx;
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

static const char *find_last_slash(const char *s) {
    const char *last = NULL;
    for (; s && *s; s++) {
        if (*s == '/') last = s;
    }
    return last;
}

static char *find_last_slash_mut(char *s) {
    char *last = NULL;
    for (; s && *s; s++) {
        if (*s == '/') last = s;
    }
    return last;
}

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
    return 24 * (int)CHROME_SCALE;
}

static bool sidebar_is_docked(const writer_state_t *ws, int w) {
    (void)ws;
    return w >= (WRITER_IS_HIDPI ? 960 : 700);
}

static int sidebar_width(const writer_state_t *ws, int w) {
    int sc = (int)CHROME_SCALE;
    if (sidebar_is_docked(ws, w)) {
        int sw = 230 * sc;
        if (sw > w / 3) sw = w / 3;
        return sw;
    }
    int dw = 240 * sc;
    int maxw = (w * 3) / 4;
    return (dw > maxw) ? maxw : dw;
}

static int editor_x0(const writer_state_t *ws, int w) {
    if (ws->sidebar_open && sidebar_is_docked(ws, w)) {
        return sidebar_width(ws, w);
    }
    return 0;
}

static canvas1_t *get_writer_canvas(uint8_t wid) {
    uint8_t slot = (wid < WRITER_MAX_INSTANCES) ? s_writers[wid].slot : wid;
#if defined(LCDTERM_PRESENT) && !defined(LUGALOS_HOST_UI)
    canvas1_t *back = lcdterm_get_reader_backing(slot);
    if (back) return back;
#endif
    return ramscreen_get_reader_backing(slot);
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

static int count_raw_rows(const writer_doc_t *doc, uint32_t start, uint32_t end,
                          int cols, int *out_line_starts, int max_rows) {
    if (end > start && doc->buf[end - 1u] == '\n') end--;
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

static void writer_on_link(void *user, int16_t x0, int16_t y0,
                           int16_t x1, int16_t y1, int num, const char *url) {
    (void)num;
    writer_state_t *ws = (writer_state_t *)user;
    if (!ws || !url || !url[0] || ws->link_count >= WRITER_LINKS_MAX) return;
    writer_link_box_t *lb = &ws->links[ws->link_count++];
    lb->x0 = x0;
    lb->y0 = y0;
    lb->x1 = x1;
    lb->y1 = y1;
    ksnprintf(lb->url, sizeof(lb->url), "%s", url);
}

static int writer_math_scale(void) {
    if (s_wm.face) {
        int s = (s_wm.face->h + 8) / 16;
        return s > 1 ? s : 1;
    }
    return WRITER_IS_HIDPI ? 2 : 1;
}

static void make_md_cfg(writer_state_t *ws, const ugui_surface_t *surf,
                        int w, int h, int scroll_y, bool measure_only,
                        md_render_cfg_t *out) {
    int ex0 = editor_x0(ws, w);
    int margin_x = ex0 + WRITER_MARGIN_X;
    int max_w = (w - ex0) - 2 * WRITER_MARGIN_X;
    if (max_w < 60) max_w = 60;

    out->surf = surf;
    out->face = s_wm.face;
    out->line_h = writer_line_h();
    out->math_scale = writer_math_scale();
    out->is_hidpi = WRITER_IS_HIDPI;
    out->has_aa = (ws->aa_buf != NULL);
    out->margin_x = margin_x;
    out->max_w = max_w;
    out->scroll_y = scroll_y;
    out->win_h = h;
    out->measure_only = measure_only;
    out->on_link = measure_only ? NULL : writer_on_link;
    out->link_user = ws;
}

static void relayout_all(writer_state_t *ws, int w, int h, bool anchor_active) {
    writer_metrics();
    int sc = (int)CHROME_SCALE;
    int bar_h = writer_bar_h();
    int line_h = writer_line_h();

    int old_screen_y = 0;
    bool had_anchor = false;
    if (anchor_active && ws->layout_valid && ws->active_block >= 0 &&
        (uint32_t)ws->active_block < ws->doc.block_count &&
        ws->doc.blocks[ws->active_block].rendered_mode != WBLK_MODE_UNMEASURED) {
        old_screen_y = ws->doc.blocks[ws->active_block].y - ws->scroll_y;
        had_anchor = true;
    }

    md_render_cfg_t cfg;
    make_md_cfg(ws, NULL, w, h, 0, true, &cfg);

    int cur_y = bar_h + 12 * sc;
    int link_idx = 0;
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
                md_render_block(&cfg, ws->doc.buf + b->byte_start, blen, &dy, &link_idx);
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

            if (ws->caret >= row_start && ws->caret <= row_end) {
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

static void draw_vault_row_cb(const ugui_surface_t *s, ugui_ctx_t *ctx,
                              ugui_rect_t row, int index, void *user) {
    writer_state_t *ws = (writer_state_t *)user;
    if (!ws || index < 0 || (uint32_t)index >= ws->vault.vis_count) return;
    uint16_t ei = ws->vault.vis_map[index];
    const writer_vault_entry_t *e = &ws->vault.entries[ei];

    ugui_tree_node_t node = {
        .depth = e->depth,
        .is_dir = e->is_dir,
        .expanded = e->expanded,
        .icon_kind = e->is_dir
                         ? (e->expanded ? UGUI_TREE_ICON_FOLDER_OPEN : UGUI_TREE_ICON_FOLDER)
                         : UGUI_TREE_ICON_DOC,
    };
    writer_vault_row_tree_info(&ws->vault, index, &node.is_last, &node.anc_mask);

    char full[512];
    writer_vault_full_path(&ws->vault, (int)ei, full, sizeof(full));
    bool sel = (ws->sidebar_focus && ws->sidebar_sel >= 0)
                   ? ((int)ei == ws->sidebar_sel)
                   : (((int)ei == ws->sidebar_sel) || (ws->path[0] && strcmp(full, ws->path) == 0));
    ugui_tree_row(s, ctx, row, &node, e->name, WID_VAULT_ROW, (int16_t)index, sel);
}

static void draw_sidebar(writer_state_t *ws, ugui_surface_t *rd, int w, int h) {
    if (!ws->sidebar_open) return;
    int sc = (int)CHROME_SCALE;
    int bar_h = writer_bar_h();
    int sw = sidebar_width(ws, w);
    int row_h = 24 * sc;

    ugui_rect_t box = { 0, (int16_t)bar_h, (int16_t)(sw - 1), (int16_t)(h - bar_h) };
    ugui_fill(rd, box, 246u, CANVAS1_WHITE);
    ugui_vline(rd, sw - 1, bar_h, h - 1, 1, 140u, CANVAS1_BLACK);
    if (ws->sidebar_focus) {
        ugui_fill(rd, (ugui_rect_t){ 0, (int16_t)bar_h, (int16_t)(sw - 1), (int16_t)(2 * sc) },
                  UGUI_GRAY_INK, CANVAS1_BLACK);
        ugui_vline(rd, sw - 2 * sc, bar_h, h - 1, 2 * sc, UGUI_GRAY_INK, CANVAS1_BLACK);
    }

    /* Sidebar action strip */
    int hdr_h = 22 * sc;
    ugui_rect_t hdr = ugui_cut_top(&box, hdr_h);
    ugui_hline(rd, 0, sw - 1, hdr.y + hdr.h - 1, 1, 180u, CANVAS1_BLACK);
    int bw = (sw - 10 * sc) / 4;
    int bh = 16 * sc;
    int by = hdr.y + (hdr_h - bh) / 2;
    int bx = 4 * sc;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh },
                        "+&Note", WID_SIDEBAR_NEW_NOTE, false);
    bx += bw + 1 * sc;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh },
                        "+&Dir", WID_SIDEBAR_NEW_DIR, false);
    bx += bw + 1 * sc;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh },
                        "Ren", WID_SIDEBAR_RENAME, false);
    bx += bw + 1 * sc;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh },
                        "Del", WID_SIDEBAR_DELETE, false);

    int total_h = (int)ws->vault.vis_count * row_h;
    ugui_rect_t sb_track = { 0, 0, 0, 0 };
    if (total_h > box.h && box.w > 12 * sc) {
        sb_track = ugui_cut_right(&box, 5 * sc);
    }
    ugui_vlist(rd, &ws->ui_ctx, box, (int)ws->vault.vis_count, row_h,
               &ws->sidebar_scroll, draw_vault_row_cb, ws);
    if (sb_track.w > 0) {
        ugui_scrollbar(rd, sb_track, ws->sidebar_scroll, total_h, box.h);
    }
}

static void draw_qs_row_cb(const ugui_surface_t *s, ugui_ctx_t *ctx,
                           ugui_rect_t row, int index, void *user) {
    writer_state_t *ws = (writer_state_t *)user;
    if (!ws || index < 0 || index >= ws->qs_count) return;
    uint16_t ei = ws->qs_matches[index];
    const writer_vault_entry_t *e = &ws->vault.entries[ei];
    ugui_surface_t cs = ugui_clip(s, row);
    ugui_list_row(&cs, ctx, row, NULL, e->rel_path, NULL,
                  WID_QS_ROW, (int16_t)index, index == ws->qs_sel);
}

static void draw_modal_overlay(writer_state_t *ws, ugui_surface_t *rd, int w, int h) {
    if (ws->modal == WMODAL_NONE) return;
    int sc = (int)CHROME_SCALE;

    if (ws->modal == WMODAL_UNSAVED) {
        const char *btns[] = { "Save", "Discard", "Cancel" };
        ugui_dialog(rd, &ws->ui_ctx, "Unsaved Changes",
                    "Save changes before leaving this note?",
                    btns, 3, WID_MODAL_OK);
        return;
    }
    if (ws->modal == WMODAL_DELETE_CONFIRM) {
        const char *btns[] = { "Delete", "Cancel" };
        ugui_dialog(rd, &ws->ui_ctx, "Delete Item",
                    "Delete the selected note or empty folder?",
                    btns, 2, WID_MODAL_OK);
        return;
    }

    ugui_modal_begin(rd, &ws->ui_ctx);

    if (ws->modal == WMODAL_QUICK_SWITCH) {
        int mw = 360 * sc;
        if (mw > w - 24 * sc) mw = w - 24 * sc;
        int mh = 260 * sc;
        if (mh > h - 40 * sc) mh = h - 40 * sc;
        ugui_rect_t box = {
            (int16_t)((w - mw) / 2),
            (int16_t)(writer_bar_h() + 20 * sc),
            (int16_t)mw,
            (int16_t)mh,
        };
        ugui_box_shadow(rd, box, false);
        ugui_rect_t inner = ugui_inset(box, 10 * sc, 8 * sc);
        ugui_rect_t title_r = ugui_cut_top(&inner, 18 * sc);
        ugui_text_mono(rd, title_r.x, title_r.y, "Quick Switch (Ctrl+P)", 21, true, false);
        ugui_rect_t tf_r = ugui_cut_top(&inner, 24 * sc);
        ugui_textfield(rd, &ws->ui_ctx, tf_r, &ws->modal_tf, WID_MODAL_TEXT);
        ugui_set_focus(&ws->ui_ctx, WID_MODAL_TEXT, -1);
        ugui_cut_top(&inner, 4 * sc);
        ugui_vlist(rd, &ws->ui_ctx, inner, ws->qs_count, 20 * sc,
                   &ws->qs_scroll, draw_qs_row_cb, ws);
        return;
    }

    const char *mtitle = (ws->modal == WMODAL_NEW_NOTE)   ? "New Note" :
                         (ws->modal == WMODAL_NEW_FOLDER) ? "New Folder" : "Rename";
    int mw = 300 * sc;
    if (mw > w - 24 * sc) mw = w - 24 * sc;
    int mh = 104 * sc;
    ugui_rect_t box = {
        (int16_t)((w - mw) / 2),
        (int16_t)((h - mh) / 2),
        (int16_t)mw,
        (int16_t)mh,
    };
    ugui_box_shadow(rd, box, false);
    ugui_rect_t inner = ugui_inset(box, 12 * sc, 10 * sc);
    ugui_rect_t tr = ugui_cut_top(&inner, 18 * sc);
    ugui_text_mono(rd, tr.x, tr.y, mtitle, (uint32_t)strlen(mtitle), true, false);
    ugui_cut_top(&inner, 4 * sc);
    ugui_rect_t tfr = ugui_cut_top(&inner, 24 * sc);
    ugui_textfield(rd, &ws->ui_ctx, tfr, &ws->modal_tf, WID_MODAL_TEXT);
    ugui_set_focus(&ws->ui_ctx, WID_MODAL_TEXT, -1);

    int bw = 64 * sc;
    int bh = 22 * sc;
    int by = box.y + box.h - bh - 10 * sc;
    ugui_button(rd, &ws->ui_ctx,
                (ugui_rect_t){ (int16_t)(box.x + box.w - bw - 12 * sc), (int16_t)by, (int16_t)bw, (int16_t)bh },
                "OK", WID_MODAL_OK, false);
    ugui_button(rd, &ws->ui_ctx,
                (ugui_rect_t){ (int16_t)(box.x + box.w - 2 * bw - 20 * sc), (int16_t)by, (int16_t)bw, (int16_t)bh },
                "Cancel", WID_MODAL_CANCEL, false);
}

static void draw_writer_action_bar(writer_state_t *ws, ugui_surface_t *rd, int w) {
    int sc = (int)CHROME_SCALE;
    int bar_h = writer_bar_h();
    int btn_h = 18 * sc;
    int btn_y = (bar_h - btn_h) / 2;

    ugui_rect_t bar = { 0, 0, (int16_t)w, (int16_t)bar_h };
    ugui_fill(rd, bar, 240u, 0u);
    ugui_hline(rd, 0, w - 1, bar_h - 1, 1, 140u, 1u);
    ugui_slop_bounds(&ws->ui_ctx, bar);

    int lx = 6 * sc;
    int fw = 44 * sc;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)lx, (int16_t)btn_y, (int16_t)fw, (int16_t)btn_h },
                        "&Files", WID_FILES, ws->sidebar_open);
    lx += fw + 3 * sc;

    int ow = 44 * sc;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)lx, (int16_t)btn_y, (int16_t)ow, (int16_t)btn_h },
                        "&Open", WID_OPEN, file_dialog_is_open(&ws->fdialog));
    lx += ow + 3 * sc;

    int nw = 20 * sc;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)lx, (int16_t)btn_y, (int16_t)nw, (int16_t)btn_h },
                        "<", WID_BACK, false);
    lx += nw + 2 * sc;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)lx, (int16_t)btn_y, (int16_t)nw, (int16_t)btn_h },
                        ">", WID_FWD, false);
    lx += nw + 6 * sc;

    int rx = w - 6 * sc;
    const char *mode_lbl = (ws->mode == WRITER_MODE_LIVE) ? "&Live" :
                           (ws->mode == WRITER_MODE_RAW)  ? "&Raw" : "&View";
    int mode_w = 44 * sc;
    rx -= mode_w;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)rx, (int16_t)btn_y, (int16_t)mode_w, (int16_t)btn_h },
                        mode_lbl, WID_MODE, false);

    rx -= 3 * sc;
    int save_w = 48 * sc;
    rx -= save_w;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)rx, (int16_t)btn_y, (int16_t)save_w, (int16_t)btn_h },
                        writer_doc_is_dirty(&ws->doc) ? "&Save*" : "&Save",
                        WID_SAVE, writer_doc_is_dirty(&ws->doc));

    rx -= 3 * sc;
    int find_w = 42 * sc;
    rx -= find_w;
    ugui_toolbar_button(rd, &ws->ui_ctx,
                        (ugui_rect_t){ (int16_t)rx, (int16_t)btn_y, (int16_t)find_w, (int16_t)btn_h },
                        "F&ind", WID_FIND, ws->modal == WMODAL_QUICK_SWITCH);
    ugui_slop_bounds_end(&ws->ui_ctx);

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

    int title_w = rx - lx - 6 * sc;
    if (title_w > 0) {
        int ty = (bar_h - ugui_serif_line_h(rd)) / 2;
        if (ty < 0) ty = 0;
        ugui_surface_t ts = ugui_clip(rd, (ugui_rect_t){ (int16_t)lx, 0,
                                                         (int16_t)title_w, (int16_t)(bar_h - 1) });
        ugui_text_serif(&ts, lx, ty, hdr, (uint32_t)strlen(hdr), false, false, false);
    }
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

    if (full) {
        ugui_begin(&ws->ui_ctx);
        ws->link_count = 0;
    }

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

    int ex0 = editor_x0(ws, w);
    md_render_fill(&cfg, full ? 0 : ex0, clip_y0, w, clip_y1, MD_RENDER_BG_GRAY8, 0u);

    int doc_clip0 = (clip_y0 < bar_h) ? bar_h : clip_y0;
    int link_idx = 0;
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
            md_render_block(&cfg, ws->doc.buf + b->byte_start, blen, &dy, &link_idx);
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

    if (full && ws->sidebar_open) {
        draw_sidebar(ws, &rd, w, full_h);
    }
    if (clip_y0 < bar_h || full) {
        draw_writer_action_bar(ws, &rd, w);
    }
    if (full && ws->modal != WMODAL_NONE) {
        draw_modal_overlay(ws, &rd, w, full_h);
    }
    if (full && file_dialog_is_open(&ws->fdialog)) {
        file_dialog_draw(&ws->fdialog, &rd, &ws->ui_ctx, WID_FDIALOG_BASE);
    }
    if (full) {
        ugui_end(&rd, &ws->ui_ctx);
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
#if !defined(LUGALOS_HOST_UI)
    uint8_t req[2] = { 'W', ws->slot }, reply[SCREEN_REPLY_LEN];
    (void)console_canvas(req, 2, reply);
    bool want = ws->active &&
                ((!ws->sidebar_focus && !file_dialog_is_open(&ws->fdialog) &&
                  ws->mode != WRITER_MODE_PREVIEW && ws->active_block >= 0) ||
                 file_dialog_wants_osk(&ws->fdialog) ||
                 ws->modal == WMODAL_NEW_NOTE || ws->modal == WMODAL_NEW_FOLDER ||
                 ws->modal == WMODAL_RENAME || ws->modal == WMODAL_QUICK_SWITCH);
    if (want != ws->osk_want) {
        ws->osk_want = want;
        console_osk_for_view(RIBBON_WIN_WRITER, ws->slot, want);
    }
#endif
}

static void writer_redraw_sidebar(uint8_t wid) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return;
    writer_state_t *ws = &s_writers[wid];
    if (!ws->sidebar_open) {
        writer_redraw(wid, 0, ws->win_h);
        return;
    }
    canvas1_t *c = get_writer_canvas(wid);
    if (!c) return;
    int w = ws->win_w > 0 ? ws->win_w : (int)c->w;
    int h = ws->win_h > 0 ? ws->win_h : (int)c->h;
    ugui_begin(&ws->ui_ctx);
    ugui_surface_t rd = {
        .c1 = c,
        .aa_fb = ws->aa_buf,
        .aa_stride = ws->aa_stride,
        .w = w,
        .h = h,
        .scale = (int)CHROME_SCALE,
    };
    draw_sidebar(ws, &rd, w, h);
    draw_writer_action_bar(ws, &rd, w);
    ugui_end(&rd, &ws->ui_ctx);
    s_writer_seq[wid]++;
#if !defined(LUGALOS_HOST_UI)
    uint8_t req[2] = { 'W', ws->slot }, reply[SCREEN_REPLY_LEN];
    (void)console_canvas(req, 2, reply);
#endif
}

static void push_history(writer_state_t *ws, const char *path) {
    if (!path || !path[0]) return;
    if (ws->hist_pos >= 0 && ws->hist_pos < ws->hist_len &&
        strcmp(ws->hist[ws->hist_pos], path) == 0) {
        return;
    }
    int next = ws->hist_pos + 1;
    if (next >= WRITER_HIST_MAX) {
        for (int i = 1; i < WRITER_HIST_MAX; i++) {
            ksnprintf(ws->hist[i - 1], sizeof(ws->hist[0]), "%s", ws->hist[i]);
        }
        next = WRITER_HIST_MAX - 1;
    }
    ksnprintf(ws->hist[next], sizeof(ws->hist[0]), "%s", path);
    ws->hist_pos = next;
    ws->hist_len = next + 1;
}

static void load_note_into_state(writer_state_t *ws, const char *path, bool record_hist) {
    if (path && path[0]) {
        ksnprintf(ws->path, sizeof(ws->path), "%s", path);
        if (!writer_doc_load_file(&ws->doc, path)) {
            writer_doc_load_mem(&ws->doc, "", 0);
        }
        const char *slash = find_last_slash(path);
        const char *name = slash ? slash + 1 : path;
        ksnprintf(ws->title, sizeof(ws->title), "%s", name);
        if (record_hist) push_history(ws, path);
        if (ws->vault.active) {
            int idx = writer_vault_find_path(&ws->vault, path);
            if (idx >= 0) ws->sidebar_sel = idx;
        }
    } else {
        ws->path[0] = '\0';
        ksnprintf(ws->title, sizeof(ws->title), "untitled.md");
        writer_doc_load_mem(&ws->doc, "", 0);
    }
    ws->caret = 0;
    ws->has_sel = false;
    ws->goal_x = -1;
    ws->active_block = 0;
    ws->scroll_y = 0;
    ws->layout_valid = false;
    ws->status[0] = '\0';
}

static void writer_open_file_dialog(uint8_t wid) {
    writer_state_t *ws = &s_writers[wid];
    char start_dir[256];
    start_dir[0] = '\0';
    if (ws->vault.active && ws->vault.root[0]) {
        ksnprintf(start_dir, sizeof(start_dir), "%s", ws->vault.root);
    } else if (ws->path[0]) {
        ksnprintf(start_dir, sizeof(start_dir), "%s", ws->path);
        char *sl = find_last_slash_mut(start_dir);
        if (sl && sl != start_dir) *sl = '\0';
        else start_dir[0] = '\0';
    }
    file_dialog_open(&ws->fdialog, FDIALOG_OPEN_ANY,
                     "Open Note or Folder",
                     start_dir[0] ? start_dir : NULL,
                     NULL, ".md;.markdown;.txt");
    writer_redraw(wid, 0, ws->win_h);
}

static void writer_open_save_as_dialog(uint8_t wid) {
    writer_state_t *ws = &s_writers[wid];
    char start_dir[256];
    const char *init_name = "untitled.md";
    start_dir[0] = '\0';
    if (ws->path[0]) {
        ksnprintf(start_dir, sizeof(start_dir), "%s", ws->path);
        char *sl = find_last_slash_mut(start_dir);
        if (sl && sl != start_dir) *sl = '\0';
        else start_dir[0] = '\0';
        const char *bn = find_last_slash(ws->path);
        init_name = bn ? bn + 1 : ws->path;
    } else if (ws->vault.active && ws->vault.root[0]) {
        ksnprintf(start_dir, sizeof(start_dir), "%s", ws->vault.root);
    }
    file_dialog_open(&ws->fdialog, FDIALOG_SAVE_AS,
                     "Save Note As",
                     start_dir[0] ? start_dir : NULL,
                     init_name, ".md;.markdown;.txt");
    writer_redraw(wid, 0, ws->win_h);
}

static void request_open_note(uint8_t wid, const char *path, uint8_t pend_act);

static void writer_redraw_fdialog(uint8_t wid) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return;
    writer_state_t *ws = &s_writers[wid];
    canvas1_t *c = get_writer_canvas(wid);
    if (!c) return;
    int w = ws->win_w > 0 ? ws->win_w : (int)c->w;
    int h = ws->win_h > 0 ? ws->win_h : (int)c->h;
    ugui_begin(&ws->ui_ctx);
    ugui_surface_t rd = {
        .c1 = c,
        .aa_fb = ws->aa_buf,
        .aa_stride = ws->aa_stride,
        .w = w,
        .h = h,
        .scale = (int)CHROME_SCALE,
    };
    file_dialog_draw_ex(&ws->fdialog, &rd, &ws->ui_ctx, WID_FDIALOG_BASE, false);
    ugui_end(&rd, &ws->ui_ctx);
    s_writer_seq[wid]++;
#if !defined(LUGALOS_HOST_UI)
    uint8_t req[2] = { 'W', ws->slot }, reply[SCREEN_REPLY_LEN];
    (void)console_canvas(req, 2, reply);
    bool want = ws->active && file_dialog_wants_osk(&ws->fdialog);
    if (want != ws->osk_want) {
        ws->osk_want = want;
        console_osk_for_view(RIBBON_WIN_WRITER, ws->slot, want);
    }
#endif
}

static void writer_handle_fdialog_res(uint8_t wid, file_dialog_res_t res) {
    writer_state_t *ws = &s_writers[wid];
    if (res == FDIALOG_CONFIRMED) {
        if (ws->fdialog.mode == FDIALOG_SAVE_AS) {
            if (writer_doc_save_file(&ws->doc, ws->fdialog.result_path)) {
                ksnprintf(ws->path, sizeof(ws->path), "%s", ws->fdialog.result_path);
                const char *sl = find_last_slash(ws->path);
                ksnprintf(ws->title, sizeof(ws->title), "%s", sl ? sl + 1 : ws->path);
                push_history(ws, ws->path);
                if (ws->vault.active && ws->vault.root[0]) {
                    writer_vault_scan(&ws->vault, ws->vault.root);
                    ws->sidebar_sel = writer_vault_find_path(&ws->vault, ws->path);
                }
                ksnprintf(ws->status, sizeof(ws->status), "Saved");
            } else {
                ksnprintf(ws->status, sizeof(ws->status), "Save failed");
            }
            writer_redraw(wid, 0, ws->win_h);
        } else if (ws->fdialog.result_is_dir) {
            writer_vault_scan(&ws->vault, ws->fdialog.result_path);
            ws->sidebar_open = true;
            ws->sidebar_focus = true;
            ws->sidebar_sel = (ws->vault.vis_count > 0) ? (int)ws->vault.vis_map[0] : -1;
            ws->sidebar_scroll = 0;
            ws->layout_valid = false;
            writer_redraw(wid, 0, ws->win_h);
        } else {
            ws->sidebar_focus = false;
            request_open_note(wid, ws->fdialog.result_path, WPEND_OPEN_PATH);
        }
    } else if (res == FDIALOG_REDRAW) {
        writer_redraw_fdialog(wid);
    } else if (res == FDIALOG_CANCELLED) {
        writer_redraw(wid, 0, ws->win_h);
    }
}

static void save_doc(uint8_t wid) {
    writer_state_t *ws = &s_writers[wid];
    if (!ws->path[0]) {
        writer_open_save_as_dialog(wid);
        return;
    }
    if (writer_doc_save_file(&ws->doc, ws->path)) {
        ksnprintf(ws->status, sizeof(ws->status), "Saved");
    } else {
        ksnprintf(ws->status, sizeof(ws->status), "Save failed");
    }
    writer_redraw(wid, 0, ws->win_h > 0 ? ws->win_h : 480);
}

static void request_open_note(uint8_t wid, const char *path, uint8_t pend_act) {
    writer_state_t *ws = &s_writers[wid];
    if (writer_doc_is_dirty(&ws->doc)) {
        ws->pending_act = pend_act;
        if (path) ksnprintf(ws->pending_path, sizeof(ws->pending_path), "%s", path);
        else ws->pending_path[0] = '\0';
        ws->modal = WMODAL_UNSAVED;
        writer_redraw(wid, 0, ws->win_h);
        return;
    }
    if (pend_act == WPEND_CLOSE) {
        writer_close_instance(wid);
        return;
    }
    if (pend_act == WPEND_HIST_BACK && ws->hist_pos > 0) {
        ws->hist_pos--;
        load_note_into_state(ws, ws->hist[ws->hist_pos], false);
    } else if (pend_act == WPEND_HIST_FWD && ws->hist_pos + 1 < ws->hist_len) {
        ws->hist_pos++;
        load_note_into_state(ws, ws->hist[ws->hist_pos], false);
    } else if (path) {
        load_note_into_state(ws, path, true);
    }
    writer_redraw(wid, 0, ws->win_h);
}

static void open_modal_text(uint8_t wid, writer_modal_t m, const char *initial) {
    writer_state_t *ws = &s_writers[wid];
    ws->modal = m;
    ws->modal_buf[0] = '\0';
    ugui_text_init(&ws->modal_tf, ws->modal_buf, sizeof(ws->modal_buf));
    if (initial && initial[0]) {
        ksnprintf(ws->modal_buf, sizeof(ws->modal_buf), "%s", initial);
        ws->modal_tf.len = (uint16_t)strlen(ws->modal_buf);
        ws->modal_tf.caret = ws->modal_tf.len;
        ws->modal_tf.anchor = 0;
    }
    if (m == WMODAL_QUICK_SWITCH) {
        if (!ws->vault.active && ws->path[0]) {
            char dir[256];
            ksnprintf(dir, sizeof(dir), "%s", ws->path);
            char *sl = find_last_slash_mut(dir);
            if (sl && sl != dir) *sl = '\0';
            else ksnprintf(dir, sizeof(dir), ".");
            writer_vault_scan(&ws->vault, dir);
        }
        writer_vault_ensure_all_scanned(&ws->vault);
        ws->qs_count = writer_vault_filter(&ws->vault, ws->modal_buf, ws->qs_matches, 64);
        ws->qs_sel = 0;
        ws->qs_scroll = 0;
    }
    writer_redraw(wid, 0, ws->win_h);
}

static const char *selected_dir_rel(const writer_state_t *ws) {
    if (!ws->vault.active || ws->sidebar_sel < 0 ||
        (uint32_t)ws->sidebar_sel >= ws->vault.entry_count) {
        return "";
    }
    const writer_vault_entry_t *e = &ws->vault.entries[ws->sidebar_sel];
    if (e->is_dir) return e->rel_path;
    if (e->parent_idx >= 0 && (uint32_t)e->parent_idx < ws->vault.entry_count) {
        return ws->vault.entries[e->parent_idx].rel_path;
    }
    return "";
}

static void commit_modal(uint8_t wid) {
    writer_state_t *ws = &s_writers[wid];
    writer_modal_t m = ws->modal;
    ws->modal = WMODAL_NONE;

    if (m == WMODAL_NEW_NOTE && ws->modal_buf[0]) {
        char created[512];
        if (writer_vault_create_note(&ws->vault, selected_dir_rel(ws),
                                     ws->modal_buf, created, sizeof(created))) {
            request_open_note(wid, created, WPEND_OPEN_PATH);
            return;
        }
        ksnprintf(ws->status, sizeof(ws->status), "Create failed");
    } else if (m == WMODAL_NEW_FOLDER && ws->modal_buf[0]) {
        if (!writer_vault_create_folder(&ws->vault, selected_dir_rel(ws), ws->modal_buf)) {
            ksnprintf(ws->status, sizeof(ws->status), "Mkdir failed");
        }
    } else if (m == WMODAL_RENAME && ws->modal_buf[0] && ws->sidebar_sel >= 0) {
        char old_full[512], new_full[512];
        writer_vault_full_path(&ws->vault, ws->sidebar_sel, old_full, sizeof(old_full));
        if (writer_vault_rename(&ws->vault, ws->sidebar_sel, ws->modal_buf,
                                new_full, sizeof(new_full))) {
            if (strcmp(old_full, ws->path) == 0) {
                ksnprintf(ws->path, sizeof(ws->path), "%s", new_full);
                const char *sl = find_last_slash(new_full);
                ksnprintf(ws->title, sizeof(ws->title), "%s", sl ? sl + 1 : new_full);
            }
        } else {
            ksnprintf(ws->status, sizeof(ws->status), "Rename failed");
        }
    } else if (m == WMODAL_QUICK_SWITCH && ws->qs_count > 0 &&
               ws->qs_sel >= 0 && ws->qs_sel < ws->qs_count) {
        char target[512];
        writer_vault_full_path(&ws->vault, ws->qs_matches[ws->qs_sel], target, sizeof(target));
        request_open_note(wid, target, WPEND_OPEN_PATH);
        return;
    }
    writer_redraw(wid, 0, ws->win_h);
}

static int writer_sidebar_vis_index(const writer_state_t *ws) {
    for (uint16_t vi = 0; vi < ws->vault.vis_count; vi++) {
        uint16_t ei = ws->vault.vis_map[vi];
        if ((int)ei == ws->sidebar_sel) return (int)vi;
        if (ws->sidebar_sel < 0 && ws->path[0]) {
            char full[512];
            writer_vault_full_path(&ws->vault, (int)ei, full, sizeof(full));
            if (strcmp(full, ws->path) == 0) return (int)vi;
        }
    }
    return 0;
}

static void writer_sidebar_reveal(writer_state_t *ws, int vis_idx) {
    int sc = (int)CHROME_SCALE;
    int row_h = 24 * sc;
    int box_h = (ws->win_h > 0 ? ws->win_h : 480) - writer_bar_h() - 22 * sc;
    if (box_h < row_h) box_h = row_h;
    ws->sidebar_scroll = ugui_vlist_reveal(ws->sidebar_scroll, box_h, row_h, vis_idx);
}

static void writer_ensure_vault_loaded(writer_state_t *ws) {
    if (ws->vault.active) return;
    char dir[256];
    if (ws->path[0]) {
        ksnprintf(dir, sizeof(dir), "%s", ws->path);
        char *sl = find_last_slash_mut(dir);
        if (sl && sl != dir) *sl = '\0';
        else ksnprintf(dir, sizeof(dir), ".");
    } else {
        ksnprintf(dir, sizeof(dir), ".");
    }
    writer_vault_scan(&ws->vault, dir);
}

static void toggle_sidebar_ex(uint8_t wid, bool focus_on_open) {
    writer_state_t *ws = &s_writers[wid];
    ws->sidebar_open = !ws->sidebar_open;
    if (ws->sidebar_open) {
        writer_ensure_vault_loaded(ws);
        ws->sidebar_focus = focus_on_open;
        if (focus_on_open && ws->vault.vis_count > 0) {
            int vi = writer_sidebar_vis_index(ws);
            ws->sidebar_sel = (int)ws->vault.vis_map[vi];
            writer_sidebar_reveal(ws, vi);
        }
    } else {
        ws->sidebar_focus = false;
    }
    ws->layout_valid = false;
    writer_redraw(wid, 0, ws->win_h);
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
    relayout_all(ws, w, h, false);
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
    const writer_block_t *b = &ws->doc.blocks[bi];
    int pad_top = WRITER_IS_HIDPI ? 4 : 2;
    int cols = raw_cols_for_width(&cfg, cfg.max_w);
    int cur_rows = count_raw_rows(&ws->doc, b->byte_start, b->byte_end, cols, NULL, 0);
    int cur_row = (cy - (b->y + pad_top)) / line_h;
    if (cur_row < 0) cur_row = 0;
    if (cur_row >= cur_rows) cur_row = cur_rows - 1;

    uint32_t next_pos = ws->caret;
    if (dir == -1 || dir == 1) {
        int want_row = cur_row + dir;
        if (want_row < 0) {
            if (bi > 0) {
                int pbi = bi - 1;
                const writer_block_t *pb = &ws->doc.blocks[pbi];
                int prows = count_raw_rows(&ws->doc, pb->byte_start, pb->byte_end, cols, NULL, 0);
                int fake_y = pb->y + pad_top + (prows - 1) * line_h;
                next_pos = hit_test_raw_block(ws, &cfg, pbi, ws->goal_x, fake_y);
            } else {
                next_pos = 0;
            }
        } else if (want_row >= cur_rows) {
            if ((uint32_t)(bi + 1) < ws->doc.block_count) {
                int nbi = bi + 1;
                const writer_block_t *nb = &ws->doc.blocks[nbi];
                next_pos = hit_test_raw_block(ws, &cfg, nbi, ws->goal_x, nb->y + pad_top);
            } else {
                next_pos = ws->doc.len;
            }
        } else {
            next_pos = hit_test_raw_block(ws, &cfg, bi, ws->goal_x,
                                          b->y + pad_top + want_row * line_h);
        }
    } else {
        int target_y = cy + dir * line_h;
        int tbi = 0;
        if (target_y <= ws->doc.blocks[0].y) {
            tbi = 0;
        } else {
            tbi = (int)ws->doc.block_count - 1;
            for (uint32_t i = 0; i < ws->doc.block_count; i++) {
                if (target_y < ws->doc.blocks[i].y + ws->doc.blocks[i].h) {
                    tbi = (int)i;
                    break;
                }
            }
        }
        if (tbi == bi) {
            if (dir > 0 && cur_row >= cur_rows - 1 && (uint32_t)(bi + 1) < ws->doc.block_count) {
                tbi = bi + 1;
            } else if (dir < 0 && cur_row == 0 && bi > 0) {
                tbi = bi - 1;
            }
        }
        const writer_block_t *tb = &ws->doc.blocks[tbi];
        if (tbi == 0 && target_y <= tb->y) {
            next_pos = 0;
        } else if (tbi == (int)ws->doc.block_count - 1 && target_y >= tb->y + tb->h) {
            next_pos = ws->doc.len;
        } else {
            int trows = count_raw_rows(&ws->doc, tb->byte_start, tb->byte_end, cols, NULL, 0);
            int min_y = tb->y + pad_top;
            int max_y = tb->y + pad_top + (trows - 1) * line_h;
            int clamped_y = target_y;
            if (clamped_y < min_y) clamped_y = min_y;
            if (clamped_y > max_y) clamped_y = max_y;
            next_pos = hit_test_raw_block(ws, &cfg, tbi, ws->goal_x, clamped_y);
        }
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

static void handle_modal_key(uint8_t wid, uint32_t key, uint8_t mods) {
    writer_state_t *ws = &s_writers[wid];
    if (ws->modal == WMODAL_UNSAVED) {
        if (key == 0x1Bu || key == 'c' || key == 'C') {
            ws->modal = WMODAL_NONE;
            ws->pending_act = WPEND_NONE;
            writer_redraw(wid, 0, ws->win_h);
        } else if (key == '\r' || key == '\n' || key == 's' || key == 'S') {
            save_doc(wid);
            ws->modal = WMODAL_NONE;
            uint8_t act = ws->pending_act;
            ws->pending_act = WPEND_NONE;
            request_open_note(wid, ws->pending_path, act);
        } else if (key == 'd' || key == 'D') {
            ws->doc.saved_gen = ws->doc.edit_gen;
            ws->modal = WMODAL_NONE;
            uint8_t act = ws->pending_act;
            ws->pending_act = WPEND_NONE;
            request_open_note(wid, ws->pending_path, act);
        }
        return;
    }
    if (ws->modal == WMODAL_DELETE_CONFIRM) {
        if (key == '\r' || key == '\n') {
            ws->modal = WMODAL_NONE;
            if (ws->sidebar_sel >= 0 && !writer_vault_delete(&ws->vault, ws->sidebar_sel)) {
                ksnprintf(ws->status, sizeof(ws->status), "Delete failed");
            }
            writer_redraw(wid, 0, ws->win_h);
        } else if (key == 0x1Bu) {
            ws->modal = WMODAL_NONE;
            writer_redraw(wid, 0, ws->win_h);
        }
        return;
    }

    if (ws->modal == WMODAL_QUICK_SWITCH) {
        if (key == KEY_DOWN) {
            if (ws->qs_sel + 1 < ws->qs_count) ws->qs_sel++;
            writer_redraw(wid, 0, ws->win_h);
            return;
        }
        if (key == KEY_UP) {
            if (ws->qs_sel > 0) ws->qs_sel--;
            writer_redraw(wid, 0, ws->win_h);
            return;
        }
    }

    ugui_text_ev_t ev = ugui_text_key(&ws->modal_tf, key, mods);
    if (ev == UGUI_TEXT_SUBMIT) {
        commit_modal(wid);
        return;
    }
    if (ev == UGUI_TEXT_CANCEL) {
        ws->modal = WMODAL_NONE;
        writer_redraw(wid, 0, ws->win_h);
        return;
    }
    if (ev == UGUI_TEXT_CHANGED && ws->modal == WMODAL_QUICK_SWITCH) {
        ws->qs_count = writer_vault_filter(&ws->vault, ws->modal_buf, ws->qs_matches, 64);
        ws->qs_sel = 0;
        ws->qs_scroll = 0;
    }
    if (ev != UGUI_TEXT_NONE) {
        writer_redraw(wid, 0, ws->win_h);
    }
}

static void writer_sidebar_select_vis(writer_state_t *ws, int vis_idx) {
    if (ws->vault.vis_count == 0) return;
    if (vis_idx < 0) vis_idx = 0;
    if (vis_idx >= (int)ws->vault.vis_count) vis_idx = (int)ws->vault.vis_count - 1;
    ws->sidebar_sel = (int)ws->vault.vis_map[vis_idx];
    writer_sidebar_reveal(ws, vis_idx);
}

static bool writer_sidebar_key(uint8_t wid, uint32_t key, uint8_t mods) {
    writer_state_t *ws = &s_writers[wid];
    if (!ws->sidebar_open || !ws->sidebar_focus) return false;
    int w = ws->win_w > 0 ? ws->win_w : 800;

    if (key == 0x1bu) {
        ws->sidebar_focus = false;
        if (!sidebar_is_docked(ws, w)) {
            ws->sidebar_open = false;
            ws->layout_valid = false;
        }
        writer_redraw(wid, 0, ws->win_h);
        return true;
    }

    if (ws->vault.vis_count == 0) return false;
    int cur = writer_sidebar_vis_index(ws);
    int sc = (int)CHROME_SCALE;
    int row_h = 24 * sc;
    int page_rows = ((ws->win_h > 0 ? ws->win_h : 480) - writer_bar_h() - 22 * sc) / row_h;
    if (page_rows < 1) page_rows = 1;

    if (key == KEY_UP || key == 'k') {
        writer_sidebar_select_vis(ws, cur - 1);
        writer_redraw_sidebar(wid);
        return true;
    }
    if (key == KEY_DOWN || key == 'j') {
        writer_sidebar_select_vis(ws, cur + 1);
        writer_redraw_sidebar(wid);
        return true;
    }
    if (key == KEY_PGUP) {
        writer_sidebar_select_vis(ws, cur - page_rows);
        writer_redraw_sidebar(wid);
        return true;
    }
    if (key == KEY_PGDN) {
        writer_sidebar_select_vis(ws, cur + page_rows);
        writer_redraw_sidebar(wid);
        return true;
    }
    if (key == KEY_HOME) {
        writer_sidebar_select_vis(ws, 0);
        writer_redraw_sidebar(wid);
        return true;
    }
    if (key == KEY_END) {
        writer_sidebar_select_vis(ws, (int)ws->vault.vis_count - 1);
        writer_redraw_sidebar(wid);
        return true;
    }

    uint16_t ei = ws->vault.vis_map[cur];
    if (key == KEY_RIGHT) {
        if (ws->vault.entries[ei].is_dir) {
            if (!ws->vault.entries[ei].expanded) {
                writer_vault_toggle_dir(&ws->vault, (int)ei);
                writer_sidebar_reveal(ws, cur);
            } else if (cur + 1 < (int)ws->vault.vis_count) {
                writer_sidebar_select_vis(ws, cur + 1);
            }
            writer_redraw_sidebar(wid);
        }
        return true;
    }
    if (key == KEY_LEFT) {
        if (ws->vault.entries[ei].is_dir && ws->vault.entries[ei].expanded) {
            writer_vault_toggle_dir(&ws->vault, (int)ei);
            writer_sidebar_reveal(ws, cur);
            writer_redraw_sidebar(wid);
        } else if (ws->vault.entries[ei].parent_idx >= 0) {
            int p_ei = ws->vault.entries[ei].parent_idx;
            for (uint16_t vi = 0; vi < ws->vault.vis_count; vi++) {
                if ((int)ws->vault.vis_map[vi] == p_ei) {
                    writer_sidebar_select_vis(ws, (int)vi);
                    writer_redraw_sidebar(wid);
                    break;
                }
            }
        }
        return true;
    }
    if (key == '\r' || key == '\n' || key == ' ') {
        if (ws->vault.entries[ei].is_dir) {
            writer_vault_toggle_dir(&ws->vault, (int)ei);
            writer_sidebar_reveal(ws, cur);
            writer_redraw_sidebar(wid);
        } else {
            char full[512];
            writer_vault_full_path(&ws->vault, (int)ei, full, sizeof(full));
            ws->sidebar_focus = false;
            if (!sidebar_is_docked(ws, w)) {
                ws->sidebar_open = false;
                ws->layout_valid = false;
            }
            request_open_note(wid, full, WPEND_OPEN_PATH);
        }
        return true;
    }
    if (key == KEY_DELETE && ws->sidebar_sel >= 0) {
        ws->modal = WMODAL_DELETE_CONFIRM;
        writer_redraw(wid, 0, ws->win_h);
        return true;
    }

    if (!(mods & (KMOD_CTRL | KMOD_ALT | KMOD_SUPER)) &&
        ((key >= 'a' && key <= 'z') || (key >= 'A' && key <= 'Z') ||
         (key >= '0' && key <= '9'))) {
        uint32_t target = (key >= 'A' && key <= 'Z') ? (key + 32u) : key;
        for (uint16_t off = 1; off <= ws->vault.vis_count; off++) {
            int vi = (cur + (int)off) % (int)ws->vault.vis_count;
            uint16_t vei = ws->vault.vis_map[vi];
            char ch = ws->vault.entries[vei].name[0];
            uint32_t lc = (ch >= 'A' && ch <= 'Z') ? (uint32_t)(ch + 32) : (uint32_t)(unsigned char)ch;
            if (lc == target) {
                writer_sidebar_select_vis(ws, vi);
                writer_redraw_sidebar(wid);
                return true;
            }
        }
    }
    return false;
}

static void writer_key(uint8_t wid, uint32_t key, uint8_t mods) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return;
    writer_state_t *ws = &s_writers[wid];

    if (ws->modal != WMODAL_NONE) {
        handle_modal_key(wid, key, mods);
        return;
    }
    if (file_dialog_is_open(&ws->fdialog)) {
        file_dialog_res_t res = file_dialog_key(&ws->fdialog, key, mods);
        writer_handle_fdialog_res(wid, res);
        return;
    }

    int old_active = ws->active_block;
    bool ctrl = (mods & (KMOD_CTRL | KMOD_SUPER)) != 0;
    bool alt = (mods & KMOD_ALT) != 0;
    bool shift = (mods & KMOD_SHIFT) != 0;

    if (ctrl && key == '\t') {
        if (!ws->sidebar_open) {
            toggle_sidebar_ex(wid, true);
        } else {
            ws->sidebar_focus = !ws->sidebar_focus;
            if (ws->sidebar_focus && ws->vault.vis_count > 0) {
                int vi = writer_sidebar_vis_index(ws);
                ws->sidebar_sel = (int)ws->vault.vis_map[vi];
                writer_sidebar_reveal(ws, vi);
            }
            writer_redraw(wid, 0, ws->win_h);
        }
        return;
    }

    if (alt) {
        if (key == KEY_LEFT) {
            if (ws->hist_pos > 0) request_open_note(wid, NULL, WPEND_HIST_BACK);
            return;
        }
        if (key == KEY_RIGHT) {
            if (ws->hist_pos + 1 < ws->hist_len) request_open_note(wid, NULL, WPEND_HIST_FWD);
            return;
        }
        uint32_t lc = (key >= 'A' && key <= 'Z') ? (key + 32u) : key;
        if (lc == 'f') { toggle_sidebar_ex(wid, true); return; }
        if (lc == 'o') { writer_open_file_dialog(wid); return; }
        if (lc == 'a') { writer_open_save_as_dialog(wid); return; }
        if (lc == 'i') { open_modal_text(wid, WMODAL_QUICK_SWITCH, NULL); return; }
        if (lc == 's') { save_doc(wid); return; }
        if (lc == 'm') {
            writer_mode_t next = (ws->mode == WRITER_MODE_LIVE) ? WRITER_MODE_RAW :
                                 (ws->mode == WRITER_MODE_RAW)  ? WRITER_MODE_PREVIEW :
                                                                  WRITER_MODE_LIVE;
            writer_set_mode(wid, next);
            return;
        }
        if (lc == 'l') { writer_set_mode(wid, WRITER_MODE_LIVE); return; }
        if (lc == 'r') { writer_set_mode(wid, WRITER_MODE_RAW); return; }
        if (lc == 'v') { writer_set_mode(wid, WRITER_MODE_PREVIEW); return; }
        if (lc == 'n') {
            writer_ensure_vault_loaded(ws);
            open_modal_text(wid, WMODAL_NEW_NOTE, NULL);
            return;
        }
        if (lc == 'd') {
            writer_ensure_vault_loaded(ws);
            open_modal_text(wid, WMODAL_NEW_FOLDER, NULL);
            return;
        }
    }

    if (key == 0x02u || (ctrl && (key == 'b' || key == 'B'))) {
        toggle_sidebar_ex(wid, true);
        return;
    }

    if (writer_sidebar_key(wid, key, mods)) return;

    if (ctrl) {
        uint32_t lc = (key >= 'A' && key <= 'Z') ? (key + 32u) : key;
        if (lc == 's' && shift) { writer_open_save_as_dialog(wid); return; }
        if (lc == 's') { save_doc(wid); return; }
        if (lc == 'o') { writer_open_file_dialog(wid); return; }
        if (lc == 'p') { open_modal_text(wid, WMODAL_QUICK_SWITCH, NULL); return; }
        if (lc == 'n') {
            writer_ensure_vault_loaded(ws);
            open_modal_text(wid, WMODAL_NEW_NOTE, NULL);
            return;
        }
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
    int w = ws->win_w > 0 ? ws->win_w : 800;

    if (file_dialog_is_open(&ws->fdialog)) {
        file_dialog_res_t res = file_dialog_tap(&ws->fdialog, &ws->ui_ctx, x, y, WID_FDIALOG_BASE);
        writer_handle_fdialog_res(wid, res);
        return;
    }

    int16_t idx = -1;
    uint16_t hit = ugui_hit_test(&ws->ui_ctx, x, y, &idx);

    if (ws->modal != WMODAL_NONE) {
        if (ws->modal == WMODAL_UNSAVED) {
            if (hit == WID_MODAL_OK) handle_modal_key(wid, 's', 0);
            else if (hit == WID_MODAL_OK + 1) handle_modal_key(wid, 'd', 0);
            else if (hit == WID_MODAL_OK + 2) handle_modal_key(wid, 0x1Bu, 0);
            return;
        }
        if (ws->modal == WMODAL_DELETE_CONFIRM) {
            if (hit == WID_MODAL_OK) handle_modal_key(wid, '\r', 0);
            else if (hit == WID_MODAL_OK + 1) handle_modal_key(wid, 0x1Bu, 0);
            return;
        }
        if (hit == WID_QS_ROW && idx >= 0 && idx < ws->qs_count) {
            ws->qs_sel = idx;
            commit_modal(wid);
            return;
        }
        if (hit == WID_MODAL_OK) { commit_modal(wid); return; }
        if (hit == WID_MODAL_CANCEL) {
            ws->modal = WMODAL_NONE;
            writer_redraw(wid, 0, ws->win_h);
            return;
        }
        return;
    }

    if (hit == WID_FILES) { toggle_sidebar_ex(wid, true); return; }
    if (hit == WID_OPEN) { writer_open_file_dialog(wid); return; }
    if (hit == WID_BACK) { if (ws->hist_pos > 0) request_open_note(wid, NULL, WPEND_HIST_BACK); return; }
    if (hit == WID_FWD) { if (ws->hist_pos + 1 < ws->hist_len) request_open_note(wid, NULL, WPEND_HIST_FWD); return; }
    if (hit == WID_FIND) { open_modal_text(wid, WMODAL_QUICK_SWITCH, NULL); return; }
    if (hit == WID_SAVE) { save_doc(wid); return; }
    if (hit == WID_MODE) {
        writer_mode_t next = (ws->mode == WRITER_MODE_LIVE) ? WRITER_MODE_RAW :
                             (ws->mode == WRITER_MODE_RAW)  ? WRITER_MODE_PREVIEW :
                                                              WRITER_MODE_LIVE;
        writer_set_mode(wid, next);
        return;
    }

    if (hit == WID_SIDEBAR_NEW_NOTE) { open_modal_text(wid, WMODAL_NEW_NOTE, NULL); return; }
    if (hit == WID_SIDEBAR_NEW_DIR) { open_modal_text(wid, WMODAL_NEW_FOLDER, NULL); return; }
    if (hit == WID_SIDEBAR_RENAME && ws->sidebar_sel >= 0 &&
        (uint32_t)ws->sidebar_sel < ws->vault.entry_count) {
        open_modal_text(wid, WMODAL_RENAME, ws->vault.entries[ws->sidebar_sel].name);
        return;
    }
    if (hit == WID_SIDEBAR_DELETE && ws->sidebar_sel >= 0) {
        ws->modal = WMODAL_DELETE_CONFIRM;
        writer_redraw(wid, 0, ws->win_h);
        return;
    }
    if (hit == WID_VAULT_ROW && idx >= 0 && (uint32_t)idx < ws->vault.vis_count) {
        uint16_t ei = ws->vault.vis_map[idx];
        ws->sidebar_sel = (int)ei;
        if (ws->vault.entries[ei].is_dir) {
            writer_vault_toggle_dir(&ws->vault, (int)ei);
            ws->sidebar_focus = true;
            writer_redraw_sidebar(wid);
        } else {
            char full[512];
            writer_vault_full_path(&ws->vault, (int)ei, full, sizeof(full));
            if (!sidebar_is_docked(ws, w)) ws->sidebar_open = false;
            request_open_note(wid, full, WPEND_OPEN_PATH);
        }
        return;
    }

    int bar_h = writer_bar_h();
    if (y < bar_h) return;

    if (ws->sidebar_open) {
        int sw = sidebar_width(ws, w);
        if (x < sw) return;
        ws->sidebar_focus = false;
        if (!sidebar_is_docked(ws, w)) {
            ws->sidebar_open = false;
            ws->layout_valid = false;
            writer_redraw(wid, 0, ws->win_h);
            return;
        }
    } else {
        ws->sidebar_focus = false;
    }

    /* Check rendered intra-vault links before entering edit mode */
    for (int i = 0; i < ws->link_count; i++) {
        const writer_link_box_t *lb = &ws->links[i];
        if (x >= lb->x0 && x <= lb->x1 && y >= lb->y0 && y <= lb->y1) {
            char resolved[512];
            if (lb->url[0] == '[' && lb->url[1] == '[') {
                writer_vault_ensure_all_scanned(&ws->vault);
            }
            if (writer_vault_resolve_link(&ws->vault, ws->path, lb->url,
                                          resolved, sizeof(resolved)) >= 0) {
                request_open_note(wid, resolved, WPEND_OPEN_PATH);
                return;
            }
            break;
        }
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
        relayout_all(ws, w, ws->win_h > 0 ? ws->win_h : 480, true);
    }

    md_render_cfg_t cfg;
    make_md_cfg(ws, NULL, w, ws->win_h > 0 ? ws->win_h : 480, 0, true, &cfg);
    ws->caret = writer_utf8_clamp(&ws->doc, hit_test_raw_block(ws, &cfg, hit_bi, x, doc_y));
    ws->has_sel = false;
    ws->goal_x = -1;
    writer_doc_break_undo(&ws->doc);
    writer_redraw(wid, 0, ws->win_h);
}

static void writer_scroll_by(uint8_t wid, int delta_y, int x) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return;
    writer_state_t *ws = &s_writers[wid];
    int w = ws->win_w > 0 ? ws->win_w : 800;
    int h = ws->win_h > 0 ? ws->win_h : 480;

    if (file_dialog_is_open(&ws->fdialog)) {
        if (file_dialog_scroll(&ws->fdialog, delta_y) == FDIALOG_REDRAW) {
            writer_redraw_fdialog(wid);
        }
        return;
    }

    if (ws->sidebar_open && x >= 0 && x < sidebar_width(ws, w)) {
        ws->sidebar_scroll += delta_y;
        if (ws->sidebar_scroll < 0) ws->sidebar_scroll = 0;
        writer_redraw(wid, 0, h);
        return;
    }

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
                writer_redraw(wid, 0, s_writers[wid].win_h);
            }
        }
        return;
    case WIN_EV_POINTER_UP:
        if (ev->button == 2) return;
        if (ev->flags & WIN_EVF_TAP) {
            bool need_redraw = ugui_disarm(&s_writers[wid].ui_ctx);
            writer_tap(wid, ev->x, ev->y);
            if (need_redraw) writer_redraw(wid, 0, s_writers[wid].win_h);
        } else if (ev->flags & WIN_EVF_PRESS) {
            if (ugui_disarm(&s_writers[wid].ui_ctx)) {
                writer_redraw(wid, 0, s_writers[wid].win_h);
            }
        }
        return;
    case WIN_EV_POINTER_MOVE:
        if (ev->button == 0 && ugui_hover(&s_writers[wid].ui_ctx, ev->x, ev->y)) {
            writer_redraw(wid, 0, s_writers[wid].win_h);
        }
        return;
    case WIN_EV_DRAG:
        writer_scroll_by(wid, -ev->dy, ev->x);
        return;
    case WIN_EV_SCROLL:
        if (ev->flags & WIN_EVF_WHEEL) {
            writer_scroll_by(wid, -(int)ev->dy * 3 * writer_line_h(), ev->x);
        } else {
            writer_scroll_by(wid, ev->dy > 0 ? -160 : 160, ev->x);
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

    ws->active = true;
    ws->slot = wid;
    ws->osk_want = false;
    ws->mode = WRITER_MODE_LIVE;
    ws->hist_len = 0;
    ws->hist_pos = -1;
    ws->sidebar_sel = -1;
    ws->modal = WMODAL_NONE;

    vfs_stat_t st;
    bool is_dir = (path && path[0] && vfs_stat(path, &st) == 0 && st.is_dir);
    if (is_dir) {
        writer_vault_init(&ws->vault);
        writer_vault_scan(&ws->vault, path);
        ws->sidebar_open = true;
        char first_note[512];
        first_note[0] = '\0';
        for (uint32_t i = 0; i < ws->vault.entry_count; i++) {
            if (!ws->vault.entries[i].is_dir) {
                writer_vault_full_path(&ws->vault, (int)i, first_note, sizeof(first_note));
                break;
            }
        }
        load_note_into_state(ws, first_note[0] ? first_note : NULL, true);
    } else {
        ws->sidebar_open = false;
        load_note_into_state(ws, path, true);
    }
    return true;
}

bool writer_open(const char *path) {
    return writer_open_instance(0, path);
}

void writer_close_instance(uint8_t wid) {
    if (wid >= WRITER_MAX_INSTANCES) return;
    writer_state_t *ws = &s_writers[wid];
#if !defined(LUGALOS_HOST_UI)
    if (ws->osk_want) {
        console_osk_for_view(RIBBON_WIN_WRITER, ws->slot, false);
        ws->osk_want = false;
    }
#endif
    file_dialog_close(&ws->fdialog);
    writer_doc_free(&ws->doc);
    writer_vault_free(&ws->vault);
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

bool writer_slot_active(uint8_t wid) {
    return writer_instance_is_active(wid);
}

const char *writer_get_path_instance(uint8_t wid) {
    if (wid >= WRITER_MAX_INSTANCES || !s_writers[wid].active) return "";
    return s_writers[wid].path;
}

static int writer_find_by_slot(uint8_t slot) {
    for (uint8_t i = 0; i < WRITER_MAX_INSTANCES; i++) {
        if (s_writers[i].active && s_writers[i].slot == slot) return (int)i;
    }
    return -1;
}

static bool writer_view_active_slot(uint8_t slot) {
    return writer_find_by_slot(slot) >= 0;
}

static void writer_view_event_slot(uint8_t slot, const win_event_t *ev) {
    int wid = writer_find_by_slot(slot);
    if (wid >= 0) writer_view_event((uint8_t)wid, ev);
}

static void writer_view_resize_slot(uint8_t slot, int w, int h) {
    int wid = writer_find_by_slot(slot);
    if (wid >= 0) writer_view_resize((uint8_t)wid, w, h);
}

static void writer_view_close_slot(uint8_t slot) {
    int wid = writer_find_by_slot(slot);
    if (wid >= 0) writer_close_instance((uint8_t)wid);
}

static uint8_t *writer_view_surface_slot(uint8_t slot, uint32_t *stride, int *w, int *h) {
    int wid = writer_find_by_slot(slot);
    if (wid < 0) return NULL;
    return writer_get_aa_backing((uint8_t)wid, stride, w, h);
}

static uint32_t writer_view_seq_slot(uint8_t slot) {
    int wid = writer_find_by_slot(slot);
    if (wid < 0) return 0;
    return writer_get_seq((uint8_t)wid);
}

int writer_open_window(const char *path) {
    int wid = -1;
    for (uint8_t i = 0; i < WRITER_MAX_INSTANCES; i++) {
        if (!s_writers[i].active) { wid = (int)i; break; }
    }
    if (wid < 0) wid = 0;

    const char *title = "Writer";
    if (path && path[0]) {
        const char *sl = find_last_slash(path);
        title = (sl && sl[1]) ? (sl + 1) : path;
    }

    uint8_t req[3 + RIBBON_TITLE_MAX] = {
        'v', RIBBON_WIN_WRITER,
        (WRITER_MAX_INSTANCES == 1) ? SCREEN_VIEW_SINGLETON : 0u
    };
    uint32_t tl = 0;
    while (title[tl] && tl + 1u < RIBBON_TITLE_MAX) {
        req[3u + tl] = (uint8_t)title[tl];
        tl++;
    }
    req[3u + tl] = '\0';
    uint8_t reply[SCREEN_REPLY_LEN];
    if (!console_canvas(req, 4u + tl, reply) || reply[0] != 0) return -1;

    uint8_t slot = reply[1];
    int w = (int)(reply[2] | (reply[3] << 8));
    int h = (int)(reply[4] | (reply[5] << 8));
    if (!writer_open_instance((uint8_t)wid, path)) return -1;
    s_writers[wid].slot = slot;
    writer_view_resize((uint8_t)wid, w, h);
    console_set_active_win_type(RIBBON_WIN_WRITER);
    return wid;
}

const view_ops_t g_writer_view = {
    .name = "writer",
    .active = writer_view_active_slot,
    .event = writer_view_event_slot,
    .captures = NULL,
    .resize = writer_view_resize_slot,
    .close = writer_view_close_slot,
    .surface = writer_view_surface_slot,
    .seq = writer_view_seq_slot,
};

#else /* WRITER_MAX_INSTANCES == 0 */

void writer_init(void) {}
bool writer_open(const char *path) { (void)path; return false; }
bool writer_open_instance(uint8_t wid, const char *path) { (void)wid; (void)path; return false; }
int  writer_open_window(const char *path) { (void)path; return -1; }
void writer_close_instance(uint8_t wid) { (void)wid; }
bool writer_is_active(void) { return false; }
bool writer_slot_active(uint8_t wid) { (void)wid; return false; }
void writer_draw(uint8_t wid, const canvas1_t *c, int w, int h) { (void)wid; (void)c; (void)w; (void)h; }
const char *writer_get_title_instance(uint8_t wid) { (void)wid; return "Writer"; }
const char *writer_get_path_instance(uint8_t wid) { (void)wid; return ""; }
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
