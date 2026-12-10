#include "drivers/dc8200_jh7110.h"
#include "drivers/include/drivers/lcdterm.h"
#include "drivers/screen.h"
#include "drivers/view.h"
#include "drivers/xhci.h"
#include "drivers/hdmi_jh7110.h"
#include "arch/jh7110_cache.h"
#include "kernel/cursor.h"
#include "kernel/cursor_shape.h"
#include "kernel/pointer.h"
#include "kernel/printk.h"
#include "kernel/console.h"
#include "kernel/palloc.h"
#include "kernel/sched.h"
#include "kernel/hart.h"
#include "kernel/time.h"
#include "kernel/lock.h"
#include <string.h>

#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))

/* Register Offsets relative to DC8200_BASE_ADDR (0x29400000) */
#define AQ_INTR_ACKNOWLEDGE             0x0010u
#define AQ_INTR_ENBL                    0x0014u
#define DC_HW_REVISION                  0x0024u
#define DC_HW_CHIP_CID                  0x0030u

#define DC_DISPLAY_PANEL_CONFIG         0x1418u
#define DC_DISPLAY_H                    0x1430u
#define DC_DISPLAY_H_SYNC               0x1438u
#define DC_DISPLAY_V                    0x1440u
#define DC_DISPLAY_V_SYNC               0x1448u
#define DC_DISPLAY_CURRENT_LOCATION     0x1450u
#define DC_DISPLAY_INT                  0x147Cu
#define DC_DISPLAY_INT_ENABLE           0x1480u
#define DC_DISPLAY_DPI_CONFIG           0x14B8u
#define DC_DISPLAY_PANEL_START          0x1CCCu

#define DC_FRAMEBUFFER_ADDRESS          0x1400u
#define DC_FRAMEBUFFER_STRIDE           0x1408u
#define DC_FRAMEBUFFER_CONFIG           0x1518u
#define DC_FRAMEBUFFER_CONFIG_EX        0x1CC0u
#define DC_FRAMEBUFFER_SCALE_CONFIG     0x1520u
#define DC_FRAMEBUFFER_BG_COLOR         0x1528u
#define DC_FRAMEBUFFER_SIZE             0x1810u
#define DC_FRAMEBUFFER_H_FILTER_INDEX   0x1838u
#define DC_FRAMEBUFFER_H_FILTER_DATA    0x1A00u
#define DC_FRAMEBUFFER_V_FILTER_INDEX   0x1A08u
#define DC_FRAMEBUFFER_V_FILTER_DATA    0x1A10u
#define DC_FRAMEBUFFER_INIT_OFFSET      0x1A20u
#define DC_FRAMEBUFFER_TOP_LEFT         0x24D8u
#define DC_FRAMEBUFFER_BOTTOM_RIGHT     0x24E0u
#define DC_QOS_CONFIG                   0x1A38u

/* Hardware Cursor 0 (Display 0) */
#define DC_CURSOR_CONFIG                0x1468u
#define DC_CURSOR_ADDRESS               0x146Cu
#define DC_CURSOR_LOCATION              0x1470u
#define DC_CURSOR_CLK_GATING            0x1484u
#define DC_CURSOR_CFG_ENABLE_ARGB32     0x0000000Eu /* 32x32 ARGB8888, hotspot (0,0) */
#define DC_CURSOR_CFG_DISABLE           0x00000008u

/* Hardware Overlay Plane 0 (Layer 1, Display 0) */
#define DC_OVERLAY_CONFIG               0x1540u
#define DC_OVERLAY_CONFIG_EX            0x2540u
#define DC_OVERLAY_BLEND_CONFIG         0x1580u
#define DC_OVERLAY_ADDRESS              0x15C0u
#define DC_OVERLAY_STRIDE               0x1600u
#define DC_OVERLAY_TOP_LEFT             0x1640u
#define DC_OVERLAY_BOTTOM_RIGHT         0x1680u
#define DC_OVERLAY_SRC_GLOBAL_COLOR     0x16C0u
#define DC_OVERLAY_DST_GLOBAL_COLOR     0x1700u
#define DC_OVERLAY_SIZE                 0x17C0u
#define DC_OVERLAY_BUF_PAGES            256u        /* 1 MB ARGB/RGB565 overlay backing */

#define DC_FRAMEBUFFER_RGBTORGB_COEF0   0x1E20u
#define DC_FRAMEBUFFER_RGBTORGB_COEF1   0x1E28u
#define DC_FRAMEBUFFER_RGBTORGB_COEF2   0x1E30u
#define DC_FRAMEBUFFER_RGBTORGB_COEF3   0x1E38u
#define DC_FRAMEBUFFER_RGBTORGB_COEF4   0x1E40u

#define DC_DISPLAY_RGBTOYUV_COEF0       0x1E48u
#define DC_DISPLAY_RGBTOYUV_COEF1       0x1E50u
#define DC_DISPLAY_RGBTOYUV_COEF2       0x1E58u
#define DC_DISPLAY_RGBTOYUV_COEF3       0x1E60u
#define DC_DISPLAY_RGBTOYUV_COEF4       0x1E68u
#define DC_DISPLAY_RGBTOYUV_COEFD0      0x1E70u
#define DC_DISPLAY_RGBTOYUV_COEFD1      0x1E78u
#define DC_DISPLAY_RGBTOYUV_COEFD2      0x1E80u

/* Filter and color conversion tables */
static const uint32_t k_hor_kernel[16] = {
    0x00000000, 0x20000000, 0x00002000, 0x00000000,
    0x00000000, 0x00000000, 0x23fd1c03, 0x00000000,
    0x00000000, 0x00000000, 0x181f0000, 0x000027e1,
    0x00000000, 0x00000000, 0x00000000, 0x2b981468
};

static const uint32_t k_ver_kernel[16] = {
    0x00000000, 0x20000000, 0x00002000, 0x00000000,
    0x00000000, 0x00000000, 0x23fd1c03, 0x00000000,
    0x00000000, 0x00000000, 0x181f0000, 0x000027e1,
    0x00000000, 0x00000000, 0x00000000, 0x2b981468
};

static const uint16_t k_rgb2rgb[9] = {
    10279, 5395, 709,
    1132, 15065, 187,
    269, 1442, 14674
};

static const int16_t k_rgb2yuv[12] = {
    230, 594, 52,
    -125, -323, 448,
    448, -412, -36,
    64, 512, 512
};


/* single task: driver initialization and flip engine; guarded by: g_dc_lock */
static dc8200_state_t g_state;
static ylock_t g_dc_lock;
/* guarded by: g_dc_lock */
static uint32_t g_fb_pages = 0;
/* guarded by: g_dc_lock */
static uint32_t g_t1_pages = 0;

/* 1-bpp text terminal frame buffer and shadows for dirty tracking */
/* single task: lcdterm flush task; guarded by: console frame lock */
static uint8_t *g_t1;
static uint8_t *g_t1_shadow[2];
static uint32_t g_t1_bytes;
static uint16_t g_lut565[256][8] __attribute__((aligned(8)));
static uint16_t g_gray565[256];
static lcdterm_backend_t g_backend;
static bool g_term_task_running = false;
static bool g_term_dirty = false;
/* Per-back-buffer tracking of composited GRAY8 view surfaces. guarded by: g_dc_lock */
static int g_srf_nr[2];
static uint8_t g_srf_tag[2][SCREEN_MAX_VISIBLE_VIEWS];
static uint32_t g_srf_seq[2][SCREEN_MAX_VISIBLE_VIEWS];
static int g_srf_x0[2][SCREEN_MAX_VISIBLE_VIEWS], g_srf_y0[2][SCREEN_MAX_VISIBLE_VIEWS], g_srf_x1[2][SCREEN_MAX_VISIBLE_VIEWS], g_srf_y1[2][SCREEN_MAX_VISIBLE_VIEWS];
/* Per-back-buffer tracking of composited RGB565 canvases. guarded by: g_dc_lock */
static int g_c565_nc[2];
static uint8_t g_c565_cid[2][4];
static const uint16_t *g_c565_buf[2][4];
static uint32_t g_c565_gen_drawn[2][4];
static int g_c565_x0[2][4], g_c565_y0[2][4], g_c565_x1[2][4], g_c565_y1[2][4];
/* accepted: monotonic generation counter bumped by game tasks, read by dc8200 flush */
static volatile uint32_t g_c565_gen = 0;

/* Per-back-buffer tracking of the screen overlay (title-bar menu, full-screen hint). guarded by: g_dc_lock */
static bool g_ov_on[2];
static int g_ov_x0[2], g_ov_y0[2], g_ov_x1[2], g_ov_y1[2];
/* Cursor footprint restored on the back buffer by dc8200_cursor_restore(). guarded by: g_dc_lock */
static int g_cur_restored_x0 = -1, g_cur_restored_x1 = -1;
static int g_cur_restored_y0 = -1, g_cur_restored_y1 = -1;
/* accepted: set by the console's pointer hook (any task), taken by the
 * pacer; a move seen a frame late is drawn a frame late. */
static volatile bool g_cursor_moved;

/* lcdterm_backend_t.pointer: the pacer draws the cursor at its next frame. */
static void dc8200_pointer(void) {
    g_cursor_moved = true;
}

static void dc8200_frame_lock(void) {
    ylock_acquire(&g_dc_lock);
}

static void dc8200_frame_unlock(void) {
    ylock_release(&g_dc_lock);
}

void jh7110_dc8200_canvas565_dirty(int y0, int y1) {
    (void)y0;
    (void)y1;
    __atomic_add_fetch(&g_c565_gen, 1u, __ATOMIC_RELEASE);
}
/* guarded by: g_dc_lock */
static bool g_force[2] = { true, true };
/* accepted: set by console writers under console_lock, consumed per back buffer by dc8200 flush */
static volatile bool g_t1_due[2] = { true, true };
/* Dirty bounding-box tracking for coherent L2 cache line flushes to DRAM. guarded by: g_dc_lock */
static unsigned g_dirty_x0[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
static unsigned g_dirty_x1[2] = { 0, 0 };
static unsigned g_dirty_y0[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
static unsigned g_dirty_y1[2] = { 0, 0 };

/* Hardware Cursor 0 state. guarded by: g_dc_lock */
static uint32_t *g_cursor_buf = NULL;
static uint32_t  g_cursor_pa = 0;
static bool      g_cursor_shown = false;
static int       g_cursor_last_x = -1, g_cursor_last_y = -1;

/* Hardware Overlay Plane 0 state. guarded by: g_dc_lock */
static uint16_t *g_ov_buf = NULL;
static uint32_t  g_ov_pa = 0;
static bool      g_ov_hw_on = false;
static int       g_ov_hw_x0 = 0, g_ov_hw_y0 = 0, g_ov_hw_x1 = -1, g_ov_hw_y1 = -1;

/* 4-core SMP parallel rasterization & L2 flush workers (Harts 2..4). */
#define DC_MAX_WORKERS 3
enum { DC_JOB_CONVERT = 1, DC_JOB_FLUSH_L2 = 2 };

typedef struct {
    int            job_type;
    const uint8_t *t1_src;
    uint8_t       *t1_shadow;
    uint16_t      *fb_dst;
    unsigned       bytes_per_row;
    unsigned       stride_px;
    unsigned       row_start;
    unsigned       row_end;
    uintptr_t      pa_start;
    uintptr_t      pa_end;
    volatile bool  terminate;
    bool           spawned;
    int            hart;
    int            pid;
    uint8_t        _pad0[64];
    volatile uint32_t req_seq;
    uint8_t        _pad1[60];
    volatile uint32_t ack_seq;
    uint8_t        _pad2[60];
} __attribute__((aligned(64))) dc8200_worker_t;

/* guarded by: g_dc_lock */
static dc8200_worker_t g_dc_workers[DC_MAX_WORKERS];
/* guarded by: g_dc_lock */
static bool     g_dc_workers_init = false;
/* guarded by: g_dc_lock */
static bool     g_dc_smp_spawning = false;
/* guarded by: g_dc_lock */
static int      g_dc_workers_active = 0;
/* guarded by: g_dc_lock */
static uint32_t g_dc_seq = 0;

static inline void dc_write(uint32_t offset, uint32_t val) {
    REG32(DC8200_BASE_ADDR + offset) = val;
}

static inline uint32_t dc_read(uint32_t offset) {
    return REG32(DC8200_BASE_ADDR + offset);
}

static inline void dc_set_clear(uint32_t offset, uint32_t set_bits, uint32_t clr_bits) {
    uint32_t val = dc_read(offset);
    val = (val & ~clr_bits) | set_bits;
    dc_write(offset, val);
}

static inline void dc8200_mark_dirty(uint8_t b_idx, unsigned x0, unsigned y0, unsigned x1, unsigned y1) {
    if (x0 < g_dirty_x0[b_idx]) g_dirty_x0[b_idx] = x0;
    if (x1 > g_dirty_x1[b_idx]) g_dirty_x1[b_idx] = x1;
    if (y0 < g_dirty_y0[b_idx]) g_dirty_y0[b_idx] = y0;
    if (y1 > g_dirty_y1[b_idx]) g_dirty_y1[b_idx] = y1;
}

static void dc8200_convert_rows(const uint8_t *t1_src, uint8_t *t1_shadow, uint16_t *fb_dst,
                                unsigned bytes_per_row, unsigned stride_px,
                                unsigned row_start, unsigned row_end) {
    for (unsigned y = row_start; y < row_end; y++) {
        const uint8_t *src = &t1_src[y * bytes_per_row];
        uint8_t *sh = &t1_shadow[y * bytes_per_row];
        memcpy(sh, src, bytes_per_row);
        uint16_t *dst_b = &fb_dst[y * stride_px];
        for (unsigned b = 0; b < bytes_per_row; b++) {
            const uint16_t *lut = g_lut565[src[b]];
            uint64_t *d64_b = (uint64_t *)(dst_b + b * 8);
            const uint64_t *s64 = (const uint64_t *)lut;
            d64_b[0] = s64[0];
            d64_b[1] = s64[1];
        }
    }
}

static void dc8200_worker_loop(void *arg) {
    dc8200_worker_t *w = (dc8200_worker_t *)arg;
    uint32_t last_seq = 0;
    while (!w->terminate) {
        uint32_t req = __atomic_load_n(&w->req_seq, __ATOMIC_ACQUIRE);
        while (req == last_seq && !w->terminate) {
            task_prepare_block();
            req = __atomic_load_n(&w->req_seq, __ATOMIC_ACQUIRE);
            if (req == last_seq && !w->terminate) {
                task_block();
                req = __atomic_load_n(&w->req_seq, __ATOMIC_ACQUIRE);
            }
        }
        task_wait_done();
        if (w->terminate) break;
        if (w->job_type == DC_JOB_CONVERT) {
            dc8200_convert_rows(w->t1_src, w->t1_shadow, w->fb_dst,
                                w->bytes_per_row, w->stride_px,
                                w->row_start, w->row_end);
        } else if (w->job_type == DC_JOB_FLUSH_L2) {
            jh7110_flush_l2_range(w->pa_start, w->pa_end);
        }
        last_seq = req;
        __atomic_store_n(&w->ack_seq, req, __ATOMIC_RELEASE);
    }
}

/* Must be called outside g_dc_lock (task_create_pinned logs via printk -> console_lock). */
static void dc8200_smp_init(void) {
    unsigned online = smp_harts_online();
    if (online < 2u) return;

    ylock_acquire(&g_dc_lock);
    if (g_dc_workers_init || g_dc_smp_spawning || !g_term_task_running) {
        ylock_release(&g_dc_lock);
        return;
    }
    g_dc_smp_spawning = true;
    bool cur_spawned[DC_MAX_WORKERS];
    int cur_pids[DC_MAX_WORKERS];
    for (int i = 0; i < DC_MAX_WORKERS; i++) {
        cur_spawned[i] = g_dc_workers[i].spawned;
        cur_pids[i] = g_dc_workers[i].pid;
    }
    ylock_release(&g_dc_lock);

    int pids[DC_MAX_WORKERS];
    bool spawned[DC_MAX_WORKERS];
    int active = 0;
    for (int i = 0; i < DC_MAX_WORKERS; i++) {
        pids[i] = cur_spawned[i] ? cur_pids[i] : -1;
        spawned[i] = cur_spawned[i];
        int hart = i + 2; /* Harts 2, 3, 4 */
        if (!spawned[i] && (unsigned)hart <= online + 1u) {
            g_dc_workers[i].terminate = false;
            g_dc_workers[i].req_seq = 0;
            g_dc_workers[i].ack_seq = 0;
            g_dc_workers[i].hart = hart;
            g_dc_workers[i].pid = -1;
            char name[12];
            name[0] = 'd'; name[1] = 'c'; name[2] = '_'; name[3] = 'w';
            name[4] = (char)('1' + i); name[5] = '\0';
            pids[i] = task_create_pinned(name, dc8200_worker_loop,
                                         &g_dc_workers[i], hart);
            spawned[i] = (pids[i] >= 0);
        }
        if (spawned[i] && pids[i] >= 0) active++;
    }

    ylock_acquire(&g_dc_lock);
    for (int i = 0; i < DC_MAX_WORKERS; i++) {
        g_dc_workers[i].spawned = spawned[i];
        g_dc_workers[i].pid = pids[i];
    }
    g_dc_workers_active = active;
    if (active == DC_MAX_WORKERS) {
        g_dc_workers_init = true;
    }
    g_dc_smp_spawning = false;
    ylock_release(&g_dc_lock);
}

static void dc8200_smp_convert(const uint8_t *t1_src, uint8_t *t1_shadow, uint16_t *fb_dst,
                               unsigned bytes_per_row, unsigned stride_px,
                               unsigned y0, unsigned y1) {
    unsigned rows = y1 - y0;
    if (g_dc_workers_active <= 0 || rows < 64u) {
        dc8200_convert_rows(t1_src, t1_shadow, fb_dst, bytes_per_row, stride_px, y0, y1);
        return;
    }
    int total_cores = g_dc_workers_active + 1;
    unsigned chunk = rows / (unsigned)total_cores;
    uint32_t seq = ++g_dc_seq;
    int dispatched = 0;
    for (int i = 0; i < DC_MAX_WORKERS && dispatched < g_dc_workers_active; i++) {
        if (!g_dc_workers[i].spawned || g_dc_workers[i].pid < 0) continue;
        unsigned rs = y0 + (unsigned)(dispatched + 1) * chunk;
        unsigned re = (dispatched == g_dc_workers_active - 1) ? y1 : (rs + chunk);
        g_dc_workers[i].job_type = DC_JOB_CONVERT;
        g_dc_workers[i].t1_src = t1_src;
        g_dc_workers[i].t1_shadow = t1_shadow;
        g_dc_workers[i].fb_dst = fb_dst;
        g_dc_workers[i].bytes_per_row = bytes_per_row;
        g_dc_workers[i].stride_px = stride_px;
        g_dc_workers[i].row_start = rs;
        g_dc_workers[i].row_end = re;
        __atomic_store_n(&g_dc_workers[i].req_seq, seq, __ATOMIC_RELEASE);
        task_unblock(g_dc_workers[i].pid);
        dispatched++;
    }
    dc8200_convert_rows(t1_src, t1_shadow, fb_dst, bytes_per_row, stride_px, y0, y0 + chunk);
    for (int i = 0; i < DC_MAX_WORKERS; i++) {
        if (!g_dc_workers[i].spawned || g_dc_workers[i].pid < 0) continue;
        while (__atomic_load_n(&g_dc_workers[i].ack_seq, __ATOMIC_ACQUIRE) != seq) {
            for (volatile int spin = 0; spin < 32; spin++) __asm__ __volatile__("nop");
        }
    }
}

static void dc8200_smp_flush_l2(uintptr_t pa_start, uintptr_t pa_end) {
    uintptr_t s = pa_start & ~(64UL - 1UL);
    uintptr_t e = (pa_end + 63UL) & ~(64UL - 1UL);
    if (e <= s) return;
    if (g_dc_workers_active <= 0 || (e - s) < (512UL * 1024UL)) {
        jh7110_flush_l2_range(s, e);
        return;
    }
    int total_cores = g_dc_workers_active + 1;
    uintptr_t chunk = ((e - s) / (uintptr_t)total_cores) & ~(64UL - 1UL);
    if (chunk < 64UL) {
        jh7110_flush_l2_range(s, e);
        return;
    }
    uint32_t seq = ++g_dc_seq;
    int dispatched = 0;
    for (int i = 0; i < DC_MAX_WORKERS && dispatched < g_dc_workers_active; i++) {
        if (!g_dc_workers[i].spawned || g_dc_workers[i].pid < 0) continue;
        uintptr_t ps = s + (uintptr_t)(dispatched + 1) * chunk;
        uintptr_t pe = (dispatched == g_dc_workers_active - 1) ? e : (ps + chunk);
        g_dc_workers[i].job_type = DC_JOB_FLUSH_L2;
        g_dc_workers[i].pa_start = ps;
        g_dc_workers[i].pa_end = pe;
        __atomic_store_n(&g_dc_workers[i].req_seq, seq, __ATOMIC_RELEASE);
        task_unblock(g_dc_workers[i].pid);
        dispatched++;
    }
    jh7110_flush_l2_range(s, s + chunk);
    for (int i = 0; i < DC_MAX_WORKERS; i++) {
        if (!g_dc_workers[i].spawned || g_dc_workers[i].pid < 0) continue;
        while (__atomic_load_n(&g_dc_workers[i].ack_seq, __ATOMIC_ACQUIRE) != seq) {
            for (volatile int spin = 0; spin < 32; spin++) __asm__ __volatile__("nop");
        }
    }
}

/* Hardware Cursor 0 update (called under g_dc_lock; pointer state fetched before locking). */
static void dc8200_hw_cursor_update_pos(bool shown, int cx, int cy) {
    if (!g_state.hw_cursor_active) return;
    if (!shown) {
        if (g_cursor_shown) {
            dc_write(DC_CURSOR_CONFIG, DC_CURSOR_CFG_DISABLE);
            dc_write(DC_CURSOR_LOCATION, 0x0FFF0FFFu);
            g_cursor_shown = false;
            g_state.hw_cursor_updates++;
        }
        return;
    }
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    if (cx >= (int)g_state.width) cx = (int)g_state.width - 1;
    if (cy >= (int)g_state.height) cy = (int)g_state.height - 1;
    if (!g_cursor_shown || cx != g_cursor_last_x || cy != g_cursor_last_y) {
        dc_write(DC_CURSOR_ADDRESS, g_cursor_pa);
        dc_write(DC_CURSOR_LOCATION, ((uint32_t)cx & 0xFFFFu) | (((uint32_t)cy & 0xFFFFu) << 16));
        dc_write(DC_CURSOR_CONFIG, DC_CURSOR_CFG_ENABLE_ARGB32);
        g_cursor_shown = true;
        g_cursor_last_x = cx;
        g_cursor_last_y = cy;
        g_state.hw_cursor_updates++;
    }
}

/* Hardware Overlay Plane 0 helpers (called under g_dc_lock). */
static void dc8200_hw_overlay_disable(void) {
    if (!g_ov_hw_on) return;
    dc_set_clear(DC_OVERLAY_CONFIG, 0u, (1u << 31));
    dc_write(DC_OVERLAY_CONFIG, (4u << 16));
    dc_set_clear(DC_OVERLAY_CONFIG, (1u << 31), 0u);
    g_ov_hw_on = false;
}

static bool dc8200_hw_overlay_show(int ox0, int oy0, int ox1, int oy1) {
    if (!g_ov_buf || ox0 > ox1 || oy0 > oy1) return false;
    int ov_w = ox1 - ox0 + 1;
    int ov_h = oy1 - oy0 + 1;
    unsigned ov_stride_bytes = (((unsigned)ov_w * 2u) + 127u) & ~127u;
    unsigned ov_stride_px = ov_stride_bytes / 2u;
    uint32_t ov_bytes = (uint32_t)ov_stride_bytes * (uint32_t)ov_h;
    if (ov_bytes > DC_OVERLAY_BUF_PAGES * 4096u) return false;

    unsigned bytes_per_row = g_state.width / 8u;
    for (int y = 0; y < ov_h; y++) {
        const uint8_t *src = &g_t1[(uint32_t)(oy0 + y) * bytes_per_row];
        uint16_t *dst = g_ov_buf + (uint32_t)y * ov_stride_px;
        for (int x = 0; x < ov_w; x++) {
            int sx = ox0 + x;
            dst[x] = g_lut565[src[sx >> 3]][sx & 7];
        }
    }
    jh7110_flush_l2_range(g_ov_pa, g_ov_pa + ov_bytes);

    dc_set_clear(DC_OVERLAY_CONFIG, 0u, (1u << 31));
    dc_write(DC_OVERLAY_ADDRESS, g_ov_pa);
    dc_write(DC_OVERLAY_STRIDE, ov_stride_bytes);
    dc_write(DC_OVERLAY_SIZE, (uint32_t)ov_w | ((uint32_t)ov_h << 15));
    dc_write(DC_OVERLAY_TOP_LEFT, (uint32_t)ox0 | ((uint32_t)oy0 << 15));
    dc_write(DC_OVERLAY_BOTTOM_RIGHT, (uint32_t)(ox0 + ov_w) | ((uint32_t)(oy0 + ov_h) << 15));
    dc_write(DC_OVERLAY_SRC_GLOBAL_COLOR, 0xFF000000u);
    dc_write(DC_OVERLAY_DST_GLOBAL_COLOR, 0xFF000000u);
    dc_write(DC_OVERLAY_BLEND_CONFIG, 0x3548u);
    dc_write(DC_OVERLAY_CONFIG_EX, 0x00000001u);
    dc_write(DC_OVERLAY_CONFIG, (1u << 24) | (4u << 16));
    dc_set_clear(DC_OVERLAY_CONFIG, (1u << 31), 0u);
    g_ov_hw_on = true;
    g_ov_hw_x0 = ox0;
    g_ov_hw_y0 = oy0;
    g_ov_hw_x1 = ox1;
    g_ov_hw_y1 = oy1;
    return true;
}

/* The pair the LUT maps to (drivers/paper.h). guarded by: g_dc_lock */
static uint16_t g_fg = 0x0000, g_bg = 0xFFFF;

static unsigned dc8200_ch8(uint16_t c, unsigned shift, unsigned bits) {
    unsigned v = (c >> shift) & ((1u << bits) - 1u);
    return bits == 5u ? (v << 3) | (v >> 2) : (v << 2) | (v >> 4);
}

static void dc8200_build_lut(uint16_t fg, uint16_t bg) {
    g_fg = fg;
    g_bg = bg;
    for (unsigned v = 0; v < 256u; v++) {
        for (unsigned bit = 0; bit < 8u; bit++) {
            g_lut565[v][bit] = ((v >> bit) & 1u) ? fg : bg;
        }
    }
    unsigned ir = dc8200_ch8(fg, 11, 5), ig = dc8200_ch8(fg, 5, 6), ib = dc8200_ch8(fg, 0, 5);
    unsigned pr = dc8200_ch8(bg, 11, 5), pg = dc8200_ch8(bg, 5, 6), pb = dc8200_ch8(bg, 0, 5);
    if (ir + ig + ib > pr + pg + pb) { ir = ig = ib = 0; pr = pg = pb = 255; }
    for (unsigned g = 0; g < 256u; g++) {
        unsigned r = (ir * (255u - g) + pr * g) / 255u;
        unsigned gr = (ig * (255u - g) + pg * g) / 255u;
        unsigned b = (ib * (255u - g) + pb * g) / 255u;
        g_gray565[g] = (uint16_t)(((r >> 3) << 11) | ((gr >> 2) << 5) | (b >> 3));
    }
}

static void dc8200_calc_timings(hdmi_resolution_t res,
                                uint16_t *out_ha, uint16_t *out_ht, uint16_t *out_hss, uint16_t *out_hse,
                                uint16_t *out_va, uint16_t *out_vt, uint16_t *out_vss, uint16_t *out_vse,
                                bool *out_hsync_pos, bool *out_vsync_pos, uint8_t *out_hz) {
    switch (res) {
    case HDMI_RES_1280_720P_60HZ:
        *out_ha = 1280; *out_ht = 1650; *out_hss = 1390; *out_hse = 1430;
        *out_va = 720;  *out_vt = 750;  *out_vss = 725;  *out_vse = 730;
        break;
    case HDMI_RES_2560_1440P_60HZ:
        *out_ha = 2560; *out_ht = 2720; *out_hss = 2608; *out_hse = 2640;
        *out_va = 1440; *out_vt = 1481; *out_vss = 1443; *out_vse = 1448;
        break;
    case HDMI_RES_3840_2160P_30HZ:
        *out_ha = 3840; *out_ht = 4400; *out_hss = 4016; *out_hse = 4104;
        *out_va = 2160; *out_vt = 2250; *out_vss = 2168; *out_vse = 2178;
        break;
    case HDMI_RES_3440_1440P_50HZ:
        *out_ha = 3440; *out_ht = 3960; *out_hss = 3616; *out_hse = 3704;
        *out_va = 1440; *out_vt = 1500; *out_vss = 1448; *out_vse = 1458;
        break;
    case HDMI_RES_1920_1080P_60HZ:
    default:
        *out_ha = 1920; *out_ht = 2200; *out_hss = 2008; *out_hse = 2052;
        *out_va = 1080; *out_vt = 1125; *out_vss = 1084; *out_vse = 1089;
        break;
    }
    jh7110_hdmi_mode_sync_pol(res, out_hsync_pos, out_vsync_pos);
    if (out_hz) *out_hz = jh7110_hdmi_mode_refresh_hz(res);
}

int jh7110_dc8200_init(hdmi_resolution_t res) {
    if (g_state.initialized) return 0;

    memset(&g_state, 0, sizeof(g_state));

    /* 1. Read hardware revision and chip CID */
    g_state.revision = dc_read(DC_HW_REVISION);
    g_state.chip_cid = dc_read(DC_HW_CHIP_CID);

    /* 2. Determine display resolution and timing */
    uint16_t h_active, h_total, h_sync_start, h_sync_end;
    uint16_t v_active, v_total, v_sync_start, v_sync_end;
    bool hsync_pos = true, vsync_pos = true;
    uint8_t refresh_hz = 60;
    dc8200_calc_timings(res, &h_active, &h_total, &h_sync_start, &h_sync_end,
                             &v_active, &v_total, &v_sync_start, &v_sync_end,
                             &hsync_pos, &vsync_pos, &refresh_hz);

    g_state.width = h_active;
    g_state.height = v_active;
    /* 128-byte pitch alignment required by DC8200 DMA */
    g_state.stride_bytes = (uint16_t)(((g_state.width * 2u) + 127u) & ~127u);
    g_state.stride_px = (uint16_t)(g_state.stride_bytes / 2u);
    g_state.refresh_hz = refresh_hz;
    g_state.active_res = res;

    /* 3. Allocate double-buffered scanout memory in DRAM */
    uint32_t fb_bytes = (uint32_t)g_state.stride_bytes * g_state.height;
    uint32_t pages = (fb_bytes + 4095u) / 4096u;

    void *p1 = palloc_pages_bulk(pages);
    void *p2 = p1 ? palloc_pages_bulk(pages) : NULL;
    if (!p1 || !p2) {
        if (p1) palloc_free(p1, pages);
        printk("[DC8200] Failed to allocate %u bulk pages for scanout\n", pages * 2u);
        return -1;
    }
    g_fb_pages = pages;

    g_state.front_fb_pa = (uint32_t)(uintptr_t)p1;
    g_state.back_fb_pa = (uint32_t)(uintptr_t)p2;
    g_state.front_idx = 0;
    g_state.back_idx = 1;
    g_state.front_fb = (uint16_t *)(uintptr_t)g_state.front_fb_pa;
    g_state.back_fb = (uint16_t *)(uintptr_t)g_state.back_fb_pa;

    /* Clear both framebuffers to clean white background and flush to DDR */
    memset(g_state.front_fb, 0xFF, fb_bytes);
    memset(g_state.back_fb, 0xFF, fb_bytes);
    jh7110_flush_l2_range(g_state.front_fb_pa, g_state.front_fb_pa + fb_bytes);
    jh7110_flush_l2_range(g_state.back_fb_pa, g_state.back_fb_pa + fb_bytes);

    g_dirty_x0[0] = 0; g_dirty_x1[0] = g_state.width;
    g_dirty_x0[1] = 0; g_dirty_x1[1] = g_state.width;
    g_dirty_y0[0] = 0; g_dirty_y1[0] = g_state.height;
    g_dirty_y0[1] = 0; g_dirty_y1[1] = g_state.height;
    g_c565_nc[0] = 0;
    g_c565_nc[1] = 0;

    /* Allocate 32x32 ARGB8888 Hardware Cursor 0 sprite buffer (1 page, 4 KB) */
    g_cursor_buf = (uint32_t *)palloc_pages_bulk(1);
    if (g_cursor_buf) {
        g_cursor_pa = (uint32_t)(uintptr_t)g_cursor_buf;
        memset(g_cursor_buf, 0, 4096u);
        for (int r = 0; r < CURSOR_SHAPE_PX; r++) {
            uint16_t ink = k_cursor_ink[r], fill = k_cursor_fill[r];
            for (int c = 0; c < CURSOR_SHAPE_PX; c++) {
                uint16_t bit = (uint16_t)(0x8000u >> c);
                if (ink & bit) g_cursor_buf[r * 32 + c] = 0xFF000000u;
                else if (fill & bit) g_cursor_buf[r * 32 + c] = 0xFFFFFFFFu;
            }
        }
        jh7110_flush_l2_range(g_cursor_pa, g_cursor_pa + 4096u);
        g_state.hw_cursor_active = true;
    }

    /* Allocate 1 MB backing buffer for DC8200 Layer-1 Hardware Overlay Plane 0 */
    g_ov_buf = (uint16_t *)palloc_pages_bulk(DC_OVERLAY_BUF_PAGES);
    if (g_ov_buf) {
        g_ov_pa = (uint32_t)(uintptr_t)g_ov_buf;
        g_state.hw_overlay_ready = true;
    }

    /* 4. Load filter coefficients and color conversion tables */
    dc_write(DC_FRAMEBUFFER_SCALE_CONFIG, 0x33u);
    dc_write(DC_FRAMEBUFFER_INIT_OFFSET, 0x80008000u);
    dc_write(DC_FRAMEBUFFER_H_FILTER_INDEX, 0x00u);
    for (size_t i = 0; i < 16; i++) {
        dc_write(DC_FRAMEBUFFER_H_FILTER_DATA, k_hor_kernel[i]);
    }
    dc_write(DC_FRAMEBUFFER_V_FILTER_INDEX, 0x00u);
    for (size_t i = 0; i < 16; i++) {
        dc_write(DC_FRAMEBUFFER_V_FILTER_DATA, k_ver_kernel[i]);
    }

    /* RGB to RGB matrix */
    dc_write(DC_FRAMEBUFFER_RGBTORGB_COEF0, k_rgb2rgb[0] | ((uint32_t)k_rgb2rgb[1] << 16));
    dc_write(DC_FRAMEBUFFER_RGBTORGB_COEF1, k_rgb2rgb[2] | ((uint32_t)k_rgb2rgb[3] << 16));
    dc_write(DC_FRAMEBUFFER_RGBTORGB_COEF2, k_rgb2rgb[4] | ((uint32_t)k_rgb2rgb[5] << 16));
    dc_write(DC_FRAMEBUFFER_RGBTORGB_COEF3, k_rgb2rgb[6] | ((uint32_t)k_rgb2rgb[7] << 16));
    dc_write(DC_FRAMEBUFFER_RGBTORGB_COEF4, k_rgb2rgb[8]);

    /* RGB to YUV matrix */
    dc_write(DC_DISPLAY_RGBTOYUV_COEF0, (uint16_t)k_rgb2yuv[0] | ((uint32_t)(uint16_t)k_rgb2yuv[1] << 16));
    dc_write(DC_DISPLAY_RGBTOYUV_COEF1, (uint16_t)k_rgb2yuv[2] | ((uint32_t)(uint16_t)k_rgb2yuv[3] << 16));
    dc_write(DC_DISPLAY_RGBTOYUV_COEF2, (uint16_t)k_rgb2yuv[4] | ((uint32_t)(uint16_t)k_rgb2yuv[5] << 16));
    dc_write(DC_DISPLAY_RGBTOYUV_COEF3, (uint16_t)k_rgb2yuv[6] | ((uint32_t)(uint16_t)k_rgb2yuv[7] << 16));
    dc_write(DC_DISPLAY_RGBTOYUV_COEF4, (uint16_t)k_rgb2yuv[8]);
    dc_write(DC_DISPLAY_RGBTOYUV_COEFD0, (uint32_t)k_rgb2yuv[9]);
    dc_write(DC_DISPLAY_RGBTOYUV_COEFD1, (uint32_t)k_rgb2yuv[10]);
    dc_write(DC_DISPLAY_RGBTOYUV_COEFD2, (uint32_t)k_rgb2yuv[11]);

    /* 5. Program VTG video timing */
    dc_write(DC_DISPLAY_H, (uint32_t)h_active | ((uint32_t)h_total << 16));
    dc_write(DC_DISPLAY_H_SYNC, (uint32_t)h_sync_start | ((uint32_t)h_sync_end << 15) |
                                (1u << 30) | (hsync_pos ? 0u : (1u << 31)));
    dc_write(DC_DISPLAY_V, (uint32_t)v_active | ((uint32_t)v_total << 16));
    dc_write(DC_DISPLAY_V_SYNC, (uint32_t)v_sync_start | ((uint32_t)v_sync_end << 15) |
                                (1u << 30) | (vsync_pos ? 0u : (1u << 31)));

    /* 6. Configure display bridge and DPI/DP formats for Innosilicon HDMI TX */
    /* DSSCTRL (0x295B0000): enable display subsystem routing gates */
    REG32(0x295B0004UL) |= (1u << 20);
    REG32(0x295B0008UL) |= (1u << 3);

    /* DC8200 output configuration (matching U-Boot sf_vop.c):
     * 0x14B8 (DPI_CONFIG) = 5 (RGB888 24-bit)
     * 0x1CD0 (DP_CONFIG)  = 0xD2 (DP output config)
     * 0x14D0 = 0x52
     * 0x1CE8 = 0x0F61
     * 0x2510 = 0x2042 (BLEND_CONFIG)
     * 0x2508 = 0x808A3156 (DST_GLOBAL_COLOR)
     * 0x2500 = 0x8008E1B2 (SRC_GLOBAL_COLOR)
     * Hardware cursor plane disabled and clock-gated (0x1468/0x24E8 = 0)
     * to eliminate random 2cm horizontal scanout line artifacts.
     */
    dc_write(DC_DISPLAY_DPI_CONFIG, 5u);
    dc_write(0x1CD0u, 0xD2u);
    dc_write(0x14D0u, 0x52u);
    dc_write(0x1CE8u, 0x0F61u);
    dc_write(0x2510u, 0x2042u);
    dc_write(0x2508u, 0x808A3156u);
    dc_write(0x2500u, 0x8008E1B2u);
    /* High AXI QoS (0xE / 0x8) prevents scanout DMA starvation */
    dc_write(DC_QOS_CONFIG, 0x000000E8u);
    /* Un-gate hardware cursor clocks so the DC8200 mixer pipeline runs cleanly */
    dc_write(0x1484u, 0x00000000u); /* Cursor 0 clock un-gated */
    dc_write(0x24FCu, 0x00000000u); /* Cursor 1 clock un-gated */

    /* Bypass/disable hardware cursors (bit 3 = bypass, bits 0..1 = 0) */
    dc_write(0x1468u, 0x00000008u); /* Cursor 0 bypass */
    dc_write(0x24E8u, 0x00000008u); /* Cursor 1 bypass */

    /* Position hardware cursors off-screen and disable until pointer shown */
    dc_write(DC_CURSOR_LOCATION, 0x0FFF0FFFu);
    dc_write(0x24F0u, 0x0FFF0FFFu);
    dc_write(DC_CURSOR_ADDRESS, g_cursor_pa);
    dc_write(0x24ECu, 0x00000000u);

    /* Disable/clear overlay planes 0..3 */
    dc_write(0x1540u, 0x00060000u);
    dc_write(0x2540u, 0x00000001u);
    dc_write(0x1540u, 0x80060000u);
    dc_write(0x1544u, 0x00060000u);
    dc_write(0x2544u, 0x00000002u);
    dc_write(0x1544u, 0x80060000u);
    dc_write(0x1548u, 0x00060000u);
    dc_write(0x2548u, 0x0000000Cu);
    dc_write(0x1548u, 0x80060000u);
    dc_write(0x154Cu, 0x00060000u);
    dc_write(0x254Cu, 0x0000000Du);
    dc_write(0x154Cu, 0x80060000u);

    /* 7. Configure Primary Plane (Layer 0) DMA scanout */
    dc_write(DC_FRAMEBUFFER_ADDRESS, g_state.front_fb_pa);
    dc_write(DC_FRAMEBUFFER_STRIDE, g_state.stride_bytes);
    dc_write(DC_FRAMEBUFFER_SIZE, (uint32_t)g_state.width | ((uint32_t)g_state.height << 15));
    dc_write(DC_FRAMEBUFFER_TOP_LEFT, 0u);
    dc_write(DC_FRAMEBUFFER_BOTTOM_RIGHT, (uint32_t)g_state.width | ((uint32_t)g_state.height << 15));

    /* Format 4 = FORMAT_R5G6B5 (bits 26..30) */
    dc_write(DC_FRAMEBUFFER_CONFIG, (4u << 26));

    /* Enable plane (bit 13) and shadow registers (bit 12) */
    dc_write(DC_FRAMEBUFFER_CONFIG_EX, (1u << 13) | (1u << 12));
    dc_write(DC_FRAMEBUFFER_BG_COLOR, 0x00000000u);

    /* 8. Enable Panel Start */
    dc_write(DC_DISPLAY_PANEL_CONFIG, 0x1111u);
    dc_write(0x1410u, 0x00000000u);
    dc_write(0x2518u, 0x00000000u); /* Unmute */
    dc_write(DC_DISPLAY_PANEL_START, 0x00000001u);

    /* Enable VBLANK interrupt in AQ_INTR_ENBL */
    dc_write(AQ_INTR_ENBL, 1u << 0);

    g_state.initialized = true;
    g_state.panel_started = true;

    printk("[DC8200] VeriSilicon DC8200 Online (Rev 0x%04x, CID 0x%04x): %ux%u RGB565 @ %u Hz\n",
           g_state.revision, g_state.chip_cid, g_state.width, g_state.height, g_state.refresh_hz);
    printk("[DC8200] Front FB: 0x%08x (PA), Back FB: 0x%08x (PA), Size: %u KB x 2\n",
           g_state.front_fb_pa, g_state.back_fb_pa, fb_bytes / 1024u);

    return 0;
}

void jh7110_dc8200_flip(void) {
    if (!g_state.initialized) return;

    /* Query pointer outside g_dc_lock to respect lock order (console_lock -> g_dc_lock) */
    int ptr_x = 0, ptr_y = 0;
    bool ptr_shown = console_pointer_shown(&ptr_x, &ptr_y);

    ylock_acquire(&g_dc_lock);

    uint8_t b_idx = g_state.back_idx;

    if (g_state.hw_cursor_active) {
        dc8200_hw_cursor_update_pos(ptr_shown, ptr_x, ptr_y);
    } else {
        /* Software fallback cursor on back buffer */
        cursor_render_stride(g_state.back_fb, g_state.width, g_state.height, g_state.stride_px);

        if (ptr_shown) {
            int cy0 = ptr_y < 0 ? 0 : ptr_y;
            int cy1 = ptr_y + 16 > (int)g_state.height ? (int)g_state.height : ptr_y + 16;
            dc8200_mark_dirty(b_idx, 0, (unsigned)cy0, g_state.width, (unsigned)cy1);
        }
        /* guarded by: g_dc_lock */
        static int s_prev_cy[2] = { -1, -1 };
        if (s_prev_cy[b_idx] >= 0) {
            int cy0 = s_prev_cy[b_idx] < 0 ? 0 : s_prev_cy[b_idx];
            int cy1 = s_prev_cy[b_idx] + 16 > (int)g_state.height ? (int)g_state.height : s_prev_cy[b_idx] + 16;
            dc8200_mark_dirty(b_idx, 0, (unsigned)cy0, g_state.width, (unsigned)cy1);
        }
        s_prev_cy[b_idx] = ptr_shown ? ptr_y : -1;
    }

    /* Flush modified lines/spans from SiFive L2 cache controller to DDR for DC8200 DMA scanout */
    if (g_dirty_y0[b_idx] < g_dirty_y1[b_idx]) {
        unsigned dy0 = g_dirty_y0[b_idx];
        unsigned dy1 = g_dirty_y1[b_idx];
        unsigned dx0 = g_dirty_x0[b_idx];
        unsigned dx1 = g_dirty_x1[b_idx];
        if (dx1 > g_state.width) dx1 = g_state.width;
        if (dx0 < dx1 && ((dx1 - dx0) * 2u < (g_state.stride_bytes * 3u) / 5u)) {
            uintptr_t x_off = (uintptr_t)dx0 * 2u;
            uintptr_t x_end_off = (uintptr_t)dx1 * 2u;
            for (unsigned y = dy0; y < dy1; y++) {
                uintptr_t row_pa = g_state.back_fb_pa + (uintptr_t)y * g_state.stride_bytes;
                jh7110_flush_l2_range(row_pa + x_off, row_pa + x_end_off);
            }
        } else {
            uintptr_t flush_start = g_state.back_fb_pa + (uintptr_t)dy0 * g_state.stride_bytes;
            uintptr_t flush_end   = g_state.back_fb_pa + (uintptr_t)dy1 * g_state.stride_bytes;
            dc8200_smp_flush_l2(flush_start, flush_end);
        }
        g_dirty_x0[b_idx] = 0xFFFFFFFFu;
        g_dirty_x1[b_idx] = 0;
        g_dirty_y0[b_idx] = 0xFFFFFFFFu;
        g_dirty_y1[b_idx] = 0;
    }

    /* Hardware shadow registers latch the new address at VBLANK.
     * Follow Linux dc_hw_enable_shadow_register() to latch smoothly: */
    dc_set_clear(DC_FRAMEBUFFER_CONFIG_EX, 0, (1u << 12));
    dc_set_clear(0x2518u, (1u << 0), 0);

    dc_write(DC_FRAMEBUFFER_ADDRESS, g_state.back_fb_pa);

    dc_set_clear(DC_FRAMEBUFFER_CONFIG_EX, (1u << 12), 0);
    dc_set_clear(0x2518u, 0, (1u << 0));
    g_state.vsync_count++;

    /* Swap front and back pointers and indices */
    uint32_t tmp_pa = g_state.front_fb_pa;
    g_state.front_fb_pa = g_state.back_fb_pa;
    g_state.back_fb_pa = tmp_pa;

    uint16_t *tmp_ptr = g_state.front_fb;
    g_state.front_fb = g_state.back_fb;
    g_state.back_fb = tmp_ptr;

    uint8_t tmp_idx = g_state.front_idx;
    g_state.front_idx = g_state.back_idx;
    g_state.back_idx = tmp_idx;

    g_state.frames_flipped++;
    ylock_release(&g_dc_lock);
}

void jh7110_dc8200_test_pattern(void) {
    if (!g_state.initialized) return;

    ylock_acquire(&g_dc_lock);
    dc8200_mark_dirty(g_state.back_idx, 0, 0, g_state.width, g_state.height);
    ylock_release(&g_dc_lock);

    /* 8 standard SMPTE color bars in RGB565 */
    static const uint16_t k_colors[8] = {
        0xFFFF, /* White */
        0xFFE0, /* Yellow */
        0x07FF, /* Cyan */
        0x07E0, /* Green */
        0xF81F, /* Magenta */
        0xF800, /* Red */
        0x001F, /* Blue */
        0x0000  /* Black */
    };

    uint16_t *fb = g_state.back_fb;
    unsigned bar_w = g_state.width / 8u;

    for (unsigned y = 0; y < g_state.height; y++) {
        uint16_t *row = &fb[y * g_state.stride_px];
        for (unsigned bar = 0; bar < 8; bar++) {
            uint16_t color = k_colors[bar];
            unsigned x_end = (bar == 7) ? g_state.width : (bar + 1) * bar_w;
            for (unsigned x = bar * bar_w; x < x_end; x++) {
                row[x] = color;
            }
        }
    }
    jh7110_dc8200_flip();
}

/* Ground-truth cursor erase: re-render 16x16 footprint directly from 1-bpp g_t1 */
static void dc8200_cursor_restore(uint16_t *fb, unsigned fb_w, unsigned fb_h, int x, int y) {
    if (!g_t1 || !fb) return;
    if (x + 15 < 0 || x >= (int)fb_w || y + 15 < 0 || y >= (int)fb_h) return;
    unsigned bytes_per_row = fb_w / 8u;
    int b_start = x < 0 ? 0 : x / 8;
    int b_end = (x + 15) / 8;
    if (b_end < 0) return;
    if ((unsigned)b_end >= bytes_per_row) b_end = (int)bytes_per_row - 1;
    if (b_start > b_end) return;

    /* Record the full byte-aligned horizontal span overwritten from g_t1 so
     * jh7110_dc8200_flush() re-blits GRAY8 surfaces across all restored pixels. */
    g_cur_restored_x0 = b_start * 8;
    g_cur_restored_x1 = b_end * 8 + 7;
    if (g_cur_restored_x1 >= (int)fb_w) g_cur_restored_x1 = (int)fb_w - 1;
    g_cur_restored_y0 = y < 0 ? 0 : y;
    g_cur_restored_y1 = (y + 15 >= (int)fb_h) ? (int)fb_h - 1 : y + 15;

    for (int r = 0; r < 16; r++) {
        int py = y + r;
        if (py < 0 || (unsigned)py >= fb_h) continue;

        const uint8_t *src_row = &g_t1[py * bytes_per_row];
        uint16_t *dst_row = &fb[(size_t)py * g_state.stride_px];

        for (int b = b_start; b <= b_end; b++) {
            uint8_t val = src_row[b];
            const uint16_t *lut = g_lut565[val];
            uint64_t *d64 = (uint64_t *)(dst_row + b * 8);
            const uint64_t *s64 = (const uint64_t *)lut;
            d64[0] = s64[0];
            d64[1] = s64[1];
        }
    }
}

/* Fast RV64 integer-scale RGB565 blitter from canvas backing to back buffer.
 * Supports arbitrary clipping [clip_x0..clip_x1] x [clip_y0..clip_y1] for
 * both full-canvas updates and minimal cursor-restore rectangles. */
static void dc8200_blit_rgb565_scaled(uint16_t *dst, unsigned dst_stride_px,
                                      int dst_x0, int dst_y0, int dst_w, int dst_h,
                                      const uint16_t *src, uint32_t src_stride_px,
                                      int src_w, int src_h,
                                      int clip_x0, int clip_y0, int clip_x1, int clip_y1) {
    if (!dst || !src || dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return;
    if (clip_x0 > clip_x1 || clip_y0 > clip_y1) return;

    int sx = dst_w / src_w;
    int sy = dst_h / src_h;
    bool uniform_int = (sx >= 1 && sx == sy && src_w * sx == dst_w && src_h * sy == dst_h);

    if (!uniform_int) {
        for (int dy = clip_y0; dy <= clip_y1; dy++) {
            int ry = ((dy - dst_y0) * src_h) / dst_h;
            if (ry < 0) ry = 0;
            if (ry >= src_h) ry = src_h - 1;
            const uint16_t *srow = src + (size_t)ry * src_stride_px;
            uint16_t *drow = dst + (size_t)dy * dst_stride_px;
            for (int dx = clip_x0; dx <= clip_x1; dx++) {
                int rx = ((dx - dst_x0) * src_w) / dst_w;
                if (rx < 0) rx = 0;
                if (rx >= src_w) rx = src_w - 1;
                drow[dx] = srow[rx];
            }
        }
        return;
    }

    int scale = sx;
    int span_w = clip_x1 - clip_x0 + 1;

    if (scale == 1) {
        size_t bytes = (size_t)span_w * sizeof(uint16_t);
        int src_x_off = clip_x0 - dst_x0;
        for (int dy = clip_y0; dy <= clip_y1; dy++) {
            int ry = dy - dst_y0;
            if ((unsigned)ry >= (unsigned)src_h) continue;
            memcpy(dst + (size_t)dy * dst_stride_px + clip_x0,
                   src + (size_t)ry * src_stride_px + src_x_off, bytes);
        }
        return;
    }

    for (int dy = clip_y0; dy <= clip_y1; ) {
        int rel_y = dy - dst_y0;
        int ry = rel_y / scale;
        int band_rem = scale - (rel_y % scale);
        int rows_left = clip_y1 - dy + 1;
        int copy_rows = band_rem < rows_left ? band_rem : rows_left;
        if ((unsigned)ry >= (unsigned)src_h) {
            dy += copy_rows;
            continue;
        }

        const uint16_t *srow = src + (size_t)ry * src_stride_px;
        uint16_t *drow = dst + (size_t)dy * dst_stride_px;
        int dx = clip_x0;

        /* Unaligned leading pixels before first full scale-pixel group */
        while (dx <= clip_x1 && ((dx - dst_x0) % scale) != 0) {
            int rx = (dx - dst_x0) / scale;
            drow[dx] = (rx >= 0 && rx < src_w) ? srow[rx] : 0;
            dx++;
        }

        int rx = (dx - dst_x0) / scale;
        int full_groups = (clip_x1 - dx + 1) / scale;
        if (rx < 0) full_groups = 0;
        if (rx + full_groups > src_w) full_groups = src_w - rx;

        if (scale == 2 && full_groups > 0) {
            int i = 0;
            while (i + 2 <= full_groups && (((uintptr_t)(drow + dx + i * 2) & 7u) == 0)) {
                uint64_t p0 = srow[rx + i];
                uint64_t p1 = srow[rx + i + 1];
                uint64_t packed = p0 | (p0 << 16) | (p1 << 32) | (p1 << 48);
                *(uint64_t *)(drow + dx + i * 2) = packed;
                i += 2;
            }
            for (; i < full_groups; i++) {
                uint16_t p = srow[rx + i];
                drow[dx + i * 2] = p;
                drow[dx + i * 2 + 1] = p;
            }
            dx += full_groups * 2;
        } else if (scale == 3 && full_groups > 0) {
            for (int i = 0; i < full_groups; i++) {
                uint16_t p = srow[rx + i];
                uint16_t *dp = drow + dx + i * 3;
                dp[0] = p;
                dp[1] = p;
                dp[2] = p;
            }
            dx += full_groups * 3;
        } else if (scale == 4 && full_groups > 0) {
            int i = 0;
            if ((((uintptr_t)(drow + dx) & 7u) == 0)) {
                for (; i < full_groups; i++) {
                    uint64_t p = srow[rx + i];
                    uint64_t packed = p | (p << 16) | (p << 32) | (p << 48);
                    *(uint64_t *)(drow + dx + i * 4) = packed;
                }
            } else {
                for (; i < full_groups; i++) {
                    uint16_t p = srow[rx + i];
                    uint16_t *dp = drow + dx + i * 4;
                    dp[0] = p; dp[1] = p; dp[2] = p; dp[3] = p;
                }
            }
            dx += full_groups * 4;
        } else if (scale == 6 && full_groups > 0) {
            for (int i = 0; i < full_groups; i++) {
                uint16_t p = srow[rx + i];
                uint16_t *dp = drow + dx + i * 6;
                dp[0] = p; dp[1] = p; dp[2] = p;
                dp[3] = p; dp[4] = p; dp[5] = p;
            }
            dx += full_groups * 6;
        } else if (full_groups > 0) {
            for (int i = 0; i < full_groups; i++) {
                uint16_t p = srow[rx + i];
                uint16_t *dp = drow + dx + i * scale;
                for (int k = 0; k < scale; k++) dp[k] = p;
            }
            dx += full_groups * scale;
        }

        /* Trailing partial pixels */
        while (dx <= clip_x1) {
            int trx = (dx - dst_x0) / scale;
            drow[dx] = (trx >= 0 && trx < src_w) ? srow[trx] : 0;
            dx++;
        }

        /* Duplicate rendered scanline into remaining rows of this scale band */
        size_t row_bytes = (size_t)span_w * sizeof(uint16_t);
        for (int r = 1; r < copy_rows; r++) {
            memcpy(dst + (size_t)(dy + r) * dst_stride_px + clip_x0,
                   drow + clip_x0, row_bytes);
        }
        dy += copy_rows;
    }
}

/* Fast conversion of 1-bpp text rows [y0, y1) into RGB565 back buffer */
static void jh7110_dc8200_flush(unsigned y0, unsigned y1) {
    if (!g_state.initialized || !g_t1 || !g_t1_shadow[0] || !g_t1_shadow[1]) return;
    if (y1 > g_state.height) y1 = g_state.height;
    if (y0 >= y1) return;

    ylock_acquire(&g_dc_lock);

    /* Restore background under software cursor only when HW cursor is inactive */
    g_cur_restored_x0 = -1;
    g_cur_restored_x1 = -1;
    g_cur_restored_y0 = -1;
    g_cur_restored_y1 = -1;
    if (!g_state.hw_cursor_active) {
        cursor_restore_stride(g_state.back_fb, g_state.width, g_state.height, g_state.stride_px);
    }

    unsigned bytes_per_row = g_state.width / 8u;
    uint8_t b_idx = g_state.back_idx;
    uint8_t *shadow = g_t1_shadow[b_idx];
    uint16_t *back = g_state.back_fb;
    bool force = g_force[b_idx];
    g_force[b_idx] = false;
    bool t1_due = __atomic_exchange_n(&g_t1_due[b_idx], false, __ATOMIC_ACQ_REL);
    bool dirty = false;
    unsigned t1_dy0 = g_state.height, t1_dy1 = 0;

    if (force) {
        dc8200_smp_convert(g_t1, shadow, back, bytes_per_row, g_state.stride_px, y0, y1);
        dirty = true;
        t1_dy0 = y0;
        t1_dy1 = y1;
        dc8200_mark_dirty(b_idx, 0, 0, g_state.width, g_state.height);
    } else if (t1_due) {
        for (unsigned y = y0; y < y1; y++) {
            const uint8_t *src = &g_t1[y * bytes_per_row];
            uint8_t *sh = &shadow[y * bytes_per_row];

            /* Alignment-safe horizontal dirty byte span [b_lo .. b_hi]:
             * bytes_per_row is not always 8-byte aligned (e.g. 430 B at 3440px). */
            unsigned b_lo = 0;
            while (b_lo < bytes_per_row && (((uintptr_t)(src + b_lo)) & 7u) != 0) {
                if (src[b_lo] != sh[b_lo]) break;
                b_lo++;
            }
            if (b_lo < bytes_per_row && (((uintptr_t)(src + b_lo) | (uintptr_t)(sh + b_lo)) & 7u) == 0) {
                while (b_lo + 8u <= bytes_per_row &&
                       *(const uint64_t *)(src + b_lo) == *(const uint64_t *)(sh + b_lo)) {
                    b_lo += 8u;
                }
            }
            while (b_lo < bytes_per_row && src[b_lo] == sh[b_lo]) {
                b_lo++;
            }
            if (b_lo >= bytes_per_row) continue;

            unsigned b_hi = bytes_per_row;
            while (b_hi > b_lo && (((uintptr_t)(src + b_hi)) & 7u) != 0) {
                if (src[b_hi - 1u] != sh[b_hi - 1u]) break;
                b_hi--;
            }
            if (b_hi >= b_lo + 8u && (((uintptr_t)(src + b_hi) | (uintptr_t)(sh + b_hi)) & 7u) == 0) {
                while (b_hi >= b_lo + 8u &&
                       *(const uint64_t *)(src + b_hi - 8u) == *(const uint64_t *)(sh + b_hi - 8u)) {
                    b_hi -= 8u;
                }
            }
            while (b_hi > b_lo && src[b_hi - 1u] == sh[b_hi - 1u]) {
                b_hi--;
            }

            memcpy(sh + b_lo, src + b_lo, b_hi - b_lo);
            dirty = true;
            if (y < t1_dy0) t1_dy0 = y;
            if (y + 1u > t1_dy1) t1_dy1 = y + 1u;
            dc8200_mark_dirty(b_idx, b_lo * 8u, y, b_hi * 8u, y + 1u);

            uint16_t *dst_b = &back[y * g_state.stride_px];
            for (unsigned b = b_lo; b < b_hi; b++) {
                uint8_t val = src[b];
                const uint16_t *lut = g_lut565[val];
                uint64_t *d64_b = (uint64_t *)(dst_b + b * 8);
                const uint64_t *s64 = (const uint64_t *)lut;
                d64_b[0] = s64[0];
                d64_b[1] = s64[1];
            }
        }
    }

    /* Query current screen overlay (title-bar menu, full-screen hint/bars) */
    int ox0 = 0, oy0 = 0, ox1 = -1, oy1 = -1;
    bool ov = lcdterm_overlay_rect(&ox0, &oy0, &ox1, &oy1) &&
              ox0 <= ox1 && oy0 <= oy1 &&
              ox1 >= 0 && oy1 >= 0 &&
              ox0 < (int)g_state.width && oy0 < (int)g_state.height;
    if (ov) {
        if (ox0 < 0) ox0 = 0;
        if (oy0 < 0) oy0 = 0;
        if (ox1 >= (int)g_state.width) ox1 = (int)g_state.width - 1;
        if (oy1 >= (int)g_state.height) oy1 = (int)g_state.height - 1;
    }
    bool ov_changed = (ov != g_ov_on[b_idx]) ||
                      (ov && (ox0 != g_ov_x0[b_idx] || oy0 != g_ov_y0[b_idx] ||
                              ox1 != g_ov_x1[b_idx] || oy1 != g_ov_y1[b_idx]));
    bool ov_gone = g_ov_on[b_idx] && (!ov || ov_changed);
    bool srf_overlaps_ov = false;

    /* Composite anti-aliased GRAY8 view surfaces (Reader, Launcher) over 1-bpp backing */
    uint8_t rids[SCREEN_MAX_VISIBLE_VIEWS];
    int rx0[SCREEN_MAX_VISIBLE_VIEWS], ry0[SCREEN_MAX_VISIBLE_VIEWS], rx1[SCREEN_MAX_VISIBLE_VIEWS], ry1[SCREEN_MAX_VISIBLE_VIEWS];
    int nr = lcdterm_get_visible_readers(rids, rx0, ry0, rx1, ry1, SCREEN_MAX_VISIBLE_VIEWS);
    for (int i = 0; i < nr; i++) {
        const view_ops_t *v = view_for_window(LCDTERM_VIEW_TYPE(rids[i]));
        if (!v || !v->surface || !v->seq) continue;
        uint32_t aa_stride = 0;
        int aa_w = 0, aa_h = 0;
        const uint8_t *aa_buf = v->surface(LCDTERM_VIEW_INST(rids[i]), &aa_stride, &aa_w, &aa_h);
        uint32_t seq = v->seq(LCDTERM_VIEW_INST(rids[i]));
        if (!aa_buf || aa_w <= 0 || aa_h <= 0) continue;

        int sx0 = rx0[i], sy0 = ry0[i], sx1 = rx1[i], sy1 = ry1[i];
        if (sx0 + aa_w - 1 < sx1) sx1 = sx0 + aa_w - 1;
        if (sy0 + aa_h - 1 < sy1) sy1 = sy0 + aa_h - 1;
        int cl_x0 = sx0 < 0 ? 0 : sx0;
        int cl_y0 = sy0 < 0 ? 0 : sy0;
        int cl_x1 = sx1 >= (int)g_state.width ? (int)g_state.width - 1 : sx1;
        int cl_y1 = sy1 >= (int)g_state.height ? (int)g_state.height - 1 : sy1;
        if (cl_x0 > cl_x1 || cl_y0 > cl_y1) continue;

        bool srf_changed = force || i >= g_srf_nr[b_idx] ||
                           g_srf_tag[b_idx][i] != rids[i] ||
                           g_srf_seq[b_idx][i] != seq ||
                           g_srf_x0[b_idx][i] != cl_x0 || g_srf_y0[b_idx][i] != cl_y0 ||
                           g_srf_x1[b_idx][i] != cl_x1 || g_srf_y1[b_idx][i] != cl_y1;
        bool t1_overlaps = (t1_dy0 < t1_dy1) &&
                           ((int)t1_dy0 <= cl_y1) && ((int)t1_dy1 > cl_y0);
        bool cur_overlaps = (g_cur_restored_y0 >= 0) &&
                            (g_cur_restored_y0 <= cl_y1) && (g_cur_restored_y1 >= cl_y0) &&
                            (g_cur_restored_x0 <= cl_x1) && (g_cur_restored_x1 >= cl_x0);
        bool ov_gone_overlaps = ov_gone &&
                                (g_ov_y0[b_idx] <= cl_y1) && (g_ov_y1[b_idx] >= cl_y0) &&
                                (g_ov_x0[b_idx] <= cl_x1) && (g_ov_x1[b_idx] >= cl_x0);

        if (srf_changed || t1_overlaps || cur_overlaps || ov_gone_overlaps) {
            int blit_x0 = cl_x0, blit_x1 = cl_x1;
            int blit_y0 = cl_y0, blit_y1 = cl_y1;
            if (!srf_changed) {
                int lo = cl_y1 + 1, hi = cl_y0 - 1;
                if (t1_overlaps) {
                    if ((int)t1_dy0 < lo) lo = (int)t1_dy0;
                    if ((int)t1_dy1 - 1 > hi) hi = (int)t1_dy1 - 1;
                }
                if (cur_overlaps) {
                    if (g_cur_restored_y0 < lo) lo = g_cur_restored_y0;
                    if (g_cur_restored_y1 > hi) hi = g_cur_restored_y1;
                }
                if (ov_gone_overlaps) {
                    if (g_ov_y0[b_idx] < lo) lo = g_ov_y0[b_idx];
                    if (g_ov_y1[b_idx] > hi) hi = g_ov_y1[b_idx];
                }
                if (!t1_overlaps) {
                    int xlo = cl_x1 + 1, xhi = cl_x0 - 1;
                    if (cur_overlaps) {
                        if (g_cur_restored_x0 < xlo) xlo = g_cur_restored_x0;
                        if (g_cur_restored_x1 > xhi) xhi = g_cur_restored_x1;
                    }
                    if (ov_gone_overlaps) {
                        if (g_ov_x0[b_idx] < xlo) xlo = g_ov_x0[b_idx];
                        if (g_ov_x1[b_idx] > xhi) xhi = g_ov_x1[b_idx];
                    }
                    if (xlo > blit_x0) blit_x0 = xlo;
                    if (xhi < blit_x1) blit_x1 = xhi;
                }
                if (lo > blit_y0) blit_y0 = lo;
                if (hi < blit_y1) blit_y1 = hi;
            }
            int src_x_off = blit_x0 - sx0;
            int blit_w = blit_x1 - blit_x0 + 1;
            for (int y = blit_y0; y <= blit_y1; y++) {
                const uint8_t *src_line = aa_buf + (uint32_t)(y - sy0) * aa_stride + src_x_off;
                uint16_t *dst_line = &back[(uint32_t)y * g_state.stride_px + (uint32_t)blit_x0];
                int x = 0;
                while (x < blit_w && (((uintptr_t)(dst_line + x) & 7u) != 0)) {
                    dst_line[x] = g_gray565[src_line[x]];
                    x++;
                }
                while (x + 4 <= blit_w) {
                    uint64_t p = (uint64_t)g_gray565[src_line[x]] |
                                 ((uint64_t)g_gray565[src_line[x + 1]] << 16) |
                                 ((uint64_t)g_gray565[src_line[x + 2]] << 32) |
                                 ((uint64_t)g_gray565[src_line[x + 3]] << 48);
                    *(uint64_t *)(dst_line + x) = p;
                    x += 4;
                }
                for (; x < blit_w; x++) {
                    dst_line[x] = g_gray565[src_line[x]];
                }
            }
            dc8200_mark_dirty(b_idx, (unsigned)blit_x0, (unsigned)blit_y0,
                              (unsigned)(blit_x1 + 1), (unsigned)(blit_y1 + 1));
            if (srf_changed || t1_overlaps || ov_gone_overlaps) dirty = true;
            if (ov && blit_x0 <= ox1 && blit_x1 >= ox0 && blit_y0 <= oy1 && blit_y1 >= oy0) {
                srf_overlaps_ov = true;
            }
        }
        g_srf_tag[b_idx][i] = rids[i];
        g_srf_seq[b_idx][i] = seq;
        g_srf_x0[b_idx][i] = cl_x0;
        g_srf_y0[b_idx][i] = cl_y0;
        g_srf_x1[b_idx][i] = cl_x1;
        g_srf_y1[b_idx][i] = cl_y1;
    }
    g_srf_nr[b_idx] = nr;

    /* Composite RGB565 canvases (Moonbase Lambda, Ceres Alpha) over 1-bpp/GRAY8 layers */
    uint8_t cids[4];
    int cx0[4], cy0[4], cx1[4], cy1[4];
    int nc = lcdterm_get_visible_canvases565(cids, cx0, cy0, cx1, cy1, 4);
    uint32_t cur_c565_gen = __atomic_load_n(&g_c565_gen, __ATOMIC_ACQUIRE);

    /* If an RGB565 canvas just disappeared from this buffer, repaint the 1-bpp
     * terminal over its old rectangle immediately so no stale game frame lingers. */
    if (nc == 0 && g_c565_nc[b_idx] > 0) {
        for (int i = 0; i < g_c565_nc[b_idx]; i++) {
            int py0 = g_c565_y0[b_idx][i];
            int py1 = g_c565_y1[b_idx][i];
            if (py0 < 0) py0 = 0;
            if (py1 >= (int)g_state.height) py1 = (int)g_state.height - 1;
            for (int y = py0; y <= py1; y++) {
                const uint8_t *src = &g_t1[(uint32_t)y * bytes_per_row];
                uint16_t *dst_b = &back[(uint32_t)y * g_state.stride_px];
                for (unsigned b = 0; b < bytes_per_row; b++) {
                    const uint16_t *lut = g_lut565[src[b]];
                    uint64_t *d64_b = (uint64_t *)(dst_b + b * 8);
                    const uint64_t *s64 = (const uint64_t *)lut;
                    d64_b[0] = s64[0];
                    d64_b[1] = s64[1];
                }
            }
            dc8200_mark_dirty(b_idx, 0, (unsigned)py0, g_state.width, (unsigned)(py1 + 1));
        }
        dirty = true;
    }

    int c_drawn = 0;
    for (int i = 0; i < nc && c_drawn < 4; i++) {
        uint32_t cstride = 0;
        int cw = 0, ch = 0;
        const uint16_t *cbuf = lcdterm_get_canvas565_backing(cids[i], &cstride, &cw, &ch);
        if (!cbuf || cw <= 0 || ch <= 0) continue;

        int sx0 = cx0[i], sy0 = cy0[i], sx1 = cx1[i], sy1 = cy1[i];
        int cl_x0 = sx0 < 0 ? 0 : sx0;
        int cl_y0 = sy0 < 0 ? 0 : sy0;
        int cl_x1 = sx1 >= (int)g_state.width ? (int)g_state.width - 1 : sx1;
        int cl_y1 = sy1 >= (int)g_state.height ? (int)g_state.height - 1 : sy1;
        if (cl_x0 > cl_x1 || cl_y0 > cl_y1) continue;

        bool c565_changed = force || c_drawn >= g_c565_nc[b_idx] ||
                            g_c565_cid[b_idx][c_drawn] != cids[i] ||
                            g_c565_buf[b_idx][c_drawn] != cbuf ||
                            g_c565_gen_drawn[b_idx][c_drawn] != cur_c565_gen ||
                            g_c565_x0[b_idx][c_drawn] != cl_x0 || g_c565_y0[b_idx][c_drawn] != cl_y0 ||
                            g_c565_x1[b_idx][c_drawn] != cl_x1 || g_c565_y1[b_idx][c_drawn] != cl_y1;
        bool t1_overlaps = (t1_dy0 < t1_dy1) &&
                           ((int)t1_dy0 <= cl_y1) && ((int)t1_dy1 > cl_y0);
        bool cur_overlaps = (g_cur_restored_y0 >= 0) &&
                            (g_cur_restored_y0 <= cl_y1) && (g_cur_restored_y1 >= cl_y0) &&
                            (g_cur_restored_x0 <= cl_x1) && (g_cur_restored_x1 >= cl_x0);
        bool ov_gone_overlaps = ov_gone &&
                                (g_ov_y0[b_idx] <= cl_y1) && (g_ov_y1[b_idx] >= cl_y0) &&
                                (g_ov_x0[b_idx] <= cl_x1) && (g_ov_x1[b_idx] >= cl_x0);

        if (c565_changed || t1_overlaps || cur_overlaps || ov_gone_overlaps) {
            int blit_x0 = cl_x0, blit_x1 = cl_x1;
            int blit_y0 = cl_y0, blit_y1 = cl_y1;
            if (!c565_changed) {
                int lo = cl_y1 + 1, hi = cl_y0 - 1;
                if (t1_overlaps) {
                    if ((int)t1_dy0 < lo) lo = (int)t1_dy0;
                    if ((int)t1_dy1 - 1 > hi) hi = (int)t1_dy1 - 1;
                }
                if (cur_overlaps) {
                    if (g_cur_restored_y0 < lo) lo = g_cur_restored_y0;
                    if (g_cur_restored_y1 > hi) hi = g_cur_restored_y1;
                }
                if (ov_gone_overlaps) {
                    if (g_ov_y0[b_idx] < lo) lo = g_ov_y0[b_idx];
                    if (g_ov_y1[b_idx] > hi) hi = g_ov_y1[b_idx];
                }
                if (!t1_overlaps) {
                    int xlo = cl_x1 + 1, xhi = cl_x0 - 1;
                    if (cur_overlaps) {
                        if (g_cur_restored_x0 < xlo) xlo = g_cur_restored_x0;
                        if (g_cur_restored_x1 > xhi) xhi = g_cur_restored_x1;
                    }
                    if (ov_gone_overlaps) {
                        if (g_ov_x0[b_idx] < xlo) xlo = g_ov_x0[b_idx];
                        if (g_ov_x1[b_idx] > xhi) xhi = g_ov_x1[b_idx];
                    }
                    if (xlo > blit_x0) blit_x0 = xlo;
                    if (xhi < blit_x1) blit_x1 = xhi;
                }
                if (lo > blit_y0) blit_y0 = lo;
                if (hi < blit_y1) blit_y1 = hi;
            }
            dc8200_blit_rgb565_scaled(back, g_state.stride_px,
                                      sx0, sy0, sx1 - sx0 + 1, sy1 - sy0 + 1,
                                      cbuf, cstride, cw, ch,
                                      blit_x0, blit_y0, blit_x1, blit_y1);
            dc8200_mark_dirty(b_idx, (unsigned)blit_x0, (unsigned)blit_y0,
                              (unsigned)(blit_x1 + 1), (unsigned)(blit_y1 + 1));
            if (c565_changed || t1_overlaps || ov_gone_overlaps) dirty = true;
            if (ov && blit_x0 <= ox1 && blit_x1 >= ox0 && blit_y0 <= oy1 && blit_y1 >= oy0) {
                srf_overlaps_ov = true;
            }
        }
        g_c565_cid[b_idx][c_drawn] = cids[i];
        g_c565_buf[b_idx][c_drawn] = cbuf;
        g_c565_gen_drawn[b_idx][c_drawn] = cur_c565_gen;
        g_c565_x0[b_idx][c_drawn] = cl_x0;
        g_c565_y0[b_idx][c_drawn] = cl_y0;
        g_c565_x1[b_idx][c_drawn] = cl_x1;
        g_c565_y1[b_idx][c_drawn] = cl_y1;
        c_drawn++;
    }
    g_c565_nc[b_idx] = c_drawn;

    /* Route screen overlay (title-bar menu, full-screen hint/bars) to Layer-1 HW overlay when available */
    bool ov_hw_handled = false;
    if (ov && g_state.hw_overlay_ready) {
        bool t1_overlaps_ov = (t1_dy0 < t1_dy1) && ((int)t1_dy0 <= oy1) && ((int)t1_dy1 > oy0);
        bool ov_hw_changed = !g_ov_hw_on || ox0 != g_ov_hw_x0 || oy0 != g_ov_hw_y0 ||
                             ox1 != g_ov_hw_x1 || oy1 != g_ov_hw_y1;
        if (ov_hw_changed || force || t1_overlaps_ov) {
            ov_hw_handled = dc8200_hw_overlay_show(ox0, oy0, ox1, oy1);
        } else {
            ov_hw_handled = true;
        }
    } else if (!ov && g_ov_hw_on) {
        dc8200_hw_overlay_disable();
    }

    if (ov_hw_handled) {
        g_ov_on[b_idx] = false;
    } else {
        if (ov) {
            bool t1_overlaps_ov = (t1_dy0 < t1_dy1) && ((int)t1_dy0 <= oy1) && ((int)t1_dy1 > oy0);
            bool cur_overlaps_ov = (g_cur_restored_y0 >= 0) &&
                                   (g_cur_restored_y0 <= oy1) && (g_cur_restored_y1 >= oy0) &&
                                   (g_cur_restored_x0 <= ox1) && (g_cur_restored_x1 >= ox0);
            if (force || ov_changed || t1_overlaps_ov || cur_overlaps_ov || srf_overlaps_ov) {
                for (int y = oy0; y <= oy1; y++) {
                    const uint8_t *src = &g_t1[(uint32_t)y * bytes_per_row];
                    uint16_t *dst_line = &back[(uint32_t)y * g_state.stride_px];
                    for (int x = ox0; x <= ox1; x++) {
                        dst_line[x] = g_lut565[src[x >> 3]][x & 7];
                    }
                }
                dc8200_mark_dirty(b_idx, (unsigned)ox0, (unsigned)oy0,
                                  (unsigned)(ox1 + 1), (unsigned)(oy1 + 1));
                if (force || ov_changed || t1_overlaps_ov) dirty = true;
            }
        } else if (ov_gone) {
            dirty = true;
        }
        g_ov_on[b_idx] = ov;
        g_ov_x0[b_idx] = ox0;
        g_ov_y0[b_idx] = oy0;
        g_ov_x1[b_idx] = ox1;
        g_ov_y1[b_idx] = oy1;
    }

    if (dirty) {
        g_term_dirty = true;
    }

    ylock_release(&g_dc_lock);
}

static void jh7110_dc8200_term_flush(unsigned y0, unsigned y1) {
    __atomic_store_n(&g_t1_due[0], true, __ATOMIC_RELEASE);
    __atomic_store_n(&g_t1_due[1], true, __ATOMIC_RELEASE);
    if (g_term_task_running) return;
    jh7110_dc8200_flush(y0, y1);
}

static void jh7110_dc8200_sync_post(void) {
    /* Let the 60 Hz pacer task flush and flip so callers on the views task
     * never stall xhci_poll() or block on vblank via g_dc_lock. */
    if (g_term_task_running) return;
    jh7110_dc8200_flush(0, g_state.height);
    if (g_term_dirty) {
        jh7110_dc8200_flip();
        g_term_dirty = false;
    }
}

static bool jh7110_dc8200_capture(const uint8_t **fb, unsigned *w, unsigned *h,
                                  unsigned *stride, unsigned *format) {
    if (!g_state.initialized) return false;
    if (fb) *fb = (const uint8_t *)g_state.front_fb;
    if (w) *w = g_state.width;
    if (h) *h = g_state.height;
    if (stride) *stride = g_state.stride_bytes;
    if (format) *format = SCREEN_FORMAT_RGB565;
    return true;
}

static bool jh7110_dc8200_is_double_buffered(void) {
    return true;
}

int jh7110_dc8200_term_start(void) {
    const hdmi_monitor_info_t *mon = jh7110_hdmi_get_monitor_info();
    hdmi_resolution_t res = mon ? mon->target_res : HDMI_RES_1920_1080P_60HZ;

    if (jh7110_dc8200_init(res) != 0) {
        return -1;
    }

    /* Allocate 1-bpp frame and dual shadows (one per buffer) for lcdterm */
    g_t1_bytes = (uint32_t)(g_state.width / 8u) * g_state.height;
    uint32_t pages = ((g_t1_bytes * 3u) + 4095u) / 4096u;

    uint8_t *mem = (uint8_t *)palloc_pages_bulk(pages);
    if (!mem) {
        printk("[DC8200] Failed to allocate memory for 1-bpp terminal frame\n");
        return -1;
    }
    memset(mem, 0, g_t1_bytes);
    g_t1 = mem;
    g_t1_pages = pages;
    g_t1_shadow[0] = mem + g_t1_bytes;
    g_t1_shadow[1] = mem + 2u * g_t1_bytes;
    memset(g_t1_shadow[0], 0, g_t1_bytes);
    memset(g_t1_shadow[1], 0, g_t1_bytes);
    g_force[0] = true;
    g_force[1] = true;
    __atomic_store_n(&g_t1_due[0], true, __ATOMIC_RELEASE);
    __atomic_store_n(&g_t1_due[1], true, __ATOMIC_RELEASE);

    dc8200_build_lut(0x0000, 0xFFFF); /* Black text on white background default */
    cursor_set_restore_cb(dc8200_cursor_restore);
    console_set_frame_lock(dc8200_frame_lock, dc8200_frame_unlock);

    /* Configure backend structure */
    memset(&g_backend, 0, sizeof(g_backend));
    g_backend.name = "JH7110-HDMI";
    g_backend.text_test_title = "StarFive VisionFive 2 HDMI Workstation";
    g_backend.fb = g_t1;
    g_backend.w = g_state.width;
    g_backend.h = g_state.height;
    g_backend.stride = g_state.width / 8u;
    g_backend.flush = jh7110_dc8200_term_flush;
    g_backend.sync_post = jh7110_dc8200_sync_post;
    g_backend.pointer = dc8200_pointer;
    g_backend.dpi = mon && mon->dpi ? mon->dpi : 96u;   /* the monitor's EDID size; 96 without one */
    g_backend.capture = jh7110_dc8200_capture;
    g_backend.is_double_buffered = jh7110_dc8200_is_double_buffered;

    if (lcdterm_init(&g_backend) != 0) {
        printk("[DC8200] lcdterm_init failed\n");
        return -1;
    }

    /* Synchronize both scanout buffers to identical initial clean state */
    g_state.back_idx = 0;
    g_state.back_fb = (uint16_t *)(uintptr_t)g_state.front_fb_pa;
    jh7110_dc8200_flush(0, g_state.height);

    g_state.back_idx = 1;
    g_state.back_fb = (uint16_t *)(uintptr_t)g_state.back_fb_pa;
    jh7110_dc8200_flush(0, g_state.height);

    printk("[DC8200] Workstation Desktop Online: %ux%u on HDMI\n", g_state.width, g_state.height);
    return 0;
}

static void dc8200_pacer_task(void *arg) {
    (void)arg;
    bool mouse_was = false;
    dc8200_smp_init();

    while (1) {
        /* Mode-aware frame pacer (~16 ms @ 60 Hz, ~20 ms @ 50 Hz) */
        uint32_t hz = g_state.refresh_hz ? g_state.refresh_hz : 60u;
        task_sleep_ms(1000u / hz);

        if (!g_dc_workers_init && smp_harts_online() >= 2u) {
            dc8200_smp_init();
        }

        /* Poll USB host controller and mouse */
        xhci_poll();

        /* The mouse's motion to the console's pointer (kernel/pointer.c:
         * speed, the screen's bounds); this task is its one caller here. */
        bool mouse_now = xhci_is_mouse_present();
        int mdx = 0, mdy = 0, mwheel = 0;
        uint8_t mbtn = 0;
        if (mouse_now && xhci_take_mouse(&mdx, &mdy, &mbtn, &mwheel)) pointer_relative(mdx, mdy, mbtn, mwheel);
        if (mouse_was && !mouse_now) {
            pointer_release();
            console_pointer_hide();
        }
        mouse_was = mouse_now;
        bool mouse_changed = __atomic_exchange_n(&g_cursor_moved, false, __ATOMIC_ACQ_REL);

        /* Hardware cursor updates in-place with zero Layer-0 redraw or page flip */
        if (mouse_changed && g_state.hw_cursor_active) {
            int ptr_x = 0, ptr_y = 0;
            bool ptr_shown = console_pointer_shown(&ptr_x, &ptr_y);
            ylock_acquire(&g_dc_lock);
            dc8200_hw_cursor_update_pos(ptr_shown, ptr_x, ptr_y);
            ylock_release(&g_dc_lock);
        }

        /* Redraw terminal dirty regions and synchronize back buffer */
        if (!lcdterm_is_animating()) {
            lcdterm_screen_flush();
            jh7110_dc8200_flush(0, g_state.height);

            if (g_term_dirty || (!g_state.hw_cursor_active && mouse_changed)) {
                jh7110_dc8200_flip();
                g_term_dirty = false;
            }
        }
    }
}

int jh7110_dc8200_term_task_start(void) {
    if (g_term_task_running) return 0;
    int pid = task_create("lcdflush", dc8200_pacer_task, NULL);
    if (pid < 0) return -1;
    g_term_task_running = true;
    return pid;
}

uint16_t *jh7110_dc8200_get_front_fb(void) {
    return g_state.front_fb;
}

uint16_t *jh7110_dc8200_get_back_fb(void) {
    return g_state.back_fb;
}

void jh7110_dc8200_get_res(unsigned *w, unsigned *h) {
    if (w) *w = g_state.width;
    if (h) *h = g_state.height;
}

const dc8200_state_t *jh7110_dc8200_get_state(void) {
    return &g_state;
}

int jh7110_dc8200_set_mode(hdmi_resolution_t res) {
    if (!g_state.initialized) return -1;
    ylock_acquire(&g_dc_lock);

    /* 1. Determine new dimensions and timing before tearing down old buffers */
    uint16_t h_active, h_total, h_sync_start, h_sync_end;
    uint16_t v_active, v_total, v_sync_start, v_sync_end;
    bool hsync_pos = true, vsync_pos = true;
    uint8_t refresh_hz = 60;
    dc8200_calc_timings(res, &h_active, &h_total, &h_sync_start, &h_sync_end,
                        &v_active, &v_total, &v_sync_start, &v_sync_end,
                        &hsync_pos, &vsync_pos, &refresh_hz);

    uint16_t new_stride_bytes = (uint16_t)(((h_active * 2u) + 127u) & ~127u);
    uint16_t new_stride_px = (uint16_t)(new_stride_bytes / 2u);
    uint32_t fb_bytes = (uint32_t)new_stride_bytes * v_active;
    uint32_t new_fb_pages = (fb_bytes + 4095u) / 4096u;
    uint32_t new_t1_bytes = (uint32_t)(h_active / 8u) * v_active;
    uint32_t new_t1_pages = ((new_t1_bytes * 3u) + 4095u) / 4096u;

    /* 2. Allocate new scanout and 1-bpp terminal buffers before stopping panel */
    void *p1 = palloc_pages_bulk(new_fb_pages);
    void *p2 = p1 ? palloc_pages_bulk(new_fb_pages) : NULL;
    uint8_t *tmem = (p1 && p2) ? (uint8_t *)palloc_pages_bulk(new_t1_pages) : NULL;
    if (!p1 || !p2 || !tmem) {
        if (p1) palloc_free(p1, new_fb_pages);
        if (p2) palloc_free(p2, new_fb_pages);
        if (tmem) palloc_free(tmem, new_t1_pages);
        ylock_release(&g_dc_lock);
        printk("[DC8200] Failed to allocate bulk pages for mode change\n");
        return -1;
    }

    /* 3. Disable HW overlay and stop DC8200 panel, then switch HDMI TX */
    dc8200_hw_overlay_disable();
    dc_write(DC_DISPLAY_PANEL_START, 0x00000000u);
    g_state.panel_started = false;

    if (jh7110_hdmi_set_mode(res) != 0) {
        dc_write(DC_DISPLAY_PANEL_START, 0x00000001u);
        g_state.panel_started = true;
        palloc_free(p1, new_fb_pages);
        palloc_free(p2, new_fb_pages);
        palloc_free(tmem, new_t1_pages);
        ylock_release(&g_dc_lock);
        return -1;
    }

    /* 4. Save old allocations to free after switching pointers */
    void *old_front = g_state.front_fb;
    void *old_back = g_state.back_fb;
    uint32_t old_fb_pages = g_fb_pages;
    uint8_t *old_t1 = g_t1;
    uint32_t old_t1_pages = g_t1_pages;

    g_state.width = h_active;
    g_state.height = v_active;
    g_state.stride_bytes = new_stride_bytes;
    g_state.stride_px = new_stride_px;
    g_state.refresh_hz = refresh_hz;
    g_state.active_res = res;

    g_state.front_fb_pa = (uint32_t)(uintptr_t)p1;
    g_state.back_fb_pa = (uint32_t)(uintptr_t)p2;
    g_state.front_idx = 0;
    g_state.back_idx = 1;
    g_state.front_fb = (uint16_t *)(uintptr_t)g_state.front_fb_pa;
    g_state.back_fb = (uint16_t *)(uintptr_t)g_state.back_fb_pa;
    g_fb_pages = new_fb_pages;

    memset(g_state.front_fb, 0xFF, fb_bytes);
    memset(g_state.back_fb, 0xFF, fb_bytes);
    jh7110_flush_l2_range(g_state.front_fb_pa, g_state.front_fb_pa + fb_bytes);
    jh7110_flush_l2_range(g_state.back_fb_pa, g_state.back_fb_pa + fb_bytes);

    /* 5. Reconfigure VTG and layer */
    dc_write(DC_DISPLAY_H, (uint32_t)h_active | ((uint32_t)h_total << 16));
    dc_write(DC_DISPLAY_H_SYNC, (uint32_t)h_sync_start | ((uint32_t)h_sync_end << 15) |
                                (1u << 30) | (hsync_pos ? 0u : (1u << 31)));
    dc_write(DC_DISPLAY_V, (uint32_t)v_active | ((uint32_t)v_total << 16));
    dc_write(DC_DISPLAY_V_SYNC, (uint32_t)v_sync_start | ((uint32_t)v_sync_end << 15) |
                                (1u << 30) | (vsync_pos ? 0u : (1u << 31)));

    dc_write(DC_FRAMEBUFFER_ADDRESS, g_state.front_fb_pa);
    dc_write(DC_FRAMEBUFFER_STRIDE, g_state.stride_bytes);
    dc_write(DC_FRAMEBUFFER_SIZE, (uint32_t)g_state.width | ((uint32_t)g_state.height << 15));
    dc_write(DC_FRAMEBUFFER_TOP_LEFT, 0u);
    dc_write(DC_FRAMEBUFFER_BOTTOM_RIGHT, (uint32_t)g_state.width | ((uint32_t)g_state.height << 15));

    /* 6. Install new 1-bpp text frame for lcdterm */
    g_t1_bytes = new_t1_bytes;
    g_t1_pages = new_t1_pages;
    memset(tmem, 0, g_t1_bytes);
    g_t1 = tmem;
    g_t1_shadow[0] = tmem + g_t1_bytes;
    g_t1_shadow[1] = tmem + 2u * g_t1_bytes;
    memset(g_t1_shadow[0], 0, g_t1_bytes);
    memset(g_t1_shadow[1], 0, g_t1_bytes);
    g_force[0] = true;
    g_force[1] = true;
    __atomic_store_n(&g_t1_due[0], true, __ATOMIC_RELEASE);
    __atomic_store_n(&g_t1_due[1], true, __ATOMIC_RELEASE);
    g_backend.fb = g_t1;
    g_backend.w = g_state.width;
    g_backend.h = g_state.height;
    g_backend.stride = g_state.width / 8u;
    (void)lcdterm_reinit(&g_backend);

    /* 7. Restart panel and reset per-buffer compositor state */
    dc_write(DC_DISPLAY_PANEL_START, 0x00000001u);
    g_state.panel_started = true;

    g_dirty_x0[0] = 0; g_dirty_x1[0] = g_state.width;
    g_dirty_x0[1] = 0; g_dirty_x1[1] = g_state.width;
    g_dirty_y0[0] = 0; g_dirty_y1[0] = g_state.height;
    g_dirty_y0[1] = 0; g_dirty_y1[1] = g_state.height;
    g_srf_nr[0] = 0; g_srf_nr[1] = 0;
    g_c565_nc[0] = 0; g_c565_nc[1] = 0;
    g_ov_on[0] = false; g_ov_on[1] = false;
    g_cursor_last_x = -1;
    g_cursor_last_y = -1;

    /* 8. Free previous buffers */
    if (old_front && old_fb_pages) palloc_free(old_front, old_fb_pages);
    if (old_back && old_fb_pages) palloc_free(old_back, old_fb_pages);
    if (old_t1 && old_t1_pages) palloc_free(old_t1, old_t1_pages);

    ylock_release(&g_dc_lock);

    {
        int ptr_x = 0, ptr_y = 0;
        bool ptr_shown = console_pointer_shown(&ptr_x, &ptr_y);
        ylock_acquire(&g_dc_lock);
        dc8200_hw_cursor_update_pos(ptr_shown, ptr_x, ptr_y);
        ylock_release(&g_dc_lock);
    }

    printk("[DC8200] Display mode switched to %s (%ux%u @ %u Hz, stride %u B)\n",
           jh7110_hdmi_mode_name(res), g_state.width, g_state.height, g_state.refresh_hz, g_state.stride_bytes);
    jh7110_dc8200_repaint();
    return 0;
}

void jh7110_dc8200_cmd_status(void) {
    ylock_acquire(&g_dc_lock);
    dc8200_state_t st = g_state;
    uint16_t fg = g_fg, bg = g_bg;
    bool ov_on = g_ov_hw_on;
    int workers = g_dc_workers_active;
    ylock_release(&g_dc_lock);

    uint32_t loc = dc_read(DC_DISPLAY_CURRENT_LOCATION);

    cprintf("VeriSilicon DC8200 Display Controller (0x%lx):\n", DC8200_BASE_ADDR);
    cprintf("  Driver State:     %s (Panel %s)\n",
            st.initialized ? "ONLINE" : "OFFLINE",
            st.panel_started ? "RUNNING" : "STOPPED");
    cprintf("  Hardware Rev:     0x%04x (CID: 0x%04x)\n", st.revision, st.chip_cid);
    cprintf("  Active Scanout:   %ux%u @ %u Hz (RGB565, stride %u B)\n",
            st.width, st.height, st.refresh_hz ? st.refresh_hz : 60u, st.stride_bytes);
    cprintf("  Colours:          fg 0x%04x bg 0x%04x\n", (unsigned)fg, (unsigned)bg);
    cprintf("  Front Buffer PA:  0x%08x (VA: 0x%lx, Slot %u)\n",
            st.front_fb_pa, (unsigned long)(uintptr_t)st.front_fb, st.front_idx);
    cprintf("  Back Buffer PA:   0x%08x (VA: 0x%lx, Slot %u)\n",
            st.back_fb_pa, (unsigned long)(uintptr_t)st.back_fb, st.back_idx);
    cprintf("  Current Scanline: Y=%u, X=%u (reg 0x%08x)\n",
            (unsigned)(loc >> 16), (unsigned)(loc & 0xFFFF), (unsigned)loc);
    cprintf("  Hardware Cursor:  %s (%u updates)\n",
            st.hw_cursor_active ? "Plane 0 (32x32 ARGB8888)" : "Software fallback",
            st.hw_cursor_updates);
    cprintf("  Hardware Overlay: %s\n",
            st.hw_overlay_ready ? (ov_on ? "Plane 0 (0x1540, ACTIVE)" : "Plane 0 (0x1540, IDLE)")
                                : "Software fallback");
    cprintf("  Performance:      %u frames flipped, %u VSYNC pulses (%u SMP workers)\n",
            st.frames_flipped, st.vsync_count, (unsigned)workers);
}

void jh7110_dc8200_set_colours(uint16_t ink, uint16_t paper) {
    if (!g_state.initialized || !g_t1) return;
    ylock_acquire(&g_dc_lock);
    dc8200_build_lut(ink, paper);
    ylock_release(&g_dc_lock);
    jh7110_dc8200_repaint();                             /* both buffers, in the new colours */
}

void jh7110_dc8200_repaint(void) {
    if (!g_state.initialized || !g_t1 || !g_t1_shadow[0] || !g_t1_shadow[1]) return;
    ylock_acquire(&g_dc_lock);
    g_force[0] = true;
    g_force[1] = true;
    __atomic_store_n(&g_t1_due[0], true, __ATOMIC_RELEASE);
    __atomic_store_n(&g_t1_due[1], true, __ATOMIC_RELEASE);
    ylock_release(&g_dc_lock);

    /* Flush and flip both buffers so neither has stale data */
    jh7110_dc8200_flush(0, g_state.height);
    jh7110_dc8200_flip();
    jh7110_dc8200_flush(0, g_state.height);
    jh7110_dc8200_flip();
}

void jh7110_dc8200_cmd_test(void) {
    cprintf("DC8200: Rendering 8-color SMPTE test bars to HDMI display...\n");
    jh7110_dc8200_test_pattern();
    cprintf("DC8200: Test pattern presented. Restoring terminal in 3 seconds...\n");
    time_delay_us(3000000);
    jh7110_dc8200_repaint();
    cprintf("DC8200: Terminal restored.\n");
}

void jh7110_dc8200_cmd_bench(void) {
    if (!g_state.initialized) {
        cprintf("display: not initialized\n");
        return;
    }
    cprintf("DC8200 Graphics Pipeline Benchmark (%ux%u RGB565):\n", g_state.width, g_state.height);
    uint32_t fb_bytes = (uint32_t)g_state.stride_bytes * g_state.height;

    /* 1. L2 Cache Flush Benchmark */
    uint64_t t0 = time_get_us();
    const int flush_iters = 20;
    for (int i = 0; i < flush_iters; i++) {
        jh7110_flush_l2_range(g_state.back_fb_pa, g_state.back_fb_pa + fb_bytes);
    }
    uint64_t t1 = time_get_us();
    uint64_t flush_us_per_frame = (t1 - t0) / (uint64_t)flush_iters;
    uint64_t flush_mb_s = (flush_us_per_frame > 0) ? (((uint64_t)fb_bytes * 1000000ULL) / (flush_us_per_frame * 1024ULL * 1024ULL)) : 0;
    cprintf("  L2 Cache Flush:   %lu us/frame (%lu MB/s, %u KB buffer)\n",
            (unsigned long)flush_us_per_frame, (unsigned long)flush_mb_s, fb_bytes / 1024u);

    /* 2. 1-bpp to RGB565 LUT Scanline Conversion Benchmark */
    t0 = time_get_us();
    const int conv_iters = 20;
    for (int it = 0; it < conv_iters; it++) {
        unsigned bytes_per_row = g_state.width / 8u;
        uint16_t *dst = g_state.back_fb;
        const uint8_t *src = g_t1;
        for (unsigned y = 0; y < g_state.height; y++) {
            const uint8_t *src_row = &src[y * bytes_per_row];
            uint16_t *dst_row = &dst[y * g_state.stride_px];
            for (unsigned b = 0; b < bytes_per_row; b++) {
                uint8_t val = src_row[b];
                const uint16_t *lut = g_lut565[val];
                uint64_t *d64 = (uint64_t *)(dst_row + b * 8);
                const uint64_t *s64 = (const uint64_t *)lut;
                d64[0] = s64[0];
                d64[1] = s64[1];
            }
        }
    }
    t1 = time_get_us();
    uint64_t conv_us_per_frame = (t1 - t0) / (uint64_t)conv_iters;
    uint64_t conv_mb_s = (conv_us_per_frame > 0) ? (((uint64_t)fb_bytes * 1000000ULL) / (conv_us_per_frame * 1024ULL * 1024ULL)) : 0;
    cprintf("  LUT Conversion:   %lu us/frame (%lu MB/s)\n",
            (unsigned long)conv_us_per_frame, (unsigned long)conv_mb_s);

    /* 3. 4-Core SMP Parallel L2 Flush & LUT Conversion Benchmark */
    dc8200_smp_init();
    ylock_acquire(&g_dc_lock);
    int smp_cores = g_dc_workers_active + 1;
    t0 = time_get_us();
    for (int i = 0; i < flush_iters; i++) {
        dc8200_smp_flush_l2(g_state.back_fb_pa, g_state.back_fb_pa + fb_bytes);
    }
    t1 = time_get_us();
    uint64_t smp_flush_us = (t1 - t0) / (uint64_t)flush_iters;

    t0 = time_get_us();
    for (int it = 0; it < conv_iters; it++) {
        dc8200_smp_convert(g_t1, g_t1_shadow[g_state.back_idx], g_state.back_fb,
                           g_state.width / 8u, g_state.stride_px, 0, g_state.height);
    }
    t1 = time_get_us();
    uint64_t smp_conv_us = (t1 - t0) / (uint64_t)conv_iters;
    ylock_release(&g_dc_lock);

    /* 4. Combined Frame Throughput (1-Core vs SMP) */
    uint64_t total_us = flush_us_per_frame + conv_us_per_frame;
    uint64_t max_fps = 1000000ULL / (total_us > 0 ? total_us : 1);
    uint64_t smp_total_us = smp_flush_us + smp_conv_us;
    uint64_t smp_fps = 1000000ULL / (smp_total_us > 0 ? smp_total_us : 1);
    uint32_t hz = g_state.refresh_hz ? g_state.refresh_hz : 60u;
    uint32_t budget_us = 1000000u / hz;
    cprintf("  SMP (%d-core) Flush:%lu us/frame, LUT: %lu us/frame\n",
            smp_cores, (unsigned long)smp_flush_us, (unsigned long)smp_conv_us);
    cprintf("  Max Render Rate:  %lu FPS (1-core: %lu us) | %lu FPS (%d-core SMP: %lu us, %uHz limit: %u us)\n",
            (unsigned long)max_fps, (unsigned long)total_us,
            (unsigned long)smp_fps, smp_cores, (unsigned long)smp_total_us, hz, budget_us);
}
