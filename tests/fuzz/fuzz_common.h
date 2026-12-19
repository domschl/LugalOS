#ifndef LUGALOS_FUZZ_COMMON_H
#define LUGALOS_FUZZ_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void fuzz_rng_reset(uint64_t seed);
void fuzz_time_reset(uint64_t ms);
void fuzz_time_advance(uint64_t delta);
void fuzz_set_epoch(bool set, int64_t epoch_us);

/* Deterministic mock byte stream for protocol fuzzers. */
typedef struct {
    const uint8_t *data;
    size_t         len;
    size_t         pos;
    size_t         max_chunk;
    bool           eof_zero_once;
    bool           yielded_zero;
} fuzz_io_t;

void fuzz_io_init(fuzz_io_t *io, const uint8_t *data, size_t len,
                  size_t max_chunk, bool eof_zero_once);
int  fuzz_io_recv(void *ctx, uint8_t *buf, uint32_t len);
int  fuzz_io_send(void *ctx, const uint8_t *buf, uint32_t len);

#endif /* LUGALOS_FUZZ_COMMON_H */
