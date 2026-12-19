#define _GNU_SOURCE
#include "fuzz_common.h"
#include "net/git.h"
#include "kernel/crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char g_repo[128];
static uint32_t g_runs;

static void cleanup_repo(void) {
    if (!g_repo[0]) return;
    char cmd[192];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", g_repo);
    (void)system(cmd);
    g_repo[0] = '\0';
}

static void reset_repo(void) {
    if (g_repo[0]) {
        char cmd[192];
        snprintf(cmd, sizeof(cmd), "rm -rf %s", g_repo);
        (void)system(cmd);
    }
    (void)git_init(g_repo);
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    snprintf(g_repo, sizeof(g_repo), "/tmp/lugalos_fuzz_git_%d", (int)getpid());
    atexit(cleanup_repo);
    reset_repo();
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 2 || size > 32768u) return 0;

    if ((++g_runs & 2047u) == 0u) {
        reset_repo();
    }

    uint8_t mode = data[0] & 3u;
    const uint8_t *body = data + 1;
    size_t body_len = size - 1;

    if (mode == 0u) {
        if (body_len < 2) return 0;
        size_t split = ((size_t)body[0] * (body_len - 1u)) / 256u;
        const uint8_t *base = body + 1;
        size_t base_len = split;
        const uint8_t *delta = body + 1 + split;
        size_t delta_len = (body_len - 1u) - split;
        uint8_t *out = NULL;
        size_t out_len = 0;
        if (git_apply_delta(base, base_len, delta, delta_len, &out, &out_len) == GIT_OK && out) {
            git_free(out, out_len + 1u);
        }
    } else if (mode == 1u) {
        (void)git_unpack_packfile(g_repo, body, body_len);
    } else if (mode == 2u) {
        /* Patch trailing 20-byte SHA-1 when input looks like PACK v2 so libFuzzer
         * reaches object parsing, zlib inflate, OFS_DELTA, and REF_DELTA paths. */
        uint8_t *copy = (uint8_t *)malloc(body_len);
        if (!copy) return 0;
        memcpy(copy, body, body_len);
        if (body_len >= 32u && memcmp(copy, "PACK", 4) == 0) {
            uint8_t digest[SHA1_DIGEST_LEN];
            sha1(copy, (uint32_t)(body_len - GIT_SHA1_LEN), digest);
            memcpy(copy + body_len - GIT_SHA1_LEN, digest, GIT_SHA1_LEN);
        }
        (void)git_unpack_packfile(g_repo, copy, body_len);
        free(copy);
    } else {
        /* Fuzz tree checkout & ref validation. */
        uint8_t tree_sha[GIT_SHA1_LEN];
        if (git_write_loose_obj(g_repo, GIT_OBJ_TREE, body, body_len, tree_sha) == GIT_OK) {
            (void)git_checkout_tree(g_repo, tree_sha);
        }
        char ref[64];
        size_t rlen = body_len < sizeof(ref) - 1u ? body_len : sizeof(ref) - 1u;
        memcpy(ref, body, rlen);
        ref[rlen] = '\0';
        (void)git_checkout_ref(g_repo, ref);
    }

    return 0;
}
