#ifndef LUGALOS_DRIVERS_WRITER_VAULT_H
#define LUGALOS_DRIVERS_WRITER_VAULT_H

/* drivers/include/drivers/writer_vault.h — Directory-Tree Vault Index & Note Ops
 *
 * Freestanding C, zero FPU, zero writable statics.
 * All entry and visibility arrays live in bulk/PSRAM pages via palloc_pages_bulk().
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lugalos_config.h"

#if defined(CONFIG_BOARD_ESP32C6) || (defined(CONFIG_BOARD_RP2350) && !defined(CONFIG_LCD_PCLK_GPIO))
#define WRITER_VAULT_MAX_ENTRIES 0u
#elif defined(CONFIG_BOARD_RP2350)
#define WRITER_VAULT_MAX_ENTRIES 512u
#elif defined(CONFIG_BOARD_ESP32P4)
#define WRITER_VAULT_MAX_ENTRIES 2048u
#elif defined(CONFIG_BOARD_VISIONFIVE2) || defined(LUGALOS_HOST_UI) || defined(LUGALOS_HOST_TEST)
#define WRITER_VAULT_MAX_ENTRIES 8192u
#else
#define WRITER_VAULT_MAX_ENTRIES 512u
#endif

#define WRITER_VAULT_MAX_DEPTH 8

typedef enum {
    VAULT_FILTER_NOTES  = 0,
    VAULT_FILTER_READER = 1,
} writer_vault_filter_t;

typedef struct {
    char     rel_path[256];
    char     name[96];
    uint8_t  depth;
    uint8_t  is_dir;
    uint8_t  expanded;
    uint8_t  visible;
    uint8_t  scanned;
    int16_t  parent_idx;
    int16_t  first_child;
    int16_t  next_sibling;
} writer_vault_entry_t;

typedef struct {
    char                  root[256];
    writer_vault_entry_t *entries;
    uint32_t              entry_count;
    uint32_t              entry_cap;
    uint32_t              entry_pages;

    uint16_t             *vis_map;
    uint32_t              vis_count;
    uint32_t              vis_pages;

    int16_t               first_root;
    uint8_t               filter_mode;
    bool                  active;
} writer_vault_t;

bool writer_vault_init(writer_vault_t *v);
void writer_vault_free(writer_vault_t *v);
void writer_vault_set_filter(writer_vault_t *v, writer_vault_filter_t mode);

bool writer_vault_scan(writer_vault_t *v, const char *root_dir);
bool writer_vault_ensure_all_scanned(writer_vault_t *v);
void writer_vault_rebuild_visible(writer_vault_t *v);
bool writer_vault_toggle_dir(writer_vault_t *v, int entry_idx);

void writer_vault_full_path(const writer_vault_t *v, int entry_idx, char *out, size_t cap);
int  writer_vault_find_path(const writer_vault_t *v, const char *full_path);
void writer_vault_row_tree_info(const writer_vault_t *v, int vis_idx,
                                uint8_t *out_is_last, uint16_t *out_anc_mask);

int  writer_vault_resolve_link(const writer_vault_t *v, const char *cur_full_path,
                               const char *target, char *out_full_path, size_t cap);
int  writer_vault_filter(const writer_vault_t *v, const char *query,
                         uint16_t *out_indices, int max_out);

bool writer_vault_create_note(writer_vault_t *v, const char *dir_rel, const char *name,
                              char *out_full_path, size_t cap);
bool writer_vault_create_folder(writer_vault_t *v, const char *dir_rel, const char *name);
bool writer_vault_rename(writer_vault_t *v, int entry_idx, const char *new_name,
                         char *out_full_path, size_t cap);
bool writer_vault_delete(writer_vault_t *v, int entry_idx);

#endif /* LUGALOS_DRIVERS_WRITER_VAULT_H */
