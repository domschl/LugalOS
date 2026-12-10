/* host/ui/host_platform.h — Host SDL3 UI platform layer */
#ifndef HOST_PLATFORM_H
#define HOST_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>
#include "drivers/canvas1.h"
#include "drivers/view.h"

typedef enum {
    HOST_PROF_RP2350 = 0,
    HOST_PROF_LCD7B,
    HOST_PROF_TAB5,
    HOST_PROF_VF2,
} host_profile_id_t;

typedef struct {
    host_profile_id_t id;
    const char *name;
    int         width;
    int         height;
    bool        is_hidpi;
    bool        is_bilevel;
    int         chrome_scale;
    int         dpi;
    bool        has_touch;
} host_profile_info_t;

bool host_platform_init(const char *profile_name, const char *sd_root_override,
                        int w_override, int h_override);
void host_platform_shutdown(void);

const host_profile_info_t *host_profile(void);
bool host_is_hidpi(void);
bool host_is_bilevel(void);
int  host_chrome_scale(void);

void host_platform_resize(int w, int h);
canvas1_t *host_platform_canvas(void);
void host_platform_set_quit_flag(bool *quit_flag);
void host_platform_set_title(const char *title);

/* Shared SDL3 view runner (host_sdl3.c) */
int host_ui_run(const view_ops_t *view, const char *window_title,
                const char *screenshot_path, int test_frames);

#endif /* HOST_PLATFORM_H */
