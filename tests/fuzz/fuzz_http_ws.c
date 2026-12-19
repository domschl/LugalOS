#include "fuzz_common.h"
#include "net/dns.h"
#include "net/http.h"
#include "net/websocket.h"

bool dns_resolve(const char *name, uint8_t ip_out[IPV4_LEN]) {
    (void)name;
    (void)ip_out;
    return false;
}

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 2u || size > 65536u) return 0;

    /* 1. WebSocket frame header parser + unmask + accept key. */
    ws_hdr_t h;
    uint32_t max_payload = (data[0] & 1u) ? 2048u : 4096u;
    int r = ws_parse_header(data + 1u, (uint32_t)(size - 1u), max_payload, &h);
    if (r > 0 && (size_t)r < size - 1u) {
        size_t avail = (size - 1u) - (size_t)r;
        uint32_t take = avail < h.payload_len ? (uint32_t)avail : h.payload_len;
        uint8_t *tmp = (uint8_t *)malloc(take ? take : 1u);
        if (tmp) {
            if (take) memcpy(tmp, data + 1u + r, take);
            ws_unmask(tmp, take, h.mask, 0);
            free(tmp);
        }
        uint8_t out[WS_HDR_MAX];
        (void)ws_build_header(out, h.opcode, h.payload_len, h.masked ? h.mask : NULL);
    }

    /* 2. HTTP URL parser and WebSocket Sec-WebSocket-Key accept calculation. */
    size_t slen = size < 512u ? size : 511u;
    char s[512];
    memcpy(s, data, slen);
    s[slen] = '\0';

    bool is_https = false;
    char host[128], path[256];
    uint16_t port = 0;
    (void)http_parse_url_ex(s, &is_https, host, sizeof(host), &port, path, sizeof(path));
    (void)http_parse_url(s, host, sizeof(host), &port, path, sizeof(path));

    char acc[WS_ACCEPT_LEN + 1];
    (void)ws_accept_key(s, acc);
    return 0;
}
