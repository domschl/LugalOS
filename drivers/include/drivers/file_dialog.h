#ifndef LUGALOS_DRIVERS_FILE_DIALOG_H
#define LUGALOS_DRIVERS_FILE_DIALOG_H

/* drivers/include/drivers/file_dialog.h — Reusable Macintosh-style File Dialog
 *
 * Freestanding C, zero FPU, zero writable statics.
 * Supports Open File, Open Folder, Open File/Folder, and Save As modes.
 * Entry buffer is allocated in bulk/PSRAM on open and freed on close.
 */

#include <stdbool.h>
#include <stdint.h>

#include "drivers/ugui.h"

typedef enum {
    FDIALOG_OPEN_FILE = 0,
    FDIALOG_OPEN_DIR,
    FDIALOG_OPEN_ANY,
    FDIALOG_SAVE_AS,
} file_dialog_mode_t;

typedef enum {
    FDIALOG_NONE = 0,
    FDIALOG_REDRAW,
    FDIALOG_CONFIRMED,
    FDIALOG_CANCELLED,
} file_dialog_res_t;

typedef struct {
    char    name[96];
    uint8_t is_dir;
} file_dialog_entry_t;

typedef struct {
    bool                 open;
    file_dialog_mode_t   mode;
    char                 title[48];
    char                 cur_dir[256];
    char                 ext_filter[64];
    char                 name_buf[96];
    ugui_text_t          name_tf;
    char                 mkdir_buf[64];
    ugui_text_t          mkdir_tf;
    bool                 mkdir_active;
    bool                 confirm_overwrite;
    bool                 focus_name;
    file_dialog_entry_t *entries;
    uint32_t             entry_count;
    uint32_t             entry_cap;
    uint32_t             entry_pages;
    int                  sel;
    int                  scroll_px;
    int                  last_list_h;
    int                  last_scale;
    char                 status[64];
    char                 result_path[384];
    bool                 result_is_dir;
} file_dialog_t;

void file_dialog_open(file_dialog_t *fd, file_dialog_mode_t mode,
                      const char *title, const char *start_dir,
                      const char *init_name, const char *ext_filter);
void file_dialog_close(file_dialog_t *fd);
bool file_dialog_is_open(const file_dialog_t *fd);
bool file_dialog_wants_osk(const file_dialog_t *fd);
void file_dialog_draw(file_dialog_t *fd, const ugui_surface_t *s,
                      ugui_ctx_t *ctx, uint16_t base_id);
void file_dialog_draw_ex(file_dialog_t *fd, const ugui_surface_t *s,
                         ugui_ctx_t *ctx, uint16_t base_id, bool dim_bg);
file_dialog_res_t file_dialog_key(file_dialog_t *fd, uint32_t key, uint8_t mods);
file_dialog_res_t file_dialog_tap(file_dialog_t *fd, ugui_ctx_t *ctx,
                                  int x, int y, uint16_t base_id);
file_dialog_res_t file_dialog_scroll(file_dialog_t *fd, int delta_px);

#endif /* LUGALOS_DRIVERS_FILE_DIALOG_H */
