#ifndef LUGALOS_DRIVERS_MD_RENDER_H
#define LUGALOS_DRIVERS_MD_RENDER_H

/* drivers/include/drivers/md_render.h — Shared Restricted Markdown Renderer
 *
 * Freestanding C, zero FPU, zero writable statics.
 * Renders parsed Markdown lines, wrapped inline spans, GFM tables, and
 * Knuth Appendix G LaTeX math onto a ugui_surface_t (1-bpp and/or GRAY8).
 * Shared by reader_view and writer_view.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/ugui.h"
#include "fs/markdown.h"

#define MD_RENDER_BG_GRAY8         250u
#define MD_RENDER_FG_GRAY8         10u
#define MD_RENDER_RULE_GRAY8       70u
#define MD_RENDER_QUOTE_BAR_GRAY8  180u
#define MD_RENDER_LINK_LINE_GRAY8  120u

typedef void (*md_render_link_fn)(void *user,
                                  int16_t x0, int16_t y0,
                                  int16_t x1, int16_t y1,
                                  int num, const char *url);

typedef struct {
    const ugui_surface_t *surf;
    const ugui_face_t    *face;
    int                   line_h;
    int                   math_scale;
    int                   is_hidpi;
    bool                  has_aa;
    int                   margin_x;
    int                   max_w;
    int                   scroll_y;
    int                   win_h;
    bool                  measure_only;
    md_render_link_fn     on_link;
    void                 *link_user;
} md_render_cfg_t;

void md_render_fill(const md_render_cfg_t *cfg, int x0, int y0, int x1, int y1,
                    uint8_t gray, unsigned pat1);
void md_render_hline(const md_render_cfg_t *cfg, int x0, int x1, int y,
                     uint8_t gray, unsigned pat1);
int  md_render_mono_cell_w(const md_render_cfg_t *cfg);
unsigned md_render_text_width(const md_render_cfg_t *cfg, bool is_code_mono,
                              const char *s, size_t len);
int  md_render_serif_text(const md_render_cfg_t *cfg, int x, int y,
                          const char *s, uint32_t len, bool bold, bool italic);
void md_render_mono_text(const md_render_cfg_t *cfg, int x, int y,
                         const char *s, uint32_t len, int max_chars);

int  md_render_wrapped_spans(const md_render_cfg_t *cfg, int x0, int max_w,
                             const char *text, int line_h, uint16_t extra_style,
                             int *inout_doc_y, int *inout_link_idx);
void md_render_display_math(const md_render_cfg_t *cfg, const char *expr,
                            int *inout_doc_y);
void md_render_line(const md_render_cfg_t *cfg, const md_line_t *md,
                    const char *raw_line, int *inout_doc_y, int *inout_link_idx);
int  md_render_block(const md_render_cfg_t *cfg, const char *buf, size_t len,
                     int *inout_doc_y, int *inout_link_idx);

#endif /* LUGALOS_DRIVERS_MD_RENDER_H */
