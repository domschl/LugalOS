/* drivers/file_dialog.c — Reusable Macintosh-style File Dialog
 *
 * Freestanding C, zero FPU, zero writable statics.
 */

#include "drivers/file_dialog.h"
#include "fs/vfs.h"
#include "kernel/keyseq.h"
#include "kernel/palloc.h"
#include "kernel/printk.h"

#include <string.h>

#define FDIALOG_PAGE_SIZE 4096u

#if defined(CONFIG_BOARD_ESP32P4) || defined(CONFIG_BOARD_VISIONFIVE2) || \
    defined(LUGALOS_HOST_UI) || defined(LUGALOS_HOST_TEST)
#define FDIALOG_MAX_ENTRIES 1024u
#else
#define FDIALOG_MAX_ENTRIES 512u
#endif

enum {
    FD_ID_UP       = 0,
    FD_ID_VOL0     = 1,
    FD_ID_VOL_MAX  = 4,
    FD_ID_MKDIR    = 5,
    FD_ID_ROW      = 6,
    FD_ID_TEXT     = 7,
    FD_ID_CANCEL   = 8,
    FD_ID_OPEN_DIR = 9,
    FD_ID_PRIMARY  = 10,
};

static char fd_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int fd_ci_strcmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = fd_lower(*a);
        char cb = fd_lower(*b);
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
        a++;
        b++;
    }
    return (int)(unsigned char)fd_lower(*a) - (int)(unsigned char)fd_lower(*b);
}

static bool fd_ends_with_ci(const char *name, const char *ext, size_t ext_len) {
    size_t nlen = strlen(name);
    if (nlen < ext_len) return false;
    const char *tail = name + nlen - ext_len;
    for (size_t i = 0; i < ext_len; i++) {
        if (fd_lower(tail[i]) != fd_lower(ext[i])) return false;
    }
    return true;
}

static bool fd_matches_filter(const char *name, const char *filter) {
    if (!filter || !filter[0]) return true;
    const char *p = filter;
    while (*p) {
        while (*p == ';') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != ';') e++;
        if (fd_ends_with_ci(name, p, (size_t)(e - p))) return true;
        p = e;
    }
    return false;
}

static bool fd_is_epub(const char *name) {
    return fd_ends_with_ci(name, ".epub", 5u);
}

static void fd_join_path(const char *dir, const char *name, char *out, size_t cap) {
    if (!dir || !dir[0] || strcmp(dir, ".") == 0) {
        ksnprintf(out, cap, "%s", name);
        return;
    }
    size_t dlen = strlen(dir);
    if (dir[dlen - 1] == '/') {
        ksnprintf(out, cap, "%s%s", dir, name);
    } else {
        ksnprintf(out, cap, "%s/%s", dir, name);
    }
}

static void fd_normalize_dir(char *dir) {
    size_t n = strlen(dir);
    while (n > 1 && dir[n - 1] == '/') {
        dir[--n] = '\0';
    }
}

static bool fd_can_go_up(const char *dir) {
    if (!dir || !dir[0] || strcmp(dir, "/") == 0 || strcmp(dir, ".") == 0) return false;
    for (const char *p = dir; *p; p++) {
        if (*p == '/' && p != dir) return true;
    }
#if defined(LUGALOS_HOST_UI)
    return dir[0] == '/' && dir[1] != '\0';
#else
    return false;
#endif
}

static void fd_parent_dir(const char *dir, char *out, size_t cap) {
    ksnprintf(out, cap, "%s", dir);
    fd_normalize_dir(out);
    char *sl = NULL;
    for (char *p = out; *p; p++) {
        if (*p == '/') sl = p;
    }
    if (!sl) {
        ksnprintf(out, cap, ".");
    } else if (sl == out) {
        out[1] = '\0';
    } else {
        *sl = '\0';
    }
}

static void fd_scan_dir(file_dialog_t *fd) {
    if (!fd || !fd->entries) return;
    fd->entry_count = 0;
    fd->sel = -1;
    fd->scroll_px = 0;
    fd->status[0] = '\0';

    int vfd = vfs_open(fd->cur_dir, VFS_O_READ);
    if (vfd < 0) {
        ksnprintf(fd->status, sizeof(fd->status), "Cannot open folder");
        return;
    }

    char name[96];
    vfs_stat_t st;
    for (uint32_t idx = 0;; idx++) {
        if (vfs_readdir(vfd, idx, name, sizeof(name), &st) < 0) break;
        if (name[0] == '.') continue;
        if (!st.is_dir) {
            if (fd->mode == FDIALOG_OPEN_DIR) continue;
            if (!fd_matches_filter(name, fd->ext_filter)) continue;
        }
        if (fd->entry_count >= fd->entry_cap) break;
        file_dialog_entry_t *e = &fd->entries[fd->entry_count++];
        ksnprintf(e->name, sizeof(e->name), "%s", name);
        e->is_dir = st.is_dir ? 1u : 0u;
    }
    vfs_close(vfd);

    /* Insertion sort: directories first, then case-insensitive alphabetical. */
    for (uint32_t i = 1; i < fd->entry_count; i++) {
        file_dialog_entry_t tmp = fd->entries[i];
        uint32_t j = i;
        while (j > 0) {
            const file_dialog_entry_t *prev = &fd->entries[j - 1];
            bool before = false;
            if (tmp.is_dir != prev->is_dir) {
                before = tmp.is_dir > prev->is_dir;
            } else {
                before = fd_ci_strcmp(tmp.name, prev->name) < 0;
            }
            if (!before) break;
            fd->entries[j] = fd->entries[j - 1];
            j--;
        }
        fd->entries[j] = tmp;
    }

    if (fd->entry_count > 0) fd->sel = 0;
}

static void fd_reveal_sel(file_dialog_t *fd) {
    if (!fd || fd->sel < 0 || fd->last_list_h <= 0) return;
    int sc = fd->last_scale > 0 ? fd->last_scale : 1;
    int row_h = 22 * sc;
    fd->scroll_px = ugui_vlist_reveal(fd->scroll_px, fd->last_list_h, row_h, fd->sel);
}

static int fd_list_volumes(const char **vols, int max_vols) {
    int n = 0;
#if defined(LUGALOS_HOST_UI)
    static const char *const k_host_vols[] = { "/sd0", "/" };
    for (int i = 0; i < 2 && n < max_vols; i++) {
        if (i == 0 && !vfs_volume_mounted("sd0")) continue;
        vols[n++] = k_host_vols[i];
    }
#else
    static const char *const k_dev_names[] = { "nvme0", "sd0", "flash0", "ram0" };
    static const char *const k_dev_paths[] = { "/nvme0", "/sd0", "/flash0", "/ram0" };
    for (int i = 0; i < 4 && n < max_vols; i++) {
        if (vfs_volume_mounted(k_dev_names[i])) {
            vols[n++] = k_dev_paths[i];
        }
    }
#endif
    return n;
}

static bool fd_vol_active(const char *cur_dir, const char *vol) {
    if (strcmp(vol, "/") == 0) {
        return cur_dir[0] == '/' && strncmp(cur_dir, "/sd0", 4) != 0;
    }
    size_t vl = strlen(vol);
    return strncmp(cur_dir, vol, vl) == 0 && (cur_dir[vl] == '\0' || cur_dir[vl] == '/');
}

void file_dialog_open(file_dialog_t *fd, file_dialog_mode_t mode,
                      const char *title, const char *start_dir,
                      const char *init_name, const char *ext_filter) {
    if (!fd) return;
    file_dialog_close(fd);
    memset(fd, 0, sizeof(*fd));

    uint32_t cap = FDIALOG_MAX_ENTRIES;
    uint32_t bytes = cap * (uint32_t)sizeof(file_dialog_entry_t);
    uint32_t pages = (bytes + FDIALOG_PAGE_SIZE - 1u) / FDIALOG_PAGE_SIZE;
    fd->entries = (file_dialog_entry_t *)palloc_pages_bulk(pages);
    if (!fd->entries) return;

    fd->entry_cap = cap;
    fd->entry_pages = pages;
    fd->open = true;
    fd->mode = mode;
    fd->sel = -1;
    fd->last_scale = 1;
    fd->last_list_h = 160;
    fd->focus_name = (mode == FDIALOG_SAVE_AS);

    ksnprintf(fd->title, sizeof(fd->title), "%s",
              (title && title[0]) ? title :
              (mode == FDIALOG_SAVE_AS ? "Save File" :
               mode == FDIALOG_OPEN_DIR ? "Open Folder" : "Open File"));
    ksnprintf(fd->ext_filter, sizeof(fd->ext_filter), "%s", ext_filter ? ext_filter : "");

    if (start_dir && start_dir[0]) {
        ksnprintf(fd->cur_dir, sizeof(fd->cur_dir), "%s", start_dir);
    } else {
        const char *vols[4];
        int nv = fd_list_volumes(vols, 4);
        ksnprintf(fd->cur_dir, sizeof(fd->cur_dir), "%s", nv > 0 ? vols[0] : ".");
    }
    fd_normalize_dir(fd->cur_dir);

    /* Ensure start_dir exists; fall back to first mounted volume if not. */
    vfs_stat_t st;
    if (vfs_stat(fd->cur_dir, &st) < 0 || !st.is_dir) {
        const char *vols[4];
        int nv = fd_list_volumes(vols, 4);
        ksnprintf(fd->cur_dir, sizeof(fd->cur_dir), "%s", nv > 0 ? vols[0] : ".");
    }

    ugui_text_init(&fd->name_tf, fd->name_buf, sizeof(fd->name_buf));
    if (init_name && init_name[0]) {
        ksnprintf(fd->name_buf, sizeof(fd->name_buf), "%s", init_name);
        fd->name_tf.len = (uint16_t)strlen(fd->name_buf);
        fd->name_tf.caret = fd->name_tf.len;
        fd->name_tf.anchor = 0;
    }
    ugui_text_init(&fd->mkdir_tf, fd->mkdir_buf, sizeof(fd->mkdir_buf));

    fd_scan_dir(fd);
}

void file_dialog_close(file_dialog_t *fd) {
    if (!fd) return;
    if (fd->entries) {
        palloc_free(fd->entries, fd->entry_pages);
        fd->entries = NULL;
    }
    fd->entry_count = 0;
    fd->entry_cap = 0;
    fd->entry_pages = 0;
    fd->open = false;
    fd->mkdir_active = false;
    fd->confirm_overwrite = false;
}

bool file_dialog_is_open(const file_dialog_t *fd) {
    return fd && fd->open;
}

bool file_dialog_wants_osk(const file_dialog_t *fd) {
    return fd && fd->open && (fd->mkdir_active || (fd->mode == FDIALOG_SAVE_AS && fd->focus_name));
}

typedef struct {
    file_dialog_t *fd;
    uint16_t       base_id;
} fd_row_ctx_t;

static void fd_draw_row_cb(const ugui_surface_t *s, ugui_ctx_t *ctx,
                           ugui_rect_t row, int index, void *user) {
    const fd_row_ctx_t *rc = (const fd_row_ctx_t *)user;
    if (!rc || !rc->fd || index < 0 || (uint32_t)index >= rc->fd->entry_count) return;
    const file_dialog_entry_t *e = &rc->fd->entries[index];
    ugui_tree_node_t node = {
        .depth = 0,
        .is_dir = e->is_dir,
        .expanded = 0,
        .icon_kind = e->is_dir ? UGUI_TREE_ICON_FOLDER :
                     fd_is_epub(e->name) ? UGUI_TREE_ICON_BOOK : UGUI_TREE_ICON_DOC,
        .is_last = 1,
        .anc_mask = 0,
    };
    ugui_tree_row(s, ctx, row, &node, e->name,
                  (uint16_t)(rc->base_id + FD_ID_ROW), (int16_t)index,
                  index == rc->fd->sel);
}

static void fd_draw_frame(const ugui_surface_t *s, ugui_rect_t r, int t, uint8_t g8, uint8_t c1) {
    ugui_fill(s, (ugui_rect_t){ r.x, r.y, r.w, (int16_t)t }, g8, c1);
    ugui_fill(s, (ugui_rect_t){ r.x, (int16_t)(r.y + r.h - t), r.w, (int16_t)t }, g8, c1);
    ugui_fill(s, (ugui_rect_t){ r.x, r.y, (int16_t)t, r.h }, g8, c1);
    ugui_fill(s, (ugui_rect_t){ (int16_t)(r.x + r.w - t), r.y, (int16_t)t, r.h }, g8, c1);
}

void file_dialog_draw_ex(file_dialog_t *fd, const ugui_surface_t *s,
                         ugui_ctx_t *ctx, uint16_t base_id, bool dim_bg) {
    if (!fd || !fd->open || !s || !ctx) return;
    int sc = s->scale > 0 ? s->scale : 1;
    fd->last_scale = sc;

    ugui_modal_begin(dim_bg ? s : NULL, ctx);

    int dw = s->w - 24 * sc;
    if (dw > 520 * sc) dw = 520 * sc;
    if (dw < 260 * sc) dw = s->w - 8 * sc;
    int dh = s->h - 24 * sc;
    if (dh > 380 * sc) dh = 380 * sc;
    if (dh < 200 * sc) dh = s->h - 8 * sc;

    ugui_rect_t box = {
        (int16_t)((s->w - dw) / 2),
        (int16_t)((s->h - dh) / 2),
        (int16_t)dw,
        (int16_t)dh
    };

    /* Subtle drop shadow + modal paper fill + 2px ink border */
    ugui_fill(s, (ugui_rect_t){ (int16_t)(box.x + 3 * sc), (int16_t)(box.y + 3 * sc), box.w, box.h },
              120u, CANVAS1_BLACK);
    ugui_fill(s, box, 252u, CANVAS1_WHITE);
    fd_draw_frame(s, box, 2 * sc, UGUI_GRAY_INK, CANVAS1_BLACK);

    ugui_rect_t inner = {
        (int16_t)(box.x + 8 * sc),
        (int16_t)(box.y + 6 * sc),
        (int16_t)(box.w - 16 * sc),
        (int16_t)(box.h - 12 * sc)
    };

    /* Title bar */
    int hdr_h = 22 * sc;
    ugui_rect_t hdr = ugui_cut_top(&inner, hdr_h);
    int lh = ugui_serif_line_h(s);
    int ty = hdr.y + (hdr_h - lh) / 2;
    if (ty < hdr.y) ty = hdr.y;
    int tw = ugui_text_serif(s, hdr.x, ty, fd->title, (uint32_t)strlen(fd->title),
                             true, false, false);
    int path_max_w = hdr.w - tw - 10 * sc;
    if (path_max_w > 40 * sc) {
        int pw = ugui_text_serif_width(s, fd->cur_dir, (uint32_t)strlen(fd->cur_dir));
        const char *pstr = fd->cur_dir;
        size_t plen = strlen(pstr);
        while (pw > path_max_w && plen > 6u) {
            pstr++;
            plen--;
            pw = ugui_text_serif_width(s, pstr, (uint32_t)plen);
        }
        ugui_surface_t ps = ugui_clip(s, (ugui_rect_t){ (int16_t)(hdr.x + hdr.w - path_max_w),
                                                         hdr.y, (int16_t)path_max_w, hdr.h });
        ugui_text_serif(&ps, hdr.x + hdr.w - pw, ty, pstr, (uint32_t)plen,
                        false, false, false);
    }
    ugui_hline(s, box.x + 2 * sc, box.x + box.w - 2 * sc - 1, hdr.y + hdr.h - 1,
               1, 160u, CANVAS1_BLACK);
    ugui_cut_top(&inner, 4 * sc);

    /* Volume & Up/New-Dir toolbar */
    int tb_h = 22 * sc;
    ugui_rect_t tb = ugui_cut_top(&inner, tb_h);
    int tx = tb.x;
    int btn_h = 18 * sc;
    int btn_y = tb.y + (tb_h - btn_h) / 2;

    int up_w = 28 * sc;
    ugui_toolbar_button(s, ctx, (ugui_rect_t){ (int16_t)tx, (int16_t)btn_y, (int16_t)up_w, (int16_t)btn_h },
                        "..", (uint16_t)(base_id + FD_ID_UP), false);
    tx += up_w + 4 * sc;

    const char *vols[FD_ID_VOL_MAX];
    int nvols = fd_list_volumes(vols, FD_ID_VOL_MAX);
    int mk_w = (fd->mode != FDIALOG_OPEN_FILE) ? 40 * sc : 0;
    int right_lim = tb.x + tb.w - (mk_w ? mk_w + 4 * sc : 0);
    for (int i = 0; i < nvols; i++) {
        int vw = ugui_text_serif_width(s, vols[i], (uint32_t)strlen(vols[i])) + 12 * sc;
        if (vw < 36 * sc) vw = 36 * sc;
        if (tx + vw > right_lim) break;
        ugui_toolbar_button(s, ctx,
                            (ugui_rect_t){ (int16_t)tx, (int16_t)btn_y, (int16_t)vw, (int16_t)btn_h },
                            vols[i], (uint16_t)(base_id + FD_ID_VOL0 + i),
                            fd_vol_active(fd->cur_dir, vols[i]));
        tx += vw + 3 * sc;
    }
    if (mk_w > 0) {
        ugui_toolbar_button(s, ctx,
                            (ugui_rect_t){ (int16_t)(tb.x + tb.w - mk_w), (int16_t)btn_y,
                                           (int16_t)mk_w, (int16_t)btn_h },
                            "+Dir", (uint16_t)(base_id + FD_ID_MKDIR), fd->mkdir_active);
    }
    ugui_cut_top(&inner, 4 * sc);

    /* Footer buttons */
    int bot_h = 26 * sc;
    ugui_rect_t bot = ugui_cut_bottom(&inner, bot_h);
    int fby = bot.y + (bot_h - 22 * sc) / 2;
    int fbw = 74 * sc;
    int rx = bot.x + bot.w;

    const char *prim_lbl = fd->confirm_overwrite ? "&Overwrite" :
                           fd->mkdir_active ? "&Create" :
                           (fd->mode == FDIALOG_SAVE_AS) ? "&Save" :
                           (fd->mode == FDIALOG_OPEN_DIR) ? "&Select" : "&Open";
    rx -= fbw;
    ugui_button(s, ctx, (ugui_rect_t){ (int16_t)rx, (int16_t)fby, (int16_t)fbw, (int16_t)(22 * sc) },
                prim_lbl, (uint16_t)(base_id + FD_ID_PRIMARY), true);

    if (!fd->confirm_overwrite && !fd->mkdir_active && fd->mode == FDIALOG_OPEN_ANY) {
        int odw = 88 * sc;
        rx -= odw + 6 * sc;
        ugui_button(s, ctx, (ugui_rect_t){ (int16_t)rx, (int16_t)fby, (int16_t)odw, (int16_t)(22 * sc) },
                    "Open &Dir", (uint16_t)(base_id + FD_ID_OPEN_DIR), false);
    }

    int cw = 64 * sc;
    rx -= cw + 6 * sc;
    ugui_button(s, ctx, (ugui_rect_t){ (int16_t)rx, (int16_t)fby, (int16_t)cw, (int16_t)(22 * sc) },
                "Cancel", (uint16_t)(base_id + FD_ID_CANCEL), false);

    if (fd->status[0] && rx - bot.x > 40 * sc) {
        ugui_surface_t ss = ugui_clip(s, (ugui_rect_t){ bot.x, bot.y, (int16_t)(rx - bot.x - 4 * sc), bot.h });
        ugui_text_serif(&ss, bot.x, bot.y + (bot_h - lh) / 2, fd->status,
                        (uint32_t)strlen(fd->status), false, false, false);
    }

    /* Optional prompt / text field row above bottom buttons */
    if (fd->confirm_overwrite) {
        ugui_rect_t pr = ugui_cut_bottom(&inner, 24 * sc);
        char msg[128];
        ksnprintf(msg, sizeof(msg), "Overwrite '%s'?", fd->name_buf);
        ugui_text_serif(s, pr.x, pr.y + (pr.h - lh) / 2, msg, (uint32_t)strlen(msg),
                        true, false, false);
        ugui_cut_bottom(&inner, 4 * sc);
    } else if (fd->mkdir_active || fd->mode == FDIALOG_SAVE_AS) {
        ugui_rect_t fr = ugui_cut_bottom(&inner, 24 * sc);
        const char *lbl = fd->mkdir_active ? "New folder:" : "Name:";
        int lw = ugui_text_serif(s, fr.x, fr.y + (fr.h - lh) / 2, lbl,
                                 (uint32_t)strlen(lbl), false, false, false);
        int tfx = fr.x + lw + 6 * sc;
        ugui_rect_t tfr = { (int16_t)tfx, fr.y, (int16_t)(fr.x + fr.w - tfx), fr.h };
        const ugui_text_t *tf = fd->mkdir_active ? &fd->mkdir_tf : &fd->name_tf;
        if (fd->mkdir_active || fd->focus_name) {
            ugui_set_focus(ctx, (uint16_t)(base_id + FD_ID_TEXT), 0);
        }
        ugui_textfield(s, ctx, tfr, tf, (uint16_t)(base_id + FD_ID_TEXT));
        ugui_cut_bottom(&inner, 4 * sc);
    }

    /* Directory listing */
    ugui_cut_bottom(&inner, 4 * sc);
    fd_draw_frame(s, inner, 1, 160u, CANVAS1_BLACK);
    ugui_rect_t list_r = {
        (int16_t)(inner.x + 1),
        (int16_t)(inner.y + 1),
        (int16_t)(inner.w - 2),
        (int16_t)(inner.h - 2)
    };
    int row_h = 22 * sc;
    int total_h = (int)fd->entry_count * row_h;
    ugui_rect_t sb = { 0, 0, 0, 0 };
    if (total_h > list_r.h && list_r.w > 12 * sc) {
        sb = ugui_cut_right(&list_r, 5 * sc);
    }
    fd->last_list_h = list_r.h;
    fd_row_ctx_t rc = { .fd = fd, .base_id = base_id };
    ugui_vlist(s, ctx, list_r, (int)fd->entry_count, row_h,
               &fd->scroll_px, fd_draw_row_cb, &rc);
    if (sb.w > 0) {
        ugui_scrollbar(s, sb, fd->scroll_px, total_h, list_r.h);
    }
}

void file_dialog_draw(file_dialog_t *fd, const ugui_surface_t *s,
                      ugui_ctx_t *ctx, uint16_t base_id) {
    file_dialog_draw_ex(fd, s, ctx, base_id, true);
}

static file_dialog_res_t fd_enter_dir(file_dialog_t *fd, const char *name) {
    char next[256];
    fd_join_path(fd->cur_dir, name, next, sizeof(next));
    ksnprintf(fd->cur_dir, sizeof(fd->cur_dir), "%s", next);
    fd_normalize_dir(fd->cur_dir);
    fd_scan_dir(fd);
    return FDIALOG_REDRAW;
}

static file_dialog_res_t fd_go_up(file_dialog_t *fd) {
    if (!fd_can_go_up(fd->cur_dir)) return FDIALOG_NONE;
    char parent[256];
    fd_parent_dir(fd->cur_dir, parent, sizeof(parent));
    ksnprintf(fd->cur_dir, sizeof(fd->cur_dir), "%s", parent);
    fd_scan_dir(fd);
    return FDIALOG_REDRAW;
}

static file_dialog_res_t fd_commit_save(file_dialog_t *fd, bool force_overwrite) {
    if (!fd->name_buf[0]) {
        ksnprintf(fd->status, sizeof(fd->status), "Enter a filename");
        return FDIALOG_REDRAW;
    }
    char target[384];
    fd_join_path(fd->cur_dir, fd->name_buf, target, sizeof(target));
    if (!force_overwrite) {
        vfs_stat_t st;
        if (vfs_stat(target, &st) >= 0) {
            if (st.is_dir) {
                ksnprintf(fd->status, sizeof(fd->status), "Name is a folder");
                return FDIALOG_REDRAW;
            }
            fd->confirm_overwrite = true;
            return FDIALOG_REDRAW;
        }
    }
    ksnprintf(fd->result_path, sizeof(fd->result_path), "%s", target);
    fd->result_is_dir = false;
    file_dialog_close(fd);
    return FDIALOG_CONFIRMED;
}

static file_dialog_res_t fd_commit_mkdir(file_dialog_t *fd) {
    if (!fd->mkdir_buf[0]) {
        fd->mkdir_active = false;
        return FDIALOG_REDRAW;
    }
    char target[384];
    fd_join_path(fd->cur_dir, fd->mkdir_buf, target, sizeof(target));
    if (vfs_mkdir(target) < 0) {
        ksnprintf(fd->status, sizeof(fd->status), "Mkdir failed");
        return FDIALOG_REDRAW;
    }
    fd->mkdir_active = false;
    fd->mkdir_buf[0] = '\0';
    ugui_text_init(&fd->mkdir_tf, fd->mkdir_buf, sizeof(fd->mkdir_buf));
    ksnprintf(fd->cur_dir, sizeof(fd->cur_dir), "%s", target);
    fd_scan_dir(fd);
    return FDIALOG_REDRAW;
}

static file_dialog_res_t fd_activate_primary(file_dialog_t *fd) {
    if (fd->confirm_overwrite) {
        return fd_commit_save(fd, true);
    }
    if (fd->mkdir_active) {
        return fd_commit_mkdir(fd);
    }
    if (fd->mode == FDIALOG_SAVE_AS) {
        if (!fd->focus_name && fd->sel >= 0 && (uint32_t)fd->sel < fd->entry_count &&
            fd->entries[fd->sel].is_dir) {
            return fd_enter_dir(fd, fd->entries[fd->sel].name);
        }
        return fd_commit_save(fd, false);
    }
    if (fd->mode == FDIALOG_OPEN_DIR) {
        if (fd->sel >= 0 && (uint32_t)fd->sel < fd->entry_count && fd->entries[fd->sel].is_dir) {
            fd_join_path(fd->cur_dir, fd->entries[fd->sel].name,
                         fd->result_path, sizeof(fd->result_path));
        } else {
            ksnprintf(fd->result_path, sizeof(fd->result_path), "%s", fd->cur_dir);
        }
        fd->result_is_dir = true;
        file_dialog_close(fd);
        return FDIALOG_CONFIRMED;
    }
    /* FDIALOG_OPEN_FILE or FDIALOG_OPEN_ANY */
    if (fd->sel >= 0 && (uint32_t)fd->sel < fd->entry_count) {
        const file_dialog_entry_t *e = &fd->entries[fd->sel];
        if (e->is_dir) {
            return fd_enter_dir(fd, e->name);
        }
        fd_join_path(fd->cur_dir, e->name, fd->result_path, sizeof(fd->result_path));
        fd->result_is_dir = false;
        file_dialog_close(fd);
        return FDIALOG_CONFIRMED;
    }
    return FDIALOG_NONE;
}

static file_dialog_res_t fd_activate_open_cur_dir(file_dialog_t *fd) {
    if (fd->sel >= 0 && (uint32_t)fd->sel < fd->entry_count && fd->entries[fd->sel].is_dir) {
        fd_join_path(fd->cur_dir, fd->entries[fd->sel].name,
                     fd->result_path, sizeof(fd->result_path));
    } else {
        ksnprintf(fd->result_path, sizeof(fd->result_path), "%s", fd->cur_dir);
    }
    fd->result_is_dir = true;
    file_dialog_close(fd);
    return FDIALOG_CONFIRMED;
}

file_dialog_res_t file_dialog_key(file_dialog_t *fd, uint32_t key, uint8_t mods) {
    if (!fd || !fd->open) return FDIALOG_NONE;

    if (key == 0x1Bu) {
        if (fd->confirm_overwrite) {
            fd->confirm_overwrite = false;
            return FDIALOG_REDRAW;
        }
        if (fd->mkdir_active) {
            fd->mkdir_active = false;
            return FDIALOG_REDRAW;
        }
        file_dialog_close(fd);
        return FDIALOG_CANCELLED;
    }

    if (fd->confirm_overwrite) {
        if (key == '\r' || key == '\n') return fd_commit_save(fd, true);
        return FDIALOG_NONE;
    }

    if (fd->mkdir_active) {
        ugui_text_ev_t tev = ugui_text_key(&fd->mkdir_tf, key, mods);
        if (tev == UGUI_TEXT_SUBMIT) return fd_commit_mkdir(fd);
        if (tev == UGUI_TEXT_CANCEL) { fd->mkdir_active = false; return FDIALOG_REDRAW; }
        if (tev != UGUI_TEXT_NONE) return FDIALOG_REDRAW;
        return FDIALOG_NONE;
    }

    if (key == '\t' && fd->mode == FDIALOG_SAVE_AS) {
        fd->focus_name = !fd->focus_name;
        return FDIALOG_REDRAW;
    }

    if (mods & KMOD_ALT) {
        uint32_t lc = (key >= 'A' && key <= 'Z') ? (key + 32u) : key;
        if (lc == 'o' || lc == 's') return fd_activate_primary(fd);
        if (lc == 'd' && fd->mode == FDIALOG_OPEN_ANY) return fd_activate_open_cur_dir(fd);
    }

    if (fd->mode == FDIALOG_SAVE_AS && fd->focus_name) {
        ugui_text_ev_t tev = ugui_text_key(&fd->name_tf, key, mods);
        if (tev == UGUI_TEXT_SUBMIT) return fd_commit_save(fd, false);
        if (tev != UGUI_TEXT_NONE) return FDIALOG_REDRAW;
    }

    int n = (int)fd->entry_count;
    int sc = fd->last_scale > 0 ? fd->last_scale : 1;
    int row_h = 22 * sc;
    int page = fd->last_list_h > row_h ? fd->last_list_h / row_h : 8;

    if (key == KEY_UP || (!fd->focus_name && key == 'k')) {
        if (n > 0 && fd->sel > 0) {
            fd->sel--;
            fd_reveal_sel(fd);
            return FDIALOG_REDRAW;
        }
        return FDIALOG_NONE;
    }
    if (key == KEY_DOWN || (!fd->focus_name && key == 'j')) {
        if (n > 0 && fd->sel + 1 < n) {
            fd->sel++;
            fd_reveal_sel(fd);
            return FDIALOG_REDRAW;
        }
        return FDIALOG_NONE;
    }
    if (key == KEY_PGUP) {
        if (n > 0) {
            fd->sel = (fd->sel > page) ? (fd->sel - page) : 0;
            fd_reveal_sel(fd);
            return FDIALOG_REDRAW;
        }
        return FDIALOG_NONE;
    }
    if (key == KEY_PGDN) {
        if (n > 0) {
            fd->sel = (fd->sel + page < n) ? (fd->sel + page) : (n - 1);
            fd_reveal_sel(fd);
            return FDIALOG_REDRAW;
        }
        return FDIALOG_NONE;
    }
    if (key == KEY_HOME && n > 0) {
        fd->sel = 0;
        fd_reveal_sel(fd);
        return FDIALOG_REDRAW;
    }
    if (key == KEY_END && n > 0) {
        fd->sel = n - 1;
        fd_reveal_sel(fd);
        return FDIALOG_REDRAW;
    }
    if (key == KEY_LEFT || key == '\b' || key == 0x7Fu) {
        return fd_go_up(fd);
    }
    if (key == KEY_RIGHT && fd->sel >= 0 && (uint32_t)fd->sel < fd->entry_count &&
        fd->entries[fd->sel].is_dir) {
        return fd_enter_dir(fd, fd->entries[fd->sel].name);
    }
    if (key == '\r' || key == '\n') {
        return fd_activate_primary(fd);
    }

    if (!fd->focus_name && !(mods & (KMOD_CTRL | KMOD_ALT | KMOD_SUPER)) && n > 0 &&
        ((key >= 'a' && key <= 'z') || (key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9'))) {
        char want = fd_lower((char)key);
        int start = fd->sel >= 0 ? fd->sel : 0;
        for (int off = 1; off <= n; off++) {
            int idx = (start + off) % n;
            if (fd_lower(fd->entries[idx].name[0]) == want) {
                fd->sel = idx;
                fd_reveal_sel(fd);
                return FDIALOG_REDRAW;
            }
        }
    }
    return FDIALOG_NONE;
}

file_dialog_res_t file_dialog_tap(file_dialog_t *fd, ugui_ctx_t *ctx,
                                  int x, int y, uint16_t base_id) {
    if (!fd || !fd->open || !ctx) return FDIALOG_NONE;
    int16_t idx = -1;
    uint16_t hit = ugui_hit_test(ctx, x, y, &idx);
    if (hit < base_id) return FDIALOG_NONE;
    uint16_t rel = (uint16_t)(hit - base_id);

    if (rel == FD_ID_CANCEL) {
        if (fd->confirm_overwrite) { fd->confirm_overwrite = false; return FDIALOG_REDRAW; }
        if (fd->mkdir_active) { fd->mkdir_active = false; return FDIALOG_REDRAW; }
        file_dialog_close(fd);
        return FDIALOG_CANCELLED;
    }
    if (rel == FD_ID_PRIMARY) {
        return fd_activate_primary(fd);
    }
    if (rel == FD_ID_OPEN_DIR && fd->mode == FDIALOG_OPEN_ANY) {
        return fd_activate_open_cur_dir(fd);
    }
    if (rel == FD_ID_UP) {
        fd->mkdir_active = false;
        fd->confirm_overwrite = false;
        return fd_go_up(fd);
    }
    if (rel >= FD_ID_VOL0 && rel < FD_ID_VOL0 + FD_ID_VOL_MAX) {
        const char *vols[FD_ID_VOL_MAX];
        int nv = fd_list_volumes(vols, FD_ID_VOL_MAX);
        int vi = (int)(rel - FD_ID_VOL0);
        if (vi >= 0 && vi < nv) {
            fd->mkdir_active = false;
            fd->confirm_overwrite = false;
            ksnprintf(fd->cur_dir, sizeof(fd->cur_dir), "%s", vols[vi]);
            fd_scan_dir(fd);
            return FDIALOG_REDRAW;
        }
        return FDIALOG_NONE;
    }
    if (rel == FD_ID_MKDIR && fd->mode != FDIALOG_OPEN_FILE) {
        fd->mkdir_active = !fd->mkdir_active;
        fd->confirm_overwrite = false;
        if (fd->mkdir_active) {
            fd->mkdir_buf[0] = '\0';
            ugui_text_init(&fd->mkdir_tf, fd->mkdir_buf, sizeof(fd->mkdir_buf));
        }
        return FDIALOG_REDRAW;
    }
    if (rel == FD_ID_TEXT && fd->mode == FDIALOG_SAVE_AS) {
        fd->focus_name = true;
        return FDIALOG_REDRAW;
    }
    if (rel == FD_ID_ROW && idx >= 0 && (uint32_t)idx < fd->entry_count) {
        fd->focus_name = false;
        if (idx == fd->sel) {
            const file_dialog_entry_t *e = &fd->entries[idx];
            if (e->is_dir) return fd_enter_dir(fd, e->name);
            if (fd->mode == FDIALOG_SAVE_AS) {
                ksnprintf(fd->name_buf, sizeof(fd->name_buf), "%s", e->name);
                fd->name_tf.len = (uint16_t)strlen(fd->name_buf);
                fd->name_tf.caret = fd->name_tf.len;
                fd->name_tf.anchor = fd->name_tf.len;
                return fd_commit_save(fd, false);
            }
            return fd_activate_primary(fd);
        }
        fd->sel = idx;
        if (fd->mode == FDIALOG_SAVE_AS && !fd->entries[idx].is_dir) {
            ksnprintf(fd->name_buf, sizeof(fd->name_buf), "%s", fd->entries[idx].name);
            fd->name_tf.len = (uint16_t)strlen(fd->name_buf);
            fd->name_tf.caret = fd->name_tf.len;
            fd->name_tf.anchor = fd->name_tf.len;
        }
        return FDIALOG_REDRAW;
    }
    return FDIALOG_NONE;
}

file_dialog_res_t file_dialog_scroll(file_dialog_t *fd, int delta_px) {
    if (!fd || !fd->open || delta_px == 0) return FDIALOG_NONE;
    int sc = fd->last_scale > 0 ? fd->last_scale : 1;
    int row_h = 22 * sc;
    int total_h = (int)fd->entry_count * row_h;
    int max_scroll = total_h - fd->last_list_h;
    if (max_scroll < 0) max_scroll = 0;
    int ny = fd->scroll_px + delta_px;
    if (ny < 0) ny = 0;
    if (ny > max_scroll) ny = max_scroll;
    if (ny == fd->scroll_px) return FDIALOG_NONE;
    fd->scroll_px = ny;
    return FDIALOG_REDRAW;
}
