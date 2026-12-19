/* host/ui/main_writer.c — Host SDL3 entry point for LugalOS Writer */
#include "host_platform.h"
#include "drivers/view.h"
#include "drivers/writer_view.h"
#include "kernel/event.h"
#include "kernel/keyseq.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const view_ops_t g_writer_view;

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [--profile rp2350|lcd7b|tab5|vf2] [--root DIR]\n"
        "          [--mode live|raw|preview] [--screenshot OUT.ppm]\n"
        "          [--test-frames N] [--smoke-edit] [--smoke-vault] [--smoke-dialog] FILE|DIR\n",
        prog);
}

static void send_text_keys(const char *s) {
    for (const char *p = s; *p; p++) {
        win_event_t ev = {
            .type = WIN_EV_KEY_DOWN,
            .key = (uint8_t)*p,
        };
        g_writer_view.event(0, &ev);
    }
}

static void run_smoke_edit(void) {
    const host_profile_info_t *prof = host_profile();
    g_writer_view.resize(0, prof->width, prof->height);

    /* Type a heading, newline, math block, and table */
    send_text_keys("# Live Preview\n\n$$E = mc^2$$\n\n| A | B |\n|---|---|\n| 1 | 2 |\n");

    /* Move cursor up, down, and page-up/down across blocks to trigger raw <-> rendered transitions */
    win_event_t up = { .type = WIN_EV_KEY_DOWN, .key = KEY_UP };
    win_event_t down = { .type = WIN_EV_KEY_DOWN, .key = KEY_DOWN };
    win_event_t pgup = { .type = WIN_EV_KEY_DOWN, .key = KEY_PGUP };
    win_event_t pgdn = { .type = WIN_EV_KEY_DOWN, .key = KEY_PGDN };
    for (int i = 0; i < 6; i++) g_writer_view.event(0, &up);
    for (int i = 0; i < 6; i++) g_writer_view.event(0, &down);
    g_writer_view.event(0, &pgup);
    g_writer_view.event(0, &pgdn);

    /* Undo + Redo */
    win_event_t undo = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_CTRL, .key = 'z' };
    win_event_t redo = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_CTRL, .key = 'y' };
    g_writer_view.event(0, &undo);
    g_writer_view.event(0, &redo);

    /* Collapse active block with Esc */
    win_event_t esc = { .type = WIN_EV_KEY_DOWN, .key = 0x1Bu };
    g_writer_view.event(0, &esc);
}

static void run_smoke_vault(void) {
    const host_profile_info_t *prof = host_profile();
    g_writer_view.resize(0, prof->width, prof->height);

    /* Open Quick Switcher (Ctrl+P), filter "note2", and hit Enter */
    win_event_t qp = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_CTRL, .key = 'p' };
    g_writer_view.event(0, &qp);
    send_text_keys("note2");
    win_event_t enter = { .type = WIN_EV_KEY_DOWN, .key = '\r' };
    g_writer_view.event(0, &enter);

    /* Edit note2 and save (Ctrl+S) */
    send_text_keys("Edited in vault.\n");
    win_event_t save = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_CTRL, .key = 's' };
    g_writer_view.event(0, &save);

    /* Navigate back (Alt+Left) and test hover+press+tap on sidebar row */
    win_event_t back = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_ALT, .key = KEY_LEFT };
    g_writer_view.event(0, &back);
    win_event_t mv = { .type = WIN_EV_POINTER_MOVE, .x = 60, .y = 115 };
    g_writer_view.event(0, &mv);
    win_event_t dn = { .type = WIN_EV_POINTER_DOWN, .button = 1, .flags = WIN_EVF_PRESS, .x = 60, .y = 115 };
    g_writer_view.event(0, &dn);
    win_event_t up = { .type = WIN_EV_POINTER_UP, .button = 1, .flags = WIN_EVF_TAP, .x = 60, .y = 115 };
    g_writer_view.event(0, &up);

    /* Keyboard-only sidebar focus & navigation + Alt+ accelerators */
    win_event_t ctab = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_CTRL, .key = '\t' };
    g_writer_view.event(0, &ctab);
    win_event_t down = { .type = WIN_EV_KEY_DOWN, .key = KEY_DOWN };
    g_writer_view.event(0, &down);
    g_writer_view.event(0, &enter);
    win_event_t altm = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_ALT, .key = 'm' };
    g_writer_view.event(0, &altm);
    win_event_t altl = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_ALT, .key = 'l' };
    g_writer_view.event(0, &altl);
    win_event_t tb = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_CTRL, .key = 'b' };
    g_writer_view.event(0, &tb);
    g_writer_view.event(0, &tb);

    /* Save As dialog (Alt+A): type filename, submit, then open File Dialog (Alt+O) and Esc */
    win_event_t alta = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_ALT, .key = 'a' };
    g_writer_view.event(0, &alta);
    send_text_keys("_copy.md\r");
    win_event_t alto = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_ALT, .key = 'o' };
    g_writer_view.event(0, &alto);
    g_writer_view.event(0, &down);
    win_event_t esc = { .type = WIN_EV_KEY_DOWN, .key = 0x1Bu };
    g_writer_view.event(0, &esc);
}

static void run_smoke_dialog(void) {
    const host_profile_info_t *prof = host_profile();
    g_writer_view.resize(0, prof->width, prof->height);

    /* Leave the Macintosh-style Open File Dialog visible so host_ui_run renders it */
    win_event_t alto = { .type = WIN_EV_KEY_DOWN, .mods = KMOD_ALT, .key = 'o' };
    win_event_t down = { .type = WIN_EV_KEY_DOWN, .key = KEY_DOWN };
    win_event_t up = { .type = WIN_EV_KEY_DOWN, .key = KEY_UP };
    g_writer_view.event(0, &alto);
    g_writer_view.event(0, &down);
    g_writer_view.event(0, &up);
}

int main(int argc, char **argv) {
    const char *profile = "tab5";
    const char *sd_root = NULL;
    const char *screenshot = NULL;
    const char *file = NULL;
    writer_mode_t mode = WRITER_MODE_LIVE;
    int test_frames = 0;
    bool smoke_edit = false;
    bool smoke_vault = false;
    bool smoke_dialog = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            profile = argv[++i];
        } else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            sd_root = argv[++i];
        } else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "live") == 0) mode = WRITER_MODE_LIVE;
            else if (strcmp(m, "raw") == 0) mode = WRITER_MODE_RAW;
            else if (strcmp(m, "preview") == 0) mode = WRITER_MODE_PREVIEW;
            else {
                fprintf(stderr, "Unknown mode '%s'\n", m);
                return 1;
            }
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--test-frames") == 0 && i + 1 < argc) {
            test_frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--smoke-edit") == 0) {
            smoke_edit = true;
        } else if (strcmp(argv[i], "--smoke-vault") == 0) {
            smoke_vault = true;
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

    writer_init();
    if (!writer_open(file)) {
        fprintf(stderr, "Failed to open '%s'\n", file);
        host_platform_shutdown();
        return 1;
    }
    writer_set_mode(0, mode);

    if (smoke_edit) {
        run_smoke_edit();
    }
    if (smoke_vault) {
        run_smoke_vault();
    }
    if (smoke_dialog) {
        run_smoke_dialog();
    }

    char title[256];
    snprintf(title, sizeof(title), "LugalOS Writer (%s) - %s", profile, file);
    int rc = host_ui_run(&g_writer_view, title, screenshot, test_frames);
    host_platform_shutdown();
    return rc;
}
