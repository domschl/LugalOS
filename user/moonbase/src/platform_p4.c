/* user/moonbase/src/platform_p4.c — Bare-Metal LugalOS HAL for ESP32-P4
 *
 * Implements moon_platform.h on ESP32-P4 (LCD-7B and Tab5 presets).
 * Connects directly to the LugalOS RGB565 PSRAM canvas buffer (buf565),
 * receives native touch events from GT911/ST7121 with gesture suppression,
 * and handles presentation via cache writeback and hardware double-buffering.
 */

#include "moon_platform.h"
#include "moon_config.h"
#include "moon_game.h"
#include "moon_ambient.h"
#include "moonbase.h"
#include "moon_bench.h"
#include "moon_sprites.h"

#include "lugalos_config.h"
#include "kernel/lock.h"
#if defined(CONFIG_BOARD_ESP32P4)
#include "arch/esp32p4_intr.h"
#include "drivers/audio_esp32p4.h"
#include "drivers/dsi_esp32p4.h"
#include "drivers/ppa_esp32p4.h"
#elif defined(CONFIG_BOARD_VISIONFIVE2)
#include "drivers/audio_jh7110.h"
#include "drivers/dc8200_jh7110.h"
#endif
#include "drivers/lcdterm.h"
#include "drivers/ribbon.h"
#include "drivers/touch.h"
#include "drivers/screen.h"
#include "kernel/console.h"
#include "kernel/keyseq.h"
#include "kernel/palloc.h"
#include "kernel/printk.h"
#include "kernel/random.h"
#include "kernel/sched.h"
#include "kernel/time.h"
#include "kernel/event.h"

#include <stdarg.h>
#include <string.h>

#if defined(CONFIG_BOARD_ESP32P4) || defined(CONFIG_BOARD_VISIONFIVE2)

#if defined(CONFIG_BOARD_ESP32P4)
#define MOON_AUDIO_CHUNK_SAMPLES AUDIO_P4_CHUNK_SAMPLES
static inline void moon_cache_wb(const void *p, size_t len) { esp32p4_extmem_writeback((uintptr_t)p, len); }
static inline void moon_cache_inv(const void *p, size_t len) { esp32p4_extmem_invalidate((uintptr_t)p, len); }
static inline void moon_notify_dirty(int y0, int y1) { (void)y0; (void)y1; lcdterm_damage(); }
static inline void moon_audio_start(void (*fn)(int16_t *, int, void *)) { audio_p4_start(fn, NULL); }
static inline void moon_audio_pump(void) { audio_p4_pump(); }
static inline void moon_audio_release(void (*fn)(int16_t *, int, void *)) { audio_p4_release(fn); }
static inline void moon_audio_set_vol(int pct) { audio_p4_set_volume(pct); }
#else
#define MOON_AUDIO_CHUNK_SAMPLES AUDIO_JH7110_CHUNK_SAMPLES
static inline void moon_cache_wb(const void *p, size_t len) { (void)p; (void)len; }
static inline void moon_cache_inv(const void *p, size_t len) { (void)p; (void)len; }
static inline void moon_notify_dirty(int y0, int y1) { jh7110_dc8200_canvas565_dirty(y0, y1); lcdterm_damage(); }
static inline void moon_audio_start(void (*fn)(int16_t *, int, void *)) { audio_jh7110_start(fn, NULL, MOON_AMBIENT_SAMPLE_RATE); }
static inline void moon_audio_pump(void) { audio_jh7110_pump(); }
static inline void moon_audio_release(void (*fn)(int16_t *, int, void *)) { audio_jh7110_release(fn); }
static inline void moon_audio_set_vol(int pct) { audio_jh7110_set_volume(pct); }
#endif

/* 35 KB game state in PSRAM, zero SRAM footprint.
 * single task: the one holding s_moon_session (moonbase_run()). */
static moon_game_t s_p4_game BULK_BSS;

/* One game at a time: its state, the textures and the blitter's caches are
 * statics, and a second terminal starting `moonbase` would share them.
 * accepted: a session_claim_t is claimed and released atomically by itself. */
static session_claim_t s_moon_session;

/* The display geometry and buffers below: single task: the moonbase session
 * holder, which sets them in moon_platform_init() and clears them in
 * moon_platform_shutdown(). Touch reaches the game as its window's events
 * (kernel/event.h), read by the same task. */

#if defined(CONFIG_BOARD_TAB5)
static int       s_scale = 2;         /* accepted: see above. 2x HiDPI integer scale for 5" 294 DPI display (640x360 -> 1280x720) */
#else
static int       s_scale = 1;         /* accepted: see above. 1x native for 7" 170 DPI display */
#endif

static int       s_width = 1024;   /* single task: the session holder */
static int       s_height = 600;   /* single task: the session holder */
static uint32_t  s_stride = 1024;   /* single task: the session holder */
static int       s_virtual_w = 1024;   /* single task: the session holder */
static int       s_virtual_h = 600;   /* single task: the session holder */
static uint16_t *s_fb = NULL;                 /* single task: the session holder.  Canvas slot buffer (visible to compositor) */
static uint16_t *s_render_fb = NULL;          /* single task: the session holder.  Off-screen render buffer (drawn by game) */
static uint16_t *s_canvas_fb_original = NULL; /* single task: the session holder.  Original canvas slot backing buffer */
static uint16_t *s_render_fb_original = NULL; /* single task: the session holder.  Original palloc buffer for safe freeing */
static int       s_cid = -1;   /* single task: the session holder */
/* The window's focus and whether it shows (kernel/event.h): the game runs
 * while it has both. It opens its window full-screen, focused. */
static bool      s_focused = true;   /* single task: the session holder */
static bool      s_shown = true;     /* single task: the session holder */

/* A focus or visibility event noted; false for any other. */
static bool moon_note_state(const win_event_t *wev) {
    switch (wev->type) {
    case WIN_EV_FOCUS_GAINED: s_focused = true; return true;
    case WIN_EV_FOCUS_LOST:   s_focused = false; return true;
    case WIN_EV_RESUME:       s_shown = true; return true;
    case WIN_EV_SUSPEND:      s_shown = false; return true;
    default:                  return false;
    }
}
static bool      s_allocated_fb = false;   /* single task: the session holder */
static void       *s_tile_cache = NULL;     /* single task: the session holder.  baked terrain tops (moon_tile_cache_attach) */
static uint32_t   s_tile_cache_pages = 0;   /* single task: the session holder */
static bool      s_active = false;   /* single task: the moonbase command; between init and shutdown */
static uint32_t  s_fb_pages = 0;
static int       s_last_vx, s_last_vy;   /* single task: the session holder; the last touch point, in game pixels */
static uint32_t  s_render_pages = 0;


/* Audio streaming scratch buffer (mono synthesis before stereo fan-out)
 * single task: the one holding s_moon_session (moonbase_run()). */
static int16_t s_moon_mono_buf[MOON_AUDIO_CHUNK_SAMPLES];

static void moon_p4_audio_render(int16_t *stereo_buf, int samples, void *user) {
    (void)user;
    if (samples > MOON_AUDIO_CHUNK_SAMPLES) samples = MOON_AUDIO_CHUNK_SAMPLES;
    memset(s_moon_mono_buf, 0, (size_t)samples * sizeof(int16_t));
    moon_ambient_render(s_moon_mono_buf, samples);
    for (int i = 0; i < samples; i++) {
        int16_t s = s_moon_mono_buf[i];
        stereo_buf[i * 2]     = s;
        stereo_buf[i * 2 + 1] = s;
    }
}

bool moon_platform_init(int width, int height, const char *title) {
    (void)width;
    (void)height;
    (void)title;

    if (!moon_assets_load()) {
        return false;
    }

#if defined(CONFIG_BOARD_TAB5)
    s_scale = 2;
    s_width = MOON_PRESET_TAB5_W;   /* 1280 */
    s_height = MOON_PRESET_TAB5_H;  /* 720 */
    /* Ensure Tab5 is in landscape orientation */
    if (dsi_lcd_get_orientation() != 270) {
        dsi_lcd_set_orientation(270);
    }
#elif defined(CONFIG_BOARD_VISIONFIVE2)
    unsigned dw = 1920u, dh = 1080u;
    jh7110_dc8200_get_res(&dw, &dh);
    s_width = (int)dw;
    s_height = (int)dh;
    s_scale = (dw >= 3840u) ? 4 : 2; /* 960x540 @ 2x/4x (1080p/4K), 1280x720 @ 2x (1440p) */
#else
    s_scale = 1;
    s_width = MOON_PRESET_LCD7B_W;  /* 1024 */
    s_height = MOON_PRESET_LCD7B_H; /* 600 */
#endif
    s_stride = (uint32_t)s_width;
    s_virtual_w = s_width / s_scale;
    s_virtual_h = s_height / s_scale;

    /* 1. Open or focus RGB565 true full-screen canvas "moonbase" (no chrome/decorations) */
    uint8_t req[SCREEN_CTITLE_MAX + 3];
    req[0] = 'L';
    req[1] = SCREEN_LAYOUT_FULLSCREEN | 0x80u; /* RGB565 True Fullscreen Canvas */
    const char *cname = "moonbase";
    size_t nl = strlen(cname);
    memcpy(req + 2, cname, nl);
    req[2 + nl] = '\0';
    uint8_t reply[SCREEN_REPLY_LEN];
    (void)console_canvas(req, 3 + (uint32_t)nl, reply);
    console_set_active_win_type(RIBBON_WIN_CANVAS);
    s_active = true; /* the terminal has lost its screen: from here on a failure must run the teardown */

    /* 2. Retrieve canvas backing buffer and slot ID */
    s_cid = lcdterm_get_canvas565_cid_by_name("moonbase");
    s_fb = lcdterm_get_canvas565_by_name("moonbase", &s_stride, &s_width, &s_height);
    if (!s_fb) {
        /* Fallback: try slot 0 */
        s_cid = 0;
        s_fb = lcdterm_get_canvas565_backing(0, &s_stride, &s_width, &s_height);
    }

    uint32_t bytes = (uint32_t)s_width * s_height * sizeof(uint16_t);
    uint32_t pages = (bytes + 4095u) / 4096u;

    if (!s_fb) {
        /* Direct PSRAM allocation fallback */
        s_fb_pages = pages;
        s_fb = (uint16_t *)palloc_pages_bulk(s_fb_pages);
        s_allocated_fb = (s_fb != NULL);
        s_stride = (uint32_t)s_width;
    }

    if (!s_fb) {
        printk("[moonbase] Failed to allocate or acquire RGB565 framebuffer in PSRAM\n");
        return false;
    }
    s_canvas_fb_original = s_fb;

    /* Allocate secondary off-screen render buffer in PSRAM */
    uint32_t render_bytes = (uint32_t)s_virtual_w * s_virtual_h * sizeof(uint16_t);
    s_render_pages = (render_bytes + 4095u) / 4096u;
    s_render_fb = (uint16_t *)palloc_pages_bulk(s_render_pages);
    s_render_fb_original = s_render_fb;
    if (!s_render_fb) {
        printk("[moonbase] Warning: failed to allocate secondary buffer, using single-buffered rendering\n");
        s_render_fb = s_fb;
        s_render_fb_original = NULL;
        s_scale = 1;
        s_virtual_w = s_width;
        s_virtual_h = s_height;
    }

    /* Clear both framebuffers to black */
    memset(s_fb, 0, (size_t)s_stride * s_height * sizeof(uint16_t));
    moon_cache_wb(s_fb, (size_t)s_stride * s_height * sizeof(uint16_t));
    moon_cache_inv(s_fb, (size_t)s_stride * s_height * sizeof(uint16_t));
    if (s_render_fb != s_fb) {
        memset(s_render_fb, 0, (size_t)s_virtual_w * s_virtual_h * sizeof(uint16_t));
        moon_cache_wb(s_render_fb, (size_t)s_virtual_w * s_virtual_h * sizeof(uint16_t));
    }
    if (s_cid >= 0) {
        console_lock();
        console_frame_lock();
        lcdterm_set_canvas565_geometry((uint8_t)s_cid, s_fb, (uint32_t)s_virtual_w,
                                       (uint16_t)s_virtual_w, (uint16_t)s_virtual_h);
        console_frame_unlock();
        console_unlock();
    }

    /* Baked terrain tops: about 8.7 MB of PSRAM, a lot faster than sampling every pixel */
    s_tile_cache_pages = (uint32_t)((moon_tile_cache_bytes() + 4095u) / 4096u);
    s_tile_cache = palloc_pages_bulk(s_tile_cache_pages);
    if (s_tile_cache) moon_tile_cache_attach(s_tile_cache);
    else printk("[moonbase] No PSRAM for the tile cache: terrain is sampled per pixel (slow)\n");

    /* The raw touch stream of the game's window while it has the focus (no
     * ribbon gestures over the map; a swipe in from the edge still leaves). */
    s_focused = s_shown = true;
    if (s_cid >= 0) window_claim(s_cid, WIN_CLAIM_POINTER);

    /* Initialize ambient space synthesizer & start audio streaming */
    moon_ambient_init();
    moon_audio_start(moon_p4_audio_render);

    printk("[moonbase] Bare-metal platform initialized: %dx%d (virtual %dx%d, scale=%d, stride=%lu) at %p (render_fb=%p, cid=%d)\n",
           s_width, s_height, s_virtual_w, s_virtual_h, s_scale, (unsigned long)s_stride, (void *)s_fb, (void *)s_render_fb, s_cid);
    return true;
}

/* Teardown order: stop the input sources first (the touch hook writes to the event
 * queue and the console still holds key bytes), then give the terminal its canvas
 * back, and only then free the buffers the canvas pointed at. Safe to call twice. */
void moon_platform_shutdown(void) {
    if (!s_active) {
        moon_assets_unload();
        return;
    }
    s_active = false;

    /* Stop the audio stream and mute the amplifier, unless another game
     * has taken the sound over meanwhile */
    moon_audio_release(moon_p4_audio_render);

    if (s_cid >= 0) window_claim(s_cid, 0);  /* the pointer back to the window manager */
    while (console_has_char()) (void)keyseq_read_console();

    moon_tile_cache_attach(NULL);
    if (s_tile_cache) {
        palloc_free(s_tile_cache, s_tile_cache_pages);
        s_tile_cache = NULL;
        s_tile_cache_pages = 0;
    }

    /* Close canvas and return to text terminal */
    uint8_t req[SCREEN_CTITLE_MAX + 3];
    req[0] = 'L';
    req[1] = SCREEN_LAYOUT_TEXT;
    const char *cname = "moonbase";
    size_t nl = strlen(cname);
    memcpy(req + 2, cname, nl);
    req[2 + nl] = '\0';
    uint8_t reply[SCREEN_REPLY_LEN];
    (void)console_canvas(req, 3 + (uint32_t)nl, reply);
    console_set_active_win_type(RIBBON_WIN_TERM);

    /* Restore original canvas backing pointer and full resolution if double-buffering swapped backing */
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

    /* Force full terminal repaint and hardware VSYNC scanout flip to purge residual game graphics */
    lcdterm_repaint();
    lcdterm_sync_post();
    if (lcdterm_is_double_buffered()) {
        lcdterm_sync_post();
    }
    moon_assets_unload();
}

int moon_platform_get_width(void) {
    return s_virtual_w;
}

int moon_platform_get_height(void) {
    return s_virtual_h;
}

uint32_t moon_platform_get_ticks_ms(void) {
    return (uint32_t)time_get_ms();
}

uint32_t moon_platform_get_ticks_us(void) {
    return (uint32_t)time_get_us();
}

void moon_platform_delay_ms(uint32_t ms) {
    task_sleep_ms(ms);
}

uint16_t* moon_platform_get_framebuffer(int *stride_pixels) {
    if (stride_pixels) *stride_pixels = s_virtual_w;
    return s_render_fb ? s_render_fb : s_fb;
}

#if defined(CONFIG_BOARD_ESP32P4)
/* 2x pixel doubling of virtual rows [y0, y1) of the 640x360 frame into the 1280x720 canvas, and
 * the cache write-back of destination. Rows are independent, so a partial update costs its rows only. */
static void upscale_rows(int y0, int y1) {
    if (y0 < 0) y0 = 0;
    if (y1 > s_virtual_h) y1 = s_virtual_h;
    if (y0 >= y1) return;
    if (ppa_srm_rgb565(s_render_fb, (uint32_t)s_virtual_w, (uint32_t)s_virtual_h,
                       0u, (uint32_t)y0, (uint32_t)s_virtual_w, (uint32_t)(y1 - y0),
                       s_fb, s_stride, (uint32_t)s_height,
                       0u, (uint32_t)(y0 * 2),
                       2u, 0u, 2u, 0u,
                       0u, true, false)) {
        return;
    }
    for (int y = y0; y < y1; y++) {
        const uint32_t *src_row32 = (const uint32_t *)(s_render_fb + (size_t)y * s_virtual_w);
        uint32_t *dst0 = (uint32_t *)(s_fb + ((size_t)y * 2) * s_stride);
        uint32_t *dst1 = (uint32_t *)(s_fb + ((size_t)y * 2 + 1) * s_stride);
        int half_w = s_virtual_w / 2;
        for (int i = 0; i < half_w; i++) {
            uint32_t p2 = src_row32[i];
            uint32_t p0 = (uint16_t)p2;
            uint32_t p1 = p2 >> 16;
            uint32_t w0 = (p0 << 16) | p0;
            uint32_t w1 = (p1 << 16) | p1;
            dst0[2 * i] = w0;
            dst0[2 * i + 1] = w1;
            dst1[2 * i] = w0;
            dst1[2 * i + 1] = w1;
        }
    }
    esp32p4_extmem_writeback((uintptr_t)(s_fb + (size_t)y0 * 2 * s_stride),
                             (size_t)(y1 - y0) * 2 * s_stride * sizeof(uint16_t));
}
#endif

void moon_platform_present(void) {
    if (!s_render_fb) return;

    moon_platform_pump_audio();

    /* Write back the rendered virtual frame and swap front/back canvas pointers.
     * On Tab5 (s_scale == 2), the display compositor's PPA SRM pass scales the
     * 640x360 canvas by 2x and rotates it 90 deg CCW into fb_back() in a single
     * hardware DMA operation; only fall back to upscale_rows() if no canvas slot. */
    if (s_render_fb != s_fb && s_cid >= 0) {
        moon_cache_wb(s_render_fb, (size_t)s_virtual_w * s_virtual_h * sizeof(uint16_t));
        console_lock();
        console_frame_lock();
        uint16_t *tmp = s_fb;
        s_fb = s_render_fb;
        s_render_fb = tmp;
        lcdterm_set_canvas565_geometry((uint8_t)s_cid, s_fb, (uint32_t)s_virtual_w,
                                       (uint16_t)s_virtual_w, (uint16_t)s_virtual_h);
        moon_notify_dirty(0, s_virtual_h);
        console_frame_unlock();
        console_unlock();
#if defined(CONFIG_BOARD_ESP32P4)
    } else if (s_scale == 2 && s_fb && s_render_fb && s_render_fb != s_fb) {
        upscale_rows(0, s_virtual_h);
        lcdterm_damage();
#endif
    } else {
        moon_cache_wb(s_render_fb, (size_t)s_virtual_w * s_virtual_h * sizeof(uint16_t));
        moon_notify_dirty(0, s_virtual_h);
    }

    /* Refill circular audio DMA buffer non-blockingly (~16.6ms frame cadence) */
    moon_platform_pump_audio();
}

void moon_platform_pump_audio(void) {
    moon_audio_pump();
}

void moon_platform_set_volume(int percent) {
    moon_audio_set_vol(percent);
}

/* The buffer currently on screen (after the front/back swap in moon_platform_present). */
uint16_t* moon_platform_get_display_framebuffer(int *stride_pixels) {
    if (stride_pixels) *stride_pixels = s_virtual_w;
    return s_fb;
}

void moon_platform_present_rows(int y0, int y1) {
    if (s_fb) {
        if (y0 < 0) y0 = 0;
        if (y1 > s_virtual_h) y1 = s_virtual_h;
        if (y0 < y1) {
            moon_cache_wb(s_fb + (size_t)y0 * s_virtual_w,
                          (size_t)(y1 - y0) * s_virtual_w * sizeof(uint16_t));
        }
    }
    moon_notify_dirty(y0, y1);
}

bool moon_platform_poll_event(moon_event_t *ev) {
    /* 1. The window's events: the close box, and the claimed touch stream
     * in content (= screen) pixels, scaled to the game's virtual ones. */
    win_event_t wev;
    while (s_cid >= 0 && window_poll(s_cid, &wev)) {
        if (moon_note_state(&wev)) continue;
        memset(ev, 0, sizeof(*ev));
        if (wev.type == WIN_EV_CLOSE_REQUEST) {
            ev->type = MOON_EVENT_QUIT;
            return true;
        }
        if (wev.type == WIN_EV_SCROLL && (wev.flags & WIN_EVF_WHEEL)) {
            ev->type = MOON_EVENT_SCROLL;                /* a mouse wheel, as SDL's: notches */
            ev->wheel_y = wev.dy;
            return true;
        }
        if (wev.type != WIN_EV_POINTER_DOWN && wev.type != WIN_EV_POINTER_MOVE && wev.type != WIN_EV_POINTER_UP)
            continue;
        ev->type = wev.type == WIN_EV_POINTER_DOWN ? MOON_EVENT_POINTER_DOWN :
                   wev.type == WIN_EV_POINTER_MOVE ? MOON_EVENT_POINTER_MOVE : MOON_EVENT_POINTER_UP;
        ev->x = wev.x / s_scale;
        ev->y = wev.y / s_scale;
        /* Motion in the game's pixels from the last point, not each event's
         * own scaled: at 2x a one-pixel move would be lost. */
        if (wev.type == WIN_EV_POINTER_DOWN) { s_last_vx = ev->x; s_last_vy = ev->y; }
        ev->dx = ev->x - s_last_vx;
        ev->dy = ev->y - s_last_vy;
        s_last_vx = ev->x;
        s_last_vy = ev->y;
        /* SDL's numbers, which the game was written for: 1 left, 2 middle, 3 right */
        ev->button = wev.button == 2 ? 3 : wev.button == 3 ? 2 : wev.button;
        ev->touch = (wev.flags & WIN_EVF_MOUSE) ? 0 : 1;
        return true;
    }

    if (s_cid >= 0 && !(s_focused && s_shown)) {
        return false;
    }

    /* 2. Keyboard events via kernel keyseq decoder (VT escape sequences, arrow keys, etc.) */
    if (console_canvas_has_key() || console_has_char()) {
        key_event_t ke = console_canvas_has_key() ? keyseq_read_canvas() : keyseq_read_console();
        memset(ev, 0, sizeof(*ev));
        ev->type = MOON_EVENT_KEY_DOWN;
        ev->mods = (ke.mods & KMOD_SHIFT) ? MOON_MOD_SHIFT : 0;
        if (ke.key >= 'A' && ke.key <= 'Z') ev->mods = MOON_MOD_SHIFT; /* capital letter = Shift */
        switch (ke.key) {
            case KEY_UP:
                ev->key = MOON_KEY_UP;
                return true;
            case KEY_DOWN:
                ev->key = MOON_KEY_DOWN;
                return true;
            case KEY_LEFT:
                ev->key = MOON_KEY_LEFT;
                return true;
            case KEY_RIGHT:
                ev->key = MOON_KEY_RIGHT;
                return true;
            case 0x1B: /* Lone ESC key */
                ev->key = MOON_KEY_ESCAPE;
                return true;
            case 'q': case 'Q':
                ev->key = MOON_KEY_Q;
                return true;
            case ' ':
                ev->key = MOON_KEY_SPACE;
                return true;
            case '\r': case '\n':
                ev->key = MOON_KEY_RETURN;
                return true;
            case '\t':
                ev->key = MOON_KEY_TAB;
                return true;
            case 'w': case 'W':
                ev->key = MOON_KEY_W;
                return true;
            case 'a': case 'A':
                ev->key = MOON_KEY_A;
                return true;
            case 's': case 'S':
                ev->key = MOON_KEY_S;
                return true;
            case 'd': case 'D':
                ev->key = MOON_KEY_D;
                return true;
            case 'r': case 'R':
                ev->key = MOON_KEY_R;
                return true;
            case 't': case 'T':
                ev->key = MOON_KEY_T;
                return true;
            case 'z': case 'Z':
                ev->key = MOON_KEY_Z;
                return true;
            case '0': ev->key = MOON_KEY_0; return true;
            case '1': ev->key = MOON_KEY_1; return true;
            case '2': ev->key = MOON_KEY_2; return true;
            case '3': ev->key = MOON_KEY_3; return true;
            case '4': ev->key = MOON_KEY_4; return true;
            case '5': ev->key = MOON_KEY_5; return true;
            case '6': ev->key = MOON_KEY_6; return true;
            case '7': ev->key = MOON_KEY_7; return true;
            case '8': ev->key = MOON_KEY_8; return true;
            case '9': ev->key = MOON_KEY_9; return true;
            case 'e': case 'E':
                ev->key = MOON_KEY_E;
                return true;
            case 'p': case 'P':
                ev->key = MOON_KEY_P;
                return true;
            case 'y': case 'Y':
                ev->key = MOON_KEY_Y;
                return true;
            case 'n': case 'N':
                ev->key = MOON_KEY_N;
                return true;
            case 'c': case 'C':
                ev->key = MOON_KEY_C;
                return true;
            case 'o': case 'O':
                ev->key = MOON_KEY_O;
                return true;
            case 'f': case 'F':
                ev->key = MOON_KEY_F;
                return true;
            case 'b': case 'B':
                ev->key = MOON_KEY_B;
                return true;
            case 'l': case 'L':
                ev->key = MOON_KEY_L;
                return true;
            case 'v': case 'V':
                ev->key = MOON_KEY_V;
                return true;
            case '-': case '_':
                ev->key = MOON_KEY_MINUS;
                return true;
            case '+': case '=':
                ev->key = MOON_KEY_PLUS;
                return true;
            case 0x7F: case '\b':
                ev->key = MOON_KEY_BACKSPACE;
                return true;
            default:
                ev->key = MOON_KEY_UNKNOWN;
                return true;
        }
    }

    /* 3. Ctrl-C interrupt */
    if (console_interrupt_requested()) {
        memset(ev, 0, sizeof(*ev));
        ev->type = MOON_EVENT_QUIT;
        return true;
    }

    return false;
}

void moon_platform_log(const char *fmt, ...) {
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    cprintf("%s", line);
}

static int moonbase_run_claimed(const char *args);

int moonbase_run(const char *args) {
    if (!session_claim(&s_moon_session, "moonbase")) return -1;
    int rc = moonbase_run_claimed(args);
    session_release(&s_moon_session);
    return rc;
}

static int moonbase_run_claimed(const char *args) {
    if (!moon_platform_init(0, 0, "Moonbase Lambda")) {
        moon_platform_shutdown(); /* gives the terminal its screen back if init got that far */
        cprintf("moonbase: failed to initialize bare-metal platform\n");
        return -1;
    }

    int w = moon_platform_get_width();
    int h = moon_platform_get_height();

    uint32_t seed = 0;
    random_bytes(&seed, sizeof(seed));
    s_p4_game.seed_request = seed ? seed : 1;
    s_p4_game.show_title = true;
    if (!moon_game_init(&s_p4_game, w, h)) {
        cprintf("moonbase: failed to initialize game engine\n");
        moon_platform_shutdown();
        return -1;
    }

    s_p4_game.clock_us = moon_platform_get_ticks_us;

    if (args && strstr(args, "micro")) {
        moon_bench_micro(w, h);
        moon_platform_shutdown();
        return 0;
    }
    if (args && strstr(args, "bench")) {
        static moon_bench_result_t results[MOON_BENCH_SCENARIOS];   /* single task: the session holder */
        static uint32_t samples[4096] BULK_BSS;   /* single task: the moonbase command */
        int n = moon_bench_run(&s_p4_game, w, h, 6, results, samples, 4096);
        moon_platform_shutdown();
        moon_bench_print(results, n);
        return 0;
    }

    uint32_t last_time = moon_platform_get_ticks_ms();
    bool paused = false;

    while (s_p4_game.running) {
        if (console_interrupt_requested()) break;

        /* In the background (an edge swipe or the keyboard moved the focus
         * to another window): paused, nothing simulated or drawn, until the
         * window has the focus again (its window's events); then on from
         * where it was. The sound
         * stream stops with it: unrefilled, its DMA ring replays the last
         * second, and refilled again out of step it doubles voices. */
        if (s_cid >= 0 && !(s_focused && s_shown)) {
            /* Its window's events meanwhile: the focus back, or a close. */
            win_event_t wev;
            bool closed = false;
            while (window_poll(s_cid, &wev))
                if (!moon_note_state(&wev) && wev.type == WIN_EV_CLOSE_REQUEST) closed = true;
            if (closed) break;
            if (s_focused && s_shown) continue;
            if (!paused) { moon_audio_release(moon_p4_audio_render); paused = true; }
            moon_platform_delay_ms(50);
            last_time = moon_platform_get_ticks_ms();
            continue;
        }
        if (paused) { moon_audio_start(moon_p4_audio_render); paused = false; }

        uint32_t now = moon_platform_get_ticks_ms();
        uint32_t delta = now - last_time;
        if (delta < 1) delta = 1;
        last_time = now;

        moon_event_t ev;
        while (moon_platform_poll_event(&ev)) {
            moon_game_handle_event(&s_p4_game, &ev);
        }

        moon_game_update(&s_p4_game, delta);

        /* Pump audio before potential heavy rendering passes */
        moon_platform_pump_audio();

        /* Draw only what is stale: nothing, the top bar and ribbon, or the whole frame */
        int dirty = moon_game_take_dirty(&s_p4_game);
        int stride = 0;
        if (dirty == MOON_DIRTY_WORLD) {
            uint16_t *fb = moon_platform_get_framebuffer(&stride);
            if (fb) {
                uint32_t t0 = moon_platform_get_ticks_us();
                moon_game_render(&s_p4_game, fb, w, h, stride);
                moon_platform_pump_audio();
                uint32_t t1 = moon_platform_get_ticks_us();
                moon_platform_present();
                uint32_t t2 = moon_platform_get_ticks_us();
                moon_game_note_frame(&s_p4_game, t2 - t1, t2 - t0);
            }
        } else if (dirty == MOON_DIRTY_HUD) {
            uint16_t *fb = moon_platform_get_display_framebuffer(&stride);
            if (fb) {
                moon_game_render_hud(&s_p4_game, fb, w, h, stride);
                moon_platform_present_rows(0, s_p4_game.ui.hud.h + 1);
                moon_platform_present_rows(s_p4_game.ui.ribbon_bar.y, h);
            }
        }

        /* Pump audio continuously every frame, regardless of visual dirty state */
        moon_platform_pump_audio();

        /* Sleep for what is left of the 16 ms frame, not a fixed 16 ms on top of the work */
        uint32_t spent = moon_platform_get_ticks_ms() - now;
        moon_platform_delay_ms(spent >= 16 ? 1 : 16 - spent);
    }

    moon_platform_shutdown();
    return 0;
}

#else

/* Stub for non-ESP32-P4 / non-VisionFive 2 targets */
int moonbase_run(const char *args) {
    (void)args;
    cprintf("moonbase: requires ESP32-P4 or VisionFive 2 target with RGB565 display.\n");
    return -1;
}

#endif
