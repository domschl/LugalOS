/* host/ui/main_reader.c — Host SDL3 entry point for LugalOS Reader */
#include "host_platform.h"
#include "drivers/reader_view.h"
#include "drivers/view.h"
#include "kernel/keyseq.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const view_ops_t g_reader_view;

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [--profile rp2350|lcd7b|tab5|vf2] [--root DIR]\n"
        "          [--screenshot OUT.ppm] [--test-frames N] [--smoke-sidebar] FILE\n",
        prog);
}

static void run_smoke_sidebar(void) {
    const host_profile_info_t *prof = host_profile();
    g_reader_view.resize(0, prof->width, prof->height);

    /* Hover, press, and tap on sidebar row 0: verifies hit-boxes survive hover/press redraws */
    win_event_t mv = { .type = WIN_EV_POINTER_MOVE, .x = 60, .y = 75 };
    g_reader_view.event(0, &mv);
    win_event_t dn = { .type = WIN_EV_POINTER_DOWN, .button = 1, .flags = WIN_EVF_PRESS, .x = 60, .y = 75 };
    g_reader_view.event(0, &dn);
    win_event_t up = { .type = WIN_EV_POINTER_UP, .button = 1, .flags = WIN_EVF_TAP, .x = 60, .y = 75 };
    g_reader_view.event(0, &up);

    /* Keyboard-only file-pane navigation + Alt+ accelerators */
    win_event_t ctab = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_CTRL, .key = '\t' };
    g_reader_view.event(0, &ctab);
    win_event_t down = { .type = WIN_EV_KEY_DOWN, .key = KEY_DOWN };
    g_reader_view.event(0, &down);
    win_event_t right = { .type = WIN_EV_KEY_DOWN, .key = KEY_RIGHT };
    g_reader_view.event(0, &right);
    win_event_t enter = { .type = WIN_EV_KEY_DOWN, .key = '\r' };
    g_reader_view.event(0, &enter);
    win_event_t altt = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_ALT, .key = 't' };
    g_reader_view.event(0, &altt);
    win_event_t altf = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_ALT, .key = 'f' };
    g_reader_view.event(0, &altf);

    /* Open File Dialog via Alt+O, navigate one row, and cancel with Esc */
    win_event_t alto = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_ALT, .key = 'o' };
    g_reader_view.event(0, &alto);
    g_reader_view.event(0, &down);
    win_event_t esc = { .type = WIN_EV_KEY_DOWN, .key = 0x1Bu };
    g_reader_view.event(0, &esc);
}

int main(int argc, char **argv) {
    const char *profile = "tab5";
    const char *sd_root = NULL;
    const char *screenshot = NULL;
    const char *file = NULL;
    int test_frames = 0;
    bool smoke_sidebar = false;
    bool smoke_dialog = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            profile = argv[++i];
        } else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            sd_root = argv[++i];
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--test-frames") == 0 && i + 1 < argc) {
            test_frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--smoke-sidebar") == 0) {
            smoke_sidebar = true;
        } else if (strcmp(argv[i], "--smoke-dialog") == 0) {
            smoke_dialog = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            usage(argv[0]);
            return 1;
        } else {
            file = argv[i];
        }
    }

    if (!file) {
        usage(argv[0]);
        return 1;
    }

    if (!host_platform_init(profile, sd_root, 0, 0)) {
        return 1;
    }

    reader_init();
    if (!reader_open(file)) {
        fprintf(stderr, "Failed to open '%s'\n", file);
        host_platform_shutdown();
        return 1;
    }

    if (smoke_sidebar) {
        run_smoke_sidebar();
    }
    if (smoke_dialog) {
        const host_profile_info_t *prof = host_profile();
        g_reader_view.resize(0, prof->width, prof->height);
        win_event_t alto = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_ALT, .key = 'o' };
        g_reader_view.event(0, &alto);
    }

    char title[256];
    snprintf(title, sizeof(title), "LugalOS Reader (%s) - %s", profile, file);
    int rc = host_ui_run(&g_reader_view, title, screenshot, test_frames);
    host_platform_shutdown();
    return rc;
}
