#include "zvm.h"
#include "zparse.h"
#include "ztext.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define Z_MAX_ADDRESS_SPACE 0x20000u

static const char *g_input_str;
static size_t g_input_pos;

static int mock_getc(void *user) {
    (void)user;
    if (!g_input_str || g_input_str[g_input_pos] == '\0') return '\n';
    return (unsigned char)g_input_str[g_input_pos++];
}

static void mock_putc(void *user, uint8_t ch) {
    (void)user;
    (void)ch;
}

static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void build_story(uint8_t *img, uint32_t sz) {
    memset(img, 0, sz);
    img[ZH_VERSION] = 3;
    put16(img + ZH_RELEASE, 1);
    memcpy(img + ZH_SERIAL, "840726", 6);
    put16(img + ZH_INITIAL_PC, 0x0200);
    put16(img + ZH_DICT_ADDR, 0x0100);
    put16(img + ZH_OBJECTS_ADDR, 0x0080);
    put16(img + ZH_GLOBALS_ADDR, 0x0180);
    put16(img + ZH_DYNAMIC_END, 0x01E0);
    put16(img + ZH_FILE_LEN, (uint16_t)(sz / 2u));
    /* Minimal dictionary at 0x0100: 0 separators, entry_len=7, 0 entries */
    img[0x0100] = 0;
    img[0x0101] = 7;
    put16(img + 0x0102, 0);
}

int main(void) {
    static uint8_t img[0x0400];
    build_story(img, sizeof(img));

    uint8_t *mem = calloc(1, Z_MAX_ADDRESS_SPACE);
    struct z_vm *vm = calloc(1, sizeof(*vm));
    assert(mem && vm);
    vm->m.mem = mem;
    vm->m.mem_size = Z_MAX_ADDRESS_SPACE;

    struct z_io io = { 0 };
    io.getc = mock_getc;
    io.putc = mock_putc;

    /* (d1) Short header rejected. */
    assert(zvm_init(vm, img, 32u, &io) == Z_ERR_TOO_SMALL);
    assert(zvm_init(vm, img, sizeof(img), &io) == Z_OK);

    /* (a) z_encode_word shift-char boundary ("north1", "sword!") must not overflow zc[6]. */
    g_input_str = "north1 sword!";
    g_input_pos = 0;
    vm->m.mem[0x0040] = 40; /* text_buf max */
    vm->m.mem[0x0070] = 4;  /* parse_buf max words */
    assert(zvm_aread(vm, 0x0040, 0x0070) == ZVM_OK);
    assert(vm->m.mem[0x0071] == 2);

    /* (c) zvm_serialize at max frames, max stack, and full dyn fits in ZVM_SAVEBUF_MAX. */
    vm->nframes = Z_MAX_FRAMES;
    vm->sp = Z_STACK_WORDS;
    for (uint32_t i = 0; i < vm->nframes; i++) {
        vm->frames[i].resume_pc = 0x0200;
        vm->frames[i].base_sp = 0;
        vm->frames[i].nlocals = Z_MAX_LOCALS;
        vm->frames[i].pending_dest = 0xFF;
    }
    uint32_t slen = zvm_serialize(vm, vm->savebuf, sizeof(vm->savebuf), 0x0200);
    assert(slen > ZVM_SAVE_HDR_LEN && slen <= sizeof(vm->savebuf));

    /* (b1) Truncated saves of lengths 0..33 must be rejected cleanly (no OOB read). */
    for (uint32_t t = 0; t < ZVM_SAVE_HDR_LEN; t++) {
        assert(zvm_deserialize(vm, vm->savebuf, t) == -1);
    }

    /* (b2) Corrupt frame-1 must fail without mutating vm->frames[0]. */
    uint8_t *bad = malloc(slen);
    assert(bad);
    memcpy(bad, vm->savebuf, slen);
    /* Corrupt frame 1's nlocals (offset ZVM_SAVE_HDR_LEN + 40 + 8) to 99. */
    bad[ZVM_SAVE_HDR_LEN + 40u + 8u] = 99u;
    vm->frames[0].resume_pc = 0x0234;
    vm->frames[0].base_sp = 5u;
    assert(zvm_deserialize(vm, bad, slen) == -1);
    assert(vm->frames[0].resume_pc == 0x0234 && vm->frames[0].base_sp == 5u);
    free(bad);

    /* Valid deserialize roundtrip with rng==0 must substitute non-zero seed. */
    put16(vm->savebuf + 18, 0);
    put16(vm->savebuf + 20, 0);
    assert(zvm_deserialize(vm, vm->savebuf, slen) == 0);
    assert(vm->rng_state != 0u);

    /* (d2) Unterminated Z-string and sibling cycle must terminate cleanly. */
    ztext_print(vm, Z_MAX_ADDRESS_SPACE - 4u);

    /* Set object 1 parent=1, child=2, sib=2; object 2 sib=2 (cycle). */
    uint32_t o1 = vm->m.objects_base + 62u;
    uint32_t o2 = o1 + 9u;
    vm->m.mem[o1 + 4u] = 1;
    vm->m.mem[o1 + 6u] = 2;
    vm->m.mem[o2 + 5u] = 2;
    /* Execute insert_obj(o=3, d=3) -> must stop with error (self-insert). */
    vm->m.mem[0x0200] = 0x0Eu; /* 2OP long insert_obj */
    vm->m.mem[0x0201] = 3u;
    vm->m.mem[0x0202] = 3u;
    vm->pc = 0x0200;
    vm->stop_reason = ZVM_OK;
    assert(zvm_step(vm) == ZVM_STOP_ERROR);

    /* Execute print (0xB2) at end-of-memory with unterminated string -> must stop cleanly. */
    vm->pc = Z_MAX_ADDRESS_SPACE - 2u;
    vm->m.mem[Z_MAX_ADDRESS_SPACE - 2u] = 0xB2u;
    vm->m.mem[Z_MAX_ADDRESS_SPACE - 1u] = 0x00u;
    vm->stop_reason = ZVM_OK;
    assert(zvm_step(vm) == ZVM_STOP_ERROR);

    free(vm);
    free(mem);
    printf("zmachine_host: S7 security tests OK\n");
    return 0;
}
