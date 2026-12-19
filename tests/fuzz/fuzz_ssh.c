#include "fuzz_common.h"
#include "net/ssh.h"

#include <stdlib.h>
#include <string.h>

static bool fuzz_hostkey_cb(void *ctx, const char *host, uint16_t port,
                            const char *key_type, const uint8_t *blob, size_t blob_len) {
    (void)host;
    (void)port;
    (void)key_type;
    (void)blob;
    (void)blob_len;
    return *(const bool *)ctx;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 2 || size > 65536u) return 0;

    uint8_t mode = data[0];
    const uint8_t *wire = data + 1;
    size_t wire_len = size - 1;

    fuzz_rng_reset(0x53534832ULL ^ (uint64_t)mode);
    fuzz_time_reset(1000ULL);

    static const uint8_t seed[32] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    bool accept_hk = (mode & 1u) != 0u;
    ssh_cfg_t cfg = {
        .host = "fuzz.local",
        .port = 22,
        .user = "alice",
        .password = (mode & 2u) ? "pw" : NULL,
        .ed25519_seed = (mode & 4u) ? seed : NULL,
        .timeout_ms = 5000,
        .hostkey_cb = fuzz_hostkey_cb,
        .hostkey_ctx = &accept_hk,
    };

    fuzz_io_t io;
    static const size_t k_chunks[4] = { 1u, 13u, 128u, 4096u };
    fuzz_io_init(&io, wire, wire_len, k_chunks[(mode >> 3) & 3u], false);

    ssh_session_t *s = NULL;
    if (ssh_open_io(&s, &cfg, fuzz_io_recv, fuzz_io_send, &io) == SSH_OK && s) {
        if (ssh_open_exec(s, "uname") == SSH_OK) {
            uint8_t out[256];
            bool is_err = false;
            for (int i = 0; i < 8; i++) {
                int r = ssh_channel_read(s, out, sizeof(out), &is_err);
                if (r <= 0) break;
            }
            (void)ssh_channel_write(s, (const uint8_t *)"ok\n", 3u);
        }
        ssh_close(s);
    }

    if (wire_len >= 32u) {
        char fp[80], pubtxt[200];
        (void)ssh_key_fingerprint_sha256(wire, wire_len, fp, sizeof(fp));
        (void)ssh_format_ed25519_pub(wire, "fuzz@lugalos", pubtxt, sizeof(pubtxt));
    }
    return 0;
}
