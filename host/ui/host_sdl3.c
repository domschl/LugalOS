/* host/ui/host_sdl3.c — Shared SDL3 window, input, and surface renderer for LugalOS views */
#include "host_platform.h"
#include "drivers/canvas1.h"
#include "drivers/view.h"
#include "kernel/event.h"
#include "kernel/keyseq.h"

#define SDL_ENABLE_OLD_NAMES 0
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t sdl_mods_to_lugal(SDL_Keymod sm) {
    uint8_t m = 0;
    if (sm & SDL_KMOD_SHIFT) m |= KMOD_SHIFT;
    if (sm & SDL_KMOD_CTRL)  m |= KMOD_CTRL;
    if (sm & SDL_KMOD_ALT)   m |= KMOD_ALT;
    if (sm & SDL_KMOD_GUI)   m |= KMOD_SUPER;
    return m;
}

static uint32_t sdl_key_to_lugal(SDL_Keycode sym, SDL_Keymod sm) {
    switch (sym) {
    case SDLK_UP:        return KEY_UP;
    case SDLK_DOWN:      return KEY_DOWN;
    case SDLK_LEFT:      return KEY_LEFT;
    case SDLK_RIGHT:     return KEY_RIGHT;
    case SDLK_PAGEUP:    return KEY_PGUP;
    case SDLK_PAGEDOWN:  return KEY_PGDN;
    case SDLK_HOME:      return KEY_HOME;
    case SDLK_END:       return KEY_END;
    case SDLK_INSERT:    return KEY_INSERT;
    case SDLK_DELETE:    return KEY_DELETE;
    case SDLK_BACKSPACE: return '\b';
    case SDLK_TAB:       return '\t';
    case SDLK_RETURN:
    case SDLK_KP_ENTER:  return '\r';
    case SDLK_ESCAPE:    return 0x1Bu;
    default:
        /* Printable ASCII is handled by SDL_EVENT_TEXT_INPUT unless Ctrl/Alt/Super is held. */
        if ((sm & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) &&
            sym >= 0x20 && sym <= 0x7E) {
            return (uint32_t)sym;
        }
        return 0;
    }
}

static void render_to_xrgb(const view_ops_t *view, uint32_t *pixels, int w, int h) {
    uint32_t aa_stride = 0;
    int sw = 0, sh = 0;
    uint8_t *aa = view->surface ? view->surface(0, &aa_stride, &sw, &sh) : NULL;
    const canvas1_t *c = host_platform_canvas();

    /* Warm paper palette for grayscale AA; crisp monochrome for 1-bpp */
    const uint32_t bg_r = host_is_bilevel() ? 0xFFu : 0xFAu;
    const uint32_t bg_g = host_is_bilevel() ? 0xFFu : 0xF8u;
    const uint32_t bg_b = host_is_bilevel() ? 0xFFu : 0xF2u;
    const uint32_t fg_r = 0x18u, fg_g = 0x18u, fg_b = 0x18u;

    if (aa && sw > 0 && sh > 0) {
        int cw = (sw < w) ? sw : w;
        int ch = (sh < h) ? sh : h;
        uint32_t bg_px = (bg_r << 16) | (bg_g << 8) | bg_b;
        for (int y = 0; y < h; y++) {
            uint32_t *dst = pixels + (size_t)y * (size_t)w;
            if (y >= ch) {
                for (int x = 0; x < w; x++) dst[x] = bg_px;
                continue;
            }
            const uint8_t *src = aa + (size_t)y * (size_t)aa_stride;
            for (int x = 0; x < cw; x++) {
                uint32_t lum = src[x];
                if (lum == 255u) {
                    dst[x] = bg_px;
                } else if (lum == 0u) {
                    dst[x] = (fg_r << 16) | (fg_g << 8) | fg_b;
                } else {
                    uint32_t cov = 255u - lum;
                    uint32_t r = bg_r - ((bg_r - fg_r) * cov) / 255u;
                    uint32_t g = bg_g - ((bg_g - fg_g) * cov) / 255u;
                    uint32_t b = bg_b - ((bg_b - fg_b) * cov) / 255u;
                    dst[x] = (r << 16) | (g << 8) | b;
                }
            }
            for (int x = cw; x < w; x++) dst[x] = bg_px;
        }
        return;
    }

    uint32_t bg_px = (bg_r << 16) | (bg_g << 8) | bg_b;
    uint32_t fg_px = 0x00101010u;
    if (!c || !c->fb) {
        for (int i = 0; i < w * h; i++) pixels[i] = bg_px;
        return;
    }
    int cw = ((int)c->w < w) ? (int)c->w : w;
    int ch = ((int)c->h < h) ? (int)c->h : h;
    for (int y = 0; y < h; y++) {
        uint32_t *dst = pixels + (size_t)y * (size_t)w;
        if (y >= ch) {
            for (int x = 0; x < w; x++) dst[x] = bg_px;
            continue;
        }
        const uint8_t *row = c->fb + (size_t)y * (size_t)c->stride;
        for (int x = 0; x < cw; x++) {
            bool on = (row[x >> 3] & (0x80u >> (x & 7))) != 0;
            dst[x] = on ? fg_px : bg_px;
        }
        for (int x = cw; x < w; x++) dst[x] = bg_px;
    }
}

static bool write_ppm(const char *path, const uint32_t *pixels, int w, int h) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    fprintf(fp, "P6\n%d %d\n255\n", w, h);
    uint8_t *row = (uint8_t *)malloc((size_t)w * 3u);
    if (!row) { fclose(fp); return false; }
    for (int y = 0; y < h; y++) {
        const uint32_t *src = pixels + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            uint32_t p = src[x];
            row[x * 3 + 0] = (uint8_t)((p >> 16) & 0xFFu);
            row[x * 3 + 1] = (uint8_t)((p >> 8) & 0xFFu);
            row[x * 3 + 2] = (uint8_t)(p & 0xFFu);
        }
        fwrite(row, 1, (size_t)w * 3u, fp);
    }
    free(row);
    fclose(fp);
    return true;
}

int host_ui_run(const view_ops_t *view, const char *window_title,
                const char *screenshot_path, int test_frames) {
    if (!view) return 1;
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    const host_profile_info_t *prof = host_profile();
    int w = prof->width;
    int h = prof->height;

    SDL_Window *win = SDL_CreateWindow(
        window_title ? window_title : "LugalOS Host UI",
        w, h, SDL_WINDOW_RESIZABLE);
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_Renderer *ren = SDL_CreateRenderer(win, NULL);
    if (!ren) {
        fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    {
        int nw = 0, nh = 0;
        if (SDL_GetWindowSizeInPixels(win, &nw, &nh) && nw > 0 && nh > 0 &&
            (nw != w || nh != h)) {
            w = nw;
            h = nh;
            host_platform_resize(w, h);
        }
    }

    SDL_Texture *tex = SDL_CreateTexture(
        ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    uint32_t *pixels = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!tex || !pixels) {
        free(pixels);
        if (tex) SDL_DestroyTexture(tex);
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    SDL_StartTextInput(win);

    if (view->resize) view->resize(0, w, h);

    bool quit = false;
    host_platform_set_quit_flag(&quit);

    bool left_down = false;
    bool dragged = false;
    int press_x = 0, press_y = 0, last_y = 0;
    uint64_t drag_start_ms = 0;
    uint32_t last_seq = 0xFFFFFFFFu;
    int frames = 0;
    bool screenshot_saved = false;

    while (!quit) {
        SDL_Event se;
        while (SDL_PollEvent(&se)) {
            switch (se.type) {
            case SDL_EVENT_QUIT:
                quit = true;
                break;

            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
                int nw = 0, nh = 0;
                SDL_GetWindowSizeInPixels(win, &nw, &nh);
                if (nw > 0 && nh > 0 && (nw != w || nh != h)) {
                    w = nw;
                    h = nh;
                    host_platform_resize(w, h);
                    SDL_DestroyTexture(tex);
                    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888,
                                            SDL_TEXTUREACCESS_STREAMING, w, h);
                    free(pixels);
                    pixels = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
                    if (view->resize) view->resize(0, w, h);
                    last_seq = 0xFFFFFFFFu;
                }
                break;
            }

            case SDL_EVENT_KEY_DOWN: {
                uint32_t k = sdl_key_to_lugal(se.key.key, se.key.mod);
                if (k != 0 && view->event) {
                    win_event_t ev = {
                        .type = WIN_EV_KEY_DOWN,
                        .mods = sdl_mods_to_lugal(se.key.mod),
                        .key  = k,
                    };
                    view->event(0, &ev);
                }
                break;
            }

            case SDL_EVENT_TEXT_INPUT: {
                const char *txt = se.text.text;
                if (txt && txt[0] && view->event) {
                    SDL_Keymod sm = SDL_GetModState();
                    if (!(sm & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                        for (const char *p = txt; *p; p++) {
                            win_event_t ev = {
                                .type = WIN_EV_KEY_DOWN,
                                .mods = sdl_mods_to_lugal(sm),
                                .key  = (uint8_t)*p,
                            };
                            view->event(0, &ev);
                        }
                    }
                }
                break;
            }

            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (se.button.button == SDL_BUTTON_LEFT) {
                    left_down = true;
                    dragged = false;
                    press_x = (int)se.button.x;
                    press_y = (int)se.button.y;
                    last_y = press_y;
                    drag_start_ms = SDL_GetTicks();
                    if (view->event) {
                        win_event_t ev = {
                            .type = WIN_EV_POINTER_DOWN,
                            .button = 1,
                            .flags = WIN_EVF_PRESS | WIN_EVF_MOUSE,
                            .x = (int16_t)press_x,
                            .y = (int16_t)press_y,
                        };
                        view->event(0, &ev);
                    }
                } else if (se.button.button == SDL_BUTTON_RIGHT && view->event) {
                    win_event_t ev = {
                        .type = WIN_EV_POINTER_DOWN,
                        .button = 2,
                        .flags = WIN_EVF_PRESS | WIN_EVF_MOUSE,
                        .x = (int16_t)se.button.x,
                        .y = (int16_t)se.button.y,
                    };
                    view->event(0, &ev);
                }
                break;

            case SDL_EVENT_MOUSE_MOTION: {
                int mx = (int)se.motion.x;
                int my = (int)se.motion.y;
                if (left_down) {
                    int dy = my - last_y;
                    int dist = abs(mx - press_x) + abs(my - press_y);
                    if (dist > 6) dragged = true;
                    if (dragged && dy != 0 && view->event) {
                        win_event_t ev = {
                            .type = WIN_EV_DRAG,
                            .button = 1,
                            .x = (int16_t)mx,
                            .y = (int16_t)my,
                            .dy = (int16_t)dy,
                        };
                        view->event(0, &ev);
                        last_y = my;
                    }
                } else if (view->event) {
                    win_event_t ev = {
                        .type = WIN_EV_POINTER_MOVE,
                        .button = 0,
                        .flags = WIN_EVF_MOUSE,
                        .x = (int16_t)mx,
                        .y = (int16_t)my,
                    };
                    view->event(0, &ev);
                }
                break;
            }

            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (se.button.button == SDL_BUTTON_LEFT && left_down) {
                    int mx = (int)se.button.x;
                    int my = (int)se.button.y;
                    left_down = false;
                    if (view->event) {
                        if (dragged) {
                            uint32_t ms = (uint32_t)(SDL_GetTicks() - drag_start_ms);
                            if (ms == 0) ms = 1;
                            win_event_t ev = {
                                .type = WIN_EV_DRAG_END,
                                .button = 1,
                                .x = (int16_t)mx,
                                .y = (int16_t)my,
                                .dy = (int16_t)(my - press_y),
                                .key = ms,
                            };
                            view->event(0, &ev);
                        } else {
                            win_event_t ev = {
                                .type = WIN_EV_POINTER_UP,
                                .button = 1,
                                .flags = WIN_EVF_TAP | WIN_EVF_PRESS | WIN_EVF_MOUSE,
                                .x = (int16_t)mx,
                                .y = (int16_t)my,
                            };
                            view->event(0, &ev);
                        }
                    }
                }
                break;

            case SDL_EVENT_MOUSE_WHEEL:
                if (view->event && se.wheel.y != 0) {
                    win_event_t ev = {
                        .type = WIN_EV_SCROLL,
                        .flags = WIN_EVF_WHEEL | WIN_EVF_MOUSE,
                        .x = (int16_t)se.wheel.mouse_x,
                        .y = (int16_t)se.wheel.mouse_y,
                        .dy = (int16_t)(se.wheel.y > 0 ? 1 : -1),
                    };
                    view->event(0, &ev);
                }
                break;

            default:
                break;
            }
        }

        if (view->active && !view->active(0)) {
            quit = true;
            break;
        }

        uint32_t seq = view->seq ? view->seq(0) : 0;
        if (seq != last_seq || frames == 0) {
            render_to_xrgb(view, pixels, w, h);
            SDL_UpdateTexture(tex, NULL, pixels, w * (int)sizeof(uint32_t));
            last_seq = seq;

            if (screenshot_path && !screenshot_saved) {
                write_ppm(screenshot_path, pixels, w, h);
                screenshot_saved = true;
            }
        }

        SDL_RenderClear(ren);
        SDL_RenderTexture(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);

        frames++;
        if (test_frames > 0 && frames >= test_frames) {
            quit = true;
        } else {
            SDL_Delay(16);
        }
    }

    if (view->close) view->close(0);
    SDL_StopTextInput(win);
    free(pixels);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
