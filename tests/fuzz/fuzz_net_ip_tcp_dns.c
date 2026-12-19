#include "fuzz_common.h"
#include "net/ip.h"
#include "net/net_internal.h"
#include "net/tcp.h"
#include "fs/p9_link.h"

#include <stdlib.h>
#include <string.h>

static net_state_t g_net;
static netif_t g_nif = { .name = "fuzz0", .mac = { 0x02, 0, 0, 0, 0, 1 } };
static uint8_t g_tx[NETIF_FRAME_MAX];

net_state_t *net_mutable_state(void) { return &g_net; }
const net_state_t *net_state(void) { return &g_net; }
bool net_configured(void) { return g_net.configured; }
bool wifi_is_connected(void) { return false; }
const uint8_t *net_broadcast_mac(void) {
    static const uint8_t b[NETIF_MAC_LEN] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    return b;
}
uint8_t *net_tx_payload(void) { return g_tx + ETH_HDR_LEN; }
uint32_t net_tx_payload_max(void) { return NETIF_FRAME_MAX - ETH_HDR_LEN; }
int net_tx_send(const uint8_t dst_mac[NETIF_MAC_LEN], uint16_t ethertype, uint32_t payload_len) {
    (void)dst_mac; (void)ethertype; (void)payload_len;
    return 0;
}
void netif_mac_str(const uint8_t mac[NETIF_MAC_LEN], char *out) {
    (void)mac;
    strcpy(out, "02:00:00:00:00:01");
}
int p9_link_service(p9_link_t *link) {
    uint8_t buf[256];
    if (link->poll && link->poll(link) > 0) {
        int r = link->recv_frame(link, buf, sizeof(buf));
        if (r > 0) (void)link->send_frame(link, buf, (uint32_t)(r > 64 ? 64 : r));
    }
    return 0;
}
void p9_link_unregister_background(p9_link_t *link) { (void)link; }

static void udp_sink(void *ctx, const uint8_t src[IPV4_LEN], uint16_t sport,
                     const uint8_t *d, uint32_t len) {
    (void)ctx; (void)src; (void)sport; (void)d; (void)len;
}

static bool g_inited;
int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc; (void)argv;
    if (!g_inited) {
        memset(&g_net, 0, sizeof(g_net));
        g_net.nif = &g_nif;
        g_net.configured = true;
        g_net.ip[0] = 10; g_net.ip[1] = 0; g_net.ip[2] = 0; g_net.ip[3] = 2;
        g_net.mask[0] = 255; g_net.mask[1] = 255; g_net.mask[2] = 255; g_net.mask[3] = 0;
        g_net.gw[0] = 10; g_net.gw[1] = 0; g_net.gw[2] = 0; g_net.gw[3] = 1;
        (void)udp_bind(7777, udp_sink, NULL);
        (void)tcp_listen(564);
        g_inited = true;
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 2u || size > NETIF_FRAME_MAX + 1u) return 0;

    fuzz_rng_reset(0x4E455431ULL ^ data[0]);
    fuzz_time_advance(data[0]);

    uint8_t frame[NETIF_FRAME_MAX];
    size_t flen = size - 1u;
    memcpy(frame, data + 1u, flen);

    if (data[0] & 1u) {
        arp_input(frame, (uint32_t)flen);
    } else {
        ip_input(frame, (uint32_t)flen);
    }
    if ((data[0] & 0x0Eu) == 0u) {
        tcp_service();
    }
    return 0;
}
