#include "fuzz_common.h"
#include "kernel/zlib.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 65536u) return 0;

    (void)zlib_adler32(1u, data, size);
    (void)zlib_crc32(0u, data, size);

    uint8_t *out = (uint8_t *)malloc(32768u);
    uint8_t small[64];
    if (!out) return 0;

    size_t out_len = 0, consumed = 0;
    (void)zlib_inflate_raw(data, size, out, 32768u, &out_len, &consumed);
    (void)zlib_inflate_raw(data, size, small, sizeof(small), &out_len, &consumed);
    (void)zlib_inflate(data, size, out, 32768u, &out_len, &consumed);
    (void)zlib_inflate(data, size, small, sizeof(small), &out_len, &consumed);

    /* Wrap payload with valid zlib header (0x78, 0x9C) to penetrate DEFLATE decoder. */
    if (size >= 6u) {
        uint8_t *copy = (uint8_t *)malloc(size);
        if (copy) {
            memcpy(copy, data, size);
            copy[0] = 0x78u;
            copy[1] = 0x9Cu;
            (void)zlib_inflate(copy, size, out, 32768u, &out_len, &consumed);
            free(copy);
        }
    }

    /* Round-trip check for moderate inputs. */
    if (size <= 4096u) {
        size_t comp_cap = size + size / 8u + 128u;
        uint8_t *comp = (uint8_t *)malloc(comp_cap);
        if (comp) {
            size_t comp_len = 0;
            if (zlib_deflate(data, size, comp, comp_cap, &comp_len) == ZLIB_OK) {
                size_t rt_len = 0, rt_in = 0;
                int rc = zlib_inflate(comp, comp_len, out, 32768u, &rt_len, &rt_in);
                assert(rc == ZLIB_OK && rt_len == size);
                if (size) assert(memcmp(out, data, size) == 0);
            }
            if (zlib_deflate_raw(data, size, comp, comp_cap, &comp_len) == ZLIB_OK) {
                size_t rt_len = 0, rt_in = 0;
                int rc = zlib_inflate_raw(comp, comp_len, out, 32768u, &rt_len, &rt_in);
                assert(rc == ZLIB_OK && rt_len == size);
                if (size) assert(memcmp(out, data, size) == 0);
            }
            free(comp);
        }
    }

    free(out);
    return 0;
}
