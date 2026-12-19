#include "net/tcp.h"
#include "net/spartan.h"
#include "net/net_internal.h"
#include "fs/p9_link.h"
#include "fs/9p.h"
#include "kernel/palloc.h"
#include "kernel/printk.h"
#include "kernel/random.h"
#include "kernel/time.h"
#include <string.h>

/* --- Wire constants --- */
#define TCP_HDR_MIN   20
#define TCP_FIN       0x01
#define TCP_SYN       0x02
#define TCP_RST       0x04
#define TCP_PSH       0x08
#define TCP_ACK       0x10

#define TCP_OPT_END   0
#define TCP_OPT_NOP   1
#define TCP_OPT_MSS   2

/* Our MSS: one full frame minus the IPv4 and TCP headers. Advertised in the
 * SYN-ACK; a peer that offers none is assumed to want the RFC 1122 default. */
#define TCP_OUR_MSS      (NETIF_MTU - IPV4_HDR_LEN - TCP_HDR_MIN)
#define TCP_DEFAULT_MSS  536u

/* Retransmission. No RTT estimator: this is a LAN, the round trip is
 * sub-millisecond, and an estimator's value is in avoiding spurious
 * retransmissions on a path whose delay varies -- which is not this one. A
 * fixed initial timeout with exponential backoff has the property that
 * matters (a lost segment is resent, and a dead peer is given up on) with a
 * tenth of the state. */
#define TCP_RTO_INITIAL_MS  300u
#define TCP_RTO_MAX_MS      4800u
#define TCP_MAX_RETRIES     6

/* Long enough that a retransmitted FIN from the peer still finds the
 * connection, short enough that two slots are not tied up by a conversation
 * that ended. Not the RFC's 2*MSL, which on a LAN would be pure waste. */
#define TCP_TIME_WAIT_MS    2000u

/* Keepalive, for the server's 9P connections only (MQTT's stream has its own,
 * and a client connection is its owner's to watch). A peer that vanished
 * without a FIN -- unplugged, out of radio range, a laptop asleep, a browser
 * tab closed -- otherwise keeps its slot and its fids for good, and a node
 * with 2 or 4 slots is unreachable after that many. Idle this long, a probe
 * (an ACK for a byte already acknowledged, which any live TCP answers) every
 * interval; this many unanswered and the connection is reset: ~90 s. */
#define TCP_KA_IDLE_MS      60000u
#define TCP_KA_INTERVAL_MS  10000u
#define TCP_KA_PROBES       3u

/* Each connection costs two P9_MAX_MSIZE buffers, taken as one contiguous
 * palloc run at first use (ensure_bufs()): 16 KB for four on the RP2350 and the
 * ESP32-C6 (msize 2048). Four is MQTT, a 9P session, and the admin page's load
 * and WebSocket, whose closed load holds its slot through TIME_WAIT. */
#define TCP_MAX_CONNS 4

/* Q0's stream ring indexes the receive buffer modulo its size and lets the
 * byte counters wrap at 2^32. Both are only correct for a power-of-two size,
 * which P9_MAX_MSIZE is on every target today (2048 on RP2350 and the
 * ESP32-C6, 4096 elsewhere). Asserted rather than assumed, because the failure would be a
 * silently misplaced byte rather than a build error. */
_Static_assert((P9_MAX_MSIZE & (P9_MAX_MSIZE - 1)) == 0,
               "P9_MAX_MSIZE must be a power of two for the stream receive ring");

typedef enum {
    TCP_CLOSED = 0, TCP_LISTEN, TCP_SYN_SENT, TCP_SYN_RECEIVED, TCP_ESTABLISHED,
    TCP_FIN_WAIT_1, TCP_FIN_WAIT_2, TCP_CLOSE_WAIT, TCP_CLOSING,
    TCP_LAST_ACK, TCP_TIME_WAIT
} tcp_state_t;

static const char *state_name(tcp_state_t s) {
    switch (s) {
        case TCP_CLOSED:       return "CLOSED";
        case TCP_LISTEN:       return "LISTEN";
        case TCP_SYN_SENT:     return "SYN_SENT";
        case TCP_SYN_RECEIVED: return "SYN_RECEIVED";
        case TCP_ESTABLISHED:  return "ESTABLISHED";
        case TCP_FIN_WAIT_1:   return "FIN_WAIT_1";
        case TCP_FIN_WAIT_2:   return "FIN_WAIT_2";
        case TCP_CLOSE_WAIT:   return "CLOSE_WAIT";
        case TCP_CLOSING:      return "CLOSING";
        case TCP_LAST_ACK:     return "LAST_ACK";
        case TCP_TIME_WAIT:    return "TIME_WAIT";
    }
    return "?";
}

typedef struct {
    bool in_use;
    tcp_state_t state;
    uint8_t peer_ip[IPV4_LEN];
    uint16_t local_port, peer_port;

    uint32_t snd_una;      /* oldest unacknowledged byte */
    uint32_t snd_nxt;      /* next byte to send */
    uint32_t snd_wnd;      /* what the peer will accept */
    uint32_t rcv_nxt;      /* next byte we expect */
    uint32_t peer_mss;

    /* Receive: in-order bytes waiting for the 9P server to take a frame.
     * Sized at one msize, because that is the largest thing the layer above
     * ever asks for in one piece. */
    uint8_t *rx;
    uint32_t rx_len;

    /* Q0, stream connections only: `rx` is a single-producer/single-consumer
     * ring, and these two are what make it safe to read from a task that is
     * not the pump.
     *
     * The 9P face consumes `rx` by memmove()ing the remainder down, which is
     * correct on `netsrv`'s own call stack and only there -- a reader on
     * another task moves the very bytes tcp_input() is appending to. A stream
     * has an owner that is never the pump, and on RP2350 those two run on
     * different cores at the same instant, so the shape has to change rather
     * than the odds.
     *
     * So for a stream: `rx_len` is a **monotonic byte counter written only by
     * the pump**, `rx_head` a monotonic counter **written only by the
     * owner**, occupancy is their difference, and the buffer is indexed
     * modulo its size. Neither side ever moves memory the other is touching,
     * and the counters wrapping at 2^32 is harmless because only the
     * difference is ever used. P9_MAX_MSIZE is a power of two on every
     * target, so the modulo is a mask. */
    uint32_t rx_head;

    /* Send: one complete 9P reply, retained until every byte of it is
     * acknowledged, which is what makes retransmission a matter of rewinding
     * rather than of remembering segments. */
    uint8_t *tx;
    uint32_t tx_len;       /* bytes held */
    uint32_t tx_seq;       /* sequence number of tx[0] */

    uint64_t rto_at_ms;    /* 0 = no timer running */
    uint32_t rto_ms;
    uint32_t retries;
    uint64_t time_wait_at_ms;
    uint64_t last_rx_ms;   /* any segment from the peer: keepalive's clock */
    uint32_t ka_probes;    /* sent since then, unanswered */

    bool fin_sent;
    bool need_ack;         /* something changed that the peer should hear about */

    /* R3b: we opened this one, so we are the 9P *client* on it. tcp_service()
     * must not offer it to the server -- on this wire the peer answers us,
     * exactly the distinction kernel/board.c makes for the UART1 downlink by
     * withholding DEV_F_BACKGROUND_9P. */
    bool is_client;

    /* Q0: this connection carries bytes, not 9P frames. Distinct from
     * is_client on purpose -- (net-mount) dials 9P deliberately, so "we
     * dialled" and "this is not 9P" are two different facts and conflating
     * them is how a stream would end up being offered to the 9P server. A
     * stream connection has no p9_link_t face: conn_init_link() is never
     * called for one. */
    bool is_stream;

    /* A stream accepted on a stream listener, not yet taken by tcp_stream_accept(). */
    bool accept_pending;

    /* Q0: the owner has closed a stream whose send buffer has not drained.
     * A FIN occupies the sequence number after the last data byte, so sending
     * one while bytes are still buffered gives it *their* number and the data
     * is never seen -- which is exactly what happened to the first MQTT
     * DISCONNECT: two bytes written, close called immediately, broker saw a
     * FIN and no packet. The close is therefore deferred to the pump, which
     * sends it once the buffer is empty. */
    bool close_pending;

    /* Bumped every time the slot is reused. The link carries its own epoch in
     * `ctx`, so a mount left holding a link whose connection has since died
     * and been replaced fails cleanly instead of silently attaching itself to
     * a stranger's session -- the one aliasing hazard a fixed slot table
     * has. */
    uint32_t epoch;

    p9_link_t link;
} tcp_conn_t;

/* guarded by: net_lock() (net/stack.c), for the connections, the listeners
 * and the counters down to g_ephemeral: the stack task holds it for its round,
 * and every entry point below takes it. A stream's buffers additionally keep
 * the fill-only-when-empty rule described above tcp_stream_writable(). */
static tcp_conn_t g_conns[TCP_MAX_CONNS];
static uint8_t *g_bufs;                /* one palloc run, carved per connection */
#define TCP_MAX_LISTENERS 4
static uint16_t g_listen_ports[TCP_MAX_LISTENERS];
static uint32_t g_num_listeners;
/* Listeners whose connections are streams for a server task (tcp_stream_accept()), not 9P links. */
static uint16_t g_stream_ports[TCP_MAX_LISTENERS];
static uint32_t g_num_stream_listeners;
static uint32_t g_accepted_total, g_reset_total;
/* Hardware-TRNG-seeded ISN when random_is_hardware() is true; falls back to
 * a monotonic counter + uptime ms on targets without physical entropy. */
static uint32_t g_iss_counter = 0x1000;
static uint32_t g_ephemeral;

static uint32_t tcp_next_isn(void) {
    uint32_t ms = (uint32_t)time_get_ms();
    g_iss_counter += 0x10000u + ms;
    if (random_is_hardware()) {
        uint32_t r = 0;
        random_bytes(&r, sizeof(r));
        return r + (ms << 8);
    }
    return g_iss_counter;
}

static int ensure_bufs(void);

/* Wrap-safe sequence comparison -- the reason every one of these is a
 * subtraction cast to signed rather than a plain <. */
static inline bool seq_lt(uint32_t a, uint32_t b)  { return (int32_t)(a - b) <  0; }
static inline bool seq_leq(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }
static inline bool seq_gt(uint32_t a, uint32_t b)  { return (int32_t)(a - b) >  0; }

static uint16_t rd16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] << 8 | p[1]); }
static uint32_t rd32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

/* The TCP checksum covers the same pseudo-header UDP's does. */
static uint16_t tcp_checksum(const uint8_t *src, const uint8_t *dst,
                             const uint8_t *seg, uint32_t len) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < IPV4_LEN; i += 2) sum += rd16(src + i);
    for (uint32_t i = 0; i < IPV4_LEN; i += 2) sum += rd16(dst + i);
    sum += IP_PROTO_TCP;
    sum += len;
    for (uint32_t i = 0; i + 1 < len; i += 2) sum += rd16(seg + i);
    if (len & 1u) sum += (uint32_t)seg[len - 1] << 8;
    while (sum >> 16) sum = (sum & 0xffffu) + (sum >> 16);
    return (uint16_t)(~sum & 0xffffu);
}

/* How much we are willing to receive right now: whatever is free in the
 * receive buffer.
 *
 * §2 said "a fixed receive window of one MSS". Advertising the buffer's real
 * free space instead is not a scope increase -- it is the same buffer and the
 * same code -- and a one-MSS window on a buffer that holds a whole msize
 * would cost a round trip per segment for nothing. A full buffer advertises
 * zero, which is correct and handled: tcp_service() sends a window update as
 * soon as the 9P server takes the frame. */
static uint32_t rcv_window(const tcp_conn_t *c) {
    if (c->is_stream) return P9_MAX_MSIZE - (c->rx_len - c->rx_head);
    return P9_MAX_MSIZE - c->rx_len;
}

static int tcp_emit(tcp_conn_t *c, uint8_t flags, uint32_t seq,
                    const uint8_t *data, uint32_t data_len, bool with_mss) {
    uint8_t *seg = net_tx_payload() + IPV4_HDR_LEN;
    uint32_t hdr = TCP_HDR_MIN + (with_mss ? 4u : 0u);

    /* Clear "the peer should hear from us" *before* reading the window this
     * segment will carry, never after. A reader (tcp_stream_read(),
     * link_recv_frame()) runs on another task and sets need_ack when it frees
     * buffer space. If it ran between our window computation and a clear at
     * the end -- preempted by the tick, or on the other hart -- this segment
     * carried the old, closed window *and* its request for an update was
     * erased: the peer waited on its persist timer, which over slirp backs off
     * to ~20 s. That was the MQTT subscribe test's rare "malformed packet left
     * the connection open" (2026-10-12): the bytes arrived 20 s late. Cleared
     * first, a read that lands after the clear leaves the flag set and the next
     * pump sends the fresh window. */
    c->need_ack = false;
    __asm__ __volatile__("fence w, r" ::: "memory");   /* the clear, then the window's loads */

    wr16(seg + 0, c->local_port);
    wr16(seg + 2, c->peer_port);
    wr32(seg + 4, seq);
    wr32(seg + 8, c->rcv_nxt);
    seg[12] = (uint8_t)((hdr / 4u) << 4);
    seg[13] = flags;
    wr16(seg + 14, (uint16_t)(rcv_window(c) > 0xffffu ? 0xffffu : rcv_window(c)));
    seg[16] = 0; seg[17] = 0;
    seg[18] = 0; seg[19] = 0;              /* no urgent pointer, ever */

    if (with_mss) {
        seg[20] = TCP_OPT_MSS; seg[21] = 4;
        wr16(seg + 22, (uint16_t)TCP_OUR_MSS);
    }
    if (data_len) memcpy(seg + hdr, data, data_len);

    uint32_t total = hdr + data_len;
    uint16_t ck = tcp_checksum(net_state()->ip, c->peer_ip, seg, total);
    wr16(seg + 16, ck);

    return ip_send(IP_PROTO_TCP, c->peer_ip, total);
}

/* A reset for a segment that belongs to no connection. Built without a
 * tcp_conn_t because by definition there is not one -- which is exactly the
 * case a server must handle without allocating anything. */
static void tcp_reset_stray(const uint8_t peer_ip[IPV4_LEN], const uint8_t *seg,
                            uint32_t seg_len, uint32_t data_len) {
    if (seg[13] & TCP_RST) return;         /* never answer a reset with a reset */
    (void)seg_len;

    uint8_t *out = net_tx_payload() + IPV4_HDR_LEN;
    uint32_t their_seq = rd32(seg + 4);
    uint32_t their_ack = rd32(seg + 8);
    bool they_acked = (seg[13] & TCP_ACK) != 0;

    wr16(out + 0, rd16(seg + 2));          /* our port is their destination */
    wr16(out + 2, rd16(seg + 0));
    if (they_acked) {
        wr32(out + 4, their_ack);
        wr32(out + 8, 0);
        out[13] = TCP_RST;
    } else {
        wr32(out + 4, 0);
        wr32(out + 8, their_seq + data_len + ((seg[13] & (TCP_SYN | TCP_FIN)) ? 1u : 0u));
        out[13] = TCP_RST | TCP_ACK;
    }
    out[12] = (TCP_HDR_MIN / 4u) << 4;
    wr16(out + 14, 0);
    out[16] = 0; out[17] = 0;
    out[18] = 0; out[19] = 0;

    uint16_t ck = tcp_checksum(net_state()->ip, peer_ip, out, TCP_HDR_MIN);
    wr16(out + 16, ck);
    ip_send(IP_PROTO_TCP, peer_ip, TCP_HDR_MIN);
    g_reset_total++;
}

static void conn_release(tcp_conn_t *c) {
    /* A stream has no link face, so there is nothing registered under it.
     * The call would be a harmless pointer comparison, but "no link" is the
     * property being maintained and code that pretends otherwise invites the
     * next reader to hand one out. */
    if (c->state != TCP_CLOSED && !c->is_stream) p9_link_unregister_background(&c->link);
    /* A server connection's peer may hold fids on this node's 9P server;
     * nothing else will release them now (p9_link_closed()). */
    if (c->state != TCP_CLOSED && !c->is_stream && !c->is_client) p9_link_closed(&c->link);
    if (c->link.prot) {
        memset(c->link.prot, 0, sizeof *c->link.prot);   /* the session key goes with the connection */
        c->link.prot = NULL;
    }
    c->in_use = false;
    c->state = TCP_CLOSED;
    c->epoch++;            /* every link handed out for this slot is now stale */
    c->rx_len = 0;
    c->rx_head = 0;
    c->tx_len = 0;
    c->close_pending = false;
    c->rto_at_ms = 0;
    c->last_rx_ms = 0;
    c->ka_probes = 0;
    c->fin_sent = false;
    c->need_ack = false;
}

static void conn_abort(tcp_conn_t *c) {
    if (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT ||
        c->state == TCP_SYN_RECEIVED || c->state == TCP_FIN_WAIT_1 ||
        c->state == TCP_FIN_WAIT_2) {
        tcp_emit(c, TCP_RST, c->snd_nxt, NULL, 0, false);
        g_reset_total++;
    }
    conn_release(c);
}

/* --- p9_link_t glue: an accepted connection *is* a link ---
 *
 * This is what makes a sunk cost of days rather than weeks. The auth
 * gate, `auth_required`, the background service, `p9auth` and the entire host
 * side connect to a byte stream, and TCP is one. */

static tcp_conn_t *link_conn(p9_link_t *link) {
    for (uint32_t i = 0; i < TCP_MAX_CONNS; i++) {
        tcp_conn_t *c = &g_conns[i];
        if (&c->link != link) continue;
        /* The epoch check is what makes a stale link safe to hold. */
        if ((uint32_t)(uintptr_t)link->ctx != c->epoch) return NULL;
        return c;
    }
    return NULL;
}

/* 9P frames are length-prefixed, so the stream needs no further framing --
 * the same reasoning drivers/virtio_console.c's link uses. */
static uint32_t framed_len(const tcp_conn_t *c) {
    if (c->rx_len < 4) return 0;
    uint32_t n = (uint32_t)c->rx[0] | ((uint32_t)c->rx[1] << 8) |
                 ((uint32_t)c->rx[2] << 16) | ((uint32_t)c->rx[3] << 24);
    /* A protected session (fs/p9_protect.h): each frame is followed by its tag, which is the
     * link layer's to check; the stream just has to hand it the two together. */
    if (c->link.prot && c->link.prot->state == P9_PROT_ACTIVE) n += P9_TAG_LEN;
    return n;
}

static int link_poll(p9_link_t *link);
static int link_poll_locked(p9_link_t *link) {
    tcp_conn_t *c = link_conn(link);
    if (!c || !c->in_use) return -1;
    uint32_t declared = framed_len(c);
    if (declared == 0) return 0;
    if (declared < 7 || declared > P9_MAX_MSIZE) return -1;   /* corrupt stream (the tag counts) */
    return (c->rx_len >= declared) ? 1 : 0;
}

static int link_recv_frame(p9_link_t *link, uint8_t *buf, uint32_t max_len);
static int link_recv_frame_locked(p9_link_t *link, uint8_t *buf, uint32_t max_len) {
    tcp_conn_t *c = link_conn(link);
    if (!c || !c->in_use) return -1;
    uint32_t declared = framed_len(c);
    if (declared < 7 || declared > max_len || c->rx_len < declared) return -1;

    memcpy(buf, c->rx, declared);
    c->rx_len -= declared;
    if (c->rx_len) memmove(c->rx, c->rx + declared, c->rx_len);
    /* The window just reopened. Saying so promptly is what keeps a peer that
     * filled the buffer from waiting on its own persist timer. Ordered after
     * the buffer update, and safe against the pump because tcp_emit() clears
     * the flag before it reads the window (see there). */
    __asm__ __volatile__("fence w, w" ::: "memory");
    c->need_ack = true;
    return (int)declared;
}

static int link_send_frame(p9_link_t *link, const uint8_t *buf, uint32_t len);
static int link_send_frame_locked(p9_link_t *link, const uint8_t *buf, uint32_t len) {
    tcp_conn_t *c = link_conn(link);
    if (!c || !c->in_use || len == 0 || len > P9_MAX_MSIZE) return -1;
    /* Never blocks. tcp_service() only offers a connection to the 9P server
     * when its send buffer is already empty, so this cannot be reached with
     * one outstanding -- and if it somehow is, refusing is right: blocking
     * here would be blocking the only task that can drain it.
     *
     * That guarantee genuinely did not hold for one release, 2026-08-31: a
     * server-accepted connection's link was *also* registered with
     * p9_link_register_background() (below, at TCP_SYN_RECEIVED -- since
     * removed), so p9srv's background sweep served the same link as
     * tcp_service()'s own direct call. p9_link_pump()'s own lock serialises
     * the two pumps against each other, but not netsrv's external
     * tx_len==0 check against p9srv's already having set it moments before
     * -- so this branch *could* be reached with one outstanding, refuse
     * correctly, and the request already dequeued by the pump that lost the
     * race was gone for good (p9_route_frame() never retries). Reproduced
     * on hardware with a burst of pipelined requests; see
     * R4 notes for the full account. */
    if (c->tx_len) return -1;

    memcpy(c->tx, buf, len);
    c->tx_len = len;
    c->tx_seq = c->snd_nxt;
    return (int)len;
}

/* The state of a protected session, one per connection slot, in a page taken the first time a
 * client offers the extension: a board whose peers never do pays nothing, and the link structs stay
 * small (the Tab5 has bytes of low RAM to spare).
 * single task: netsrv (the 9P handler that asks runs there). */
static p9_prot_t *g_prot_slots;

static p9_prot_t *tcp_prot_get(p9_link_t *link) {
    tcp_conn_t *c = link_conn(link);
    if (!c) return NULL;
    if (!g_prot_slots) g_prot_slots = (p9_prot_t *)palloc_pages(1);
    return g_prot_slots ? &g_prot_slots[c - g_conns] : NULL;
}

static void conn_init_link(tcp_conn_t *c) {
    c->link.name = c->is_client ? "tcpout" : "tcpnet";
    /* A server connection can carry a protected session; a dialled one is the client. */
    c->link.prot_get = c->is_client ? NULL : tcp_prot_get;
    c->link.prot = NULL;
    c->link.poll = link_poll;
    c->link.send_frame = link_send_frame;
    c->link.recv_frame = link_recv_frame;
    c->link.ctx = (void *)(uintptr_t)c->epoch;
    /* A network link, so the gate applies. This is the whole
     * reason `auth_required` lives on the link rather than in the server. */
    c->link.auth_required = true;
}

/* --- Transmit --- */

/* Sends whatever the window allows from the send buffer, plus a FIN when the
 * buffer has drained and one is due. */
static void tcp_transmit(tcp_conn_t *c) {
    uint32_t in_flight = c->snd_nxt - c->snd_una;
    uint32_t held = c->tx_len;
    uint32_t offset = c->snd_nxt - c->tx_seq;

    while (held > offset) {
        uint32_t usable = (c->snd_wnd > in_flight) ? c->snd_wnd - in_flight : 0;
        if (usable == 0) break;
        uint32_t chunk = held - offset;
        if (chunk > c->peer_mss) chunk = c->peer_mss;
        if (chunk > usable) chunk = usable;
        if (chunk == 0) break;

        tcp_emit(c, TCP_ACK | TCP_PSH, c->snd_nxt, c->tx + offset, chunk, false);
        c->snd_nxt += chunk;
        in_flight += chunk;
        offset += chunk;
        if (c->rto_at_ms == 0) {
            c->rto_ms = TCP_RTO_INITIAL_MS;
            c->rto_at_ms = time_get_ms() + c->rto_ms;
            c->retries = 0;
        }
    }

    if (c->need_ack) tcp_emit(c, TCP_ACK, c->snd_nxt, NULL, 0, false);
}

static void tcp_retransmit(tcp_conn_t *c) {
    uint32_t held = c->tx_len;
    uint32_t offset = c->snd_una - c->tx_seq;
    if (held > offset) {
        uint32_t chunk = held - offset;
        if (chunk > c->peer_mss) chunk = c->peer_mss;
        tcp_emit(c, TCP_ACK | TCP_PSH, c->snd_una, c->tx + offset, chunk, false);
    } else if (c->fin_sent) {
        tcp_emit(c, TCP_ACK | TCP_FIN, c->snd_una, NULL, 0, false);
    } else if (c->state == TCP_SYN_RECEIVED) {
        tcp_emit(c, TCP_SYN | TCP_ACK, c->snd_una, NULL, 0, true);
    } else if (c->state == TCP_SYN_SENT) {
        tcp_emit(c, TCP_SYN, c->snd_una, NULL, 0, true);
    }
    c->rto_ms = (c->rto_ms * 2u > TCP_RTO_MAX_MS) ? TCP_RTO_MAX_MS : c->rto_ms * 2u;
    c->rto_at_ms = time_get_ms() + c->rto_ms;
    c->retries++;
}

static void send_fin(tcp_conn_t *c) {
    c->fin_sent = true;
    tcp_emit(c, TCP_ACK | TCP_FIN, c->snd_nxt, NULL, 0, false);
    c->snd_nxt++;
    if (c->rto_at_ms == 0) {
        c->rto_ms = TCP_RTO_INITIAL_MS;
        c->rto_at_ms = time_get_ms() + c->rto_ms;
        c->retries = 0;
    }
}

/* --- Receive --- */

static tcp_conn_t *find_conn(const uint8_t src[IPV4_LEN], uint16_t sport, uint16_t dport) {
    for (uint32_t i = 0; i < TCP_MAX_CONNS; i++) {
        tcp_conn_t *c = &g_conns[i];
        if (c->in_use && c->peer_port == sport && c->local_port == dport &&
            memcmp(c->peer_ip, src, IPV4_LEN) == 0) return c;
    }
    return NULL;
}

static tcp_conn_t *free_conn(void) {
    for (uint32_t i = 0; i < TCP_MAX_CONNS; i++) {
        if (!g_conns[i].in_use) return &g_conns[i];
    }
    return NULL;
}

static uint32_t parse_mss(const uint8_t *seg, uint32_t hdr_len) {
    uint32_t i = TCP_HDR_MIN;
    while (i + 1 < hdr_len) {
        uint8_t kind = seg[i];
        if (kind == TCP_OPT_END) break;
        if (kind == TCP_OPT_NOP) { i++; continue; }
        uint8_t olen = seg[i + 1];
        if (olen < 2 || i + olen > hdr_len) break;      /* malformed: stop, do not guess */
        if (kind == TCP_OPT_MSS && olen == 4) return rd16(seg + i + 2);
        i += olen;
    }
    return 0;
}

/* A slot whose peer has already closed, released for a new connection.
 *
 * With TCP_MAX_CONNS == 2 and a sensor node's MQTT connection holding one slot for good, a 9P client
 * that reconnected right after its last session was refused (45.8/45.11, tests/hw/test_wifi.py): the
 * old slot was still winding down. Which state it winds down through depends on who closes first --
 * TIME_WAIT when we did; CLOSE_WAIT and then LAST_ACK when the client did, which is the usual case
 * (only TIME_WAIT was recycled at first, and the refusals came back as soon as MQTT took the other
 * slot). In every one of these the peer has finished with the conversation, so a new SYN may take
 * the slot: TIME_WAIT first (nothing left to lose), then LAST_ACK/CLOSING (only our FIN's ACK is
 * outstanding), and CLOSE_WAIT last -- and only for a 9P link, never a stream, whose owner (mqttd)
 * still holds it and decides when it ends. Linux reuses TIME_WAIT for a new SYN too (RFC 6191).
 * conn_release() bumps the slot's epoch, so anything still holding the old link sees it go stale. */
static tcp_conn_t *recycle_finished(void) {
    static const tcp_state_t order[] = {
        TCP_TIME_WAIT, TCP_FIN_WAIT_2, TCP_FIN_WAIT_1, TCP_LAST_ACK, TCP_CLOSING, TCP_CLOSE_WAIT
    };
    for (uint32_t k = 0; k < sizeof order / sizeof order[0]; k++) {
        for (uint32_t i = 0; i < TCP_MAX_CONNS; i++) {
            tcp_conn_t *c = &g_conns[i];
            if (!c->in_use || c->state != order[k]) continue;
            if (c->is_stream && (order[k] == TCP_CLOSE_WAIT || order[k] == TCP_FIN_WAIT_1 || order[k] == TCP_FIN_WAIT_2)) continue;
            conn_abort(c);                 /* an RST where the state still owes the peer one */
            return c;
        }
    }
    return NULL;
}

static void accept_syn(const uint8_t src[IPV4_LEN], const uint8_t *seg,
                       uint16_t sport, uint16_t dport, uint32_t hdr_len, bool stream) {
    tcp_conn_t *c = free_conn();
    if (!c) c = recycle_finished();
    if (!c) {
        /* Both slots busy with live conversations. A reset is the honest
         * answer -- better than a silent drop, which looks to the client like
         * a black hole. */
        tcp_reset_stray(src, seg, hdr_len, 0);
        return;
    }
    /* The epoch survives the reset of the slot, as in the active open below: it is what makes a link
     * handed out for an earlier conversation on this slot stale. Zeroed with the rest, every accepted
     * connection restarted at 0 -- and a stale link from the slot's first conversation matched again. */
    uint32_t epoch = c->epoch;
    memset(c, 0, sizeof(*c));
    c->epoch = epoch;
    c->in_use = true;
    c->state = TCP_SYN_RECEIVED;
    memcpy(c->peer_ip, src, IPV4_LEN);
    c->peer_port = sport;
    c->local_port = dport;
    c->rx = g_bufs + (uint32_t)(c - g_conns) * (P9_MAX_MSIZE * 2u);
    c->tx = c->rx + P9_MAX_MSIZE;

    uint32_t mss = parse_mss(seg, hdr_len);
    c->peer_mss = mss ? mss : TCP_DEFAULT_MSS;
    if (c->peer_mss > TCP_OUR_MSS) c->peer_mss = TCP_OUR_MSS;

    c->rcv_nxt = rd32(seg + 4) + 1;              /* the SYN itself consumes one */
    uint32_t iss = tcp_next_isn();
    c->snd_una = iss;
    c->snd_nxt = iss;
    c->snd_wnd = rd16(seg + 14);

    if (stream) {
        c->is_stream = true;        /* no link face: see tcp_stream_open_locked() */
        c->accept_pending = true;
    } else {
        conn_init_link(c);
    }
    tcp_emit(c, TCP_SYN | TCP_ACK, c->snd_nxt, NULL, 0, true);
    c->snd_nxt++;                                 /* our SYN consumes one too */
    c->rto_ms = TCP_RTO_INITIAL_MS;
    c->rto_at_ms = time_get_ms() + c->rto_ms;
    c->retries = 0;
}

/* R3b: the active open.
 *
 * Half the state machine was unreachable without it -- SYN_SENT never
 * entered, and FIN_WAIT_1/FIN_WAIT_2/CLOSING/TIME_WAIT only reachable if we
 * are the side that closes, which nothing was. It is also what lets one node
 * mount another's namespace over IP rather than over a cable, which is phase
 * 5's distributed story finally running on a network.
 *
 * Returns a link that is not yet usable: the caller polls tcp_link_ready()
 * until the handshake completes. Non-blocking on purpose -- the task that
 * would have to wait is often the one whose pump completes it. */
/* The half of an active open that has nothing to do with what the connection
 * will carry. Shared by tcp_connect() (9P) and tcp_stream_open() (Q0, bytes)
 * so the two cannot drift in the sequence-number and buffer arithmetic, which
 * is the part neither of them is really about.
 *
 * Deliberately stops short of sending the SYN: the caller has to install the
 * connection's *face* -- a p9_link_t or a stream handle -- before a reply can
 * arrive on another task, and that means before the SYN goes out rather than
 * after. */
static tcp_conn_t *conn_dial(const uint8_t ip[IPV4_LEN], uint16_t port) {
    if (!net_configured() || !ip || port == 0) return NULL;
    if (ensure_bufs() != 0) return NULL;

    tcp_conn_t *c = free_conn();
    if (!c) c = recycle_finished();
    if (!c) return NULL;

    uint32_t epoch = c->epoch;
    memset(c, 0, sizeof(*c));
    c->epoch = epoch;
    c->in_use = true;
    c->is_client = true;
    c->state = TCP_SYN_SENT;
    memcpy(c->peer_ip, ip, IPV4_LEN);
    c->peer_port = port;
    /* An ephemeral source port from the IANA dynamic range, stepped per
     * connection so a reconnect after a reset does not land on the four-tuple
     * the peer may still be holding in TIME_WAIT. */
    c->local_port = (uint16_t)(49152u + (g_ephemeral++ & 0x3fffu));
    c->rx = g_bufs + (uint32_t)(c - g_conns) * (P9_MAX_MSIZE * 2u);
    c->tx = c->rx + P9_MAX_MSIZE;
    c->peer_mss = TCP_DEFAULT_MSS;
    uint32_t iss = tcp_next_isn();
    c->snd_una = iss;
    c->snd_nxt = iss;
    c->snd_wnd = TCP_OUR_MSS;      /* until the peer tells us otherwise */
    return c;
}

static void conn_start_syn(tcp_conn_t *c) {
    tcp_emit(c, TCP_SYN, c->snd_nxt, NULL, 0, true);
    c->snd_nxt++;
    c->rto_ms = TCP_RTO_INITIAL_MS;
    c->rto_at_ms = time_get_ms() + c->rto_ms;
    c->retries = 0;
}

static p9_link_t * tcp_connect_locked(const uint8_t ip[IPV4_LEN], uint16_t port) {
    tcp_conn_t *c = conn_dial(ip, port);
    if (!c) return NULL;
    conn_init_link(c);
    conn_start_syn(c);
    return &c->link;
}

/* 1 established, 0 still handshaking, -1 refused or gone. */
static int tcp_link_ready_locked(p9_link_t *link) {
    tcp_conn_t *c = link_conn(link);
    if (!c || !c->in_use) return -1;
    if (c->state == TCP_ESTABLISHED) return 1;
    if (c->state == TCP_SYN_SENT || c->state == TCP_SYN_RECEIVED) return 0;
    return -1;
}

/* Our own close: the graceful one, which is the path FIN_WAIT_1 exists for. */
static void tcp_close_locked(p9_link_t *link) {
    tcp_conn_t *c = link_conn(link);
    if (!c || !c->in_use) return;
    if (c->state == TCP_ESTABLISHED) {
        send_fin(c);
        c->state = TCP_FIN_WAIT_1;
    } else if (c->state == TCP_CLOSE_WAIT) {
        send_fin(c);
        c->state = TCP_LAST_ACK;
    } else {
        conn_abort(c);
    }
}

/* --- Q0: the byte-stream view of a connection ---
 *
 * The framing is the only thing that differs from the p9_link_t face above.
 * link_recv_frame() copies out a 9P frame's worth and memmove()s the rest
 * down; tcp_stream_read() is that function with the length-prefix check
 * deleted. link_send_frame() refuses a second frame while one is
 * outstanding, because a 9P reply is all-or-nothing; tcp_stream_write()
 * appends whatever fits, because a stream is not.
 *
 * That appending is well-defined only because the ACK path already compacts
 * the send buffer -- it drops the acknowledged prefix and advances tx_seq --
 * so the free space at c->tx + c->tx_len is genuinely free and the bytes
 * before it are exactly the ones that may still need retransmitting. Nothing
 * new was needed for that; see the "Drop the acknowledged prefix" branch in
 * tcp_input().
 */

static tcp_conn_t *stream_conn(tcp_stream_t *s) {
    if (!s || !s->open || s->index >= TCP_MAX_CONNS) return NULL;
    tcp_conn_t *c = &g_conns[s->index];
    /* Three questions, and all three matter: is the slot live, is it still
     * *this* connection (the epoch), and is it still a stream. The last one
     * costs nothing and makes a handle that somehow outlived its slot unable
     * to reach a 9P connection that took its place. */
    if (!c->in_use || !c->is_stream || c->epoch != s->epoch) return NULL;
    return c;
}

static int tcp_stream_open_locked(tcp_stream_t *s, const uint8_t ip[IPV4_LEN], uint16_t port) {
    if (!s) return -1;
    s->open = false;
    tcp_conn_t *c = conn_dial(ip, port);
    if (!c) return -1;

    /* The face goes on before the SYN, so a reply arriving on netsrv while
     * this task is descheduled finds a connection that is already what it
     * claims to be. Deliberately no conn_init_link(): a stream has no link. */
    c->is_stream = true;
    s->index = (uint32_t)(c - g_conns);
    s->epoch = c->epoch;
    s->open = true;

    conn_start_syn(c);
    return 0;
}

static int tcp_stream_ready_locked(tcp_stream_t *s) {
    tcp_conn_t *c = stream_conn(s);
    if (!c) return -1;
    if (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT) return 1;
    if (c->state == TCP_SYN_SENT) return 0;
    return -1;
}

static int tcp_stream_read_locked(tcp_stream_t *s, uint8_t *buf, uint32_t max) {
    tcp_conn_t *c = stream_conn(s);
    if (!c || !buf) return -1;

    uint32_t avail = c->rx_len - c->rx_head;      /* wrap-safe: a difference */
    if (avail == 0) return 0;
    uint32_t n = (avail < max) ? avail : max;

    uint32_t off = c->rx_head % P9_MAX_MSIZE;
    uint32_t first = P9_MAX_MSIZE - off;
    if (first > n) first = n;
    memcpy(buf, c->rx + off, first);
    if (n > first) memcpy(buf + first, c->rx, n - first);

    /* The copy must be finished before the space is handed back, or the pump
     * can overwrite bytes still being read out. */
    __asm__ __volatile__("fence r, w" ::: "memory");
    c->rx_head += n;

    /* The window just reopened, and saying so promptly is what keeps a peer
     * that filled the buffer from waiting on its own persist timer -- the
     * same reason link_recv_frame() does it. A plain store from the owner's
     * task, safe because tcp_emit() clears the flag *before* it reads the
     * window: whichever way the two interleave, either the segment being built
     * already carries the reopened window or the flag survives for the next
     * pump. (This comment used to say the pump "may clear it in the same
     * breath, at the cost of one pump" -- with the clear after the read, it
     * lost the update outright; see tcp_emit().) */
    __asm__ __volatile__("fence w, w" ::: "memory");   /* rx_head, then the flag */
    c->need_ack = true;
    return (int)n;
}

/* --- Who may touch a connection's send buffer, and when ---
 *
 * A stream is written from whichever task owns it, and the pump runs on
 * `netsrv`. Two tasks, one connection -- and net_task_body()'s own comment
 * says why net/tcp.c holds no locks: everything happens "on this call
 * stack". A writer that appends at c->tx_len while the ACK path is
 * memmove()ing the acknowledged prefix down, or that builds a segment in the
 * one shared net_tx_payload() buffer while tcp_service() is building
 * another, breaks that premise rather than working around it.
 *
 * So the same contract link_send_frame() already keeps, stated as a rule:
 *
 *   * **A caller fills the send buffer only when it is empty**, so the only
 *     0 -> n transition is the writer's and the only n -> less transition is
 *     the pump's. Neither ever sees the other mid-update.
 *   * **A caller never transmits.** tcp_service() does, one scheduling round
 *     later at the latest, on the one call stack allowed to touch the shared
 *     transmit buffer.
 *
 * The cost is that a write takes one buffer-load at a time and the next has
 * to wait for the acknowledgement -- exactly what a 9P reply already does.
 * Measured at 1.2 MB/s over slirp, which is not the limit anything here
 * cares about.
 *
 * This was not a theoretical tidy-up: with the writer transmitting, a 64 KB
 * echo stalled roughly one run in four, at a different point each time, with
 * both sides waiting for the other. */

static uint32_t tcp_stream_writable_locked(tcp_stream_t *s) {
    tcp_conn_t *c = stream_conn(s);
    if (!c) return 0;
    if (c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT) return 0;
    return c->tx_len ? 0 : P9_MAX_MSIZE;
}

static int tcp_stream_write_locked(tcp_stream_t *s, const uint8_t *buf, uint32_t len) {
    tcp_conn_t *c = stream_conn(s);
    if (!c || !buf) return -1;
    /* Writing into a handshake is not an error worth failing a caller for,
     * but there is nowhere to put the bytes yet: report zero taken, which is
     * the same thing a full buffer reports and the same loop handles it. */
    if (c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT) {
        return (c->state == TCP_SYN_SENT) ? 0 : -1;
    }
    if (len == 0) return 0;
    if (c->tx_len != 0) return 0;          /* still draining -- yield and retry */

    uint32_t n = (len < P9_MAX_MSIZE) ? len : P9_MAX_MSIZE;
    c->tx_seq = c->snd_nxt;
    memcpy(c->tx, buf, n);
    /* The bytes and the sequence number must be visible before the length
     * that publishes them, or the pump on another hart can transmit a buffer
     * it can see the size of and not yet the contents of. */
    __asm__ __volatile__("fence w, w" ::: "memory");
    c->tx_len = n;
    return (int)n;
}

static bool tcp_stream_peer_closed_locked(tcp_stream_t *s) {
    tcp_conn_t *c = stream_conn(s);
    if (!c) return true;
    return c->state == TCP_CLOSE_WAIT || c->state == TCP_LAST_ACK ||
           c->state == TCP_CLOSING || c->state == TCP_TIME_WAIT;
}

static void tcp_stream_close_locked(tcp_stream_t *s) {
    tcp_conn_t *c = stream_conn(s);
    if (c) {
        if (c->tx_len != 0 &&
            (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT)) {
            /* Bytes still buffered: let the pump send the FIN after them.
             * Sending it here would number it as if it were the data. */
            c->close_pending = true;
        } else if (c->state == TCP_ESTABLISHED) {
            send_fin(c);
            c->state = TCP_FIN_WAIT_1;
        } else if (c->state == TCP_CLOSE_WAIT) {
            send_fin(c);
            c->state = TCP_LAST_ACK;
        } else {
            conn_abort(c);
        }
    }
    /* Released either way: a handle whose connection is already gone is
     * exactly the case a caller cannot distinguish, and leaving it "open"
     * would make close() something that has to be called twice. */
    if (s) s->open = false;
}

void tcp_input(const uint8_t src[IPV4_LEN], const uint8_t *ip_hdr,
               const uint8_t *seg, uint32_t len) {
    net_state_t *st = net_mutable_state();
    (void)ip_hdr;
    if (len < TCP_HDR_MIN) { st->drop_short++; return; }

    uint32_t hdr_len = (uint32_t)(seg[12] >> 4) * 4u;
    if (hdr_len < TCP_HDR_MIN || hdr_len > len) { st->drop_short++; return; }

    if (tcp_checksum(src, st->ip, seg, len) != 0) { st->drop_checksum++; return; }

    uint16_t sport = rd16(seg + 0);
    uint16_t dport = rd16(seg + 2);
    uint32_t seq = rd32(seg + 4);
    uint32_t ack = rd32(seg + 8);
    uint8_t flags = seg[13];
    uint32_t wnd = rd16(seg + 14);
    const uint8_t *data = seg + hdr_len;
    uint32_t data_len = len - hdr_len;

    tcp_conn_t *c = find_conn(src, sport, dport);
    if (c) {
        c->last_rx_ms = time_get_ms();
        c->ka_probes = 0;
    }
    if (!c) {
        bool port_match = false, stream_match = false;
        for (uint32_t i = 0; i < g_num_listeners; i++) {
            if (g_listen_ports[i] == dport) { port_match = true; break; }
        }
        for (uint32_t i = 0; i < g_num_stream_listeners; i++) {
            if (g_stream_ports[i] == dport) { port_match = stream_match = true; break; }
        }
        if ((flags & TCP_SYN) && !(flags & TCP_ACK) && port_match) {
            accept_syn(src, seg, sport, dport, hdr_len, stream_match);
        } else {
            tcp_reset_stray(src, seg, len, data_len);
        }
        return;
    }

    if (flags & TCP_RST) {
        /* An in-window reset kills the connection. Out of window it is
         * ignored -- accepting one on faith is the blind-reset attack, and
         * the check costs a comparison. */
        if (seq == c->rcv_nxt || (seq_leq(c->rcv_nxt, seq) &&
                                  seq_lt(seq, c->rcv_nxt + rcv_window(c)))) {
            conn_release(c);
        }
        return;
    }

    if (c->state == TCP_SYN_SENT) {
        /* The only segment that means anything here is the SYN-ACK for the
         * SYN we sent. Anything else is either a stale duplicate or an
         * attempt to hijack, and both deserve the same silence. */
        if (!(flags & TCP_SYN)) return;
        if (!(flags & TCP_ACK)) {
            /* Simultaneous open: both sides dialled. Legal, and not
             * implemented -- a client and a server cannot both be dialling
             * in this system, since only tcp_connect() sends a bare SYN and
             * only a listener answers one. Counted, not guessed at. */
            st->drop_proto++;
            return;
        }
        if (ack != c->snd_nxt) {
            /* Acknowledging a SYN we did not send. */
            conn_abort(c);
            return;
        }
        c->snd_una = ack;
        c->rcv_nxt = seq + 1;
        c->snd_wnd = wnd;
        uint32_t mss = parse_mss(seg, hdr_len);
        c->peer_mss = mss ? mss : TCP_DEFAULT_MSS;
        if (c->peer_mss > TCP_OUR_MSS) c->peer_mss = TCP_OUR_MSS;
        c->state = TCP_ESTABLISHED;
        c->rto_at_ms = 0;
        c->retries = 0;
        tcp_emit(c, TCP_ACK, c->snd_nxt, NULL, 0, false);
        return;
    }

    if (flags & TCP_ACK) {
        if (seq_gt(ack, c->snd_nxt)) {
            /* Acknowledging something we never sent. */
            tcp_emit(c, TCP_ACK, c->snd_nxt, NULL, 0, false);
            return;
        }
        if (seq_gt(ack, c->snd_una)) {
            c->snd_una = ack;
            c->retries = 0;
            /* Drop the acknowledged prefix of the send buffer. */
            uint32_t acked = (c->tx_len && seq_gt(ack, c->tx_seq))
                             ? (ack - c->tx_seq) : 0;
            if (acked >= c->tx_len) {
                c->tx_len = 0;
            } else if (acked) {
                memmove(c->tx, c->tx + acked, c->tx_len - acked);
                c->tx_len -= acked;
                c->tx_seq += acked;
            }
            c->rto_at_ms = (c->snd_una == c->snd_nxt) ? 0
                                                      : time_get_ms() + TCP_RTO_INITIAL_MS;
            if (c->rto_at_ms) c->rto_ms = TCP_RTO_INITIAL_MS;
        }
    }
    c->snd_wnd = wnd;

    switch (c->state) {
        case TCP_SYN_RECEIVED:
            if (!(flags & TCP_ACK)) return;
            if (seq_lt(c->snd_una, c->snd_nxt)) return;   /* our SYN is still unacked */
            c->state = TCP_ESTABLISHED;
            g_accepted_total++;
            /* Deliberately NOT p9_link_register_background()'d, and this is a
             * correction, not the original design: tcp_service() below already
             * services every ESTABLISHED, non-client connection directly and
             * exclusively (the `c->tx_len == 0` gate two switch-cases down).
             * Also registering here put p9srv's p9_link_background_poll()
             * sweep onto the *same* link -- two tasks independently deciding
             * "the send buffer is empty, my turn" with nothing atomic across
             * the gap between that check and the pump that acts on it.
             * p9_link_pump()'s own g_pump_lock serialises the pump itself,
             * but not netsrv's external tx_len==0 check against it: netsrv
             * could check tx_len, block on the lock while p9srv's pump runs
             * a full request-reply cycle (setting tx_len again), then acquire
             * the lock, dequeue the *next* already-buffered request, and lose
             * the send_frame() race -- a reply silently and permanently lost,
             * since p9_route_frame() never retries. Reproduced on hardware
             * with a burst of pipelined requests (net/tcp.c's own docs still
             * describe the two-task arrangement as intentional for *client*
             * links -- the comment removed here made the same claim for
             * server ones, which turned out not to hold once both paths were
             * traced under real timing rather than assumed non-overlapping).
             * See R4 notes. */
            break;
        case TCP_FIN_WAIT_1:
            if (c->fin_sent && c->snd_una == c->snd_nxt) c->state = TCP_FIN_WAIT_2;
            break;
        case TCP_LAST_ACK:
            if (c->snd_una == c->snd_nxt) { conn_release(c); return; }
            break;
        case TCP_CLOSING:
            if (c->snd_una == c->snd_nxt) {
                c->state = TCP_TIME_WAIT;
                c->time_wait_at_ms = time_get_ms() + TCP_TIME_WAIT_MS;
            }
            break;
        default:
            break;
    }

    /* An empty segment for a byte already received: a keepalive probe (ours
     * is exactly that, TCP_KA_*). RFC 793 answers an unacceptable segment
     * with an ACK; without one, an idle LugalOS client of another node's 9P
     * server would be reset after the probes went unanswered. A pure ACK in
     * order (seq == rcv_nxt) is not this and gets no reply. */
    if (!data_len && !(flags & (TCP_SYN | TCP_FIN)) && seq_lt(seq, c->rcv_nxt) &&
        (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT ||
         c->state == TCP_FIN_WAIT_1 || c->state == TCP_FIN_WAIT_2)) {
        tcp_emit(c, TCP_ACK, c->snd_nxt, NULL, 0, false);
        return;
    }

    /* Data. In order only: anything else is dropped, and answered with a
     * duplicate ACK so the peer retransmits now rather than after its RTO.
     * §2 records why there is no reassembly queue. */
    if (data_len) {
        if (seq != c->rcv_nxt) {
            st->drop_proto++;                  /* counted; see /proc/net */
            tcp_emit(c, TCP_ACK, c->snd_nxt, NULL, 0, false);
            return;
        }
        uint32_t space = rcv_window(c);
        if (data_len > space) {
            /* More than we advertised. Take what fits and acknowledge only
             * that -- truncating silently would desynchronise the stream. */
            data_len = space;
        }
        if (data_len) {
            if (c->is_stream) {
                /* Into the ring, in up to two pieces. The counter is
                 * published only after the bytes are in place, or an owner on
                 * another core can see the length of data it cannot yet
                 * see. */
                uint32_t off = c->rx_len % P9_MAX_MSIZE;
                uint32_t first = P9_MAX_MSIZE - off;
                if (first > data_len) first = data_len;
                memcpy(c->rx + off, data, first);
                if (data_len > first) memcpy(c->rx, data + first, data_len - first);
                __asm__ __volatile__("fence w, w" ::: "memory");
                c->rx_len += data_len;
            } else {
                memcpy(c->rx + c->rx_len, data, data_len);
                c->rx_len += data_len;
            }
            c->rcv_nxt += data_len;
        }
        c->need_ack = true;
    }

    if ((flags & TCP_FIN) && seq + data_len == c->rcv_nxt) {
        c->rcv_nxt++;                          /* the FIN occupies one */
        c->need_ack = true;
        switch (c->state) {
            case TCP_ESTABLISHED:
                c->state = TCP_CLOSE_WAIT;
                break;
            case TCP_FIN_WAIT_1:
                c->state = TCP_CLOSING;
                break;
            case TCP_FIN_WAIT_2:
                c->state = TCP_TIME_WAIT;
                c->time_wait_at_ms = time_get_ms() + TCP_TIME_WAIT_MS;
                break;
            default:
                break;
        }
    }

    tcp_transmit(c);
}

/* --- The pump's one call --- */

void tcp_service(void) {
    uint64_t now = time_get_ms();

    for (uint32_t i = 0; i < TCP_MAX_CONNS; i++) {
        tcp_conn_t *c = &g_conns[i];
        if (!c->in_use) continue;

        if (c->state == TCP_TIME_WAIT) {
            if ((int64_t)(now - c->time_wait_at_ms) >= 0) conn_release(c);
            continue;
        }

        if (c->state == TCP_ESTABLISHED && !c->is_client && !c->is_stream &&
            c->rto_at_ms == 0 && c->last_rx_ms &&
            (int64_t)(now - (c->last_rx_ms + TCP_KA_IDLE_MS +
                             (uint64_t)c->ka_probes * TCP_KA_INTERVAL_MS)) >= 0) {
            if (c->ka_probes >= TCP_KA_PROBES) {
                printk("[TCP] %u.%u.%u.%u:%u stopped answering: connection reset\n",
                       c->peer_ip[0], c->peer_ip[1], c->peer_ip[2], c->peer_ip[3], c->peer_port);
                conn_abort(c);
                continue;
            }
            (void)tcp_emit(c, TCP_ACK, c->snd_nxt - 1u, NULL, 0, false);
            c->ka_probes++;
        }

        if (c->rto_at_ms && (int64_t)(now - c->rto_at_ms) >= 0) {
            if (c->retries >= TCP_MAX_RETRIES) {
                /* Six attempts over roughly ten seconds. A peer that has said
                 * nothing in that time is gone, and holding one of two slots
                 * for it costs the next client its connection. */
                conn_abort(c);
                continue;
            }
            tcp_retransmit(c);
        }

        /* Service 9P or Spartan server only when the send buffer is empty, which is what lets
         * link_send_frame() be non-blocking: the reply always has somewhere
         * to go. */
        if (c->state == TCP_ESTABLISHED && c->tx_len == 0 &&
            !c->is_client && !c->is_stream) {
            if (c->local_port == 564) {
                /* The request is served with the stack's lock released: it can
                 * reach a remote mount, whose client lock a task sending over
                 * TCP holds before it takes this one. A server connection is
                 * this task's alone, so nothing changes it meanwhile; the
                 * link's own calls take the lock again. */
                net_unlock();
                p9_link_service(&c->link);
                net_lock();
                /* A frame that failed its tag ends the connection: nothing it carried can be trusted. */
                if (c->in_use && c->link.prot && c->link.prot->state == P9_PROT_DEAD) {
                    conn_abort(c);
                    continue;
                }
            } else if (spartan_server_running(NULL) && c->local_port == spartan_server_port()) {
                uint32_t consumed = 0;
                uint32_t out_len = 0;
                bool close_after = false;
                if (c->rx_len > 0) {
                    net_unlock();                 /* as the 9P service above */
                    int rc = spartan_process_request(c->rx, c->rx_len, &consumed,
                                                    c->tx, P9_MAX_MSIZE, &out_len, &close_after);
                    net_lock();
                    if (rc == 0) {
                        if (consumed > 0 && consumed <= c->rx_len) {
                            memmove(c->rx, c->rx + consumed, c->rx_len - consumed);
                            c->rx_len -= consumed;
                            c->need_ack = true;
                        }
                        if (out_len > 0) {
                            c->tx_seq = c->snd_nxt;
                            c->tx_len = out_len;
                            tcp_transmit(c);
                        }
                        if (close_after) {
                            c->close_pending = true;
                        }
                    }
                }
            }
        }

        /* A stream whose owner closed while bytes were still buffered: the
         * data has now gone out, so the FIN can follow it with the sequence
         * number that is genuinely next. */
        if (c->close_pending && c->tx_len == 0 && !c->fin_sent) {
            c->close_pending = false;
            if (c->state == TCP_ESTABLISHED) {
                send_fin(c);
                c->state = TCP_FIN_WAIT_1;
            } else if (c->state == TCP_CLOSE_WAIT) {
                send_fin(c);
                c->state = TCP_LAST_ACK;
            }
        }

        /* A peer that has closed and whose reply has drained gets our FIN.
         * Not for a stream: half-close is legitimate there, and the owner
         * decides when the conversation is over. */
        if (c->state == TCP_CLOSE_WAIT && c->tx_len == 0 && !c->fin_sent &&
            !c->is_client && !c->is_stream) {
            send_fin(c);
            c->state = TCP_LAST_ACK;
        }

        tcp_transmit(c);
    }
}

/* --- Setup and reporting --- */

/* One palloc run for every connection's pair of buffers, taken the first
 * time anything wants a connection at all -- R2's rule, unchanged: a board
 * that neither listens nor dials pays nothing. */
static int ensure_bufs(void) {
    if (g_bufs) return 0;
    uint32_t bytes = TCP_MAX_CONNS * P9_MAX_MSIZE * 2u;
    uint32_t pages = (bytes + 4095u) / 4096u;
    g_bufs = (uint8_t *)palloc_pages(pages);
    if (!g_bufs) {
        printk("[TCP] No memory for connection buffers (%u pages).\n", pages);
        return -1;
    }
    return 0;
}

static int tcp_listen_locked(uint16_t port) {
    if (port == 0) return -1;
    if (ensure_bufs() != 0) return -1;
    for (uint32_t i = 0; i < g_num_listeners; i++) {
        if (g_listen_ports[i] == port) return 0;
    }
    if (g_num_listeners >= TCP_MAX_LISTENERS) return -1;
    g_listen_ports[g_num_listeners++] = port;
    return 0;
}

static int tcp_stream_listen_locked(uint16_t port) {
    if (port == 0) return -1;
    if (ensure_bufs() != 0) return -1;
    for (uint32_t i = 0; i < g_num_stream_listeners; i++) {
        if (g_stream_ports[i] == port) return 0;
    }
    if (g_num_stream_listeners >= TCP_MAX_LISTENERS) return -1;
    g_stream_ports[g_num_stream_listeners++] = port;
    return 0;
}

static void tcp_stream_unlisten_locked(uint16_t port) {
    for (uint32_t i = 0; i < g_num_stream_listeners; i++) {
        if (g_stream_ports[i] != port) continue;
        for (uint32_t j = i; j + 1 < g_num_stream_listeners; j++) g_stream_ports[j] = g_stream_ports[j + 1];
        g_num_stream_listeners--;
        break;
    }
}

/* The oldest connection on `port` whose handshake is done and that nobody has taken. A peer that
 * already closed is still handed out: its buffered bytes are the request. */
static int tcp_stream_accept_locked(uint16_t port, tcp_stream_t *s, uint8_t peer_ip[IPV4_LEN]) {
    if (!s) return -1;
    s->open = false;
    for (uint32_t i = 0; i < TCP_MAX_CONNS; i++) {
        tcp_conn_t *c = &g_conns[i];
        if (!c->in_use || !c->is_stream || !c->accept_pending || c->local_port != port) continue;
        if (c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT) continue;
        c->accept_pending = false;
        s->index = i;
        s->epoch = c->epoch;
        s->open = true;
        if (peer_ip) memcpy(peer_ip, c->peer_ip, IPV4_LEN);
        return 1;
    }
    return 0;
}

static void tcp_unlisten_locked(void) {
    g_num_listeners = 0;
}

static void tcp_unlisten_port_locked(uint16_t port) {
    for (uint32_t i = 0; i < g_num_listeners; i++) {
        if (g_listen_ports[i] == port) {
            for (uint32_t j = i; j + 1 < g_num_listeners; j++) {
                g_listen_ports[j] = g_listen_ports[j + 1];
            }
            g_num_listeners--;
            break;
        }
    }
}

bool tcp_listening(uint16_t *port_out) {
    if (port_out && g_num_listeners > 0) *port_out = g_listen_ports[0];
    return g_num_listeners > 0;
}

uint32_t tcp_conn_count(void) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < TCP_MAX_CONNS; i++) if (g_conns[i].in_use) n++;
    return n;
}

uint32_t tcp_accepted_total(void) { return g_accepted_total; }
uint32_t tcp_max_conns(void) { return TCP_MAX_CONNS; }
uint32_t tcp_reset_total(void) { return g_reset_total; }

void tcp_conn_str(uint32_t index, char *out, uint32_t max) {
    if (!out || max == 0) return;
    out[0] = '\0';
    if (index >= TCP_MAX_CONNS || !g_conns[index].in_use) return;
    const tcp_conn_t *c = &g_conns[index];
    ksnprintf(out, max, "%u.%u.%u.%u:%u -> :%u %s%s rx %lu tx %lu\n",
              c->peer_ip[0], c->peer_ip[1], c->peer_ip[2], c->peer_ip[3],
              c->peer_port, c->local_port, state_name(c->state),
              c->is_stream ? " stream" : "",
              (unsigned long)(c->is_stream ? c->rx_len - c->rx_head : c->rx_len),
              (unsigned long)c->tx_len);
}

/* The entry points other tasks call, each under the stack's lock (net_lock(),
 * net/stack.c): they build frames in the one transmit buffer (a SYN, a FIN,
 * a reset) and change the connection and listener tables, which the stack
 * task works on under the same lock. */
static int link_poll(p9_link_t *link) {
    net_lock();
    int r = link_poll_locked(link);
    net_unlock();
    return r;
}

static int link_recv_frame(p9_link_t *link, uint8_t *buf, uint32_t max_len) {
    net_lock();
    int r = link_recv_frame_locked(link, buf, max_len);
    net_unlock();
    return r;
}

static int link_send_frame(p9_link_t *link, const uint8_t *buf, uint32_t len) {
    net_lock();
    int r = link_send_frame_locked(link, buf, len);
    net_unlock();
    return r;
}

p9_link_t *tcp_connect(const uint8_t ip[IPV4_LEN], uint16_t port) {
    net_lock();
    p9_link_t * r = tcp_connect_locked(ip, port);
    net_unlock();
    return r;
}

int tcp_link_ready(p9_link_t *link) {
    net_lock();
    int r = tcp_link_ready_locked(link);
    net_unlock();
    return r;
}

void tcp_close(p9_link_t *link) {
    net_lock();
    tcp_close_locked(link);
    net_unlock();
}

int tcp_stream_open(tcp_stream_t *s, const uint8_t ip[IPV4_LEN], uint16_t port) {
    net_lock();
    int r = tcp_stream_open_locked(s, ip, port);
    net_unlock();
    return r;
}

int tcp_stream_ready(tcp_stream_t *s) {
    net_lock();
    int r = tcp_stream_ready_locked(s);
    net_unlock();
    return r;
}

int tcp_stream_read(tcp_stream_t *s, uint8_t *buf, uint32_t max) {
    net_lock();
    int r = tcp_stream_read_locked(s, buf, max);
    net_unlock();
    return r;
}

uint32_t tcp_stream_writable(tcp_stream_t *s) {
    net_lock();
    uint32_t r = tcp_stream_writable_locked(s);
    net_unlock();
    return r;
}

int tcp_stream_write(tcp_stream_t *s, const uint8_t *buf, uint32_t len) {
    net_lock();
    int r = tcp_stream_write_locked(s, buf, len);
    net_unlock();
    return r;
}

bool tcp_stream_peer_closed(tcp_stream_t *s) {
    net_lock();
    bool r = tcp_stream_peer_closed_locked(s);
    net_unlock();
    return r;
}

void tcp_stream_close(tcp_stream_t *s) {
    net_lock();
    tcp_stream_close_locked(s);
    net_unlock();
}

int tcp_stream_listen(uint16_t port) {
    net_lock();
    int r = tcp_stream_listen_locked(port);
    net_unlock();
    return r;
}

void tcp_stream_unlisten(uint16_t port) {
    net_lock();
    tcp_stream_unlisten_locked(port);
    net_unlock();
}

int tcp_stream_accept(uint16_t port, tcp_stream_t *s, uint8_t peer_ip[IPV4_LEN]) {
    net_lock();
    int r = tcp_stream_accept_locked(port, s, peer_ip);
    net_unlock();
    return r;
}

int tcp_listen(uint16_t port) {
    net_lock();
    int r = tcp_listen_locked(port);
    net_unlock();
    return r;
}

void tcp_unlisten(void) {
    net_lock();
    tcp_unlisten_locked();
    net_unlock();
}

void tcp_unlisten_port(uint16_t port) {
    net_lock();
    tcp_unlisten_port_locked(port);
    net_unlock();
}
