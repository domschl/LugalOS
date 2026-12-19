/* drivers/writer_doc.c — UTF-8 Document Buffer, Undo/Redo Ring & Markdown Block Indexer
 *
 * Freestanding C, zero FPU, zero writable statics.
 * All document, block-index, and undo-ring storage is allocated in bulk/PSRAM pages.
 */

#include "drivers/writer_doc.h"
#include "fs/markdown.h"
#include "fs/vfs.h"
#include "kernel/palloc.h"

#include <string.h>

#define WDOC_PAGE_SIZE 4096u

static bool writer_doc_reindex(writer_doc_t *doc);

static void undo_clear(writer_undo_t *u) {
    u->head = 0;
    u->cur = 0;
    u->tail = 0;
    u->arena_head = 0;
    u->arena_tail = 0;
    u->break_next = true;
}

static bool doc_ensure_cap(writer_doc_t *doc, uint32_t need_len) {
    if (need_len > WRITER_MAX_DOC_BYTES) return false;
    uint32_t need_bytes = need_len + 1u;
    if (need_bytes <= doc->cap_bytes) return true;

    uint32_t new_pages = doc->cap_pages ? doc->cap_pages : 2u;
    while (new_pages * WDOC_PAGE_SIZE < need_bytes) {
        if (new_pages > (WRITER_MAX_DOC_BYTES + WDOC_PAGE_SIZE) / WDOC_PAGE_SIZE) {
            new_pages = (WRITER_MAX_DOC_BYTES + WDOC_PAGE_SIZE) / WDOC_PAGE_SIZE;
            break;
        }
        new_pages *= 2u;
    }
    uint32_t max_pages = (WRITER_MAX_DOC_BYTES + WDOC_PAGE_SIZE) / WDOC_PAGE_SIZE;
    if (new_pages > max_pages) new_pages = max_pages;
    if (new_pages * WDOC_PAGE_SIZE < need_bytes) return false;

    char *nb = (char *)palloc_pages_bulk(new_pages);
    if (!nb) return false;
    if (doc->buf && doc->len > 0) {
        memcpy(nb, doc->buf, doc->len);
    }
    nb[doc->len] = '\0';
    if (doc->buf) {
        palloc_free(doc->buf, doc->cap_pages);
    }
    doc->buf = nb;
    doc->cap_pages = new_pages;
    doc->cap_bytes = new_pages * WDOC_PAGE_SIZE;
    return true;
}

bool writer_doc_init(writer_doc_t *doc) {
    if (!doc) return false;
    memset(doc, 0, sizeof(*doc));

    if (!doc_ensure_cap(doc, 0)) {
        writer_doc_free(doc);
        return false;
    }

    uint32_t blk_bytes = WRITER_MAX_BLOCKS * (uint32_t)sizeof(writer_block_t);
    uint32_t blk_pages = (blk_bytes + WDOC_PAGE_SIZE - 1u) / WDOC_PAGE_SIZE;
    if (blk_pages == 0) blk_pages = 1u;
    doc->blocks = (writer_block_t *)palloc_pages_bulk(blk_pages);
    if (!doc->blocks) {
        writer_doc_free(doc);
        return false;
    }
    doc->block_pages = blk_pages;
    doc->block_cap = (blk_pages * WDOC_PAGE_SIZE) / (uint32_t)sizeof(writer_block_t);
    if (doc->block_cap > WRITER_MAX_BLOCKS) doc->block_cap = WRITER_MAX_BLOCKS;

    uint32_t rec_bytes = WRITER_UNDO_RECS * (uint32_t)sizeof(writer_undo_rec_t);
    uint32_t rec_pages = (rec_bytes + WDOC_PAGE_SIZE - 1u) / WDOC_PAGE_SIZE;
    if (rec_pages == 0) rec_pages = 1u;
    doc->undo.recs = (writer_undo_rec_t *)palloc_pages_bulk(rec_pages);
    if (!doc->undo.recs) {
        writer_doc_free(doc);
        return false;
    }
    doc->undo.rec_pages = rec_pages;
    doc->undo.rec_cap = WRITER_UNDO_RECS;

    uint32_t arena_pages = (WRITER_UNDO_BYTES + WDOC_PAGE_SIZE - 1u) / WDOC_PAGE_SIZE;
    if (arena_pages == 0) arena_pages = 1u;
    doc->undo.arena = (uint8_t *)palloc_pages_bulk(arena_pages);
    if (!doc->undo.arena) {
        writer_doc_free(doc);
        return false;
    }
    doc->undo.arena_pages = arena_pages;
    doc->undo.arena_cap = arena_pages * WDOC_PAGE_SIZE;

    undo_clear(&doc->undo);
    writer_doc_reindex(doc);
    return true;
}

void writer_doc_free(writer_doc_t *doc) {
    if (!doc) return;
    if (doc->buf) palloc_free(doc->buf, doc->cap_pages);
    if (doc->blocks) palloc_free(doc->blocks, doc->block_pages);
    if (doc->undo.recs) palloc_free(doc->undo.recs, doc->undo.rec_pages);
    if (doc->undo.arena) palloc_free(doc->undo.arena, doc->undo.arena_pages);
    memset(doc, 0, sizeof(*doc));
}

static bool is_utf8_cont(uint8_t b) {
    return (b & 0xC0u) == 0x80u;
}

uint32_t writer_utf8_clamp(const writer_doc_t *doc, uint32_t pos) {
    if (!doc || !doc->buf) return 0;
    if (pos >= doc->len) return doc->len;
    while (pos > 0 && is_utf8_cont((uint8_t)doc->buf[pos])) {
        pos--;
    }
    return pos;
}

uint32_t writer_utf8_prev(const writer_doc_t *doc, uint32_t pos) {
    if (!doc || !doc->buf || pos == 0) return 0;
    if (pos > doc->len) pos = doc->len;
    pos--;
    while (pos > 0 && is_utf8_cont((uint8_t)doc->buf[pos])) {
        pos--;
    }
    return pos;
}

uint32_t writer_utf8_next(const writer_doc_t *doc, uint32_t pos) {
    if (!doc || !doc->buf) return 0;
    if (pos >= doc->len) return doc->len;
    pos++;
    while (pos < doc->len && is_utf8_cont((uint8_t)doc->buf[pos])) {
        pos++;
    }
    return pos;
}

static bool is_word_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

uint32_t writer_word_prev(const writer_doc_t *doc, uint32_t pos) {
    if (!doc || !doc->buf) return 0;
    pos = writer_utf8_clamp(doc, pos);
    while (pos > 0 && is_word_space(doc->buf[pos - 1])) {
        pos = writer_utf8_prev(doc, pos);
    }
    while (pos > 0 && !is_word_space(doc->buf[pos - 1])) {
        pos = writer_utf8_prev(doc, pos);
    }
    return pos;
}

uint32_t writer_word_next(const writer_doc_t *doc, uint32_t pos) {
    if (!doc || !doc->buf) return 0;
    pos = writer_utf8_clamp(doc, pos);
    while (pos < doc->len && !is_word_space(doc->buf[pos])) {
        pos = writer_utf8_next(doc, pos);
    }
    while (pos < doc->len && is_word_space(doc->buf[pos])) {
        pos = writer_utf8_next(doc, pos);
    }
    return pos;
}

uint32_t writer_line_start(const writer_doc_t *doc, uint32_t pos) {
    if (!doc || !doc->buf) return 0;
    if (pos > doc->len) pos = doc->len;
    while (pos > 0 && doc->buf[pos - 1] != '\n') {
        pos--;
    }
    return pos;
}

uint32_t writer_line_end(const writer_doc_t *doc, uint32_t pos) {
    if (!doc || !doc->buf) return 0;
    if (pos > doc->len) pos = doc->len;
    while (pos < doc->len && doc->buf[pos] != '\n') {
        pos++;
    }
    return pos;
}

static bool is_single_utf8_nonspace(const char *s, uint32_t len) {
    if (!s || len == 0 || len > 4) return false;
    if (len == 1) {
        uint8_t c = (uint8_t)s[0];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c < 0x20u) return false;
        return (c & 0x80u) == 0;
    }
    for (uint32_t i = 1; i < len; i++) {
        if (!is_utf8_cont((uint8_t)s[i])) return false;
    }
    return true;
}

static void undo_drop_oldest(writer_undo_t *u) {
    if (u->head >= u->cur) return;
    u->head++;
    if (u->head < u->tail) {
        u->arena_head = u->recs[u->head % u->rec_cap].arena_start;
    } else {
        u->arena_head = u->arena_tail;
    }
}

static void undo_push(writer_undo_t *u,
                      uint32_t pos, const char *old_buf, uint32_t old_len,
                      const char *ins, uint32_t ins_len,
                      uint32_t caret_before, uint32_t caret_after,
                      uint32_t gen_before, uint32_t gen_after,
                      bool coalescible) {
    /* Discard any redo tail on new edit */
    if (u->cur < u->tail) {
        u->tail = u->cur;
        if (u->cur > u->head) {
            u->arena_tail = u->recs[(u->cur - 1u) % u->rec_cap].arena_end;
        } else {
            u->arena_tail = u->arena_head;
        }
    }

    uint32_t need = old_len + ins_len;
    if (need > u->arena_cap / 2u) {
        undo_clear(u);
        return;
    }

    /* Coalesce contiguous single-codepoint non-whitespace inserts */
    if (!u->break_next && coalescible && old_len == 0 && u->cur > u->head &&
        is_single_utf8_nonspace(ins, ins_len)) {
        writer_undo_rec_t *prev = &u->recs[(u->cur - 1u) % u->rec_cap];
        if (prev->coalescible && prev->old_len == 0 &&
            pos == prev->pos + prev->new_len &&
            prev->arena_end == u->arena_tail) {
            uint32_t off = u->arena_tail % u->arena_cap;
            if (off + ins_len <= u->arena_cap &&
                (u->arena_tail + ins_len) - u->arena_head <= u->arena_cap) {
                memcpy(u->arena + off, ins, ins_len);
                u->arena_tail += ins_len;
                prev->new_len += ins_len;
                prev->arena_end = u->arena_tail;
                prev->caret_after = caret_after;
                prev->gen_after = gen_after;
                return;
            }
        }
    }

    if ((u->tail - u->head) >= u->rec_cap) {
        undo_drop_oldest(u);
    }

    uint32_t off = u->arena_tail % u->arena_cap;
    uint32_t pad = 0;
    if (off + need > u->arena_cap) {
        pad = u->arena_cap - off;
    }
    while ((u->arena_tail + pad + need) - u->arena_head > u->arena_cap &&
           u->head < u->cur) {
        undo_drop_oldest(u);
    }
    if ((u->arena_tail + pad + need) - u->arena_head > u->arena_cap) {
        undo_clear(u);
        pad = 0;
    }

    u->arena_tail += pad;
    uint32_t start = u->arena_tail;
    uint32_t old_off = start % u->arena_cap;
    if (old_len > 0 && old_buf) {
        memcpy(u->arena + old_off, old_buf, old_len);
    }
    uint32_t new_off = (old_off + old_len) % u->arena_cap;
    if (ins_len > 0 && ins) {
        memcpy(u->arena + new_off, ins, ins_len);
    }
    u->arena_tail += need;

    writer_undo_rec_t *r = &u->recs[u->tail % u->rec_cap];
    r->pos = pos;
    r->old_len = old_len;
    r->new_len = ins_len;
    r->old_off = old_off;
    r->new_off = new_off;
    r->arena_start = start;
    r->arena_end = u->arena_tail;
    r->caret_before = caret_before;
    r->caret_after = caret_after;
    r->gen_before = gen_before;
    r->gen_after = gen_after;
    r->coalescible = (uint8_t)(coalescible && old_len == 0 &&
                               is_single_utf8_nonspace(ins, ins_len) ? 1u : 0u);
    u->tail++;
    u->cur = u->tail;
    u->break_next = false;
}

void writer_doc_break_undo(writer_doc_t *doc) {
    if (doc) doc->undo.break_next = true;
}

static bool doc_apply_raw(writer_doc_t *doc, uint32_t pos, uint32_t del_len,
                          const void *ins, uint32_t ins_len) {
    if (pos > doc->len) pos = doc->len;
    if (del_len > doc->len - pos) del_len = doc->len - pos;

    uint32_t new_len = doc->len - del_len + ins_len;
    if (!doc_ensure_cap(doc, new_len)) return false;

    uint32_t tail_len = doc->len - (pos + del_len);
    if (del_len != ins_len && tail_len > 0) {
        memmove(doc->buf + pos + ins_len, doc->buf + pos + del_len, tail_len);
    }
    if (ins_len > 0 && ins) {
        memcpy(doc->buf + pos, ins, ins_len);
    }
    doc->len = new_len;
    doc->buf[doc->len] = '\0';
    return true;
}

static bool buf_has_newline(const char *s, uint32_t len) {
    if (!s) return false;
    for (uint32_t i = 0; i < len; i++) {
        if (s[i] == '\n') return true;
    }
    return false;
}

static bool writer_doc_reindex_preserve(writer_doc_t *doc, uint32_t edit_pos, int32_t delta);
static writer_block_type_t map_md_line_type(md_line_type_t t);
static void copy_line_payload(const char *buf, uint32_t start, uint32_t end,
                              char *out, size_t cap);
static bool line_has_pipe(const char *line);

bool writer_doc_replace(writer_doc_t *doc,
                        uint32_t pos, uint32_t del_len,
                        const char *ins, uint32_t ins_len,
                        uint32_t caret_before, uint32_t caret_after,
                        bool coalescible) {
    if (!doc || !doc->buf) return false;
    if (pos > doc->len) pos = doc->len;
    if (del_len > doc->len - pos) del_len = doc->len - pos;
    if (del_len == 0 && ins_len == 0) return true;

    uint32_t new_len = doc->len - del_len + ins_len;
    if (!doc_ensure_cap(doc, new_len)) return false;

    bool single_line_edit = !buf_has_newline(doc->buf + pos, del_len) &&
                            !buf_has_newline(ins, ins_len);
    int bi = -1;
    bool can_fast_blk = false;
    if (single_line_edit && doc->block_count > 0) {
        bi = writer_doc_block_at(doc, pos);
        if (bi >= 0 && (uint32_t)bi < doc->block_count) {
            const writer_block_t *b = &doc->blocks[bi];
            bool non_struct = (b->type != WBLK_CODE && b->type != WBLK_MATH &&
                               b->type != WBLK_TABLE && b->type != WBLK_QUOTE);
            bool has_nl = (b->byte_end > b->byte_start && doc->buf[b->byte_end - 1u] == '\n');
            uint32_t max_end = has_nl ? (b->byte_end - 1u) : b->byte_end;
            if (non_struct && pos >= b->byte_start && pos + del_len <= max_end) {
                can_fast_blk = true;
            }
        }
    }

    uint32_t gen_before = doc->edit_gen;
    uint32_t gen_after = doc->edit_gen + 1u;
    undo_push(&doc->undo, pos, doc->buf + pos, del_len, ins, ins_len,
              caret_before, caret_after, gen_before, gen_after, coalescible);

    if (!doc_apply_raw(doc, pos, del_len, ins, ins_len)) return false;
    doc->edit_gen = gen_after;

    int32_t delta = (int32_t)ins_len - (int32_t)del_len;
    if (can_fast_blk) {
        writer_block_t *b = &doc->blocks[bi];
        uint32_t new_end = (uint32_t)((int32_t)b->byte_end + delta);
        char lbuf[MD_LINE_MAX];
        copy_line_payload(doc->buf, b->byte_start, new_end, lbuf, sizeof(lbuf));
        bool in_code = false, in_math = false;
        md_line_t md;
        md_parse_line(lbuf, &in_code, &in_math, &md);
        bool might_struct = in_code || in_math ||
                            md.type == MD_LINE_CODE_TOGGLE ||
                            md.type == MD_LINE_MATH_TOGGLE ||
                            md.type == MD_LINE_MATH_TEXT ||
                            md.type == MD_LINE_QUOTE ||
                            md.type == MD_LINE_ALERT ||
                            line_has_pipe(lbuf) ||
                            md_is_table_separator(lbuf);
        if (!might_struct && new_end > b->byte_start) {
            b->byte_end = new_end;
            b->type = (uint8_t)map_md_line_type(md.type);
            b->rendered_mode = WBLK_MODE_UNMEASURED;
            b->dirty = 1;
            for (uint32_t j = (uint32_t)bi + 1u; j < doc->block_count; j++) {
                doc->blocks[j].byte_start = (uint32_t)((int32_t)doc->blocks[j].byte_start + delta);
                doc->blocks[j].byte_end = (uint32_t)((int32_t)doc->blocks[j].byte_end + delta);
            }
            return true;
        }
    }

    return writer_doc_reindex_preserve(doc, pos, delta);
}

bool writer_doc_undo(writer_doc_t *doc, uint32_t *out_caret) {
    if (!doc || doc->undo.cur <= doc->undo.head) return false;
    doc->undo.cur--;
    writer_undo_rec_t r = doc->undo.recs[doc->undo.cur % doc->undo.rec_cap];
    if (!doc_apply_raw(doc, r.pos, r.new_len,
                       r.old_len ? doc->undo.arena + r.old_off : NULL, r.old_len)) {
        doc->undo.cur++;
        return false;
    }
    doc->edit_gen = r.gen_before;
    doc->undo.break_next = true;
    if (out_caret) *out_caret = r.caret_before;
    return writer_doc_reindex_preserve(doc, r.pos, (int32_t)r.old_len - (int32_t)r.new_len);
}

bool writer_doc_redo(writer_doc_t *doc, uint32_t *out_caret) {
    if (!doc || doc->undo.cur >= doc->undo.tail) return false;
    writer_undo_rec_t r = doc->undo.recs[doc->undo.cur % doc->undo.rec_cap];
    if (!doc_apply_raw(doc, r.pos, r.old_len,
                       r.new_len ? doc->undo.arena + r.new_off : NULL, r.new_len)) {
        return false;
    }
    doc->undo.cur++;
    doc->edit_gen = r.gen_after;
    doc->undo.break_next = true;
    if (out_caret) *out_caret = r.caret_after;
    return writer_doc_reindex_preserve(doc, r.pos, (int32_t)r.new_len - (int32_t)r.old_len);
}

bool writer_doc_load_mem(writer_doc_t *doc, const char *data, uint32_t len) {
    if (!doc) return false;
    doc->len = 0;
    if (!doc_ensure_cap(doc, len)) return false;

    uint32_t out = 0;
    for (uint32_t i = 0; i < len; i++) {
        char ch = data[i];
        if (ch == '\r') {
            doc->buf[out++] = '\n';
            if (i + 1u < len && data[i + 1u] == '\n') i++;
        } else if (ch == '\0') {
            doc->buf[out++] = ' ';
        } else {
            doc->buf[out++] = ch;
        }
    }
    doc->len = out;
    doc->buf[doc->len] = '\0';
    undo_clear(&doc->undo);
    doc->edit_gen++;
    doc->saved_gen = doc->edit_gen;
    return writer_doc_reindex(doc);
}

bool writer_doc_load_file(writer_doc_t *doc, const char *path) {
    if (!doc || !path) return false;
    int fd = vfs_open(path, VFS_O_READ);
    if (fd < 0) return false;

    doc->len = 0;
    vfs_stat_t st;
    if (vfs_fstat(fd, &st) == 0 && st.size > 0 && st.size <= WRITER_MAX_DOC_BYTES) {
        (void)doc_ensure_cap(doc, (uint32_t)st.size);
    }

    char tmp[4096];
    uint64_t off = 0;
    uint32_t out = 0;
    bool prev_cr = false;

    for (;;) {
        int n = vfs_pread(fd, tmp, sizeof(tmp), off);
        if (n < 0) {
            vfs_close(fd);
            return false;
        }
        if (n == 0) break;
        off += (uint64_t)n;

        doc->len = out;
        if (!doc_ensure_cap(doc, out + (uint32_t)n)) {
            vfs_close(fd);
            return false;
        }
        for (int i = 0; i < n; i++) {
            char ch = tmp[i];
            if (prev_cr && ch == '\n') {
                prev_cr = false;
                continue;
            }
            prev_cr = false;
            if (ch == '\r') {
                doc->buf[out++] = '\n';
                prev_cr = true;
            } else if (ch == '\0') {
                doc->buf[out++] = ' ';
            } else {
                doc->buf[out++] = ch;
            }
        }
    }
    vfs_close(fd);

    doc->len = out;
    doc->buf[doc->len] = '\0';
    undo_clear(&doc->undo);
    doc->edit_gen++;
    doc->saved_gen = doc->edit_gen;
    return writer_doc_reindex(doc);
}

bool writer_doc_save_file(writer_doc_t *doc, const char *path) {
    if (!doc || !doc->buf || !path) return false;
    int fd = vfs_open(path, VFS_O_WRITE | VFS_O_CREATE | VFS_O_TRUNC);
    if (fd < 0) return false;

    uint32_t off = 0;
    while (off < doc->len) {
        uint32_t chunk = doc->len - off;
        if (chunk > 4096u) chunk = 4096u;
        int n = vfs_pwrite(fd, doc->buf + off, chunk, (uint64_t)off);
        if (n <= 0) {
            vfs_close(fd);
            return false;
        }
        off += (uint32_t)n;
    }
    vfs_close(fd);
    doc->saved_gen = doc->edit_gen;
    return true;
}

/* --- Markdown Block Indexer --- */

static void copy_line_payload(const char *buf, uint32_t start, uint32_t end,
                              char *out, size_t cap) {
    while (end > start && (buf[end - 1] == '\n' || buf[end - 1] == '\r')) end--;
    uint32_t n = end - start;
    if (n >= cap) n = (uint32_t)cap - 1u;
    if (n > 0) memcpy(out, buf + start, n);
    out[n] = '\0';
}

static bool line_has_pipe(const char *line) {
    for (const char *p = line; *p; p++) {
        if (*p == '|') return true;
    }
    return false;
}

static bool line_is_quote(const char *line) {
    const char *p = line;
    while (*p == ' ') p++;
    return *p == '>';
}

static writer_block_type_t map_md_line_type(md_line_type_t t) {
    switch (t) {
    case MD_LINE_BLANK:        return WBLK_BLANK;
    case MD_LINE_H1:
    case MD_LINE_H2:
    case MD_LINE_H3:
    case MD_LINE_H4:           return WBLK_HEADING;
    case MD_LINE_CODE_TOGGLE:
    case MD_LINE_CODE_TEXT:    return WBLK_CODE;
    case MD_LINE_QUOTE:
    case MD_LINE_ALERT:        return WBLK_QUOTE;
    case MD_LINE_ULIST:
    case MD_LINE_OLIST:        return WBLK_LIST;
    case MD_LINE_HRULE:        return WBLK_HRULE;
    case MD_LINE_TABLE_HDR:
    case MD_LINE_TABLE_SEP:
    case MD_LINE_TABLE_ROW:    return WBLK_TABLE;
    case MD_LINE_FOOTNOTE_DEF: return WBLK_FOOTNOTE;
    case MD_LINE_MATH_TOGGLE:
    case MD_LINE_MATH_TEXT:    return WBLK_MATH;
    default:                   return WBLK_PARAGRAPH;
    }
}

static uint32_t next_line_end(const char *buf, uint32_t len, uint32_t pos) {
    while (pos < len && buf[pos] != '\n') pos++;
    if (pos < len && buf[pos] == '\n') pos++;
    return pos;
}

static void push_block(writer_doc_t *doc, uint32_t start, uint32_t end,
                       writer_block_type_t type) {
    if (doc->block_count >= doc->block_cap) {
        /* Merge overflow into the last block so [0, len] remains covered */
        if (doc->block_count > 0) {
            doc->blocks[doc->block_count - 1u].byte_end = end;
            doc->blocks[doc->block_count - 1u].dirty = 1;
            doc->blocks[doc->block_count - 1u].rendered_mode = WBLK_MODE_UNMEASURED;
        }
        return;
    }
    writer_block_t *b = &doc->blocks[doc->block_count++];
    b->byte_start = start;
    b->byte_end = end;
    b->y = 0;
    b->h = 0;
    b->type = (uint8_t)type;
    b->rendered_mode = WBLK_MODE_UNMEASURED;
    b->dirty = 1;
    b->_pad = 0;
}

static bool writer_doc_reindex(writer_doc_t *doc) {
    if (!doc || !doc->blocks) return false;
    doc->block_count = 0;

    uint32_t pos = 0;
    char lbuf[MD_LINE_MAX];
    char next_lbuf[MD_LINE_MAX];

    while (pos < doc->len) {
        uint32_t lend = next_line_end(doc->buf, doc->len, pos);
        copy_line_payload(doc->buf, pos, lend, lbuf, sizeof(lbuf));

        bool in_code = false;
        bool in_math = false;
        md_line_t md;
        md_parse_line(lbuf, &in_code, &in_math, &md);

        /* Fenced code block */
        if (md.type == MD_LINE_CODE_TOGGLE) {
            uint32_t blk_end = lend;
            while (blk_end < doc->len && in_code) {
                uint32_t nl = next_line_end(doc->buf, doc->len, blk_end);
                copy_line_payload(doc->buf, blk_end, nl, lbuf, sizeof(lbuf));
                md_parse_line(lbuf, &in_code, &in_math, &md);
                blk_end = nl;
            }
            push_block(doc, pos, blk_end, WBLK_CODE);
            pos = blk_end;
            continue;
        }

        /* Display math block (single-line $$ ... $$ or multi-line $$ ... $$) */
        if (md.type == MD_LINE_MATH_TOGGLE || md.type == MD_LINE_MATH_TEXT) {
            uint32_t blk_end = lend;
            while (blk_end < doc->len && in_math) {
                uint32_t nl = next_line_end(doc->buf, doc->len, blk_end);
                copy_line_payload(doc->buf, blk_end, nl, lbuf, sizeof(lbuf));
                md_parse_line(lbuf, &in_code, &in_math, &md);
                blk_end = nl;
            }
            push_block(doc, pos, blk_end, WBLK_MATH);
            pos = blk_end;
            continue;
        }

        /* GFM pipe table: header line with '|' followed by separator row */
        if (line_has_pipe(lbuf) && lend < doc->len) {
            uint32_t nl2 = next_line_end(doc->buf, doc->len, lend);
            copy_line_payload(doc->buf, lend, nl2, next_lbuf, sizeof(next_lbuf));
            if (md_is_table_separator(next_lbuf)) {
                uint32_t blk_end = nl2;
                while (blk_end < doc->len) {
                    uint32_t nl3 = next_line_end(doc->buf, doc->len, blk_end);
                    copy_line_payload(doc->buf, blk_end, nl3, next_lbuf, sizeof(next_lbuf));
                    if (next_lbuf[0] == '\0' || !line_has_pipe(next_lbuf)) break;
                    blk_end = nl3;
                }
                push_block(doc, pos, blk_end, WBLK_TABLE);
                pos = blk_end;
                continue;
            }
        }

        /* Consecutive blockquote / GFM alert lines */
        if (md.type == MD_LINE_QUOTE || md.type == MD_LINE_ALERT) {
            uint32_t blk_end = lend;
            while (blk_end < doc->len) {
                uint32_t nl = next_line_end(doc->buf, doc->len, blk_end);
                copy_line_payload(doc->buf, blk_end, nl, next_lbuf, sizeof(next_lbuf));
                if (!line_is_quote(next_lbuf)) break;
                blk_end = nl;
            }
            push_block(doc, pos, blk_end, WBLK_QUOTE);
            pos = blk_end;
            continue;
        }

        push_block(doc, pos, lend, map_md_line_type(md.type));
        pos = lend;
    }

    /* Trailing empty block invariant so Enter at EOF opens a fresh active block */
    if (doc->len == 0 || doc->buf[doc->len - 1u] == '\n') {
        push_block(doc, doc->len, doc->len, WBLK_BLANK);
    }
    return true;
}

static bool writer_doc_reindex_preserve(writer_doc_t *doc, uint32_t edit_pos, int32_t delta) {
    if (!doc || !doc->blocks) return false;
    uint32_t old_count = doc->block_count;
    if (old_count == 0) return writer_doc_reindex(doc);

    uint32_t snap_bytes = old_count * (uint32_t)sizeof(writer_block_t);
    uint32_t snap_pages = (snap_bytes + WDOC_PAGE_SIZE - 1u) / WDOC_PAGE_SIZE;
    writer_block_t *old_blocks = (writer_block_t *)palloc_pages_bulk(snap_pages);
    if (!old_blocks) {
        return writer_doc_reindex(doc);
    }
    memcpy(old_blocks, doc->blocks, snap_bytes);

    if (!writer_doc_reindex(doc)) {
        palloc_free(old_blocks, snap_pages);
        return false;
    }

    uint32_t prefix_n = 0;
    while (prefix_n < old_count && prefix_n < doc->block_count) {
        const writer_block_t *ob = &old_blocks[prefix_n];
        writer_block_t *nb = &doc->blocks[prefix_n];
        if (nb->byte_end > edit_pos ||
            nb->byte_start != ob->byte_start ||
            nb->byte_end != ob->byte_end ||
            nb->type != ob->type) {
            break;
        }
        if (ob->rendered_mode != WBLK_MODE_UNMEASURED && !ob->dirty) {
            nb->h = ob->h;
            nb->rendered_mode = ob->rendered_mode;
            nb->dirty = 0;
        }
        prefix_n++;
    }

    uint32_t suf = 0;
    while (suf < old_count - prefix_n && suf < doc->block_count - prefix_n) {
        const writer_block_t *ob = &old_blocks[old_count - 1u - suf];
        writer_block_t *nb = &doc->blocks[doc->block_count - 1u - suf];
        if (ob->byte_start < edit_pos ||
            (int64_t)nb->byte_start != (int64_t)ob->byte_start + (int64_t)delta ||
            (int64_t)nb->byte_end != (int64_t)ob->byte_end + (int64_t)delta ||
            nb->type != ob->type) {
            break;
        }
        if (ob->rendered_mode != WBLK_MODE_UNMEASURED && !ob->dirty) {
            nb->h = ob->h;
            nb->rendered_mode = ob->rendered_mode;
            nb->dirty = 0;
        }
        suf++;
    }

    palloc_free(old_blocks, snap_pages);
    return true;
}

int writer_doc_block_at(const writer_doc_t *doc, uint32_t byte_pos) {
    if (!doc || doc->block_count == 0) return -1;
    if (byte_pos >= doc->len) {
        return (int)(doc->block_count - 1u);
    }
    uint32_t lo = 0, hi = doc->block_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const writer_block_t *b = &doc->blocks[mid];
        if (byte_pos < b->byte_start) {
            hi = mid;
        } else if (byte_pos >= b->byte_end) {
            lo = mid + 1u;
        } else {
            return (int)mid;
        }
    }
    return (int)(doc->block_count - 1u);
}
