#include "fuzz_common.h"
#include "kernel/der.h"
#include "kernel/tls_cert.h"
#include "kernel/crypto.h"

#include <stdlib.h>
#include <string.h>

static uint8_t g_ca_pub[64];
static bool g_ready;

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    uint8_t priv[32];
    fuzz_rng_reset(0x58353039ULL);
    if (!g_ready) {
        (void)p256_keypair(priv, g_ca_pub);
        g_ready = true;
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0 || size > 65536u) return 0;

    uint32_t len = (uint32_t)size;
    fuzz_set_epoch((data[0] & 1u) != 0u, 1735689600LL * 1000000LL);

    tls_cert_info_t info;
    (void)tls_cert_parse(data, len, &info);

    tls_trust_store_t store;
    (void)tls_trust_store_init(&store, data, len);

    /* Check leaf against DNS and IPv4 hosts. */
    (void)tls_cert_check(data, len, g_ca_pub, "node.local", &info);
    (void)tls_cert_check(data, len, g_ca_pub, "192.168.1.1", &info);

    /* Base64 & PEM decode paths. */
    uint8_t *decoded = (uint8_t *)malloc(len + 16u);
    if (decoded) {
        (void)base64_decode((const char *)data, len, decoded, len + 16u);
        uint32_t end = 0;
        int plen = pem_decode((const char *)data, len, "CERTIFICATE", decoded, len + 16u, &end);
        if (plen > 0) {
            (void)tls_cert_parse(decoded, (uint32_t)plen, &info);
            (void)tls_cert_check(decoded, (uint32_t)plen, g_ca_pub, "node.local", &info);
        }
        free(decoded);
    }

    /* Split on 2-byte BE length prefixes into up to 3 DER blobs for chain verification. */
    const uint8_t *ders[3] = { NULL, NULL, NULL };
    uint32_t lens[3] = { 0, 0, 0 };
    uint32_t count = 0;
    size_t pos = 0;
    while (count < 3u && pos + 2u <= size) {
        uint32_t blen = ((uint32_t)data[pos] << 8) | data[pos + 1u];
        pos += 2u;
        if (blen == 0 || blen > size - pos) break;
        ders[count] = data + pos;
        lens[count] = blen;
        pos += blen;
        count++;
    }
    if (count > 0) {
        (void)tls_cert_check_chain(ders, lens, count, g_ca_pub, NULL, "node.local", &info);
        if (pos < size && tls_trust_store_init(&store, data + pos, (uint32_t)(size - pos))) {
            (void)tls_cert_check_chain(ders, lens, count, NULL, &store, "node.local", &info);
        }
    }

    /* Also exercise raw DER reader loop to cover malformed lengths/tags directly. */
    der_span_t in = { data, len };
    for (int i = 0; i < 64 && in.len > 0; i++) {
        uint8_t tag = 0;
        der_span_t val;
        if (!der_next(&in, &tag, &val)) break;
    }

    return 0;
}
