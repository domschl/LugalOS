#include "fuzz_common.h"
#include "fs/markdown.h"
#include "fs/latex_math.h"
#include "drivers/latex_layout.h"
#include "drivers/canvas1.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0 || size > 16384u) return 0;

    char *str = (char *)malloc(size + 1u);
    if (!str) return 0;
    memcpy(str, data, size);
    str[size] = '\0';

    /* 1. Markdown line parser & inline span iterator. */
    bool in_code = false, in_math = false;
    char *p = str;
    for (int lines = 0; lines < 64 && p < str + size; lines++) {
        char *nl = memchr(p, '\n', (size_t)(str + size - p));
        if (nl) *nl = '\0';

        md_line_t line;
        if (md_parse_line(p, &in_code, &in_math, &line) && line.text) {
            md_span_iter_t it;
            md_span_t sp;
            md_span_init(&it, line.text);
            for (int k = 0; k < 64 && md_span_next(&it, &sp); k++) {
                if ((sp.style & MD_STYLE_MATH) && sp.text && sp.len > 0) {
                    size_t mlen = sp.len < 511u ? sp.len : 511u;
                    char mbuf[512];
                    memcpy(mbuf, sp.text, mlen);
                    mbuf[mlen] = '\0';
                    uint8_t abuf[4096];
                    math_arena_t arena;
                    math_arena_init(&arena, abuf, sizeof(abuf));
                    math_box_t *box = latex_parse(mbuf, STYLE_TEXT, &arena);
                    if (box) (void)latex_layout(box, 1);
                }
            }
            if (line.type == MD_LINE_TABLE_ROW || line.type == MD_LINE_TABLE_SEP) {
                char cells[MD_TABLE_MAX_COLS][MD_CELL_MAX];
                (void)md_parse_table_cells(line.text, cells);
            }
            if (line.type >= MD_LINE_H1 && line.type <= MD_LINE_H4) {
                char slug[128];
                md_heading_slug(line.text, slug, sizeof(slug));
            }
        }
        if (!nl) break;
        p = nl + 1;
    }

    /* 2. Direct LaTeX parse + layout + all 3 renderers + unicode converter. */
    memcpy(str, data, size);
    str[size] = '\0';
    uint8_t *abuf = (uint8_t *)malloc(16384u);
    if (abuf) {
        math_arena_t arena;
        math_arena_init(&arena, abuf, 16384u);
        math_box_t *box = latex_parse(str, (data[0] & 1u) ? STYLE_DISPLAY : STYLE_TEXT, &arena);
        if (box) {
            int scale = (data[0] & 2u) ? 2 : 1;
            (void)latex_layout(box, scale);
            uint8_t c1_mem[8 * 64];
            canvas1_t c1;
            canvas1_init(&c1, c1_mem, 8, 64, 64);
            latex_render_canvas1(box, 0, 32, &c1, 1);
            uint8_t gray[64 * 64];
            memset(gray, 0, sizeof(gray));
            latex_render_gray8(box, 0, 32, gray, 64, 64, 64, 255, 0);
            uint16_t rgb[64 * 64];
            memset(rgb, 0, sizeof(rgb));
            latex_render_rgb565(box, 0, 32, rgb, 64, 64, 64, 0xFFFFu, 0);
        }
        char uni[256];
        (void)latex_to_unicode(str, uni, sizeof(uni));
        free(abuf);
    }

    free(str);
    return 0;
}
