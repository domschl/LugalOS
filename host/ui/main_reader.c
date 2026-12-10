/* host/ui/main_reader.c — Host SDL3 entry point for LugalOS Reader */
#include "host_platform.h"
#include "drivers/reader_view.h"
#include "drivers/view.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const view_ops_t g_reader_view;

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [--profile rp2350|lcd7b|tab5|vf2] [--root DIR]\n"
        "          [--screenshot OUT.ppm] [--test-frames N] FILE\n",
        prog);
}

int main(int argc, char **argv) {
    const char *profile = "tab5";
    const char *sd_root = NULL;
    const char *screenshot = NULL;
    const char *file = NULL;
    int test_frames = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            profile = argv[++i];
        } else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            sd_root = argv[++i];
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--test-frames") == 0 && i + 1 < argc) {
            test_frames = atoi(argv[++i]);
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

    char title[256];
    snprintf(title, sizeof(title), "LugalOS Reader (%s) - %s", profile, file);
    int rc = host_ui_run(&g_reader_view, title, screenshot, test_frames);
    host_platform_shutdown();
    return rc;
}
