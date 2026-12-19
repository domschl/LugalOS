/* tests/host/writer_host.c — Host unit & fuzz test harness for writer_doc.
 *
 * Runs under AddressSanitizer, UndefinedBehaviorSanitizer, and Valgrind.
 */

#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "drivers/writer_doc.h"
#include "drivers/writer_vault.h"
#include "drivers/ui_fs.h"
#include "fs/vfs.h"

/* POSIX VFS backend for /tmp/ paths (overrides weak vfs_* symbols in shim.c) */
typedef struct {
    bool in_use;
    int  host_fd;
    char path[512];
} host_vfs_fd_t;

static host_vfs_fd_t g_vfs_fds[32];

int vfs_open(const char *path, int flags) {
    int of = O_RDONLY;
    if ((flags & (VFS_O_READ | VFS_O_WRITE)) == (VFS_O_READ | VFS_O_WRITE)) of = O_RDWR;
    else if (flags & VFS_O_WRITE) of = O_WRONLY;
    if (flags & VFS_O_CREATE) of |= O_CREAT;
    if (flags & VFS_O_TRUNC) of |= O_TRUNC;
    int fd = open(path, of, 0644);
    if (fd < 0) return -errno;
    for (int i = 0; i < 32; i++) {
        if (!g_vfs_fds[i].in_use) {
            g_vfs_fds[i].in_use = true;
            g_vfs_fds[i].host_fd = fd;
            snprintf(g_vfs_fds[i].path, sizeof(g_vfs_fds[i].path), "%s", path);
            return i + 1;
        }
    }
    close(fd);
    return -EMFILE;
}

int vfs_close(int fd) {
    if (fd < 1 || fd > 32 || !g_vfs_fds[fd - 1].in_use) return -EBADF;
    close(g_vfs_fds[fd - 1].host_fd);
    g_vfs_fds[fd - 1].in_use = false;
    return 0;
}

int vfs_pread(int fd, void *buf, uint32_t count, uint64_t offset) {
    if (fd < 1 || fd > 32 || !g_vfs_fds[fd - 1].in_use) return -EBADF;
    ssize_t n = pread(g_vfs_fds[fd - 1].host_fd, buf, count, (off_t)offset);
    return (n < 0) ? -errno : (int)n;
}

int vfs_pwrite(int fd, const void *buf, uint32_t count, uint64_t offset) {
    if (fd < 1 || fd > 32 || !g_vfs_fds[fd - 1].in_use) return -EBADF;
    ssize_t n = pwrite(g_vfs_fds[fd - 1].host_fd, buf, count, (off_t)offset);
    return (n < 0) ? -errno : (int)n;
}

int vfs_fstat(int fd, vfs_stat_t *out) {
    if (fd < 1 || fd > 32 || !g_vfs_fds[fd - 1].in_use || !out) return -EBADF;
    struct stat st;
    if (fstat(g_vfs_fds[fd - 1].host_fd, &st) < 0) return -errno;
    out->size = (uint32_t)st.st_size;
    out->is_dir = S_ISDIR(st.st_mode) ? 1u : 0u;
    return 0;
}

int vfs_stat(const char *path, vfs_stat_t *out) {
    struct stat st;
    if (stat(path, &st) < 0) return -errno;
    out->size = (uint32_t)st.st_size;
    out->is_dir = S_ISDIR(st.st_mode) ? 1u : 0u;
    return 0;
}

int vfs_readdir(int fd, uint32_t index, char *name_out, uint32_t name_max, vfs_stat_t *stat_out) {
    if (fd < 1 || fd > 32 || !g_vfs_fds[fd - 1].in_use) return -EBADF;
    DIR *d = opendir(g_vfs_fds[fd - 1].path);
    if (!d) return -errno;
    uint32_t cur = 0;
    struct dirent *de;
    int rc = -ENOENT;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (cur == index) {
            snprintf(name_out, name_max, "%s", de->d_name);
            if (stat_out) {
                char full[600];
                snprintf(full, sizeof(full), "%s/%s", g_vfs_fds[fd - 1].path, de->d_name);
                struct stat st;
                if (stat(full, &st) == 0) {
                    stat_out->size = (uint32_t)st.st_size;
                    stat_out->is_dir = S_ISDIR(st.st_mode) ? 1u : 0u;
                } else {
                    stat_out->size = 0;
                    stat_out->is_dir = 0u;
                }
            }
            rc = 0;
            break;
        }
        cur++;
    }
    closedir(d);
    return rc;
}

int vfs_mkdir(const char *path) { return (mkdir(path, 0755) < 0) ? -errno : 0; }
int vfs_remove(const char *path) { return (unlink(path) < 0) ? -errno : 0; }
int vfs_rmdir(const char *path) { return (rmdir(path) < 0) ? -errno : 0; }
int vfs_rename(const char *a, const char *b) { return (rename(a, b) < 0) ? -errno : 0; }

static int g_tests_run = 0;
static int g_tests_passed = 0;

#define TEST(name) do { \
    g_tests_run++; \
    printf("  [TEST] %s ... ", name); \
} while (0)

#define PASS() do { \
    g_tests_passed++; \
    printf("PASS\n"); \
} while (0)

static void assert_blocks_cover_doc(const writer_doc_t *doc) {
    assert(doc->block_count >= 1u);
    assert(doc->blocks[0].byte_start == 0u);
    for (uint32_t i = 0; i < doc->block_count; i++) {
        assert(doc->blocks[i].byte_start <= doc->blocks[i].byte_end);
        assert(doc->blocks[i].byte_end <= doc->len);
        if (i + 1u < doc->block_count) {
            assert(doc->blocks[i].byte_end == doc->blocks[i + 1u].byte_start);
        }
    }
    assert(doc->blocks[doc->block_count - 1u].byte_end == doc->len);
    if (doc->len == 0 || doc->buf[doc->len - 1u] == '\n') {
        const writer_block_t *last = &doc->blocks[doc->block_count - 1u];
        assert(last->byte_start == doc->len && last->byte_end == doc->len);
        assert(last->type == WBLK_BLANK);
    }
}

static void test_empty_and_crlf(void) {
    TEST("Empty doc & CRLF normalization");
    writer_doc_t doc;
    assert(writer_doc_init(&doc));
    assert(doc.len == 0);
    assert(!writer_doc_is_dirty(&doc));
    assert_blocks_cover_doc(&doc);

    const char *raw = "# Title\r\nLine 1\rLine 2\r\n";
    assert(writer_doc_load_mem(&doc, raw, (uint32_t)strlen(raw)));
    assert(strcmp(doc.buf, "# Title\nLine 1\nLine 2\n") == 0);
    assert(!writer_doc_is_dirty(&doc));
    assert_blocks_cover_doc(&doc);

    writer_doc_free(&doc);
    PASS();
}

static void test_utf8_and_word_nav(void) {
    TEST("UTF-8 boundaries & word/line navigation");
    writer_doc_t doc;
    assert(writer_doc_init(&doc));
    /* Mix 1-byte, 2-byte (é), 3-byte (€), 4-byte (😀) */
    const char *s = "abc \xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80 xyz\nnext";
    assert(writer_doc_load_mem(&doc, s, (uint32_t)strlen(s)));

    uint32_t p = 0;
    p = writer_utf8_next(&doc, p); /* a->b */
    assert(p == 1);
    p = writer_utf8_next(&doc, 4); /* 'é' is 2 bytes at 4..6 */
    assert(p == 6);
    assert(writer_utf8_clamp(&doc, 5) == 4);
    p = writer_utf8_next(&doc, 6); /* '€' is 3 bytes at 6..9 */
    assert(p == 9);
    assert(writer_utf8_clamp(&doc, 8) == 6);
    p = writer_utf8_next(&doc, 9); /* '😀' is 4 bytes at 9..13 */
    assert(p == 13);
    assert(writer_utf8_clamp(&doc, 12) == 9);
    assert(writer_utf8_prev(&doc, 13) == 9);
    assert(writer_utf8_prev(&doc, 9) == 6);
    assert(writer_utf8_prev(&doc, 6) == 4);

    assert(writer_line_start(&doc, 15) == 0);
    assert(writer_line_end(&doc, 15) == 17);
    assert(writer_line_start(&doc, 18) == 18);
    assert(writer_line_end(&doc, 18) == doc.len);

    assert(writer_word_prev(&doc, 17) == 14); /* before "xyz" */
    assert(writer_word_next(&doc, 0) == 4);   /* after "abc " */

    writer_doc_free(&doc);
    PASS();
}

static void test_undo_redo_and_coalescing(void) {
    TEST("Undo/redo, coalescing, and ring wrap-around");
    writer_doc_t doc;
    assert(writer_doc_init(&doc));

    /* Coalescing typing "hello" */
    const char *word = "hello";
    for (uint32_t i = 0; i < 5; i++) {
        assert(writer_doc_replace(&doc, i, 0, &word[i], 1, i, i + 1, true));
    }
    assert(strcmp(doc.buf, "hello") == 0);
    assert(writer_doc_is_dirty(&doc));

    /* Space breaks coalescing, then "world" coalesces */
    assert(writer_doc_replace(&doc, 5, 0, " ", 1, 5, 6, true));
    const char *word2 = "world";
    for (uint32_t i = 0; i < 5; i++) {
        assert(writer_doc_replace(&doc, 6 + i, 0, &word2[i], 1, 6 + i, 7 + i, true));
    }
    assert(strcmp(doc.buf, "hello world") == 0);

    uint32_t caret = 999;
    assert(writer_doc_undo(&doc, &caret));
    assert(strcmp(doc.buf, "hello ") == 0);
    assert(caret == 6);

    assert(writer_doc_undo(&doc, &caret));
    assert(strcmp(doc.buf, "hello") == 0);
    assert(caret == 5);

    assert(writer_doc_undo(&doc, &caret));
    assert(strcmp(doc.buf, "") == 0);
    assert(caret == 0);
    assert(!writer_doc_is_dirty(&doc));

    assert(writer_doc_redo(&doc, &caret));
    assert(strcmp(doc.buf, "hello") == 0);
    assert(caret == 5);
    assert(writer_doc_is_dirty(&doc));

    /* Ring wrap-around stress: > WRITER_UNDO_RECS edits */
    for (uint32_t i = 0; i < WRITER_UNDO_RECS + 150u; i++) {
        char ch = (char)('a' + (i % 26u));
        assert(writer_doc_replace(&doc, doc.len, 0, &ch, 1, doc.len, doc.len + 1u, false));
    }
    uint32_t undos = 0;
    while (writer_doc_undo(&doc, &caret)) {
        undos++;
        assert_blocks_cover_doc(&doc);
    }
    assert(undos > 100u);

    writer_doc_free(&doc);
    PASS();
}

static void test_vfs_save_load(void) {
    TEST("VFS save & load roundtrip");
    writer_doc_t d1, d2;
    assert(writer_doc_init(&d1));
    assert(writer_doc_init(&d2));

    const char *md = "# Heading\n\n| A | B |\n|---|---|\n| 1 | 2 |\n";
    assert(writer_doc_load_mem(&d1, md, (uint32_t)strlen(md)));
    assert(writer_doc_replace(&d1, d1.len, 0, "$$x^2$$\n", 8, d1.len, d1.len + 8, false));
    assert(writer_doc_is_dirty(&d1));
    assert(writer_doc_save_file(&d1, "/tmp/writer_host_note.md"));
    assert(!writer_doc_is_dirty(&d1));

    assert(writer_doc_load_file(&d2, "/tmp/writer_host_note.md"));
    unlink("/tmp/writer_host_note.md");
    assert(d2.len == d1.len);
    assert(strcmp(d2.buf, d1.buf) == 0);
    assert(!writer_doc_is_dirty(&d2));

    writer_doc_free(&d1);
    writer_doc_free(&d2);
    PASS();
}

static void test_block_indexer(void) {
    TEST("Markdown block indexer (tables, math, code, quotes, EOF)");
    writer_doc_t doc;
    assert(writer_doc_init(&doc));

    const char *md =
        "# Title\n"
        "\n"
        "Paragraph\n"
        "> [!NOTE]\n"
        "> quoted\n"
        "```c\n"
        "int x = 1;\n"
        "```\n"
        "$$\n"
        "E = mc^2\n"
        "$$\n"
        "| H1 | H2 |\n"
        "|:---|---:|\n"
        "| c1 | c2 |\n"
        "\n"
        "a | b\n"
        "not a table\n";

    assert(writer_doc_load_mem(&doc, md, (uint32_t)strlen(md)));
    assert_blocks_cover_doc(&doc);

    /* Expected blocks:
     * 0: HEADING, 1: BLANK, 2: PARAGRAPH, 3: QUOTE, 4: CODE, 5: MATH,
     * 6: TABLE, 7: BLANK, 8: PARAGRAPH ("a | b"), 9: PARAGRAPH ("not a table"), 10: BLANK (EOF)
     */
    assert(doc.block_count == 11u);
    assert(doc.blocks[0].type == WBLK_HEADING);
    assert(doc.blocks[1].type == WBLK_BLANK);
    assert(doc.blocks[2].type == WBLK_PARAGRAPH);
    assert(doc.blocks[3].type == WBLK_QUOTE);
    assert(doc.blocks[4].type == WBLK_CODE);
    assert(doc.blocks[5].type == WBLK_MATH);
    assert(doc.blocks[6].type == WBLK_TABLE);
    assert(doc.blocks[7].type == WBLK_BLANK);
    assert(doc.blocks[8].type == WBLK_PARAGRAPH);
    assert(doc.blocks[9].type == WBLK_PARAGRAPH);
    assert(doc.blocks[10].type == WBLK_BLANK);

    assert(writer_doc_block_at(&doc, 0) == 0);
    assert(writer_doc_block_at(&doc, doc.blocks[6].byte_start + 3u) == 6);
    assert(writer_doc_block_at(&doc, doc.len) == 10);

    writer_doc_free(&doc);
    PASS();
}

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void test_fuzz_edits(int iter, uint32_t seed) {
    TEST("PRNG fuzz edits vs shadow buffer");
    writer_doc_t doc;
    assert(writer_doc_init(&doc));

    size_t shadow_cap = 65536u;
    char *shadow = (char *)calloc(1, shadow_cap);
    assert(shadow != NULL);
    uint32_t slen = 0;

    static const char *const snippets[] = {
        "abc", " ", "\n", "# H1\n", "$$\nx+y\n$$\n", "| a | b |\n|---|---|\n",
        "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80"
    };

    uint32_t rng = seed ? seed : 0x40c0ffeeu;
    for (int i = 0; i < iter; i++) {
        uint32_t op = xorshift32(&rng) % 10u;
        if (op < 6u) {
            /* Insert snippet */
            const char *ins = snippets[xorshift32(&rng) % (sizeof(snippets) / sizeof(snippets[0]))];
            uint32_t ilen = (uint32_t)strlen(ins);
            if (slen + ilen + 1u < shadow_cap) {
                uint32_t pos = slen ? (xorshift32(&rng) % (slen + 1u)) : 0u;
                pos = writer_utf8_clamp(&doc, pos);
                assert(writer_doc_replace(&doc, pos, 0, ins, ilen, pos, pos + ilen, ilen == 1));
                memmove(shadow + pos + ilen, shadow + pos, slen - pos);
                memcpy(shadow + pos, ins, ilen);
                slen += ilen;
                shadow[slen] = '\0';
            }
        } else if (op < 8u && slen > 0) {
            /* Delete UTF-8 safe span */
            uint32_t p0 = writer_utf8_clamp(&doc, xorshift32(&rng) % slen);
            uint32_t p1 = writer_utf8_next(&doc, p0);
            if ((xorshift32(&rng) & 1u) && p1 < slen) {
                p1 = writer_utf8_next(&doc, p1);
            }
            uint32_t dlen = p1 - p0;
            assert(writer_doc_replace(&doc, p0, dlen, NULL, 0, p1, p0, false));
            memmove(shadow + p0, shadow + p0 + dlen, slen - (p0 + dlen));
            slen -= dlen;
            shadow[slen] = '\0';
        } else if (op == 8u) {
            uint32_t c = 0;
            if (writer_doc_undo(&doc, &c)) {
                assert(doc.len < shadow_cap);
                memcpy(shadow, doc.buf, doc.len + 1u);
                slen = doc.len;
            }
        } else {
            uint32_t c = 0;
            if (writer_doc_redo(&doc, &c)) {
                assert(doc.len < shadow_cap);
                memcpy(shadow, doc.buf, doc.len + 1u);
                slen = doc.len;
            }
        }
        assert(doc.len == slen);
        assert(memcmp(doc.buf, shadow, slen + 1u) == 0);
        assert_blocks_cover_doc(&doc);
    }

    free(shadow);
    writer_doc_free(&doc);
    PASS();
}

static void test_vault_operations(void) {
    TEST("Vault scan, sort, collapse, links, filter, CRUD");
    char root[] = "/tmp/lugal_vault_XXXXXX";
    assert(mkdtemp(root) != NULL);

    writer_vault_t v;
    assert(writer_vault_init(&v));
    assert(writer_vault_scan(&v, root));
    assert(v.entry_count == 0);

    assert(writer_vault_create_folder(&v, "", "zeta"));
    assert(writer_vault_create_folder(&v, "", "alpha"));
    char p1[512], p2[512];
    assert(writer_vault_create_note(&v, "", "readme", p1, sizeof(p1)));
    assert(writer_vault_create_note(&v, "alpha", "deep", p2, sizeof(p2)));

    /* Visible order: alpha (0), alpha/deep.md (3), zeta (1), readme.md (2) */
    assert(v.entry_count == 4u);
    assert(v.vis_count == 4u);
    assert(strcmp(v.entries[v.vis_map[0]].rel_path, "alpha") == 0 && v.entries[v.vis_map[0]].is_dir);
    assert(strcmp(v.entries[v.vis_map[1]].rel_path, "alpha/deep.md") == 0 && !v.entries[v.vis_map[1]].is_dir);
    assert(strcmp(v.entries[v.vis_map[2]].rel_path, "zeta") == 0 && v.entries[v.vis_map[2]].is_dir);
    assert(strcmp(v.entries[v.vis_map[3]].rel_path, "readme.md") == 0 && !v.entries[v.vis_map[3]].is_dir);

    /* Collapse alpha -> hides alpha/deep.md */
    assert(writer_vault_toggle_dir(&v, v.vis_map[0]));
    assert(v.vis_count == 3u);
    assert(writer_vault_toggle_dir(&v, v.vis_map[0]));
    assert(v.vis_count == 4u);

    /* Ensure all scanned for link resolution and filter */
    assert(writer_vault_ensure_all_scanned(&v));

    /* Link resolution: relative ../ and [[wikilink]] */
    char resolved[512];
    assert(writer_vault_resolve_link(&v, p2, "../readme.md#top", resolved, sizeof(resolved)) >= 0);
    assert(strcmp(resolved, p1) == 0);
    assert(writer_vault_resolve_link(&v, p1, "[[deep]]", resolved, sizeof(resolved)) >= 0);
    assert(strcmp(resolved, p2) == 0);

    /* Filter */
    uint16_t hits[8];
    assert(writer_vault_filter(&v, "deep", hits, 8) == 1);
    assert(strcmp(v.entries[hits[0]].rel_path, "alpha/deep.md") == 0);

    /* Rename & Delete */
    char renamed[512];
    int idx_readme = writer_vault_find_path(&v, p1);
    assert(idx_readme >= 0);
    assert(writer_vault_rename(&v, idx_readme, "index.md", renamed, sizeof(renamed)));
    int idx_renamed = writer_vault_find_path(&v, renamed);
    assert(idx_renamed >= 0);
    assert(writer_vault_delete(&v, idx_renamed));

    /* Clean up remaining items */
    int idx_deep = writer_vault_find_path(&v, p2);
    assert(idx_deep >= 0 && writer_vault_delete(&v, idx_deep));
    assert(writer_vault_delete(&v, 0)); /* alpha */
    assert(writer_vault_delete(&v, 0)); /* zeta */
    assert(v.entry_count == 0);

    writer_vault_free(&v);
    rmdir(root);
    PASS();
}

static void test_large_file_load_16kb(void) {
    TEST("Large file load (>16 KB) preserves byte 0..EOF");
    const char *path = "/tmp/writer_host_16k.md";
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    for (int i = 0; i < 600; i++) {
        fprintf(fp, "# Heading %03d\n\nParagraph line %03d with content.\n\n", i, i);
    }
    fclose(fp);

    writer_doc_t doc;
    assert(writer_doc_init(&doc));
    assert(writer_doc_load_file(&doc, path));
    unlink(path);
    assert(doc.len > 16384u);
    assert(strncmp(doc.buf, "# Heading 000", 13) == 0);
    assert_blocks_cover_doc(&doc);
    assert(doc.blocks[0].type == WBLK_HEADING);

    writer_doc_free(&doc);
    PASS();
}

static void test_large_vault_3000(void) {
    TEST("Large vault (>3000 notes) lazy dir expansion");
    char root[] = "/tmp/lugal_vault3k_XXXXXX";
    assert(mkdtemp(root) != NULL);

    char dpath[256], fpath[512];
    for (int d = 0; d < 30; d++) {
        snprintf(dpath, sizeof(dpath), "%s/dir_%02d", root, d);
        assert(mkdir(dpath, 0755) == 0);
        for (int f = 0; f < 105; f++) {
            snprintf(fpath, sizeof(fpath), "%s/note_%03d.md", dpath, f);
            FILE *fp = fopen(fpath, "wb");
            assert(fp != NULL);
            fputs("# Note\n", fp);
            fclose(fp);
        }
    }

    writer_vault_t v;
    assert(writer_vault_init(&v));
    assert(writer_vault_scan(&v, root));
    assert(v.vis_count == 30u);

    /* Expand the final directory (dir_29) */
    uint16_t last_idx = v.vis_map[29];
    assert(strcmp(v.entries[last_idx].name, "dir_29") == 0);
    assert(writer_vault_toggle_dir(&v, last_idx));
    assert(v.vis_count == 30u + 105u);
    assert(strcmp(v.entries[v.vis_map[30]].name, "note_000.md") == 0);
    assert(strcmp(v.entries[v.vis_map[134]].name, "note_104.md") == 0);

    writer_vault_free(&v);
    for (int d = 0; d < 30; d++) {
        snprintf(dpath, sizeof(dpath), "%s/dir_%02d", root, d);
        for (int f = 0; f < 105; f++) {
            snprintf(fpath, sizeof(fpath), "%s/note_%03d.md", dpath, f);
            unlink(fpath);
        }
        rmdir(dpath);
    }
    rmdir(root);
    PASS();
}

static void test_ui_fs_helpers(void) {
    TEST("ui_fs ASCII case-folding, filter, and path helpers");
    assert(ui_ascii_lower('A') == 'a');
    assert(ui_ascii_lower('Z') == 'z');
    assert(ui_ascii_lower('m') == 'm');
    assert(ui_ascii_lower('9') == '9');

    assert(ui_ci_strcmp("README.MD", "readme.md") == 0);
    assert(ui_ci_strcmp("abc", "ABD") < 0);
    assert(ui_ci_strcmp(NULL, "") == 0);

    assert(ui_ci_ends_with("book.EPUB", ".epub"));
    assert(ui_ci_ends_with_n("note.MD", ".md", 3u));
    assert(!ui_ci_ends_with("a", ".md"));
    assert(!ui_ci_ends_with("note.txt", ".md"));

    assert(ui_ci_contains("Hello World", "WORLD"));
    assert(ui_ci_contains("Hello World", ""));
    assert(!ui_ci_contains("Hello", "xyz"));
    assert(!ui_ci_contains(NULL, "a"));

    assert(ui_ext_matches_filter("anything.bin", NULL));
    assert(ui_ext_matches_filter("anything.bin", ""));
    assert(ui_ext_matches_filter("foo.md", ".md"));
    assert(ui_ext_matches_filter("BOOK.EPUB", ".md;.txt;.epub"));
    assert(!ui_ext_matches_filter("foo.c", ".md;.txt;.epub"));

    assert(ui_path_last_slash("plain.md") == NULL);
    assert(strcmp(ui_path_last_slash("/sd0/docs/a.md"), "/a.md") == 0);
    assert(strcmp(ui_path_basename("/sd0/docs/a.md"), "a.md") == 0);
    assert(strcmp(ui_path_basename("/sd0/docs/"), "docs/") == 0);
    assert(strcmp(ui_path_basename("a.md"), "a.md") == 0);

    char buf[32];
    strcpy(buf, "/");
    ui_path_strip_trailing_slashes(buf);
    assert(strcmp(buf, "/") == 0);
    strcpy(buf, "/sd0///");
    ui_path_strip_trailing_slashes(buf);
    assert(strcmp(buf, "/sd0") == 0);
    strcpy(buf, "a/");
    ui_path_strip_trailing_slashes(buf);
    assert(strcmp(buf, "a") == 0);

    assert(ui_path_join(buf, sizeof(buf), "/", "sd0") && strcmp(buf, "/sd0") == 0);
    assert(ui_path_join(buf, sizeof(buf), "", "a.md") && strcmp(buf, "a.md") == 0);
    assert(ui_path_join(buf, sizeof(buf), ".", "a.md") && strcmp(buf, "a.md") == 0);
    assert(ui_path_join(buf, sizeof(buf), "/sd0", "a.md") && strcmp(buf, "/sd0/a.md") == 0);
    assert(ui_path_join(buf, sizeof(buf), "/sd0/", "a.md") && strcmp(buf, "/sd0/a.md") == 0);
    assert(!ui_path_join(buf, 6u, "/sd0", "abcdef") && strcmp(buf, "/sd0/") == 0);

    ui_path_parent("/sd0/docs/a.md", buf, sizeof(buf));
    assert(strcmp(buf, "/sd0/docs") == 0);
    ui_path_parent("/sd0/", buf, sizeof(buf));
    assert(strcmp(buf, "/") == 0);
    ui_path_parent("/", buf, sizeof(buf));
    assert(strcmp(buf, "/") == 0);
    ui_path_parent("foo", buf, sizeof(buf));
    assert(strcmp(buf, ".") == 0);
    strcpy(buf, "/sd0/notes/b.md");
    ui_path_parent(buf, buf, sizeof(buf));
    assert(strcmp(buf, "/sd0/notes") == 0);
    PASS();
}

int main(int argc, char **argv) {
    int iter = 1000;
    uint32_t seed = 0x40c0ffeeu;
    if (argc > 1) iter = atoi(argv[1]);
    if (argc > 2) seed = (uint32_t)strtoul(argv[2], NULL, 0);
    if (iter <= 0) iter = 1000;

    printf("writer_host: running unit & fuzz tests (iter=%d seed=0x%x)\n", iter, seed);
    test_ui_fs_helpers();
    test_empty_and_crlf();
    test_utf8_and_word_nav();
    test_undo_redo_and_coalescing();
    test_vfs_save_load();
    test_block_indexer();
    test_vault_operations();
    test_large_file_load_16kb();
    test_large_vault_3000();
    test_fuzz_edits(iter, seed);

    printf("writer_host: %d / %d passed\n", g_tests_passed, g_tests_run);
    return (g_tests_passed == g_tests_run) ? 0 : 1;
}
