#include "fs/epub.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int mem_read_cb(void *ctx, uint32_t off, void *dst, uint32_t len) {
    const uint8_t *buf = (const uint8_t *)ctx;
    memcpy(dst, buf + off, len);
    return 0;
}

static void test_xhtml_to_md(void) {
    const char *xhtml =
        "<html><head><title>Skip</title><style>p{}</style></head>"
        "<body><h1>Chapter 1</h1>"
        "<p>Hello &mdash; <em>world</em> &amp; <strong>friends</strong>!</p>"
        "<p>German: &auml;&ouml;&uuml;&szlig; &#x2026;</p>"
        "<img src=\"pic.png\" alt=\"Rabbit\"/>"
        "</body></html>";
    char md[1024];
    uint32_t len = epub_xhtml_to_md((const uint8_t *)xhtml, (uint32_t)strlen(xhtml), md, sizeof(md));
    assert(len > 0);
    assert(strstr(md, "# Chapter 1") != NULL);
    assert(strstr(md, "Skip") == NULL);
    assert(strstr(md, "*world*") != NULL);
    assert(strstr(md, "**friends**") != NULL);
    assert(strstr(md, "äöüß") != NULL);
    assert(strstr(md, "*[Image: Rabbit]*") != NULL);
}

static void test_gutenberg_file(const char *path, const char *expect_substr) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    assert(sz > 0);
    uint8_t *buf = malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, fp) == (size_t)sz);
    fclose(fp);

    uint8_t *scratch = malloc(512 * 1024);
    char *md = malloc(512 * 1024);
    epub_book_t *book = calloc(1, sizeof(epub_book_t));
    assert(scratch && md && book);

    epub_err_t err = epub_open(book, mem_read_cb, buf, (uint32_t)sz, scratch, 512 * 1024);
    if (err != EPUB_OK) {
        fprintf(stderr, "epub_open(%s) -> err=%d\n", path, (int)err);
    }
    assert(err == EPUB_OK);
    assert(book->spine_count > 0);
    assert(book->title[0] != '\0');

    bool found = false;
    for (int i = 0; i < book->spine_count; i++) {
        uint32_t mlen = 0;
        err = epub_load_chapter_md(book, i, scratch, 512 * 1024, md, 512 * 1024, &mlen);
        assert(err == EPUB_OK);
        if (expect_substr && strstr(md, expect_substr) != NULL) found = true;
    }
    if (expect_substr) assert(found);
    printf("epub_host: '%s' (%s, %d chapters) OK\n", book->title, book->author, book->spine_count);

    free(book);
    free(md);
    free(scratch);
    free(buf);
}

static void test_find_spine_href(void) {
    epub_book_t *book = calloc(1, sizeof(epub_book_t));
    assert(book != NULL);
    strcpy(book->opf_dir, "OEBPS");
    book->spine_count = 3;
    strcpy(book->spine[0].href, "OEBPS/Text/toc.html");
    strcpy(book->spine[1].href, "OEBPS/Text/part0005.html");
    strcpy(book->spine[2].href, "OEBPS/part two.html");

    assert(epub_find_spine_href(book, 0, "part0005.html#4OIQ0123") == 1);
    assert(epub_find_spine_href(book, 0, "./part0005.html") == 1);
    assert(epub_find_spine_href(book, 0, "../part%20two.html#sec1") == 2);
    assert(epub_find_spine_href(book, 0, "missing.html") == -1);
    free(book);
}

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void test_fuzz(int iters, uint32_t seed) {
    uint8_t *scratch = malloc(32768);
    epub_book_t *book = calloc(1, sizeof(epub_book_t));
    assert(scratch && book);
    uint8_t buf[256];

    for (int i = 0; i < iters; i++) {
        for (size_t k = 0; k < sizeof(buf); k++) {
            buf[k] = (uint8_t)(xorshift32(&seed) & 0xFFu);
        }
        (void)epub_open(book, mem_read_cb, buf, sizeof(buf), scratch, 32768);
    }
    free(book);
    free(scratch);
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t build_single_zip(uint8_t *buf, const char *name, uint16_t method,
                                 uint32_t comp_size, uint32_t uncomp_size,
                                 const uint8_t *payload, uint32_t payload_len) {
    uint32_t nlen = (uint32_t)strlen(name);
    uint32_t pos = 0;
    /* Local file header */
    put_le32(buf + pos, 0x04034B50u);
    put_le16(buf + pos + 4, 20u);
    put_le16(buf + pos + 8, method);
    put_le32(buf + pos + 18, comp_size);
    put_le32(buf + pos + 22, uncomp_size);
    put_le16(buf + pos + 26, (uint16_t)nlen);
    memcpy(buf + pos + 30, name, nlen);
    pos += 30u + nlen;
    memcpy(buf + pos, payload, payload_len);
    pos += payload_len;

    uint32_t cd_off = pos;
    /* Central directory header */
    put_le32(buf + pos, 0x02014B50u);
    put_le16(buf + pos + 4, 20u);
    put_le16(buf + pos + 6, 20u);
    put_le16(buf + pos + 10, method);
    put_le32(buf + pos + 20, comp_size);
    put_le32(buf + pos + 24, uncomp_size);
    put_le16(buf + pos + 28, (uint16_t)nlen);
    put_le32(buf + pos + 42, 0u);
    memcpy(buf + pos + 46, name, nlen);
    pos += 46u + nlen;
    uint32_t cd_size = pos - cd_off;

    /* End of central directory */
    put_le32(buf + pos, 0x06054B50u);
    put_le16(buf + pos + 8, 1u);
    put_le16(buf + pos + 10, 1u);
    put_le32(buf + pos + 12, cd_size);
    put_le32(buf + pos + 16, cd_off);
    pos += 22u;
    return pos;
}

static void test_s3_zip_bounds(void) {
    uint8_t zip[512];
    uint8_t payload[64];
    memset(payload, 'A', sizeof(payload));
    const uint32_t cap = 32768u;
    uint8_t *scratch = malloc(cap);
    epub_book_t *book = calloc(1, sizeof(epub_book_t));
    assert(scratch && book);

    /* Case 1: 32-bit wrap on uncomp_size + comp_size for deflate (method 8).
     * 0xFFFFFFF0 + 0x20 wraps to 0x10 <= cap (32768). */
    memset(zip, 0, sizeof(zip));
    uint32_t zlen = build_single_zip(zip, "META-INF/container.xml", 8u,
                                     0x20u, 0xFFFFFFF0u, payload, 0x20u);
    assert(epub_open(book, mem_read_cb, zip, zlen, scratch, cap) == EPUB_ERR_NOMEM);

    /* Case 2: mismatched stored entry size (method 0: comp_size=8, uncomp_size=64). */
    memset(zip, 0, sizeof(zip));
    zlen = build_single_zip(zip, "META-INF/container.xml", 0u,
                            8u, 64u, payload, 64u);
    assert(epub_open(book, mem_read_cb, zip, zlen, scratch, cap) == EPUB_ERR_FORMAT);

    free(book);
    free(scratch);
}

int main(int argc, char **argv) {
    int iters = (argc > 1) ? atoi(argv[1]) : 1000;
    uint32_t seed = (argc > 2) ? (uint32_t)strtoul(argv[2], NULL, 0) : 0x40c0ffeeu;
    test_xhtml_to_md();
    test_find_spine_href();
    test_s3_zip_bounds();
    test_gutenberg_file("/home/dsc/.gemini/antigravity-cli/brain/ea7d6a4f-a7c1-4653-bb90-6dec76dca55b/scratch/books/alice.epub", "Alice");
    test_gutenberg_file("/home/dsc/.gemini/antigravity-cli/brain/ea7d6a4f-a7c1-4653-bb90-6dec76dca55b/scratch/books/verwandlung.epub", "Gregor");
    test_gutenberg_file("/home/dsc/Source/git/Tibetan/Translation/Ebooks/Nyengyü Trekchö translation.epub", NULL);
    test_gutenberg_file("/home/dsc/Source/git/Tibetan/Translation/Ebooks/Nyengyü Tögal translation.epub", NULL);
    test_fuzz(iters, seed);
    printf("epub_host: PASS (%d fuzz iters)\n", iters);
    return 0;
}
