#ifndef LUGALOS_DRIVERS_READER_VIEW_H
#define LUGALOS_DRIVERS_READER_VIEW_H

#include "drivers/canvas1.h"
#include <stdbool.h>
#include <stdint.h>

#include "lugalos_config.h"

/* Each instance is ~7.5 KB of static state (links, history, table of
 * contents). The ESP32-C6 has no display, only a RAM screen for Lisp's
 * canvas, and keeps one: four cost it 30 KB of a heap it runs out of. So does
 * an RP2350 without a panel (a Pico 2 W, the clock, the gateway): its heap is
 * 70 pages, and the compiler wants 28 of them at once. */
#if defined(CONFIG_BOARD_ESP32C6) || (defined(CONFIG_BOARD_RP2350) && !defined(CONFIG_LCD_PCLK_GPIO))
#define READER_MAX_INSTANCES 1
#elif defined(CONFIG_BOARD_VISIONFIVE2) || defined(LUGALOS_HOST_UI)
#define READER_MAX_INSTANCES 8
#else
#define READER_MAX_INSTANCES 4
#endif

void reader_init(void);
bool reader_open(const char *resource);
int reader_open_instance(uint8_t rid, const char *resource);
void reader_close(void);
void reader_close_instance(uint8_t rid);
void reader_scroll(int delta_y);
void reader_scroll_instance(uint8_t rid, int delta_y);
void reader_touch_fling(int dy, uint32_t ms);
void reader_touch_fling_instance(uint8_t rid, int dy, uint32_t ms);
/* The active reader follows a finger: dy pixels of drag (down positive)
 * scroll the document with it, one animation step; the drag's end is a fling
 * when the finger was still moving (dy over its last ms), and the whole view
 * drawn again either way. */
void reader_drag(int dy);
void reader_drag_end(int dy, uint32_t ms);
bool reader_tap(int client_x, int client_y);
bool reader_tap_instance(uint8_t rid, int client_x, int client_y);
/* The reader the keys and gestures go to (the focused one). */
uint8_t reader_active_instance(void);
/* path in a reader window of its own -- or, when there is no room for one
 * (reader slots or ribbon full), in the focused or first open reader, which
 * is focused (*reused set; Back returns). The reader's id, or -1 when no
 * reader can show it. */
int reader_open_window(const char *path, bool *reused);
/* Press feedback: the action-bar button under a finger that went down in
 * reader rid shows pressed (only the bar is drawn again) until
 * reader_release(), which lets go in every reader. */
void reader_press(uint8_t rid, int client_x, int client_y);
void reader_release(void);
bool reader_follow_link_num(int num);
bool reader_follow_link_num_instance(uint8_t rid, int num);
void reader_draw(uint8_t rid, const canvas1_t *c, int w, int h);
const char *reader_get_title(void);
const char *reader_get_title_instance(uint8_t rid);
const char *reader_get_path(void);
const char *reader_get_path_instance(uint8_t rid);
/* How far reader rid is scrolled, in pixels from the top. */
int         reader_get_scroll_instance(uint8_t rid);
/* The document's laid-out height in px (its text size's), as last drawn. */
int         reader_get_height_instance(uint8_t rid);
bool reader_is_active(void);
bool reader_instance_is_active(uint8_t rid);
bool reader_back(void);
bool reader_back_instance(uint8_t rid);
bool reader_set_target(uint8_t rid, int w, int h);
void reader_update(void);
void reader_update_instance(uint8_t rid);
uint8_t reader_get_active_instance(void);
void reader_set_active_instance(uint8_t rid);
int reader_find_by_path(const char *path);
uint8_t *reader_get_aa_backing(uint8_t rid, uint32_t *out_stride, int *out_w, int *out_h);
uint32_t reader_get_seq(uint8_t rid);

/* `uxbench`: the current view drawn from the layout checkpoints against a
 * layout of the whole file. 1 they match, 0 they differ, 2 there were no
 * checkpoints to compare, -1 no such reader. Leaves the full layout. */
int reader_layout_check(uint8_t rid);

/* `uxbench`: one animation step of dy (moved surfaces, only the uncovered
 * rows drawn) against the same position drawn whole. 1 match, 0 differ, 2
 * the step fell back to a whole draw, -1 no such reader. */
int reader_strip_check(uint8_t rid, int dy);
void reader_strip_diff(uint8_t rid, int *y0, int *y1);   /* its differing GRAY8 rows, -1 none */

#endif /* LUGALOS_DRIVERS_READER_VIEW_H */
