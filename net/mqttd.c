#include "net/mqttd.h"
#include "net/mqtt.h"
#include "net/ip.h"
#include "kernel/crypto.h"
#include "kernel/identity.h"
#include "kernel/printk.h"
#include "kernel/console.h"
#include "kernel/sched.h"
#include "kernel/time.h"
#include "fs/vfs.h"
#include <string.h>

/* See net/include/net/mqttd.h for what this is for. This file is the loop.
 *
 * Three properties it has to hold, none of which are about MQTT:
 *
 *   * **It never gives up.** A board and its router come back from a power cut
 *     at the same moment and the router is slower, so the one attempt made at
 *     boot is exactly the attempt that fails. Backoff, capped, forever -- the
 *     same shape and the same reasoning as R5's `wifiup` retry.
 *   * **It yields.** Every wait is task_sleep_ms(), so the console stays
 *     usable and `netsrv` -- which is what actually moves the bytes this task
 *     hands to TCP -- gets to run.
 *   * **It says what it is doing once, not once per retry.** A network that is
 *     simply not there must not fill /proc/kmsg.
 */

/* Three pages, not task_create()'s default two, and this is not padding.
 *
 * node_mqtt() and node_record_readable() each declare an `idstore_t` -- the
 * whole 4 KB record -- on the *caller's* stack, which is the convention every
 * other reader of the record follows (node_ipv4() does the same, and `netsrv`,
 * which calls it, is likewise created with three pages).
 *
 * On two pages this overflowed, and it did so in the most misleading way
 * available: the record's own bytes landed on the return address, so the
 * trap dump showed `ra=0x726f736e65730700` -- which is "\0\x07sensor", the
 * length-prefixed username out of the MQTT field, and looks for all the world
 * like a string-handling bug in the new code rather than a stack that was too
 * small for an old convention. */
#define MQTTD_STACK_PAGES 3u

#define BACKOFF_MIN_MS   1000u
#define BACKOFF_MAX_MS  30000u
/* How often the loop wakes to service the connection. Short enough that a
 * keepalive is never missed by much, long enough to be free. */
#define TICK_MS           200u

static struct {
    mqttd_config_t cfg;
    char     username[64], password[64], prefix[32];
    char     status_topic[160];

    int      pid;
    bool     stop_requested;
    bool     running;

    uint32_t published;      /* measurements that reached the broker */
    uint32_t skipped;        /* sources that declined to produce a reading */
    uint32_t connect_fails;
    uint64_t last_sample_ms;
    uint64_t started_ms;
} g;   /* single task: the daemon while it runs; mqttd_configure() stops it first */

typedef struct {
    const char     *name;
    mqttd_sample_fn fn;
    void           *ctx;
    uint8_t         decimals;
    mqttd_rule_t    rule;

    /* --- filter state ---
     * `acc` holds the average scaled by 2^alpha_shift. Keeping the extra bits
     * is what makes the filter converge: the naive form, y += (x - y) >> k,
     * loses every difference smaller than 2^k to truncation, so it creeps
     * towards the input and stops a step or two short -- a permanent offset
     * that looks exactly like a miscalibrated sensor. */
    int64_t  acc;
    bool     primed;

    /* --- rule state --- */
    int32_t  filtered;
    int32_t  last_sent;
    uint64_t last_sent_ms;
    bool     ever_sent;
    uint32_t publishes;
} mqttd_source_state_t;

/* single task: the daemon owns the filter and rule state while it runs;
 * sources are appended (each filled before g_src_count shows it). */
static mqttd_source_state_t g_src[MQTTD_MAX_SOURCES];
static uint32_t g_src_count;

static const mqttd_rule_t g_default_rule = {
    .min_interval_s = MQTTD_DEFAULT_MIN_INTERVAL_S,
    .max_interval_s = MQTTD_DEFAULT_MAX_INTERVAL_S,
    .delta          = 0,
    .alpha_shift    = MQTTD_DEFAULT_ALPHA_SHIFT,
};

static mqttd_source_state_t *find_source(const char *name);

static bool topic_seg_valid(const char *s) {
    if (!s || !*s) return false;
    for (const char *p = s; *p; p++) {
        uint8_t c = (uint8_t)*p;
        if (c < 0x20u || c == '+' || c == '#') return false;
    }
    return true;
}

int mqttd_add_source(const char *name, mqttd_sample_fn fn, void *ctx,
                     uint8_t decimals, const mqttd_rule_t *rule) {
    if (!topic_seg_valid(name) || !fn) return -1;
    if (g_src_count >= MQTTD_MAX_SOURCES) return -1;
    if (find_source(name)) return -1;   /* two sources, one topic: neither readable */
    mqttd_source_state_t *st = &g_src[g_src_count];
    memset(st, 0, sizeof(*st));
    st->name = name;
    st->fn = fn;
    st->ctx = ctx;
    st->decimals = decimals;
    st->rule = rule ? *rule : g_default_rule;
    /* An alpha shift wide enough to overflow the accumulator is a
     * configuration mistake that would present as wild readings. 12 leaves
     * plenty of headroom over any fixed-point value a sensor produces. */
    if (st->rule.alpha_shift > 12u) st->rule.alpha_shift = 12u;
    if (st->rule.delta < 0) st->rule.delta = st->rule.delta == INT32_MIN ? INT32_MAX : -st->rule.delta;
    __atomic_thread_fence(__ATOMIC_RELEASE);   /* the entry before the count that shows it */
    g_src_count++;
    return 0;
}

static mqttd_source_state_t *find_source(const char *name) {
    if (!name) return NULL;
    for (uint32_t i = 0; i < g_src_count; i++)
        if (strcmp(g_src[i].name, name) == 0) return &g_src[i];
    return NULL;
}

int mqttd_set_rule(const char *name, const mqttd_rule_t *rule) {
    mqttd_source_state_t *st = find_source(name);
    if (!st || !rule) return -1;
    mqttd_rule_t r = *rule;
    if (r.alpha_shift > 12u) r.alpha_shift = 12u;
    if (r.delta < 0) r.delta = r.delta == INT32_MIN ? INT32_MAX : -r.delta;
    st->rule = r;
    /* The filter is re-primed rather than rescaled: acc is held scaled by the
     * *old* shift, and reinterpreting it under a new one would produce one
     * spectacularly wrong reading. */
    st->primed = false;
    return 0;
}

const mqttd_rule_t *mqttd_get_rule(const char *name) {
    mqttd_source_state_t *st = find_source(name);
    return st ? &st->rule : NULL;
}

/* y += (x - y) / 2^k, carried on an accumulator scaled by 2^k.
 *
 * Scaled by multiplying, in 64 bits. It was `x << k` on
 * an int32_t: undefined for any negative reading -- the first sample below
 * zero halted a QEMU guest under UBSan, and only the compiler's goodwill
 * kept a frozen sensor node on the RP2350 working -- and an overflow for a
 * large one. The right shift of a negative accumulator is arithmetic in GCC,
 * which is the rounding the filter was designed with. */
static int32_t filter_step(mqttd_source_state_t *st, int32_t x) {
    uint8_t k = st->rule.alpha_shift;
    if (k == 0) return x;
    if (!st->primed) {
        /* Start at the first real reading, not at zero: a filter that ramps
         * up from nothing publishes a minute of fiction after every boot. */
        st->acc = (int64_t)x * ((int64_t)1 << k);
        st->primed = true;
        return x;
    }
    st->acc += (int64_t)x - (st->acc >> k);
    return (int32_t)(st->acc >> k);
}

/* Signed fixed-point, `dec` places. Done by hand because this kernel's
 * printk has no float formatting, and by hand *here* rather than in each
 * source because the sign of a value between -1 and 0 is the kind of detail
 * that is got wrong once per source otherwise. */
static void fmt_fixed(char *out, uint32_t max, int32_t v, uint8_t dec) {
    if (!out || max == 0) return;
    char digits[16];
    uint32_t n = 0;
    bool neg = v < 0;
    uint64_t a = neg ? (uint64_t)(-(int64_t)v) : (uint64_t)v;
    do {
        digits[n++] = (char)('0' + (a % 10u));
        a /= 10u;
    } while ((a || n <= dec) && n < sizeof(digits));

    uint32_t o = 0;
    if (neg && o + 1u < max) out[o++] = '-';
    while (n > 0 && o + 1u < max) {
        n--;
        out[o++] = digits[n];
        if (n == dec && dec && o + 1u < max) out[o++] = '.';
    }
    out[o] = '\0';
}

/* The rule, in one place: has this value earned a publish yet? */
static bool due(const mqttd_source_state_t *st, uint64_t now) {
    if (!st->ever_sent) return true;          /* the first reading always goes */

    uint64_t since = now - st->last_sent_ms;
    if (st->rule.min_interval_s &&
        since < (uint64_t)st->rule.min_interval_s * 1000u)
        return false;                          /* too soon, whatever it did */

    int64_t moved = (int64_t)st->filtered - st->last_sent;   /* 64 bits: no overflow */
    if (moved < 0) moved = -moved;
    if (moved >= st->rule.delta && (st->rule.delta > 0 || moved > 0))
        return true;                           /* it moved enough */

    return st->rule.max_interval_s &&
           since >= (uint64_t)st->rule.max_interval_s * 1000u;   /* heartbeat */
}

/* --- File-backed sources --- */

typedef struct {
    bool     in_use;
    char     name[MQTTD_NAME_MAX];
    char     path[MQTTD_FILE_PATH_MAX];
    char     field[MQTTD_FILE_FIELD_MAX];
    uint16_t max_age_s;
} mqttd_file_src_t;

/* accepted: added and cleared from a shell while the daemon reads them; a slot is
 * published by its in_use flag after its fields. */
static mqttd_file_src_t g_file_src[MQTTD_MAX_FILE_SOURCES];

/* The text after `key=` at the start of a line of `buf`, or NULL. */
static const char *kv_find(const char *buf, const char *key) {
    size_t klen = strlen(key);
    for (const char *line = buf; *line; ) {
        if (strncmp(line, key, klen) == 0 && line[klen] == '=') return line + klen + 1;
        while (*line && *line != '\n') line++;
        if (*line) line++;
    }
    return NULL;
}

/* A signed decimal integer that fits int32_t and ends the line. */
static bool parse_i32_line(const char *p, int32_t *out) {
    bool neg = (*p == '-');
    if (*p == '-' || *p == '+') p++;
    if (*p < '0' || *p > '9') return false;
    int64_t v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p++ - '0');
        if (v > (int64_t)INT32_MAX + 1) return false;
    }
    if (neg) v = -v;
    if (v > INT32_MAX || v < INT32_MIN) return false;
    while (*p == ' ' || *p == '\r') p++;
    if (*p && *p != '\n') return false;   /* "12.5" or "12 C": not this format */
    *out = (int32_t)v;
    return true;
}

static bool file_source_sample(int32_t *out, void *ctx) {
    const mqttd_file_src_t *fs = (const mqttd_file_src_t *)ctx;
    char buf[512];
    int n = vfs_read(fs->path, buf, sizeof(buf) - 1u);
    if (n <= 0) return false;
    buf[n] = '\0';
    if (n == (int)sizeof(buf) - 1) {
        int end = n - 1;
        while (end >= 0 && buf[end] != '\n') end--;
        if (end < 0) return false;
        buf[end] = '\0';
    }

    const char *valid = kv_find(buf, "valid");
    if (valid) {
        if (strncmp(valid, "yes", 3) != 0) return false;
        char term = valid[3];
        if (term != '\0' && term != '\n' && term != '\r' && term != ' ') return false;
    }
    if (fs->max_age_s) {
        int32_t age;
        const char *a = kv_find(buf, "age_s");
        if (a && (!parse_i32_line(a, &age) || age < 0 || age > (int32_t)fs->max_age_s)) return false;
    }
    const char *v = kv_find(buf, fs->field);
    return v && parse_i32_line(v, out);
}

static bool copy_fits(char *dst, size_t cap, const char *src) {
    if (!src || !*src || strlen(src) >= cap) return false;
    memcpy(dst, src, strlen(src) + 1);
    return true;
}

int mqttd_add_file_source(const char *name, const char *path, const char *field,
                          uint8_t decimals, uint16_t max_age_s,
                          const mqttd_rule_t *rule) {
    mqttd_file_src_t *fs = NULL;
    for (uint32_t i = 0; i < MQTTD_MAX_FILE_SOURCES && !fs; i++)
        if (!g_file_src[i].in_use) fs = &g_file_src[i];
    if (!fs) return -1;
    if (!copy_fits(fs->name, sizeof(fs->name), name) ||
        !copy_fits(fs->path, sizeof(fs->path), path) ||
        !copy_fits(fs->field, sizeof(fs->field), field)) {
        memset(fs, 0, sizeof(*fs));
        return -1;
    }
    fs->max_age_s = max_age_s;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    fs->in_use = true;
    if (mqttd_add_source(fs->name, file_source_sample, fs, decimals, rule) != 0) {
        fs->in_use = false;
        return -1;
    }
    return 0;
}

void mqttd_clear_sources(void) {
    if (g.running) return;
    g_src_count = 0;
    for (uint32_t i = 0; i < MQTTD_MAX_FILE_SOURCES; i++) g_file_src[i].in_use = false;
}
uint32_t mqttd_source_count(void) { return g_src_count; }
bool mqttd_running(void) { return g.running; }

static const char *prefix(void) { return g.prefix[0] ? g.prefix : "lugalos"; }

static void topic_for(char *out, uint32_t max, const char *leaf) {
    ksnprintf(out, max, "%s/%s/%s", prefix(), node_name(), leaf);
}

/* One connection attempt, including the announcement that follows it. */
static bool connect_once(void) {
    mqtt_config_t mc;
    memset(&mc, 0, sizeof(mc));
    memcpy(mc.broker, g.cfg.broker, IPV4_LEN);
    mc.port = g.cfg.port;
    mc.tls = g.cfg.tls;
    mc.keepalive_s = g.cfg.keepalive_s;
    if (g.username[0]) mc.username = g.username;
    if (g.password[0]) mc.password = g.password;

    /* The will, registered as part of CONNECT so the broker holds it for us.
     * Retained, so a subscriber that arrives after the node died still learns
     * it is gone rather than seeing nothing at all. */
    mc.will_topic = g.status_topic;
    mc.will_payload = "offline";
    mc.will_retain = true;

    int rc = mqtt_connect(&mc, 8000u);
    if (rc != 0) {
        g.connect_fails++;
        return false;
    }

    /* The other half of the pair. Retained for the same reason. */
    if (mqtt_publish(g.status_topic, "online", 6u, true) != 0)
        printk("[mqttd] Connected, but the online announcement did not go out.\n");
    return true;
}

/* Sample every source, filter, and publish the ones whose rule says so. */
static void sample_and_publish(void) {
    uint64_t now = time_get_ms();

    for (uint32_t i = 0; i < g_src_count; i++) {
        mqttd_source_state_t *st = &g_src[i];

        int32_t raw = 0;
        if (!st->fn(&raw, st->ctx)) {
            /* A failed reading publishes nothing and does not enter the
             * filter either: feeding it a fabricated value would drag the
             * average, and a gap in a series is visible where a wrong number
             * is not. */
            g.skipped++;
            continue;
        }

        st->filtered = filter_step(st, raw);
        if (!due(st, now)) continue;

        char value[MQTTD_VALUE_MAX];
        fmt_fixed(value, sizeof(value), st->filtered, st->decimals);

        char topic[MQTT_TOPIC_MAX + 1];
        topic_for(topic, sizeof(topic), st->name);
        int prc = mqtt_publish(topic, value, (uint32_t)strlen(value), false);
        if (prc != 0) {
            if (mqtt_state() != MQTT_CONNECTED) return;
            continue;
        }
        st->last_sent = st->filtered;
        st->last_sent_ms = now;
        st->ever_sent = true;
        st->publishes++;
        g.published++;
    }
}

static void mqttd_body(void *arg);
static void mqttd_configure(const mqttd_config_t *cfg);

static void mqttd_body(void *arg) {
    (void)arg;
    uint32_t backoff_ms = BACKOFF_MIN_MS;
    uint32_t attempts = 0;
    bool announced_down = false;

    g.running = true;
    g.started_ms = time_get_ms();
    topic_for(g.status_topic, sizeof(g.status_topic), "status");

    while (!g.stop_requested) {
        if (mqtt_state() != MQTT_CONNECTED) {
            if (connect_once()) {
                printk("[mqttd] Connected to %u.%u.%u.%u -- publishing under %s/%s/\n",
                       g.cfg.broker[0], g.cfg.broker[1], g.cfg.broker[2],
                       g.cfg.broker[3], prefix(), node_name());
                backoff_ms = BACKOFF_MIN_MS;
                attempts = 0;
                announced_down = false;
                /* Sample immediately on connect rather than waiting a whole
                 * period: the first thing anyone does after a reconnect is
                 * look for a fresh value. Every source is marked unsent too,
                 * so each publishes once on the new connection regardless of
                 * how still it has been -- a subscriber that joined during
                 * the outage would otherwise wait a full heartbeat to see
                 * anything. */
                g.last_sample_ms = 0;
                for (uint32_t i = 0; i < g_src_count; i++) g_src[i].ever_sent = false;
            } else {
                /* Said a few times, then silently. The retries never stop;
                 * the log lines do. */
                if (attempts < 3u) {
                    printk("[mqttd] Could not reach the broker; retrying in %u s.\n",
                           backoff_ms / 1000u);
                } else if (!announced_down) {
                    announced_down = true;
                    printk("[mqttd] Still cannot reach the broker -- retrying "
                           "every %u s, quietly from here.\n", BACKOFF_MAX_MS / 1000u);
                }
                attempts++;
                for (uint32_t slept = 0; slept < backoff_ms && !g.stop_requested; slept += TICK_MS) {
                    task_sleep_ms(TICK_MS);
                }
                backoff_ms = (backoff_ms * 2u > BACKOFF_MAX_MS) ? BACKOFF_MAX_MS
                                                                : backoff_ms * 2u;
                continue;
            }
        }

        /* The keepalive and the inbound path. This call is the whole reason
         * an idle session survives here and did not under the shell. */
        mqtt_service();

        uint64_t now = time_get_ms();
        uint32_t sample_ms = (uint32_t)(g.cfg.sample_s ? g.cfg.sample_s
                                                       : MQTTD_DEFAULT_SAMPLE_S) * 1000u;
        if (mqtt_state() == MQTT_CONNECTED &&
            (g.last_sample_ms == 0 || now - g.last_sample_ms >= sample_ms)) {
            g.last_sample_ms = now;
            sample_and_publish();
        }

        task_sleep_ms(TICK_MS);
    }

    /* A clean goodbye, which is what tells the broker not to publish the will.
     * The retained "online" is replaced first, so a subscriber that looks
     * later sees the truth rather than a stale announcement. */
    if (mqtt_state() == MQTT_CONNECTED) {
        mqtt_publish(g.status_topic, "offline", 7u, true);
        mqtt_disconnect();
    }
    printk("[mqttd] Stopped.\n");
    crypto_wipe_bytes(g.password, sizeof(g.password));
    g.running = false;
    g.pid = -1;
}

static void copy_opt(char *dst, uint32_t cap, const char *src) {
    crypto_wipe_bytes(dst, cap);
    if (!src || !*src) return;
    strncpy(dst, src, cap - 1u);
    dst[cap - 1u] = '\0';
}

/* Everything mqttd_start() does except create the task -- shared with the
 * autostart path, which is already on the task it will run as. */
static void mqttd_configure(const mqttd_config_t *cfg) {
    memset(&g.cfg, 0, sizeof(g.cfg));
    memcpy(g.cfg.broker, cfg->broker, IPV4_LEN);
    g.cfg.port = cfg->port;
    g.cfg.tls = cfg->tls;
    g.cfg.sample_s = cfg->sample_s;
    g.cfg.keepalive_s = cfg->keepalive_s;
    /* Copied, not pointed at: the caller's strings are usually a shell
     * command line that is gone by the first reconnect. */
    copy_opt(g.username, sizeof(g.username), cfg->username);
    copy_opt(g.password, sizeof(g.password), cfg->password);
    copy_opt(g.prefix, sizeof(g.prefix),
             (cfg->prefix && topic_seg_valid(cfg->prefix)) ? cfg->prefix : NULL);

    g.stop_requested = false;
    g.published = g.skipped = g.connect_fails = 0;
    g.last_sample_ms = 0;
}

int mqttd_start(const mqttd_config_t *cfg) {
    if (!cfg) return -1;
    if (g.running) {
        mqttd_stop();
        if (g.running) return -1;
    }
    mqttd_configure(cfg);

    g.pid = task_create_sized("mqttd", mqttd_body, NULL, MQTTD_STACK_PAGES);
    if (g.pid < 0) printk("[mqttd] Could not start the task.\n");
    return g.pid;
}

void mqttd_stop(void) {
    if (!g.running) return;
    g.stop_requested = true;
    /* The task wakes at most TICK_MS from now; give it a few of those rather
     * than killing it mid-publish. */
    for (uint32_t i = 0; i < 40u && g.running; i++) task_sleep_ms(50);
    if (g.running) printk("[mqttd] Did not stop within two seconds.\n");
}

/* Q6: a stored broker is the intent to publish.
 *
 * The rule R5 established for joining a network, applied to publishing on it:
 * no separate enable flag, because a board that has been told where its
 * broker is has been told to use it, and an enable flag is one more thing to
 * forget. A board with nothing on record starts no task at all.
 *
 * Started before the network exists on purpose. mqttd's own loop retries with
 * backoff forever, so "the radio is still uploading firmware" and "the router
 * is not back yet" are the same case as any later outage, handled by the same
 * code rather than by a special one that only runs at boot. */
/* The record is read here, on the task, and not by the caller.
 *
 * kernel_main() is too early: the identity device is found at 0.003 s, but a
 * read from the boot path at 0.022 s still comes back IDSTORE_CORRUPT -- the
 * same code a device-level read failure produces -- while the identical read
 * from a task a millisecond later succeeds. net_autoconfig_once() already
 * reads the record from inside `netsrv` rather than from the boot path, for
 * what turns out to be the same reason.
 *
 * So this task waits for the store to become readable before deciding. It
 * waits only while the store is *unreadable*: a board whose record reads
 * fine but holds no broker exits immediately, and a board with no identity
 * device at all exits without waiting at all. */
static void mqttd_autostart_body(void *arg) {
    (void)arg;

    for (uint32_t i = 0; i < 50u && !node_record_readable(); i++) {
        if (!identity_store_device()) { g.pid = -1; return; }   /* no store, ever */
        task_sleep_ms(100);
    }

    node_mqtt_t m;
    if (!node_mqtt(&m)) { g.pid = -1; return; }   /* no broker: nothing to do */

    mqttd_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    memcpy(cfg.broker, m.broker, IPV4_LEN);
    cfg.port = m.port;
    cfg.tls = m.tls;
    cfg.sample_s = m.sample_s;
    cfg.keepalive_s = m.keepalive_s;
    if (m.username[0]) cfg.username = m.username;
    if (m.password[0]) cfg.password = m.password;
    if (m.prefix[0])   cfg.prefix = m.prefix;

    printk("[mqttd] A broker is on record (%u.%u.%u.%u) -- publishing to it.\n",
           m.broker[0], m.broker[1], m.broker[2], m.broker[3]);
    mqttd_configure(&cfg);
    crypto_wipe_bytes(&m, sizeof(m));
    mqttd_body(NULL);
}

int mqttd_autostart(void) {
    if (g.running || g.pid >= 0) return g.pid;
    g.pid = task_create_sized("mqttd", mqttd_autostart_body, NULL, MQTTD_STACK_PAGES);
    if (g.pid < 0) printk("[mqttd] Could not start the autostart task.\n");
    return g.pid;
}

void mqttd_print_status(void) {
    if (!g.running) {
        cprintf("mqttd: not running (%lu source%s registered)\n",
                (unsigned long)g_src_count, g_src_count == 1u ? "" : "s");
        return;
    }
    uint64_t up = (time_get_ms() - g.started_ms) / 1000u;
    cprintf("mqttd: %u.%u.%u.%u:%u, sampling every %us, topics under %s/%s/\n",
            g.cfg.broker[0], g.cfg.broker[1], g.cfg.broker[2], g.cfg.broker[3],
            g.cfg.port ? g.cfg.port : (unsigned)(g.cfg.tls ? MQTT_DEFAULT_TLS_PORT : MQTT_DEFAULT_PORT),
            g.cfg.sample_s ? g.cfg.sample_s : (unsigned)MQTTD_DEFAULT_SAMPLE_S,
            prefix(), node_name());
    cprintf("       up %lum%lus, %s, published %lu, skipped %lu, connect failures %lu\n",
            (unsigned long)(up / 60u), (unsigned long)(up % 60u),
            mqtt_state_str(), (unsigned long)g.published,
            (unsigned long)g.skipped, (unsigned long)g.connect_fails);
    for (uint32_t i = 0; i < g_src_count; i++) {
        const mqttd_source_state_t *st = &g_src[i];
        char last[MQTTD_VALUE_MAX], d[MQTTD_VALUE_MAX];
        fmt_fixed(last, sizeof(last), st->filtered, st->decimals);
        fmt_fixed(d, sizeof(d), st->rule.delta, st->decimals);
        cprintf("       %-12s %s  (sent %lu; publish on %s, %us..%us, ema 1/%u)\n",
                st->name, st->ever_sent ? last : "--",
                (unsigned long)st->publishes, d,
                st->rule.min_interval_s, st->rule.max_interval_s,
                1u << st->rule.alpha_shift);
    }
}
