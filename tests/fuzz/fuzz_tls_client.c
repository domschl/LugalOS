#include "fuzz_common.h"
#include "net/tls.h"
#include "kernel/crypto.h"

#include <stdlib.h>
#include <string.h>

/* Fixed P-256 CA public key / server keypair for exercising signature & cert paths. */
static uint8_t g_ca_priv[32];
static uint8_t g_ca_pub[64];
static uint8_t g_dummy_cert[256];
static bool g_keys_ready;

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    fuzz_rng_reset(0x544C5331ULL);
    if (!g_keys_ready) {
        (void)p256_keypair(g_ca_priv, g_ca_pub);
        memset(g_dummy_cert, 0x30, sizeof(g_dummy_cert));
        g_keys_ready = true;
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 2) return 0;

    uint8_t mode = data[0];
    const uint8_t *wire = data + 1;
    size_t wire_len = size - 1;
    static const size_t k_chunks[4] = { 1u, 7u, 64u, 4096u };
    size_t chunk = k_chunks[(mode >> 3) & 3u];

    fuzz_rng_reset(0xC0FFEE1234ULL ^ (uint64_t)mode);
    fuzz_time_reset(1000ULL);
    fuzz_set_epoch((mode & 0x20u) != 0u, 1735689600LL * 1000000LL);

    fuzz_io_t io;
    fuzz_io_init(&io, wire, wire_len, chunk, (mode & 0x40u) != 0u);

    bool server_mode = (mode & 0x02u) != 0u;
    uint32_t rx_cap = server_mode ? TLS_RECORD_MAX
                                  : ((mode & 0x01u) ? TLS_RECORD_MAX : TLS_CLIENT_RX_MAX);
    uint8_t *rx = (uint8_t *)malloc(rx_cap);
    uint8_t *tx = (uint8_t *)malloc(TLS_TX_CAP);
    tls_t *t = (tls_t *)calloc(1u, sizeof(tls_t));
    if (!rx || !tx || !t) {
        free(rx);
        free(tx);
        free(t);
        return 0;
    }

    if (server_mode) {
        tls_server_init(t, g_dummy_cert, sizeof(g_dummy_cert), g_ca_priv,
                        fuzz_io_recv, fuzz_io_send, &io, rx, tx);
    } else {
        bool ok = tls_client_init(t, (mode & 0x80u) ? "192.168.1.1" : "node.local",
                                  (mode & 0x04u) ? NULL : g_ca_pub,
                                  fuzz_io_recv, fuzz_io_send, &io, rx, rx_cap, tx);
        if (!ok) {
            tls_wipe(t);
            free(rx);
            free(tx);
            free(t);
            return 0;
        }
        if (mode & 0x04u) {
            tls_client_set_insecure(t, true);
        }
    }

    uint8_t out[512];
    for (int i = 0; i < 64; i++) {
        int r = tls_read(t, out, sizeof(out));
        if (r == TLS_EOF || r == TLS_FAIL) break;
        if (tls_established(t)) {
            static const uint8_t msg[] = "PING";
            (void)tls_write(t, msg, sizeof(msg) - 1u);
        }
        (void)tls_flush(t);
    }
    tls_close(t);
    tls_wipe(t);

    free(rx);
    free(tx);
    free(t);
    return 0;
}
