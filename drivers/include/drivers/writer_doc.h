#ifndef LUGALOS_DRIVERS_WRITER_DOC_H
#define LUGALOS_DRIVERS_WRITER_DOC_H

/* drivers/include/drivers/writer_doc.h — Writer Document Buffer, Undo Ring & Block Indexer
 *
 * Freestanding C, zero FPU, zero writable statics.
 * All large buffers live in bulk/PSRAM pages via palloc_pages_bulk().
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lugalos_config.h"

/* Platform-scaled resource limits */
#if defined(CONFIG_BOARD_ESP32C6) || (defined(CONFIG_BOARD_RP2350) && !defined(CONFIG_LCD_PCLK_GPIO))
#define WRITER_MAX_INSTANCES   0
#define WRITER_HAS_AA          0
#define WRITER_MAX_DOC_BYTES   0u
#define WRITER_UNDO_BYTES      0u
#define WRITER_UNDO_RECS       0u
#define WRITER_MAX_BLOCKS      0u
#elif defined(CONFIG_BOARD_RP2350)
#define WRITER_MAX_INSTANCES   1
#define WRITER_HAS_AA          0
#define WRITER_MAX_DOC_BYTES   (256u * 1024u)
#define WRITER_UNDO_BYTES      (16u * 1024u)
#define WRITER_UNDO_RECS       256u
#define WRITER_MAX_BLOCKS      2048u
#elif defined(CONFIG_BOARD_ESP32P4)
#define WRITER_MAX_INSTANCES   2
#define WRITER_HAS_AA          1
#define WRITER_MAX_DOC_BYTES   (1024u * 1024u)
#define WRITER_UNDO_BYTES      (64u * 1024u)
#define WRITER_UNDO_RECS       512u
#define WRITER_MAX_BLOCKS      8192u
#elif defined(CONFIG_BOARD_VISIONFIVE2) || defined(LUGALOS_HOST_UI) || defined(LUGALOS_HOST_TEST)
#define WRITER_MAX_INSTANCES   4
#define WRITER_HAS_AA          1
#define WRITER_MAX_DOC_BYTES   (4u * 1024u * 1024u)
#define WRITER_UNDO_BYTES      (256u * 1024u)
#define WRITER_UNDO_RECS       1024u
#define WRITER_MAX_BLOCKS      32768u
#else
#define WRITER_MAX_INSTANCES   2
#define WRITER_HAS_AA          1
#define WRITER_MAX_DOC_BYTES   (256u * 1024u)
#define WRITER_UNDO_BYTES      (16u * 1024u)
#define WRITER_UNDO_RECS       256u
#define WRITER_MAX_BLOCKS      2048u
#endif

typedef enum {
    WBLK_BLANK = 0,
    WBLK_PARAGRAPH,
    WBLK_HEADING,
    WBLK_LIST,
    WBLK_QUOTE,
    WBLK_CODE,
    WBLK_MATH,
    WBLK_TABLE,
    WBLK_HRULE,
    WBLK_FOOTNOTE,
} writer_block_type_t;

enum {
    WBLK_MODE_UNMEASURED = 0,
    WBLK_MODE_RENDERED   = 1,
    WBLK_MODE_RAW        = 2,
};

typedef struct {
    uint32_t byte_start;
    uint32_t byte_end;
    int32_t  y;
    int32_t  h;
    uint8_t  type;
    uint8_t  rendered_mode;
    uint8_t  dirty;
    uint8_t  _pad;
} writer_block_t;

typedef struct {
    uint32_t pos;
    uint32_t old_len;
    uint32_t new_len;
    uint32_t old_off;
    uint32_t new_off;
    uint32_t arena_start;
    uint32_t arena_end;
    uint32_t caret_before;
    uint32_t caret_after;
    uint32_t gen_before;
    uint32_t gen_after;
    uint8_t  coalescible;
} writer_undo_rec_t;

typedef struct {
    writer_undo_rec_t *recs;
    uint32_t           rec_cap;
    uint32_t           rec_pages;
    uint8_t           *arena;
    uint32_t           arena_cap;
    uint32_t           arena_pages;
    uint32_t           head;
    uint32_t           cur;
    uint32_t           tail;
    uint32_t           arena_head;
    uint32_t           arena_tail;
    bool               break_next;
} writer_undo_t;

typedef struct {
    char           *buf;
    uint32_t        len;
    uint32_t        cap_bytes;
    uint32_t        cap_pages;

    writer_block_t *blocks;
    uint32_t        block_count;
    uint32_t        block_cap;
    uint32_t        block_pages;

    writer_undo_t   undo;
    uint32_t        edit_gen;
    uint32_t        saved_gen;
} writer_doc_t;

bool writer_doc_init(writer_doc_t *doc);
void writer_doc_free(writer_doc_t *doc);

bool writer_doc_load_mem(writer_doc_t *doc, const char *data, uint32_t len);
bool writer_doc_load_file(writer_doc_t *doc, const char *path);
bool writer_doc_save_file(writer_doc_t *doc, const char *path);

bool writer_doc_replace(writer_doc_t *doc,
                        uint32_t pos, uint32_t del_len,
                        const char *ins, uint32_t ins_len,
                        uint32_t caret_before, uint32_t caret_after,
                        bool coalescible);

bool writer_doc_undo(writer_doc_t *doc, uint32_t *out_caret);
bool writer_doc_redo(writer_doc_t *doc, uint32_t *out_caret);
void writer_doc_break_undo(writer_doc_t *doc);

static inline bool writer_doc_is_dirty(const writer_doc_t *doc) {
    return doc && (doc->edit_gen != doc->saved_gen);
}

uint32_t writer_utf8_prev(const writer_doc_t *doc, uint32_t pos);
uint32_t writer_utf8_next(const writer_doc_t *doc, uint32_t pos);
uint32_t writer_utf8_clamp(const writer_doc_t *doc, uint32_t pos);
uint32_t writer_word_prev(const writer_doc_t *doc, uint32_t pos);
uint32_t writer_word_next(const writer_doc_t *doc, uint32_t pos);
uint32_t writer_line_start(const writer_doc_t *doc, uint32_t pos);
uint32_t writer_line_end(const writer_doc_t *doc, uint32_t pos);

bool writer_doc_reindex(writer_doc_t *doc);
int  writer_doc_block_at(const writer_doc_t *doc, uint32_t byte_pos);

#endif /* LUGALOS_DRIVERS_WRITER_DOC_H */
