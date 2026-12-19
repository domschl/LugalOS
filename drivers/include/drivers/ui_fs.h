#ifndef LUGALOS_DRIVERS_UI_FS_H
#define LUGALOS_DRIVERS_UI_FS_H

/* drivers/include/drivers/ui_fs.h — Shared UI Path & ASCII Case-Folding Helpers
 *
 * Freestanding C, zero FPU, zero writable statics.
 * Shared across file_dialog, writer_vault, launcher_view, shortcuts,
 * reader_view, and writer_view.
 */

#include <stdbool.h>
#include <stddef.h>

static inline char ui_ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

int ui_ci_strcmp(const char *a, const char *b);
bool ui_ci_ends_with_n(const char *name, const char *ext, size_t ext_len);
bool ui_ci_ends_with(const char *name, const char *ext);
bool ui_ci_contains(const char *hay, const char *needle);
bool ui_ext_matches_filter(const char *name, const char *filter);

const char *ui_path_last_slash(const char *s);
const char *ui_path_basename(const char *path);
void ui_path_strip_trailing_slashes(char *path);
bool ui_path_join(char *out, size_t cap, const char *dir, const char *name);
void ui_path_parent(const char *dir, char *out, size_t cap);

#endif /* LUGALOS_DRIVERS_UI_FS_H */
