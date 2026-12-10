#ifndef LUGALOS_DRIVERS_WRITER_VIEW_H
#define LUGALOS_DRIVERS_WRITER_VIEW_H

/* drivers/include/drivers/writer_view.h — Obsidian-style Live Preview Markdown Writer */

#include <stdbool.h>
#include <stdint.h>

#include "drivers/canvas1.h"
#include "drivers/view.h"
#include "drivers/writer_doc.h"

typedef enum {
    WRITER_MODE_LIVE = 0,
    WRITER_MODE_RAW,
    WRITER_MODE_PREVIEW,
} writer_mode_t;

void writer_init(void);
bool writer_open(const char *path);
bool writer_open_instance(uint8_t wid, const char *path);
int  writer_open_window(const char *path);
void writer_close_instance(uint8_t wid);
bool writer_is_active(void);
bool writer_slot_active(uint8_t wid);
void writer_draw(uint8_t wid, const canvas1_t *c, int w, int h);
const char *writer_get_title_instance(uint8_t wid);
const char *writer_get_path_instance(uint8_t wid);
uint32_t writer_get_seq(uint8_t wid);
void writer_set_mode(uint8_t wid, writer_mode_t mode);

extern const view_ops_t g_writer_view;

#endif /* LUGALOS_DRIVERS_WRITER_VIEW_H */
