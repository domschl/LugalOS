#include "drivers/ttf.h"
#include "drivers/ttf_ot.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8) & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}

/* Construct a minimal valid TrueType font in `buf` with 3 glyphs:
 * 0: .notdef (empty)
 * 1: 'A' (0x41) — filled 500x700 rectangle (on-curve square)
 * 2: 'B' (0x42) — compound glyph referencing glyph 1 shifted by (100, 0)
 */
static uint32_t build_synthetic_ttf(uint8_t *buf, uint32_t cap) {
    memset(buf, 0, cap);
    const uint16_t num_tables = 7;
    uint32_t off = 12u + num_tables * 16u;

    put_be32(buf + 0, 0x00010000u);
    put_be16(buf + 4, num_tables);

    /* Table payloads */
    /* 1. head (54 bytes) */
    uint32_t head_off = off;
    put_be16(buf + head_off + 18, 1000); /* unitsPerEm */
    put_be16(buf + head_off + 50, 1);    /* indexToLocFormat = long */
    off += 56;

    /* 2. hhea (36 bytes) */
    uint32_t hhea_off = off;
    put_be16(buf + hhea_off + 4, 800);             /* ascent */
    put_be16(buf + hhea_off + 6, (uint16_t)-200);  /* descent */
    put_be16(buf + hhea_off + 34, 3);              /* numberOfHMetrics */
    off += 36;

    /* 3. maxp (6 bytes) */
    uint32_t maxp_off = off;
    put_be16(buf + maxp_off + 4, 3); /* numGlyphs */
    off += 8;

    /* 4. hmtx (3 * 4 = 12 bytes) */
    uint32_t hmtx_off = off;
    put_be16(buf + hmtx_off + 0, 500); /* gid 0 */
    put_be16(buf + hmtx_off + 4, 600); /* gid 1 ('A') */
    put_be16(buf + hmtx_off + 8, 700); /* gid 2 ('B') */
    off += 12;

    /* 5. cmap (format 4 mapping 0x41->1, 0x42->2) */
    uint32_t cmap_off = off;
    put_be16(buf + cmap_off + 2, 1);  /* numTables */
    put_be16(buf + cmap_off + 4, 3);  /* platformID = 3 */
    put_be16(buf + cmap_off + 6, 1);  /* encodingID = 1 */
    put_be32(buf + cmap_off + 8, 12); /* subtable offset */
    uint32_t sub = cmap_off + 12;
    put_be16(buf + sub + 0, 4);   /* format 4 */
    put_be16(buf + sub + 2, 32);  /* length */
    put_be16(buf + sub + 6, 4);   /* segCountX2 = 2 * 2 */
    /* endCount: 0x0042, 0xFFFF */
    put_be16(buf + sub + 14, 0x0042);
    put_be16(buf + sub + 16, 0xFFFF);
    /* startCount: 0x0041, 0xFFFF */
    put_be16(buf + sub + 20, 0x0041);
    put_be16(buf + sub + 22, 0xFFFF);
    /* idDelta: -0x40 (maps 0x41->1, 0x42->2), 1 */
    put_be16(buf + sub + 24, (uint16_t)(-0x40));
    put_be16(buf + sub + 26, 1);
    /* idRangeOffset: 0, 0 */
    off += 44;

    /* 6. glyf */
    uint32_t glyf_off = off;
    /* gid 0: empty (0 bytes) */
    uint32_t g1_rel = 0;
    /* gid 1: simple 1-contour 4-point clockwise square (100,0)->(100,700)->(500,700)->(500,0) */
    uint32_t g1 = glyf_off + g1_rel;
    put_be16(buf + g1 + 0, 1);   /* numberOfContours = 1 */
    put_be16(buf + g1 + 10, 3);  /* endPtsOfContours[0] = 3 */
    put_be16(buf + g1 + 12, 0);  /* instructionLength = 0 */
    /* flags: 4 points, all on-curve (0x01) */
    buf[g1 + 14] = 0x01;
    buf[g1 + 15] = 0x01;
    buf[g1 + 16] = 0x01;
    buf[g1 + 17] = 0x01;
    /* x deltas (16-bit): +100, 0, +400, 0 */
    put_be16(buf + g1 + 18, 100);
    put_be16(buf + g1 + 20, 0);
    put_be16(buf + g1 + 22, 400);
    put_be16(buf + g1 + 24, 0);
    /* y deltas (16-bit): 0, +700, 0, -700 */
    put_be16(buf + g1 + 26, 0);
    put_be16(buf + g1 + 28, 700);
    put_be16(buf + g1 + 30, 0);
    put_be16(buf + g1 + 32, (uint16_t)-700);
    uint32_t g2_rel = 34;

    /* gid 2: compound glyph referencing gid 1 with dx=100, dy=0 */
    uint32_t g2 = glyf_off + g2_rel;
    put_be16(buf + g2 + 0, (uint16_t)-1); /* numberOfContours = -1 */
    put_be16(buf + g2 + 10, 0x0002u);    /* ARGS_ARE_XY_VALUES */
    put_be16(buf + g2 + 12, 1);          /* glyphIndex = 1 */
    buf[g2 + 14] = 100;                  /* dx = 100 */
    buf[g2 + 15] = 0;                    /* dy = 0 */
    uint32_t glyf_len = g2_rel + 16;
    off += glyf_len;

    /* 7. loca (4 * 4 = 16 bytes) */
    uint32_t loca_off = off;
    put_be32(buf + loca_off + 0, 0);
    put_be32(buf + loca_off + 4, g1_rel);
    put_be32(buf + loca_off + 8, g2_rel);
    put_be32(buf + loca_off + 12, glyf_len);
    off += 16;

    /* Directory entries */
    struct { uint32_t tag, off, len; } dirs[7] = {
        { 0x636d6170u, cmap_off, 44 },
        { 0x676c7966u, glyf_off, glyf_len },
        { 0x68656164u, head_off, 54 },
        { 0x68686561u, hhea_off, 36 },
        { 0x686d7478u, hmtx_off, 12 },
        { 0x6c6f6361u, loca_off, 16 },
        { 0x6d617870u, maxp_off, 6 },
    };
    for (int i = 0; i < 7; i++) {
        uint8_t *d = buf + 12u + (uint32_t)i * 16u;
        put_be32(d + 0, dirs[i].tag);
        put_be32(d + 8, dirs[i].off);
        put_be32(d + 12, dirs[i].len);
    }
    return off;
}

static void test_synthetic(void) {
    uint8_t ttf_buf[512];
    uint32_t sz = build_synthetic_ttf(ttf_buf, sizeof(ttf_buf));

    ttf_font_t font;
    assert(ttf_open_mem(&font, ttf_buf, sz));
    assert(ttf_glyph_index(&font, 'A') == 1);
    assert(ttf_glyph_index(&font, 'B') == 2);
    assert(ttf_glyph_index(&font, 'Z') == 0);
    assert(ttf_advance_px(&font, 32, 'A') == 19);

    ttf_scratch_t *sc = calloc(1, sizeof(ttf_scratch_t));
    assert(sc != NULL);
    uint8_t aa[TTF_MAX_GLYPH_W * TTF_MAX_GLYPH_H / 2];
    ttf_glyph_metrics_t m;

    assert(ttf_rasterize_glyph(&font, sc, 32, 'A', &m, aa, sizeof(aa)));
    assert(m.w > 0 && m.h > 0);
    /* Verify interior pixel is fully covered (15) */
    int mid_y = m.h / 2;
    int mid_x = m.w / 2;
    uint8_t byte = aa[mid_y * m.stride + (mid_x >> 1)];
    uint8_t cov = (mid_x & 1) ? (byte >> 4) : (byte & 0x0F);
    assert(cov == 15);

    /* Compound glyph 'B' */
    ttf_glyph_metrics_t mb;
    assert(ttf_rasterize_glyph(&font, sc, 32, 'B', &mb, aa, sizeof(aa)));
    assert(mb.w > 0 && mb.h > 0);
    assert(mb.xoff > m.xoff);

    free(sc);
}

static void test_noto_serif_if_present(void) {
    const char *path = "/usr/share/fonts/noto/NotoSerif-Regular.ttf";
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    assert(fsz > 0 && fsz < 8 * 1024 * 1024);
    uint8_t *data = malloc((size_t)fsz);
    assert(data != NULL);
    assert(fread(data, 1, (size_t)fsz, fp) == (size_t)fsz);
    fclose(fp);

    ttf_font_t font;
    assert(ttf_open_mem(&font, data, (uint32_t)fsz));

    ttf_scratch_t *sc = calloc(1, sizeof(ttf_scratch_t));
    assert(sc != NULL);
    uint8_t aa[TTF_MAX_GLYPH_W * TTF_MAX_GLYPH_H / 2];
    ttf_glyph_metrics_t m;

    const uint32_t cps[] = {
        ' ', 'A', 'g', 'e', 0x00E4 /* ä */, 0x00F6 /* ö */, 0x00FC /* ü */,
        0x00DF /* ß */, 0x2014 /* — */, 0x201C /* “ */, 0x2026 /* … */,
        0x03A9 /* Ω */, 0x0414 /* Д */
    };
    for (size_t i = 0; i < sizeof(cps) / sizeof(cps[0]); i++) {
        assert(ttf_glyph_index(&font, cps[i]) != 0);
        assert(ttf_rasterize_glyph(&font, sc, 32, cps[i], &m, aa, sizeof(aa)));
        assert(m.advance > 0);
        if (cps[i] != ' ') {
            assert(m.w > 0 && m.h > 0);
        }
    }

    /* Verify GSUB ligature ('fi' -> 1 glyph) and GPOS kerning ('AV' < 0). */
    uint32_t ot_sz = ttf_ot_required_bytes(&font);
    assert(ot_sz > 0);
    uint8_t *ot_buf = malloc(ot_sz);
    assert(ot_buf != NULL);
    ttf_ot_t ot;
    assert(ttf_ot_init(&ot, &font, 0x6C61746Eu /* 'latn' */, ot_buf, ot_sz));

    const uint32_t fi_cps[2] = { 'f', 'i' };
    uint16_t fi_gids[8];
    int16_t fi_kern[8];
    int fi_n = ttf_ot_shape(&font, &ot, fi_cps, 2, fi_gids, fi_kern, 8);
    assert(fi_n == 1);
    assert(ttf_rasterize_glyph_id(&font, sc, 32, fi_gids[0], &m, aa, sizeof(aa)));
    assert(m.w > 0 && m.h > 0);

    const uint32_t av_cps[2] = { 'A', 'V' };
    uint16_t av_gids[8];
    int16_t av_kern[8];
    int av_n = ttf_ot_shape(&font, &ot, av_cps, 2, av_gids, av_kern, 8);
    assert(av_n == 2);
    assert(av_kern[0] < 0);

    free(ot_buf);
    free(sc);
    free(data);
}

static void test_jomolhari_if_present(void) {
    const char *path = "/home/dsc/Source/git/Tibetan/Translation/Resources/Jomolhari-Regular.ttf";
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    assert(sz > 0);

    uint8_t *data = malloc((size_t)sz);
    assert(data != NULL);
    assert(fread(data, 1, (size_t)sz, fp) == (size_t)sz);
    fclose(fp);

    ttf_font_t font;
    assert(ttf_open_mem(&font, data, (uint32_t)sz));

    uint32_t ot_sz = ttf_ot_required_bytes(&font);
    assert(ot_sz > 0);
    uint8_t *ot_buf = malloc(ot_sz);
    assert(ot_buf != NULL);
    ttf_ot_t ot;
    assert(ttf_ot_init(&ot, &font, 0x74696274u /* 'tibt' */, ot_buf, ot_sz));

    /* "སྒྲོལ་" (sgrol + tsheg): 6 codepoints must stack into fewer glyphs. */
    const uint32_t sgrol[6] = { 0x0F66u, 0x0F92u, 0x0FB2u, 0x0F7Cu, 0x0F63u, 0x0F0Bu };
    uint16_t gids[16];
    int16_t kern[16];
    int sn = ttf_ot_shape(&font, &ot, sgrol, 6, gids, kern, 16);
    assert(sn > 0 && sn < 6);

    ttf_scratch_t *sc = calloc(1, sizeof(ttf_scratch_t));
    assert(sc != NULL);
    uint8_t aa[TTF_MAX_GLYPH_W * TTF_MAX_GLYPH_H / 2];
    ttf_glyph_metrics_t m;
    for (int i = 0; i < sn; i++) {
        assert(ttf_rasterize_glyph_id(&font, sc, 32, gids[i], &m, aa, sizeof(aa)));
    }
    printf("ttf_host: Jomolhari 'sgrol' 6 cps -> %d shaped glyphs OK\n", sn);

    free(sc);
    free(ot_buf);
    free(data);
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
    uint8_t orig[512];
    uint32_t sz = build_synthetic_ttf(orig, sizeof(orig));
    ttf_scratch_t *sc = calloc(1, sizeof(ttf_scratch_t));
    assert(sc != NULL);
    uint8_t aa[TTF_MAX_GLYPH_W * TTF_MAX_GLYPH_H / 2];

    for (int i = 0; i < iters; i++) {
        uint8_t mut[512];
        memcpy(mut, orig, sz);
        int flips = 1 + (int)(xorshift32(&seed) % 8u);
        for (int f = 0; f < flips; f++) {
            uint32_t pos = xorshift32(&seed) % sz;
            mut[pos] ^= (uint8_t)(xorshift32(&seed) & 0xFFu);
        }
        ttf_font_t font;
        if (ttf_open_mem(&font, mut, sz)) {
            ttf_glyph_metrics_t m;
            (void)ttf_rasterize_glyph(&font, sc, 24, 'A', &m, aa, sizeof(aa));
            (void)ttf_rasterize_glyph(&font, sc, 24, 'B', &m, aa, sizeof(aa));
        }
    }
    free(sc);
}

static void test_s7_ot_and_compound(void) {
    /* Minimal synthetic TTF with 10 glyphs: gid 0..8 compound chain (fanout=2 each) -> empty gid 9.
     * At depth 8 with 2 components each, 2^9-1 = 511 > 64 component budget -> rejected. */
    static uint8_t buf[4096];
    memset(buf, 0, sizeof(buf));
    const uint16_t num_tables = 7;
    uint32_t off = 12u + num_tables * 16u;
    put_be32(buf + 0, 0x00010000u);
    put_be16(buf + 4, num_tables);

    uint32_t head_off = off; put_be16(buf + head_off + 18, 1000); put_be16(buf + head_off + 50, 1); off += 56;
    uint32_t hhea_off = off; put_be16(buf + hhea_off + 4, 800); put_be16(buf + hhea_off + 6, (uint16_t)-200);
    put_be16(buf + hhea_off + 34, 10); off += 36;
    uint32_t maxp_off = off; put_be16(buf + maxp_off + 4, 10); off += 8;
    uint32_t hmtx_off = off; for (int i = 0; i < 10; i++) put_be16(buf + hmtx_off + i * 4, 500); off += 40;
    uint32_t cmap_off = off;
    put_be16(buf + cmap_off + 2, 1); put_be16(buf + cmap_off + 4, 3); put_be16(buf + cmap_off + 6, 1);
    put_be32(buf + cmap_off + 8, 12);
    uint32_t sub = cmap_off + 12;
    put_be16(buf + sub + 0, 4); put_be16(buf + sub + 2, 32); put_be16(buf + sub + 6, 4);
    put_be16(buf + sub + 14, 0x0041); put_be16(buf + sub + 16, 0xFFFF);
    put_be16(buf + sub + 20, 0x0041); put_be16(buf + sub + 22, 0xFFFF);
    put_be16(buf + sub + 24, (uint16_t)(-0x40)); put_be16(buf + sub + 26, 1);
    off += 44;

    uint32_t glyf_off = off;
    uint32_t rels[11];
    rels[0] = 0;
    uint32_t gpos = 0;
    for (int g = 0; g < 9; g++) {
        rels[g] = gpos;
        uint32_t p = glyf_off + gpos;
        put_be16(buf + p + 0, (uint16_t)-1);
        /* Component 0: MORE_COMPONENTS | ARGS_ARE_XY_VALUES */
        put_be16(buf + p + 10, 0x0022u);
        put_be16(buf + p + 12, (uint16_t)(g + 1));
        /* Component 1: ARGS_ARE_XY_VALUES */
        put_be16(buf + p + 16, 0x0002u);
        put_be16(buf + p + 18, (uint16_t)(g + 1));
        gpos += 22;
    }
    rels[9] = gpos;
    rels[10] = gpos; /* gid 9 empty */
    off += gpos;
    uint32_t loca_off = off;
    for (int i = 0; i <= 10; i++) put_be32(buf + loca_off + i * 4, rels[i]);
    off += 44;

    struct { const char *tag; uint32_t o, l; } tbls[7] = {
        { "head", head_off, 54 }, { "hhea", hhea_off, 36 }, { "maxp", maxp_off, 6 },
        { "hmtx", hmtx_off, 40 }, { "cmap", cmap_off, 44 }, { "glyf", glyf_off, gpos },
        { "loca", loca_off, 44 },
    };
    for (int i = 0; i < 7; i++) {
        uint32_t d = 12u + (uint32_t)i * 16u;
        memcpy(buf + d, tbls[i].tag, 4);
        put_be32(buf + d + 8, tbls[i].o);
        put_be32(buf + d + 12, tbls[i].l);
    }

    ttf_font_t font;
    assert(ttf_open_mem(&font, buf, off));
    ttf_scratch_t *sc = calloc(1, sizeof(*sc));
    ttf_glyph_metrics_t m;
    uint8_t aa[64 * 64];
    /* Must reject due to component budget (>64) or depth (>8), never hang. */
    assert(!ttf_rasterize_glyph_id(&font, sc, 24, 0, &m, aa, sizeof(aa)));
    free(sc);

    /* Craft GSUB with Type 7 self-loop (ext_type=7, ext_off=0) and ext_off=0xFFFFFFFEu. */
    uint8_t gsub[64];
    memset(gsub, 0, sizeof(gsub));
    put_be16(gsub + 4, 10); /* scriptList */
    put_be16(gsub + 6, 30); /* featureList */
    put_be16(gsub + 8, 44); /* lookupList */
    /* ScriptList at 10: 1 script 'DFLT' -> 8 */
    put_be16(gsub + 10, 1); memcpy(gsub + 12, "DFLT", 4); put_be16(gsub + 16, 8);
    /* Script at 18: defaultLangSys -> 4 */
    put_be16(gsub + 18, 4);
    /* LangSys at 22: req=0xFFFF, fcnt=1, feat[0]=0 */
    put_be16(gsub + 24, 0xFFFF); put_be16(gsub + 26, 1); put_be16(gsub + 28, 0);
    /* FeatureList at 30: 1 feat 'liga' -> 8 */
    put_be16(gsub + 30, 1); memcpy(gsub + 32, "liga", 4); put_be16(gsub + 36, 8);
    /* Feature at 38: lcnt=1, lookup[0]=0 */
    put_be16(gsub + 40, 1); put_be16(gsub + 42, 0);
    /* LookupList at 44: 1 lookup -> 4 */
    put_be16(gsub + 44, 1); put_be16(gsub + 46, 4);
    /* Lookup at 48: type=7, scnt=1, sub[0]=8 */
    put_be16(gsub + 48, 7); put_be16(gsub + 52, 1); put_be16(gsub + 54, 8);
    /* Subtable at 56: ext_type=7, ext_off=0 (self-loop!) */
    put_be16(gsub + 56, 1); put_be16(gsub + 58, 7); put_be32(gsub + 60, 0);

    ttf_ot_t ot;
    memset(&ot, 0, sizeof(ot));
    ot.gsub = gsub; ot.gsub_len = sizeof(gsub);
    ot.script_tag = 0x44464C54u;
    uint32_t cps[1] = { 'A' };
    uint16_t gids[4];
    int16_t kerns[4];
    assert(ttf_ot_shape(&font, &ot, cps, 1, gids, kerns, 4) == 1);

    /* Same GSUB with ext_off = 0xFFFFFFFEu (uint32 overflow attempt). */
    put_be16(gsub + 58, 1);
    put_be32(gsub + 60, 0xFFFFFFFEu);
    assert(ttf_ot_shape(&font, &ot, cps, 1, gids, kerns, 4) == 1);

    /* Craft GPOS with Format 9 self-loop and Format 2 overflow. */
    uint8_t gpos_buf[80];
    memset(gpos_buf, 0, sizeof(gpos_buf));
    memcpy(gpos_buf, gsub, 56);
    memcpy(gpos_buf + 32, "kern", 4);
    put_be16(gpos_buf + 48, 9);
    /* Subtable at 56: fmt=9, ext_type=2, ext_off=0 (self-loop!) */
    put_be16(gpos_buf + 56, 9); put_be16(gpos_buf + 58, 2); put_be32(gpos_buf + 60, 0);
    memset(&ot, 0, sizeof(ot));
    ot.gpos = gpos_buf; ot.gpos_len = sizeof(gpos_buf);
    ot.script_tag = 0x44464C54u;
    uint32_t cps2[2] = { 'A', 'A' };
    assert(ttf_ot_shape(&font, &ot, cps2, 2, gids, kerns, 4) == 2);

    /* Format 2 with huge c1cnt=65535, c2cnt=65535 (must not overflow offset math). */
    put_be16(gpos_buf + 48, 2);
    put_be16(gpos_buf + 56, 2); /* fmt=2 */
    put_be16(gpos_buf + 58, 16); /* cov offset (at 72) */
    put_be16(gpos_buf + 60, 0x0004); /* vf1 = xAdvance */
    put_be16(gpos_buf + 62, 0);
    put_be16(gpos_buf + 64, 0); /* cd1 */
    put_be16(gpos_buf + 66, 0); /* cd2 */
    put_be16(gpos_buf + 68, 65535);
    put_be16(gpos_buf + 70, 65535);
    put_be16(gpos_buf + 72, 1); put_be16(gpos_buf + 74, 1); put_be16(gpos_buf + 76, 1);
    assert(ttf_ot_shape(&font, &ot, cps2, 2, gids, kerns, 4) == 2);

    /* GSUB Type 6 chaining self-loop (must terminate fast under call budget). */
    uint8_t gsub6[96];
    memset(gsub6, 0, sizeof(gsub6));
    memcpy(gsub6, gsub, 56);
    put_be16(gsub6 + 48, 6); /* Type 6 */
    /* Format 3 at 56: bc=0, ic=1 (cov at 76), lc=0, sc=1 (seq=0, lidx=0 -> self) */
    put_be16(gsub6 + 56, 3);
    put_be16(gsub6 + 58, 0);       /* backtrackCount */
    put_be16(gsub6 + 60, 1);       /* inputCount */
    put_be16(gsub6 + 62, 20);      /* inputCov[0] rel -> 76 */
    put_be16(gsub6 + 64, 0);       /* lookaheadCount */
    put_be16(gsub6 + 66, 1);       /* substCount */
    put_be16(gsub6 + 68, 0);       /* seqIdx = 0 */
    put_be16(gsub6 + 70, 0);       /* lookupListIndex = 0 (self!) */
    /* Coverage fmt 1 at 76 matching gid 1 */
    put_be16(gsub6 + 76, 1); put_be16(gsub6 + 78, 1); put_be16(gsub6 + 80, 1);
    memset(&ot, 0, sizeof(ot));
    ot.gsub = gsub6; ot.gsub_len = sizeof(gsub6);
    ot.script_tag = 0x44464C54u;
    assert(ttf_ot_shape(&font, &ot, cps, 1, gids, kerns, 4) == 1);
    printf("ttf_host: S7 OpenType & compound glyph security tests OK\n");
}

int main(int argc, char **argv) {
    int iters = (argc > 1) ? atoi(argv[1]) : 1000;
    uint32_t seed = (argc > 2) ? (uint32_t)strtoul(argv[2], NULL, 0) : 0x40c0ffeeu;
    test_synthetic();
    test_s7_ot_and_compound();
    test_noto_serif_if_present();
    test_jomolhari_if_present();
    test_fuzz(iters, seed);
    printf("ttf_host: PASS (%d fuzz iters)\n", iters);
    return 0;
}
