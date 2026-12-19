#include "fuzz_common.h"
#include "drivers/ttf.h"
#include "drivers/ttf_ot.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 12u || size > 65536u) return 0;

    ttf_font_t font;
    if (!ttf_open_mem(&font, data, (uint32_t)size)) return 0;

    ttf_scratch_t *sc = (ttf_scratch_t *)calloc(1u, sizeof(ttf_scratch_t));
    if (!sc) return 0;

    uint8_t aa[TTF_MAX_GLYPH_W * TTF_MAX_GLYPH_H];
    ttf_glyph_metrics_t m;
    uint32_t cps[4] = { 'A', 'B', 0x0F42u, 0x0F62u };
    for (int i = 0; i < 4; i++) {
        uint16_t gid = ttf_glyph_index(&font, cps[i]);
        (void)ttf_advance_px(&font, 24, cps[i]);
        (void)ttf_rasterize_glyph_id(&font, sc, 24, gid, &m, aa, sizeof(aa));
    }
    if (font.num_glyphs > 0) {
        uint16_t g = (uint16_t)(data[size - 1u] % font.num_glyphs);
        (void)ttf_rasterize_glyph_id(&font, sc, 16, g, &m, aa, sizeof(aa));
    }

    uint32_t ot_need = ttf_ot_required_bytes(&font);
    if (ot_need > 0 && ot_need <= 65536u) {
        uint8_t *ot_buf = (uint8_t *)malloc(ot_need);
        if (ot_buf) {
            ttf_ot_t ot;
            if (ttf_ot_init(&ot, &font, 0, ot_buf, ot_need)) {
                uint16_t gids[16];
                int16_t kerns[16];
                (void)ttf_ot_shape(&font, &ot, cps, 4, gids, kerns, 16);
            }
            free(ot_buf);
        }
    }

    free(sc);
    return 0;
}
