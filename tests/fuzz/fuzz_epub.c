#include "fuzz_common.h"
#include "fs/epub.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t *data;
    size_t         len;
} mem_epub_t;

static int mem_read(void *ctx, uint32_t off, void *dst, uint32_t len) {
    const mem_epub_t *m = (const mem_epub_t *)ctx;
    if (off > m->len || len > m->len - off) return -1;
    memcpy(dst, m->data + off, len);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0 || size > 65536u) return 0;

    uint8_t *scratch = (uint8_t *)malloc(65536u);
    char *md = (char *)malloc(16384u);
    epub_book_t *book = (epub_book_t *)calloc(1u, sizeof(epub_book_t));
    if (!scratch || !md || !book) {
        free(scratch);
        free(md);
        free(book);
        return 0;
    }

    mem_epub_t m = { data, size };
    if (epub_open(book, mem_read, &m, (uint32_t)size, scratch, 65536u) == EPUB_OK) {
        for (int i = 0; i < book->spine_count && i < 4; i++) {
            uint32_t out_len = 0;
            (void)epub_load_chapter_md(book, i, scratch, 65536u, md, 16384u, &out_len);
        }
        (void)epub_find_spine_href(book, 0, "../chapter1.xhtml#top");
    }

    (void)epub_xhtml_to_md(data, (uint32_t)size, md, 16384u);

    free(book);
    free(md);
    free(scratch);
    return 0;
}
