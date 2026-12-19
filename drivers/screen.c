/*
 * The screen: a menu bar, the desktop, and the terminal and a canvas in
 * framed tiles -- 37.1/37.1a/37.3b, 
 * §1. See drivers/screen.h for the geometry and the canvas protocol.
 *
 * Everything but screen_init() runs in the U-mode `lcdterm` task on the
 * RP2350-LCD-7, so it is LCDTERM_UTEXT, uses no libc and no string literals
 * (a literal is .rodata, outside the task's domain). screen_init() runs once,
 * in the kernel, before the task exists.
 */

#include <stddef.h>
#include "drivers/screen.h"
#include "drivers/font8x16.h"
#if defined(CONFIG_FONT_CELL_W) && (CONFIG_FONT_CELL_W == 16)
#include "drivers/font_noto_mono.h"
#endif
#include "drivers/lcdterm_attr.h"
#include "drivers/touch.h"
#include "drivers/osk.h"
#include "kernel/console.h"

#if (defined(CONFIG_PSRAM_BYTES) && !defined(CONFIG_BOARD_RP2350)) || defined(CONFIG_BOARD_VISIONFIVE2)
#define SCREEN_TTF_SUPPORT 1
#include "drivers/ttf_cache.h"
#else
#define SCREEN_TTF_SUPPORT 0
#endif

#if defined(CONFIG_BOARD_RP2350)
#define CANVAS_SUPPORT_RGB565 0
#else
#define CANVAS_SUPPORT_RGB565 1
#endif

#if CANVAS_SUPPORT_RGB565
#include "kernel/palloc.h"
#include "kernel/console.h"
static void *canvas_alloc_psram(uint32_t pages) {
    return palloc_pages_bulk(pages);
}
static void canvas_free_psram(void *ptr, uint32_t pages) {
    palloc_free(ptr, pages);
}

static void canvas565_fill(uint16_t *fb, uint32_t stride, int x0, int y0,
                           int x1, int y1, uint16_t c) {
    if (x0 > x1 || y0 > y1) return;
    for (int y = y0; y <= y1; y++) {
        uint16_t *row = fb + (size_t)y * stride;
        for (int x = x0; x <= x1; x++) row[x] = c;
    }
}

static void canvas565_pixel(uint16_t *fb, uint32_t stride, int w, int h,
                            int x, int y, uint16_t c) {
    if (x >= 0 && x < w && y >= 0 && y < h) {
        fb[(size_t)y * stride + (size_t)x] = c;
    }
}

static void canvas565_line(uint16_t *fb, uint32_t stride, int w, int h,
                           int x0, int y0, int x1, int y1, uint16_t c) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if (x0 >= 0 && x0 < w && y0 >= 0 && y0 < h) {
            fb[(size_t)y0 * stride + (size_t)x0] = c;
        }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void canvas565_rect(uint16_t *fb, uint32_t stride, int w, int h,
                           int x, int y, int rw, int rh, uint16_t c) {
    if (rw <= 0 || rh <= 0) return;
    int x1 = x + rw - 1;
    int y1 = y + rh - 1;
    for (int ix = x; ix <= x1; ix++) {
        if (ix >= 0 && ix < w) {
            if (y >= 0 && y < h) fb[(size_t)y * stride + (size_t)ix] = c;
            if (y1 >= 0 && y1 < h) fb[(size_t)y1 * stride + (size_t)ix] = c;
        }
    }
    for (int iy = y; iy <= y1; iy++) {
        if (iy >= 0 && iy < h) {
            if (x >= 0 && x < w) fb[(size_t)iy * stride + (size_t)x] = c;
            if (x1 >= 0 && x1 < w) fb[(size_t)iy * stride + (size_t)x1] = c;
        }
    }
}

static void canvas565_circle(uint16_t *fb, uint32_t stride, int w, int h,
                             int cx, int cy, int r, uint16_t c) {
    if (r < 0) return;
    int x = 0, y = r;
    int d = 3 - 2 * r;
    while (x <= y) {
        int pts[8][2] = {
            {cx + x, cy + y}, {cx - x, cy + y}, {cx + x, cy - y}, {cx - x, cy - y},
            {cx + y, cy + x}, {cx - y, cy + x}, {cx + y, cy - x}, {cx - y, cy - x}
        };
        for (int i = 0; i < 8; i++) {
            int px = pts[i][0], py = pts[i][1];
            if (px >= 0 && px < w && py >= 0 && py < h) {
                fb[(size_t)py * stride + (size_t)px] = c;
            }
        }
        if (d < 0) d += 4 * x + 6;
        else { d += 4 * (x - y) + 10; y--; }
        x++;
    }
}

static void canvas565_invert(uint16_t *fb, uint32_t stride, int w, int h,
                             int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (x1 >= w) x1 = w - 1;
    if (y0 < 0) y0 = 0;
    if (y1 >= h) y1 = h - 1;
    if (x0 > x1 || y0 > y1) return;
    for (int y = y0; y <= y1; y++) {
        uint16_t *row = fb + (size_t)y * stride;
        for (int x = x0; x <= x1; x++) row[x] = (uint16_t)~row[x];
    }
}

static void canvas565_text(uint16_t *fb, uint32_t stride, int w, int h,
                           int x, int y, const char *s, uint32_t len,
                           uint16_t fg, uint16_t bg, bool transparent, bool bold) {
    (void)bg;
    for (uint32_t i = 0; i < len; i++) {
        char ch = s[i];
        if ((uint8_t)ch < FONT8X16_FIRST) ch = '?';
        const uint8_t *glyph = font8x16_glyphs[(uint8_t)ch - FONT8X16_FIRST];
        for (int gy = 0; gy < 16; gy++) {
            int py = y + gy;
            if (py < 0 || py >= h) continue;
            uint8_t bits = glyph[gy];
            if (bold) bits |= (bits >> 1);
            for (int gx = 0; gx < 8; gx++) {
                int px = x + (int)i * 8 + gx;
                if (px < 0 || px >= w) continue;
                if ((bits >> gx) & 1u) {
                    fb[(size_t)py * stride + (size_t)px] = fg;
                } else if (!transparent) {
                    fb[(size_t)py * stride + (size_t)px] = bg;
                }
            }
        }
    }
}
#endif

LCDTERM_UTEXT static uint32_t cstr_len(const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

LCDTERM_UTEXT static bool cstr_eq(const char *a, const char *b) {
    if (!a || !b) return a == b;
    while (*a && *b) {
        if (*a != *b) return false;
        a++;
        b++;
    }
    return *a == *b;
}

LCDTERM_UTEXT static void shadow_clear(uint16_t *p, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) p[i] = ' ';          /* blank cells, as vtterm's own clears */
}

LCDTERM_UTEXT static int screen_find_term(const screen_t *scr, uint8_t vterm_id) {
    for (uint32_t i = 0; i < SCREEN_MAX_TERMS; i++) {
        if (scr->terms[i].in_use && scr->terms[i].vterm_id == vterm_id) {
            return (int)i;
        }
    }
    return -1;
}

LCDTERM_UTEXT static int screen_alloc_term(screen_t *scr, uint8_t vterm_id) {
    int idx = screen_find_term(scr, vterm_id);
    if (idx >= 0) return idx;
    for (uint32_t i = 0; i < SCREEN_MAX_TERMS; i++) {
        if (!scr->terms[i].in_use) {
            scr->terms[i].in_use = true;
            scr->terms[i].vterm_id = vterm_id;
            /* Every slot the same size, whatever the screen's way round now:
             * a slot at this orientation's size overlapped the next one
             * taken at the other's, and was too narrow after a turn. */
            uint32_t term_cells = (uint32_t)scr->cap_cols * (uint32_t)scr->cap_rows;
            uint16_t *t_shadow = scr->shadow + i * term_cells;
            shadow_clear(t_shadow, term_cells);
            fbtext_t text;
            fbtext_init(&text, 0, 0, scr->full_cols, SCREEN_TEXT_ROWS(scr->cv.h));
            vtterm_init(&scr->terms[i].vt, &text, t_shadow);
            vtterm_set_shadow_capacity(&scr->terms[i].vt, scr->cap_cols, scr->cap_rows);
            if (SCREEN_ALT_SHADOW) {
                uint16_t *t_alt = scr->shadow + (SCREEN_MAX_TERMS + i) * term_cells;
                shadow_clear(t_alt, term_cells);
                vtterm_set_alt_shadow(&scr->terms[i].vt, t_alt);
            }
            vtterm_set_hidden(&scr->terms[i].vt, true);
            scr->terms[i].vt.title[0] = '\0';
            scr->terms[i].vt.title_seq = 0;
            return (int)i;
        }
    }
    return -1;
}

LCDTERM_UTEXT static void screen_free_term(screen_t *scr, uint8_t vterm_id) {
    int idx = screen_find_term(scr, vterm_id);
    if (idx > 0) { /* never free root terminal 0 */
        scr->terms[idx].in_use = false;
        scr->terms[idx].vterm_id = 0;
        scr->terms[idx].vt.title[0] = '\0';
        scr->terms[idx].vt.title_seq = 0;
        vtterm_set_hidden(&scr->terms[idx].vt, true);
        uint32_t term_cells = (uint32_t)scr->cap_cols * (uint32_t)scr->cap_rows;
        shadow_clear(scr->shadow + idx * term_cells, term_cells);
        if (SCREEN_ALT_SHADOW)
            shadow_clear(scr->shadow + (SCREEN_MAX_TERMS + (uint32_t)idx) * term_cells, term_cells);
    }
}

LCDTERM_UTEXT static int screen_find_canvas_by_name(const screen_t *scr, const char *name) {
    if (!name || !*name) return -1;
    for (uint32_t i = 0; i < SCREEN_MAX_CANVASES; i++) {
        if (scr->canvases[i].in_use && cstr_eq(scr->canvases[i].name, name)) {
            return (int)i;
        }
    }
    return -1;
}

/* The canvas terminal `vterm_id`'s requests mean: of the ones it draws on
 * (a Lisp plot and chess's board can share a terminal), the one it selected
 * last; -1 for none. */
LCDTERM_UTEXT static int screen_find_canvas_by_vterm(const screen_t *scr, uint8_t vterm_id) {
    int best = -1;
    for (uint32_t i = 0; i < SCREEN_MAX_CANVASES; i++) {
        if (scr->canvases[i].in_use && scr->canvases[i].vterm_id == vterm_id &&
            (best < 0 || scr->canvases[i].used_seq > scr->canvases[best].used_seq)) {
            best = (int)i;
        }
    }
    return best;
}

/* Canvas `cid` is terminal `vid`'s current one from now on, and program
 * `pid`'s (-1: a request from no program, the kernel's). */
LCDTERM_UTEXT static void screen_canvas_select(screen_t *scr, int cid, uint8_t vid, int16_t pid) {
    if (cid < 0 || cid >= (int)SCREEN_MAX_CANVASES || !scr->canvases[cid].in_use) return;
    scr->canvases[cid].vterm_id = vid;
    if (pid >= 0) scr->canvases[cid].owner_pid = pid;
    scr->canvases[cid].used_seq = ++scr->canvas_seq;
}

/* The canvas a request from program `pid` on terminal `vid` means: the
 * latest that program opened or selected (two programs started from one
 * terminal share its number: by the terminal alone, one's requests went to
 * the other's canvas); else the latest of its terminal's -- a shell runs
 * each command in a task of its own, and the next command draws on the
 * canvas the last one opened. -1 for none. */
LCDTERM_UTEXT static int requester_canvas(const screen_t *scr, uint8_t vid, int16_t pid) {
    int best = -1;
    for (uint32_t i = 0; pid >= 0 && i < SCREEN_MAX_CANVASES; i++)
        if (scr->canvases[i].in_use && scr->canvases[i].owner_pid == pid &&
            (best < 0 || scr->canvases[i].used_seq > scr->canvases[best].used_seq)) best = (int)i;
    if (best >= 0) return best;
    for (uint32_t i = 0; i < SCREEN_MAX_CANVASES; i++)
        if (scr->canvases[i].in_use && scr->canvases[i].vterm_id == vid &&
            (best < 0 || scr->canvases[i].used_seq > scr->canvases[best].used_seq)) best = (int)i;
    return best;
}

LCDTERM_UTEXT static int screen_alloc_canvas_named_fmt(screen_t *scr, const char *name, uint8_t vterm_id, uint8_t format) {
    int idx = -1;
    if (name && *name) {
        idx = screen_find_canvas_by_name(scr, name);
    }   /* no name: a new one -- the caller looked for its program's own first */
    if (idx >= 0) {
#if CANVAS_SUPPORT_RGB565
        if (format == CANVAS_FMT_RGB565 && scr->canvases[idx].format != CANVAS_FMT_RGB565) {
            uint32_t w = scr->cv.w;
            uint32_t h = scr->cv.h;
            uint32_t bytes = w * h * sizeof(uint16_t);
            uint32_t pages = (bytes + 4095u) / 4096u;
            uint16_t *buf = (uint16_t *)canvas_alloc_psram(pages);
            if (buf) {
                scr->canvases[idx].buf565 = buf;
                scr->canvases[idx].buf565_owned = true;
                scr->canvases[idx].stride565 = w;
                scr->canvases[idx].w565 = (uint16_t)w;
                scr->canvases[idx].h565 = (uint16_t)h;
                scr->canvases[idx].format = CANVAS_FMT_RGB565;
                canvas565_fill(buf, w, 0, 0, (int)w - 1, (int)h - 1, 0xFFFF);
            }
        }
#endif
        return idx;
    }
    for (uint32_t i = 0; i < SCREEN_MAX_CANVASES; i++) {
        if (!scr->canvases[i].in_use) {
            scr->canvases[i].in_use = true;
            scr->canvases[i].owner_pid = -1;      /* its program's when it selects it */
            scr->canvases[i].detached = false;
            scr->canvases[i].locked = false;
            scr->canvases[i].drawn_w = 0;
            scr->canvases[i].used_seq = 0;
            scr->canvases[i].vterm_id = vterm_id;
            scr->canvases[i].format = format;
            scr->canvases[i].buf565 = NULL;
            scr->canvases[i].buf565_owned = false;
            scr->canvases[i].stride565 = 0;
            scr->canvases[i].w565 = 0;
            scr->canvases[i].h565 = 0;
            if (name && *name) {
                uint32_t nl = 0;
                while (nl + 1 < sizeof(scr->canvases[i].name) && name[nl]) {
                    scr->canvases[i].name[nl] = name[nl];
                    scr->canvases[i].title[nl] = name[nl];
                    nl++;
                }
                scr->canvases[i].name[nl] = '\0';
                scr->canvases[i].title[nl] = '\0';
            } else {
                scr->canvases[i].name[0] = 'c'; scr->canvases[i].name[1] = 'a';
                scr->canvases[i].name[2] = 'n'; scr->canvases[i].name[3] = 'v';
                scr->canvases[i].name[4] = 'a'; scr->canvases[i].name[5] = 's';
                scr->canvases[i].name[6] = '\0';
                scr->canvases[i].title[0] = 'C'; scr->canvases[i].title[1] = 'a';
                scr->canvases[i].title[2] = 'n'; scr->canvases[i].title[3] = 'v';
                scr->canvases[i].title[4] = 'a'; scr->canvases[i].title[5] = 's';
                scr->canvases[i].title[6] = '\0';
            }
#if CANVAS_SUPPORT_RGB565
            if (format == CANVAS_FMT_RGB565) {
                uint32_t w = scr->cv.w;
                uint32_t h = scr->cv.h;
                uint32_t bytes = w * h * sizeof(uint16_t);
                uint32_t pages = (bytes + 4095u) / 4096u;
                uint16_t *buf = (uint16_t *)canvas_alloc_psram(pages);
                if (buf) {
                    scr->canvases[i].buf565 = buf;
                    scr->canvases[i].buf565_owned = true;
                    scr->canvases[i].stride565 = w;
                    scr->canvases[i].w565 = (uint16_t)w;
                    scr->canvases[i].h565 = (uint16_t)h;
                    canvas565_fill(buf, w, 0, 0, (int)w - 1, (int)h - 1, 0xFFFF);
                } else {
                    scr->canvases[i].format = CANVAS_FMT_1BPP;
                }
            }
#else
            scr->canvases[i].format = CANVAS_FMT_1BPP;
#endif
            if (scr->store) {
                canvas1_init(&scr->canvases[i].backing,
                             scr->store + i * scr->store_slot,
                             scr->cv.w / 8u, scr->cv.w, scr->cv.h);
                canvas1_fill(&scr->canvases[i].backing, 0, 0, scr->cv.w - 1, scr->cv.h - 1, CANVAS1_WHITE);
            }
            return (int)i;
        }
    }
    return -1;
}

__attribute__((unused)) LCDTERM_UTEXT static int screen_alloc_canvas_named(screen_t *scr, const char *name, uint8_t vterm_id) {
    return screen_alloc_canvas_named_fmt(scr, name, vterm_id, CANVAS_FMT_1BPP);
}

__attribute__((unused)) LCDTERM_UTEXT static int screen_alloc_canvas(screen_t *scr, uint8_t vterm_id) {
    return screen_alloc_canvas_named_fmt(scr, NULL, vterm_id, CANVAS_FMT_1BPP);
}

LCDTERM_UTEXT static void screen_free_canvas(screen_t *scr, uint8_t cid) {
    if (cid < SCREEN_MAX_CANVASES) {
        scr->canvases[cid].fullscreen = false;
        scr->canvases[cid].detached = false;
#if CANVAS_SUPPORT_RGB565
        if (scr->canvases[cid].buf565) {
            if (scr->canvases[cid].buf565_owned) {
                uint32_t bytes = (uint32_t)scr->canvases[cid].w565 * (uint32_t)scr->canvases[cid].h565 * sizeof(uint16_t);
                uint32_t pages = (bytes + 4095u) / 4096u;
#if defined(CONFIG_BOARD_ESP32P4)
                console_frame_lock();   /* the panel's conversion reads buf565 under it */
#endif
                canvas_free_psram(scr->canvases[cid].buf565, pages);
#if defined(CONFIG_BOARD_ESP32P4)
                console_frame_unlock();
#endif
            }
            scr->canvases[cid].buf565 = NULL;
            scr->canvases[cid].buf565_owned = false;
            scr->canvases[cid].stride565 = 0;
            scr->canvases[cid].w565 = 0;
            scr->canvases[cid].h565 = 0;
        }
#endif
        scr->canvases[cid].format = CANVAS_FMT_1BPP;
        scr->canvases[cid].in_use = false;
        scr->canvases[cid].owner_pid = -1;
        scr->canvases[cid].locked = false;
        scr->canvases[cid].vterm_id = 0;
        scr->canvases[cid].drawn_w = 0;
        scr->canvases[cid].name[0] = '\0';
        scr->canvases[cid].title[0] = '\0';
    }
}

LCDTERM_UTEXT static int screen_alloc_reader(screen_t *scr, const char *path) {
    for (uint32_t i = 0; i < SCREEN_MAX_READERS; i++) {
        if (!scr->readers[i].in_use) {
            scr->readers[i].in_use = true;
            if (path && *path) {
                uint32_t pl = 0;
                while (pl + 1 < sizeof(scr->readers[i].path) && path[pl]) {
                    scr->readers[i].path[pl] = path[pl];
                    pl++;
                }
                scr->readers[i].path[pl] = '\0';
            } else {
                scr->readers[i].path[0] = '\0';
            }
            scr->readers[i].title[0] = 'R'; scr->readers[i].title[1] = 'e';
            scr->readers[i].title[2] = 'a'; scr->readers[i].title[3] = 'd';
            scr->readers[i].title[4] = 'e'; scr->readers[i].title[5] = 'r';
            scr->readers[i].title[6] = '\0';
            if (scr->store) {
                uint32_t s_idx = SCREEN_MAX_CANVASES + i;
                canvas1_init(&scr->readers[i].backing,
                             scr->store + s_idx * scr->store_slot,
                             scr->cv.w / 8u, scr->cv.w, scr->cv.h);
                canvas1_fill(&scr->readers[i].backing, 0, 0, scr->cv.w - 1, scr->cv.h - 1, CANVAS1_WHITE);
            }
            return (int)i;
        }
    }
    return -1;
}

LCDTERM_UTEXT static void screen_free_reader(screen_t *scr, uint8_t rid) {
    if (rid < SCREEN_MAX_READERS) {
        scr->readers[rid].in_use = false;
        scr->readers[rid].path[0] = '\0';
        scr->readers[rid].title[0] = '\0';
    }
}

/* Top bar indicator icons: SD card (11x12), 9P network badge (14x10), and Wi-Fi (12x10) */
LCDTERM_URODATA static const uint16_t icon_sd[12] = {
    0xff80, 0x80c0, 0xaa60, 0xaa20, 0x8020, 0x9b20,
    0x92a0, 0x9aa0, 0x8aa0, 0x9b20, 0x8020, 0xffe0
};

LCDTERM_URODATA static const uint16_t icon_p9[10] = {
    0x7ff8, 0xfffc, 0xce7c, 0xd14c, 0xd17c,
    0xcf4c, 0xc14c, 0xce4c, 0xfffc, 0x7ff8
};

LCDTERM_URODATA static const uint16_t icon_wifi[10] = {
    0x3fc0, 0x6060, 0xc030, 0x0000, 0x0f00, 0x1980,
    0x0000, 0x0600, 0x0f00, 0x0600
};

/* The Settings app's gear (12x12), always at the menu bar's right end: the
 * clock and the battery are not always there to tap. */
LCDTERM_URODATA static const uint16_t icon_gear[12] = {
    0x0600, 0x2f40, 0x7fe0, 0x39c0, 0x70e0, 0xf0f0,
    0xf0f0, 0x70e0, 0x39c0, 0x7fe0, 0x2f40, 0x0600
};
/* The gear's place: its left edge MENU_GEAR_X(w) px from the left, the
 * right-hand text ending MENU_RIGHT_END px before the right edge -- 8 px
 * before the gear, and on the 8 px text grid at 1x. */
#define MENU_GEAR_X(w)  ((w) - 16 * CHROME_SCALE)
#define MENU_RIGHT_END  (24 * CHROME_SCALE)

LCDTERM_UTEXT static void draw_icon16(const canvas1_t *cv, int x, int y, int w, int h, const uint16_t *rows) {
    const int s = CHROME_SCALE;
    for (int r = 0; r < h; r++) {
        uint16_t row = rows[r];
        for (int c = 0; c < w; c++) {
            if ((row >> (15 - c)) & 1u) {
                canvas1_fill(cv, x + c * s, y + r * s, x + (c + 1) * s - 1, y + (r + 1) * s - 1, CANVAS1_BLACK);
            }
        }
    }
}

LCDTERM_UTEXT static void chrome_text(const canvas1_t *cv, int x, int y, const char *s, uint32_t n,
                                      unsigned max, unsigned row0, unsigned row1, bool bold) {
#if defined(CONFIG_FONT_CELL_W) && (CONFIG_FONT_CELL_W == 16)
    if (row1 > FONT_NOTO_MONO_H) row1 = FONT_NOTO_MONO_H;
    uint32_t i = 0;
    for (unsigned k = 0; k < max && i < n; k++) {
        unsigned char ch = (unsigned char)s[i++];
        uint32_t cp = ch;
        if (ch >= 0x80u) {
            unsigned need = 0;
            if ((ch & 0xe0u) == 0xc0u)      { cp = ch & 0x1fu; need = 1; }
            else if ((ch & 0xf0u) == 0xe0u) { cp = ch & 0x0fu; need = 2; }
            else if ((ch & 0xf8u) == 0xf0u) { cp = ch & 0x07u; need = 3; }
            else cp = '?';
            while (need--) {
                if (i >= n || ((unsigned char)s[i] & 0xc0u) != 0x80u) { cp = '?'; break; }
                cp = (cp << 6) | ((unsigned char)s[i++] & 0x3fu);
            }
        }
        uint8_t code = fbtext_code(cp);
        if (code < FONT_NOTO_MONO_FIRST) code = FONT_NOTO_MONO_REPLACEMENT;
        const uint16_t *g = font_noto_mono_glyphs[code - FONT_NOTO_MONO_FIRST];
        int gx0 = x + 16 * (int)k;
        for (unsigned r = row0; r < row1; r++) {
            uint32_t bits = g[r];
            if (bold) bits |= (bits << 1);
            if (!bits) continue;
            for (int b = 0; b < 17; b++) {
                if ((bits >> b) & 1u) {
                    canvas1_fill(cv, gx0 + b, y + (int)r, gx0 + b, y + (int)r, CANVAS1_BLACK);
                }
            }
        }
    }
#else
    (void)canvas1_text(cv, x, y, s, n, max, row0, row1, bold);
#endif
}

/* The menu bar: white, the rule, the system name in bold on the left, and
 * the indicators ending 16 * CHROME_SCALE px from the right edge. The indicators
 * win when the two do not fit. */
/* 47.12: the menu bar's layout -- where the clock starts (rx), the indicator
 * icons' left edge, and where the ribbon's minimap starts (sx) -- and one
 * minimap block's width. Shared by draw_menu() and a tap's hit test
 * (minimap_hit()), so that a finger lands on what is drawn. */
LCDTERM_UTEXT static void menu_geometry(const screen_t *scr, int *rx_out, int *icon_left_out, int *sx_out) {
    const int s = CHROME_SCALE;
    const int cw = (int)FONT_CELL_W;
    int w = scr->cv.w;
    uint32_t rn = cstr_len(scr->right);
    unsigned rlen = canvas1_text_len(scr->right, rn);
    int rx = w - MENU_RIGHT_END - cw * (int)rlen;
    if (rx < 8 * s) rx = 8 * s;
    int icon_left = rx;
    if (scr->status_flags & SCREEN_STATUS_P9) icon_left -= (14 + 6) * s;
    if (scr->status_flags & SCREEN_STATUS_WIFI) icon_left -= (12 + 6) * s;
    if (scr->status_flags & SCREEN_STATUS_SD) icon_left -= (11 + 6) * s;
    *rx_out = rx;
    *icon_left_out = icon_left;
    *sx_out = 8 * s + cw * (int)cstr_len(scr->name) + 16 * s;
}

/* --- Window geometry --------------------------------------------------------
 * Across the screen (axis X) a window spans m0..m1 in x and the tile rows in
 * y; down it (axis Y, portrait) the whole width in x and m0..m1 in y. Its
 * content is inside the border, under the title bar. */

LCDTERM_UTEXT static bool axis_y(const screen_t *scr) {
    return RIBBON_AXIS(&scr->ribbon) == RIBBON_AXIS_Y;
}

/* The tile rows' last pixel across the screen: a window's bottom border. */
LCDTERM_UTEXT static int tile_y1_x(const screen_t *scr) {
    return SCREEN_TEXT_Y + (int)FONT_CELL_H * (int)SCREEN_TEXT_ROWS(scr->cv.h) + 1;
}

/* The window that has its column to itself for now: the focused one while
 * the on-screen keyboard is out under it (the others in a stack give it
 * their rows). RIBBON_NONE for none. */
LCDTERM_UTEXT static uint8_t solo_win(const screen_t *scr) {
    uint8_t a = scr->ribbon.active_idx;
    return (a < scr->ribbon.count && screen_osk_rows(scr, a) > 0) ? a : RIBBON_NONE;
}

/* The window that covers the screen now: the focused one, when it is full
 * screen (fullscreen_follow_focus()). RIBBON_NONE for none. */
LCDTERM_UTEXT static uint8_t fs_win(const screen_t *scr) {
    return (scr->layout == SCREEN_LAYOUT_FULLSCREEN && scr->ribbon.active_idx < scr->ribbon.count)
               ? scr->ribbon.active_idx : RIBBON_NONE;
}

LCDTERM_UTEXT bool screen_fullscreen(const screen_t *scr) {
    return fs_win(scr) != RIBBON_NONE;
}

LCDTERM_UTEXT uint8_t screen_fs_state(const screen_t *scr) {
    return (uint8_t)((fs_win(scr) != RIBBON_NONE ? scr->fs_overlay : 0u) | scr->fs_told |
                     (scr->menu_type != RIBBON_WIN_EMPTY ? SCREEN_MENU_OPEN : 0u) |
                     (scr->grab_kind ? SCREEN_GRABBING : 0u));
}

LCDTERM_UTEXT int screen_overlay_band(const screen_t *scr) {
    return (fs_win(scr) != RIBBON_NONE && scr->fs_overlay) ? (int)SCREEN_FS_BAND : 0;
}

LCDTERM_UTEXT void screen_win_frame(const screen_t *scr, unsigned idx, int *x0, int *y0, int *x1, int *y1) {
    const ribbon_win_t *w = &scr->ribbon.wins[idx];
    int32_t v = scr->ribbon.m_view;
    if (idx == fs_win(scr)) {
        /* Full screen: its content is the whole screen, the frame just off it. */
        *x0 = -1;
        *y0 = -(int)SCREEN_TITLEBAR_H;
        *x1 = (int)scr->cv.w;
        *y1 = (int)scr->cv.h;
        return;
    }
    if (axis_y(scr)) {
        *x0 = RIBBON_BORDER_PAD;
        *x1 = RIBBON_BORDER_PAD + (int)FONT_CELL_W * (int)RIBBON_COLS_FULL(scr->cv.w) + 6;
        *y0 = (int)(w->m0 - v);
        *y1 = (int)(w->m1 - v);
    } else {
        *x0 = (int)(w->m0 - v);
        *x1 = (int)(w->m1 - v);
        int32_t a, b;
        uint8_t rows;
        if (ribbon_win_rows(&scr->ribbon, (uint8_t)idx, solo_win(scr), &a, &b, &rows)) {
            *y0 = (int)a;                    /* its place in its column: all of it alone */
            *y1 = (int)b;
        } else {
            *y0 = SCREEN_TILE_Y;
            *y1 = tile_y1_x(scr);
        }
    }
}

/* The text rows in a frame from y0 to y1. */
LCDTERM_UTEXT static unsigned frame_rows(int y0, int y1) {
    int px = y1 - y0 + 1 - (SCREEN_TEXT_Y - SCREEN_TILE_Y + 2);
    return px > 0 ? (unsigned)px / FONT_CELL_H : 0u;
}

/* Its content: the top-left pixel and the size (0 x 0 when there is none). */
LCDTERM_UTEXT void screen_win_content(const screen_t *scr, unsigned idx, int *cx, int *cy, int *cw, int *ch) {
    int x0, y0, x1, y1;
    screen_win_frame(scr, idx, &x0, &y0, &x1, &y1);
    *cx = x0 + 1;
    *cy = y0 + SCREEN_TITLEBAR_H;
    *cw = x1 - x0 - 1;
    *ch = y1 - y0 - SCREEN_TITLEBAR_H;
    if (*cw < 0 || *ch < 0) *cw = *ch = 0;
}

/* Whether window idx is drawn: across, any of it on the screen; down, all
 * of it below the menu bar (one cut by the screen's edge shows only while
 * the ribbon moves, and a frame's worth of it is not worth a clipped one). */
LCDTERM_UTEXT bool screen_win_shown(const screen_t *scr, unsigned idx) {
    if (idx >= scr->ribbon.count) return false;
    uint8_t fs = fs_win(scr);
    if (fs != RIBBON_NONE) return idx == fs;               /* the others are under it */
    int x0, y0, x1, y1;
    screen_win_frame(scr, idx, &x0, &y0, &x1, &y1);
    if (axis_y(scr)) return y0 >= SCREEN_TILE_Y && y1 + 2 <= (int)scr->cv.h;   /* the shadow's last row may be cut */
    return x1 + 1 >= 0 && x0 < (int)scr->cv.w && y1 > y0;   /* none: behind the window that has its column */
}

/* The axis follows the screen's shape: down a portrait screen, across a
 * landscape one. Sizes stay as they are; the caller converts them. */
LCDTERM_UTEXT static void screen_axis_from_shape(screen_t *scr) {
    bool portrait = scr->cv.w < scr->cv.h;
    (void)ribbon_set_axis(&scr->ribbon, portrait ? RIBBON_AXIS_Y : RIBBON_AXIS_X, (uint16_t)SCREEN_TILE_Y,
                          (uint16_t)(SCREEN_TEXT_Y - SCREEN_TILE_Y + 2), (uint8_t)SCREEN_TEXT_ROWS(scr->cv.h));
}

LCDTERM_UTEXT static int minimap_block_w(const screen_t *scr, const ribbon_win_t *win) {
    int bw;
    if (axis_y(scr)) {
        bw = win->size >= ribbon_size_full(&scr->ribbon) ? 22 : 11;   /* one alone, or one of a pair */
    } else {
        bw = (win->size >= 90) ? 22 : (win->size >= 60) ? 15 : (win->size >= 45) ? 11 : 8;
    }
    return bw * CHROME_SCALE;
}

LCDTERM_UTEXT static void draw_menu(screen_t *scr) {
    const int s = CHROME_SCALE;
    const int cw = (int)FONT_CELL_W;
    const canvas1_t *cv = &scr->cv;
    int w = cv->w;
    canvas1_fill(cv, 0, 0, w - 1, SCREEN_MENU_H - 2, CANVAS1_WHITE);
    canvas1_hline(cv, 0, w - 1, SCREEN_MENU_H - 1, CANVAS1_BLACK);
    uint32_t rn = cstr_len(scr->right);
    unsigned rlen = canvas1_text_len(scr->right, rn);
    int rx = w - MENU_RIGHT_END - cw * (int)rlen;
    if (rx < 8 * s) rx = 8 * s;
    chrome_text(cv, rx, 2 * s, scr->right, rn, rlen, 0, FONT_CELL_H, false);
    draw_icon16(cv, MENU_GEAR_X(w), 3 * s, 12, 12, icon_gear);

    /* Draw indicator icons left of the clock */
    int icon_left = rx;
    if (scr->status_flags & SCREEN_STATUS_P9) {
        icon_left -= (14 + 6) * s;
        draw_icon16(cv, icon_left, 4 * s, 14, 10, icon_p9);
    }
    if (scr->status_flags & SCREEN_STATUS_WIFI) {
        icon_left -= (12 + 6) * s;
        draw_icon16(cv, icon_left, 4 * s, 12, 10, icon_wifi);
    }
    if (scr->status_flags & SCREEN_STATUS_SD) {
        icon_left -= (11 + 6) * s;
        draw_icon16(cv, icon_left, 3 * s, 11, 12, icon_sd);
    }

    int room = (icon_left - 16 * s - 8 * s) / cw;
    if (room > 0)
        chrome_text(cv, 8 * s, 2 * s, scr->name, cstr_len(scr->name), (unsigned)room, 0, FONT_CELL_H, true);

    /* Ribbon visualization stripe in the menu bar */
    if (scr->ribbon.count > 0) {
        int sx = 8 * s + cw * (int)cstr_len(scr->name) + 16 * s;
        int max_w = icon_left - 16 * s - sx;
        if (max_w > 20 * s) {
            int cur_bx = sx;
            int min_vis_bx = -1;
            int max_vis_bx = -1;
            bool cut_left = false;
            bool cut_right = false;
            int cut_vis_x0 = -1;
            int cut_vis_x1 = -1;

            for (uint8_t i = 0; i < scr->ribbon.count; i++) {
                const ribbon_win_t *win = &scr->ribbon.wins[i];
                /* A stack is one block, its windows one above the other in it. */
                uint8_t c0 = ribbon_col_first(&scr->ribbon, i), c1 = ribbon_col_end(&scr->ribbon, i);
                int depth = (int)(c1 - c0), k = (int)(i - c0);
                int by0 = 4 * s + k * 10 * s / depth, by1 = 4 * s + (k + 1) * 10 * s / depth;
                int bw = minimap_block_w(scr, &scr->ribbon.wins[c0]);
                if (k == 0 && cur_bx + bw > rx - 16 * s) break;

                /* Where the window is along the axis, from the start of
                 * the windows' area (the screen's left edge, or the menu
                 * bar's foot down a portrait screen). */
                int32_t lo = axis_y(scr) ? SCREEN_TILE_Y : 0;
                int32_t len = axis_y(scr) ? (int32_t)cv->h - lo : (int32_t)cv->w;
                int32_t x0 = win->m0 - scr->ribbon.m_view - lo;
                int32_t x1 = win->m1 - scr->ribbon.m_view - lo;
                bool is_vis = k == 0 && (x1 >= 0 && x0 < len);
                if (is_vis) {
                    int win_w = (int)(win->m1 - win->m0 + 1);
                    if (win_w < 1) win_w = 1;

                    if (min_vis_bx < 0) {
                        min_vis_bx = cur_bx;
                        if (x0 < 0) {
                            cut_left = true;
                            int cut_px = (int)(((-x0) * (int32_t)bw) / win_w);
                            if (cut_px >= bw) cut_px = bw - 1;
                            cut_vis_x0 = cur_bx + cut_px;
                        } else {
                            cut_vis_x0 = cur_bx;
                        }
                    }

                    if (x1 >= len) {
                        cut_right = true;
                        int vis_px = (int)(((len - x0) * (int32_t)bw) / win_w);
                        if (vis_px < 1) vis_px = 1;
                        if (vis_px > bw) vis_px = bw;
                        cut_vis_x1 = cur_bx + vis_px - 1;
                    } else {
                        cut_right = false;
                        cut_vis_x1 = cur_bx + bw - 1;
                    }
                    max_vis_bx = cur_bx + bw - 1;
                }

                /* Block outline */
                canvas1_fill(cv, cur_bx, by0, cur_bx + bw - 1, by1, CANVAS1_WHITE);
                canvas1_hline(cv, cur_bx, cur_bx + bw - 1, by0, CANVAS1_BLACK);
                canvas1_hline(cv, cur_bx, cur_bx + bw - 1, by1, CANVAS1_BLACK);
                canvas1_vline(cv, cur_bx, by0, by1, CANVAS1_BLACK);
                canvas1_vline(cv, cur_bx + bw - 1, by0, by1, CANVAS1_BLACK);

                int mid = (by0 + by1) / 2;
                if (win->type == RIBBON_WIN_CANVAS && i != scr->ribbon.active_idx) {
                    /* Small graphic mark in center of inactive canvas block */
                    canvas1_fill(cv, cur_bx + bw / 2 - s, mid - s, cur_bx + bw / 2 + s, mid + s, CANVAS1_BLACK);
                }

                if (i == scr->ribbon.active_idx) {
                    /* Active window: zebra stripes inside mini-block */
                    for (int y = by0 + 2 * s; y <= by1 - 2 * s; y += 2 * s) {
                        canvas1_hline(cv, cur_bx + 1, cur_bx + bw - 2, y, CANVAS1_BLACK);
                    }
                    if (by1 - by0 < 4 * s) canvas1_hline(cv, cur_bx + 1, cur_bx + bw - 2, mid, CANVAS1_BLACK);
                }
                if (i + 1u == c1) cur_bx += bw + 3 * s;
            }

            if (min_vis_bx >= 0 && max_vis_bx >= min_vis_bx) {
                int vx0 = cut_left ? cut_vis_x0 : (min_vis_bx - 2 * s);
                int vx1 = cut_right ? cut_vis_x1 : (max_vis_bx + 2 * s);
                if (vx0 < sx - 2 * s) vx0 = sx - 2 * s;
                if (vx1 > rx - 14 * s) vx1 = rx - 14 * s;
                if (vx1 >= vx0) {
                    canvas1_hline(cv, vx0, vx1, 2 * s, CANVAS1_GREY);
                    canvas1_hline(cv, vx0, vx1, 16 * s, CANVAS1_GREY);
                    canvas1_vline(cv, vx0, 2 * s, 16 * s, CANVAS1_GREY);
                    canvas1_vline(cv, vx1, 2 * s, 16 * s, CANVAS1_GREY);
                }
            }
        }
    }
}

/* A title bar over x0..x1 from y0: the frame's top border, a white row, six
 * stripes with white rows between (if active), a white row, a border --
 * SCREEN_TITLEBAR_H rows -- and the title in bold, centred to the pixel in a
 * white box. Inactive windows remain plain white inside with the title
 * (original classic Macintosh style). If can_close is true, draws a classic
 * Macintosh close box on the left. */
#define TB_CLOSE 0x1u   /* draw_titlebar(): the close box, at the left */
#define TB_ZOOM  0x2u   /* ... the zoom box, at the right (Cmd+F) */

#if SCREEN_TTF_SUPPORT
static bool title_has_non_ascii(const char *s, uint32_t n) {
    for (uint32_t i = 0; i < n && s[i]; i++) {
        if ((uint8_t)s[i] >= 0x80u) return true;
    }
    return false;
}

static uint32_t title_utf8_next(const char *s, uint32_t n, uint32_t *i) {
    uint8_t c = (uint8_t)s[*i];
    if (c < 0x80u) { (*i)++; return c; }
    uint32_t cp = 0xFFFDu;
    unsigned need = 0;
    if ((c & 0xE0u) == 0xC0u) { cp = c & 0x1Fu; need = 1; }
    else if ((c & 0xF0u) == 0xE0u) { cp = c & 0x0Fu; need = 2; }
    else if ((c & 0xF8u) == 0xF0u) { cp = c & 0x07u; need = 3; }
    (*i)++;
    while (need-- && *i < n && ((uint8_t)s[*i] & 0xC0u) == 0x80u) {
        cp = (cp << 6) | ((uint8_t)s[*i] & 0x3Fu);
        (*i)++;
    }
    return cp;
}

static int title_next_run(const char *s, uint32_t n, uint32_t *pos, uint32_t *cps, int max_cps) {
    int count = 0;
    bool run_tib = false;
    while (*pos < n && count < max_cps) {
        uint32_t saved = *pos;
        uint32_t cp = title_utf8_next(s, n, pos);
        bool tib = (cp >= 0x0F00u && cp <= 0x0FFFu);
        if (count == 0) run_tib = tib;
        else if (tib != run_tib) { *pos = saved; break; }
        cps[count++] = cp;
    }
    return count;
}

static int title_ttf_width(const char *s, uint32_t n, int cell_h, int max_px) {
    int w = 0;
    uint32_t i = 0;
    uint32_t cps[TTF_MAX_SHAPED];
    ttf_shaped_glyph_t shaped[TTF_MAX_SHAPED];
    while (i < n && s[i]) {
        int cnt = title_next_run(s, n, &i, cps, TTF_MAX_SHAPED);
        uint8_t fid = TTF_FONT_PRIMARY;
        int sn = ttf_cache_shape_run(cps, cnt, cell_h, &fid, shaped, TTF_MAX_SHAPED);
        for (int k = 0; k < sn; k++) {
            const ttf_glyph_metrics_t *m = ttf_cache_get_gid(fid, cell_h, shaped[k].gid, NULL);
            int adv = (m ? (int)m->advance : (cell_h / 2)) + (int)shaped[k].kern_px;
            if (w + adv > max_px) return w;
            w += adv;
        }
    }
    return w;
}

static void title_ttf_draw(const canvas1_t *cv, int x, int y, const char *s, uint32_t n,
                           int cell_h, int max_px) {
    int cx = x;
    int end_x = x + max_px;
    uint32_t i = 0;
    uint32_t cps[TTF_MAX_SHAPED];
    ttf_shaped_glyph_t shaped[TTF_MAX_SHAPED];
    while (i < n && s[i]) {
        int cnt = title_next_run(s, n, &i, cps, TTF_MAX_SHAPED);
        uint8_t fid = TTF_FONT_PRIMARY;
        int sn = ttf_cache_shape_run(cps, cnt, cell_h, &fid, shaped, TTF_MAX_SHAPED);
        for (int k = 0; k < sn; k++) {
            const uint8_t *aa = NULL;
            const ttf_glyph_metrics_t *m = ttf_cache_get_gid(fid, cell_h, shaped[k].gid, &aa);
            int adv = (m ? (int)m->advance : (cell_h / 2)) + (int)shaped[k].kern_px;
            if (cx + adv > end_x) return;
            if (m && aa && m->w > 0 && m->h > 0) {
                int gx0 = cx + m->xoff;
                int gy0 = y + m->yoff;
                for (int r = 0; r < (int)m->h; r++) {
                    int py = gy0 + r;
                    if (py < 0 || py >= (int)cv->h || py + cv->oy < 0) continue;
                    const uint8_t *row = aa + (uint32_t)r * m->stride;
                    uint8_t *line1 = cv->fb + (uint32_t)(py + cv->oy) * cv->stride;
                    for (int c = 0; c < (int)m->w; c++) {
                        uint8_t pair = row[c >> 1];
                        unsigned a = (c & 1) ? (unsigned)(pair >> 4) : (unsigned)(pair & 0x0Fu);
                        if (a < 6u) continue;
                        int px = gx0 + c;
                        if (px >= 0 && px < (int)cv->w) {
                            int spx = px + cv->ox;
                            if (spx >= 0 && spx < (int)cv->stride * 8) {
                                line1[spx >> 3] |= (uint8_t)(1u << (spx & 7));
                            }
                        }
                    }
                }
            }
            cx += adv;
        }
    }
}
#endif

LCDTERM_UTEXT static void draw_titlebar(const canvas1_t *cv, int x0, int y0, int x1, const char *t, bool active, unsigned boxes) {
    const int s = CHROME_SCALE;
    const int cw = (int)FONT_CELL_W;
    const int th = SCREEN_TITLEBAR_H;
    int vx0 = x0 < 0 ? 0 : x0;
    int vx1 = x1 >= (int)cv->w ? (int)cv->w - 1 : x1;
    if (vx0 >= vx1) return;
    bool can_close = (boxes & TB_CLOSE) != 0;
    /* The zoom box, where the title bar's right end is on the screen and
     * there is room for it beside the close box. */
    bool has_zoom = (boxes & TB_ZOOM) && x1 < (int)cv->w && vx0 + 48 * s < vx1;
    int zx0 = vx1 - 8 * s - 10 * s;

    canvas1_fill(cv, vx0 + 1, y0 + 1, vx1 - 1, y0 + th - 2, CANVAS1_WHITE);
    canvas1_hline(cv, vx0, vx1, y0, CANVAS1_BLACK);
    canvas1_hline(cv, vx0, vx1, y0 + th - 1, CANVAS1_BLACK);

    /* Classic Macintosh close box: (10*s + 1) square at (vx0 + 8*s, y0 + 3*s) */
    bool has_box = can_close && (vx0 + 24 * s < vx1);
    int bx0 = vx0 + 8 * s;
    int by0 = y0 + 3 * s;
    int bsz = 10 * s;

    if (active) {
        for (int i = 0; i < 6; i++) {
            int y = y0 + (3 + 2 * i) * s;
            if (has_box) {
                /* Zebra stripes to the left of the close-box (original Macintosh style) */
                if (vx0 + 2 * s <= bx0 - 3 * s) {
                    canvas1_fill(cv, vx0 + 2 * s, y, bx0 - 3 * s, y + s - 1, CANVAS1_BLACK);
                }
                /* Zebra stripes to the right of the close-box (up to the zoom box) */
                int sx1 = has_zoom ? zx0 - 3 * s : vx1 - 2 * s;
                if (bx0 + 13 * s <= sx1) {
                    canvas1_fill(cv, bx0 + 13 * s, y, sx1, y + s - 1, CANVAS1_BLACK);
                }
            } else {
                int sx1 = has_zoom ? zx0 - 3 * s : vx1 - 2 * s;
                if (vx0 + 2 * s <= sx1) {
                    canvas1_fill(cv, vx0 + 2 * s, y, sx1, y + s - 1, CANVAS1_BLACK);
                }
            }
            if (has_zoom && zx0 + 13 * s <= vx1 - 2 * s)
                canvas1_fill(cv, zx0 + 13 * s, y, vx1 - 2 * s, y + s - 1, CANVAS1_BLACK);
        }
    }

    if (has_box) {
        canvas1_fill(cv, bx0, by0, bx0 + bsz, by0 + bsz, CANVAS1_WHITE);
        canvas1_fill(cv, bx0, by0, bx0 + bsz, by0 + s - 1, CANVAS1_BLACK);
        canvas1_fill(cv, bx0, by0 + bsz - (s - 1), bx0 + bsz, by0 + bsz, CANVAS1_BLACK);
        canvas1_fill(cv, bx0, by0, bx0 + s - 1, by0 + bsz, CANVAS1_BLACK);
        canvas1_fill(cv, bx0 + bsz - (s - 1), by0, bx0 + bsz, by0 + bsz, CANVAS1_BLACK);
    }

    if (has_zoom) {
        /* Classic Macintosh zoom box: a box with a smaller one in its
         * top-left corner. */
        int zy0 = y0 + 3 * s, zsz = 10 * s;
        canvas1_fill(cv, zx0, zy0, zx0 + zsz, zy0 + zsz, CANVAS1_WHITE);
        canvas1_fill(cv, zx0, zy0, zx0 + zsz, zy0 + s - 1, CANVAS1_BLACK);
        canvas1_fill(cv, zx0, zy0 + zsz - (s - 1), zx0 + zsz, zy0 + zsz, CANVAS1_BLACK);
        canvas1_fill(cv, zx0, zy0, zx0 + s - 1, zy0 + zsz, CANVAS1_BLACK);
        canvas1_fill(cv, zx0 + zsz - (s - 1), zy0, zx0 + zsz, zy0 + zsz, CANVAS1_BLACK);
        canvas1_fill(cv, zx0, zy0 + 5 * s, zx0 + 5 * s, zy0 + 5 * s + s - 1, CANVAS1_BLACK);
        canvas1_fill(cv, zx0 + 5 * s, zy0, zx0 + 5 * s + s - 1, zy0 + 5 * s, CANVAS1_BLACK);
    }

    uint32_t n = cstr_len(t);
    int max_px = vx1 - vx0 - 1 - (has_box ? 56 * s : 40 * s) - (has_zoom ? 16 * s : 0);
    if (max_px < 0) max_px = 0;
#if SCREEN_TTF_SUPPORT
    if (title_has_non_ascii(t, n) && ttf_cache_ensure_default()) {
        int cell_h = 16 * s;
        int tw = title_ttf_width(t, n, cell_h, max_px);
        if (tw > 0) {
            int bw = tw + 12 * s;
            int cx = (vx0 + vx1 + 1) / 2 - bw / 2;
            if (has_box && cx < bx0 + 17 * s) cx = bx0 + 17 * s;
            else if (cx < vx0 + 2 * s) cx = vx0 + 2 * s;
            canvas1_fill(cv, cx, y0 + 1, cx + bw - 1, y0 + th - 2, CANVAS1_WHITE);
            title_ttf_draw(cv, cx + 6 * s, y0 + 1 * s, t, n, cell_h, tw);
        }
        return;
    }
#endif
    unsigned len = canvas1_text_len(t, n);
    int max = max_px / cw;   /* leave some stripes either side */
    if (len > (unsigned)max) len = (unsigned)max;
    if (len > 0) {
        int bw = cw * (int)len + 12 * s;
        int cx = (vx0 + vx1 + 1) / 2 - bw / 2;
        if (has_box && cx < bx0 + 17 * s) cx = bx0 + 17 * s;
        else if (cx < vx0 + 2 * s) cx = vx0 + 2 * s;
        canvas1_fill(cv, cx, y0 + 1, cx + bw - 1, y0 + th - 2, CANVAS1_WHITE);
        chrome_text(cv, cx + 6 * s, y0 + 1 * s, t, n, len, 1u * (unsigned)s, 15u * (unsigned)s, true);
    }
}

/* A tile: its frame and shadow, its interior white, and its title bar. */
LCDTERM_UTEXT static void draw_tile(const canvas1_t *cv, int x0, int y0, int x1, int y1, const char *t, bool active, unsigned boxes) {
    int vx0 = x0 < 0 ? 0 : x0;
    int vx1 = x1 >= (int)cv->w ? (int)cv->w - 1 : x1;
    if (vx0 >= vx1) return;

    canvas1_fill(cv, vx0, y0, vx1, y1, CANVAS1_WHITE);
    canvas1_hline(cv, vx0, vx1, y1, CANVAS1_BLACK);
    if (x0 >= 0) canvas1_vline(cv, x0, y0, y1, CANVAS1_BLACK);
    if (x1 < (int)cv->w) canvas1_vline(cv, x1, y0, y1, CANVAS1_BLACK);
    if (x1 + 1 < (int)cv->w) {
        canvas1_hline(cv, vx0 + 1, x1 + 1, y1 + 1, CANVAS1_BLACK);   /* the shadow */
        canvas1_vline(cv, x1 + 1, y0 + 1, y1 + 1, CANVAS1_BLACK);
        /* The two corners the shadow leaves out are desktop. Painted here:
         * clear_ribbon_background() counts the shadow's column and row as
         * the window's, so a repaint left whatever those pixels held. */
        canvas1_fill(cv, x1 + 1, y0, x1 + 1, y0, CANVAS1_GREY);
    }
    if (x0 >= 0) canvas1_fill(cv, x0, y1 + 1, x0, y1 + 1, CANVAS1_GREY);
    draw_titlebar(cv, x0, y0, x1, t, active, boxes);
}

LCDTERM_UTEXT static bool has_text(const screen_t *scr) {
    if (scr->layout == SCREEN_LAYOUT_FULLSCREEN) {
        uint8_t fs = fs_win(scr);
        return fs != RIBBON_NONE && scr->ribbon.wins[fs].type == RIBBON_WIN_TERM;
    }
    if (scr->ribbon.count > 0) return ribbon_find_term(&scr->ribbon) >= 0;
    if (scr->layout == SCREEN_LAYOUT_CANVAS) return false;
    return true;
}

LCDTERM_UTEXT static bool has_canvas(const screen_t *scr) {
    if (scr->ribbon.count > 0) return ribbon_find_canvas(&scr->ribbon) >= 0;
    if (scr->layout == SCREEN_LAYOUT_FULLSCREEN) return true;
    if (scr->layout == SCREEN_LAYOUT_TEXT) return false;
    return true;
}

LCDTERM_UTEXT static uint8_t window_vterm(const screen_t *scr, uint8_t idx);

/* The terminal the keyboard is at: the focused window's, or its canvas's
 * owner's. */
LCDTERM_UTEXT static vtterm_t *active_vt(screen_t *scr) {
    if (scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count) {
        int t = screen_find_term(scr, window_vterm(scr, scr->ribbon.active_idx));
        if (t >= 0) return &scr->terms[t].vt;
    }
    return &scr->terms[0].vt;
}

/* That terminal's title bar, at its own window -- which is not the focused
 * one when a canvas is: drawn at the text frame regardless, it striped a
 * second bar across whatever was there. */
LCDTERM_UTEXT static void draw_text_title(screen_t *scr) {
    vtterm_t *avt = active_vt(scr);
    if (has_text(scr)) {
        uint8_t act = scr->ribbon.active_idx;
        int idx = ribbon_find_vterm(&scr->ribbon, window_vterm(scr, act));
        if (idx >= 0) {
            if (screen_win_shown(scr, (unsigned)idx)) {
                int x0, y0, x1, y1;
                screen_win_frame(scr, (unsigned)idx, &x0, &y0, &x1, &y1);
                bool can_close = !(scr->ribbon.wins[idx].type == RIBBON_WIN_TERM && scr->ribbon.wins[idx].vterm_id == 0) &&
                                 !(scr->ribbon.wins[idx].flags & RIBBON_FLAG_NO_CLOSE);
                draw_titlebar(&scr->cv, x0, y0, x1, avt->title, idx == (int)act, (can_close ? TB_CLOSE : 0u) | TB_ZOOM);
            }
        } else if (scr->ribbon.count == 0) {
            draw_titlebar(&scr->cv, scr->fx0, scr->fy0, scr->fx1, avt->title, true, 0u);
        }
    }
    scr->title_drawn = avt->title_seq;
}

/* --- 38.8: the canvas stores ----------------------------------------------
 *
 * A slot holds the canvas tile's drawable area, row by row, (w + 7) / 8
 * bytes a row, pixel x of a row in bit x % 8 of byte x / 8 -- the
 * framebuffer's own order, but from the tile's left edge rather than the
 * screen's, so the same slot restores a split at either side. */

/* the layout stores and the canvases' backings share these four
 * slots -- layout L's store is slot L - 1, canvas i's backing is slot i --
 * so the two can only both be right while canvas 0 is the only canvas.
 * With a second one, saving canvas 0 in a split wrote it over the other
 * canvas's backing, and restoring copied a layout's slot into whichever
 * canvas came first. The stores step aside then; a canvas comes back from
 * its backing, or blank with damage, as without a store. */
LCDTERM_UTEXT static bool stores_usable(const screen_t *scr, unsigned cid) {
    if (!scr->store || cid != 0) return false;
    for (uint32_t i = 1; i < SCREEN_MAX_CANVASES; i++)
        if (scr->canvases[i].in_use) return false;
    return true;
}

LCDTERM_UTEXT static uint8_t *store_slot(const screen_t *scr) {
    unsigned l = scr->layout;
    if (!scr->store || l == SCREEN_LAYOUT_TEXT || l > SCREEN_STORES) return 0;
    return scr->store + (uint32_t)(l - 1u) * scr->store_slot;
}

/* The canvas as it is now, into its layout's slot. */
LCDTERM_UTEXT static void store_save(screen_t *scr) {
    uint8_t *d = store_slot(scr);
    if (!d) return;
    const canvas1_t *cc = &scr->cc;
    int c_idx = (scr->ribbon.count > 0) ? ribbon_find_canvas(&scr->ribbon) : -1;
    uint8_t cid = (c_idx >= 0) ? scr->ribbon.wins[c_idx].vterm_id : 0;
    if (scr->store && !stores_usable(scr, cid)) return;
    canvas1_t *cc_back = (cid < SCREEN_MAX_CANVASES && scr->canvases[cid].in_use && scr->store) ? &scr->canvases[cid].backing : 0;

    unsigned rb = ((unsigned)cc->w + 7u) / 8u;
    if (cc_back && cc_back->fb) {
        for (unsigned y = 0; y < cc->h && y < cc_back->h; y++) {
            const uint8_t *src = cc_back->fb + (uint32_t)y * cc_back->stride;
            for (unsigned i = 0; i < rb; i++) d[i] = src[i];
            d += rb;
        }
    } else {
        if (cc->ox < 0 || cc->oy < 0 || (int)cc->ox + (int)cc->w > (int)scr->cv.w ||
            (int)cc->oy + (int)cc->h > (int)scr->cv.h) return;
        unsigned s = (unsigned)cc->ox & 7u;
        for (unsigned y = 0; y < cc->h; y++) {
            const uint8_t *src = cc->fb + (uint32_t)(cc->oy + y) * cc->stride + (uint32_t)(cc->ox >> 3);
            for (unsigned i = 0; i < rb; i++) {
                uint8_t next_b = (s && ((unsigned)(cc->ox >> 3) + i + 1u < cc->stride)) ? src[i + 1u] : 0;
                d[i] = s ? (uint8_t)((src[i] >> s) | (next_b << (8u - s))) : src[i];
            }
            d += rb;
        }
    }
    unsigned bit = 1u << (scr->layout - 1u);
    scr->store_gen[scr->layout - 1u] = scr->draw_gen;
    scr->store_ok = (uint8_t)(scr->store_ok | bit);
}

/* The layout's slot back onto the canvas, if it holds what was there when
 * nothing has been drawn since; false (and nothing done) otherwise. */
LCDTERM_UTEXT static bool store_restore(screen_t *scr) {
    const uint8_t *d = store_slot(scr);
    if (!d) return false;
    unsigned l = scr->layout - 1u;
    if (!(scr->store_ok & (1u << l)) || scr->store_gen[l] != scr->draw_gen) return false;
    const canvas1_t *cc = &scr->cc;
    if (cc->ox < 0 || cc->oy < 0 || (int)cc->ox + (int)cc->w > (int)scr->cv.w ||
        (int)cc->oy + (int)cc->h > (int)scr->cv.h) return false;
    unsigned rb = ((unsigned)cc->w + 7u) / 8u, s = (unsigned)cc->ox & 7u;
    unsigned tail = (unsigned)cc->w & 7u;

    int c_idx = (scr->ribbon.count > 0) ? ribbon_find_canvas(&scr->ribbon) : -1;
    uint8_t cid = (c_idx >= 0) ? scr->ribbon.wins[c_idx].vterm_id : 0;
    if (scr->store && !stores_usable(scr, cid)) return false;
    canvas1_t *cc_back = (cid < SCREEN_MAX_CANVASES && scr->canvases[cid].in_use && scr->store) ? &scr->canvases[cid].backing : 0;

    for (unsigned y = 0; y < cc->h; y++) {
        uint8_t *dst = cc->fb + (uint32_t)(cc->oy + y) * cc->stride + (uint32_t)(cc->ox >> 3);
        if (cc_back && cc_back->fb && y < cc_back->h) {
            uint8_t *bdst = cc_back->fb + (uint32_t)y * cc_back->stride;
            for (unsigned i = 0; i < rb; i++) bdst[i] = d[i];
        }
        for (unsigned i = 0; i < rb; i++) {
            unsigned vm = (i + 1u == rb && tail) ? (1u << tail) - 1u : 0xffu;
            unsigned v = d[i] & vm;
            unsigned m0 = (vm << s) & 0xffu;
            dst[i] = (uint8_t)((dst[i] & ~m0) | ((v << s) & m0));
            if (s && ((unsigned)(cc->ox >> 3) + i + 1u < cc->stride)) {
                unsigned m1 = vm >> (8u - s);
                if (m1) {
                    dst[i + 1u] = (uint8_t)((dst[i + 1u] & ~m1) | ((v >> (8u - s)) & m1));
                }
            }
        }
        d += rb;
    }
    return true;
}

void screen_set_store(screen_t *scr, void *mem, uint32_t bytes) {
    uint32_t need = SCREEN_STORE_BYTES(scr->cv.w, scr->cv.h);
    scr->store_ok = 0;
    scr->store = (mem && bytes >= need) ? (uint8_t *)mem : 0;
    scr->store_slot = need / SCREEN_STORES;
    if (scr->store) {
        canvas1_init(&scr->c_backing, scr->store, scr->cv.w / 8u, scr->cv.w, scr->cv.h);
        canvas1_fill(&scr->c_backing, 0, 0, scr->cv.w - 1, scr->cv.h - 1, CANVAS1_WHITE);
        for (uint32_t i = 0; i < SCREEN_MAX_CANVASES; i++) {
            canvas1_init(&scr->canvases[i].backing, scr->store + i * scr->store_slot, scr->cv.w / 8u, scr->cv.w, scr->cv.h);
            canvas1_fill(&scr->canvases[i].backing, 0, 0, scr->cv.w - 1, scr->cv.h - 1, CANVAS1_WHITE);
        }
        for (uint32_t i = 0; i < SCREEN_MAX_READERS; i++) {
            uint32_t s_idx = SCREEN_MAX_CANVASES + i;
            canvas1_init(&scr->readers[i].backing, scr->store + s_idx * scr->store_slot, scr->cv.w / 8u, scr->cv.w, scr->cv.h);
            canvas1_fill(&scr->readers[i].backing, 0, 0, scr->cv.w - 1, scr->cv.h - 1, CANVAS1_WHITE);
        }
    }
}

/* `uxbench`'s screen check: 32-bit FNV-1a over a band of 16 rows of a
 * canvas (its visible width), and over a column of 32 pixels of its top 32
 * rows (menu bar and title bars). One at a time: the check runs on the
 * screen task, whose stack on the RP2350 is 2 KB. */
#define SCREEN_CHECK_BANDS  80u
#define SCREEN_CHECK_CHUNKS 40u
LCDTERM_UTEXT static uint32_t canvas_band_hash(const canvas1_t *cv, unsigned band) {
    uint32_t h = 2166136261u;
    for (unsigned y = band * 16u; y < band * 16u + 16u && y < cv->h; y++) {
        const uint8_t *row = cv->fb + (uint32_t)y * cv->stride;
        for (unsigned b = 0; b < cv->w / 8u; b++) { h ^= row[b]; h *= 16777619u; }
    }
    return h;
}

LCDTERM_UTEXT static uint32_t canvas_chunk_hash(const canvas1_t *cv, unsigned c) {
    uint32_t h = 2166136261u;
    for (unsigned y = 0; y < 32u && y < cv->h; y++) {
        const uint8_t *row = cv->fb + (uint32_t)y * cv->stride + c * 4u;
        for (unsigned b = 0; b < 4u; b++) { h ^= row[b]; h *= 16777619u; }
    }
    return h;
}

LCDTERM_UTEXT static void blit_canvas_backing(screen_t *scr, uint8_t slot,
                                              int tile_screen_x, int tile_screen_y,
                                              int tile_w, int tile_h) {
    if (!scr->store || slot >= SCREEN_STORES) return;
    int W = tile_w;
    int H = tile_h;
    if (W <= 0 || H <= 0) return;

    int X = tile_screen_x;
    int Y = tile_screen_y;
    int cv_w = (int)scr->cv.w;
    int cv_h = (int)scr->cv.h;

    int x0 = (X < 0) ? -X : 0;
    int x1 = (X + W > cv_w) ? (cv_w - X - 1) : (W - 1);
    if (x0 > x1) return;

    int y0 = (Y < 0) ? -Y : 0;
    int y1 = (Y + H > cv_h) ? (cv_h - Y - 1) : (H - 1);
    if (y0 > y1) return;

    const uint8_t *src_fb = scr->store + (uint32_t)slot * scr->store_slot;
    uint32_t src_stride = scr->cv.w / 8u;
    int len = x1 - x0 + 1;

    for (int y = y0; y <= y1; y++) {
        int sy = Y + y;
        int sx0 = X + x0;
        const uint8_t *srow = src_fb + (uint32_t)y * src_stride;
        uint8_t *drow = scr->cv.fb + (uint32_t)sy * scr->cv.stride;
        int k = 0;

        /* Align destination to byte boundary */
        while (((sx0 + k) & 7) != 0 && k < len) {
            int tx = x0 + k;
            int sx = sx0 + k;
            uint8_t bit = (uint8_t)((srow[tx >> 3] >> (tx & 7)) & 1u);
            uint8_t mask = (uint8_t)(1u << (sx & 7));
            if (bit) drow[sx >> 3] |= mask;
            else drow[sx >> 3] &= (uint8_t)~mask;
            k++;
        }

        /* Fast byte transfers */
        int tx_shift = (x0 + k) & 7;
        if (tx_shift == 0) {
            while (k + 8 <= len) {
                drow[(sx0 + k) >> 3] = srow[(x0 + k) >> 3];
                k += 8;
            }
        } else {
            while (k + 8 <= len) {
                int sb = (x0 + k) >> 3;
                uint8_t v = (uint8_t)((srow[sb] >> tx_shift) | (srow[sb + 1] << (8 - tx_shift)));
                drow[(sx0 + k) >> 3] = v;
                k += 8;
            }
        }

        /* Trailing bits */
        while (k < len) {
            int tx = x0 + k;
            int sx = sx0 + k;
            uint8_t bit = (uint8_t)((srow[tx >> 3] >> (tx & 7)) & 1u);
            uint8_t mask = (uint8_t)(1u << (sx & 7));
            if (bit) drow[sx >> 3] |= mask;
            else drow[sx >> 3] &= (uint8_t)~mask;
            k++;
        }
    }
}

LCDTERM_UTEXT static void clear_ribbon_background(const screen_t *scr) {
    const canvas1_t *cv = &scr->cv;
    int w = (int)cv->w;
    int h = (int)cv->h;
    if (h > SCREEN_MENU_H) {
        canvas1_fill(cv, 0, SCREEN_MENU_H, w - 1, h - 1, CANVAS1_GREY);
    }
}

/* During animation: clear only desktop areas outside visible windows,
 * strictly preserving window interiors so the screen never blackens out. */
LCDTERM_UTEXT static void clear_ribbon_gaps(const screen_t *scr) {
    const canvas1_t *cv = &scr->cv;
    int w = (int)cv->w;
    int h = (int)cv->h;
    if (h <= SCREEN_MENU_H) return;
    if (axis_y(scr)) {                       /* down the screen the ribbon jumps: nothing moves */
        clear_ribbon_background(scr);
        return;
    }
    int tile_y1 = tile_y1_x(scr);
    if (tile_y1 >= h) tile_y1 = h - 1;

    /* The thin strip between menu bar and window tiles (rows 18..21) */
    if (SCREEN_TILE_Y > SCREEN_MENU_H) {
        canvas1_fill(cv, 0, SCREEN_MENU_H, w - 1, SCREEN_TILE_Y - 1, CANVAS1_GREY);
    }

    int32_t xv = scr->ribbon.m_view;
    struct { int x0, x1; } spans[RIBBON_MAX_WINDOWS];
    uint8_t nspans = 0;
    for (uint8_t i = 0; i < scr->ribbon.count && nspans < RIBBON_MAX_WINDOWS; i++) {
        int32_t x0 = scr->ribbon.wins[i].m0 - xv;
        int32_t x1 = scr->ribbon.wins[i].m1 - xv + 1; /* include shadow */
        if (x1 < 0 || x0 >= w) continue;
        if (x0 < 0) x0 = 0;
        if (x1 >= w) x1 = w - 1;
        spans[nspans].x0 = (int)x0;
        spans[nspans].x1 = (int)x1;
        nspans++;
    }

    /* Insertion sort by x0 */
    for (uint8_t i = 1; i < nspans; i++) {
        int k0 = spans[i].x0, k1 = spans[i].x1;
        int j = (int)i - 1;
        while (j >= 0 && spans[j].x0 > k0) {
            spans[j + 1] = spans[j];
            j--;
        }
        spans[j + 1].x0 = k0;
        spans[j + 1].x1 = k1;
    }

    /* Fill horizontal gaps between window spans from SCREEN_TILE_Y to tile_y1 + 1 */
    int fill_y1 = tile_y1 + 1 < h ? tile_y1 + 1 : h - 1;
    int cur_x = 0;
    for (uint8_t i = 0; i < nspans; i++) {
        if (spans[i].x0 > cur_x) {
            canvas1_fill(cv, cur_x, SCREEN_TILE_Y, spans[i].x0 - 1, fill_y1, CANVAS1_GREY);
        }
        if (spans[i].x1 + 1 > cur_x) {
            cur_x = spans[i].x1 + 1;
        }
    }
    if (cur_x < w) {
        canvas1_fill(cv, cur_x, SCREEN_TILE_Y, w - 1, fill_y1, CANVAS1_GREY);
    }

    /* Under each window of a stack, down to the next one (or the tiles' foot). */
    for (uint8_t i = 0; i < scr->ribbon.count; i++) {
        if (!screen_win_shown(scr, i)) continue;
        int x0, y0, x1, y1;
        screen_win_frame(scr, i, &x0, &y0, &x1, &y1);
        int below = fill_y1;
        uint8_t next = (uint8_t)(i + 1u);
        while (next < ribbon_col_end(&scr->ribbon, i) && !screen_win_shown(scr, next)) next++;
        if (next < ribbon_col_end(&scr->ribbon, i)) {
            int nx0, ny0, nx1, ny1;
            screen_win_frame(scr, next, &nx0, &ny0, &nx1, &ny1);
            below = ny0 - 1;
        }
        if (x0 < 0) x0 = 0;
        if (x1 + 2 >= w) x1 = w - 3;
        if (y1 + 1 <= below && x0 <= x1 + 2) canvas1_fill(cv, x0, y1 + 1, x1 + 2, below, CANVAS1_GREY);
    }

    /* Bottom margin below window tiles, if any */
    if (tile_y1 + 2 < h) {
        canvas1_fill(cv, 0, tile_y1 + 2, w - 1, h - 1, CANVAS1_GREY);
    }
}

LCDTERM_UTEXT static bool place(screen_t *scr, unsigned layout);
LCDTERM_UTEXT static void draw_menu(screen_t *scr);
LCDTERM_UTEXT static const char *win_title(const screen_t *scr, uint8_t i);

/* Over a full-screen window, in the top SCREEN_FS_BAND rows: the menu bar
 * and the window's title bar (revealed from the top edge: a tap or click on
 * the title bar leaves full screen), or the hint how to leave it. */
LCDTERM_UTEXT static void draw_fs_overlay(screen_t *scr) {
    uint8_t fs = fs_win(scr);
    if (fs == RIBBON_NONE || !scr->fs_overlay) return;
    const canvas1_t *cv = &scr->cv;
    const int s = CHROME_SCALE;
    int w = (int)cv->w;
    if (scr->fs_overlay & SCREEN_FS_REVEAL) {
        draw_menu(scr);
        canvas1_fill(cv, 0, SCREEN_MENU_H, w - 1, SCREEN_FS_BAND - 1, CANVAS1_GREY);
        const ribbon_win_t *rw = &scr->ribbon.wins[fs];
        bool can_close = !(rw->type == RIBBON_WIN_TERM && rw->vterm_id == 0) && !(rw->flags & RIBBON_FLAG_NO_CLOSE);
        draw_titlebar(cv, 0, SCREEN_TILE_Y, w - 1, win_title(scr, fs), true, can_close ? TB_CLOSE : 0u);
        return;
    }
    uint32_t n = cstr_len(scr->fs_hint);
    unsigned len = canvas1_text_len(scr->fs_hint, n);
    int bw = (int)len * (int)FONT_CELL_W + 16 * s, bh = (int)FONT_CELL_H + 8 * s;
    if (bw > w) bw = w;
    int x0 = (w - bw) / 2, y0 = 6 * s;
    canvas1_fill(cv, x0, y0, x0 + bw - 1, y0 + bh - 1, CANVAS1_WHITE);
    canvas1_hline(cv, x0, x0 + bw - 1, y0, CANVAS1_BLACK);
    canvas1_hline(cv, x0, x0 + bw - 1, y0 + bh - 1, CANVAS1_BLACK);
    canvas1_vline(cv, x0, y0, y0 + bh - 1, CANVAS1_BLACK);
    canvas1_vline(cv, x0 + bw - 1, y0, y0 + bh - 1, CANVAS1_BLACK);
    chrome_text(cv, x0 + 8 * s, y0 + 4 * s, scr->fs_hint, n, len, 0, FONT_CELL_H, false);
}


/* --- The title-bar menu --------------------------------------------------
 * A long press or a right click on a title bar opens it under the press, a
 * Classic Mac pull-down: the window's widths (its height in a stack), its
 * moves, joining a column or leaving a stack, full screen, close -- each
 * with its key, the current width and height ticked, what cannot apply
 * dimmed. A tap or click on an item does it; anywhere else closes it. Drawn
 * by the screen over everything, so it is in the frame (a compositor draws
 * it over its surfaces: screen_overlay_rect()). */
enum {
    MI_W25 = 1, MI_W12, MI_W23, MI_WFULL, MI_ONEUP, MI_PAIR,
    MI_H13, MI_H12, MI_H23,
    MI_MOVE_L, MI_MOVE_R, MI_MOVE_U, MI_MOVE_D,
    MI_JOIN_L, MI_JOIN_R, MI_LEAVE_L, MI_LEAVE_R,
    MI_FULLSCREEN, MI_CLOSE, MI_COUNT
};

typedef struct { char label[18]; char key[15]; } menu_text_t;

/* Index MI_*; in the terminal domain's constants (no string literal is). */
static const menu_text_t k_menu_text[MI_COUNT] LCDTERM_URODATA = {
    { "", "" },
    { "2/5 Width", "" }, { "1/2 Width", "" }, { "2/3 Width", "" }, { "Full Width", "Cmd+F" },
    { "Alone", "Cmd+F" }, { "One of a Pair", "" },
    { "1/3 Height", "" }, { "1/2 Height", "" }, { "2/3 Height", "" },
    { "Move Left", "Ctrl+Cmd+Left" }, { "Move Right", "Ctrl+Cmd+Right" },
    { "Move Up", "Ctrl+Cmd+Up" }, { "Move Down", "Ctrl+Cmd+Down" },
    { "Join Left", "Cmd+[" }, { "Join Right", "Cmd+]" },
    { "Leave Stack Left", "Cmd+[" }, { "Leave Stack Right", "Cmd+]" },
    { "Full Screen", "Shift+Cmd+F" }, { "Close", "Cmd+Q" },
};

LCDTERM_UTEXT static int menu_item_h(void) { return (int)FONT_CELL_H + 4 * (int)CHROME_SCALE; }
LCDTERM_UTEXT static int menu_sep_h(void) { return 7 * (int)CHROME_SCALE; }

/* The window the menu is open for, or RIBBON_NONE (none, or it is gone). */
LCDTERM_UTEXT static uint8_t menu_win(const screen_t *scr) {
    if (scr->menu_type == RIBBON_WIN_EMPTY) return RIBBON_NONE;
    for (uint8_t i = 0; i < scr->ribbon.count; i++)
        if (scr->ribbon.wins[i].type == scr->menu_type && scr->ribbon.wins[i].vterm_id == scr->menu_id) return i;
    return RIBBON_NONE;
}

LCDTERM_UTEXT static void menu_add(screen_t *scr, uint8_t item, bool dim, bool tick, bool sep) {
    if (scr->menu_n >= SCREEN_MENU_MAX) return;
    uint16_t bit = (uint16_t)(1u << scr->menu_n);
    scr->menu_item[scr->menu_n] = item;
    if (dim) scr->menu_dim |= bit;
    if (tick) scr->menu_tick |= bit;
    if (sep) scr->menu_sep |= bit;
    scr->menu_n++;
}

/* The menu for window idx, its box from (px, y): what applies to the window
 * now, the box kept on the screen. */
LCDTERM_UTEXT static void menu_build(screen_t *scr, uint8_t idx, int px, int y) {
    ribbon_t *r = &scr->ribbon;
    const ribbon_win_t *w = &r->wins[idx];
    scr->menu_type = w->type;
    scr->menu_id = w->vterm_id;
    scr->menu_n = 0;
    scr->menu_hl = -1;
    scr->menu_dim = scr->menu_tick = scr->menu_sep = 0;
    uint8_t f = ribbon_col_first(r, idx), e = ribbon_col_end(r, idx);
    ribbon_size_t full = ribbon_size_full(r);
    if (axis_y(scr)) {
        menu_add(scr, MI_ONEUP, false, w->size >= full, false);
        menu_add(scr, MI_PAIR, false, w->size < full, false);
        menu_add(scr, MI_MOVE_U, idx == 0, false, true);
        menu_add(scr, MI_MOVE_D, idx + 1u >= r->count, false, false);
    } else {
        uint16_t sw = r->screen_w;
        menu_add(scr, MI_W25, false, w->size == RIBBON_COLS_TWO_FIFTHS(sw), false);
        menu_add(scr, MI_W12, false, w->size == RIBBON_COLS_HALF(sw), false);
        menu_add(scr, MI_W23, false, w->size == RIBBON_COLS_TWO_THIRDS(sw), false);
        menu_add(scr, MI_WFULL, false, w->size >= full, false);
        if (e - f > 1) {
            uint8_t now = ribbon_share_now(r, idx);
            menu_add(scr, MI_H13, false, now == RIBBON_SHARE_THIRD, true);
            menu_add(scr, MI_H12, false, now == RIBBON_SHARE_HALF, false);
            menu_add(scr, MI_H23, false, now == RIBBON_SHARE_TWO_THIRDS, false);
        }
        menu_add(scr, MI_MOVE_L, f == 0, false, true);
        menu_add(scr, MI_MOVE_R, e >= r->count, false, false);
        uint8_t deep = ribbon_stack_max(r);
        if (e - f > 1) {
            menu_add(scr, MI_LEAVE_L, false, false, true);
            menu_add(scr, MI_LEAVE_R, false, false, false);
        } else {
            bool left = f > 0 && f - ribbon_col_first(r, (uint8_t)(f - 1u)) < deep;
            bool right = e < r->count && ribbon_col_end(r, e) - e < deep;
            menu_add(scr, MI_JOIN_L, !left, false, true);
            menu_add(scr, MI_JOIN_R, !right, false, false);
        }
    }
    bool can_close = !(w->type == RIBBON_WIN_TERM && w->vterm_id == 0) && !(w->flags & RIBBON_FLAG_NO_CLOSE);
    menu_add(scr, MI_FULLSCREEN, false, false, true);
    menu_add(scr, MI_CLOSE, !can_close, false, false);

    unsigned lmax = 0, kmax = 0;
    for (uint8_t i = 0; i < scr->menu_n; i++) {
        const menu_text_t *t = &k_menu_text[scr->menu_item[i]];
        unsigned l = cstr_len(t->label), k = cstr_len(t->key);
        if (l > lmax) lmax = l;
        if (k > kmax) kmax = k;
    }
    const int s = CHROME_SCALE, cw = (int)FONT_CELL_W;
    int mw = cw * (int)(2u + lmax + 3u + kmax + 1u) + 2 * s;
    int mh = 2 * s;
    for (uint8_t i = 0; i < scr->menu_n; i++) mh += menu_item_h() + ((scr->menu_sep & (1u << i)) ? menu_sep_h() : 0);
    mh += 2 * s;
    int sw = (int)scr->cv.w, sh = (int)scr->cv.h;
    if (mw > sw - 4 * s) mw = sw - 4 * s;
    int x0 = px - 8 * s, y0 = y;
    if (x0 + mw + 2 * s > sw) x0 = sw - mw - 2 * s;
    if (x0 < 0) x0 = 0;
    if (y0 + mh + 2 * s > sh) y0 = sh - mh - 2 * s;
    if (y0 < SCREEN_MENU_H) y0 = SCREEN_MENU_H;
    scr->menu_x0 = (int16_t)x0;
    scr->menu_y0 = (int16_t)y0;
    scr->menu_x1 = (int16_t)(x0 + mw - 1 + 2 * s);    /* the shadow's */
    scr->menu_y1 = (int16_t)(y0 + mh - 1 + 2 * s);
}

/* Item i's rows on the screen. */
LCDTERM_UTEXT static void menu_item_rows(const screen_t *scr, int i, int *y0, int *y1) {
    int y = scr->menu_y0 + 2 * (int)CHROME_SCALE;
    for (int k = 0; k <= i; k++) {
        if (scr->menu_sep & (1u << k)) y += menu_sep_h();
        if (k == i) break;
        y += menu_item_h();
    }
    *y0 = y;
    *y1 = y + menu_item_h() - 1;
}

/* The item at (x, y), or -1 (outside, or between items). */
LCDTERM_UTEXT static int menu_hit(const screen_t *scr, int x, int y) {
    const int s = CHROME_SCALE;
    if (x < scr->menu_x0 || x > scr->menu_x1 - 2 * s || y < scr->menu_y0 || y > scr->menu_y1 - 2 * s) return -1;
    for (int i = 0; i < (int)scr->menu_n; i++) {
        int a, b;
        menu_item_rows(scr, i, &a, &b);
        if (y >= a && y <= b) return i;
    }
    return -1;
}

LCDTERM_UTEXT static void draw_wm_menu(screen_t *scr) {
    if (menu_win(scr) == RIBBON_NONE) return;
    const canvas1_t *cv = &scr->cv;
    const int s = CHROME_SCALE, cw = (int)FONT_CELL_W;
    int x0 = scr->menu_x0, y0 = scr->menu_y0, x1 = scr->menu_x1 - 2 * s, y1 = scr->menu_y1 - 2 * s;
    canvas1_fill(cv, x1 + 1, y0 + 2 * s, x1 + 2 * s, y1 + 2 * s, CANVAS1_BLACK);   /* the shadow */
    canvas1_fill(cv, x0 + 2 * s, y1 + 1, x1 + 2 * s, y1 + 2 * s, CANVAS1_BLACK);
    /* The border and the inside, never the whole box black first: on a
     * screen scanned out as it is drawn (the VisionFive 2's) that blinked. */
    canvas1_fill(cv, x0, y0, x1, y0 + s - 1, CANVAS1_BLACK);
    canvas1_fill(cv, x0, y1 - s + 1, x1, y1, CANVAS1_BLACK);
    canvas1_fill(cv, x0, y0, x0 + s - 1, y1, CANVAS1_BLACK);
    canvas1_fill(cv, x1 - s + 1, y0, x1, y1, CANVAS1_BLACK);
    canvas1_fill(cv, x0 + s, y0 + s, x1 - s, y1 - s, CANVAS1_WHITE);
    for (int i = 0; i < (int)scr->menu_n; i++) {
        const menu_text_t *t = &k_menu_text[scr->menu_item[i]];
        int a, b;
        menu_item_rows(scr, i, &a, &b);
        if (scr->menu_sep & (1u << i)) {
            int ly = a - menu_sep_h() / 2 - 1;
            for (int x = x0 + s; x <= x1 - s; x += 2) canvas1_fill(cv, x, ly, x, ly + s - 1, CANVAS1_BLACK);
        }
        int ty = a + 2 * s;
        uint32_t ln = cstr_len(t->label), kn = cstr_len(t->key);
        chrome_text(cv, x0 + s + 2 * cw, ty, t->label, ln, canvas1_text_len(t->label, ln), 0, FONT_CELL_H, false);
        if (kn) {
            unsigned kl = canvas1_text_len(t->key, kn);
            chrome_text(cv, x1 - s - cw - (int)kl * cw, ty, t->key, kn, kl, 0, FONT_CELL_H, false);
        }
        if (scr->menu_tick & (1u << i)) {
            /* a check mark in the left column */
            int cx = x0 + s + cw / 2, cy = (a + b) / 2;
            for (int k = 0; k < s; k++) {
                canvas1_line(cv, cx, cy + k, cx + 3 * s, cy + 3 * s + k, CANVAS1_BLACK);
                canvas1_line(cv, cx + 3 * s, cy + 3 * s + k, cx + 8 * s, cy - 4 * s + k, CANVAS1_BLACK);
            }
        }
        if (scr->menu_dim & (1u << i)) {
            /* dimmed: every other pixel of the text back to white */
            for (int y = a; y <= b; y++)
                for (int x = x0 + s + ((y & 1) ? 1 : 0); x <= x1 - s; x += 2) canvas1_fill(cv, x, y, x, y, CANVAS1_WHITE);
        } else if (i == scr->menu_hl) {
            canvas1_invert(cv, x0 + s, a, x1 - s, b);
        }
    }
}

/* The overlays again over what was just drawn under them (a terminal's
 * output, a view's update): the full-screen hint or bars, the menu. */
LCDTERM_UTEXT static void draw_fs_overlay(screen_t *scr);
LCDTERM_UTEXT static void overlays_redraw(screen_t *scr) {
    if (scr->fs_overlay) draw_fs_overlay(scr);
    if (scr->menu_type != RIBBON_WIN_EMPTY) draw_wm_menu(scr);
}

LCDTERM_UTEXT bool screen_overlay_rect(const screen_t *scr, int *x0, int *y0, int *x1, int *y1) {
    bool any = false;
    if (menu_win(scr) != RIBBON_NONE) {
        *x0 = scr->menu_x0; *y0 = scr->menu_y0; *x1 = scr->menu_x1; *y1 = scr->menu_y1;
        any = true;
    }
    int band = screen_overlay_band(scr);
    if (band > 0) {
        if (!any) { *x0 = 0; *y0 = 0; *x1 = (int)scr->cv.w - 1; *y1 = band - 1; }
        else { *x0 = 0; *y0 = 0; *x1 = (int)scr->cv.w - 1; if (*y1 < band - 1) *y1 = band - 1; }
        any = true;
    }
    return any;
}

/* Every pixel again. The canvas comes back blank, so its damage moves on --
 * unless `restore` and its layout's store has it (38.8). */
LCDTERM_UTEXT static void draw_all_from(screen_t *scr, bool restore) {
    const canvas1_t *cv = &scr->cv;
    (void)place(scr, scr->layout);
    uint8_t fs = fs_win(scr);
    if (scr->layout == SCREEN_LAYOUT_FULLSCREEN && (fs == RIBBON_NONE || scr->ribbon.wins[fs].type == RIBBON_WIN_CANVAS)) {
        /* A full-screen canvas: no tiles, chrome or menu bar. Its picture
         * from its store where it has one (the program draws an RGB565
         * one itself), the overlay over it. */
        if (fs != RIBBON_NONE) {
            uint8_t cid = scr->ribbon.wins[fs].vterm_id;
            if (cid < SCREEN_MAX_CANVASES && scr->canvases[cid].in_use && scr->store &&
                scr->canvases[cid].format != CANVAS_FMT_RGB565)
                blit_canvas_backing(scr, cid, 0, 0, (int)cv->w, (int)cv->h);
        }
        draw_fs_overlay(scr);
        draw_wm_menu(scr);
        return;
    }
    if (fs != RIBBON_NONE) {
        canvas1_fill(cv, 0, 0, (int)cv->w - 1, (int)cv->h - 1, CANVAS1_WHITE);   /* a terminal or a view, alone */
    } else if (scr->animating) {
        clear_ribbon_gaps(scr);
    } else {
        clear_ribbon_background(scr);
    }

    if (scr->ribbon.count > 0) {
        /* Draw window tiles: inactive windows first, then active window on top */
        for (uint8_t pass = 0; pass < 2; pass++) {
            for (uint8_t i = 0; i < scr->ribbon.count; i++) {
                bool is_active = (i == scr->ribbon.active_idx);
                if ((pass == 0 && is_active) || (pass == 1 && !is_active)) continue;
                const ribbon_win_t *w = &scr->ribbon.wins[i];
                if (screen_win_shown(scr, i) && i != fs) {
                    int x0, y0, x1, y1;
                    screen_win_frame(scr, i, &x0, &y0, &x1, &y1);
                    const char *title = win_title(scr, i);
                    bool can_close = !(w->type == RIBBON_WIN_TERM && w->vterm_id == 0) &&
                                     !(w->flags & RIBBON_FLAG_NO_CLOSE);
                    draw_tile(cv, x0, y0, x1, y1, title, is_active, (can_close ? TB_CLOSE : 0u) | TB_ZOOM);
                }
            }
        }

        /* Blit backing stores for visible canvas and reader windows: inactive first, then active on top */
        for (uint8_t pass = 0; pass < 2; pass++) {
            for (uint8_t i = 0; i < scr->ribbon.count; i++) {
                bool is_active = (i == scr->ribbon.active_idx);
                if ((pass == 0 && is_active) || (pass == 1 && !is_active)) continue;
                const ribbon_win_t *w = &scr->ribbon.wins[i];
                if (screen_win_shown(scr, i)) {
                    int ccx, ccy, cw_w, cw_h;
                    screen_win_content(scr, i, &ccx, &ccy, &cw_w, &cw_h);
                    if (cw_w > 0 && cw_h > 0) {
                        if (w->type == RIBBON_WIN_CANVAS) {
                            uint8_t cid = w->vterm_id;
                            bool restored = false;
                            bool backed = cid < SCREEN_MAX_CANVASES && scr->canvases[cid].in_use && scr->store;
                            if (restore) {
                                restored = store_restore(scr);
                            }
                            if (restored || scr->animating || (backed && (!restore || scr->canvases[cid].drawn_w == (uint16_t)cw_w))) {
                                blit_canvas_backing(scr, cid, ccx, ccy, cw_w, cw_h);
                                if (backed && !scr->animating) scr->canvases[cid].drawn_w = (uint16_t)cw_w;
                            } else {
                                canvas1_fill(cv, ccx, ccy, ccx + cw_w - 1, ccy + cw_h - 1, CANVAS1_WHITE);
                                if (backed) {
                                    canvas1_fill(&scr->canvases[cid].backing, 0, 0, scr->cv.w - 1, scr->cv.h - 1, CANVAS1_WHITE);
                                    scr->canvases[cid].drawn_w = (uint16_t)cw_w;
                                }
                                scr->damage++;
                            }
                        } else if (ribbon_is_view(w->type)) {
                            uint8_t rid = w->vterm_id;
                            bool backed = rid < SCREEN_MAX_READERS && scr->readers[rid].in_use && scr->store;
                            int vh = cw_h - screen_osk_rows(scr, i);   /* above the keyboard, if it is out here */
                            if (backed && vh > 0) {
                                blit_canvas_backing(scr, SCREEN_MAX_CANVASES + rid, ccx, ccy, cw_w, vh);
                            } else {
                                canvas1_fill(cv, ccx, ccy, ccx + cw_w - 1, ccy + cw_h - 1, CANVAS1_WHITE);
                            }
                        }
                    }
                }
            }
        }
    } else {
        if (has_text(scr)) draw_tile(cv, scr->fx0, scr->fy0, scr->fx1, scr->fy1, scr->vt.title, true, 0u);
        if (has_canvas(scr)) {
            draw_tile(cv, scr->cx0, scr->cy0, scr->cx1, scr->cy1, scr->ctitle, false, TB_CLOSE);
            if (!restore || !store_restore(scr)) {
                canvas1_fill(cv, scr->cx0 + 1, scr->cy0 + SCREEN_TITLEBAR_H, scr->cx1 - 1, scr->cy1 - 1, CANVAS1_WHITE);
                scr->damage++;
            }
        }
    }
    vtterm_t *avt = active_vt(scr);
    scr->title_drawn = avt->title_seq;
    if (!scr->animating && fs == RIBBON_NONE) {
        draw_menu(scr);
    }
    if (scr->ribbon.count > 0) {
        int active_vid = window_vterm(scr, scr->ribbon.active_idx);
        for (uint32_t t = 0; t < SCREEN_MAX_TERMS; t++) {
            if (scr->terms[t].in_use && !scr->terms[t].vt.hidden && scr->terms[t].vterm_id != active_vid) {
                vtterm_repaint(&scr->terms[t].vt);
            }
        }
        for (uint32_t t = 0; t < SCREEN_MAX_TERMS; t++) {
            if (scr->terms[t].in_use && !scr->terms[t].vt.hidden && scr->terms[t].vterm_id == active_vid) {
                vtterm_repaint(&scr->terms[t].vt);
            }
        }
#if defined(TOUCH_PRESENT)
        if (scr->ribbon.active_idx < scr->ribbon.count) {
            const ribbon_win_t *act_w = &scr->ribbon.wins[scr->ribbon.active_idx];
            bool here = screen_osk_rows(scr, scr->ribbon.active_idx) > 0;
            if ((act_w->type == RIBBON_WIN_TERM || here) && screen_win_shown(scr, scr->ribbon.active_idx)) {
                int vx0, fy0, vx1, tile_y1;
                screen_win_frame(scr, scr->ribbon.active_idx, &vx0, &fy0, &vx1, &tile_y1);
                int win_w = vx1 - vx0 - 1;
                if (win_w > 0) {
                    if (here) {
                        int osk_h = osk_get_height();
                        int osk_y0 = tile_y1 - osk_h;
                        osk_draw(cv, vx0 + 1, osk_y0, win_w, osk_h, scr->osk_modifiers, scr->osk_pressed);
                    } else if (act_w->type == RIBBON_WIN_TERM) {
                        int sc = (int)CHROME_SCALE;
                        int btn_w = 64 * sc;
                        int btn_h = 22 * sc;
                        int btn_x = vx1 - btn_w - 6 * sc;
                        int btn_y = tile_y1 - btn_h - 6 * sc;
                        osk_draw_toggle_button(cv, btn_x, btn_y, btn_w, btn_h);
                    }
                }
            }
        }
#endif
    } else {
        vtterm_repaint(&scr->vt);
    }
    draw_fs_overlay(scr);
    draw_wm_menu(scr);
}

/* Window i's title as its title bar shows it: a canvas's name, a
 * terminal's own title, a view's. */
LCDTERM_UTEXT static const char *win_title(const screen_t *scr, uint8_t i) {
    const ribbon_win_t *w = &scr->ribbon.wins[i];
    const char *title = w->title;
    if (w->type == RIBBON_WIN_CANVAS) {
        uint8_t cid = w->vterm_id;
        if (cid < SCREEN_MAX_CANVASES && scr->canvases[cid].name[0]) title = scr->canvases[cid].name;
        else if (scr->ctitle[0]) title = scr->ctitle;
    } else if (w->type == RIBBON_WIN_TERM) {
        int t = screen_find_term(scr, w->vterm_id);
        if (t >= 0 && scr->terms[t].vt.title[0]) title = scr->terms[t].vt.title;
    } else if (ribbon_is_view(w->type)) {
        uint8_t rid = w->vterm_id;
        if (rid < SCREEN_MAX_READERS && scr->readers[rid].title[0]) title = scr->readers[rid].title;
    }
    return title;
}

LCDTERM_UTEXT static void draw_all(screen_t *scr) {
    draw_all_from(scr, false);
}

/* The tiles' geometry for `layout` (screen.h's table), and the text window
 * moved and resized to match. False for a split the screen is too narrow
 * for. */
LCDTERM_UTEXT static bool place(screen_t *scr, unsigned layout) {
    int C = scr->cv.w / (int)FONT_CELL_W;
    scr->layout = (uint8_t)layout;

    /* A terminal without a window draws nowhere. Its vt still pointed at
     * the place its window had last been, and wrote over whatever window
     * was there now -- the root terminal's, after Super+W closed its window
     * (now refused), and any whose window a closed vterm left behind. */
    for (uint32_t t = 0; t < SCREEN_MAX_TERMS; t++) {
        if (scr->terms[t].in_use && ribbon_find_vterm(&scr->ribbon, scr->terms[t].vterm_id) < 0)
            vtterm_set_hidden(&scr->terms[t].vt, true);
    }

    /* Position all terminal windows in the ribbon */
    for (uint8_t i = 0; i < scr->ribbon.count; i++) {
        ribbon_win_t *w = &scr->ribbon.wins[i];
        if (w->type != RIBBON_WIN_TERM) continue;

        int t = screen_find_term(scr, w->vterm_id);
        if (t < 0) t = screen_alloc_term(scr, w->vterm_id);
        if (t < 0) continue;

        int x0, y0, x1, y1;
        screen_win_frame(scr, i, &x0, &y0, &x1, &y1);
        bool visible = has_text(scr) && screen_win_shown(scr, i) && x1 >= 0;
        if (!visible) {
            vtterm_set_hidden(&scr->terms[t].vt, true);
            continue;
        }

        int col_off = 0;
        int c0 = 1;
        int win_c = (int)w->size;
        unsigned term_rows = SCREEN_TEXT_ROWS(scr->cv.h);
        int text_y = SCREEN_TEXT_Y;

        bool full = i == fs_win(scr);
        if (full) {
            /* Full screen: the grid of the screen, from its top-left cell. */
            c0 = 0;
            win_c = (int)scr->cv.w / (int)FONT_CELL_W;
            if (win_c > (int)scr->cap_cols) win_c = (int)scr->cap_cols;
            term_rows = (unsigned)scr->cv.h / FONT_CELL_H;
            if (term_rows > scr->cap_rows) term_rows = scr->cap_rows;
            text_y = 0;
        } else if (!axis_y(scr)) {
            /* Across: its rows in its column, from its own title bar. */
            term_rows = frame_rows(y0, y1);
            text_y = y0 + (SCREEN_TEXT_Y - SCREEN_TILE_Y);
        }
        if (full) {
        } else if (axis_y(scr)) {
            /* Down the screen: the whole width, the window's rows. */
            win_c = (int)scr->full_cols;
            term_rows = w->size;
            text_y = y0 + (SCREEN_TEXT_Y - SCREEN_TILE_Y);
        } else if (x0 >= (int)RIBBON_BORDER_PAD) {
            c0 = (int)((x0 + (int)FONT_CELL_W - 1) / (int)FONT_CELL_W);
            col_off = 0;
            int max_c = C - 1 - c0;
            if (max_c < 1) {                /* only its frame is on screen */
                vtterm_set_hidden(&scr->terms[t].vt, true);
                continue;
            }
            if (win_c > max_c) win_c = max_c;
        } else {
            c0 = 1;
            col_off = (int)(((int)RIBBON_BORDER_PAD - x0) / (int)FONT_CELL_W);
            if (col_off < 0) col_off = 0;
            if (col_off >= (int)w->size) {
                vtterm_set_hidden(&scr->terms[t].vt, true);
                continue;
            }
            win_c = (int)w->size - col_off;
            int max_c = C - 1 - c0;
            if (win_c > max_c) win_c = max_c;
        }
        if (win_c < 1) win_c = 1;

        vtterm_set_logical_cols(&scr->terms[t].vt, (axis_y(scr) || full) ? (uint8_t)win_c : w->size);
        vtterm_set_col_offset(&scr->terms[t].vt, (uint16_t)col_off);

#if defined(TOUCH_PRESENT)
        if (screen_osk_rows(scr, i) > 0) {
            int osk_rows = osk_get_text_rows((int)FONT_CELL_H);
            if ((int)term_rows > osk_rows + 2) {
                term_rows -= (unsigned)osk_rows;
            }
        }
#endif

        fbtext_t text;
        fbtext_init(&text, scr->cv.fb + (uint32_t)text_y * scr->cv.stride + (uint32_t)c0 * FONT_CELL_BYTES, scr->cv.stride,
                    (unsigned)win_c, term_rows);
        text.xbyte = (uint16_t)(c0 * FONT_CELL_BYTES);
        text.whole_rows = full ? (win_c * (int)FONT_CELL_BYTES == (int)scr->cv.stride)
                               : (win_c == scr->full_cols && c0 == 1);
        vtterm_resize(&scr->terms[t].vt, &text);
        vtterm_set_hidden(&scr->terms[t].vt, false);

        if (w->vterm_id == window_vterm(scr, scr->ribbon.active_idx)) {
            scr->fx0 = (int16_t)x0;
            scr->fx1 = (int16_t)x1;
            scr->fy0 = (int16_t)y0;
            scr->fy1 = (int16_t)y1;
        }
    }

    /* Position canvas if present in ribbon */
    int c_idx = ribbon_find_canvas(&scr->ribbon);
    if (c_idx >= 0) {
        int cx0, cy0, cx1, cy1;
        screen_win_frame(scr, (unsigned)c_idx, &cx0, &cy0, &cx1, &cy1);
        if (scr->layout == SCREEN_LAYOUT_FULLSCREEN && fs_win(scr) != (uint8_t)c_idx) {
            /* another window covers the screen: the canvas draws to its store only */
            scr->cx0 = scr->cx1 = 0;
            scr->cy0 = scr->cy1 = 0;
            canvas1_window(&scr->cc, &scr->cv, 0, 0, 0, 0);
        } else if (scr->layout == SCREEN_LAYOUT_FULLSCREEN) {
            scr->cx0 = 0;
            scr->cx1 = (int16_t)(scr->cv.w - 1);
            scr->cy0 = 0;
            scr->cy1 = (int16_t)(scr->cv.h - 1);
            canvas1_window(&scr->cc, &scr->cv, 0, 0, scr->cv.w, scr->cv.h);
        } else {
            scr->cx0 = (int16_t)cx0;
            scr->cx1 = (int16_t)cx1;
            scr->cy0 = (int16_t)cy0;
            scr->cy1 = (int16_t)cy1;
            int cw_w = cx1 - cx0 - 1;
            int cw_h = (int)(scr->cy1 - scr->cy0 - SCREEN_TITLEBAR_H);
            if (cw_w < 0) cw_w = 0;
            if (cw_h < 0) cw_h = 0;
            if (cw_w == 0 || cw_h == 0) {
                canvas1_window(&scr->cc, &scr->cv, 0, 0, 0, 0);
            } else {
                canvas1_window(&scr->cc, &scr->cv, (int)scr->cx0 + 1, (int)scr->cy0 + SCREEN_TITLEBAR_H,
                               (unsigned)cw_w, (unsigned)cw_h);
            }
        }
    } else {
        scr->cx0 = scr->cx1 = 0;
        scr->cy0 = scr->cy1 = 0;
        canvas1_window(&scr->cc, &scr->cv, 0, 0, 0, 0);
    }

    scr->vt.text.fb = scr->terms[0].vt.text.fb;
    scr->vt.text.stride = scr->terms[0].vt.text.stride;
    scr->vt.text.cols = scr->terms[0].vt.text.cols;
    scr->vt.text.rows = scr->terms[0].vt.text.rows;
    scr->vt.text.xbyte = scr->terms[0].vt.text.xbyte;
    scr->vt.text.whole_rows = scr->terms[0].vt.text.whole_rows;
    scr->vt.hidden = scr->terms[0].vt.hidden;

    return true;
}

#if defined(CONFIG_ENABLE_RIBBON_ANIMATION) && CONFIG_ENABLE_RIBBON_ANIMATION && \
    ((defined(CONFIG_BOARD_RP2350) && defined(CONFIG_LCD_PCLK_GPIO)) || \
     (defined(CONFIG_BOARD_ESP32P4) && (defined(CONFIG_DSI_LCD_RST_GPIO) || defined(CONFIG_BOARD_TAB5))))
#define SCREEN_HAS_ANIMATION 1
#else
#define SCREEN_HAS_ANIMATION 0
#endif

#ifndef SYS_DELAY_US
#define SYS_DELAY_US 24
#endif

#ifndef SYS_LCD_SYNC
#define SYS_LCD_SYNC 29
#endif

LCDTERM_UTEXT static inline void lcdterm_delay_us(uint32_t us) {
#if defined(__riscv)
    register long r_a0 __asm__("a0") = SYS_DELAY_US;
    register long r_a1 __asm__("a1") = (long)us;
    __asm__ __volatile__("ecall" : "+r"(r_a0) : "r"(r_a1) : "memory");
#else
    (void)us;
#endif
}

#if (defined(CONFIG_PSRAM_BYTES) && !defined(CONFIG_BOARD_RP2350)) || defined(CONFIG_BOARD_VISIONFIVE2)
#define SCREEN_TTF_SUPPORT 1
#include "drivers/ttf_cache.h"
#else
#define SCREEN_TTF_SUPPORT 0
#endif

#if defined(CONFIG_BOARD_RP2350)
LCDTERM_UTEXT static inline void lcdterm_sync_pre(void) {
#if defined(__riscv)
    register long r_a0 __asm__("a0") = SYS_LCD_SYNC;
    register long r_a1 __asm__("a1") = 0;
    __asm__ __volatile__("ecall" : "+r"(r_a0) : "r"(r_a1) : "memory");
#endif
}

LCDTERM_UTEXT static inline void lcdterm_sync_post(void) {
#if defined(__riscv)
    register long r_a0 __asm__("a0") = SYS_LCD_SYNC;
    register long r_a1 __asm__("a1") = 1;
    __asm__ __volatile__("ecall" : "+r"(r_a0) : "r"(r_a1) : "memory");
#endif
}
#else
#include "drivers/lcdterm.h"
#endif

/* Six full frames under console_lock (the caller's, through the canvas
 * request): on the Tab5's rotated frame each costs ~87 ms -- re-rendering the
 * 1-bpp screen, converting every pixel of it, the flip -- so a slide holds the
 * console ~520-650 ms (`lockcheck`). Every pixel moves, so the conversion is
 * at the PSRAM's bandwidth; fewer frames or a faster PSRAM path are what
 * would shorten it. */
LCDTERM_UTEXT int screen_osk_rows(const screen_t *scr, unsigned idx) {
    if (!scr->osk_visible || idx != scr->ribbon.active_idx || idx >= scr->ribbon.count) return 0;
    const ribbon_win_t *w = &scr->ribbon.wins[idx];
    bool mine = w->type == RIBBON_WIN_TERM ? scr->osk_view_type == 0
              : ribbon_is_view(w->type) && w->type == scr->osk_view_type && w->vterm_id == scr->osk_view_id;
    return mine ? osk_get_height() : 0;
}

LCDTERM_UTEXT bool screen_window_at(const screen_t *scr, int x, int y, uint8_t *type, uint8_t *id, int *cx, int *cy) {
    if (scr->layout == SCREEN_LAYOUT_FULLSCREEN) {
        uint8_t fs = fs_win(scr);
        if (fs == RIBBON_NONE || !ribbon_is_view(scr->ribbon.wins[fs].type) || y < screen_overlay_band(scr)) return false;
        if (y >= (int)scr->cv.h - screen_osk_rows(scr, fs)) return false;            /* the keyboard's */
        *type = scr->ribbon.wins[fs].type;
        *id = scr->ribbon.wins[fs].vterm_id;
        *cx = x;
        *cy = y;
        return true;
    }
    for (uint8_t i = 0; i < scr->ribbon.count; i++) {
        if (!screen_win_shown(scr, i)) continue;
        const ribbon_win_t *w = &scr->ribbon.wins[i];
        int x0, y0, cw, ch;
        screen_win_content(scr, i, &x0, &y0, &cw, &ch);
        /* the last text row's bottom: the content's minus the frame's foot */
        int y1 = y0 + ch - 2;
        if (x < x0 || x > x0 + cw - 1 || y < y0 || y > y1) continue;
        if (ribbon_is_view(w->type) && y > y1 - screen_osk_rows(scr, i)) return false;   /* the keyboard's */
        *type = w->type;
        *id = w->vterm_id;
        *cx = x - x0;
        *cy = y - y0;
        return true;
    }
    return false;
}

LCDTERM_UTEXT bool screen_focused_window(const screen_t *scr, uint8_t *type, uint8_t *id) {
    if (scr->ribbon.count == 0 || scr->ribbon.active_idx >= scr->ribbon.count) return false;
    const ribbon_win_t *w = &scr->ribbon.wins[scr->ribbon.active_idx];
    *type = w->type;
    *id = w->vterm_id;
    return true;
}

#if defined(TOUCH_PRESENT)
/* Where the on-screen keyboard is: the focused terminal's window, its
 * bottom osk_get_height() rows. False when that window is not on screen. */
LCDTERM_UTEXT bool screen_osk_rect(const screen_t *scr, int *x0, int *y0, int *w, int *h) {
    if (scr->ribbon.active_idx >= scr->ribbon.count) return false;
    const ribbon_win_t *aw = &scr->ribbon.wins[scr->ribbon.active_idx];
    if (aw->type == RIBBON_WIN_TERM ? scr->osk_view_type != 0 : !screen_osk_rows(scr, scr->ribbon.active_idx)) return false;
    int vx0, fy0, vx1, tile_y1;
    screen_win_frame(scr, scr->ribbon.active_idx, &vx0, &fy0, &vx1, &tile_y1);
    int win_w = vx1 - vx0 - 1;
    if (win_w <= 0 || !screen_win_shown(scr, scr->ribbon.active_idx)) return false;
    *h = osk_get_height();
    *y0 = tile_y1 - *h;
    *x0 = vx0 + 1;
    *w = win_w;
    return true;
}
#endif

/* A full-screen canvas (a game) covers the screen only while its window has
 * the focus: when the focus moves to another window (a swipe from the
 * screen's edge, the keyboard, a minimap tap) the ribbon is back, with the
 * game's window in it, and when it moves back the game covers it again. The
 * game hears it from its window's FOCUS_LOST and pauses meanwhile. */
LCDTERM_UTEXT static void fullscreen_follow_focus(screen_t *scr) {
    if (scr->ribbon.count == 0 || scr->ribbon.active_idx >= scr->ribbon.count) return;
    const ribbon_win_t *w = &scr->ribbon.wins[scr->ribbon.active_idx];
    bool fs = (w->flags & RIBBON_FLAG_FULLSCREEN) ||
              (w->type == RIBBON_WIN_CANVAS && w->vterm_id < SCREEN_MAX_CANVASES &&
               scr->canvases[w->vterm_id].in_use && scr->canvases[w->vterm_id].fullscreen);
    if (!fs) scr->fs_overlay = 0;
    if (scr->layout == SCREEN_LAYOUT_FULLSCREEN && !fs) scr->layout = SCREEN_LAYOUT_CANVAS;
    else if (scr->layout != SCREEN_LAYOUT_FULLSCREEN && fs) scr->layout = SCREEN_LAYOUT_FULLSCREEN;
}

LCDTERM_UTEXT static void screen_animate_ribbon(screen_t *scr,
                                                uint8_t win_a, int32_t a_start_rx0, int32_t a_start_rx1,
                                                uint8_t win_b, int32_t b_start_rx0, int32_t b_start_rx1,
                                                int32_t start_xv) {
    fullscreen_follow_focus(scr);
    int32_t target_xv = scr->ribbon.m_target;
    int32_t a_target_rx0 = (win_a < scr->ribbon.count) ? scr->ribbon.wins[win_a].m0 : 0;
    int32_t a_target_rx1 = (win_a < scr->ribbon.count) ? scr->ribbon.wins[win_a].m1 : 0;
    int32_t b_target_rx0 = (win_b < scr->ribbon.count) ? scr->ribbon.wins[win_b].m0 : 0;
    int32_t b_target_rx1 = (win_b < scr->ribbon.count) ? scr->ribbon.wins[win_b].m1 : 0;

    bool has_win_anim = (win_a < scr->ribbon.count && win_b < scr->ribbon.count && win_a != win_b);
    bool has_xv_anim = (start_xv != target_xv);

    /* Down the screen a window shows only whole (screen_win_shown()), so a
     * slide would be windows blinking in and out: the ribbon jumps there. */
    if (!SCREEN_HAS_ANIMATION || (!has_win_anim && !has_xv_anim) || axis_y(scr)) {
        scr->ribbon.m_view = target_xv;
        (void)place(scr, scr->layout);
        draw_all_from(scr, true);
        return;
    }

    const int STEPS = 5;
    scr->animating = true;
    for (int s = 0; s < STEPS; s++) {
        /* Ease-out weights (scaled by 1000) for smooth deceleration */
        int w = (s == 0) ? 280 : (s == 1) ? 540 : (s == 2) ? 750 : (s == 3) ? 900 : 1000;
        if (has_win_anim) {
            int32_t d_a0 = a_target_rx0 - a_start_rx0;
            int32_t d_a1 = a_target_rx1 - a_start_rx1;
            int32_t d_b0 = b_target_rx0 - b_start_rx0;
            int32_t d_b1 = b_target_rx1 - b_start_rx1;
            scr->ribbon.wins[win_a].m0 = a_start_rx0 + (d_a0 * w) / 1000;
            scr->ribbon.wins[win_a].m1 = a_start_rx1 + (d_a1 * w) / 1000;
            scr->ribbon.wins[win_b].m0 = b_start_rx0 + (d_b0 * w) / 1000;
            scr->ribbon.wins[win_b].m1 = b_start_rx1 + (d_b1 * w) / 1000;
        }
        if (has_xv_anim) {
            int32_t d_xv = target_xv - start_xv;
            scr->ribbon.m_view = start_xv + (d_xv * w) / 1000;
        } else {
            scr->ribbon.m_view = target_xv;
        }

        lcdterm_sync_pre();
        (void)place(scr, scr->layout);
        draw_all_from(scr, true);
        lcdterm_sync_post();
    }

    /* Final canonical positioning */
    scr->animating = false;
    if (has_win_anim) {
        scr->ribbon.wins[win_a].m0 = a_target_rx0;
        scr->ribbon.wins[win_a].m1 = a_target_rx1;
        scr->ribbon.wins[win_b].m0 = b_target_rx0;
        scr->ribbon.wins[win_b].m1 = b_target_rx1;
    }
    scr->ribbon.m_view = target_xv;
    lcdterm_sync_pre();
    (void)place(scr, scr->layout);
    draw_all_from(scr, true);
    lcdterm_sync_post();
}

void screen_init(screen_t *scr, void *fb, uint32_t stride, unsigned w, unsigned h) {
    screen_init_rot(scr, fb, stride, w, h, false);
}

void screen_init_rot(screen_t *scr, void *fb, uint32_t stride, unsigned w, unsigned h, bool rotates) {
    /* palloc_pages_bulk_aligned() returns unzeroed PSRAM: clear the whole
     * screen_t header (readers[], canvases[], store_gen[], osk_*, menu_*). */
    for (size_t z = 0; z < sizeof(*scr); z++) ((uint8_t *)scr)[z] = 0;
    canvas1_init(&scr->cv, fb, stride, w, h);
    canvas1_init(&scr->c_backing, 0, 0, 0, 0);
    scr->full_cols = (ribbon_size_t)SCREEN_TEXT_COLS(w);
    scr->damage = 0;
    scr->store = 0;
    scr->store_ok = 0;
    scr->store_slot = 0;
    scr->draw_gen = 0;
    scr->redrawing = 0;
    scr->locked = 0;
    scr->swapped = 0;
    scr->status_flags = 0;
    scr->osk_visible = 0;
    scr->osk_modifiers = 0;
    scr->osk_pressed = -1;
    scr->animating = false;
    scr->store_gen[0] = scr->store_gen[1] = scr->store_gen[2] = scr->store_gen[3] = 0;
    const char *name = "LugalOS";
    unsigned i = 0;
    for (; name[i] && i < SCREEN_NAME_MAX - 1u; i++) scr->name[i] = name[i];
    scr->name[i] = '\0';
    const char *ct = "Canvas";
    for (i = 0; ct[i] && i < SCREEN_CTITLE_MAX - 1u; i++) scr->ctitle[i] = ct[i];
    scr->ctitle[i] = '\0';
    scr->right[0] = '\0';

    for (uint32_t c = 0; c < SCREEN_MAX_CANVASES; c++) {
        canvas1_init(&scr->canvases[c].backing, 0, 0, 0, 0);
        scr->canvases[c].vterm_id = 0;
        scr->canvases[c].in_use = false;
        scr->canvases[c].owner_pid = -1;
        scr->canvases[c].locked = false;
        scr->canvases[c].drawn_w = 0;
        scr->canvases[c].title[0] = '\0';
        scr->canvases[c].name[0] = '\0';
        scr->canvases[c].buf565 = NULL;
        scr->canvases[c].buf565_owned = false;
        scr->canvases[c].stride565 = 0;
        scr->canvases[c].w565 = 0;
        scr->canvases[c].h565 = 0;
        scr->canvases[c].format = CANVAS_FMT_1BPP;
        scr->canvases[c].owner_pid = -1;
    }

    uint16_t cap_cols = (uint16_t)SCREEN_SHADOW_COLS(w, h, rotates);
    uint16_t cap_rows = (uint16_t)SCREEN_SHADOW_ROWS(w, h, rotates);
    scr->cap_cols = (ribbon_size_t)cap_cols;
    scr->cap_rows = (uint8_t)cap_rows;
    scr->fs_overlay = 0;
    scr->menu_type = RIBBON_WIN_EMPTY;
    scr->menu_n = 0;
    scr->grab_kind = 0;
    scr->fs_told = 0;
    scr->fs_until_ms = 0;
    scr->fs_hint[0] = '\0';
    uint32_t term_cells = (uint32_t)cap_cols * cap_rows;
    for (uint32_t t = 0; t < SCREEN_MAX_TERMS; t++) {
        uint16_t *t_shadow = scr->shadow + t * term_cells;
        shadow_clear(t_shadow, term_cells);
        fbtext_t t_text;
        fbtext_init(&t_text, (uint8_t *)fb + SCREEN_TEXT_Y * stride + SCREEN_TEXT_X / 8, stride,
                    SCREEN_TEXT_COLS(w), SCREEN_TEXT_ROWS(h));
        vtterm_init(&scr->terms[t].vt, &t_text, t_shadow);
        vtterm_set_shadow_capacity(&scr->terms[t].vt, cap_cols, cap_rows);
        if (SCREEN_ALT_SHADOW) {
            uint16_t *t_alt = scr->shadow + (SCREEN_MAX_TERMS + t) * term_cells;
            shadow_clear(t_alt, term_cells);
            vtterm_set_alt_shadow(&scr->terms[t].vt, t_alt);
        }
        scr->terms[t].in_use = (t == 0);
        scr->terms[t].vterm_id = (uint8_t)t;
    }
    vtterm_set_title(&scr->terms[0].vt, name, 7);

    fbtext_t text;
    fbtext_init(&text, (uint8_t *)fb + SCREEN_TEXT_Y * stride + SCREEN_TEXT_X / 8, stride,
                SCREEN_TEXT_COLS(w), SCREEN_TEXT_ROWS(h));
    vtterm_init(&scr->vt, &text, scr->shadow);
    vtterm_set_shadow_capacity(&scr->vt, cap_cols, cap_rows);
    if (SCREEN_ALT_SHADOW)
        vtterm_set_alt_shadow(&scr->vt, scr->shadow + SCREEN_MAX_TERMS * term_cells);
    vtterm_set_title(&scr->vt, name, 7);

    ribbon_init(&scr->ribbon, (uint16_t)w, (uint16_t)h);
    screen_axis_from_shape(scr);
    ribbon_insert(&scr->ribbon, 0, RIBBON_WIN_TERM, 0, ribbon_size_full(&scr->ribbon), name);
    (void)place(scr, SCREEN_LAYOUT_TEXT);
    draw_all(scr);
}

/* A turn keeps the windows' order and the focus, and each window's shape:
 * one alone on the screen stays alone, one of a side-by-side pair becomes
 * one of a top/bottom pair, and back. */
void screen_reorient(screen_t *scr, void *fb, uint32_t stride, unsigned w, unsigned h) {
    uint8_t alone = 0;                               /* bit i: window i had the screen to itself */
    bool was_y = axis_y(scr);
    ribbon_size_t full = ribbon_size_full(&scr->ribbon);
    for (uint8_t i = 0; i < scr->ribbon.count && !was_y; i++)
        scr->ribbon.wins[i].x_size = scr->ribbon.wins[i].size;    /* a stack's width, for the turn back */
    for (uint8_t i = 0; i < scr->ribbon.count; i++)
        if (scr->ribbon.wins[i].size >= full && ribbon_col_end(&scr->ribbon, i) - ribbon_col_first(&scr->ribbon, i) == 1)
            alone |= (uint8_t)(1u << i);   /* alone on the screen; a stack's windows were not */

    canvas1_init(&scr->cv, fb, stride, w, h);
    scr->full_cols = (ribbon_size_t)SCREEN_TEXT_COLS(w);
    scr->ribbon.screen_w = (uint16_t)w;
    scr->ribbon.screen_h = (uint16_t)h;
    screen_axis_from_shape(scr);
    full = ribbon_size_full(&scr->ribbon);
    ribbon_size_t half = ribbon_size_half(&scr->ribbon);
    for (uint8_t i = 0; i < scr->ribbon.count; i++) {
        ribbon_win_t *w = &scr->ribbon.wins[i];
        w->size = (alone & (1u << i)) ? full : half;
        /* Back across: a stack comes back as wide as it was (its windows
         * were a pair down the screen, which says nothing of its width). */
        if (!axis_y(scr) && was_y && w->x_size && ribbon_col_end(&scr->ribbon, i) - ribbon_col_first(&scr->ribbon, i) > 1)
            w->size = w->x_size;
    }

    /* Through vtterm_resize(), hidden terminals too: it keeps every grid
     * inside its shadow and the scroll region on the new screen. */
    fbtext_t text;
    fbtext_init(&text, (uint8_t *)fb + SCREEN_TEXT_Y * stride + SCREEN_TEXT_X / 8, stride,
                scr->full_cols, (unsigned)SCREEN_TEXT_ROWS(h));
    for (uint32_t t = 0; t < SCREEN_MAX_TERMS; t++) vtterm_resize(&scr->terms[t].vt, &text);
    vtterm_resize(&scr->vt, &text);

    ribbon_layout(&scr->ribbon);
    scr->ribbon.m_target = ribbon_compute_viewport(&scr->ribbon, scr->ribbon.active_idx, scr->ribbon.m_view);
    scr->ribbon.m_view = scr->ribbon.m_target;

    if (scr->store) {
        canvas1_init(&scr->c_backing, scr->store, w / 8u, w, h);
        for (uint32_t i = 0; i < SCREEN_MAX_CANVASES; i++) {
            canvas1_init(&scr->canvases[i].backing, scr->store + i * scr->store_slot, w / 8u, w, h);
        }
        for (uint32_t i = 0; i < SCREEN_MAX_READERS; i++) {
            uint32_t s_idx = SCREEN_MAX_CANVASES + i;
            canvas1_init(&scr->readers[i].backing, scr->store + s_idx * scr->store_slot, w / 8u, w, h);
            canvas1_fill(&scr->readers[i].backing, 0, 0, w - 1, h - 1, CANVAS1_WHITE);
        }
    }

    (void)place(scr, scr->layout);
    draw_all_from(scr, true);
}

LCDTERM_UTEXT void screen_write_vterm(screen_t *scr, uint8_t vterm_id, const char *s, uint32_t n) {
    int t = screen_find_term(scr, vterm_id);
    if (t < 0) t = screen_alloc_term(scr, vterm_id);
    if (t < 0) t = 0;

    for (uint32_t i = 0; i < n; i++) {
        vtterm_putc(&scr->terms[t].vt, s[i]);
    }

    vtterm_t *avt = active_vt(scr);
    if (avt && avt->title_seq != scr->title_drawn) draw_text_title(scr);
    if (scr->fs_overlay || scr->menu_type != RIBBON_WIN_EMPTY) {
        /* again over this terminal's output, if it is under them */
        int ox0, oy0, ox1, oy1, w = ribbon_find_vterm(&scr->ribbon, vterm_id);
        if (w >= 0 && screen_win_shown(scr, (unsigned)w) && screen_overlay_rect(scr, &ox0, &oy0, &ox1, &oy1)) {
            int fx0, fy0, fx1, fy1;
            screen_win_frame(scr, (unsigned)w, &fx0, &fy0, &fx1, &fy1);
            if (fx0 <= ox1 && fx1 >= ox0 && fy0 <= oy1 && fy1 >= oy0) overlays_redraw(scr);
        }
    }
}

LCDTERM_UTEXT void screen_write(screen_t *scr, const char *s, uint32_t n) {
    uint8_t vid = 0;
    if (scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count &&
        scr->ribbon.wins[scr->ribbon.active_idx].type == RIBBON_WIN_TERM) {
        vid = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
    }
    screen_write_vterm(scr, vid, s, n);
}

LCDTERM_UTEXT void screen_set_title(screen_t *scr, const char *s, uint32_t n) {
    vtterm_t *avt = active_vt(scr);
    if (scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count) {
        ribbon_set_title(&scr->ribbon, scr->ribbon.active_idx, s);
    }
    vtterm_set_title(avt, s, n);
    vtterm_set_title(&scr->vt, s, n);
    if (avt->title_seq != scr->title_drawn) draw_text_title(scr);
}

LCDTERM_UTEXT void screen_set_right(screen_t *scr, uint8_t flags, const char *s, uint32_t n) {
    scr->status_flags = flags;
    if (n > SCREEN_RIGHT_MAX - 1u) {
        n = SCREEN_RIGHT_MAX - 1u;
        while (n > 0 && ((unsigned char)s[n] & 0xc0u) == 0x80u) n--;   /* not mid-character */
    }
    for (uint32_t i = 0; i < n; i++) scr->right[i] = s[i];
    scr->right[n] = '\0';
    draw_menu(scr);
}

LCDTERM_UTEXT void screen_repaint(screen_t *scr) {
    draw_all(scr);
}

LCDTERM_UTEXT bool screen_set_layout_vterm_named_fmt(screen_t *scr, uint8_t vid, unsigned layout, const char *name, uint8_t format, int16_t caller_pid) {
    int cid_check = (name && *name) ? screen_find_canvas_by_name(scr, name) : requester_canvas(scr, vid, caller_pid);
    if (cid_check >= 0 && scr->canvases[cid_check].locked && layout != scr->layout && layout != SCREEN_LAYOUT_TEXT) return false;

    if (has_canvas(scr)) store_save(scr);

    if (layout == SCREEN_LAYOUT_TEXT) {
        int cid = -1;
        if (name && *name) {
            cid = screen_find_canvas_by_name(scr, name);
        } else {
            cid = requester_canvas(scr, vid, caller_pid);
            if (cid < 0 && caller_pid < 0 && scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count &&
                scr->ribbon.wins[scr->ribbon.active_idx].type == RIBBON_WIN_CANVAS) {
                cid = (int)scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
            }
        }

        if (cid >= 0 && scr->canvases[cid].detached) {
            screen_free_canvas(scr, (uint8_t)cid);           /* its window was closed already */
        } else if (cid >= 0) {
            int c_idx = ribbon_find_canvas_slot(&scr->ribbon, (uint8_t)cid);
            if (c_idx >= 0) {
                ribbon_remove(&scr->ribbon, (uint8_t)c_idx);
                screen_free_canvas(scr, (uint8_t)cid);
                if (scr->ribbon.count == 1 && scr->ribbon.wins[0].type == RIBBON_WIN_TERM) {
                    scr->ribbon.wins[0].size = ribbon_size_full(&scr->ribbon);
                }
                ribbon_layout(&scr->ribbon);
                scr->ribbon.m_target = ribbon_compute_viewport(&scr->ribbon, scr->ribbon.active_idx, scr->ribbon.m_view);
                scr->ribbon.m_view = scr->ribbon.m_target;
            }
        }
        if (ribbon_find_canvas(&scr->ribbon) < 0) {
            scr->layout = SCREEN_LAYOUT_TEXT;
            scr->locked = 0;
            scr->redrawing = 0;
        }
        (void)place(scr, scr->layout);
        draw_all_from(scr, true);
        return true;
    }

    if (layout != SCREEN_LAYOUT_SPLIT_WIDE && layout != SCREEN_LAYOUT_SPLIT_HALF &&
        layout != SCREEN_LAYOUT_SPLIT_NARROW && layout != SCREEN_LAYOUT_CANVAS &&
        layout != SCREEN_LAYOUT_FULLSCREEN) {
        return false;
    }

    int C = (int)(scr->cv.w / 8u);
    ribbon_size_t text_cols = 0;
    /* D7: the text side's share of the pair (drivers/ribbon.h). */
    if (layout == SCREEN_LAYOUT_SPLIT_WIDE) {
        text_cols = RIBBON_COLS_TWO_FIFTHS(scr->cv.w);
    } else if (layout == SCREEN_LAYOUT_SPLIT_HALF) {
        text_cols = RIBBON_COLS_HALF(scr->cv.w);
    } else if (layout != SCREEN_LAYOUT_CANVAS && layout != SCREEN_LAYOUT_FULLSCREEN) {
        text_cols = RIBBON_COLS_TWO_THIRDS(scr->cv.w);
    }
    if (text_cols && text_cols < RIBBON_TERM_MIN_COLS) text_cols = RIBBON_TERM_MIN_COLS;
    if (layout != SCREEN_LAYOUT_CANVAS && layout != SCREEN_LAYOUT_FULLSCREEN && !axis_y(scr)) {
        if (8 * (C - 1 - (int)text_cols) - 14 < 4 + 24) return false;   /* no room for a canvas */
    }

    ribbon_size_t canvas_cols = (layout == SCREEN_LAYOUT_CANVAS || layout == SCREEN_LAYOUT_FULLSCREEN)
                                ? scr->full_cols : (ribbon_size_t)(scr->full_cols - text_cols - 2u);
    if (axis_y(scr)) {
        /* Down the screen every split is the top/bottom pair. */
        bool alone = layout == SCREEN_LAYOUT_CANVAS || layout == SCREEN_LAYOUT_FULLSCREEN;
        text_cols = alone ? 0 : ribbon_size_half(&scr->ribbon);
        canvas_cols = alone ? ribbon_size_full(&scr->ribbon) : (ribbon_size_t)(ribbon_size_pair(&scr->ribbon) - text_cols);
    }

    int cid = -1;
    if (name && *name) {
        cid = screen_find_canvas_by_name(scr, name);
    } else {
        cid = requester_canvas(scr, vid, caller_pid);
    }
    int c_win = (cid >= 0) ? ribbon_find_canvas_slot(&scr->ribbon, (uint8_t)cid) : -1;
    int t_win = ribbon_find_vterm(&scr->ribbon, vid);

    if (c_win >= 0) {
#if CANVAS_SUPPORT_RGB565
        if (cid >= 0 && format == CANVAS_FMT_RGB565 && scr->canvases[cid].format != CANVAS_FMT_RGB565) {
            uint32_t w = scr->cv.w;
            uint32_t h = scr->cv.h;
            uint32_t bytes = w * h * sizeof(uint16_t);
            uint32_t pages = (bytes + 4095u) / 4096u;
            uint16_t *buf = (uint16_t *)canvas_alloc_psram(pages);
            if (buf) {
                scr->canvases[cid].buf565 = buf;
                scr->canvases[cid].buf565_owned = true;
                scr->canvases[cid].stride565 = w;
                scr->canvases[cid].w565 = (uint16_t)w;
                scr->canvases[cid].h565 = (uint16_t)h;
                scr->canvases[cid].format = CANVAS_FMT_RGB565;
                canvas565_fill(buf, w, 0, 0, (int)w - 1, (int)h - 1, 0xFFFF);
            }
        }
#endif
        /* Canvas already in ribbon: update column widths and bring into view */
        scr->ribbon.wins[c_win].size = canvas_cols;
        if (t_win >= 0 && text_cols > 0) {
            scr->ribbon.wins[t_win].size = text_cols;
        }
        if (layout == SCREEN_LAYOUT_CANVAS || layout == SCREEN_LAYOUT_FULLSCREEN) {
            scr->ribbon.active_idx = (uint8_t)c_win;
        } else if (t_win >= 0) {
            scr->ribbon.active_idx = (uint8_t)t_win;
        }
        ribbon_layout(&scr->ribbon);
        scr->ribbon.m_target = ribbon_compute_viewport(&scr->ribbon, scr->ribbon.active_idx, scr->ribbon.m_view);
        scr->ribbon.m_view = scr->ribbon.m_target;
    } else {
        /* Allocate a canvas slot */
        if (name && *name) {
            cid = screen_alloc_canvas_named_fmt(scr, name, vid, format);
        } else {
            cid = screen_alloc_canvas_named_fmt(scr, NULL, vid, format);
        }
        if (cid < 0) return false; /* out of canvas slots */

        if (t_win >= 0 && text_cols > 0) {
            scr->ribbon.wins[t_win].size = text_cols;
        } else if (t_win < 0 && scr->ribbon.active_idx < scr->ribbon.count &&
                   scr->ribbon.wins[scr->ribbon.active_idx].type == RIBBON_WIN_TERM && text_cols > 0) {
            scr->ribbon.wins[scr->ribbon.active_idx].size = text_cols;
            t_win = (int)scr->ribbon.active_idx;
        }

        int l_idx = ribbon_find_launcher(&scr->ribbon);
        uint8_t act;
        /* Full-width canvases pair beside Launcher so closing returns there;
         * split layouts always pair beside their requesting terminal so both
         * halves fit on screen even when Launcher currently has focus. */
        if (l_idx >= 0 && (layout == SCREEN_LAYOUT_CANVAS || layout == SCREEN_LAYOUT_FULLSCREEN)) {
            act = (uint8_t)l_idx;
        } else {
            act = (t_win >= 0) ? (uint8_t)t_win : scr->ribbon.active_idx;
        }
        uint8_t insert_idx;
        if (scr->swapped) {
            insert_idx = act;
        } else {
            insert_idx = (uint8_t)(act + 1u);
        }

        char def_ctitle[8];
        def_ctitle[0] = 'C'; def_ctitle[1] = 'a'; def_ctitle[2] = 'n';
        def_ctitle[3] = 'v'; def_ctitle[4] = 'a'; def_ctitle[5] = 's';
        def_ctitle[6] = '\0';
        const char *ctitle = scr->canvases[cid].title[0] ? scr->canvases[cid].title : def_ctitle;
        int idx = ribbon_insert(&scr->ribbon, insert_idx, RIBBON_WIN_CANVAS, (uint8_t)cid, canvas_cols, ctitle);
        if (idx >= 0) {
            scr->ribbon.wins[idx].owner_pid = caller_pid;
            if (layout == SCREEN_LAYOUT_CANVAS || layout == SCREEN_LAYOUT_FULLSCREEN) {
                scr->ribbon.active_idx = (uint8_t)idx;
            } else {
                scr->ribbon.active_idx = (insert_idx <= act) ? (uint8_t)(act + 1u) : act;
            }
            ribbon_layout(&scr->ribbon);
            scr->ribbon.m_target = ribbon_compute_viewport(&scr->ribbon, scr->ribbon.active_idx, scr->ribbon.m_view);
            scr->ribbon.m_view = scr->ribbon.m_target;
        } else {
            screen_free_canvas(scr, (uint8_t)cid);
            return false;
        }
    }

    screen_canvas_select(scr, cid, vid, caller_pid);
    /* Which canvas covers the screen while it has the focus (the games). */
    int fcid = cid;
    if (fcid >= 0) scr->canvases[fcid].fullscreen = layout == SCREEN_LAYOUT_FULLSCREEN;

    scr->layout = (uint8_t)layout;
    scr->redrawing = 0;
    (void)place(scr, layout);
    draw_all_from(scr, true);
    return true;
}

LCDTERM_UTEXT bool screen_set_layout_vterm_named(screen_t *scr, uint8_t vid, unsigned layout, const char *name) {
    return screen_set_layout_vterm_named_fmt(scr, vid, layout, name, CANVAS_FMT_1BPP, -1);
}

LCDTERM_UTEXT bool screen_set_layout_vterm(screen_t *scr, uint8_t vid, unsigned layout) {
    return screen_set_layout_vterm_named(scr, vid, layout, NULL);
}

LCDTERM_UTEXT bool screen_set_layout(screen_t *scr, unsigned layout) {
    uint8_t vid = 0;
    if (scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count &&
        scr->ribbon.wins[scr->ribbon.active_idx].type == RIBBON_WIN_TERM) {
        vid = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
    }
    return screen_set_layout_vterm(scr, vid, layout);
}

LCDTERM_UTEXT void screen_text_size(const screen_t *scr, unsigned *cols, unsigned *rows) {
    const vtterm_t *avt = ((screen_t *)scr)->ribbon.count > 0 ? active_vt((screen_t *)scr) : &scr->vt;
    *cols = avt->text.cols;
    *rows = avt->text.rows;
}

/* --- The canvas protocol (37.3b) ------------------------------------------ */

/* 47.12: which ribbon window a tap at menu-bar x means -- the minimap block
 * nearest to it, if x is within a finger's width of the minimap at all. The
 * blocks are 8-22 px wide and a fingertip is ~40, so "nearest" rather than
 * "inside". -1 for none. */
/* What a tap at menu-bar x is on in the status area at the right -- the
 * indicators, the battery, the clock and the gear -- as SCREEN_STATUS_HIT_*;
 * -1 left of it. Each icon is hit over its own width and the gap before it;
 * anything else there is the gear's (SCREEN_STATUS_HIT_SETTINGS). */
LCDTERM_UTEXT static int status_hit(const screen_t *scr, int x) {
    const int s = CHROME_SCALE;
    const int cw = (int)FONT_CELL_W;
    int rx, icon_left, sx;
    menu_geometry(scr, &rx, &icon_left, &sx);
    (void)sx;
    if (x < icon_left - 4 * s) return -1;
    if (x < rx) {                                        /* the icons, drawn right to left from rx */
        int x0 = rx;                                     /* as draw_menu() places them */
        if (scr->status_flags & SCREEN_STATUS_P9) {
            x0 -= (14 + 6) * s;
            if (x >= x0 - 4 * s) return SCREEN_STATUS_HIT_P9;
        }
        if (scr->status_flags & SCREEN_STATUS_WIFI) {
            x0 -= (12 + 6) * s;
            if (x >= x0 - 4 * s) return SCREEN_STATUS_HIT_WIFI;
        }
        if (scr->status_flags & SCREEN_STATUS_SD) {
            x0 -= (11 + 6) * s;
            if (x >= x0 - 4 * s) return SCREEN_STATUS_HIT_SD;
        }
        return SCREEN_STATUS_HIT_SETTINGS;
    }
    /* The text: words two spaces apart; the one with a '%' is the battery. */
    int col = (x - rx) / cw;
    uint32_t n = cstr_len(scr->right);
    if (col >= 0 && (uint32_t)col < n && scr->right[col] != ' ') {
        int a = col, b = col;
        while (a > 0 && scr->right[a - 1] != ' ') a--;
        while ((uint32_t)b + 1 < n && scr->right[b + 1] != ' ') b++;
        for (int i = a; i <= b; i++)
            if (scr->right[i] == '%') return SCREEN_STATUS_HIT_BATTERY;
    }
    return SCREEN_STATUS_HIT_SETTINGS;
}

LCDTERM_UTEXT static int minimap_hit(const screen_t *scr, int x) {
    const int s = CHROME_SCALE;
    int rx, icon_left, sx;
    menu_geometry(scr, &rx, &icon_left, &sx);
    if (scr->ribbon.count == 0 || icon_left - 16 * s - sx <= 20 * s) return -1;
    int best = -1, best_d = 0, cur = sx, last_x1 = sx;
    for (uint8_t i = 0; i < scr->ribbon.count; i = ribbon_col_end(&scr->ribbon, i)) {
        int bw = minimap_block_w(scr, &scr->ribbon.wins[i]);
        if (cur + bw > rx - 16 * s) break;
        int d = x - (cur + bw / 2);
        if (d < 0) d = -d;
        if (best < 0 || d < best_d) { best = i; best_d = d; }
        last_x1 = cur + bw - 1;
        cur += bw + 3 * s;
    }
    if (x < sx - 20 * s || x > last_x1 + 20 * s) return -1;
    for (uint8_t i = (uint8_t)best; best >= 0 && i < ribbon_col_end(&scr->ribbon, (uint8_t)best); i++)
        if (scr->ribbon.wins[i].flags & RIBBON_FLAG_COL_FOCUS) return i;   /* the column's, as Cmd+Left/Right */
    return best;
}

/* 47.12: the ribbon window under screen (x, y) (below the menu bar), or -1. */
LCDTERM_UTEXT static int window_at(const screen_t *scr, int x, int y) {
    if (fs_win(scr) != RIBBON_NONE) return fs_win(scr);
    int32_t m = (int32_t)(axis_y(scr) ? y : x) + scr->ribbon.m_view;
    for (uint8_t i = 0; i < scr->ribbon.count; i++) {
        if (m < scr->ribbon.wins[i].m0 || m > scr->ribbon.wins[i].m1) continue;
        if (axis_y(scr)) {
            if (screen_win_shown(scr, i)) return i;
            continue;
        }
        int x0, y0, x1, y1;                          /* across: which of its column's windows */
        screen_win_frame(scr, i, &x0, &y0, &x1, &y1);
        if (screen_win_shown(scr, i) && y >= y0 && y <= y1 + RIBBON_GAP) return i;
    }
    return -1;
}

LCDTERM_UTEXT static int arg16(const uint8_t *req, uint32_t n, uint32_t i) {
    uint32_t at = 1u + 2u * i;
    if (at + 2u > n) return 0;
    return (int)(int16_t)(uint16_t)(req[at] | ((uint16_t)req[at + 1u] << 8));
}

#if CANVAS_SUPPORT_RGB565
static inline uint16_t uarg16(const uint8_t *req, uint32_t n, uint32_t i) {
    uint32_t at = 1u + 2u * i;
    if (at + 2u > n) return 0;
    return (uint16_t)(req[at] | ((uint16_t)req[at + 1u] << 8));
}
#endif

LCDTERM_UTEXT static unsigned colour(int c) {
    return (c == 0 || c == 0xffff || c == -1) ? CANVAS1_WHITE : c == 2 ? CANVAS1_GREY : CANVAS1_BLACK;
}

#if CANVAS_SUPPORT_RGB565
static inline unsigned mono_fallback(uint16_t c565) {
    if (c565 == 0xFFFF) return CANVAS1_WHITE;
    if (c565 == 0) return CANVAS1_BLACK;
    uint32_t r = (c565 >> 11) & 0x1f;
    uint32_t g = (c565 >> 5) & 0x3f;
    uint32_t b = c565 & 0x1f;
    uint32_t lum = (r * 77u + (g >> 1) * 150u + b * 29u) >> 5;
    return lum > 128u ? CANVAS1_WHITE : CANVAS1_BLACK;
}
#endif

/* The canvas a drawing request from program `pid` on terminal `vid` means:
 * its own (requester_canvas()). Only a request from no program (-1, the
 * kernel's) falls back to the focused window's canvas, else the first in
 * the ribbon: a program's went to whichever that was, another program's. */
LCDTERM_UTEXT static int canvas_for(const screen_t *scr, uint8_t vid, int16_t pid) {
    int cid = requester_canvas(scr, vid, pid);
    if (pid >= 0) return cid;
    if (cid < 0 && scr->ribbon.active_idx < scr->ribbon.count &&
        scr->ribbon.wins[scr->ribbon.active_idx].type == RIBBON_WIN_CANVAS) {
        cid = (int)scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
    }
    if (cid < 0) {
        int c_any = ribbon_find_canvas(&scr->ribbon);
        if (c_any >= 0) cid = (int)scr->ribbon.wins[c_any].vterm_id;
    }
    return (cid >= 0 && cid < (int)SCREEN_MAX_CANVASES) ? cid : -1;
}

/* Canvas `cid`'s drawable size in its window; 0 x 0 without one. */
LCDTERM_UTEXT static void canvas_size(const screen_t *scr, int cid, int *w, int *h) {
    *w = *h = 0;
    if (cid < 0 || !scr->canvases[cid].in_use) return;
    int c_win = ribbon_find_canvas_slot(&scr->ribbon, (uint8_t)cid);
    if (c_win >= 0 && (uint8_t)c_win == fs_win(scr)) {
        *w = (int)scr->cv.w;
        *h = (int)scr->cv.h;
        return;
    }
    if (c_win < 0) return;
    int cx, cy;
    screen_win_content(scr, (unsigned)c_win, &cx, &cy, w, h);
}

/* The terminal keyboard input belongs to while window `idx` has the focus:
 * a terminal's own, a canvas's owner's. A canvas window's vterm_id field is
 * its canvas slot, and handing that on as a terminal sent the keys of a
 * focused canvas to whichever terminal had the slot's number. */
LCDTERM_UTEXT static uint8_t window_vterm(const screen_t *scr, uint8_t idx) {
    if (idx >= scr->ribbon.count) return 0;
    const ribbon_win_t *w = &scr->ribbon.wins[idx];
    if (w->type == RIBBON_WIN_CANVAS)
        return (w->vterm_id < SCREEN_MAX_CANVASES) ? scr->canvases[w->vterm_id].vterm_id : 0;
    return w->vterm_id;
}

/* Closes window `idx` ('C', 'Q'). The root terminal's window stays: its
 * shell is the boot shell, and without a window it had nowhere to draw.
 * Neither does the last window go. A terminal takes its canvas with it: left
 * behind, it stayed in the ribbon with no terminal to draw on it or close it,
 * and the next terminal given that vterm number inherited it, picture and all
 * (47.8). */
/* Closes window idx. A canvas window is not closed unless `force`: its
 * program is asked first (the console's close protocol, kernel/console.c),
 * and the reply says so -- [8] 0xCE, [10] the type, [11] the slot, [14..15]
 * the owner's pid. Forced, `keep` leaves the canvas to its program (still
 * drawing into it) and only takes its window away. */
LCDTERM_UTEXT static bool close_window_ex(screen_t *scr, uint8_t idx, uint8_t *reply, bool force, bool keep) {
    if (idx >= scr->ribbon.count || scr->ribbon.count <= 1) return false;
    uint8_t closed_type = scr->ribbon.wins[idx].type;
    uint8_t closed_id = scr->ribbon.wins[idx].vterm_id;
    int16_t closed_pid = scr->ribbon.wins[idx].owner_pid;
    if (closed_type == RIBBON_WIN_TERM && closed_id == 0) return false;
    if (closed_type == RIBBON_WIN_CANVAS && !force) {
        reply[1] = window_vterm(scr, scr->ribbon.active_idx);
        reply[8] = 0xCE;
        reply[10] = closed_type;
        reply[11] = closed_id;
        reply[14] = (uint8_t)(closed_pid & 0xff);
        reply[15] = (uint8_t)((closed_pid >> 8) & 0xff);
        return true;
    }
    if (!ribbon_remove(&scr->ribbon, idx)) return false;
    if (closed_type == RIBBON_WIN_TERM) {
        int cid = screen_find_canvas_by_vterm(scr, closed_id);
        if (cid >= 0) {
            int c_idx = ribbon_find_canvas_slot(&scr->ribbon, (uint8_t)cid);
            if (c_idx >= 0) (void)ribbon_remove(&scr->ribbon, (uint8_t)c_idx);
            screen_free_canvas(scr, (uint8_t)cid);
        }
        screen_free_term(scr, closed_id);
    } else if (closed_type == RIBBON_WIN_CANVAS) {
        if (keep && closed_id < SCREEN_MAX_CANVASES) scr->canvases[closed_id].detached = true;
        else screen_free_canvas(scr, closed_id);
    } else if (ribbon_is_view(closed_type)) {
        screen_free_reader(scr, closed_id);
    }
    if (ribbon_find_canvas(&scr->ribbon) < 0) scr->layout = SCREEN_LAYOUT_TEXT;
    if (scr->ribbon.count == 1 && scr->ribbon.wins[0].type == RIBBON_WIN_TERM) {
        scr->ribbon.wins[0].size = ribbon_size_full(&scr->ribbon);
    }
    ribbon_layout(&scr->ribbon);
    scr->ribbon.m_target = ribbon_compute_viewport(&scr->ribbon, scr->ribbon.active_idx, scr->ribbon.m_view);
    scr->ribbon.m_view = scr->ribbon.m_target;
    (void)place(scr, scr->layout);
    draw_all_from(scr, true);
    reply[10] = closed_type;
    reply[11] = closed_id;
    if (scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count) {
        reply[1] = window_vterm(scr, scr->ribbon.active_idx);
        reply[12] = scr->ribbon.wins[scr->ribbon.active_idx].type;
        reply[13] = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
    } else {
        reply[1] = 0;
        reply[12] = 0;
        reply[13] = 0;
    }
    reply[14] = (uint8_t)(closed_pid & 0xff);
    reply[15] = (uint8_t)((closed_pid >> 8) & 0xff);
    return true;
}

LCDTERM_UTEXT static bool close_window(screen_t *scr, uint8_t idx, uint8_t *reply) {
    return close_window_ex(scr, idx, reply, false, false);
}

/* Opens a full-width window for view `type` beside the focused one, or with
 * SCREEN_VIEW_SINGLETON focuses the one it has; its backing is a reader
 * slot. Replies [0] status, [1] the slot, [2..5] the content's w and h,
 * [10] the type, [11] the slot. */
LCDTERM_UTEXT static void open_view_window(screen_t *scr, uint8_t type, uint8_t vflags, const char *title,
                                           uint8_t *reply) {
    int idx = -1;
    if (vflags & SCREEN_VIEW_SINGLETON)
        for (uint8_t i = 0; i < scr->ribbon.count && idx < 0; i++)
            if (scr->ribbon.wins[i].type == type) idx = i;
    if (idx >= 0) {
        int32_t start_xv = scr->ribbon.m_view;
        (void)ribbon_focus(&scr->ribbon, (uint8_t)idx);
        screen_animate_ribbon(scr, 255, 0, 0, 255, 0, 0, start_xv);
    } else {
        int rid = screen_alloc_reader(scr, title);
        if (rid < 0) { reply[0] = 1; return; }
        for (unsigned k = 0; k < sizeof(scr->readers[rid].title); k++) {
            scr->readers[rid].title[k] = title[k];
            if (!title[k]) break;
        }
        uint8_t insert_idx = (scr->ribbon.active_idx < scr->ribbon.count) ? (uint8_t)(scr->ribbon.active_idx + 1u) : scr->ribbon.count;
        idx = ribbon_insert(&scr->ribbon, insert_idx, type, (uint8_t)rid, ribbon_size_full(&scr->ribbon), title);
        if (idx < 0) {
            screen_free_reader(scr, (uint8_t)rid);
            reply[0] = 1;
            return;
        }
        scr->ribbon.wins[idx].owner_pid = -1;
        if (vflags & SCREEN_VIEW_NO_CLOSE) scr->ribbon.wins[idx].flags |= RIBBON_FLAG_NO_CLOSE;
        ribbon_focus(&scr->ribbon, (uint8_t)idx);
        scr->ribbon.m_view = scr->ribbon.m_target;
        (void)place(scr, scr->layout);
        draw_all_from(scr, true);
    }
    const ribbon_win_t *w = &scr->ribbon.wins[idx];
    int ccx, ccy, cw, ch;
    screen_win_content(scr, (unsigned)idx, &ccx, &ccy, &cw, &ch);
    reply[0] = 0;
    reply[1] = w->vterm_id;
    reply[2] = (uint8_t)(cw & 0xff); reply[3] = (uint8_t)((cw >> 8) & 0xff);
    reply[4] = (uint8_t)(ch & 0xff); reply[5] = (uint8_t)((ch >> 8) & 0xff);
    reply[10] = type;
    reply[11] = w->vterm_id;
}

#if defined(TOUCH_PRESENT)
/* A tap at (px, py) on the on-screen keyboard out in window idx (a
 * terminal's, or a view's text field's): the modifiers toggled, the keyboard
 * hidden, or a key, as a reply of 0xBB with its code in [6..7] and the
 * modifiers it fired with in [9]. False when the point is not on it. */
LCDTERM_UTEXT static bool osk_tap(screen_t *scr, uint8_t idx, int px, int py, uint8_t *reply) {
    const ribbon_win_t *w = &scr->ribbon.wins[idx];
    int vx0, fy0, vx1, tile_y1;
    screen_win_frame(scr, idx, &vx0, &fy0, &vx1, &tile_y1);
    int win_w = vx1 - vx0 - 1;
    int osk_h = osk_get_height();
    int osk_y0 = tile_y1 - osk_h;
    if (py < osk_y0 || py >= tile_y1 || px < vx0 || px >= vx1) return false;
    uint16_t key = osk_hit_test(px - (vx0 + 1), py - osk_y0, win_w, osk_h, scr->osk_modifiers);
    reply[0] = 0;
    uint8_t toggle = key == OSK_KEY_SHIFT ? OSK_MOD_SHIFT : key == OSK_KEY_CTRL ? OSK_MOD_CTRL
                   : key == OSK_KEY_SYM ? OSK_MOD_SYM : key == OSK_KEY_CMD ? OSK_MOD_CMD : 0;
    if (toggle) {
        scr->osk_modifiers ^= toggle;
        draw_all_from(scr, false);
        return true;
    }
    if (key == OSK_KEY_HIDE) {
        scr->osk_visible = 0;
        place(scr, scr->layout);
        draw_all_from(scr, false);
        reply[8] = 0xB0;                                 /* hidden: the views' sizes change */
        return true;
    }
    if (key != 0 && key != 0xFFFF) {
        uint8_t fired_mods = scr->osk_modifiers;
        scr->osk_modifiers &= ~(OSK_MOD_SHIFT | OSK_MOD_CTRL | OSK_MOD_CMD);
        draw_all_from(scr, false);
        reply[1] = window_vterm(scr, idx);
        reply[6] = (uint8_t)(key & 0xff);
        reply[7] = (uint8_t)((key >> 8) & 0xff);
        reply[8] = 0xBB;
        reply[9] = fired_mods;
        reply[10] = w->type;
        reply[11] = w->vterm_id;
    }
    return true;
}
#endif

/* The focused window full screen (on) or back in the ribbon: its flag (a
 * canvas's own too, which its program may have asked for), the layout
 * following it, everything drawn again. */
LCDTERM_UTEXT static void set_fullscreen(screen_t *scr, bool on) {
    uint8_t a = scr->ribbon.active_idx;
    if (a >= scr->ribbon.count) return;
    ribbon_win_t *w = &scr->ribbon.wins[a];
    if (on) w->flags |= RIBBON_FLAG_FULLSCREEN;
    else w->flags &= (uint8_t)~RIBBON_FLAG_FULLSCREEN;
    if (w->type == RIBBON_WIN_CANVAS && w->vterm_id < SCREEN_MAX_CANVASES) scr->canvases[w->vterm_id].fullscreen = on;
    scr->fs_overlay = 0;
    fullscreen_follow_focus(scr);
    scr->ribbon.m_target = ribbon_compute_viewport(&scr->ribbon, a, scr->ribbon.m_view);
    scr->ribbon.m_view = scr->ribbon.m_target;
    (void)place(scr, scr->layout);
    draw_all_from(scr, true);
}

/* The menu away, the screen drawn again without it. */
LCDTERM_UTEXT static void menu_close(screen_t *scr) {
    if (scr->menu_type == RIBBON_WIN_EMPTY) return;
    scr->menu_type = RIBBON_WIN_EMPTY;
    scr->menu_n = 0;
    draw_all_from(scr, true);
}

/* Menu item `item` for window idx: the window focused, then what the item
 * says. reply[8] SCREEN_REPLY_RELAID when windows changed size or place
 * (the console tells their programs); a close answers as 'C' does. */
LCDTERM_UTEXT static void menu_act(screen_t *scr, uint8_t idx, uint8_t item, uint8_t *reply) {
    ribbon_t *r = &scr->ribbon;
    scr->menu_type = RIBBON_WIN_EMPTY;
    scr->menu_n = 0;
    (void)ribbon_focus(r, idx);
    if (item == MI_CLOSE) {
        if (close_window(scr, idx, reply)) {
            reply[0] = 0;
            reply[1] = window_vterm(scr, r->active_idx);
            if (reply[8] != 0xCE) reply[8] = 0xCC;
        }
        return;
    }
    if (item == MI_FULLSCREEN) {
        set_fullscreen(scr, true);
    } else {
        uint16_t sw = r->screen_w;
        switch (item) {
        case MI_W25:     (void)ribbon_set_width(r, RIBBON_COLS_TWO_FIFTHS(sw)); break;
        case MI_W12:     (void)ribbon_set_width(r, RIBBON_COLS_HALF(sw)); break;
        case MI_W23:     (void)ribbon_set_width(r, RIBBON_COLS_TWO_THIRDS(sw)); break;
        case MI_WFULL:
        case MI_ONEUP:   (void)ribbon_set_width(r, ribbon_size_full(r)); break;
        case MI_PAIR:    (void)ribbon_set_width(r, ribbon_size_half(r)); break;
        case MI_H13:     (void)ribbon_set_height(r, RIBBON_SHARE_THIRD); break;
        case MI_H12:     (void)ribbon_set_height(r, RIBBON_SHARE_HALF); break;
        case MI_H23:     (void)ribbon_set_height(r, RIBBON_SHARE_TWO_THIRDS); break;
        case MI_MOVE_L:
        case MI_MOVE_U:  (void)ribbon_move(r, r->active_idx, -1); break;
        case MI_MOVE_R:
        case MI_MOVE_D:  (void)ribbon_move(r, r->active_idx, 1); break;
        case MI_JOIN_L:
        case MI_LEAVE_L: (void)ribbon_join(r, -1); break;
        case MI_JOIN_R:
        case MI_LEAVE_R: (void)ribbon_join(r, 1); break;
        default: break;
        }
        fullscreen_follow_focus(scr);
        r->m_target = ribbon_compute_viewport(r, r->active_idx, r->m_view);
        r->m_view = r->m_target;
        (void)place(scr, scr->layout);
        draw_all_from(scr, true);
    }
    reply[0] = 0;
    reply[1] = window_vterm(scr, r->active_idx);
    reply[8] = SCREEN_REPLY_RELAID;
    if (r->active_idx < r->count) {
        reply[10] = r->wins[r->active_idx].type;
        reply[11] = r->wins[r->active_idx].vterm_id;
    }
}

/* --- Handles: a column's edge, a stack's gap -------------------------------
 * Dragged by a finger or the mouse, they snap to the presets as the pointer
 * passes them: a column to 2/5, 1/2, 2/3 or the full width, the window
 * above a gap to 1/3, 1/2 or 2/3 of its column. Each snap lays the windows
 * out and draws them at once; there are few. */
LCDTERM_UTEXT static unsigned handle_at(const screen_t *scr, int x, int y, uint8_t *win) {
    if (axis_y(scr) || fs_win(scr) != RIBBON_NONE || scr->menu_type != RIBBON_WIN_EMPTY || y < SCREEN_TILE_Y) return 0;
    const ribbon_t *r = &scr->ribbon;
    int tol = 4 * (int)CHROME_SCALE;
    for (uint8_t i = 0; i < r->count; i++) {                     /* the gaps in a stack first */
        uint8_t next = (uint8_t)(i + 1u);
        if (next >= ribbon_col_end(r, i) || !screen_win_shown(scr, i) || !screen_win_shown(scr, next)) continue;
        int ax0, ay0, ax1, ay1, bx0, by0, bx1, by1;
        screen_win_frame(scr, i, &ax0, &ay0, &ax1, &ay1);
        screen_win_frame(scr, next, &bx0, &by0, &bx1, &by1);
        if (x >= ax0 && x <= ax1 && y >= ay1 - tol && y <= by0 + tol) { *win = i; return SCREEN_GRAB_HEIGHT; }
    }
    for (uint8_t i = 0; i < r->count; i = ribbon_col_end(r, i)) {
        if (!screen_win_shown(scr, i)) continue;
        int x0, y0, x1, y1;
        screen_win_frame(scr, i, &x0, &y0, &x1, &y1);
        if (x >= x1 - tol && x <= x1 + RIBBON_GAP + tol && y <= tile_y1_x(scr)) { *win = i; return SCREEN_GRAB_WIDTH; }
    }
    return 0;
}

LCDTERM_UTEXT unsigned screen_handle_at(const screen_t *scr, int x, int y) {
    uint8_t w = 0;
    return handle_at(scr, x, y, &w);
}

/* The dragged handle's window now, or RIBBON_NONE. */
LCDTERM_UTEXT static uint8_t grab_win(const screen_t *scr) {
    if (!scr->grab_kind) return RIBBON_NONE;
    for (uint8_t i = 0; i < scr->ribbon.count; i++)
        if (scr->ribbon.wins[i].type == scr->grab_type && scr->ribbon.wins[i].vterm_id == scr->grab_id) return i;
    return RIBBON_NONE;
}

/* The pointer at (x, y) while a handle is dragged: the preset nearest to
 * where it puts the edge, if that is not the window's now. True when the
 * windows changed. */
LCDTERM_UTEXT static bool grab_move(screen_t *scr, int x, int y) {
    uint8_t i = grab_win(scr);
    if (i == RIBBON_NONE || axis_y(scr)) return false;
    ribbon_t *r = &scr->ribbon;
    int fx0, fy0, fx1, fy1;
    screen_win_frame(scr, i, &fx0, &fy0, &fx1, &fy1);
    (void)ribbon_focus(r, i);
    bool changed = false;
    if (scr->grab_kind == SCREEN_GRAB_WIDTH) {
        int want = (x - fx0 + 1 - 7) / (int)FONT_CELL_W;           /* columns: a frame spans 8c + 7 px (16c + 7) */
        uint16_t sw = r->screen_w;
        ribbon_size_t presets[4] = { RIBBON_COLS_TWO_FIFTHS(sw), RIBBON_COLS_HALF(sw), RIBBON_COLS_TWO_THIRDS(sw), ribbon_size_full(r) };
        ribbon_size_t best = presets[0];
        for (unsigned k = 1; k < 4u; k++) {
            int d = want - (int)presets[k], db = want - (int)best;
            if ((d < 0 ? -d : d) < (db < 0 ? -db : db)) best = presets[k];
        }
        if (best != r->wins[i].size) changed = ribbon_set_width(r, best);
    } else {
        int want = (y - fy0 + 1 - (int)r->y_extra) / (int)FONT_CELL_H;   /* the upper window's rows */
        uint8_t f = ribbon_col_first(r, i), e = ribbon_col_end(r, i);
        int32_t total = 0;
        {
            int32_t cell = (int32_t)FONT_CELL_H;
            int32_t px = cell * (int32_t)r->y_full - (int32_t)(e - f - 1) * ((int32_t)r->y_extra + RIBBON_GAP);
            total = px > 0 ? px / cell : 0;
        }
        uint8_t best = RIBBON_SHARE_THIRD;
        int bd = 1 << 30;
        for (uint8_t sh = RIBBON_SHARE_THIRD; sh <= RIBBON_SHARE_TWO_THIRDS; sh++) {
            int rows = sh == RIBBON_SHARE_THIRD ? (int)(total / 3) : sh == RIBBON_SHARE_HALF ? (int)(total / 2) : (int)(2 * total / 3);
            int d = want - rows;
            if (d < 0) d = -d;
            if (d < bd) { bd = d; best = sh; }
        }
        if (ribbon_share_now(r, i) != best) changed = ribbon_set_height(r, best);
    }
    if (changed) {
        r->m_view = r->m_target;
        (void)place(scr, scr->layout);
        draw_all_from(scr, true);
    }
    return changed;
}

LCDTERM_UTEXT void screen_canvas_vterm(screen_t *scr, uint8_t vid, const uint8_t *req, uint32_t n, uint8_t *reply, int16_t caller_pid) {
    uint8_t status = 0, pixel = 0;
    uint8_t op = n ? req[0] : 0;
    /* Requests that return early fill only what they answer; the rest says
     * where the focus is, never what the caller's buffer held before -- a
     * stale [1] made the input path switch the active terminal. */
    for (uint32_t i = 0; i < SCREEN_REPLY_LEN; i++) reply[i] = 0;   /* no libc in the U-mode domain */
    /* Anything else done to the windows closes the title-bar menu first. */
    if (scr->menu_type != RIBBON_WIN_EMPTY &&
        (op == '<' || op == '>' || op == '[' || op == ']' || op == 'J' || op == 'M' || op == 'w' || op == 'j' ||
         op == '^' || op == 'm' || op == 'h' || op == 'f' || op == 'C' || op == 'N' || op == 'k' || op == 'X'))
        menu_close(scr);
    if (scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count) {
        reply[1] = window_vterm(scr, scr->ribbon.active_idx);
        reply[10] = scr->ribbon.wins[scr->ribbon.active_idx].type;
        reply[11] = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
    }
    if (op == 'L') {
        char name_buf[SCREEN_CTITLE_MAX];
        const char *name = NULL;
        if (n >= 3 && req[2] != '\0') {
            uint32_t nl = 0;
            while (2u + nl < n && nl + 1u < sizeof(name_buf) && req[2u + nl]) {
                name_buf[nl] = (char)req[2u + nl];
                nl++;
            }
            name_buf[nl] = '\0';
            name = name_buf;
        }
        uint8_t raw_layout = (n >= 2) ? req[1] : 0;
        uint8_t layout = raw_layout & 0x7fu;
        uint8_t format = (raw_layout & 0x80u) ? CANVAS_FMT_RGB565 : CANVAS_FMT_1BPP;
        status = (n >= 2 && screen_set_layout_vterm_named_fmt(scr, vid, layout, name, format, caller_pid)) ? 0 : 1;
    } else if (op == 'y') {
        /* Press feedback on the on-screen keyboard: only the keyboard is
         * drawn again, at the focused terminal's window. */
        status = 0;
        reply[1] = 0;
#if defined(TOUCH_PRESENT)
        int ox, oy, ow, oh;
        if (n == 2 && req[1] == 'r') {
            /* a held key's repeat: its code as a tap's ([8] 0xBB), if it has one */
            uint16_t key = scr->osk_visible ? osk_repeat_key(scr->osk_pressed) : 0;
            if (key) {
                reply[6] = (uint8_t)key;
                reply[7] = (uint8_t)(key >> 8);
                reply[8] = 0xBB;
            }
        } else if (scr->osk_visible && screen_osk_rect(scr, &ox, &oy, &ow, &oh)) {
            int pressed = -1;
            if (n >= 5) pressed = osk_key_at(arg16(req, n, 0) - ox, arg16(req, n, 1) - oy, ow, oh);
            if (pressed != scr->osk_pressed) {
                scr->osk_pressed = (int16_t)pressed;
                osk_draw(&scr->cv, ox, oy, ow, oh, scr->osk_modifiers, scr->osk_pressed);
                reply[1] = 1;
            }
        } else {
            scr->osk_pressed = -1;
        }
#endif
        reply[0] = status;                               /* not the common reply: [1] is ours */
        return;
    } else if (op == 'E') {
        /* `uxbench`'s screen check: the screen as the partial updates left
         * it against draw_all() of the same state. Leaves the full redraw. */
        uint32_t h0[SCREEN_CHECK_BANDS], c0[SCREEN_CHECK_CHUNKS];
        unsigned nb = (scr->cv.h + 15u) / 16u, nc = scr->cv.w / 32u;
        if (nb > SCREEN_CHECK_BANDS) nb = SCREEN_CHECK_BANDS;
        if (nc > SCREEN_CHECK_CHUNKS) nc = SCREEN_CHECK_CHUNKS;
        for (unsigned b = 0; b < nb; b++) h0[b] = canvas_band_hash(&scr->cv, b);
        for (unsigned c = 0; c < nc; c++) c0[c] = canvas_chunk_hash(&scr->cv, c);
        int moving = -1;                               /* changed while being looked at */
        for (unsigned b = 0; b < nb && moving < 0; b++)
            if (canvas_band_hash(&scr->cv, b) != h0[b]) moving = (int)b;
        reply[11] = (uint8_t)(moving < 0 ? 0xff : moving);
        draw_all(scr);
        int cfirst = -1, clast = -1;
        for (unsigned c = 0; c < nc; c++)
            if (canvas_chunk_hash(&scr->cv, c) != c0[c]) { if (cfirst < 0) cfirst = (int)c; clast = (int)c; }
        reply[14] = (uint8_t)(cfirst < 0 ? 0xff : cfirst);   /* top 32 rows, in columns of 32 px */
        reply[15] = (uint8_t)(clast < 0 ? 0xff : clast);
        int first = -1, last = -1;
        for (unsigned b = 0; b < nb; b++)
            if (canvas_band_hash(&scr->cv, b) != h0[b]) { if (first < 0) first = (int)b; last = (int)b; }
        reply[1] = first >= 0 ? 1u : 0u;
        reply[12] = (uint8_t)(first < 0 ? 0 : first);   /* in bands of 16 rows; [2..9] are the common reply's */
        reply[13] = (uint8_t)(last < 0 ? 0 : last);
        status = 0;
    } else if (op == 'W') {
        /* reader (or launcher) slot req[1]'s backing changed: copied into
         * its tile alone, not the whole screen redrawn. Nothing while the
         * ribbon animates (its frames draw everything) or the window is off
         * screen. */
        status = 1;
        uint8_t rid = (n >= 2) ? req[1] : 0xffu;
        for (uint8_t i = 0; i < scr->ribbon.count && rid < SCREEN_MAX_READERS; i++) {
            const ribbon_win_t *w = &scr->ribbon.wins[i];
            if (!ribbon_is_view(w->type) || w->vterm_id != rid) continue;
            status = 0;
            if (scr->animating || (fs_win(scr) != RIBBON_NONE && fs_win(scr) != i) || !scr->readers[rid].in_use) break;
            int ccx, ccy, cw_w, cw_h;
            screen_win_content(scr, i, &ccx, &ccy, &cw_w, &cw_h);
            cw_h -= screen_osk_rows(scr, i);
            if (screen_win_shown(scr, i) && cw_w > 0 && cw_h > 0)
                blit_canvas_backing(scr, (uint8_t)(SCREEN_MAX_CANVASES + rid), ccx, ccy, cw_w, cw_h);
            break;
        }
    } else if (op == 'T') {
        if (scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count &&
            scr->ribbon.wins[scr->ribbon.active_idx].type == RIBBON_WIN_READER) {
            uint8_t rid = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
            if (rid < SCREEN_MAX_READERS) {
                uint32_t len = n - 1u;
                if (len > SCREEN_CTITLE_MAX - 1u) {
                    len = SCREEN_CTITLE_MAX - 1u;
                    while (len > 0 && (req[1u + len] & 0xc0u) == 0x80u) len--;
                }
                for (uint32_t i = 0; i < len; i++) scr->readers[rid].title[i] = (char)req[1u + i];
                scr->readers[rid].title[len] = '\0';
                ribbon_set_title(&scr->ribbon, scr->ribbon.active_idx, scr->readers[rid].title);
                if (screen_win_shown(scr, scr->ribbon.active_idx)) {
                    int fx0, fy0, fx1, fy1;
                    screen_win_frame(scr, scr->ribbon.active_idx, &fx0, &fy0, &fx1, &fy1);
                    draw_titlebar(&scr->cv, fx0, fy0, fx1, scr->readers[rid].title, true, TB_CLOSE | TB_ZOOM);
                }
            }
            status = 0;
        } else {
            int cid = canvas_for(scr, vid, caller_pid);
            if (cid < 0) cid = 0;

            uint32_t len = n - 1u;
            if (len > SCREEN_CTITLE_MAX - 1u) {
                len = SCREEN_CTITLE_MAX - 1u;
                while (len > 0 && (req[1u + len] & 0xc0u) == 0x80u) len--;
            }
            for (uint32_t i = 0; i < len; i++) {
                scr->canvases[cid].title[i] = (char)req[1u + i];
                scr->ctitle[i] = (char)req[1u + i];
            }
            scr->canvases[cid].title[len] = '\0';
            scr->ctitle[len] = '\0';

            int c_win = ribbon_find_canvas_slot(&scr->ribbon, (uint8_t)cid);
            if (c_win >= 0) {
                ribbon_set_title(&scr->ribbon, (uint8_t)c_win, scr->canvases[cid].title);
                if (screen_win_shown(scr, (unsigned)c_win)) {
                    int fx0, fy0, fx1, fy1;
                    screen_win_frame(scr, (unsigned)c_win, &fx0, &fy0, &fx1, &fy1);
                    bool active = (c_win == (int)scr->ribbon.active_idx);
                    draw_titlebar(&scr->cv, fx0, fy0, fx1, scr->canvases[cid].title, active, TB_CLOSE | TB_ZOOM);
                }
            }
            status = 0;
        }
    } else if (op == 'M') {
        if (ribbon_toggle_maximize(&scr->ribbon)) {
            scr->ribbon.m_view = scr->ribbon.m_target;
            (void)place(scr, scr->layout);
            draw_all_from(scr, true);
            status = 0;
        } else {
            status = 1;
        }
    } else if (op == 'w') {
        int dir = n >= 2 ? (int)(int8_t)req[1] : 0;   /* -1 / 1 a step, 2 the next preset round */
        if (dir == 2 ? ribbon_cycle_active(&scr->ribbon) : ribbon_resize_active(&scr->ribbon, dir > 0)) {
            scr->ribbon.m_view = scr->ribbon.m_target;
            (void)place(scr, scr->layout);
            draw_all_from(scr, true);
            status = 0;
        } else {
            status = 1;
        }
    } else if (op == 'X') {
        int cid = requester_canvas(scr, vid, caller_pid);
        if (cid >= 0 && scr->canvases[cid].locked) {
            status = 1;
        } else {
            int c_win = (cid >= 0) ? ribbon_find_canvas_slot(&scr->ribbon, (uint8_t)cid) : -1;
            int t_win = ribbon_find_vterm(&scr->ribbon, vid);
            if (t_win < 0 && scr->ribbon.active_idx < scr->ribbon.count &&
                scr->ribbon.wins[scr->ribbon.active_idx].type == RIBBON_WIN_TERM) {
                t_win = (int)scr->ribbon.active_idx;
            }

            if (c_win < 0) {
                /* No canvas for this terminal: open split canvas! */
                status = screen_set_layout_vterm(scr, vid, SCREEN_LAYOUT_SPLIT_HALF) ? 0 : 1;
            } else if (t_win >= 0 && c_win >= 0) {
                /* Swap position of terminal and canvas */
                store_save(scr);
                ribbon_swap(&scr->ribbon, (uint8_t)t_win, (uint8_t)c_win);
                scr->swapped = (uint8_t)!scr->swapped;
                scr->ribbon.m_target = ribbon_compute_viewport(&scr->ribbon, scr->ribbon.active_idx, scr->ribbon.m_view);
                scr->ribbon.m_view = scr->ribbon.m_target;
                (void)place(scr, scr->layout);
                draw_all_from(scr, true);
                status = 0;
            } else {
                status = 1;
            }
        }
    } else if (op == 'N') {
        /* Insert a new window in the ribbon (Cmd+Enter) */
        uint8_t n_vid = (n >= 2) ? req[1] : 0;
        /* req[2] columns across; down the screen a new window is half the screen */
        uint8_t cols = (n >= 3 && req[2] && !axis_y(scr)) ? req[2] : ribbon_size_half(&scr->ribbon);
        /* The title is the request's tail, n - 3 bytes with no NUL of its
         * own: in the lcdterm task it was read on into whatever the
         * buffer held from the request before -- usually a terminal's
         * output, which then became the title. */
        char tbuf[RIBBON_TITLE_MAX];
        uint32_t tl = 0;
        while (3u + tl < n && tl + 1u < sizeof(tbuf) && req[3u + tl]) {
            tbuf[tl] = (char)req[3u + tl];
            tl++;
        }
        tbuf[tl] = '\0';
        const char *title = tl ? tbuf : 0;
        char def_title[16];
        if (!title) {
            def_title[0] = 'l'; def_title[1] = 's'; def_title[2] = 'h';
            def_title[3] = ' '; def_title[4] = '[';
            def_title[5] = (char)('0' + (n_vid % 10));
            def_title[6] = ']'; def_title[7] = '\0';
            title = def_title;
        }
        if (scr->ribbon.count == 1 && scr->ribbon.wins[0].size > ribbon_size_half(&scr->ribbon)) {
            scr->ribbon.wins[0].size = ribbon_size_half(&scr->ribbon);
        }
        int idx = ribbon_insert(&scr->ribbon, (uint8_t)(scr->ribbon.active_idx + 1u),
                                RIBBON_WIN_TERM, n_vid, cols, title);
        if (idx >= 0) {
            int t = screen_alloc_term(scr, n_vid);
            if (t >= 0 && title) {
                uint32_t tlen = cstr_len(title);
                vtterm_set_title(&scr->terms[t].vt, title, tlen);
            }
            scr->ribbon.wins[idx].owner_pid = caller_pid;
            scr->ribbon.active_idx = (uint8_t)idx;
            ribbon_layout(&scr->ribbon);
            scr->ribbon.m_target = ribbon_compute_viewport(&scr->ribbon, scr->ribbon.active_idx, scr->ribbon.m_view);
            scr->ribbon.m_view = scr->ribbon.m_target;
            (void)place(scr, scr->layout);
            draw_all_from(scr, true);
            status = 0;
            reply[1] = n_vid;
        } else {
            status = 1;
        }
    } else if (op == '<') {
        /* Focus left window (Cmd+Left) */
        int32_t start_xv = scr->ribbon.m_view;
        if (ribbon_focus_step(&scr->ribbon, -1)) {
            screen_animate_ribbon(scr, 255, 0, 0, 255, 0, 0, start_xv);
            status = 0;
            reply[1] = window_vterm(scr, scr->ribbon.active_idx);
            reply[10] = scr->ribbon.wins[scr->ribbon.active_idx].type;
            reply[11] = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
        } else {
            status = 1;
        }
    } else if (op == '>') {
        /* Focus right window (Cmd+Right) */
        int32_t start_xv = scr->ribbon.m_view;
        if (ribbon_focus_step(&scr->ribbon, 1)) {
            screen_animate_ribbon(scr, 255, 0, 0, 255, 0, 0, start_xv);
            status = 0;
            reply[1] = window_vterm(scr, scr->ribbon.active_idx);
            reply[10] = scr->ribbon.wins[scr->ribbon.active_idx].type;
            reply[11] = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
        } else {
            status = 1;
        }
    } else if ((op == '[' || op == ']') && !axis_y(scr) && scr->ribbon.active_idx < scr->ribbon.count &&
               (ribbon_col_end(&scr->ribbon, scr->ribbon.active_idx) - ribbon_col_first(&scr->ribbon, scr->ribbon.active_idx) > 1 ||
                (op == '[' && scr->ribbon.active_idx > 0 &&
                 scr->ribbon.active_idx - ribbon_col_first(&scr->ribbon, (uint8_t)(scr->ribbon.active_idx - 1u)) > 1) ||
                (op == ']' && scr->ribbon.active_idx + 1u < scr->ribbon.count &&
                 ribbon_col_end(&scr->ribbon, (uint8_t)(scr->ribbon.active_idx + 1u)) - scr->ribbon.active_idx > 2))) {
        /* A column with a stack in it, moved past the next: the view
         * follows, the windows are not animated one by one. */
        int32_t start_xv = scr->ribbon.m_view;
        if (ribbon_move(&scr->ribbon, scr->ribbon.active_idx, op == '[' ? -1 : 1)) {
            screen_animate_ribbon(scr, 255, 0, 0, 255, 0, 0, start_xv);
            status = 0;
        } else {
            status = 1;
        }
    } else if (op == '[') {
        /* Move active window left (Cmd+Ctrl+Left) */
        uint8_t from_idx = scr->ribbon.active_idx;
        if (from_idx > 0 && from_idx < scr->ribbon.count) {
            uint8_t to_idx = (uint8_t)(from_idx - 1u);
            int32_t a_start_rx0 = scr->ribbon.wins[from_idx].m0;
            int32_t a_start_rx1 = scr->ribbon.wins[from_idx].m1;
            int32_t b_start_rx0 = scr->ribbon.wins[to_idx].m0;
            int32_t b_start_rx1 = scr->ribbon.wins[to_idx].m1;
            int32_t start_xv = scr->ribbon.m_view;
            if (ribbon_move(&scr->ribbon, from_idx, -1)) {
                screen_animate_ribbon(scr, to_idx, a_start_rx0, a_start_rx1,
                                           from_idx, b_start_rx0, b_start_rx1,
                                           start_xv);
                status = 0;
            } else {
                status = 1;
            }
        } else {
            status = 1;
        }
    } else if (op == ']') {
        /* Move active window right (Cmd+Ctrl+Right) */
        uint8_t from_idx = scr->ribbon.active_idx;
        if (from_idx + 1 < scr->ribbon.count) {
            uint8_t to_idx = (uint8_t)(from_idx + 1u);
            int32_t a_start_rx0 = scr->ribbon.wins[from_idx].m0;
            int32_t a_start_rx1 = scr->ribbon.wins[from_idx].m1;
            int32_t b_start_rx0 = scr->ribbon.wins[to_idx].m0;
            int32_t b_start_rx1 = scr->ribbon.wins[to_idx].m1;
            int32_t start_xv = scr->ribbon.m_view;
            if (ribbon_move(&scr->ribbon, from_idx, 1)) {
                screen_animate_ribbon(scr, to_idx, a_start_rx0, a_start_rx1,
                                           from_idx, b_start_rx0, b_start_rx1,
                                           start_xv);
                status = 0;
            } else {
                status = 1;
            }
        } else {
            status = 1;
        }
    } else if (op == 'J') {
        /* Jump directly to window N (Cmd+1..9) */
        uint8_t target = (n >= 2) ? req[1] : 0;
        int32_t start_xv = scr->ribbon.m_view;
        if (ribbon_focus(&scr->ribbon, target)) {
            screen_animate_ribbon(scr, 255, 0, 0, 255, 0, 0, start_xv);
            status = 0;
            reply[1] = window_vterm(scr, scr->ribbon.active_idx);
            reply[10] = scr->ribbon.wins[scr->ribbon.active_idx].type;
            reply[11] = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
        } else {
            status = 1;
        }
    } else if (op == 'P' && scr->menu_type != RIBBON_WIN_EMPTY) {
        /* A tap or click with the title-bar menu open: an item does what
         * it says (a dimmed one nothing); anywhere else only closes it. */
        int px = arg16(req, n, 0), py = arg16(req, n, 1);
        uint8_t idx = menu_win(scr);
        int i = idx != RIBBON_NONE ? menu_hit(scr, px, py) : -1;
        if (i >= 0 && !(scr->menu_dim & (1u << i))) {
            menu_act(scr, idx, scr->menu_item[i], reply);
            if (reply[8] == 0xCC || reply[8] == 0xCE || reply[8] == SCREEN_REPLY_RELAID) return;
        }
        menu_close(scr);
        reply[0] = 0;
        reply[8] = SCREEN_REPLY_TAKEN;
        return;
    } else if (op == 'G') {
        /* 'G' 2 x y: a press on a handle starts its drag (refused off
         * one); 'G' 1 x y: the pointer moved (reply[8]
         * SCREEN_REPLY_RELAID when the windows changed); 'G' 0: let go.
         * ('g' is a canvas's pixel read.) */
        uint8_t mode = n >= 2 ? req[1] : 0;
        int px = arg16(req + 1, n - 1, 0), py = arg16(req + 1, n - 1, 1);
        status = 0;
        if (mode == 2) {
            uint8_t w = 0;
            unsigned kind = handle_at(scr, px, py, &w);
            scr->grab_kind = (uint8_t)kind;
            if (kind) {
                scr->grab_type = scr->ribbon.wins[w].type;
                scr->grab_id = scr->ribbon.wins[w].vterm_id;
            } else {
                status = 1;
            }
        } else if (mode == 1) {
            if (grab_move(scr, px, py)) {
                reply[0] = 0;
                reply[1] = window_vterm(scr, scr->ribbon.active_idx);
                reply[8] = SCREEN_REPLY_RELAID;
                return;
            }
        } else {
            scr->grab_kind = 0;
        }
    } else if (op == 'n') {
        /* 'n' 1 x y: the title-bar menu of the window whose title bar is at
         * (x, y), under it (refused off a title bar); 'n' 0: closed;
         * 'n' 2 x y: the item under the pointer highlighted; 'n' 3 i: item
         * i -- [1] its MI_*, [2] dimmed, [3] ticked, [4..11] its box
         * (x0, y0, x1, y1), [12..] its label. */
        uint8_t mode = n >= 2 ? req[1] : 0;
        int px = arg16(req + 1, n - 1, 0), py = arg16(req + 1, n - 1, 1);
        status = 0;
        if (mode == 1) {
            int idx = fs_win(scr) == RIBBON_NONE ? window_at(scr, px, py) : -1;
            int fx0 = 0, fy0 = 0, fx1 = 0, fy1 = 0;
            if (idx >= 0) screen_win_frame(scr, (unsigned)idx, &fx0, &fy0, &fx1, &fy1);
            if (idx < 0 || py < fy0 - 2 * (int)CHROME_SCALE || py >= fy0 + SCREEN_TITLEBAR_H + 4 * (int)CHROME_SCALE) {
                status = 1;
            } else {
                menu_build(scr, (uint8_t)idx, px, fy0 + SCREEN_TITLEBAR_H);
                draw_wm_menu(scr);
            }
        } else if (mode == 2) {
            int hl = menu_win(scr) != RIBBON_NONE ? menu_hit(scr, px, py) : -1;
            if (hl >= 0 && (scr->menu_dim & (1u << hl))) hl = -1;
            if (hl != scr->menu_hl) {
                /* only the two items change: inverted back and inverted */
                int a, b, x0 = scr->menu_x0 + (int)CHROME_SCALE, x1 = scr->menu_x1 - 3 * (int)CHROME_SCALE;
                if (scr->menu_hl >= 0) {
                    menu_item_rows(scr, scr->menu_hl, &a, &b);
                    canvas1_invert(&scr->cv, x0, a, x1, b);
                }
                if (hl >= 0) {
                    menu_item_rows(scr, hl, &a, &b);
                    canvas1_invert(&scr->cv, x0, a, x1, b);
                }
                scr->menu_hl = (int8_t)hl;
            }
        } else if (mode == 3) {
            uint8_t i = n >= 3 ? req[2] : 0xffu;
            if (menu_win(scr) == RIBBON_NONE || i >= scr->menu_n) {
                status = 1;
            } else {
                int a, b;
                menu_item_rows(scr, i, &a, &b);
                const menu_text_t *t = &k_menu_text[scr->menu_item[i]];
                int x0 = scr->menu_x0 + (int)CHROME_SCALE, x1 = scr->menu_x1 - 3 * (int)CHROME_SCALE;
                reply[0] = 0;
                reply[1] = scr->menu_item[i];
                reply[2] = (scr->menu_dim >> i) & 1u;
                reply[3] = (scr->menu_tick >> i) & 1u;
                reply[4] = (uint8_t)x0; reply[5] = (uint8_t)(x0 >> 8);
                reply[6] = (uint8_t)a;  reply[7] = (uint8_t)(a >> 8);
                reply[8] = (uint8_t)x1; reply[9] = (uint8_t)(x1 >> 8);
                reply[10] = (uint8_t)b; reply[11] = (uint8_t)(b >> 8);
                uint32_t k = 0;
                while (k < 19u && t->label[k]) { reply[12 + k] = (uint8_t)t->label[k]; k++; }
                reply[12 + k] = 0;
                return;
            }
        } else {
            menu_close(scr);
        }
    } else if (op == 'P' && screen_overlay_band(scr) && (scr->fs_overlay & SCREEN_FS_REVEAL) &&
               arg16(req, n, 1) >= SCREEN_MENU_H && arg16(req, n, 1) < (int)SCREEN_FS_BAND) {
        /* A tap on a full-screen window's revealed title bar: its close box
         * closes the window, anywhere else leaves full screen. */
        int px = arg16(req, n, 0), py = arg16(req, n, 1);
        uint8_t fs = fs_win(scr);
        if (py >= CHROME_CLOSE_Y0 && py < CHROME_CLOSE_Y1 && px >= CHROME_CLOSE_X0(0) && px <= CHROME_CLOSE_X1(0) &&
            !(scr->ribbon.wins[fs].flags & RIBBON_FLAG_NO_CLOSE) && close_window(scr, fs, reply)) {
            reply[0] = 0;
            reply[1] = window_vterm(scr, scr->ribbon.active_idx);
            if (reply[8] != 0xCE) reply[8] = 0xCC;
            return;
        }
        set_fullscreen(scr, false);
        reply[0] = 0;
        reply[1] = window_vterm(scr, scr->ribbon.active_idx);
        reply[8] = SCREEN_REPLY_RELAID;
        reply[10] = scr->ribbon.wins[scr->ribbon.active_idx].type;
        reply[11] = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
        return;
    } else if (op == 'P') {
        /* 47.12: a tap at (x, y) in screen pixels. On the menu bar: the
         * minimap block nearest to it; below: the window under it. Focuses
         * that window; tapping the focused one is a no-op that succeeds.
         * Over a full-screen window the menu bar is there only revealed. */
        int px = arg16(req, n, 0), py = arg16(req, n, 1);
        bool menu = fs_win(scr) == RIBBON_NONE || (scr->fs_overlay & SCREEN_FS_REVEAL);
        if (py < SCREEN_MENU_H && menu) {
            int rx, icon_left, sx;
            menu_geometry(scr, &rx, &icon_left, &sx);
            if (px < sx - 8 * CHROME_SCALE) {
                /* Tapped "LugalOS" system title on the left of the menu bar -> open/focus Launcher */
                reply[0] = 0;
                reply[8] = 0xAA;
                return;
            }
            int st = status_hit(scr, px);
            if (st >= 0) {                               /* the right end: the Settings app, at what was tapped */
                reply[0] = 0;
                reply[8] = SCREEN_REPLY_SETTINGS;
                reply[9] = (uint8_t)st;
                return;
            }
        }
        int idx = (py < SCREEN_MENU_H + 2 * (int)CHROME_SCALE && menu) ? minimap_hit(scr, px) : window_at(scr, px, py);
        /* Check for Macintosh close box tap on title bar */
        int fx0 = 0, fy0 = 0, fx1 = 0, fy1 = 0;
        if (idx >= 0) screen_win_frame(scr, (unsigned)idx, &fx0, &fy0, &fx1, &fy1);
        int ty = py - (fy0 - SCREEN_TILE_Y);             /* as if the window's title bar were at SCREEN_TILE_Y */
        if (idx >= 0 && ty >= CHROME_CLOSE_Y0 && ty < CHROME_CLOSE_Y1 && fx1 < (int)scr->cv.w &&
            px >= CHROME_ZOOM_X0(fx1) && px <= CHROME_ZOOM_X1(fx1) && fs_win(scr) == RIBBON_NONE) {
            /* The zoom box: Cmd+F for this window. */
            (void)ribbon_focus(&scr->ribbon, (uint8_t)idx);
            if (ribbon_toggle_maximize(&scr->ribbon)) {
                fullscreen_follow_focus(scr);
                scr->ribbon.m_view = scr->ribbon.m_target;
                (void)place(scr, scr->layout);
                draw_all_from(scr, true);
            }
            reply[0] = 0;
            reply[1] = window_vterm(scr, scr->ribbon.active_idx);
            reply[8] = SCREEN_REPLY_RELAID;
            reply[10] = scr->ribbon.wins[scr->ribbon.active_idx].type;
            reply[11] = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
            return;
        }
        if (idx >= 0 && ty >= CHROME_CLOSE_Y0 && ty < CHROME_CLOSE_Y1) {
            if (px >= CHROME_CLOSE_X0(fx0) && px <= CHROME_CLOSE_X1(fx0)) {
                if (!(scr->ribbon.wins[idx].flags & RIBBON_FLAG_NO_CLOSE)) {
                    if (close_window(scr, (uint8_t)idx, reply)) {
                        reply[0] = 0;
                        reply[1] = window_vterm(scr, scr->ribbon.active_idx);
                        if (reply[8] != 0xCE) reply[8] = 0xCC; /* closed (0xCE: its program asked) */
                        return;
                    }
                }
            }
        }
        if (idx >= 0 && idx == (int)scr->ribbon.active_idx) {
            const ribbon_win_t *w = &scr->ribbon.wins[idx];
#if defined(TOUCH_PRESENT)
            if (ribbon_is_view(w->type) && screen_osk_rows(scr, (unsigned)idx) > 0 && osk_tap(scr, (uint8_t)idx, px, py, reply))
                return;
#endif
            if (ribbon_is_view(w->type) || w->type == RIBBON_WIN_CANVAS) {
                int cx = px - fx0;
                int cy = py - (fy0 + SCREEN_TITLEBAR_H);
                reply[0] = 0;
                reply[1] = window_vterm(scr, (uint8_t)idx);
                reply[2] = (uint8_t)(cx & 0xff);
                reply[3] = (uint8_t)((cx >> 8) & 0xff);
                reply[4] = (uint8_t)(cy & 0xff);
                reply[5] = (uint8_t)((cy >> 8) & 0xff);
                reply[10] = w->type;
                reply[11] = w->vterm_id;
                return;
            }
#if defined(TOUCH_PRESENT)
            if (w->type == RIBBON_WIN_TERM) {
                int vx0 = fx0, vx1 = fx1, tile_y1 = fy1;
                bool kbd_attached = (n >= 6 && req[5] != 0);

                if (screen_osk_rows(scr, (unsigned)idx) > 0) {
                    if (osk_tap(scr, (uint8_t)idx, px, py, reply)) return;
                } else if (!kbd_attached) {
                    int sc = (int)CHROME_SCALE;
                    int btn_w = 64 * sc;
                    int btn_h = 22 * sc;
                    int btn_x = vx1 - btn_w - 6 * sc;
                    int btn_y = tile_y1 - btn_h - 6 * sc;
                    if ((px >= btn_x && px < btn_x + btn_w && py >= btn_y && py < btn_y + btn_h) ||
                        (py >= tile_y1 - 60 * sc && py < tile_y1) ||
                        (px >= vx0 && px < vx1 && py >= fy0 + SCREEN_TITLEBAR_H && py < tile_y1)) {
                        scr->osk_visible = 1;
                        scr->osk_view_type = 0;                  /* the terminal's */
                        place(scr, scr->layout);
                        draw_all_from(scr, false);
                        reply[0] = 0;
                        return;
                    }
                }
            }
#endif
            status = 0;
        } else if (idx >= 0) {
            int32_t start_xv = scr->ribbon.m_view;
            if (ribbon_focus(&scr->ribbon, (uint8_t)idx)) {
                screen_animate_ribbon(scr, 255, 0, 0, 255, 0, 0, start_xv);
                status = 0;
                reply[1] = window_vterm(scr, (uint8_t)idx);
                reply[10] = scr->ribbon.wins[idx].type;
                reply[11] = scr->ribbon.wins[idx].vterm_id;
            } else {
                status = 1;
            }
        } else {
            status = 1;
        }
    } else if (op == 'U' || op == 'v') {
        /* A view's window: 'U' the launcher's; 'v' type flags [title] any
         * view's (screen.h). */
        if (op == 'U') {
            char l_title[9];
            l_title[0] = 'L'; l_title[1] = 'a'; l_title[2] = 'u'; l_title[3] = 'n';
            l_title[4] = 'c'; l_title[5] = 'h'; l_title[6] = 'e'; l_title[7] = 'r';
            l_title[8] = '\0';
            open_view_window(scr, RIBBON_WIN_LAUNCHER, SCREEN_VIEW_SINGLETON | SCREEN_VIEW_NO_CLOSE, l_title, reply);
        } else {
            char title[RIBBON_TITLE_MAX];
            uint32_t tl = 0;
            while (3u + tl < n && tl + 1u < sizeof(title) && req[3u + tl]) { title[tl] = (char)req[3u + tl]; tl++; }
            title[tl] = '\0';
            uint8_t type = n >= 2 ? req[1] : 0;
            if (!ribbon_is_view(type)) { reply[0] = 1; return; }
            open_view_window(scr, type, n >= 3 ? req[2] : 0, title, reply);
        }
        return;
    } else if (op == 'O') {
        /* Open or focus reader window:
         * req[1] = desired cols (0 = default)
         * req[2..n] = optional path
         * Returns: reply[1]=rid, reply[2..3]=width, reply[4..5]=height */
        char path_buf[128];
        const char *rpath = NULL;
        if (n >= 3 && req[2] != '\0') {
            uint32_t pl = 0;
            while (2u + pl < n && pl + 1u < sizeof(path_buf) && req[2u + pl]) {
                path_buf[pl] = (char)req[2u + pl];
                pl++;
            }
            path_buf[pl] = '\0';
            rpath = path_buf;
        }

        /* Check if reader with this path is already open in ribbon */
        if (rpath && *rpath) {
            for (uint8_t i = 0; i < scr->ribbon.count; i++) {
                if (scr->ribbon.wins[i].type == RIBBON_WIN_READER) {
                    uint8_t r_id = scr->ribbon.wins[i].vterm_id;
                    if (r_id < SCREEN_MAX_READERS && scr->readers[r_id].in_use &&
                        cstr_eq(scr->readers[r_id].path, rpath)) {
                        ribbon_focus(&scr->ribbon, i);
                        scr->ribbon.m_view = scr->ribbon.m_target;
                        (void)place(scr, scr->layout);
                        draw_all_from(scr, true);
                        reply[0] = 0;
                        reply[1] = r_id;
                        int r_x, r_y, r_w, r_h;
                        screen_win_content(scr, i, &r_x, &r_y, &r_w, &r_h);
                        reply[2] = (uint8_t)(r_w & 0xff); reply[3] = (uint8_t)((r_w >> 8) & 0xff);
                        reply[4] = (uint8_t)(r_h & 0xff); reply[5] = (uint8_t)((r_h >> 8) & 0xff);
                        return;
                    }
                }
            }
        }

        int rid = screen_alloc_reader(scr, rpath);
        if (rid < 0) {
            status = 1;
        } else {
            bool from_launcher = (scr->ribbon.active_idx < scr->ribbon.count &&
                                  scr->ribbon.wins[scr->ribbon.active_idx].type == RIBBON_WIN_LAUNCHER);
            uint8_t reader_cols;
            uint8_t insert_idx;
            if (from_launcher) {
                reader_cols = (n >= 2 && req[1] && !axis_y(scr)) ? req[1] : ribbon_size_full(&scr->ribbon);
                insert_idx = (uint8_t)(scr->ribbon.active_idx + 1u);
            } else {
                /* The terminal and the reader share the screen: side by side,
                 * or down a portrait screen one above the other. */
                uint8_t text_cols = ribbon_size_half(&scr->ribbon);
                reader_cols = (n >= 2 && req[1] && !axis_y(scr)) ? req[1] : (uint8_t)(ribbon_size_pair(&scr->ribbon) - text_cols);
                int t_win = ribbon_find_vterm(&scr->ribbon, vid);
                if (t_win >= 0) {
                    scr->ribbon.wins[t_win].size = text_cols;
                } else if (scr->ribbon.active_idx < scr->ribbon.count) {
                    scr->ribbon.wins[scr->ribbon.active_idx].size = text_cols;
                    t_win = (int)scr->ribbon.active_idx;
                }
                insert_idx = (t_win >= 0) ? (uint8_t)(t_win + 1) : scr->ribbon.count;
            }
            char def_rtitle[8];
            def_rtitle[0] = 'R'; def_rtitle[1] = 'e'; def_rtitle[2] = 'a';
            def_rtitle[3] = 'd'; def_rtitle[4] = 'e'; def_rtitle[5] = 'r';
            def_rtitle[6] = '\0';
            const char *rtitle = scr->readers[rid].title[0] ? scr->readers[rid].title : def_rtitle;
            int idx = ribbon_insert(&scr->ribbon, insert_idx, RIBBON_WIN_READER, (uint8_t)rid, reader_cols, rtitle);
            if (idx >= 0) {
                scr->ribbon.wins[idx].owner_pid = caller_pid;
                ribbon_focus(&scr->ribbon, (uint8_t)idx);
                scr->ribbon.m_view = scr->ribbon.m_target;
                (void)place(scr, scr->layout);
                draw_all_from(scr, true);
                status = 0;
                reply[0] = 0;
                reply[1] = (uint8_t)rid;
                int r_x, r_y, r_w, r_h;
                screen_win_content(scr, (unsigned)idx, &r_x, &r_y, &r_w, &r_h);
                reply[2] = (uint8_t)(r_w & 0xff); reply[3] = (uint8_t)((r_w >> 8) & 0xff);
                reply[4] = (uint8_t)(r_h & 0xff); reply[5] = (uint8_t)((r_h >> 8) & 0xff);
                return;
            } else {
                screen_free_reader(scr, (uint8_t)rid);
                status = 1;
            }
        }
    } else if (op == 'V') {
        /* Focus window by vterm ID */
        uint8_t f_vid = (n >= 2) ? req[1] : 0;
        int idx = ribbon_find_vterm(&scr->ribbon, f_vid);
        int32_t start_xv = scr->ribbon.m_view;
        if (idx >= 0 && ribbon_focus(&scr->ribbon, (uint8_t)idx)) {
            screen_animate_ribbon(scr, 255, 0, 0, 255, 0, 0, start_xv);
            status = 0;
            reply[1] = window_vterm(scr, (uint8_t)idx);
            reply[10] = scr->ribbon.wins[idx].type;
            reply[11] = scr->ribbon.wins[idx].vterm_id;
        } else {
            status = 1;
        }
    } else if (op == 'k') {
        /* On-Screen Keyboard visibility & modifier control:
         * req[1]: 0 = hide, 1 = show, 2 = toggle
         * req[2]: modifier flags (bit 0 = shift, bit 1 = ctrl, bit 2 = sym)
         * req[3], req[4]: a view's type and instance -- out for its text
         * field (shown in its window while it has the focus); hidden only
         * if it is that view's. Without them: shown for the focused
         * terminal, hidden whoever has it (a keyboard came). */
        if (n >= 2) {
            bool for_view = n >= 5 && req[3] != 0;
            bool owner = !for_view || (scr->osk_view_type == req[3] && scr->osk_view_id == req[4]);
            if (req[1] == 2) {
                scr->osk_visible = (uint8_t)!scr->osk_visible;
            } else if (req[1] || owner) {
                scr->osk_visible = req[1] ? 1u : 0u;
            }
            if (req[1]) {
                scr->osk_view_type = for_view ? req[3] : 0;
                scr->osk_view_id = for_view ? req[4] : 0;
            }
            if (n >= 3) {
                scr->osk_modifiers = req[2];
            }
            (void)place(scr, scr->layout);
            draw_all_from(scr, false);
            status = 0;
        } else {
            status = 1;
        }
        reply[0] = status;
        reply[1] = scr->osk_visible;
        reply[2] = scr->osk_modifiers;
        return;
    } else if (op == 'R') {
        /* the ribbon. Bare: the window count, the focus and the
         * viewport. With an index: that window -- one per request, because
         * the reply is SCREEN_REPLY_LEN bytes and seven of them after the
         * header left no room for even one window, so `ribbon` listed none. */
        if (n >= 2) {
            uint8_t i = req[1];
            if (i >= scr->ribbon.count) {
                reply[0] = 1;
                return;
            }
            const ribbon_win_t *w = &scr->ribbon.wins[i];
            reply[0] = 0;
            reply[1] = w->type;
            reply[2] = w->vterm_id;
#if RIBBON_MAX_COLS > 255u
            reply[3] = (uint8_t)(w->size > 255u ? 255u : w->size);
#else
            reply[3] = w->size;
#endif
            int32_t m0 = w->m0, m1 = w->m1;
            if (i == fs_win(scr)) { m0 = 0; m1 = (int32_t)scr->cv.w + 1; }   /* full screen: content the screen's width */
            reply[4] = (uint8_t)(m0 & 0xff);
            reply[5] = (uint8_t)((m0 >> 8) & 0xff);
            reply[6] = (uint8_t)(m1 & 0xff);
            reply[7] = (uint8_t)((m1 >> 8) & 0xff);
            reply[8] = window_vterm(scr, i);
            uint8_t fmt = CANVAS_FMT_1BPP;
            if (w->type == RIBBON_WIN_CANVAS && w->vterm_id < SCREEN_MAX_CANVASES) {
                fmt = scr->canvases[w->vterm_id].format;
            }
            reply[9] = fmt;
            int r_x, r_y, r_w, r_h;
            screen_win_content(scr, i, &r_x, &r_y, &r_w, &r_h);
            if (ribbon_is_view(w->type)) r_h -= screen_osk_rows(scr, i);   /* the keyboard has the rest */
            if (n >= 3 && req[2] == 1) {
                /* Content dimensions (orientation-independent: m0..m1 is Y in portrait). */
                reply[4] = (uint8_t)(r_w & 0xff);
                reply[5] = (uint8_t)((r_w >> 8) & 0xff);
                reply[6] = (uint8_t)(r_h & 0xff);
                reply[7] = (uint8_t)((r_h >> 8) & 0xff);
            }
            reply[10] = (uint8_t)(r_h & 0xff);
            reply[11] = (uint8_t)((r_h >> 8) & 0xff);
            uint32_t tl = 0;
            while (tl < 19 && w->title[tl]) {
                reply[12 + tl] = (uint8_t)w->title[tl];
                tl++;
            }
            reply[12 + tl] = '\0';
            return;
        }
        reply[0] = 0;
        reply[1] = scr->ribbon.count;
        reply[2] = scr->ribbon.active_idx;
        reply[3] = (uint8_t)(scr->ribbon.m_view & 0xff);
        reply[4] = (uint8_t)((scr->ribbon.m_view >> 8) & 0xff);
        reply[5] = (uint8_t)(scr->ribbon.m_target & 0xff);
        reply[6] = (uint8_t)((scr->ribbon.m_target >> 8) & 0xff);
        reply[7] = RIBBON_AXIS(&scr->ribbon);
        reply[8] = fs_win(scr) != RIBBON_NONE ? 1u : 0u;   /* the focused window covers the screen */
        reply[9] = scr->fs_overlay;
        reply[12] = menu_win(scr) != RIBBON_NONE ? scr->menu_n : 0u;   /* an open title-bar menu's items */
        return;
    } else if (op == 'C') {
        /* Close active window (Cmd+Q) */
        status = close_window(scr, scr->ribbon.active_idx, reply) ? 0 : 1;
    } else if (op == 'u') {
        /* 'u' type slot: view `type`'s window on reader slot `slot`, closed
         * by its own program (a Lisp program's `ui-close`). */
        int idx = -1;
        for (uint8_t i = 0; n >= 3 && i < scr->ribbon.count && idx < 0; i++)
            if (scr->ribbon.wins[i].type == req[1] && scr->ribbon.wins[i].vterm_id == req[2]) idx = i;
        status = (idx >= 0 && ribbon_is_view(req[1]) && close_window_ex(scr, (uint8_t)idx, reply, true, false)) ? 0 : 1;
        if (status == 0) reply[8] = 0xCC;
    } else if (op == 'z') {
        /* 'z' x: what the menu bar's status area has at x -- reply[12] 1 and
         * reply[13] the SCREEN_STATUS_HIT_*, or reply[12] 0 left of it;
         * reply[14..15] the screen's width. Past [11]: the common tail below
         * fills [2..11]. For `ribbon list` and the tests. */
        int st = status_hit(scr, arg16(req, n, 0));
        reply[12] = st >= 0 ? 1u : 0u;
        reply[13] = (uint8_t)(st >= 0 ? st : 0);
        reply[14] = (uint8_t)(scr->cv.w & 0xFFu);
        reply[15] = (uint8_t)(scr->cv.w >> 8);
    } else if (op == 'Q') {
        /* close terminal `vid`'s window -- its vterm is gone
         * (vterm_destroy()), however it went: `exit`, `vterm close`. */
        int idx = (n >= 2) ? ribbon_find_vterm(&scr->ribbon, req[1]) : -1;
        status = (idx >= 0 && close_window_ex(scr, (uint8_t)idx, reply, true, false)) ? 0 : 1;
    } else if (op == 'q') {
        /* 'q' slot free: canvas `slot`'s window closed without asking -- its
         * program did not answer (free 0: the canvas kept for it, detached),
         * did not listen, or ended (free 1: the canvas freed, detached or not). */
        uint8_t cid = n >= 2 ? req[1] : 0xFF;
        bool free_it = n >= 3 && req[2];
        int idx = cid < SCREEN_MAX_CANVASES ? ribbon_find_canvas_slot(&scr->ribbon, cid) : -1;
        if (idx >= 0) {
            status = close_window_ex(scr, (uint8_t)idx, reply, true, !free_it) ? 0 : 1;
            if (status == 0) reply[8] = 0xCC;            /* a window closed: [10..15] say which */
        } else if (free_it && cid < SCREEN_MAX_CANVASES && scr->canvases[cid].in_use && scr->canvases[cid].detached) {
            screen_free_canvas(scr, cid);
            status = 0;
        } else {
            status = 1;
        }
    } else if (op == 'K') {
        int cid = requester_canvas(scr, vid, caller_pid);
        if (cid >= 0) {
            scr->canvases[cid].locked = (n >= 2 && req[1]) ? true : false;
        }
        scr->locked = (n >= 2 && req[1]) ? 1 : 0;
    } else if (op == 'Z') {
        scr->store_ok = 0;              /* 38.8 */
        scr->redrawing = 0;
        for (uint32_t i = 0; i < SCREEN_MAX_CANVASES; i++) scr->canvases[i].drawn_w = 0;
    } else if (op == 'D') {
        scr->redrawing = (n >= 2 && req[1]) ? 1 : 0;
    } else if (op == 'j' || op == '^' || op == 'm' || op == 'h') {
        /* Stacks (across a landscape screen): 'j' dir join the column on
         * that side or leave the stack for it (Cmd+[ / ]); '^' dir focus the
         * window above / below in the stack (Cmd+Up / Down); 'm' dir move it
         * there (Cmd+Ctrl+Up / Down); 'h' dir its height preset (-1, 1, or 2
         * round). Replies as '<' does: the focused window. */
        int dir = n >= 2 ? (int)(int8_t)req[1] : 0;
        int32_t start_xv = scr->ribbon.m_view;
        bool done = op == 'j' ? ribbon_join(&scr->ribbon, dir)
                  : op == '^' ? ribbon_focus_stack(&scr->ribbon, dir)
                  : op == 'm' ? ribbon_move_stack(&scr->ribbon, dir)
                  : ribbon_height(&scr->ribbon, dir);
        if (done) {
            if (op == '^') {
                fullscreen_follow_focus(scr);
                screen_animate_ribbon(scr, 255, 0, 0, 255, 0, 0, start_xv);
            } else {
                scr->ribbon.m_view = scr->ribbon.m_target;
                (void)place(scr, scr->layout);
                draw_all_from(scr, true);
            }
            status = 0;
            reply[1] = window_vterm(scr, scr->ribbon.active_idx);
            reply[10] = scr->ribbon.wins[scr->ribbon.active_idx].type;
            reply[11] = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
        } else {
            status = 1;
        }
    } else if (op == 'f') {
        /* 'f' [on]: the focused window full screen or back (Cmd+Shift+F);
         * without `on`, the other way from now. Replies as '<' does. */
        bool on = n >= 2 ? req[1] != 0 : fs_win(scr) == RIBBON_NONE;
        if (scr->ribbon.active_idx >= scr->ribbon.count) {
            status = 1;
        } else {
            set_fullscreen(scr, on);
            status = 0;
            reply[1] = window_vterm(scr, scr->ribbon.active_idx);
        }
    } else if (op == 'H') {
        /* 'H' mode now_ms[4] [text]: over a full-screen window, 0 nothing,
         * 1 the hint `text` for SCREEN_FS_HINT_MS, 2 the menu bar and its
         * title bar (revealed) for SCREEN_FS_REVEAL_MS; 3 the console's
         * look: the overlay gone when its time is up, and [2] 1 when full
         * screen began or ended since the last look ([3] 1: it is now).
         * 1 and 2 are refused when no window is full screen. */
        uint8_t mode = n >= 2 ? req[1] : 0;
        uint32_t now = n >= 6 ? (uint32_t)req[2] | ((uint32_t)req[3] << 8) | ((uint32_t)req[4] << 16) | ((uint32_t)req[5] << 24) : 0u;
        bool fs = fs_win(scr) != RIBBON_NONE;
        uint8_t next = scr->fs_overlay;
        status = 0;
        if (mode == 3) {
            uint8_t on = fs ? SCREEN_FS_ON : 0u;
            reply[2] = on != scr->fs_told;
            reply[3] = fs;
            scr->fs_told = on;
            if (!fs || (int32_t)(now - scr->fs_until_ms) >= 0) next = 0;
        } else if (!fs) {
            next = 0;
            status = mode ? 1 : 0;
        } else {
            if (mode == 1) {
                uint32_t k = 0;
                while (6u + k < n && k + 1u < sizeof scr->fs_hint && req[6u + k]) { scr->fs_hint[k] = (char)req[6u + k]; k++; }
                scr->fs_hint[k] = '\0';
            }
            next = mode == 1 ? SCREEN_FS_HINT : mode == 2 ? SCREEN_FS_REVEAL : 0u;
            scr->fs_until_ms = now + (mode == 1 ? SCREEN_FS_HINT_MS : SCREEN_FS_REVEAL_MS);
        }
        if (next != scr->fs_overlay) {
            scr->fs_overlay = next;
            if (fs) draw_all_from(scr, true);
        }
        if (mode == 3) {                                 /* its answer, not the common tail's */
            reply[0] = status;
            return;
        }
    } else if (op == 'Y') {
        /* 'Y' idx: window idx's place down the screen -- [1..2] frame y0,
         * [3..4] y1, [5] text rows, [6] its place in its column, [7] the
         * column's windows (1: alone), [8] the most a column may hold. */
        uint8_t i = n >= 2 ? req[1] : 0;
        if (i >= scr->ribbon.count) {
            status = 1;
        } else {
            int x0, y0, x1, y1;
            screen_win_frame(scr, i, &x0, &y0, &x1, &y1);
            uint8_t c0 = ribbon_col_first(&scr->ribbon, i), c1 = ribbon_col_end(&scr->ribbon, i);
            reply[0] = 0;
            reply[1] = (uint8_t)(y0 & 0xff);
            reply[2] = (uint8_t)((y0 >> 8) & 0xff);
            reply[3] = (uint8_t)(y1 & 0xff);
            reply[4] = (uint8_t)((y1 >> 8) & 0xff);
            reply[5] = (uint8_t)(axis_y(scr) ? scr->ribbon.wins[i].size : frame_rows(y0, y1));
            reply[6] = (uint8_t)(i - c0);
            reply[7] = (uint8_t)(c1 - c0);
            reply[8] = ribbon_stack_max(&scr->ribbon);
            return;
        }
    } else if (op == 'S' || op == 0) {
        /* The size, which every reply carries (below). */
    } else if (!has_canvas(scr)) {
        status = 1;
    } else {
        int cid = canvas_for(scr, vid, caller_pid);

        if (cid < 0 || !scr->canvases[cid].in_use) {
            status = 1;
        } else {
            canvas1_t *cc_back = scr->store ? &scr->canvases[cid].backing : 0;
            canvas1_t cc_screen;
            canvas1_t *cc_scr = 0;
            int cw_w = 0, cw_h = 0;

            int c_win = ribbon_find_canvas_slot(&scr->ribbon, (uint8_t)cid);
            if (c_win >= 0) {
                const ribbon_win_t *w = &scr->ribbon.wins[c_win];
                (void)w;
                if ((uint8_t)c_win == fs_win(scr)) {
                    cw_w = (int)scr->cv.w;
                    cw_h = (int)scr->cv.h;
                } else {
                    int ccx, ccy;
                    screen_win_content(scr, (unsigned)c_win, &ccx, &ccy, &cw_w, &cw_h);
                    if (screen_win_shown(scr, (unsigned)c_win) && cw_w > 0 && cw_h > 0) {
                        canvas1_window(&cc_screen, &scr->cv, ccx, ccy,
                                       (unsigned)cw_w, (unsigned)cw_h);
                        cc_scr = &cc_screen;
                    }
                }
            }
            if (cw_w <= 0) cw_w = (int)scr->cc.w;
            if (cw_h <= 0) cw_h = (int)scr->cc.h;

            int a = arg16(req, n, 0), b = arg16(req, n, 1), c = arg16(req, n, 2);
            int d = arg16(req, n, 3), e = arg16(req, n, 4);

#if CANVAS_SUPPORT_RGB565
            screen_canvas_slot_t *slot = &scr->canvases[cid];
            bool is_rgb565 = (slot->format == CANVAS_FMT_RGB565 && slot->buf565 != NULL);
            if (is_rgb565) {
#if defined(CONFIG_BOARD_ESP32P4)
                cc_scr = 0;
                cc_back = 0;
#endif
                uint16_t *c565 = slot->buf565;
                uint32_t c565_stride = slot->stride565;
                if (op == 'F') {
                    uint16_t col = uarg16(req, n, 0);
                    canvas565_fill(c565, c565_stride, 0, 0, cw_w - 1, cw_h - 1, col);
                    if (cc_back) canvas1_fill(cc_back, 0, 0, cw_w - 1, cw_h - 1, mono_fallback(col));
                    if (cc_scr) canvas1_fill(cc_scr, 0, 0, cw_w - 1, cw_h - 1, mono_fallback(col));
                } else if (op == 'p') {
                    uint16_t col = uarg16(req, n, 2);
                    canvas565_pixel(c565, c565_stride, cw_w, cw_h, a, b, col);
                    if (cc_back) canvas1_fill(cc_back, a, b, a, b, mono_fallback(col));
                    if (cc_scr) canvas1_fill(cc_scr, a, b, a, b, mono_fallback(col));
                } else if (op == 'l') {
                    uint16_t col = uarg16(req, n, 4);
                    canvas565_line(c565, c565_stride, cw_w, cw_h, a, b, c, d, col);
                    if (cc_back) canvas1_line(cc_back, a, b, c, d, mono_fallback(col));
                    if (cc_scr) canvas1_line(cc_scr, a, b, c, d, mono_fallback(col));
                } else if (op == 'r') {
                    if (c > 0 && d > 0) {
                        uint16_t col = uarg16(req, n, 4);
                        canvas565_fill(c565, c565_stride, a, b, a + c - 1, b + d - 1, col);
                        if (cc_back) canvas1_fill(cc_back, a, b, a + c - 1, b + d - 1, mono_fallback(col));
                        if (cc_scr) canvas1_fill(cc_scr, a, b, a + c - 1, b + d - 1, mono_fallback(col));
                    }
                } else if (op == 'o') {
                    if (c > 0 && d > 0) {
                        uint16_t col = uarg16(req, n, 4);
                        canvas565_rect(c565, c565_stride, cw_w, cw_h, a, b, c, d, col);
                        unsigned k = mono_fallback(col);
                        if (cc_back) {
                            canvas1_hline(cc_back, a, a + c - 1, b, k);
                            canvas1_hline(cc_back, a, a + c - 1, b + d - 1, k);
                            canvas1_vline(cc_back, a, b, b + d - 1, k);
                            canvas1_vline(cc_back, a + c - 1, b, b + d - 1, k);
                        }
                        if (cc_scr) {
                            canvas1_hline(cc_scr, a, a + c - 1, b, k);
                            canvas1_hline(cc_scr, a, a + c - 1, b + d - 1, k);
                            canvas1_vline(cc_scr, a, b, b + d - 1, k);
                            canvas1_vline(cc_scr, a + c - 1, b, b + d - 1, k);
                        }
                    }
                } else if (op == 'c') {
                    uint16_t col = uarg16(req, n, 3);
                    canvas565_circle(c565, c565_stride, cw_w, cw_h, a, b, c, col);
                    if (cc_back) canvas1_circle(cc_back, a, b, c, mono_fallback(col));
                    if (cc_scr) canvas1_circle(cc_scr, a, b, c, mono_fallback(col));
                } else if (op == 'i') {
                    if (c > 0 && d > 0) {
                        canvas565_invert(c565, c565_stride, cw_w, cw_h, a, b, a + c - 1, b + d - 1);
                        if (cc_back) canvas1_invert(cc_back, a, b, a + c - 1, b + d - 1);
                        if (cc_scr) canvas1_invert(cc_scr, a, b, a + c - 1, b + d - 1);
                    }
                } else if (op == 't') {
                    if (n >= 6) {
                        const char *s = (const char *)req + 6;
                        uint32_t len = n - 6u;
                        unsigned tlen = canvas1_text_len(s, len);
                        canvas565_text(c565, c565_stride, cw_w, cw_h, a, b, s, len, 0x0000, 0xFFFF, true, req[5] != 0);
                        if (cc_back) canvas1_text(cc_back, a, b, s, len, tlen, 0, FONT8X16_H, req[5] != 0);
                        if (cc_scr) canvas1_text(cc_scr, a, b, s, len, tlen, 0, FONT8X16_H, req[5] != 0);
                    }
                } else if (op == 'x') {
                    if (n >= 10) {
                        uint16_t fg = uarg16(req, n, 2);
                        uint16_t bg = uarg16(req, n, 3);
                        uint8_t flags = req[9];
                        bool transparent = (flags & 1u) != 0;
                        bool bold = (flags & 2u) != 0;
                        const char *s = (const char *)req + 10;
                        uint32_t len = n - 10u;
                        unsigned tlen = canvas1_text_len(s, len);
                        canvas565_text(c565, c565_stride, cw_w, cw_h, a, b, s, len, fg, bg, transparent, bold);
                        if (cc_back) canvas1_text(cc_back, a, b, s, len, tlen, 0, FONT8X16_H, bold);
                        if (cc_scr) canvas1_text(cc_scr, a, b, s, len, tlen, 0, FONT8X16_H, bold);
                    } else {
                        status = 1;
                    }
                } else if (op == 'B') {
                    if (c > 0 && d > 0 && n >= 9u + (uint32_t)c * (uint32_t)d * sizeof(uint16_t)) {
                        const uint16_t *src_pix = (const uint16_t *)(req + 9);
                        for (int row = 0; row < d; row++) {
                            int py = b + row;
                            if (py >= 0 && py < cw_h) {
                                int x0 = a < 0 ? 0 : a;
                                int x1 = (a + c - 1) >= cw_w ? cw_w - 1 : a + c - 1;
                                if (x0 <= x1) {
                                    const uint16_t *src_line = src_pix + (size_t)row * (size_t)c + (size_t)(x0 - a);
                                    uint16_t *dst_line = c565 + (size_t)py * c565_stride + (size_t)x0;
                                    int copy_w = x1 - x0 + 1;
                                    for (int k = 0; k < copy_w; k++) {
                                        dst_line[k] = src_line[k];
                                    }
                                }
                            }
                        }
                    } else {
                        status = 1;
                    }
                } else if (op == 'b') {
                    unsigned cnt = (unsigned)(c < 0 ? 0 : c);
                    if (n >= 9u + (cnt + 7u) / 8u) {
                        unsigned sc = (unsigned)(d < 1 ? 1 : d);
                        if (cc_back) canvas1_row(cc_back, a, b, req + 9, cnt, sc);
                        if (cc_scr) canvas1_row(cc_scr, a, b, req + 9, cnt, sc);
                    } else {
                        status = 1;
                    }
                } else if (op == 'g') {
                    if (a >= 0 && a < cw_w && b >= 0 && b < cw_h) {
                        pixel = (c565[(size_t)b * c565_stride + (size_t)a] != 0xFFFF) ? 1 : 0;
                    }
                } else {
                    status = 1;
                }
            } else
#endif
            {
                if (op == 'F') {
                    if (cc_back) canvas1_fill(cc_back, 0, 0, cw_w - 1, cw_h - 1, colour(a));
                    if (cc_scr) canvas1_fill(cc_scr, 0, 0, cw_w - 1, cw_h - 1, colour(a));
                } else if (op == 'p') {
                    if (cc_back) canvas1_fill(cc_back, a, b, a, b, colour(c));
                    if (cc_scr) canvas1_fill(cc_scr, a, b, a, b, colour(c));
                } else if (op == 'l') {
                    if (cc_back) canvas1_line(cc_back, a, b, c, d, colour(e));
                    if (cc_scr) canvas1_line(cc_scr, a, b, c, d, colour(e));
                } else if (op == 'r') {
                    if (c > 0 && d > 0) {
                        if (cc_back) canvas1_fill(cc_back, a, b, a + c - 1, b + d - 1, colour(e));
                        if (cc_scr) canvas1_fill(cc_scr, a, b, a + c - 1, b + d - 1, colour(e));
                    }
                } else if (op == 'o') {
                    if (c > 0 && d > 0) {
                        unsigned k = colour(e);
                        if (cc_back) {
                            canvas1_hline(cc_back, a, a + c - 1, b, k);
                            canvas1_hline(cc_back, a, a + c - 1, b + d - 1, k);
                            canvas1_vline(cc_back, a, b, b + d - 1, k);
                            canvas1_vline(cc_back, a + c - 1, b, b + d - 1, k);
                        }
                        if (cc_scr) {
                            canvas1_hline(cc_scr, a, a + c - 1, b, k);
                            canvas1_hline(cc_scr, a, a + c - 1, b + d - 1, k);
                            canvas1_vline(cc_scr, a, b, b + d - 1, k);
                            canvas1_vline(cc_scr, a + c - 1, b, b + d - 1, k);
                        }
                    }
                } else if (op == 'c') {
                    if (cc_back) canvas1_circle(cc_back, a, b, c, colour(d));
                    if (cc_scr) canvas1_circle(cc_scr, a, b, c, colour(d));
                } else if (op == 'i') {
                    if (c > 0 && d > 0) {
                        if (cc_back) canvas1_invert(cc_back, a, b, a + c - 1, b + d - 1);
                        if (cc_scr) canvas1_invert(cc_scr, a, b, a + c - 1, b + d - 1);
                    }
                } else if (op == 't') {
                    if (n >= 6) {
                        const char *s = (const char *)req + 6;
                        uint32_t len = n - 6u;
                        unsigned tlen = canvas1_text_len(s, len);
                        if (cc_back) canvas1_text(cc_back, a, b, s, len, tlen, 0, FONT8X16_H, req[5] != 0);
                        if (cc_scr) canvas1_text(cc_scr, a, b, s, len, tlen, 0, FONT8X16_H, req[5] != 0);
                    }
                } else if (op == 'b') {
                    unsigned cnt = (unsigned)(c < 0 ? 0 : c);
                    if (n >= 9u + (cnt + 7u) / 8u) {
                        unsigned sc = (unsigned)(d < 1 ? 1 : d);
                        if (cc_back) canvas1_row(cc_back, a, b, req + 9, cnt, sc);
                        if (cc_scr) canvas1_row(cc_scr, a, b, req + 9, cnt, sc);
                    } else {
                        status = 1;
                    }
                } else if (op == 'g') {
                    if (cc_back) pixel = (uint8_t)canvas1_get(cc_back, a, b);
                    else if (cc_scr) pixel = (uint8_t)canvas1_get(cc_scr, a, b);
                } else {
                    status = 1;
                }
            }

            if (op != 'g' && status == 0 && !scr->redrawing) scr->draw_gen++;
            if (op != 'g' && status == 0 && cc_back) scr->canvases[cid].drawn_w = (uint16_t)cw_w;
        }
    }
    reply[0] = status;
    if (op != 'g' && scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count) {
        reply[1] = window_vterm(scr, scr->ribbon.active_idx);
    } else {
        reply[1] = pixel;
    }
    /* The canvas's size, after whatever this request did to it. Every
     * reply, as screen.h promises: only 'S' and the drawing requests used
     * to fill it, so a layout change answered with the size the previous
     * reply had left in the caller's buffer, and a request with no canvas
     * with whatever was there. */
    int sw = 0, sh = 0;
    if (scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count) {
        const ribbon_win_t *aw = &scr->ribbon.wins[scr->ribbon.active_idx];
        if (ribbon_is_view(aw->type)) {
            int ccx, ccy;
            screen_win_content(scr, scr->ribbon.active_idx, &ccx, &ccy, &sw, &sh);
        } else {
            canvas_size(scr, canvas_for(scr, vid, caller_pid), &sw, &sh);
        }
    } else {
        canvas_size(scr, canvas_for(scr, vid, caller_pid), &sw, &sh);
    }
    reply[2] = (uint8_t)sw; reply[3] = (uint8_t)(sw >> 8);
    reply[4] = (uint8_t)sh; reply[5] = (uint8_t)(sh >> 8);
    reply[6] = (uint8_t)scr->damage; reply[7] = (uint8_t)(scr->damage >> 8);
    /* A close's answer keeps its marker in [8] (0xCC closed, 0xCE its program
     * asked) and which window in [10..11]. */
    bool closing = (op == 'C' || op == 'q' || op == 'u') && (reply[8] == 0xCC || reply[8] == 0xCE);
    if (!closing) reply[8] = scr->layout;
    /* Over what this request drew -- not after those that draw nothing
     * under the overlays, or draw them themselves (the menu's own). */
    if ((scr->fs_overlay || scr->menu_type != RIBBON_WIN_EMPTY) &&
        op != 'n' && op != 'G' && op != 'S' && op != 0 && op != 'H' && op != 'R' && op != 'Y' && op != 'z')
        overlays_redraw(scr);
    reply[9] = scr->swapped;
    if (op != 'C' && !closing) {
        if (scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count) {
            reply[10] = scr->ribbon.wins[scr->ribbon.active_idx].type;
            reply[11] = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
        } else {
            reply[10] = 0;
            reply[11] = 0;
        }
    }
}

void screen_report_windows(const screen_t *scr) {
    console_win_state_t w[RIBBON_MAX_WINDOWS];
    unsigned n = 0;
    for (uint8_t i = 0; i < scr->ribbon.count && n < RIBBON_MAX_WINDOWS; i++) {
        const ribbon_win_t *rw = &scr->ribbon.wins[i];
        bool focused = i == scr->ribbon.active_idx;
        bool shown = scr->layout == SCREEN_LAYOUT_FULLSCREEN ? focused : screen_win_shown(scr, i);
        w[n].type = rw->type;
        w[n].id = rw->vterm_id;
        w[n].flags = (uint8_t)((focused ? CONSOLE_WIN_FOCUSED : 0u) | (shown ? CONSOLE_WIN_VISIBLE : 0u));
        n++;
    }
    console_windows_now(w, n);
}

LCDTERM_UTEXT void screen_canvas(screen_t *scr, const uint8_t *req, uint32_t n, uint8_t *reply) {
    uint8_t vid = 0;
    if (scr->ribbon.count > 0 && scr->ribbon.active_idx < scr->ribbon.count &&
        scr->ribbon.wins[scr->ribbon.active_idx].type == RIBBON_WIN_TERM) {
        vid = scr->ribbon.wins[scr->ribbon.active_idx].vterm_id;
    }
    screen_canvas_vterm(scr, vid, req, n, reply, -1);
}
