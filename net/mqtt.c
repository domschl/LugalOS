#include "net/mqtt.h"
#include "net/tcp.h"
#include "net/ip.h"
#include "kernel/identity.h"
#include "kernel/printk.h"
#include "kernel/console.h"
#include "kernel/sched.h"
#include "kernel/time.h"
#include "kernel/lock.h"
#include "kernel/palloc.h"
#include "kernel/crypto.h"
#if defined(CONFIG_TLS_CLIENT)
#include "net/tls.h"
#endif
#include <string.h>

/* See net/include/net/mqtt.h for what this speaks and what it deliberately
 * does not. This file is the wire: byte counting, one varint, and a small
 * state machine that is mostly "is the connection still there".
 *
 * Everything here runs over Q0's byte stream, which means two rules that are
 * not obvious from the protocol:
 *
 *   * **A write may be partially accepted, or refused outright**, because the
 *     stream takes one buffer-load at a time and `netsrv` is what drains it.
 *     So every send goes through write_all(), which loops and yields. A send
 *     that spins without yielding waits forever for a drain only it is
 *     preventing.
 *   * **Reads arrive in arbitrary pieces.** A fixed header can be split
 *     across two segments, and a broker is entitled to do that. The parser is
 *     therefore incremental and never assumes a packet arrives whole.
 */

/* --- Packet types ---*/
#define MQTT_CONNECT      0x10
#define MQTT_CONNACK      0x20
#define MQTT_PUBLISH      0x30
#define MQTT_PUBACK       0x40
#define MQTT_SUBSCRIBE    0x80
#define MQTT_SUBACK       0x90
#define MQTT_UNSUBSCRIBE  0xA0
#define MQTT_UNSUBACK     0xB0
#define MQTT_PINGREQ      0xC0
#define MQTT_PINGRESP     0xD0
#define MQTT_DISCONNECT   0xE0

#define MQTT_PROTOCOL_LEVEL 4      /* 3.1.1 */

/* CONNECT flag bits. */
#define CF_CLEAN_SESSION  0x02
#define CF_WILL           0x04
#define CF_WILL_RETAIN    0x20
#define CF_PASSWORD       0x40
#define CF_USERNAME       0x80

#define VARINT_MAX 268435455u

/* --- The varint ---
 *
 * Seven bits per byte, high bit as continuation. The only arithmetic in the
 * protocol and the only place a wrong implementation desynchronises a stream
 * silently instead of failing, so it is pure and tested at every boundary. */

uint32_t mqtt_varint_encode(uint32_t value, uint8_t *out) {
    if (!out || value > VARINT_MAX) return 0;
    uint32_t n = 0;
    do {
        uint8_t byte = (uint8_t)(value % 128u);
        value /= 128u;
        if (value) byte |= 0x80u;
        out[n++] = byte;
    } while (value);
    return n;
}

int mqtt_varint_decode(const uint8_t *buf, uint32_t len, uint32_t *value) {
    if (!buf || !value) return -1;
    uint32_t v = 0, mult = 1;
    for (uint32_t i = 0; i < 4u; i++) {
        if (i >= len) return 0;                    /* incomplete; ask again */
        uint8_t byte = buf[i];
        v += (uint32_t)(byte & 0x7fu) * mult;
        if (!(byte & 0x80u)) { *value = v; return (int)(i + 1u); }
        mult *= 128u;
    }
    return -1;                                     /* a fifth continuation byte */
}

/* --- Client state --- */

static struct {
    mqtt_state_t   state;
    tcp_stream_t   stream;
    mqtt_config_t  cfg;
    char           client_id[64];
    char           broker_str[16];
    uint16_t       keepalive_s;

    uint8_t       *rx;             /* MQTT_RX_MAX, from ensure_bufs() */
    uint8_t       *tx;             /* MQTT_TX_MAX, immediately after it */
    uint32_t       rx_len;
    uint32_t       skip;           /* bytes of an oversize packet still to discard */

    uint64_t       last_tx_ms;
    uint64_t       ping_sent_ms;   /* 0 = no ping outstanding */
    bool           connack_seen;
    uint8_t        connack_rc;
    uint8_t        ack_wait_type;  /* MQTT_SUBACK or MQTT_UNSUBACK */
    bool           has_user;
    bool           has_pass;

    mqtt_counters_t ctr;
    bool           connected_once;

    /* Q3 */
    mqtt_message_fn handler;
    void           *handler_ctx;
    uint16_t        next_packet_id;
    uint16_t        ack_wait_id;    /* the SUBACK/UNSUBACK we are waiting for, 0 = none */
    bool            ack_seen;
    uint8_t         ack_granted;    /* SUBACK's returned QoS, 0x80 = refused */

#if defined(CONFIG_TLS_CLIENT)
    /* TLS to the broker (66.3b): the session, the CA's key and the records, in TLS_CLIENT_PAGES taken
     * at connect and returned when the connection goes. An idle node holds none, and nothing of it is
     * static. */
    bool            tls_on;
    struct tls_conn *tls_mem;
#endif
} g;   /* guarded by: g_client_lock (below) */

/* One task inside the client at a time.
 *
 * Not a theoretical concern once Q5 exists: `mqttd` pumps mqtt_service() in
 * its own loop while the console can call `mqtt pub` or `mqtt sub` in the
 * same breath, and both paths touch the one reassembly buffer, the one send
 * buffer and the one packet-id counter. A ylock_t rather than a spinlock
 * because these sections are held across waits by design -- mqtt_connect()
 * holds it while waiting for the CONNACK -- and it is re-entrant for the
 * owning task, which is what lets mqtt_connect() call mqtt_service() from
 * inside its own critical section. */
static ylock_t g_client_lock;

/* --- Who services a connection ---
 *
 * Q1 left this to whoever happened to call mqtt_service(), which in practice
 * meant "the shell, while a command is running". A session opened at the
 * prompt was therefore dropped at the keepalive, and a subscription delivered
 * nothing between commands -- seen on hardware as `state CONNECTED, pings 0`
 * over a TCP connection that had gone to CLOSE_WAIT.
 *
 * A connection is now serviced for as long as it exists, by one small task
 * started with it and exiting with it. That is the property worth having:
 * it does not matter whether `mqttd`, the shell, or a Lisp script opened the
 * connection -- the keepalive is answered and inbound messages arrive either
 * way. Safe alongside mqttd's own service call because both go through
 * g_client_lock, which is re-entrant for the owning task and yields rather
 * than spinning. */
static int g_pump_pid = -1;   /* guarded by: g_client_lock */

static void mqtt_pump_body(void *arg) {
    (void)arg;
    for (;;) {
        ylock_acquire(&g_client_lock);
        if (g.state == MQTT_CLOSED) {
            g_pump_pid = -1;
            ylock_release(&g_client_lock);
            return;
        }
        ylock_release(&g_client_lock);
        mqtt_service();
        task_sleep_ms(200);
    }
}

/* One page, taken the first time anything actually dials a broker and never
 * freed -- net/tcp.c's ensure_bufs() rule, unchanged and for the same reason:
 * a board that never connects to a broker pays nothing, and the chess and
 * clock personas never do. Keeping these as statics cost every persona 1 KB
 * of the RP2350's 512 KB whether or not it had a broker, which `sizecheck`
 * duly refused. */
static int ensure_bufs(void) {
    if (g.rx) return 0;
    uint8_t *page = (uint8_t *)palloc_pages(1);
    if (!page) {
        printk("[MQTT] No memory for the packet buffers.\n");
        return -1;
    }
    g.rx = page;
    g.tx = page + MQTT_RX_MAX;
    return 0;
}

mqtt_state_t mqtt_state(void) { return g.state; }
const mqtt_counters_t *mqtt_counters(void) { return &g.ctr; }
uint8_t mqtt_last_connack(void) { return g.connack_rc; }

const char *mqtt_state_str(void) {
    switch (g.state) {
        case MQTT_CLOSED:     return "CLOSED";
        case MQTT_CONNECTING: return "CONNECTING";
        case MQTT_CONNECTED:  return "CONNECTED";
    }
    return "?";
}

const char *mqtt_err_str(int rc) {
    switch (rc) {
        case 0:                   return "ok";
        case MQTT_ERR_NO_NET:     return "no network address configured";
        case MQTT_ERR_TCP:        return "the broker refused the connection, or is unreachable";
        case MQTT_ERR_TIMEOUT:    return "the broker did not answer in time";
        case MQTT_ERR_REFUSED:    return "the broker rejected the CONNECT";
        case MQTT_ERR_PROTO:      return "the broker sent something that is not MQTT 3.1.1";
        case MQTT_ERR_INTERRUPTED:return "interrupted";
        case MQTT_ERR_TOOBIG:     return "the topic and payload do not fit in one packet";
        case MQTT_ERR_STATE:      return "not connected";
        case MQTT_ERR_BADARG:     return "bad argument";
        case MQTT_ERR_TLS:        return "TLS failed: no CA installed (/dev/tlsca), no memory, or the broker's certificate was refused";
    }
    return "unknown error";
}

/* The five CONNACK return codes, in words. A broker that says no is the most
 * common thing to debug here, and "rc=4" is not a diagnosis. */
static const char *connack_str(uint8_t rc) {
    switch (rc) {
        case 0: return "accepted";
        case 1: return "unacceptable protocol version";
        case 2: return "client id rejected";
        case 3: return "server unavailable";
        case 4: return "bad username or password";
        case 5: return "not authorized";
    }
    return "unknown return code";
}

/* --- The transport: the TCP stream, or TLS over it --- */

#if defined(CONFIG_TLS_CLIENT)
typedef struct tls_conn {
    tls_t   tls;
    uint8_t ca[NODE_TLS_CA_LEN];
    uint8_t rx[TLS_CLIENT_RX_MAX];
    uint8_t tx[TLS_TX_CAP];
} tls_conn_t;
#define TLS_CLIENT_PAGES ((uint32_t)((sizeof(tls_conn_t) + 4095u) / 4096u))
#define MQTT_TLS_HANDSHAKE_MS 20000u

static int tls_tcp_recv(void *io, uint8_t *buf, uint32_t len) {
    tcp_stream_t *st = (tcp_stream_t *)io;
    int n = tcp_stream_read(st, buf, len);
    return n == 0 && tcp_stream_peer_closed(st) ? -1 : n;
}
static int tls_tcp_send(void *io, const uint8_t *buf, uint32_t len) {
    return tcp_stream_write((tcp_stream_t *)io, buf, len);
}
#endif

static int tr_write(const uint8_t *buf, uint32_t len) {
#if defined(CONFIG_TLS_CLIENT)
    if (g.tls_on) { int n = tls_write(&g.tls_mem->tls, buf, len); return n < 0 ? -1 : n; }
#endif
    return tcp_stream_write(&g.stream, buf, len);
}

static int tr_read(uint8_t *buf, uint32_t cap) {
#if defined(CONFIG_TLS_CLIENT)
    if (g.tls_on) { int n = tls_read(&g.tls_mem->tls, buf, cap); return n < 0 ? -1 : n; }
#endif
    return tcp_stream_read(&g.stream, buf, cap);
}

static void tr_close(void) {
#if defined(CONFIG_TLS_CLIENT)
    if (g.tls_on) { tls_close(&g.tls_mem->tls); tls_wipe(&g.tls_mem->tls); g.tls_on = false; }
    if (g.tls_mem) {
        crypto_wipe_bytes(g.tls_mem, TLS_CLIENT_PAGES * 4096u);
        palloc_free(g.tls_mem, TLS_CLIENT_PAGES);
        g.tls_mem = NULL;
    }
#endif
    tcp_stream_close(&g.stream);
}

#if defined(CONFIG_TLS_CLIENT)
/* The handshake, on a TCP stream that is up. The broker's certificate must come from the owner's CA and
 * carry its address (net/tls.h). */
static int tls_up(uint64_t deadline) {
    g.tls_mem = (tls_conn_t *)palloc_pages_bulk(TLS_CLIENT_PAGES);
    if (!g.tls_mem) return MQTT_ERR_TLS;
    tls_conn_t *c = g.tls_mem;
    if (!node_tls_ca(c->ca)) {
        printk("[MQTT] TLS: no CA installed to check the broker against (/dev/tlsca)\n");
        return MQTT_ERR_TLS;
    }
    if (!tls_client_init(&c->tls, g.broker_str, c->ca, tls_tcp_recv, tls_tcp_send, &g.stream,
                         c->rx, sizeof c->rx, c->tx)) return MQTT_ERR_TLS;
    g.tls_on = true;
    while (!tls_established(&c->tls)) {
        uint8_t none[1];
        if (tls_read(&c->tls, none, 0) < 0) {
            printk("[MQTT] TLS handshake with %s failed (alert %u)\n", g.broker_str, c->tls.alert);
            return MQTT_ERR_TLS;
        }
        if (console_interrupt_requested()) return MQTT_ERR_INTERRUPTED;
        if (time_get_ms() >= deadline) return MQTT_ERR_TIMEOUT;
        sched_yield();
    }
    return 0;
}
#endif

/* --- Sending ---
 *
 * write_all() is where the stream's partial-write contract is absorbed, so
 * nothing above it has to think about it. Yields between attempts, checks for
 * Ctrl-C, and gives up on a deadline rather than spinning forever against a
 * peer that has stopped reading. */
static int write_all(const uint8_t *buf, uint32_t len, uint32_t timeout_ms) {
    uint32_t sent = 0;
    uint64_t deadline = time_get_ms() + timeout_ms;
    while (sent < len) {
        int n = tr_write(buf + sent, len - sent);
        if (n < 0) return MQTT_ERR_TCP;
        if (n > 0) {
            sent += (uint32_t)n;
            continue;
        }
        if (console_interrupt_requested()) return MQTT_ERR_INTERRUPTED;
        if (time_get_ms() >= deadline) return MQTT_ERR_TIMEOUT;
        sched_yield();
    }
    g.last_tx_ms = time_get_ms();
    return 0;
}

/* A length-prefixed UTF-8 field, which is how MQTT spells every string. */
static uint32_t put_str(uint8_t *out, uint32_t off, const char *s) {
    uint32_t n = s ? (uint32_t)strlen(s) : 0;
    out[off++] = (uint8_t)(n >> 8);
    out[off++] = (uint8_t)n;
    if (n) memcpy(out + off, s, n);
    return off + n;
}

static uint32_t str_field_len(const char *s) {
    return 2u + (s ? (uint32_t)strlen(s) : 0u);
}

static bool have(const char *s) { return s && s[0]; }

/* Builds a packet's fixed header ahead of a body already at
 * g.tx[5..], and returns the offset the complete packet starts at.
 *
 * Building the body first and the header second is what avoids a second
 * buffer: the header's own length depends on the body's length through the
 * varint, so five bytes are reserved and the header is written to end exactly
 * where the body begins. */
static uint32_t frame_packet(uint8_t type_and_flags, uint32_t body_len, uint32_t *out_len) {
    uint8_t vi[4];
    uint32_t vn = mqtt_varint_encode(body_len, vi);
    uint32_t start = 5u - (1u + vn);
    g.tx[start] = type_and_flags;
    memcpy(g.tx + start + 1u, vi, vn);
    *out_len = 1u + vn + body_len;
    return start;
}

/* --- Receiving --- */

static int handle_publish(const uint8_t *pkt, uint32_t len, uint8_t flags);

/* One complete packet, header included. */
static int dispatch(const uint8_t *pkt, uint32_t hdr_len, uint32_t body_len) {
    uint8_t type = pkt[0] & 0xf0u;
    const uint8_t *body = pkt + hdr_len;

    switch (type) {
        case MQTT_CONNACK:
            if (g.state != MQTT_CONNECTING || pkt[0] != 0x20u || body_len != 2u) {
                return MQTT_ERR_PROTO;
            }
            g.connack_rc = body[1];
            g.connack_seen = true;
            return 0;
        case MQTT_PINGRESP:
            if (g.state != MQTT_CONNECTED) return MQTT_ERR_PROTO;
            g.ping_sent_ms = 0;
            return 0;
        case MQTT_PUBLISH: {
            if (g.state != MQTT_CONNECTED) return MQTT_ERR_PROTO;
            int rc = handle_publish(body, body_len, pkt[0] & 0x0fu);
            if (rc != 0) return rc;
            g.ctr.received++;
            return 0;
        }
        case MQTT_SUBACK:
            /* packet id, then one granted-QoS byte per filter. We send one
             * filter per SUBSCRIBE, so there is exactly one. */
            if (g.state != MQTT_CONNECTED || body_len < 3u) return MQTT_ERR_PROTO;
            if (g.ack_wait_id != 0u && g.ack_wait_type == MQTT_SUBACK &&
                ((uint32_t)body[0] << 8 | body[1]) == g.ack_wait_id) {
                g.ack_granted = body[2];
                g.ack_seen = true;
            }
            return 0;
        case MQTT_UNSUBACK:
            if (g.state != MQTT_CONNECTED || body_len < 2u) return MQTT_ERR_PROTO;
            if (g.ack_wait_id != 0u && g.ack_wait_type == MQTT_UNSUBACK &&
                ((uint32_t)body[0] << 8 | body[1]) == g.ack_wait_id) {
                g.ack_granted = 0;
                g.ack_seen = true;
            }
            return 0;
        case MQTT_PUBACK:
            if (g.state != MQTT_CONNECTED) return MQTT_ERR_PROTO;
            return 0;
        default:
            /* Anything else is a broker speaking a protocol we did not agree
             * to -- including the QoS 2 handshake, which we never initiate. */
            return MQTT_ERR_PROTO;
    }
}

/* An inbound PUBLISH: topic, then payload, with the packet's own declared
 * length as the only bound worth trusting. */
static int handle_publish(const uint8_t *pkt, uint32_t len, uint8_t flags) {
    if (len < 2u) return MQTT_ERR_PROTO;
    uint32_t tlen = ((uint32_t)pkt[0] << 8) | pkt[1];
    /* Checked against the *declared* remaining length before either the topic
     * or the payload is read, not after. */
    if (tlen == 0u || 2u + tlen > len) return MQTT_ERR_PROTO;
    if (memchr(pkt + 2, 0, tlen) != NULL) return MQTT_ERR_PROTO;
    if (tlen > MQTT_TOPIC_MAX) return MQTT_ERR_PROTO;

    uint32_t off = 2u + tlen;
    uint8_t qos = (uint8_t)((flags >> 1) & 0x03u);
    if (qos == 3u) return MQTT_ERR_PROTO;
    if (qos) {
        if (off + 2u > len) return MQTT_ERR_PROTO;
        off += 2u;
    }

    char topic[MQTT_TOPIC_MAX + 1];
    memcpy(topic, pkt + 2, tlen);
    topic[tlen] = '\0';

    if (g.handler)
        g.handler(topic, pkt + off, len - off, (flags & 0x01u) != 0, g.handler_ctx);
    return 0;
}

void mqtt_set_handler(mqtt_message_fn fn, void *ctx) {
    ylock_acquire(&g_client_lock);
    g.handler = fn;
    g.handler_ctx = ctx;
    ylock_release(&g_client_lock);
}

/* Feeds one chunk of freshly-arrived bytes through the incremental parser.
 * Returns 0, or MQTT_ERR_PROTO when the framing itself is wrong -- which
 * closes the connection, because there is no resynchronising a stream whose
 * framing is broken and pretending otherwise is how a parser starts on
 * whatever follows. */
static int feed(const uint8_t *data, uint32_t len) {
    while (len) {
        /* Draining an oversize packet we already decided not to keep. */
        if (g.skip) {
            uint32_t n = (g.skip < len) ? g.skip : len;
            g.skip -= n;
            data += n;
            len -= n;
            continue;
        }

        uint32_t room = MQTT_RX_MAX - g.rx_len;
        uint32_t n = (len < room) ? len : room;
        memcpy(g.rx + g.rx_len, data, n);
        g.rx_len += n;
        data += n;
        len -= n;

        /* Consume as many complete packets as the buffer now holds. */
        for (;;) {
            if (g.rx_len < 2u) break;
            uint32_t body_len = 0;
            int vn = mqtt_varint_decode(g.rx + 1u, g.rx_len - 1u, &body_len);
            if (vn < 0) return MQTT_ERR_PROTO;
            if (vn == 0) break;                       /* varint not complete yet */
            uint32_t hdr_len = 1u + (uint32_t)vn;
            uint32_t total = hdr_len + body_len;

            if (total > MQTT_RX_MAX) {
                /* §3.5: too big to hold, so its bytes are *counted and
                 * discarded* rather than dropped. Dropping without consuming
                 * would leave the stream desynchronised at a packet boundary
                 * forever. */
                uint32_t have_body = g.rx_len - hdr_len;
                g.skip = body_len - ((have_body < body_len) ? have_body : body_len);
                g.rx_len = 0;
                g.ctr.oversize++;
                break;
            }
            if (g.rx_len < total) break;              /* wait for the rest */

            int rc = dispatch(g.rx, hdr_len, body_len);
            g.rx_len -= total;
            if (g.rx_len) memmove(g.rx, g.rx + total, g.rx_len);
            if (rc != 0) return rc;
        }
    }
    return 0;
}

static void drop_connection(void) {
    tr_close();
    g.state = MQTT_CLOSED;
    g.rx_len = 0;
    g.skip = 0;
    g.ping_sent_ms = 0;
}

void mqtt_service(void) {
    ylock_acquire(&g_client_lock);
    if (g.state == MQTT_CLOSED) {
        ylock_release(&g_client_lock);
        return;
    }

    if (tcp_stream_ready(&g.stream) < 0) {
        drop_connection();
        ylock_release(&g_client_lock);
        return;
    }

    uint8_t buf[256];
    for (int chunk = 0; chunk < 16; chunk++) {
        int n = tr_read(buf, sizeof(buf));
        if (n < 0) { drop_connection(); ylock_release(&g_client_lock); return; }
        if (n == 0) break;
        int rc = feed(buf, (uint32_t)n);
        if (rc != 0) {
            g.ctr.proto_errors++;
            printk("[MQTT] %s -- closing the connection.\n", mqtt_err_str(rc));
            drop_connection();
            ylock_release(&g_client_lock);
            return;
        }
    }

    /* A broker that closed on us. Reported here rather than waited for: the
     * owner's next publish would otherwise be the thing that discovers it. */
    if (tcp_stream_peer_closed(&g.stream)) {
        drop_connection();
        ylock_release(&g_client_lock);
        return;
    }

    if (g.state != MQTT_CONNECTED) { ylock_release(&g_client_lock); return; }

    uint64_t now = time_get_ms();
    uint32_t ka_ms = (uint32_t)g.keepalive_s * 1000u;

    /* An unanswered ping means the connection is gone whatever TCP thinks --
     * a half-open connection through a router that has forgotten us looks
     * exactly like a quiet one, and only the missing PINGRESP tells them
     * apart. */
    if (g.ping_sent_ms && (now - g.ping_sent_ms) > ka_ms) {
        printk("[MQTT] No PINGRESP within the keepalive -- the connection is dead.\n");
        drop_connection();
        ylock_release(&g_client_lock);
        return;
    }

    /* Three quarters of the interval, so a slow round trip does not race the
     * broker's own 1.5x timeout. */
    if (!g.ping_sent_ms && (now - g.last_tx_ms) >= (ka_ms - ka_ms / 4u)) {
        uint8_t ping[2] = { MQTT_PINGREQ, 0x00 };
        if (write_all(ping, sizeof(ping), 2000u) == 0) {
            g.ping_sent_ms = now;
            g.ctr.pings++;
        } else {
            drop_connection();
        }
    }
    ylock_release(&g_client_lock);
}

static void mqtt_disconnect_locked(void);

static int mqtt_connect_locked(const mqtt_config_t *cfg, uint32_t timeout_ms) {
    if (!cfg) return MQTT_ERR_BADARG;
    if (!net_configured()) return MQTT_ERR_NO_NET;

    if (g.state != MQTT_CLOSED) mqtt_disconnect_locked();
    if (ensure_bufs() != 0) return MQTT_ERR_NO_NET;

    g.cfg = *cfg;
    g.has_user = have(cfg->username);
    g.has_pass = have(cfg->password);
    g.cfg.username = NULL;
    g.cfg.password = NULL;
    g.cfg.will_topic = NULL;
    g.cfg.will_payload = NULL;
    g.keepalive_s = cfg->keepalive_s ? cfg->keepalive_s : (uint16_t)MQTT_DEFAULT_KEEPALIVE;
    uint16_t port = cfg->port ? cfg->port : (uint16_t)(cfg->tls ? MQTT_DEFAULT_TLS_PORT : MQTT_DEFAULT_PORT);
#if !defined(CONFIG_TLS_CLIENT)
    if (cfg->tls) return MQTT_ERR_TLS;                /* this build has no TLS client */
#endif

    /* The client id defaults to the node's own name, which the identity
     * record already makes per-board -- see the header on why sharing one is
     * a disconnect loop rather than a merge. Copied rather than pointed at:
     * the caller's config may be a stack temporary. */
    const char *id = have(cfg->client_id) ? cfg->client_id : node_name();
    strncpy(g.client_id, id ? id : "lugalos", sizeof(g.client_id) - 1u);
    g.client_id[sizeof(g.client_id) - 1u] = '\0';
    ksnprintf(g.broker_str, sizeof(g.broker_str), "%u.%u.%u.%u",
              cfg->broker[0], cfg->broker[1], cfg->broker[2], cfg->broker[3]);

    /* 3.1.1: a password without a username is a protocol error, and a broker
     * answers it with a reset or a CONNACK nobody can interpret. Refused here
     * with a reason instead. */
    if (have(cfg->password) && !have(cfg->username)) return MQTT_ERR_BADARG;

    g.rx_len = 0;
    g.skip = 0;
    g.connack_seen = false;
    g.connack_rc = 0;
    g.ping_sent_ms = 0;

    if (tcp_stream_open(&g.stream, cfg->broker, port) != 0) return MQTT_ERR_TCP;
    g.state = MQTT_CONNECTING;

    uint64_t deadline = time_get_ms() + (timeout_ms ? timeout_ms : 5000u);
    int ready;
    while ((ready = tcp_stream_ready(&g.stream)) == 0) {
        if (console_interrupt_requested()) { drop_connection(); return MQTT_ERR_INTERRUPTED; }
        if (time_get_ms() >= deadline) { drop_connection(); return MQTT_ERR_TIMEOUT; }
        sched_yield();
    }
    if (ready < 0) { drop_connection(); return MQTT_ERR_TCP; }
#if defined(CONFIG_TLS_CLIENT)
    if (cfg->tls) {
        /* The handshake has its own allowance: two P-256 verifications take ~1 s on a C6 and ~8 s
         * under QEMU, and the CONNACK below still gets the caller's whole timeout after it. */
        int trc = tls_up(time_get_ms() + MQTT_TLS_HANDSHAKE_MS);
        if (trc != 0) { drop_connection(); return trc; }
        deadline = time_get_ms() + (timeout_ms ? timeout_ms : 5000u);
    }
#endif

    /* --- CONNECT --- */
    uint8_t flags = CF_CLEAN_SESSION;
    if (have(cfg->will_topic)) {
        flags |= CF_WILL;                       /* QoS 0, so no will-QoS bits */
        if (cfg->will_retain) flags |= CF_WILL_RETAIN;
    }
    if (have(cfg->username)) flags |= CF_USERNAME;
    if (have(cfg->password)) flags |= CF_PASSWORD;

    uint32_t body = 10u + str_field_len(g.client_id);
    if (flags & CF_WILL) body += str_field_len(cfg->will_topic) + str_field_len(cfg->will_payload);
    if (flags & CF_USERNAME) body += str_field_len(cfg->username);
    if (flags & CF_PASSWORD) body += str_field_len(cfg->password);
    if (5u + body > MQTT_TX_MAX) { drop_connection(); return MQTT_ERR_TOOBIG; }

    uint32_t o = 5u;
    o = put_str(g.tx, o, "MQTT");
    g.tx[o++] = MQTT_PROTOCOL_LEVEL;
    g.tx[o++] = flags;
    g.tx[o++] = (uint8_t)(g.keepalive_s >> 8);
    g.tx[o++] = (uint8_t)g.keepalive_s;
    o = put_str(g.tx, o, g.client_id);
    if (flags & CF_WILL) {
        o = put_str(g.tx, o, cfg->will_topic);
        o = put_str(g.tx, o, cfg->will_payload);
    }
    if (flags & CF_USERNAME) o = put_str(g.tx, o, cfg->username);
    if (flags & CF_PASSWORD) o = put_str(g.tx, o, cfg->password);

    uint32_t pkt_len = 0;
    uint32_t start = frame_packet(MQTT_CONNECT, o - 5u, &pkt_len);
    int rc = write_all(g.tx + start, pkt_len, 5000u);
    crypto_wipe_bytes(g.tx, MQTT_TX_MAX);
    if (rc != 0) { drop_connection(); return rc; }

    /* --- CONNACK --- */
    while (!g.connack_seen) {
        if (console_interrupt_requested()) { drop_connection(); return MQTT_ERR_INTERRUPTED; }
        if (time_get_ms() >= deadline) { drop_connection(); return MQTT_ERR_TIMEOUT; }
        mqtt_service();
        if (g.state == MQTT_CLOSED) return MQTT_ERR_TCP;
        sched_yield();
    }
    if (g.connack_rc != 0) {
        printk("[MQTT] The broker refused the connection: %s (%u).\n",
               connack_str(g.connack_rc), g.connack_rc);
        drop_connection();
        return MQTT_ERR_REFUSED;
    }

    g.state = MQTT_CONNECTED;
    if (g_pump_pid < 0) {
        g_pump_pid = task_create("mqttsrv", mqtt_pump_body, NULL);
        if (g_pump_pid < 0)
            printk("[MQTT] No task slot for the connection pump; the session will "
                   "only be serviced while a command is running.\n");
    }
    g.ctr.connected_at_ms = time_get_ms();
    if (g.connected_once) g.ctr.reconnects++;
    g.connected_once = true;
    return 0;
}

static int mqtt_publish_locked(const char *topic, const void *payload, uint32_t len, bool retain) {
    if (!topic || !topic[0]) return MQTT_ERR_BADARG;
    if (len && !payload) return MQTT_ERR_BADARG;
    if (g.state != MQTT_CONNECTED) return MQTT_ERR_STATE;
    if (strlen(topic) > MQTT_TOPIC_MAX) return MQTT_ERR_TOOBIG;

    uint32_t tfield = str_field_len(topic);   /* QoS 0: no packet id */
    if (5u + tfield > MQTT_TX_MAX || len > MQTT_TX_MAX - (5u + tfield)) return MQTT_ERR_TOOBIG;

    uint32_t o = put_str(g.tx, 5u, topic);
    if (len) memcpy(g.tx + o, payload, len);
    o += len;

    uint32_t pkt_len = 0;
    uint32_t start = frame_packet((uint8_t)(MQTT_PUBLISH | (retain ? 0x01u : 0x00u)),
                                  o - 5u, &pkt_len);
    int rc = write_all(g.tx + start, pkt_len, 5000u);
    if (rc != 0) {
        drop_connection();
        return rc;
    }
    g.ctr.published++;
    return 0;
}

/* Packet ids are 1..65535; zero is reserved and a broker will reject it. */
static uint16_t next_packet_id(void) {
    if (++g.next_packet_id == 0u) g.next_packet_id = 1u;
    return g.next_packet_id;
}

/* SUBSCRIBE and UNSUBSCRIBE differ only in their packet type and in whether
 * each filter carries a requested-QoS byte, so they share a body. */
static int sub_common(uint8_t type, const char *filter, uint32_t timeout_ms, bool sub) {
    if (!filter || !filter[0]) return MQTT_ERR_BADARG;
    if (strlen(filter) > MQTT_TOPIC_MAX) return MQTT_ERR_TOOBIG;

    ylock_acquire(&g_client_lock);
    int rc;
    if (g.state != MQTT_CONNECTED) { rc = MQTT_ERR_STATE; goto out; }

    uint16_t id = next_packet_id();
    uint32_t body = 2u + str_field_len(filter) + (sub ? 1u : 0u);
    if (5u + body > MQTT_TX_MAX) { rc = MQTT_ERR_TOOBIG; goto out; }

    uint32_t o = 5u;
    g.tx[o++] = (uint8_t)(id >> 8);
    g.tx[o++] = (uint8_t)id;
    o = put_str(g.tx, o, filter);
    if (sub) g.tx[o++] = 0x00;                 /* requested QoS 0 */

    uint32_t pkt_len = 0;
    /* Both carry the reserved flag bits 0010 in the header's low nibble; a
     * broker is entitled to close the connection over anything else. */
    uint32_t start = frame_packet((uint8_t)(type | 0x02u), o - 5u, &pkt_len);

    g.ack_wait_id = id;
    g.ack_wait_type = sub ? MQTT_SUBACK : MQTT_UNSUBACK;
    g.ack_seen = false;
    g.ack_granted = 0;

    rc = write_all(g.tx + start, pkt_len, 5000u);
    if (rc != 0) { drop_connection(); goto out; }

    uint64_t deadline = time_get_ms() + (timeout_ms ? timeout_ms : 5000u);
    while (!g.ack_seen) {
        if (console_interrupt_requested()) { rc = MQTT_ERR_INTERRUPTED; goto out; }
        if (time_get_ms() >= deadline)      { rc = MQTT_ERR_TIMEOUT; goto out; }
        mqtt_service();
        if (g.state != MQTT_CONNECTED) { rc = MQTT_ERR_TCP; goto out; }
        sched_yield();
    }

    /* 0x80 is the broker declining this filter -- an ACL, nearly always --
     * rather than anything having gone wrong on the wire. Worth its own
     * error so a caller can say which. */
    rc = (sub && g.ack_granted == 0x80u) ? MQTT_ERR_REFUSED : 0;

out:
    g.ack_wait_id = 0;
    ylock_release(&g_client_lock);
    return rc;
}

int mqtt_subscribe(const char *filter, uint32_t timeout_ms) {
    return sub_common(MQTT_SUBSCRIBE, filter, timeout_ms, true);
}

int mqtt_unsubscribe(const char *filter, uint32_t timeout_ms) {
    return sub_common(MQTT_UNSUBSCRIBE, filter, timeout_ms, false);
}

static void mqtt_disconnect_locked(void) {
    if (g.state == MQTT_CONNECTED) {
        /* A clean DISCONNECT tells the broker not to publish the will: the
         * node meant to go. That is the whole difference between this and
         * pulling the power, and it is what makes the will meaningful. */
        uint8_t pkt[2] = { MQTT_DISCONNECT, 0x00 };
        write_all(pkt, sizeof(pkt), 1000u);
    }
    drop_connection();
}

/* The public faces: one task inside the client at a time.
 *
 * Thin wrappers rather than a lock threaded through each function's several
 * return paths -- the same shape drivers/i2c_rtc.c uses for its own facades,
 * and it keeps the lock discipline visible in one place instead of spread
 * across a dozen `goto out`s where a later edit could miss one. */
int mqtt_connect(const mqtt_config_t *cfg, uint32_t timeout_ms) {
    ylock_acquire(&g_client_lock);
    int rc = mqtt_connect_locked(cfg, timeout_ms);
    ylock_release(&g_client_lock);
    return rc;
}

int mqtt_publish(const char *topic, const void *payload, uint32_t len, bool retain) {
    ylock_acquire(&g_client_lock);
    int rc = mqtt_publish_locked(topic, payload, len, retain);
    ylock_release(&g_client_lock);
    return rc;
}

void mqtt_disconnect(void) {
    ylock_acquire(&g_client_lock);
    mqtt_disconnect_locked();
    ylock_release(&g_client_lock);
}

void mqtt_print_status(void) {
    if (g.state == MQTT_CLOSED && !g.connected_once) {
        cprintf("mqtt: not connected. `mqtt connect [tls://]<ip>[:port]` to dial one.\n");
        return;
    }
    cprintf("mqtt: broker %s%s:%u, client-id \"%s\"\n", g.cfg.tls ? "tls://" : "",
            g.broker_str, g.cfg.port ? g.cfg.port : (uint16_t)(g.cfg.tls ? MQTT_DEFAULT_TLS_PORT : MQTT_DEFAULT_PORT),
            g.client_id);
    if (g.state == MQTT_CONNECTED) {
        uint64_t up = (time_get_ms() - g.ctr.connected_at_ms) / 1000u;
        cprintf("      state %s (up %lum%lus), keepalive %us\n",
                mqtt_state_str(), (unsigned long)(up / 60u), (unsigned long)(up % 60u),
                g.keepalive_s);
    } else {
        cprintf("      state %s\n", mqtt_state_str());
        if (g.connack_rc) cprintf("      last refusal: %s (%u)\n",
                                  connack_str(g.connack_rc), g.connack_rc);
    }
    cprintf("      published %lu, received %lu, pings %lu, reconnects %lu\n",
            (unsigned long)g.ctr.published, (unsigned long)g.ctr.received,
            (unsigned long)g.ctr.pings, (unsigned long)g.ctr.reconnects);
    if (g.ctr.oversize || g.ctr.proto_errors)
        cprintf("      oversize dropped %lu, protocol errors %lu\n",
                (unsigned long)g.ctr.oversize, (unsigned long)g.ctr.proto_errors);
    if (g.has_user)
        cprintf("      authenticating (username%s) -- %s\n",
                g.has_pass ? " + password" : "",
                g.cfg.tls ? "over TLS" : "in the clear, on this LAN");
}

/* --- The boundary vector ---
 *
 * Needs no network, no broker and no hardware, so it runs in CI on both QEMU
 * targets. The values are the varint's own boundaries plus the two malformed
 * shapes, which is the whole of what can go wrong in it. */
uint32_t mqtt_selftest(bool report) {
    static const uint32_t cases[] = {
        0u, 1u, 127u, 128u, 16383u, 16384u, 2097151u, 2097152u, VARINT_MAX
    };
    static const uint32_t widths[] = { 1u, 1u, 1u, 2u, 2u, 3u, 3u, 4u, 4u };
    uint32_t failed = 0;

    for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint8_t buf[4];
        uint32_t n = mqtt_varint_encode(cases[i], buf);
        uint32_t back = 0;
        int m = mqtt_varint_decode(buf, n, &back);
        bool ok = (n == widths[i]) && (m == (int)n) && (back == cases[i]);
        if (!ok) {
            failed++;
            if (report) cprintf("  varint %lu: encoded %lu bytes (want %lu), "
                                "decoded %d -> %lu\n",
                                (unsigned long)cases[i], (unsigned long)n,
                                (unsigned long)widths[i], m, (unsigned long)back);
        }
    }

    /* Above the maximum: refused rather than truncated to four bytes. */
    uint8_t buf[4];
    if (mqtt_varint_encode(VARINT_MAX + 1u, buf) != 0) {
        failed++;
        if (report) cprintf("  varint: encoded a value above the protocol maximum\n");
    }

    /* A fifth continuation byte is malformed, not merely long. */
    static const uint8_t bad[] = { 0xff, 0xff, 0xff, 0xff, 0x7f };
    uint32_t v = 0;
    if (mqtt_varint_decode(bad, sizeof(bad), &v) != -1) {
        failed++;
        if (report) cprintf("  varint: accepted a fifth continuation byte\n");
    }

    /* A truncated varint is "ask again", not an error -- the case a split
     * fixed header presents, and the one an eager parser gets wrong. */
    static const uint8_t partial[] = { 0x80 };
    if (mqtt_varint_decode(partial, sizeof(partial), &v) != 0) {
        failed++;
        if (report) cprintf("  varint: a truncated varint must report incomplete\n");
    }

    if (report) cprintf("mqtt selftest: %lu case%s failed\n",
                        (unsigned long)failed, failed == 1u ? "" : "s");
    return failed;
}
