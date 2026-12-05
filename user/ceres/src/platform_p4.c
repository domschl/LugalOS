/* user/ceres/src/platform_p4.c — Bare-Metal LugalOS HAL for ESP32-P4
 *
 * Implements ceres_platform.h on ESP32-P4 (Waveshare LCD-7B and M5Stack Tab5).
 * Connects to LugalOS RGB565 PSRAM canvas buffer, manages tear-free double-buffering
 * and hardware PPA SRM 2D-DMA acceleration, and processes keyboard input via keyseq.
 */

#include "ceres_platform.h"
#include "ceres_config.h"
#include "ceres_game.h"
#include "ceres_sound.h"
#include "ceres_ambient.h"
#include "ceres.h"

#include "lugalos_config.h"
#include "kernel/event.h"
#include "kernel/lock.h"
#if defined(CONFIG_BOARD_ESP32P4)
#include "arch/esp32p4_intr.h"
#include "drivers/audio_esp32p4.h"
#include "drivers/dsi_esp32p4.h"
#include "drivers/ppa_esp32p4.h"
#elif defined(CONFIG_BOARD_VISIONFIVE2)
#include "drivers/audio_jh7110.h"
#include "drivers/dc8200_jh7110.h"
#include "drivers/usbkbd.h"
#include "drivers/xhci.h"
#endif
#include "drivers/lcdterm.h"
#include "drivers/ribbon.h"
#include "drivers/screen.h"
#include "kernel/console.h"
#include "kernel/keyseq.h"
#include "kernel/palloc.h"
#include "kernel/printk.h"
#include "kernel/sched.h"
#include "kernel/time.h"

#include <stdarg.h>
#include <string.h>

#if defined(CONFIG_BOARD_ESP32P4) || defined(CONFIG_BOARD_VISIONFIVE2)

#if defined(CONFIG_BOARD_ESP32P4)
#define CERES_AUDIO_CHUNK_SAMPLES AUDIO_P4_CHUNK_SAMPLES
static inline void ceres_cache_wb(const void *p, size_t len) { esp32p4_extmem_writeback((uintptr_t)p, len); }
static inline void ceres_cache_inv(const void *p, size_t len) { esp32p4_extmem_invalidate((uintptr_t)p, len); }
static inline void ceres_notify_dirty(void) { lcdterm_damage(); }
static inline void ceres_audio_start(void (*fn)(int16_t *, int, void *)) { audio_p4_start(fn, NULL); }
static inline void ceres_audio_pump(void) { audio_p4_pump(); }
static inline void ceres_audio_release(void (*fn)(int16_t *, int, void *)) { audio_p4_release(fn); }
static inline void ceres_audio_set_vol(int pct) { audio_p4_set_volume(pct); }
static inline void ceres_raw_kbd_mode(bool en) { (void)en; }
#else
#define CERES_AUDIO_CHUNK_SAMPLES AUDIO_JH7110_CHUNK_SAMPLES
static inline void ceres_cache_wb(const void *p, size_t len) { (void)p; (void)len; }
static inline void ceres_cache_inv(const void *p, size_t len) { (void)p; (void)len; }
static inline void ceres_notify_dirty(void) { jh7110_dc8200_canvas565_dirty(0, 0); lcdterm_damage(); }
static inline void ceres_audio_start(void (*fn)(int16_t *, int, void *)) { audio_jh7110_start(fn, NULL, CERES_AUDIO_SAMPLE_RATE); }
static inline void ceres_audio_pump(void) { audio_jh7110_pump(); }
static inline void ceres_audio_release(void (*fn)(int16_t *, int, void *)) { audio_jh7110_release(fn); }
static inline void ceres_audio_set_vol(int pct) { audio_jh7110_set_volume(pct); }
static inline void ceres_raw_kbd_mode(bool en) { xhci_kbd_set_raw_mode(en); }
#endif

/* Game state in PSRAM, zero SRAM footprint.
 * single task: the one holding s_ceres_session (ceres_run()). */
static ceres_game_t s_p4_game BULK_BSS;

/* One game at a time: statics and buffers are owned by the active session.
 * accepted: a session_claim_t is claimed and released atomically. */
static session_claim_t s_ceres_session;

#if defined(CONFIG_BOARD_TAB5)
static int       s_scale = 2;         /* accepted: 2x HiDPI integer scale on 720x1280 panel (640x360 -> 1280x720) */
#else
static int       s_scale = 1;         /* accepted: 1x native for 1024x600 display */
#endif

static int       s_width = 1024;      /* single task: the session holder */
static int       s_height = 600;      /* single task: the session holder */
static uint32_t  s_stride = 1024;     /* single task: the session holder */
static int       s_virtual_w = 640;   /* single task: the session holder */
static int       s_virtual_h = 360;   /* single task: the session holder */
static uint16_t *s_fb = NULL;                 /* single task: front buffer visible to scanout */
static uint16_t *s_render_fb = NULL;          /* single task: off-screen render buffer */
static uint16_t *s_canvas_fb_original = NULL; /* single task: original canvas backing */
static uint16_t *s_render_fb_original = NULL; /* single task: allocated buffer */
static int       s_cid = -1;                  /* single task: canvas slot id */

/* The window's focus and whether it shows (kernel/event.h): the game runs
 * while it has both. It opens its window full-screen, focused. */
static bool s_focused = true;                 /* single task: the session holder */
static bool s_shown = true;                   /* single task: the session holder */

/* Whether the game's window was closed (its close box, Cmd+W): its window
 * events (kernel/event.h), the focus and visibility noted; taps it does not
 * use. */
static bool ceres_window_closed(void) {
    win_event_t ev;
    while (s_cid >= 0 && window_poll(s_cid, &ev)) {
        switch (ev.type) {
        case WIN_EV_CLOSE_REQUEST: return true;
        case WIN_EV_FOCUS_GAINED:  s_focused = true; break;
        case WIN_EV_FOCUS_LOST:    s_focused = false; break;
        case WIN_EV_RESUME:        s_shown = true; break;
        case WIN_EV_SUSPEND:       s_shown = false; break;
        default:                   break;
        }
    }
    return false;
}
static bool      s_allocated_fb = false;      /* single task: whether s_fb was heap allocated */
static bool      s_active = false;            /* single task: between init and shutdown */
static uint32_t  s_fb_pages = 0;              /* single task: page count */
static uint32_t  s_render_pages = 0;          /* single task: page count */

/* Keyboard Autorelease & Event Synthesis (Console VT Streams lack Key-Up events) */
#define CERES_P4_MOVE_INITIAL_MS    380  /* Initial movement duration bridging typematic repeat gap (~23 frames @ 60 FPS) */
#define CERES_P4_MOVE_REPEAT_MS     110  /* Typematic repeat refresh window (~6-7 frames) for crisp stop on release */
#define CERES_P4_WEAPON_TIMEOUT_MS   80  /* Weapon tap duration (stops before 2nd shot) */
#define CERES_P4_MAX_HELD_KEYS        8
#define CERES_P4_QUEUE_SIZE          16

typedef struct {
    ceres_key_t key;
    uint32_t    release_at_ms;
    bool        active;
} p4_key_hold_t;

static p4_key_hold_t s_held_keys[CERES_P4_MAX_HELD_KEYS]; /* single task: the session holder */
static ceres_event_t s_event_queue[CERES_P4_QUEUE_SIZE];  /* single task: the session holder */
static int           s_event_head = 0;                    /* single task: the session holder */
static int           s_event_tail = 0;                    /* single task: the session holder */

static inline bool p4_is_up(ceres_key_t k)     { return k == CERES_KEY_UP || k == CERES_KEY_W; }
static inline bool p4_is_down(ceres_key_t k)   { return k == CERES_KEY_DOWN || k == CERES_KEY_S; }
static inline bool p4_is_left(ceres_key_t k)   { return k == CERES_KEY_LEFT || k == CERES_KEY_A; }
static inline bool p4_is_right(ceres_key_t k)  { return k == CERES_KEY_RIGHT || k == CERES_KEY_D; }
static inline bool p4_is_weapon(ceres_key_t k) {
    return k == CERES_KEY_SPACE || k == CERES_KEY_B || k == CERES_KEY_K || k == CERES_KEY_RETURN;
}
static inline bool p4_is_holdable(ceres_key_t k) {
    return p4_is_up(k) || p4_is_down(k) || p4_is_left(k) || p4_is_right(k) || p4_is_weapon(k);
}

static void p4_queue_push(const ceres_event_t *ev) {
    int next = (s_event_tail + 1) % CERES_P4_QUEUE_SIZE;
    if (next != s_event_head) {
        s_event_queue[s_event_tail] = *ev;
        s_event_tail = next;
    }
}

/* Audio streaming scratch buffer (mono synthesis before stereo fan-out)
 * single task: the one holding s_ceres_session (ceres_run()). */
static int16_t s_ceres_mono_buf[CERES_AUDIO_CHUNK_SAMPLES];

static void ceres_p4_audio_render(int16_t *stereo_buf, int samples, void *user) {
    (void)user;
    if (samples > CERES_AUDIO_CHUNK_SAMPLES) samples = CERES_AUDIO_CHUNK_SAMPLES;
    memset(s_ceres_mono_buf, 0, (size_t)samples * sizeof(int16_t));
    ceres_sound_render(s_ceres_mono_buf, samples);
    ceres_ambient_render(s_ceres_mono_buf, samples);
    for (int i = 0; i < samples; i++) {
        int16_t s = s_ceres_mono_buf[i];
        stereo_buf[i * 2]     = s;
        stereo_buf[i * 2 + 1] = s;
    }
}

static void p4_input_reset(void) {
    memset(s_held_keys, 0, sizeof(s_held_keys));
    s_event_head = 0;
    s_event_tail = 0;
}

static void cancel_opposite_directions(ceres_key_t key) {
    for (int i = 0; i < CERES_P4_MAX_HELD_KEYS; i++) {
        if (!s_held_keys[i].active) continue;
        bool cancel = false;
        if (p4_is_up(key) && p4_is_down(s_held_keys[i].key)) cancel = true;
        else if (p4_is_down(key) && p4_is_up(s_held_keys[i].key)) cancel = true;
        else if (p4_is_left(key) && p4_is_right(s_held_keys[i].key)) cancel = true;
        else if (p4_is_right(key) && p4_is_left(s_held_keys[i].key)) cancel = true;

        if (cancel) {
            ceres_event_t up_ev;
            memset(&up_ev, 0, sizeof(up_ev));
            up_ev.type = CERES_EVENT_KEY_UP;
            up_ev.key = s_held_keys[i].key;
            p4_queue_push(&up_ev);
            s_held_keys[i].active = false;
        }
    }
}

static int find_held_slot(ceres_key_t key) {
    for (int i = 0; i < CERES_P4_MAX_HELD_KEYS; i++) {
        if (!s_held_keys[i].active) continue;
        if (s_held_keys[i].key == key) return i;
        if (p4_is_up(key) && p4_is_up(s_held_keys[i].key)) return i;
        if (p4_is_down(key) && p4_is_down(s_held_keys[i].key)) return i;
        if (p4_is_left(key) && p4_is_left(s_held_keys[i].key)) return i;
        if (p4_is_right(key) && p4_is_right(s_held_keys[i].key)) return i;
        if (p4_is_weapon(key) && s_held_keys[i].key == key) return i;
    }
    return -1;
}

static int alloc_held_slot(void) {
    for (int i = 0; i < CERES_P4_MAX_HELD_KEYS; i++) {
        if (!s_held_keys[i].active) return i;
    }
    return -1;
}

#if defined(CONFIG_BOARD_VISIONFIVE2)
static ceres_key_t map_hid_usage(uint8_t usage) {
    switch (usage) {
        case 0x52: return CERES_KEY_UP;
        case 0x51: return CERES_KEY_DOWN;
        case 0x50: return CERES_KEY_LEFT;
        case 0x4F: return CERES_KEY_RIGHT;
        case 0x29: return CERES_KEY_ESCAPE;
        case 0x14: return CERES_KEY_Q;
        case 0x2C: return CERES_KEY_SPACE;
        case 0x28: return CERES_KEY_RETURN;
        case 0x1A: return CERES_KEY_W;
        case 0x04: return CERES_KEY_A;
        case 0x16: return CERES_KEY_S;
        case 0x07: return CERES_KEY_D;
        case 0x05: return CERES_KEY_B;
        case 0x0E: return CERES_KEY_K;
        case 0x13: return CERES_KEY_P;
        case 0x15: return CERES_KEY_R;
        case 0x19: return CERES_KEY_V;
        case 0x27: return CERES_KEY_0;
        case 0x1E: return CERES_KEY_1;
        case 0x1F: return CERES_KEY_2;
        case 0x20: return CERES_KEY_3;
        case 0x21: return CERES_KEY_4;
        case 0x22: return CERES_KEY_5;
        case 0x23: return CERES_KEY_6;
        case 0x24: return CERES_KEY_7;
        case 0x25: return CERES_KEY_8;
        case 0x26: return CERES_KEY_9;
        case 0x2D: return CERES_KEY_MINUS;
        case 0x2E: return CERES_KEY_PLUS;
        default:   return CERES_KEY_UNKNOWN;
    }
}
#endif

static ceres_key_t map_console_key(uint32_t raw_key) {
    switch (raw_key) {
        case KEY_UP:          return CERES_KEY_UP;
        case KEY_DOWN:        return CERES_KEY_DOWN;
        case KEY_LEFT:        return CERES_KEY_LEFT;
        case KEY_RIGHT:       return CERES_KEY_RIGHT;
        case 0x1B:            return CERES_KEY_ESCAPE;
        case 'q': case 'Q':   return CERES_KEY_Q;
        case ' ':             return CERES_KEY_SPACE;
        case '\r': case '\n': return CERES_KEY_RETURN;
        case 'w': case 'W':   return CERES_KEY_W;
        case 'a': case 'A':   return CERES_KEY_A;
        case 's': case 'S':   return CERES_KEY_S;
        case 'd': case 'D':   return CERES_KEY_D;
        case 'b': case 'B':   return CERES_KEY_B;
        case 'k': case 'K':   return CERES_KEY_K;
        case 'p': case 'P':   return CERES_KEY_P;
        case 'r': case 'R':   return CERES_KEY_R;
        case 'v': case 'V':   return CERES_KEY_V;
        case '0':             return CERES_KEY_0;
        case '1':             return CERES_KEY_1;
        case '2':             return CERES_KEY_2;
        case '3':             return CERES_KEY_3;
        case '4':             return CERES_KEY_4;
        case '5':             return CERES_KEY_5;
        case '6':             return CERES_KEY_6;
        case '7':             return CERES_KEY_7;
        case '8':             return CERES_KEY_8;
        case '9':             return CERES_KEY_9;
        case '-': case '_':   return CERES_KEY_MINUS;
        case '+': case '=':   return CERES_KEY_PLUS;
        default:              return CERES_KEY_UNKNOWN;
    }
}

bool ceres_platform_init(int width, int height, const char *title) {
    (void)width;
    (void)height;
    (void)title;

#if defined(CONFIG_BOARD_TAB5)
    s_scale = 2;
    s_width = CERES_PRESET_TAB5_W;   /* 1280 */
    s_height = CERES_PRESET_TAB5_H;  /* 720 */
    /* Ensure Tab5 is in landscape orientation */
    if (dsi_lcd_get_orientation() != 270) {
        dsi_lcd_set_orientation(270);
    }
#elif defined(CONFIG_BOARD_VISIONFIVE2)
    unsigned dw = 1920u, dh = 1080u;
    jh7110_dc8200_get_res(&dw, &dh);
    s_width = (int)dw;
    s_height = (int)dh;
    s_scale = (dw >= 3840u) ? 6 : (dw >= 2560u) ? 4 : 3; /* exact 640x360 @ 1080p, 1440p, 4K */
#else
    s_scale = 2;
    s_width = CERES_PRESET_LCD7B_W;  /* 1024 */
    s_height = CERES_PRESET_LCD7B_H; /* 600 */
#endif
    s_stride = (uint32_t)s_width;
    s_virtual_w = s_width / s_scale;
    s_virtual_h = s_height / s_scale;

    p4_input_reset();
    s_focused = s_shown = true;

    /* 1. Open or focus RGB565 true full-screen canvas "ceres" (no chrome/decorations) */
    uint8_t req[SCREEN_CTITLE_MAX + 3];
    req[0] = 'L';
    req[1] = SCREEN_LAYOUT_FULLSCREEN | 0x80u; /* RGB565 True Fullscreen Canvas */
    const char *cname = "ceres";
    size_t nl = strlen(cname);
    memcpy(req + 2, cname, nl);
    req[2 + nl] = '\0';
    uint8_t reply[SCREEN_REPLY_LEN];
    (void)console_canvas(req, 3 + (uint32_t)nl, reply);
    console_set_active_win_type(RIBBON_WIN_CANVAS);
    s_active = true;

    /* 2. Retrieve canvas backing buffer and slot ID */
    s_cid = lcdterm_get_canvas565_cid_by_name("ceres");
    s_fb = lcdterm_get_canvas565_by_name("ceres", &s_stride, &s_width, &s_height);
    if (!s_fb) {
        s_cid = 0;
        s_fb = lcdterm_get_canvas565_backing(0, &s_stride, &s_width, &s_height);
    }

    uint32_t bytes = (uint32_t)s_width * s_height * sizeof(uint16_t);
    uint32_t pages = (bytes + 4095u) / 4096u;

    if (!s_fb) {
        s_fb_pages = pages;
        s_fb = (uint16_t *)palloc_pages_bulk(s_fb_pages);
        s_allocated_fb = (s_fb != NULL);
        s_stride = (uint32_t)s_width;
    }

    if (!s_fb) {
        printk("[ceres] Failed to allocate or acquire RGB565 framebuffer in PSRAM\n");
        return false;
    }
    s_canvas_fb_original = s_fb;

    /* 3. Allocate secondary off-screen render buffer in PSRAM */
    uint32_t render_bytes = (uint32_t)s_virtual_w * s_virtual_h * sizeof(uint16_t);
    s_render_pages = (render_bytes + 4095u) / 4096u;
    s_render_fb = (uint16_t *)palloc_pages_bulk(s_render_pages);
    s_render_fb_original = s_render_fb;
    if (!s_render_fb) {
        printk("[ceres] Warning: secondary buffer allocation failed, using single buffer\n");
        s_render_fb = s_fb;
        s_render_fb_original = NULL;
        s_scale = 1;
        s_virtual_w = s_width;
        s_virtual_h = s_height;
    }

    /* 4. Clear both framebuffers to black */
    memset(s_fb, 0, (size_t)s_stride * s_height * sizeof(uint16_t));
    ceres_cache_wb(s_fb, (size_t)s_stride * s_height * sizeof(uint16_t));
    ceres_cache_inv(s_fb, (size_t)s_stride * s_height * sizeof(uint16_t));
    if (s_render_fb != s_fb) {
        memset(s_render_fb, 0, (size_t)s_virtual_w * s_virtual_h * sizeof(uint16_t));
        ceres_cache_wb(s_render_fb, (size_t)s_virtual_w * s_virtual_h * sizeof(uint16_t));
    }
    if (s_cid >= 0) {
        console_lock();
        console_frame_lock();
        lcdterm_set_canvas565_geometry((uint8_t)s_cid, s_fb, (uint32_t)s_virtual_w,
                                       (uint16_t)s_virtual_w, (uint16_t)s_virtual_h);
        console_frame_unlock();
        console_unlock();
    }

    printk("[ceres] Bare-metal platform initialized: %dx%d (virtual %dx%d, scale=%d) fb=%p render=%p cid=%d\n",
           s_width, s_height, s_virtual_w, s_virtual_h, s_scale, (void *)s_fb, (void *)s_render_fb, s_cid);

    /* 5. Initialize audio subsystem & start non-blocking streaming */
    ceres_sound_init();
    ceres_ambient_init();
    ceres_audio_start(ceres_p4_audio_render);
    ceres_raw_kbd_mode(true);

    return true;
}

void ceres_platform_shutdown(void) {
    if (!s_active) return;
    s_active = false;

    /* Stop the audio stream and mute the amplifier, unless another game
     * has taken the sound over meanwhile */
    ceres_raw_kbd_mode(false);
    ceres_audio_release(ceres_p4_audio_render);

    p4_input_reset();
    while (console_has_char()) (void)keyseq_read_console();

    /* Restore text terminal */
    uint8_t req[SCREEN_CTITLE_MAX + 3];
    req[0] = 'L';
    req[1] = SCREEN_LAYOUT_TEXT;
    const char *cname = "ceres";
    size_t nl = strlen(cname);
    memcpy(req + 2, cname, nl);
    req[2 + nl] = '\0';
    uint8_t reply[SCREEN_REPLY_LEN];
    (void)console_canvas(req, 3 + (uint32_t)nl, reply);
    console_set_active_win_type(RIBBON_WIN_TERM);

    if (s_cid >= 0 && s_canvas_fb_original) {
        console_lock();
        console_frame_lock();
        lcdterm_set_canvas565_geometry((uint8_t)s_cid, s_canvas_fb_original,
                                       (uint32_t)s_width, (uint16_t)s_width, (uint16_t)s_height);
        console_frame_unlock();
        console_unlock();
    }

    if (s_render_fb_original && s_render_fb_original != s_canvas_fb_original && s_render_pages > 0) {
        palloc_free(s_render_fb_original, s_render_pages);
        s_render_fb_original = NULL;
        s_render_fb = NULL;
        s_render_pages = 0;
    }

    if (s_allocated_fb && s_canvas_fb_original && s_fb_pages > 0) {
        palloc_free(s_canvas_fb_original, s_fb_pages);
        s_canvas_fb_original = NULL;
        s_fb = NULL;
        s_allocated_fb = false;
        s_fb_pages = 0;
    }

    lcdterm_repaint();
    lcdterm_sync_post();
    if (lcdterm_is_double_buffered()) {
        lcdterm_sync_post();
    }
}

int ceres_platform_get_width(void) {
    return s_virtual_w;
}

int ceres_platform_get_height(void) {
    return s_virtual_h;
}

uint32_t ceres_platform_get_ticks_ms(void) {
    return (uint32_t)time_get_ms();
}

uint32_t ceres_platform_get_ticks_us(void) {
    return (uint32_t)time_get_us();
}

void ceres_platform_delay_ms(uint32_t ms) {
    task_sleep_ms(ms);
}

uint16_t* ceres_platform_get_framebuffer(int *stride_pixels) {
    if (stride_pixels) *stride_pixels = s_virtual_w;
    return s_render_fb ? s_render_fb : s_fb;
}

void ceres_platform_present(void) {
    if (!s_render_fb) return;

    /* Write back rendered virtual frame and swap front/back canvas pointers */
    if (s_render_fb != s_fb && s_cid >= 0) {
        ceres_cache_wb(s_render_fb, (size_t)s_virtual_w * s_virtual_h * sizeof(uint16_t));
        console_lock();
        console_frame_lock();
        uint16_t *tmp = s_fb;
        s_fb = s_render_fb;
        s_render_fb = tmp;
        lcdterm_set_canvas565_geometry((uint8_t)s_cid, s_fb, (uint32_t)s_virtual_w,
                                       (uint16_t)s_virtual_w, (uint16_t)s_virtual_h);
        ceres_notify_dirty();
        console_frame_unlock();
        console_unlock();
    } else {
        ceres_cache_wb(s_render_fb, (size_t)s_virtual_w * s_virtual_h * sizeof(uint16_t));
        ceres_notify_dirty();
    }

    /* Refill audio stream buffer non-blockingly (~16.6ms frame cadence) */
    ceres_audio_pump();
}

void ceres_platform_set_volume(int percent) {
    ceres_audio_set_vol(percent);
}

bool ceres_platform_poll_event(ceres_event_t *ev) {
    if (!ev) return false;

#if defined(CONFIG_BOARD_VISIONFIVE2)
    /* 0. Native USB HID raw make/break events (zero typematic lag for arcade controls) */
    uint32_t raw_ev = 0;
    while (xhci_kbd_pop_raw_event(&raw_ev)) {
        ceres_key_t key = map_hid_usage((uint8_t)USBKBD_EV_USAGE(raw_ev));
        if (key == CERES_KEY_UNKNOWN) continue;
        memset(ev, 0, sizeof(*ev));
        ev->type = (raw_ev & USBKBD_EV_MAKE) ? CERES_EVENT_KEY_DOWN : CERES_EVENT_KEY_UP;
        ev->key = key;
        ev->mods = (USBKBD_EV_MODS(raw_ev) & 0x22u) ? CERES_MOD_SHIFT : 0;
        return true;
    }
#endif

    /* 1. Drain synthesized events from queue (e.g. key-up before opposite direction down) */
    if (s_event_head != s_event_tail) {
        *ev = s_event_queue[s_event_head];
        s_event_head = (s_event_head + 1) % CERES_P4_QUEUE_SIZE;
        return true;
    }

    /* 2. Check for expired autorelease hold timers */
    uint32_t now = ceres_platform_get_ticks_ms();
    for (int i = 0; i < CERES_P4_MAX_HELD_KEYS; i++) {
        if (s_held_keys[i].active && now >= s_held_keys[i].release_at_ms) {
            s_held_keys[i].active = false;
            memset(ev, 0, sizeof(*ev));
            ev->type = CERES_EVENT_KEY_UP;
            ev->key = s_held_keys[i].key;
            return true;
        }
    }

    /* 3. Read incoming console keystrokes */
    if (console_canvas_has_key() || console_has_char()) {
        key_event_t ke = console_canvas_has_key() ? keyseq_read_canvas() : keyseq_read_console();
        ceres_key_t key = map_console_key(ke.key);
        if (key == CERES_KEY_UNKNOWN) return false;

        uint8_t mods = (ke.mods & KMOD_SHIFT) ? CERES_MOD_SHIFT : 0;
        if (ke.key >= 'A' && ke.key <= 'Z') mods = CERES_MOD_SHIFT;

        if (p4_is_holdable(key)) {
            cancel_opposite_directions(key);

            int slot = find_held_slot(key);
            if (slot >= 0) {
                uint32_t timeout = p4_is_weapon(key) ? CERES_P4_WEAPON_TIMEOUT_MS : CERES_P4_MOVE_REPEAT_MS;
                uint32_t new_rel = now + timeout;
                if (new_rel > s_held_keys[slot].release_at_ms) {
                    s_held_keys[slot].release_at_ms = new_rel;
                }
                s_held_keys[slot].key = key;
            } else {
                int free_slot = alloc_held_slot();
                if (free_slot >= 0) {
                    uint32_t timeout = p4_is_weapon(key) ? CERES_P4_WEAPON_TIMEOUT_MS : CERES_P4_MOVE_INITIAL_MS;
                    s_held_keys[free_slot].active = true;
                    s_held_keys[free_slot].key = key;
                    s_held_keys[free_slot].release_at_ms = now + timeout;
                }
            }
        }

        ceres_event_t down_ev;
        memset(&down_ev, 0, sizeof(down_ev));
        down_ev.type = CERES_EVENT_KEY_DOWN;
        down_ev.key = key;
        down_ev.mods = mods;

        if (s_event_head != s_event_tail) {
            p4_queue_push(&down_ev);
            *ev = s_event_queue[s_event_head];
            s_event_head = (s_event_head + 1) % CERES_P4_QUEUE_SIZE;
            return true;
        } else {
            *ev = down_ev;
            return true;
        }
    }

    return false;
}

void ceres_platform_log(const char *fmt, ...) {
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    cprintf("%s", line);
}

static int ceres_run_claimed(const char *args);

int ceres_run(const char *args) {
    if (!session_claim(&s_ceres_session, "ceres")) return -1;
    int rc = ceres_run_claimed(args);
    session_release(&s_ceres_session);
    return rc;
}

static int ceres_run_claimed(const char *args) {
    int max_frames = 0;
    if (args && *args) {
        const char *p = args;
        while (*p == ' ') p++;
        if (strncmp(p, "--frames=", 9) == 0) p += 9;
        int val = 0;
        while (*p >= '0' && *p <= '9') {
            val = val * 10 + (*p - '0');
            p++;
        }
        max_frames = val;
    }

    p4_input_reset();
    if (!ceres_platform_init(0, 0, "Ceres Alpha")) {
        ceres_platform_shutdown();
        cprintf("ceres: failed to initialize bare-metal platform\n");
        return -1;
    }

    int w = ceres_platform_get_width();
    int h = ceres_platform_get_height();

    if (!ceres_game_init(&s_p4_game, w, h)) {
        cprintf("ceres: failed to initialize game engine\n");
        ceres_platform_shutdown();
        return -1;
    }

    uint32_t last_time = ceres_platform_get_ticks_ms();
    bool paused = false;

    while (s_p4_game.running) {
        if (console_interrupt_requested() || ceres_window_closed()) break;
        if (max_frames > 0 && s_p4_game.frame_count >= (uint32_t)max_frames) break;

        /* In the background: paused until the window has the focus again,
         * then on from where it was (no jump by the time away). The sound
         * stream stops with it, as moonbase's: an unrefilled DMA ring
         * replays its last second. */
        if (s_cid >= 0 && !(s_focused && s_shown)) {
            if (!paused) { ceres_raw_kbd_mode(false); ceres_audio_release(ceres_p4_audio_render); paused = true; }
            ceres_platform_delay_ms(50);
            last_time = ceres_platform_get_ticks_ms();
            continue;
        }
        if (paused) { ceres_raw_kbd_mode(true); ceres_audio_start(ceres_p4_audio_render); paused = false; }

        uint32_t now = ceres_platform_get_ticks_ms();
        uint32_t delta = now - last_time;
        if (delta < 1) delta = 1;
        last_time = now;

        ceres_event_t ev;
        while (ceres_platform_poll_event(&ev)) {
            ceres_game_handle_event(&s_p4_game, &ev);
        }

        ceres_game_update(&s_p4_game, delta);

        /* Pump audio continuously before and after rendering passes */
        ceres_audio_pump();

        int stride = 0;
        uint16_t *fb = ceres_platform_get_framebuffer(&stride);
        if (fb) {
            ceres_game_render(&s_p4_game, fb, w, h, stride);
            ceres_audio_pump();
            ceres_platform_present();
        }
        ceres_audio_pump();

        /* 60 FPS frame delay (~16.6 ms) */
        uint32_t spent = ceres_platform_get_ticks_ms() - now;
        ceres_platform_delay_ms(spent >= CERES_FRAME_TIME_MS ? 1 : CERES_FRAME_TIME_MS - spent);
    }

    ceres_platform_shutdown();
    if (max_frames > 0) {
        cprintf("ceres: completed %u frames (%u FPS avg), score=%u, hi=%u\n",
                s_p4_game.frame_count, s_p4_game.fps, s_p4_game.player.score, s_p4_game.player.hi_score);
    }
    return 0;
}

#else

/* Stub for non-ESP32-P4 / non-VisionFive 2 targets */
int ceres_run(const char *args) {
    (void)args;
    cprintf("ceres: requires ESP32-P4 or VisionFive 2 target with RGB565 display.\n");
    return -1;
}

#endif
