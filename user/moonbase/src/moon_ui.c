#include "moon_ui.h"
#include "moon_grid.h"
#include <string.h>

#define MINIMAP_SIZE 64

static moon_ui_rect_t rect(int x, int y, int w, int h) {
    moon_ui_rect_t r = { x, y, w, h };
    return r;
}

void moon_ui_layout(moon_ui_layout_t *ui, int w, int h) {
    memset(ui, 0, sizeof(*ui));
    ui->screen_w = w;
    ui->screen_h = h;
    ui->narrow = (w < 800);

    const int hud_h = ui->narrow ? 24 : 32;
    ui->hud = rect(0, 0, w, hud_h + 1);
    const int menu_w = ui->narrow ? 40 : 48;
    ui->hud_menu_btn = rect(w - menu_w - 2, 2, menu_w, hud_h - 4);
    ui->clock_r = ui->narrow ? 9 : 13;
    ui->clock_cx = 6 + ui->clock_r;
    ui->clock_cy = hud_h / 2;

    /* Ribbon: eight tool buttons on the left; category, pause, speed, menu on the right */
    const int bar_h = MOON_UI_TOUCH_MIN + 8;
    ui->ribbon_bar = rect(0, h - bar_h, w, bar_h);
    const int by = h - bar_h + 4;
    if (ui->narrow) {
        const int bw = 50, sw = 50, gap = 2;
        int x = 4;
        for (int i = 0; i < MOON_UI_RIBBON_SLOTS; i++) {
            ui->ribbon[i] = rect(x, by, bw, MOON_UI_TOUCH_MIN);
            x += bw + gap;
        }
        x = w - 4 * (sw + gap);
        ui->cat_btn   = rect(x, by, sw, MOON_UI_TOUCH_MIN);
        ui->pause_btn = rect(x + (sw + gap), by, sw, MOON_UI_TOUCH_MIN);
        ui->speed_btn = rect(x + 2 * (sw + gap), by, sw, MOON_UI_TOUCH_MIN);
        ui->menu_btn  = rect(x + 3 * (sw + gap), by, sw, MOON_UI_TOUCH_MIN);
    } else if (w >= 1200) {
        const int bw = 102, sw = 96, gap = 4;
        int x = 10;
        for (int i = 0; i < MOON_UI_RIBBON_SLOTS; i++) {
            ui->ribbon[i] = rect(x, by, bw, MOON_UI_TOUCH_MIN);
            x += bw + gap;
        }
        x = w - 4 * (sw + gap) - 4;
        ui->cat_btn   = rect(x, by, sw, MOON_UI_TOUCH_MIN);
        ui->pause_btn = rect(x + (sw + gap), by, sw, MOON_UI_TOUCH_MIN);
        ui->speed_btn = rect(x + 2 * (sw + gap), by, sw, MOON_UI_TOUCH_MIN);
        ui->menu_btn  = rect(x + 3 * (sw + gap), by, sw, MOON_UI_TOUCH_MIN);
    } else {
        const int bw = 90, gap = 2;
        int x = 2;
        for (int i = 0; i < MOON_UI_RIBBON_SLOTS; i++) {
            ui->ribbon[i] = rect(x, by, bw, MOON_UI_TOUCH_MIN);
            x += bw + gap;
        }
        const int cat_w = 92, pause_w = 62, speed_w = 54, menu_w = 68;
        const int right_total = cat_w + pause_w + speed_w + menu_w + 3 * gap;
        x = w - right_total - 2;
        ui->cat_btn   = rect(x, by, cat_w, MOON_UI_TOUCH_MIN);
        x += cat_w + gap;
        ui->pause_btn = rect(x, by, pause_w, MOON_UI_TOUCH_MIN);
        x += pause_w + gap;
        ui->speed_btn = rect(x, by, speed_w, MOON_UI_TOUCH_MIN);
        x += speed_w + gap;
        ui->menu_btn  = rect(x, by, menu_w, MOON_UI_TOUCH_MIN);
    }

    ui->minimap = rect(w - MINIMAP_SIZE - 10, h - bar_h - MINIMAP_SIZE - 8, MINIMAP_SIZE, MINIMAP_SIZE);
    ui->minimap_zone = rect(ui->minimap.x - 2, ui->minimap.y - 2, MINIMAP_SIZE + 4, MINIMAP_SIZE + 4);

    /* Inspector: header with a touch-sized close button, body, two touch-sized actions */
    const int ip_w = ui->narrow ? 220 : 260;
    const int ip_h = 206;
    const int ip_y = ui->narrow ? hud_h + 2 : 40;
    ui->inspector = rect(w - ip_w - 10, ip_y, ip_w, ip_h);
    ui->insp_close = rect(ui->inspector.x + ip_w - 40, ip_y + 2, 38, 36);
    const int abw = (ip_w - 24) / 2;
    const int aby = ip_y + ip_h - MOON_UI_TOUCH_MIN - 4;
    ui->insp_recycle = rect(ui->inspector.x + 8, aby, abw, MOON_UI_TOUCH_MIN);
    ui->insp_standby = rect(ui->inspector.x + 16 + abw, aby, abw, MOON_UI_TOUCH_MIN);

    const int uw = 120;
    ui->undo_btn = rect(w / 2 - uw / 2, h - bar_h - MOON_UI_TOUCH_MIN - 8, uw, MOON_UI_TOUCH_MIN);

    ui->hover_badge = rect(8, h - bar_h - 24, ui->narrow ? 170 : 210, 20);

    const int mw = 260;
    const int mh = 36 + MOON_UI_MENU_ITEMS * (MOON_UI_TOUCH_MIN + 8) + 4;
    ui->menu_panel = rect((w - mw) / 2, (h - mh) / 2, mw, mh);
    for (int i = 0; i < MOON_UI_MENU_ITEMS; i++) {
        ui->menu_item[i] = rect(ui->menu_panel.x + 16, ui->menu_panel.y + 36 + i * (MOON_UI_TOUCH_MIN + 8),
                                mw - 32, MOON_UI_TOUCH_MIN);
    }
}
