#include "fuzz_common.h"

#include <string.h>

static uint64_t g_fuzz_rng = 0x9E3779B97F4A7C15ULL;
static uint64_t g_fuzz_now_ms = 1000ULL;
static bool     g_fuzz_epoch_set = false;
static int64_t  g_fuzz_epoch_us = 0;

void fuzz_rng_reset(uint64_t seed) {
    g_fuzz_rng = seed ? seed : 0x9E3779B97F4A7C15ULL;
}

void fuzz_time_reset(uint64_t ms) {
    g_fuzz_now_ms = ms;
}

void fuzz_time_advance(uint64_t delta) {
    g_fuzz_now_ms += delta;
}

void fuzz_set_epoch(bool set, int64_t epoch_us) {
    g_fuzz_epoch_set = set;
    g_fuzz_epoch_us = epoch_us;
}

static uint64_t xorshift64(void) {
    uint64_t x = g_fuzz_rng;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    g_fuzz_rng = x;
    return x;
}

bool random_is_hardware(void) {
    return true;
}

void random_bytes(void *buf, uint32_t len) {
    uint8_t *p = (uint8_t *)buf;
    for (uint32_t i = 0; i < len; i++) {
        p[i] = (uint8_t)(xorshift64() & 0xFFu);
    }
}

uint64_t time_get_ms(void) {
    return g_fuzz_now_ms;
}

bool time_is_set(void) {
    return g_fuzz_epoch_set;
}

int64_t time_epoch_us(void) {
    return g_fuzz_epoch_us;
}

void fuzz_io_init(fuzz_io_t *io, const uint8_t *data, size_t len,
                  size_t max_chunk, bool eof_zero_once) {
    io->data = data;
    io->len = len;
    io->pos = 0;
    io->max_chunk = max_chunk ? max_chunk : 4096u;
    io->eof_zero_once = eof_zero_once;
    io->yielded_zero = false;
}

int fuzz_io_recv(void *ctx, uint8_t *buf, uint32_t len) {
    fuzz_io_t *io = (fuzz_io_t *)ctx;
    if (!io || !buf || len == 0) return 0;
    if (io->pos >= io->len) {
        if (io->eof_zero_once && !io->yielded_zero) {
            io->yielded_zero = true;
            g_fuzz_now_ms += 1;
            return 0;
        }
        return -1;
    }
    size_t avail = io->len - io->pos;
    size_t take = avail < (size_t)len ? avail : (size_t)len;
    if (take > io->max_chunk) take = io->max_chunk;
    memcpy(buf, io->data + io->pos, take);
    io->pos += take;
    return (int)take;
}

int fuzz_io_send(void *ctx, const uint8_t *buf, uint32_t len) {
    (void)ctx;
    (void)buf;
    return (int)len;
}
