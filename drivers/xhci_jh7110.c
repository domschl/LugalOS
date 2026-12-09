/*
 * LugalOS Hardware Driver: VIA Labs VL805 USB 3.0 xHCI Host Controller
 *
 * Drives the onboard VIA VL805-Q6 xHCI 1.0 controller on the StarFive
 * VisionFive 2 v1.3B, connected via PCIe Port 0 (Bus 01:00.0, 1106:3483).
 *
 * Implements Host Controller reset, BIOS/OS handoff, DCBAA and Command/Event
 * ring initialization, Root Hub port power and status monitoring for the
 * four USB Type-A ports (J11, J12), USB 2.0 Hub class support, device slot
 * allocation, USB address assignment, descriptor fetching, and USB HID
 * boot keyboard and mouse driver integration.
 */

#include "drivers/xhci.h"
#include "drivers/pcie_jh7110.h"
#include "drivers/usbkbd.h"
#include "kernel/printk.h"
#include "kernel/console.h"
#include "kernel/cursor.h"
#include "kernel/event.h"
#include "kernel/time.h"
#include "kernel/lock.h"
#include <string.h>

#define REG8(addr)  (*(volatile uint8_t  *)(uintptr_t)(addr))
#define REG16(addr) (*(volatile uint16_t *)(uintptr_t)(addr))
#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#define REG64(addr) (*(volatile uint64_t *)(uintptr_t)(addr))

#include "arch/jh7110_cache.h"

static inline void xhci_flush_l2_range(uintptr_t pa_start, uintptr_t pa_end) {
    jh7110_flush_l2_range(pa_start, pa_end);
}

#define XHCI_MAX_SLOTS      32u
#define XHCI_CMD_RING_SIZE  64u
#define XHCI_EVENT_RING_SZ  64u
#define XHCI_EP_RING_SIZE   32u
#define XHCI_MAX_SCRATCHPAD 32u
#define KBD_QUEUE_SIZE      64u
#define XHCI_MAX_KBDS       4u
#define XHCI_MAX_MICE       4u

/* Static DMA Ring Buffers and Contexts (aligned in .bss) */
/* guarded by: g_xhci_lock for controller DMA and register access */
static uint64_t          g_dcbaa[XHCI_MAX_SLOTS + 1] __attribute__((aligned(64)));
/* guarded by: g_xhci_lock */
static xhci_trb_t        g_cmd_ring[XHCI_CMD_RING_SIZE] __attribute__((aligned(64)));
/* guarded by: g_xhci_lock */
static xhci_trb_t        g_event_ring[XHCI_EVENT_RING_SZ] __attribute__((aligned(64)));
/* guarded by: g_xhci_lock */
static xhci_erst_entry_t g_erst[1] __attribute__((aligned(64)));
/* guarded by: g_xhci_lock */
static uint64_t          g_scratchpad_ptrs[XHCI_MAX_SCRATCHPAD] __attribute__((aligned(64)));
/* guarded by: g_xhci_lock */
static uint8_t           g_scratchpad_pages[XHCI_MAX_SCRATCHPAD][4096] __attribute__((aligned(4096)));

/* EP0 Transfer Rings per slot */
/* guarded by: g_xhci_lock */
static xhci_trb_t        g_ep0_ring[XHCI_MAX_SLOTS + 1][XHCI_EP_RING_SIZE] __attribute__((aligned(64)));
/* guarded by: g_xhci_lock */
static uint8_t           g_ep0_cycle[XHCI_MAX_SLOTS + 1];
/* guarded by: g_xhci_lock */
static uint8_t           g_ep0_enqueue[XHCI_MAX_SLOTS + 1];

/* Dedicated Transfer Rings and state for HID Keyboards and Mice */
typedef struct {
    xhci_trb_t     ep_ring[XHCI_EP_RING_SIZE] __attribute__((aligned(64)));
    uint8_t        report_buf[64] __attribute__((aligned(64)));
    bool           active;
    uint8_t        slot_id;
    uint8_t        dci;
    uint8_t        iface;
    uint8_t        cycle;
    uint8_t        enqueue;
    uint8_t        err_count;
    uint16_t       mps;
    uint8_t        prev_report[8];
    usbkbd_xlate_t xl;
} xhci_kbd_t;

typedef struct {
    xhci_trb_t        ep_ring[XHCI_EP_RING_SIZE] __attribute__((aligned(64)));
    uint8_t           report_buf[64] __attribute__((aligned(64)));
    bool              active;
    uint8_t           slot_id;
    uint8_t           dci;
    uint8_t           iface;
    uint8_t           cycle;
    uint8_t           enqueue;
    uint8_t           err_count;
    uint16_t          mps;
    usbmouse_layout_t layout;
    uint8_t           buttons;
} xhci_mouse_t;

/* guarded by: g_xhci_lock */
static xhci_kbd_t        g_kbds[XHCI_MAX_KBDS];
/* guarded by: g_xhci_lock */
static uint8_t           g_kbd_queue[KBD_QUEUE_SIZE];
/* guarded by: g_xhci_lock */
static uint32_t          g_kbd_head = 0;
/* guarded by: g_xhci_lock */
static uint32_t          g_kbd_tail = 0;
/* guarded by: g_xhci_lock */
static bool              g_kbd_online = false;

/* Raw USB HID key-event ring for arcade games (exact make/break without VT100 repeat) */
#define KBD_RAW_RING_SIZE 32u
/* accepted: toggled by active game session, read by xhci_poll / xhci_kbd_pump */
static volatile bool     g_kbd_raw_mode = false;
/* accepted: SPSC ring written under g_xhci_lock, read by active game task */
static uint32_t          g_kbd_raw_ring[KBD_RAW_RING_SIZE];
/* accepted: atomic SPSC ring indices */
static volatile uint32_t g_kbd_raw_head = 0;
static volatile uint32_t g_kbd_raw_tail = 0;

/* guarded by: g_xhci_lock */
static xhci_mouse_t      g_mice[XHCI_MAX_MICE];
/* guarded by: g_xhci_lock */
static int               g_mouse_x = 512;
/* guarded by: g_xhci_lock */
static int               g_mouse_y = 300;
/* guarded by: g_xhci_lock */
static uint8_t           g_mouse_buttons = 0;
/* guarded by: g_xhci_lock */
static int               g_mouse_wheel = 0;
/* guarded by: g_xhci_lock */
static uint32_t          g_mouse_last_ms = 0;
/* The motion since xhci_take_mouse() last took it. guarded by: g_xhci_lock */
static int               g_mouse_pdx, g_mouse_pdy, g_mouse_pwheel;
static bool              g_mouse_pchanged;      /* guarded by: g_xhci_lock */
/* guarded by: g_xhci_lock */
static bool              g_mouse_online = false;
/* A report descriptor read at setup. guarded by: g_xhci_lock */
static uint8_t           g_rdesc_buf[256] __attribute__((aligned(64)));

static uint32_t kbd_xfer_len(uint16_t mps) {
    uint32_t n = mps ? mps : 8u;
    return n > 64u ? 64u : n;
}

/* The bytes one mouse transfer asks for: its packet, at most the buffer. */
static uint32_t mouse_xfer_len(uint16_t mps) {
    uint32_t n = mps ? mps : 4u;
    return n > 64u ? 64u : n;
}

/* Device and Input Contexts (2048 bytes per slot, enough for 64-byte context size) */
/* guarded by: g_xhci_lock */
static uint8_t           g_dev_ctx[XHCI_MAX_SLOTS + 1][2048] __attribute__((aligned(64)));
/* guarded by: g_xhci_lock */
static uint8_t           g_input_ctx[2048] __attribute__((aligned(64)));

/* Scratch DMA buffer for Control transfers */
/* guarded by: g_xhci_lock */
static uint8_t           g_ctrl_buf[1024] __attribute__((aligned(64)));

/* Controller State */
/* guarded by: g_xhci_lock for hardware state and port updates */
static ylock_t           g_xhci_lock;
/* guarded by: g_xhci_lock */
static uintptr_t         g_xhci_bar0 = 0;
/* guarded by: g_xhci_lock */
static uintptr_t         g_xhci_op_base = 0;
/* guarded by: g_xhci_lock */
static uintptr_t         g_xhci_rt_base = 0;
/* guarded by: g_xhci_lock */
static uintptr_t         g_xhci_db_base = 0;
/* guarded by: g_xhci_lock */
static uint16_t          g_hci_version = 0;
/* guarded by: g_xhci_lock */
static uint8_t           g_max_slots = 0;
/* guarded by: g_xhci_lock */
static uint8_t           g_max_ports = 0;
/* guarded by: g_xhci_lock */
static uint16_t          g_max_scratchpad = 0;
/* guarded by: g_xhci_lock */
static uint8_t           g_context_size = 32; /* 32 or 64 bytes */
/* guarded by: g_xhci_lock */
static uint8_t           g_cmd_enqueue = 0;
/* guarded by: g_xhci_lock */
static uint8_t           g_cmd_cycle = 1;
/* guarded by: g_xhci_lock */
static uint8_t           g_event_dequeue = 0;
/* guarded by: g_xhci_lock */
static uint8_t           g_event_cycle = 1;
/* guarded by: g_xhci_lock */
static bool              g_xhci_present = false;

/* Enumerated Devices (1..XHCI_MAX_SLOTS) */
/* guarded by: g_xhci_lock */
static xhci_device_t     g_devices[XHCI_MAX_SLOTS + 1];
/* guarded by: g_xhci_lock */
static uint32_t          g_hub_backoff_until[XHCI_MAX_SLOTS + 1];
/* guarded by: g_xhci_lock */
static uint8_t           g_port_retries[XHCI_MAX_SLOTS + 1][16];

/* Forward declarations */
static int xhci_submit_cmd(xhci_trb_t *cmd, xhci_trb_t *out_event);
static int xhci_setup_device(uint8_t slot_id, uint8_t root_port, uint8_t parent_hub_slot,
                             uint8_t parent_hub_port, uint8_t speed);
static void xhci_enumerate_hub(uint8_t hub_slot, uint8_t root_port);
static int xhci_control_transfer(uint8_t slot_id, uint8_t bmRequestType, uint8_t bRequest,
                                 uint16_t wValue, uint16_t wIndex, uint16_t wLength,
                                 void *data, bool in_direction);
static void xhci_teardown_device(uint8_t slot_id);
static void xhci_poll_hubs(void);
static void xhci_handle_root_port_change(uint8_t root_port);
static int xhci_enumerate_port(uint8_t port_num);

static inline void ring_doorbell(uint32_t target, uint32_t slot) {
    REG32(g_xhci_db_base + slot * 4u) = target;
}

static void xhci_reset_ep(uint8_t slot_id, uint8_t dci, uintptr_t deq_pa, uint8_t dcs) {
    xhci_trb_t cmd, ev;
    memset(&cmd, 0, sizeof(cmd));
    cmd.control = (XHCI_TRB_RESET_EP << 10) | ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16);
    (void)xhci_submit_cmd(&cmd, &ev);

    memset(&cmd, 0, sizeof(cmd));
    cmd.parameter = deq_pa | (uint64_t)(dcs & 1u);
    cmd.control = (XHCI_TRB_SET_TR_DEQ << 10) | ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16);
    (void)xhci_submit_cmd(&cmd, &ev);
}

static void xhci_queue_intr_trb(xhci_trb_t *ring, uint8_t *enqueue, uint8_t *cycle,
                                uint8_t *buf, uint32_t len, uint8_t slot_id, uint8_t dci) {
    uint8_t qidx = *enqueue;
    uint8_t cyc = *cycle;
    memset(buf, 0, 64);
    xhci_flush_l2_range((uintptr_t)buf, (uintptr_t)buf + 64);

    ring[qidx].parameter = (uintptr_t)buf;
    ring[qidx].status = len;
    ring[qidx].control = (XHCI_TRB_NORMAL << 10) | (1u << 5) | cyc;
    xhci_flush_l2_range((uintptr_t)&ring[qidx], (uintptr_t)(&ring[qidx] + 1));

    qidx++;
    if (qidx == XHCI_EP_RING_SIZE - 1u) {
        ring[qidx].parameter = (uintptr_t)&ring[0];
        ring[qidx].status = 0;
        ring[qidx].control = (XHCI_TRB_LINK << 10) | (1u << 1) | cyc;
        xhci_flush_l2_range((uintptr_t)&ring[qidx], (uintptr_t)(&ring[qidx] + 1));
        qidx = 0;
        *cycle ^= 1u;
    }
    *enqueue = qidx;
    ring_doorbell(dci, slot_id);
}

static void xhci_process_transfer_event(uint8_t slot_id, uint8_t dci, uint8_t cc, uint32_t residual) {
    if (slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return;
    xhci_device_t *dev = &g_devices[slot_id];
    if (!dev->present) return;

    xhci_kbd_t *kbd = NULL;
    for (uint32_t i = 0; i < XHCI_MAX_KBDS; i++) {
        if (g_kbds[i].active && g_kbds[i].slot_id == slot_id && g_kbds[i].dci == dci) {
            kbd = &g_kbds[i];
            break;
        }
    }
    if (kbd) {
        if (cc != 1u && cc != 13u) {
            if (kbd->err_count < 3u && (cc == 6u || cc == 3u || cc == 4u)) {
                kbd->err_count++;
                uintptr_t deq = (uintptr_t)&kbd->ep_ring[kbd->enqueue];
                xhci_reset_ep(slot_id, dci, deq, kbd->cycle);
                xhci_queue_intr_trb(kbd->ep_ring, &kbd->enqueue, &kbd->cycle,
                                    kbd->report_buf, kbd_xfer_len(kbd->mps), slot_id, dci);
            }
            return;
        }
        kbd->err_count = 0;
        uint32_t asked = kbd_xfer_len(kbd->mps);
        uint32_t got = (residual < asked) ? (asked - residual) : 0u;
        xhci_flush_l2_range((uintptr_t)kbd->report_buf, (uintptr_t)kbd->report_buf + 64);

        if (got >= 8u || (got > 0 && residual == 0)) {
            uint32_t ev_list[16];
            int m = usbkbd_diff(kbd->prev_report, kbd->report_buf, ev_list, 16);
            if (m > 0) {
                uint32_t now = (uint32_t)time_get_ms();
                bool raw = __atomic_load_n(&g_kbd_raw_mode, __ATOMIC_ACQUIRE);
                for (int i = 0; i < m; i++) {
                    uint8_t out[16];
                    uint32_t n = usbkbd_translate(&kbd->xl, ev_list[i], now, out);
                    if (raw) {
                        uint32_t rh = g_kbd_raw_head;
                        uint32_t rt = __atomic_load_n(&g_kbd_raw_tail, __ATOMIC_ACQUIRE);
                        if (rh - rt < KBD_RAW_RING_SIZE) {
                            g_kbd_raw_ring[rh % KBD_RAW_RING_SIZE] = ev_list[i];
                            __atomic_store_n(&g_kbd_raw_head, rh + 1u, __ATOMIC_RELEASE);
                        }
                    } else {
                        for (uint32_t j = 0; j < n; j++) {
                            if (g_kbd_head - g_kbd_tail < KBD_QUEUE_SIZE) {
                                g_kbd_queue[g_kbd_head % KBD_QUEUE_SIZE] = out[j];
                                g_kbd_head++;
                            }
                        }
                    }
                    if (kbd->xl.hotkey) {
                        console_hotkey(kbd->xl.hotkey);
                        kbd->xl.hotkey = 0;
                    }
                }
                memcpy(kbd->prev_report, kbd->report_buf, 8);
            }
        }
        xhci_queue_intr_trb(kbd->ep_ring, &kbd->enqueue, &kbd->cycle,
                            kbd->report_buf, asked, slot_id, dci);
        return;
    }

    xhci_mouse_t *mouse = NULL;
    for (uint32_t i = 0; i < XHCI_MAX_MICE; i++) {
        if (g_mice[i].active && g_mice[i].slot_id == slot_id && g_mice[i].dci == dci) {
            mouse = &g_mice[i];
            break;
        }
    }
    if (mouse) {
        if (cc != 1u && cc != 13u) {
            if (mouse->err_count < 3u && (cc == 6u || cc == 3u || cc == 4u)) {
                mouse->err_count++;
                uintptr_t deq = (uintptr_t)&mouse->ep_ring[mouse->enqueue];
                xhci_reset_ep(slot_id, dci, deq, mouse->cycle);
                xhci_queue_intr_trb(mouse->ep_ring, &mouse->enqueue, &mouse->cycle,
                                    mouse->report_buf, mouse_xfer_len(mouse->mps), slot_id, dci);
            }
            return;
        }
        mouse->err_count = 0;
        xhci_flush_l2_range((uintptr_t)mouse->report_buf, (uintptr_t)mouse->report_buf + 64);
        uint32_t asked = mouse_xfer_len(mouse->mps);
        uint32_t got = residual < asked ? asked - residual : 0;
        usbmouse_ev_t mev;
        if (!usbmouse_decode(&mouse->layout, mouse->report_buf, got, &mev))
            mev = (usbmouse_ev_t){ 0, 0, 0, mouse->buttons };
        mouse->buttons = mev.buttons;

        uint8_t buttons = 0;
        for (uint32_t i = 0; i < XHCI_MAX_MICE; i++) {
            if (g_mice[i].active) buttons |= g_mice[i].buttons;
        }
        int dx = mev.dx, dy = mev.dy, wheel = mev.wheel;

        g_mouse_pdx += dx;
        g_mouse_pdy += dy;
        g_mouse_pwheel += wheel;
        if (dx || dy || wheel || buttons != g_mouse_buttons) g_mouse_pchanged = true;
        g_mouse_x += dx;
        g_mouse_y += dy;
        if (g_mouse_x < 0) g_mouse_x = 0;
        if (g_mouse_x > 3439) g_mouse_x = 3439;
        if (g_mouse_y < 0) g_mouse_y = 0;
        if (g_mouse_y > 1439) g_mouse_y = 1439;
        g_mouse_buttons = buttons;
        g_mouse_wheel += wheel;
        g_mouse_last_ms = (uint32_t)time_get_ms();

        xhci_queue_intr_trb(mouse->ep_ring, &mouse->enqueue, &mouse->cycle,
                            mouse->report_buf, asked, slot_id, dci);
    }
}

static int xhci_wait_event(uint8_t trb_type, xhci_trb_t *out_trb, uint32_t timeout_ms) {
    uint64_t deadline = time_get_us() + (uint64_t)timeout_ms * 1000ULL;
    do {
        volatile xhci_trb_t *trb = &g_event_ring[g_event_dequeue];
        xhci_flush_l2_range((uintptr_t)trb, (uintptr_t)(trb + 1));

        uint8_t cycle = trb->control & 1u;
        if (cycle == g_event_cycle) {
            uint8_t type = (trb->control >> 10) & 0x3Fu;
            uint8_t slot = (trb->control >> 24) & 0xFFu;
            uint8_t dci  = (trb->control >> 16) & 0x1Fu;
            uint8_t cc   = (trb->status >> 24) & 0xFFu;
            uint32_t residual = trb->status & 0xFFFFFFu;   /* a transfer event's bytes not moved */

            /* Advance dequeue pointer */
            g_event_dequeue++;
            if (g_event_dequeue == XHCI_EVENT_RING_SZ) {
                g_event_dequeue = 0;
                g_event_cycle ^= 1u;
            }

            /* Update ERDP in Runtime register */
            uintptr_t erdp = (uintptr_t)&g_event_ring[g_event_dequeue] | (1u << 3); /* EHB = 1 */
            REG32(g_xhci_rt_base + 0x20 + 0x18) = (uint32_t)erdp;
            REG32(g_xhci_rt_base + 0x20 + 0x1C) = (uint32_t)(erdp >> 32);

            /* If it's a Transfer Event on an Interrupt Endpoint (DCI > 1), handle it */
            if (type == XHCI_TRB_TRANSFER_EVENT && dci > 1) {
                xhci_process_transfer_event(slot, dci, cc, residual);
                if (trb_type == XHCI_TRB_TRANSFER_EVENT && out_trb) {
                    /* Control transfer caller only wants DCI 1 */
                    continue;
                }
            }

            if (trb_type == 0 || type == trb_type) {
                if (out_trb) {
                    memcpy(out_trb, (const void *)trb, sizeof(xhci_trb_t));
                }
                return 0;
            }
        }
        if (timeout_ms > 0) {
            time_delay_us(10);
        }
    } while (time_get_us() < deadline);

    return -1;
}

static int xhci_submit_cmd(xhci_trb_t *cmd, xhci_trb_t *out_event) {
    uint8_t idx = g_cmd_enqueue;
    uint32_t ctrl = (cmd->control & ~1u) | g_cmd_cycle;

    g_cmd_ring[idx].parameter = cmd->parameter;
    g_cmd_ring[idx].status = cmd->status;
    g_cmd_ring[idx].control = ctrl;

    xhci_flush_l2_range((uintptr_t)&g_cmd_ring[idx], (uintptr_t)(&g_cmd_ring[idx] + 1));

    idx++;
    if (idx == XHCI_CMD_RING_SIZE - 1u) {
        /* Last entry is Link TRB */
        g_cmd_ring[idx].control = (XHCI_TRB_LINK << 10) | (1u << 1) | g_cmd_cycle; /* TC=1 */
        xhci_flush_l2_range((uintptr_t)&g_cmd_ring[idx], (uintptr_t)(&g_cmd_ring[idx] + 1));
        idx = 0;
        g_cmd_cycle ^= 1u;
    }
    g_cmd_enqueue = idx;

    /* Ring Host Controller Doorbell */
    ring_doorbell(0, 0);

    /* Wait for Command Completion Event */
    return xhci_wait_event(XHCI_TRB_CMD_COMPLETION, out_event, 1000);
}

/* Perform standard USB control transfer on Endpoint 0 of a given slot */
static void xhci_ep0_push_trb(uint8_t slot_id, uint64_t param, uint32_t status, uint32_t control) {
    uint8_t idx = g_ep0_enqueue[slot_id];
    uint8_t cycle = g_ep0_cycle[slot_id];

    g_ep0_ring[slot_id][idx].parameter = param;
    g_ep0_ring[slot_id][idx].status = status;
    g_ep0_ring[slot_id][idx].control = control | cycle;
    xhci_flush_l2_range((uintptr_t)&g_ep0_ring[slot_id][idx], (uintptr_t)(&g_ep0_ring[slot_id][idx] + 1));

    idx++;
    if (idx == XHCI_EP_RING_SIZE - 1u) {
        /* Link TRB to chain back to index 0 with Toggle Cycle */
        g_ep0_ring[slot_id][idx].parameter = (uintptr_t)&g_ep0_ring[slot_id][0];
        g_ep0_ring[slot_id][idx].status = 0;
        g_ep0_ring[slot_id][idx].control = (XHCI_TRB_LINK << 10) | (1u << 1) | cycle; /* TC=1 */
        xhci_flush_l2_range((uintptr_t)&g_ep0_ring[slot_id][idx], (uintptr_t)(&g_ep0_ring[slot_id][idx] + 1));
        idx = 0;
        cycle ^= 1u;
    }

    g_ep0_enqueue[slot_id] = idx;
    g_ep0_cycle[slot_id] = cycle;
}

static int xhci_control_transfer(uint8_t slot_id, uint8_t bmRequestType, uint8_t bRequest,
                                 uint16_t wValue, uint16_t wIndex, uint16_t wLength,
                                 void *data, bool in_direction) {
    if (slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return -1;

    /* 1. Setup Stage TRB */
    uint64_t setup_param = (uint64_t)bmRequestType |
                           ((uint64_t)bRequest << 8) |
                           ((uint64_t)wValue << 16) |
                           ((uint64_t)wIndex << 32) |
                           ((uint64_t)wLength << 48);

    uint32_t trt = (wLength == 0) ? 0 : (in_direction ? 3u : 2u); /* TRT: 0=No Data, 2=Out, 3=In */
    xhci_ep0_push_trb(slot_id, setup_param, 8u, (XHCI_TRB_SETUP << 10) | (1u << 6) | (trt << 16)); /* IDT=1 */

    /* 2. Data Stage TRB (if wLength > 0) */
    if (wLength > 0 && data) {
        if (!in_direction) {
            memcpy(g_ctrl_buf, data, wLength);
        }
        xhci_flush_l2_range((uintptr_t)g_ctrl_buf, (uintptr_t)g_ctrl_buf + wLength);

        xhci_ep0_push_trb(slot_id, (uintptr_t)g_ctrl_buf, wLength,
                          (XHCI_TRB_DATA << 10) | (in_direction ? (1u << 16) : 0));
    }

    /* 3. Status Stage TRB */
    uint32_t status_dir = (wLength == 0 || !in_direction) ? (1u << 16) : 0;
    xhci_ep0_push_trb(slot_id, 0, 0, (XHCI_TRB_STATUS << 10) | (1u << 5) | status_dir); /* IOC=1 */

    /* Ring Doorbell for Slot ID, Endpoint 1 (DCI 1 = Control EP0) */
    ring_doorbell(1, slot_id);

    /* Wait for Transfer Event */
    xhci_trb_t ev;
    if (xhci_wait_event(XHCI_TRB_TRANSFER_EVENT, &ev, 150) != 0) {
        return -1;
    }

    uint8_t completion_code = (ev.status >> 24) & 0xFFu;
    if (completion_code != 1u && completion_code != 13u) { /* 1 = Success, 13 = Short Packet */
        if (completion_code == 6u) { /* Stall Error: reset EP0 and advance dequeue past stalled TRB */
            uintptr_t deq = (uintptr_t)&g_ep0_ring[slot_id][g_ep0_enqueue[slot_id]];
            xhci_reset_ep(slot_id, 1u, deq, g_ep0_cycle[slot_id]);
        }
        return -1;
    }

    if (wLength > 0 && data && in_direction) {
        xhci_flush_l2_range((uintptr_t)g_ctrl_buf, (uintptr_t)g_ctrl_buf + wLength);
        memcpy(data, g_ctrl_buf, wLength);
    }

    return 0;
}



static void xhci_compute_routing(uint8_t parent_hub_slot, uint8_t parent_hub_port,
                                 uint8_t speed, uint32_t *out_route, uint8_t *out_tier,
                                 uint8_t *out_tt_hub, uint8_t *out_tt_port) {
    if (parent_hub_slot == 0 || parent_hub_slot > XHCI_MAX_SLOTS ||
        !g_devices[parent_hub_slot].present) {
        *out_route = 0;
        *out_tier = 0;
        *out_tt_hub = 0;
        *out_tt_port = 0;
        return;
    }
    const xhci_device_t *p = &g_devices[parent_hub_slot];
    *out_tier = (uint8_t)(p->tier + 1u);
    if (p->tier < 5u) {
        *out_route = p->route_string | ((uint32_t)(parent_hub_port & 0x0Fu) << (p->tier * 4u));
    } else {
        *out_route = p->route_string;
    }
    if (speed == XHCI_SPEED_LOW || speed == XHCI_SPEED_FULL) {
        if (p->speed == XHCI_SPEED_HIGH) {
            *out_tt_hub = parent_hub_slot;
            *out_tt_port = parent_hub_port;
        } else {
            *out_tt_hub = p->tt_hub_slot;
            *out_tt_port = p->tt_port_num;
        }
    } else {
        *out_tt_hub = 0;
        *out_tt_port = 0;
    }
}

static void xhci_disable_slot(uint8_t slot_id) {
    if (slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return;
    xhci_trb_t cmd, ev;
    memset(&cmd, 0, sizeof(cmd));
    cmd.control = (XHCI_TRB_DISABLE_SLOT << 10) | ((uint32_t)slot_id << 24);
    (void)xhci_submit_cmd(&cmd, &ev);

    g_dcbaa[slot_id] = 0;
    xhci_flush_l2_range((uintptr_t)&g_dcbaa[slot_id], (uintptr_t)(&g_dcbaa[slot_id] + 1));

    memset(g_dev_ctx[slot_id], 0, sizeof(g_dev_ctx[slot_id]));
    memset(g_ep0_ring[slot_id], 0, sizeof(g_ep0_ring[slot_id]));
    g_ep0_cycle[slot_id] = 1;
    g_ep0_enqueue[slot_id] = 0;
}

static uint32_t xhci_calc_intr_interval(uint8_t speed, uint8_t bInterval) {
    if (speed == XHCI_SPEED_HIGH || speed == XHCI_SPEED_SUPER) {
        uint32_t v = bInterval ? (uint32_t)(bInterval - 1u) : 5u;
        if (v > 15u) v = 15u;
        return v;
    }
    if (bInterval <= 1u) return 3u;
    if (bInterval <= 2u) return 4u;
    if (bInterval <= 4u) return 5u;
    if (bInterval <= 8u) return 6u;
    if (bInterval <= 16u) return 7u;
    if (bInterval <= 32u) return 8u;
    if (bInterval <= 64u) return 9u;
    return 10u;
}

static void xhci_init_ep_ring(xhci_trb_t *ring, uint8_t *cycle, uint8_t *enqueue) {
    memset(ring, 0, sizeof(xhci_trb_t) * XHCI_EP_RING_SIZE);
    ring[XHCI_EP_RING_SIZE - 1u].parameter = (uintptr_t)&ring[0];
    ring[XHCI_EP_RING_SIZE - 1u].control = (XHCI_TRB_LINK << 10) | (1u << 1) | 1u;
    xhci_flush_l2_range((uintptr_t)&ring[0], (uintptr_t)&ring[XHCI_EP_RING_SIZE]);
    *cycle = 1;
    *enqueue = 0;
}

/* Configure Interrupt IN endpoint(s) on an HID device slot (supports composite kbd + mouse) */
static int xhci_configure_hid_endpoint(uint8_t slot_id) {
    if (slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return -1;
    xhci_device_t *dev = &g_devices[slot_id];
    if (!dev->present) return -1;

    bool want_kbd = dev->has_hid_keyboard && dev->kbd_ep_dci > 1u;
    bool want_mouse = dev->has_hid_mouse && dev->mouse_ep_dci > 1u &&
                      (!want_kbd || dev->mouse_ep_dci != dev->kbd_ep_dci);
    if (!want_kbd && !want_mouse) return -1;

    xhci_kbd_t *kbd = NULL;
    if (want_kbd) {
        for (uint32_t i = 0; i < XHCI_MAX_KBDS; i++) {
            if (!g_kbds[i].active) { kbd = &g_kbds[i]; break; }
        }
        if (!kbd) {
            printk("[xHCI] Slot %u: No free keyboard slot (max %u)\n", slot_id, XHCI_MAX_KBDS);
            want_kbd = false;
        }
    }

    xhci_mouse_t *mouse = NULL;
    if (want_mouse) {
        for (uint32_t i = 0; i < XHCI_MAX_MICE; i++) {
            if (!g_mice[i].active) { mouse = &g_mice[i]; break; }
        }
        if (!mouse) {
            printk("[xHCI] Slot %u: No free mouse slot (max %u)\n", slot_id, XHCI_MAX_MICE);
            want_mouse = false;
        }
    }
    if (!want_kbd && !want_mouse) return -1;

    uint8_t max_dci = 1u;
    if (want_kbd && dev->kbd_ep_dci > max_dci) max_dci = dev->kbd_ep_dci;
    if (want_mouse && dev->mouse_ep_dci > max_dci) max_dci = dev->mouse_ep_dci;

    uint32_t ctx_sz = g_context_size;
    memset(g_input_ctx, 0, sizeof(g_input_ctx));
    uint32_t *input_ctrl = (uint32_t *)g_input_ctx;
    uint32_t *slot_ctx   = (uint32_t *)(g_input_ctx + ctx_sz);

    input_ctrl[0] = 0;
    input_ctrl[1] = (1u << 0); /* Add Slot Context (A0) */

    slot_ctx[0] = ((uint32_t)max_dci << 27) | ((uint32_t)dev->speed << 20) |
                  (dev->route_string & 0xFFFFFu);
    slot_ctx[1] = ((uint32_t)dev->root_port << 16);
    if (dev->tt_hub_slot != 0) {
        slot_ctx[2] = ((uint32_t)dev->tt_port_num << 8) | (uint32_t)dev->tt_hub_slot;
    }

    if (want_kbd) {
        uint8_t dci = dev->kbd_ep_dci;
        uint32_t *ep_ctx = (uint32_t *)(g_input_ctx + (dci + 1u) * ctx_sz);
        uint32_t mps = dev->kbd_ep_mps ? dev->kbd_ep_mps : 8u;
        uint32_t interval = xhci_calc_intr_interval(dev->speed, dev->kbd_ep_interval);
        xhci_init_ep_ring(kbd->ep_ring, &kbd->cycle, &kbd->enqueue);
        uintptr_t ring_phys = (uintptr_t)&kbd->ep_ring[0] | 1u;

        input_ctrl[1] |= (1u << dci);
        ep_ctx[0] = (interval << 16);
        ep_ctx[1] = (3u << 1) | (7u << 3) | (mps << 16);
        ep_ctx[2] = (uint32_t)ring_phys;
        ep_ctx[3] = (uint32_t)(ring_phys >> 32);
        ep_ctx[4] = mps;
    }

    if (want_mouse) {
        uint8_t dci = dev->mouse_ep_dci;
        uint32_t *ep_ctx = (uint32_t *)(g_input_ctx + (dci + 1u) * ctx_sz);
        uint32_t mps = dev->mouse_ep_mps ? dev->mouse_ep_mps : 8u;
        uint32_t interval = xhci_calc_intr_interval(dev->speed, dev->mouse_ep_interval);
        xhci_init_ep_ring(mouse->ep_ring, &mouse->cycle, &mouse->enqueue);
        uintptr_t ring_phys = (uintptr_t)&mouse->ep_ring[0] | 1u;

        input_ctrl[1] |= (1u << dci);
        ep_ctx[0] = (interval << 16);
        ep_ctx[1] = (3u << 1) | (7u << 3) | (mps << 16);
        ep_ctx[2] = (uint32_t)ring_phys;
        ep_ctx[3] = (uint32_t)(ring_phys >> 32);
        ep_ctx[4] = mps;
    }

    xhci_flush_l2_range((uintptr_t)g_input_ctx,
                        (uintptr_t)g_input_ctx + (max_dci + 2u) * ctx_sz);

    /* Issue Configure Endpoint Command */
    xhci_trb_t cmd, ev;
    memset(&cmd, 0, sizeof(cmd));
    cmd.parameter = (uintptr_t)g_input_ctx;
    cmd.control = (XHCI_TRB_CONFIG_EP << 10) | ((uint32_t)slot_id << 24);

    if (xhci_submit_cmd(&cmd, &ev) != 0) {
        printk("[xHCI] Slot %u: Configure Endpoint timed out\n", slot_id);
        return -1;
    }

    uint8_t cc = (ev.status >> 24) & 0xFFu;
    if (cc != 1u) {
        printk("[xHCI] Slot %u: Configure Endpoint failed (cc=%u)\n", slot_id, cc);
        return -1;
    }

    /* HID class requests and initial TRB submission for Keyboard */
    if (want_kbd) {
        (void)xhci_control_transfer(slot_id, 0x21, 0x0B, 0, dev->kbd_iface, 0, NULL, false);
        (void)xhci_control_transfer(slot_id, 0x21, 0x0A, 0, dev->kbd_iface, 0, NULL, false);

        kbd->active = true;
        kbd->slot_id = slot_id;
        kbd->dci = dev->kbd_ep_dci;
        kbd->iface = dev->kbd_iface;
        kbd->err_count = 0;
        kbd->mps = dev->kbd_ep_mps ? dev->kbd_ep_mps : 8u;
        memset(kbd->prev_report, 0, sizeof(kbd->prev_report));
        memset(&kbd->xl, 0, sizeof(kbd->xl));

        xhci_queue_intr_trb(kbd->ep_ring, &kbd->enqueue, &kbd->cycle,
                            kbd->report_buf, kbd_xfer_len(kbd->mps), slot_id, kbd->dci);
        g_kbd_online = true;
        console_input_present(WIN_INPUT_KEYBOARD, true);
        printk("[xHCI] Slot %u: USB HID Keyboard Online (DCI %u, MPS %u)\n",
               slot_id, kbd->dci, kbd->mps);
    }

    /* HID class requests and initial TRB submission for Mouse */
    if (want_mouse) {
        bool report_proto = false;
        if (dev->mouse_rdesc_len) {
            uint16_t rlen = dev->mouse_rdesc_len;
            if (rlen > sizeof(g_rdesc_buf)) rlen = (uint16_t)sizeof(g_rdesc_buf);
            memset(g_rdesc_buf, 0, sizeof(g_rdesc_buf));
            if (xhci_control_transfer(slot_id, 0x81, 0x06, 0x2200, dev->mouse_iface,
                                      rlen, g_rdesc_buf, true) == 0) {
                report_proto = usbmouse_parse_report_desc(g_rdesc_buf, rlen, &mouse->layout);
            }
        }
        if (!report_proto) {
            usbmouse_boot_layout(&mouse->layout);
            (void)xhci_control_transfer(slot_id, 0x21, 0x0B, 0, dev->mouse_iface, 0, NULL, false);
        }
        (void)xhci_control_transfer(slot_id, 0x21, 0x0A, 0, dev->mouse_iface, 0, NULL, false);

        mouse->active = true;
        mouse->slot_id = slot_id;
        mouse->dci = dev->mouse_ep_dci;
        mouse->iface = dev->mouse_iface;
        mouse->err_count = 0;
        mouse->mps = dev->mouse_ep_mps ? dev->mouse_ep_mps : 8u;
        mouse->buttons = 0;

        if (g_mouse_x == 0 && g_mouse_y == 0) {
            g_mouse_x = 512;
            g_mouse_y = 300;
        }
        xhci_queue_intr_trb(mouse->ep_ring, &mouse->enqueue, &mouse->cycle,
                            mouse->report_buf, mouse_xfer_len(mouse->mps), slot_id, mouse->dci);
        g_mouse_online = true;
        console_input_present(WIN_INPUT_POINTER, true);
        printk("[xHCI] Slot %u: mouse reports by %s (wheel %s)\n", slot_id,
               report_proto ? "its report descriptor" : "the boot protocol",
               mouse->layout.wheel_size ? "yes" : "no");
        printk("[xHCI] Slot %u: USB HID Mouse Online (DCI %u, MPS %u)\n",
               slot_id, mouse->dci, mouse->mps);
    }

    return 0;
}

static void xhci_hub_clear_port_changes(uint8_t hub_slot, uint8_t p, uint16_t change) {
    if (change & (1u << 0))
        (void)xhci_control_transfer(hub_slot, 0x23, 0x01, 16 /* C_PORT_CONNECTION */, p, 0, NULL, false);
    if (change & (1u << 1))
        (void)xhci_control_transfer(hub_slot, 0x23, 0x01, 17 /* C_PORT_ENABLE */, p, 0, NULL, false);
    if (change & (1u << 3))
        (void)xhci_control_transfer(hub_slot, 0x23, 0x01, 19 /* C_PORT_OVER_CURRENT */, p, 0, NULL, false);
    if (change & (1u << 4))
        (void)xhci_control_transfer(hub_slot, 0x23, 0x01, 20 /* C_PORT_RESET */, p, 0, NULL, false);
}

static int xhci_hub_reset_and_setup_port(uint8_t hub_slot, uint8_t p, uint8_t root_port) {
    for (int attempt = 0; attempt < 2; attempt++) {
        (void)xhci_control_transfer(hub_slot, 0x23, 0x03, 4 /* PORT_RESET */, p, 0, NULL, false);
        time_delay_us(50000);

        uint32_t port_status = 0;
        uint16_t ws = 0;
        uint64_t t0 = time_get_us();
        while (time_get_us() - t0 < 200000ULL) {
            port_status = 0;
            if (xhci_control_transfer(hub_slot, 0xA3, 0x00, 0, p, 4, &port_status, true) == 0) {
                ws = (uint16_t)(port_status & 0xFFFFu);
                if (!(ws & (1u << 4))) break;
            }
            time_delay_us(5000);
        }

        /* Clear post-reset change bits so xhci_poll_hubs() does not re-trigger teardown */
        xhci_hub_clear_port_changes(hub_slot, p, (uint16_t)(port_status >> 16) | (1u << 0) | (1u << 1) | (1u << 4));
        time_delay_us(10000);

        port_status = 0;
        if (xhci_control_transfer(hub_slot, 0xA3, 0x00, 0, p, 4, &port_status, true) != 0) continue;
        ws = (uint16_t)(port_status & 0xFFFFu);
        if (!(ws & 1u)) return -1; /* disconnected during reset */

        uint8_t dev_speed;
        if (ws & (1u << 9)) dev_speed = XHCI_SPEED_LOW;
        else if (ws & (1u << 10)) dev_speed = XHCI_SPEED_HIGH;
        else dev_speed = XHCI_SPEED_FULL;

        xhci_trb_t cmd, ev;
        memset(&cmd, 0, sizeof(cmd));
        cmd.control = (XHCI_TRB_ENABLE_SLOT << 10);
        if (xhci_submit_cmd(&cmd, &ev) != 0) {
            printk("[xHCI] Hub Slot %u Port %u: Enable Slot timed out\n", hub_slot, p);
            continue;
        }
        uint8_t cc = (ev.status >> 24) & 0xFFu;
        if (cc != 1u) {
            printk("[xHCI] Hub Slot %u Port %u: Enable Slot cc=%u\n", hub_slot, p, cc);
            continue;
        }
        uint8_t child_slot = (ev.control >> 24) & 0xFFu;
        if (child_slot == 0 || child_slot > XHCI_MAX_SLOTS) continue;

        if (xhci_setup_device(child_slot, root_port, hub_slot, p, dev_speed) == 0) {
            return 0;
        }
        time_delay_us(50000);
    }
    return -1;
}

/* Enumerate downstream ports of a USB 2.0 Hub */
static void xhci_enumerate_hub(uint8_t hub_slot, uint8_t root_port) {
    usb_hub_desc_t hub_desc;
    memset(&hub_desc, 0, sizeof(hub_desc));
    if (xhci_control_transfer(hub_slot, 0xA0, 0x06, (0x29u << 8), 0, sizeof(hub_desc), &hub_desc, true) != 0) {
        printk("[xHCI] Hub Slot %u: Failed to get hub descriptor\n", hub_slot);
        return;
    }

    g_devices[hub_slot].is_hub = true;
    g_devices[hub_slot].hub_num_ports = hub_desc.bNbrPorts;
    g_devices[hub_slot].hub_ttt = (uint8_t)((hub_desc.wHubCharacteristics >> 5) & 3u);

    uint32_t pwr_good_ms = (uint32_t)hub_desc.bPwrOn2PwrGood * 2u;
    printk("[xHCI] Hub Slot %u: %u downstream ports, pwr_good=%u ms\n",
           hub_slot, hub_desc.bNbrPorts, pwr_good_ms);

    /* Configure slot as a hub in xHCI using Evaluate Context (preserve routing & TT fields) */
    xhci_device_t *hdev = &g_devices[hub_slot];
    memset(g_input_ctx, 0, sizeof(g_input_ctx));
    uint32_t ctx_sz = g_context_size;
    uint32_t *input_ctrl = (uint32_t *)g_input_ctx;
    uint32_t *slot_ctx   = (uint32_t *)(g_input_ctx + ctx_sz);

    input_ctrl[0] = 0;
    input_ctrl[1] = (1u << 0); /* Add Slot Context (A0) */
    slot_ctx[0] = (1u << 27) | (1u << 26) | ((uint32_t)hdev->speed << 20) |
                  (hdev->route_string & 0xFFFFFu);
    slot_ctx[1] = ((uint32_t)hub_desc.bNbrPorts << 24) | ((uint32_t)hdev->root_port << 16);
    if (hdev->speed == XHCI_SPEED_HIGH) {
        slot_ctx[2] = ((uint32_t)hdev->hub_ttt << 16);
    } else if (hdev->tt_hub_slot != 0) {
        slot_ctx[2] = ((uint32_t)hdev->tt_port_num << 8) | (uint32_t)hdev->tt_hub_slot;
    }

    xhci_flush_l2_range((uintptr_t)g_input_ctx, (uintptr_t)g_input_ctx + 2u * ctx_sz);

    xhci_trb_t cmd, ev;
    memset(&cmd, 0, sizeof(cmd));
    cmd.parameter = (uintptr_t)g_input_ctx;
    cmd.control = (XHCI_TRB_EVAL_CTX << 10) | ((uint32_t)hub_slot << 24);

    if (xhci_submit_cmd(&cmd, &ev) != 0) {
        printk("[xHCI] Hub Slot %u: Evaluate Context timed out\n", hub_slot);
    } else {
        uint8_t cc = (ev.status >> 24) & 0xFFu;
        if (cc != 1u) {
            printk("[xHCI] Hub Slot %u: Evaluate Context cc=%u\n", hub_slot, cc);
        }
    }

    /* 1. Power on each hub port */
    for (uint8_t p = 1; p <= hub_desc.bNbrPorts; p++) {
        (void)xhci_control_transfer(hub_slot, 0x23, 0x03, 8 /* PORT_POWER */, p, 0, NULL, false);
        time_delay_us(10000);
    }

    /* 2. Wait for power-good + pullup settle, and clear any initial OC/change flags */
    uint32_t wait_ms = pwr_good_ms > 100u ? pwr_good_ms : 100u;
    if (wait_ms > 250u) wait_ms = 250u;
    time_delay_us((wait_ms + 150u) * 1000u);

    for (uint8_t p = 1; p <= hub_desc.bNbrPorts; p++) {
        uint32_t port_status = 0;
        if (xhci_control_transfer(hub_slot, 0xA3, 0x00, 0, p, 4, &port_status, true) == 0) {
            uint16_t status = (uint16_t)(port_status & 0xFFFFu);
            uint16_t change = (uint16_t)(port_status >> 16);
            if ((change & (1u << 3)) || !(status & (1u << 8))) {
                (void)xhci_control_transfer(hub_slot, 0x23, 0x01, 19 /* C_PORT_OVER_CURRENT */, p, 0, NULL, false);
                time_delay_us(20000);
                (void)xhci_control_transfer(hub_slot, 0x23, 0x03, 8 /* PORT_POWER */, p, 0, NULL, false);
                time_delay_us(20000);
            }
        }
    }

    /* 3. Scan hub downstream ports (clear pending change flags before reset) */
    for (uint8_t p = 1; p <= hub_desc.bNbrPorts; p++) {
        uint32_t port_status = 0;
        if (xhci_control_transfer(hub_slot, 0xA3, 0x00, 0, p, 4, &port_status, true) != 0) {
            continue;
        }
        uint16_t wPortStatus = (uint16_t)(port_status & 0xFFFFu);
        uint16_t wPortChange = (uint16_t)(port_status >> 16);
        if (wPortChange) {
            xhci_hub_clear_port_changes(hub_slot, p, wPortChange);
        }

        printk("[xHCI] Hub Slot %u Port %u: Status=0x%08x (wPortStatus=0x%04x)\n",
               hub_slot, p, port_status, wPortStatus);
        if (!(wPortStatus & 1u)) {
            continue;
        }

        printk("[xHCI] Hub Slot %u Port %u: Device detected (status=0x%04x)\n",
               hub_slot, p, wPortStatus);
        (void)xhci_hub_reset_and_setup_port(hub_slot, p, root_port);
    }
}

/* Set up and configure an enumerated device slot */
static int xhci_setup_device(uint8_t slot_id, uint8_t root_port, uint8_t parent_hub_slot,
                             uint8_t parent_hub_port, uint8_t speed) {
    /* 1. Initialize EP0 Transfer Ring for this slot */
    memset(g_ep0_ring[slot_id], 0, sizeof(g_ep0_ring[slot_id]));
    g_ep0_ring[slot_id][XHCI_EP_RING_SIZE - 1u].parameter = (uintptr_t)&g_ep0_ring[slot_id][0];
    g_ep0_ring[slot_id][XHCI_EP_RING_SIZE - 1u].control = (XHCI_TRB_LINK << 10) | (1u << 1) | 1u; /* TC=1, Cycle=1 */
    xhci_flush_l2_range((uintptr_t)&g_ep0_ring[slot_id][0],
                        (uintptr_t)&g_ep0_ring[slot_id][XHCI_EP_RING_SIZE]);
    g_ep0_cycle[slot_id] = 1;
    g_ep0_enqueue[slot_id] = 0;

    /* 2. Build Input Context for Address Device */
    memset(g_input_ctx, 0, sizeof(g_input_ctx));
    uint32_t ctx_sz = g_context_size;
    uint32_t *input_ctrl = (uint32_t *)g_input_ctx;
    uint32_t *slot_ctx   = (uint32_t *)(g_input_ctx + ctx_sz);
    uint32_t *ep0_ctx    = (uint32_t *)(g_input_ctx + 2u * ctx_sz);

    input_ctrl[0] = 0;
    input_ctrl[1] = (1u << 0) | (1u << 1); /* Add Slot Context (A0) and EP0 (A1) */

    /* Slot Context: Context Entries = 1, Route String, Speed, Root Hub Port Num */
    uint32_t route_string = 0;
    uint8_t tier = 0, tt_hub_slot = 0, tt_port_num = 0;
    xhci_compute_routing(parent_hub_slot, parent_hub_port, speed,
                         &route_string, &tier, &tt_hub_slot, &tt_port_num);

    slot_ctx[0] = (1u << 27) | ((uint32_t)speed << 20) | (route_string & 0xFFFFFu);
    slot_ctx[1] = ((uint32_t)root_port << 16);
    if (tt_hub_slot != 0) {
        slot_ctx[2] = ((uint32_t)tt_port_num << 8) | (uint32_t)tt_hub_slot;
    } else {
        slot_ctx[2] = 0;
    }

    /* Endpoint 0 Context: EP Type = 4 (Control), Max Packet Size, Error Count = 3 */
    uint32_t mps = (speed == XHCI_SPEED_LOW) ? 8u : (speed == XHCI_SPEED_FULL) ? 8u : (speed == XHCI_SPEED_HIGH) ? 64u : 512u;
    ep0_ctx[1] = (3u << 1) | (4u << 3) | (mps << 16); /* CErr=3, EPType=4 (Control), MPS */
    uintptr_t ep0_ring_phys = (uintptr_t)&g_ep0_ring[slot_id][0] | 1u; /* DCS=1 */
    ep0_ctx[2] = (uint32_t)ep0_ring_phys;
    ep0_ctx[3] = (uint32_t)(ep0_ring_phys >> 32);
    ep0_ctx[4] = 8u; /* Average TRB Length */

    xhci_flush_l2_range((uintptr_t)g_input_ctx, (uintptr_t)g_input_ctx + 3u * ctx_sz);

    /* Point DCBAA[slot_id] to Output Device Context */
    memset(g_dev_ctx[slot_id], 0, sizeof(g_dev_ctx[slot_id]));
    xhci_flush_l2_range((uintptr_t)g_dev_ctx[slot_id], (uintptr_t)g_dev_ctx[slot_id] + sizeof(g_dev_ctx[slot_id]));
    g_dcbaa[slot_id] = (uintptr_t)&g_dev_ctx[slot_id][0];
    xhci_flush_l2_range((uintptr_t)&g_dcbaa[slot_id], (uintptr_t)(&g_dcbaa[slot_id] + 1));

    /* 3. Issue Address Device Command (BSR = 0) */
    xhci_trb_t cmd, ev;
    memset(&cmd, 0, sizeof(cmd));
    cmd.parameter = (uintptr_t)g_input_ctx;
    cmd.control = (XHCI_TRB_ADDRESS_DEVICE << 10) | ((uint32_t)slot_id << 24);

    if (xhci_submit_cmd(&cmd, &ev) != 0) {
        printk("[xHCI] Slot %u: Address Device timed out\n", slot_id);
        xhci_disable_slot(slot_id);
        return -1;
    }

    uint8_t cc = (ev.status >> 24) & 0xFFu;
    if (cc != 1u) {
        printk("[xHCI] Slot %u: Address Device failed (cc=%u)\n", slot_id, cc);
        xhci_disable_slot(slot_id);
        return -1;
    }

    /* 4. Fetch initial 8 bytes of Device Descriptor */
    usb_device_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    if (xhci_control_transfer(slot_id, 0x80, 0x06, (1u << 8), 0, 8, &desc, true) != 0) {
        printk("[xHCI] Slot %u: Failed to read initial Device Descriptor\n", slot_id);
        xhci_disable_slot(slot_id);
        return -1;
    }

    /* If Full-Speed and MPS > 8, evaluate context to update MPS */
    if (speed == XHCI_SPEED_FULL && desc.bMaxPacketSize0 > 8) {
        memset(g_input_ctx, 0, sizeof(g_input_ctx));
        input_ctrl[0] = 0;
        input_ctrl[1] = (1u << 1); /* EP0 Context (A1) */
        ep0_ctx[1] = (3u << 1) | (4u << 3) | ((uint32_t)desc.bMaxPacketSize0 << 16);
        xhci_flush_l2_range((uintptr_t)g_input_ctx, (uintptr_t)g_input_ctx + 3u * ctx_sz);

        memset(&cmd, 0, sizeof(cmd));
        cmd.parameter = (uintptr_t)g_input_ctx;
        cmd.control = (XHCI_TRB_EVAL_CTX << 10) | ((uint32_t)slot_id << 24);
        (void)xhci_submit_cmd(&cmd, &ev);
    }

    /* 5. Fetch full 18-byte Device Descriptor */
    memset(&desc, 0, sizeof(desc));
    if (xhci_control_transfer(slot_id, 0x80, 0x06, (1u << 8), 0, sizeof(desc), &desc, true) != 0) {
        printk("[xHCI] Slot %u: Failed to get full Device Descriptor\n", slot_id);
        xhci_disable_slot(slot_id);
        return -1;
    }

    printk("[xHCI] Slot %u: VID=%04x PID=%04x Class=%02x SubClass=%02x Proto=%02x Configs=%u\n",
           slot_id, desc.idVendor, desc.idProduct, desc.bDeviceClass, desc.bDeviceSubClass,
           desc.bDeviceProtocol, desc.bNumConfigurations);

    /* Record Device Details */
    xhci_device_t *dev = &g_devices[slot_id];
    memset(dev, 0, sizeof(*dev));
    dev->present = true;
    dev->slot_id = slot_id;
    dev->port_num = parent_hub_slot ? parent_hub_port : root_port;
    dev->root_port = root_port;
    dev->parent_slot = parent_hub_slot;
    dev->route_string = route_string;
    dev->tier = tier;
    dev->tt_hub_slot = tt_hub_slot;
    dev->tt_port_num = tt_port_num;
    dev->speed = speed;
    dev->vid = desc.idVendor;
    dev->pid = desc.idProduct;
    dev->class_code = desc.bDeviceClass;
    dev->subclass_code = desc.bDeviceSubClass;
    dev->protocol = desc.bDeviceProtocol;

    /* 6. Two-step Configuration Descriptor fetch (header first, then full tree up to 512 B) */
    uint8_t cfg_buf[512];
    memset(cfg_buf, 0, sizeof(cfg_buf));
    if (xhci_control_transfer(slot_id, 0x80, 0x06, (2u << 8), 0,
                              sizeof(usb_config_desc_t), cfg_buf, true) == 0) {
        usb_config_desc_t *cfg = (usb_config_desc_t *)cfg_buf;
        uint16_t total_len = cfg->wTotalLength;
        if (total_len < sizeof(usb_config_desc_t)) total_len = sizeof(usb_config_desc_t);
        if (total_len > sizeof(cfg_buf)) total_len = sizeof(cfg_buf);
        if (total_len > sizeof(usb_config_desc_t)) {
            if (xhci_control_transfer(slot_id, 0x80, 0x06, (2u << 8), 0,
                                      total_len, cfg_buf, true) != 0) {
                total_len = sizeof(usb_config_desc_t);
            }
        }

        bool cur_is_kbd = false, cur_kbd_boot = false;
        bool cur_is_mouse = false, cur_mouse_boot = false;
        uint8_t cur_iface_num = 0;
        uint8_t cur_alt = 0;
        uint16_t cur_mouse_rdesc_len = 0;
        uint32_t off = sizeof(usb_config_desc_t);
        while (off + 2u <= total_len) {
            uint8_t len = cfg_buf[off];
            uint8_t type = cfg_buf[off + 1];
            if (len < 2u || off + len > total_len) break;

            if (type == 0x04 && len >= sizeof(usb_interface_desc_t)) {
                usb_interface_desc_t *iface = (usb_interface_desc_t *)&cfg_buf[off];
                cur_is_kbd = false;
                cur_kbd_boot = false;
                cur_is_mouse = false;
                cur_mouse_boot = false;
                cur_mouse_rdesc_len = 0;
                cur_iface_num = iface->bInterfaceNumber;
                cur_alt = iface->bAlternateSetting;
                if (cur_alt == 0 && iface->bInterfaceClass == 0x03) { /* HID */
                    if (iface->bInterfaceSubClass == 0x01 && iface->bInterfaceProtocol == 0x01) {
                        cur_is_kbd = true;
                        cur_kbd_boot = true;
                    } else if (iface->bInterfaceProtocol == 0x01 ||
                               (iface->bInterfaceSubClass == 0x01 && iface->bInterfaceProtocol == 0x00)) {
                        cur_is_kbd = true;
                    } else if (iface->bInterfaceSubClass == 0x01 && iface->bInterfaceProtocol == 0x02) {
                        cur_is_mouse = true;
                        cur_mouse_boot = true;
                    } else if (iface->bInterfaceProtocol == 0x02) {
                        cur_is_mouse = true;
                    }
                }
            } else if (type == 0x21 && cur_is_mouse && cur_alt == 0 && len >= 6u) {
                uint8_t nd = cfg_buf[off + 5];
                for (uint8_t d = 0; d < nd; d++) {
                    uint32_t doff = off + 6u + (uint32_t)d * 3u;
                    if (doff + 3u > off + len) break;
                    if (cfg_buf[doff] == 0x22u) {
                        cur_mouse_rdesc_len = (uint16_t)(cfg_buf[doff + 1] | (cfg_buf[doff + 2] << 8));
                        break;
                    }
                }
            } else if (type == 0x05 && cur_alt == 0 && len >= sizeof(usb_endpoint_desc_t)) {
                usb_endpoint_desc_t *ep = (usb_endpoint_desc_t *)&cfg_buf[off];
                if ((ep->bEndpointAddress & 0x80u) && (ep->bmAttributes & 0x03u) == 0x03u) {
                    uint8_t ep_num = ep->bEndpointAddress & 0x0Fu;
                    uint8_t dci = (uint8_t)((ep_num * 2u) + 1u);
                    uint16_t mps_ep = ep->wMaxPacketSize & 0x07FFu;
                    if (cur_is_kbd && (!dev->has_hid_keyboard || (cur_kbd_boot && !dev->kbd_is_boot))) {
                        dev->has_hid_keyboard = true;
                        dev->kbd_is_boot = cur_kbd_boot;
                        dev->kbd_iface = cur_iface_num;
                        dev->kbd_ep_addr = ep->bEndpointAddress;
                        dev->kbd_ep_dci = dci;
                        dev->kbd_ep_mps = mps_ep;
                        dev->kbd_ep_interval = ep->bInterval;
                    }
                    if (cur_is_mouse && (!dev->has_hid_mouse || (cur_mouse_boot && !dev->mouse_is_boot))) {
                        dev->has_hid_mouse = true;
                        dev->mouse_is_boot = cur_mouse_boot;
                        dev->mouse_iface = cur_iface_num;
                        dev->mouse_ep_addr = ep->bEndpointAddress;
                        dev->mouse_ep_dci = dci;
                        dev->mouse_ep_mps = mps_ep;
                        dev->mouse_ep_interval = ep->bInterval;
                        dev->mouse_rdesc_len = cur_mouse_rdesc_len;
                    }
                }
            }
            off += len;
        }

        /* 7. Issue Set Configuration */
        uint8_t cfg_val = cfg->bConfigurationValue ? cfg->bConfigurationValue : 1u;
        (void)xhci_control_transfer(slot_id, 0x00, 0x09, cfg_val, 0, 0, NULL, false);
    }

    const char *speed_str = (speed == XHCI_SPEED_SUPER) ? "SuperSpeed 5G" :
                            (speed == XHCI_SPEED_HIGH)  ? "High-Speed 480M" :
                            (speed == XHCI_SPEED_FULL)  ? "Full-Speed 12M" : "Low-Speed 1.5M";

    printk("[xHCI] Slot %u: Device attached (%s, %s): VID=%04x PID=%04x%s%s\n",
           slot_id, parent_hub_slot ? "Hub Downstream" : "Root Port",
           speed_str, dev->vid, dev->pid,
           dev->has_hid_keyboard ? " [HID Keyboard]" : "",
           dev->has_hid_mouse    ? " [HID Mouse]" : "");

    /* 8. If Hub, enumerate downstream ports */
    if (desc.bDeviceClass == 0x09) {
        xhci_enumerate_hub(slot_id, root_port);
    }

    /* 9. If HID Keyboard or Mouse, configure Interrupt IN endpoint */
    if (dev->has_hid_keyboard || dev->has_hid_mouse) {
        (void)xhci_configure_hid_endpoint(slot_id);
    }

    return 0;
}

static int xhci_enumerate_port(uint8_t port_num) {
    uintptr_t port_reg = g_xhci_op_base + XHCI_OP_PORTSC_BASE + (port_num - 1u) * 0x10u;
    uint32_t portsc = REG32(port_reg);

    if (!(portsc & XHCI_PORT_CCS)) {
        return 0; /* No device connected */
    }

    uint8_t speed = (portsc >> XHCI_PORT_SPEED_SHIFT) & 0x0Fu;

    /* If not SuperSpeed, issue Port Reset to transition to Enabled */
    if (speed != XHCI_SPEED_SUPER) {
        uint32_t pr_val = (portsc & 0x0E000E00u) | XHCI_PORT_PR;
        REG32(port_reg) = pr_val;

        time_delay_us(25000);

        uint64_t t0 = time_get_us();
        while (REG32(port_reg) & XHCI_PORT_PR) {
            if (time_get_us() - t0 > 100000ULL) break;
            time_delay_us(500);
        }

        portsc = REG32(port_reg);
        speed = (portsc >> XHCI_PORT_SPEED_SHIFT) & 0x0Fu;
    }

    if (!(portsc & XHCI_PORT_PED)) {
        printk("[xHCI] Port %u reset failed (PED not set)\n", port_num);
        return -1;
    }

    /* 1. Enable Slot Command */
    xhci_trb_t cmd, ev;
    memset(&cmd, 0, sizeof(cmd));
    cmd.control = (XHCI_TRB_ENABLE_SLOT << 10);

    if (xhci_submit_cmd(&cmd, &ev) != 0) {
        printk("[xHCI] Port %u: Enable Slot command timed out\n", port_num);
        return -1;
    }

    uint8_t cc = (ev.status >> 24) & 0xFFu;
    if (cc != 1u) {
        printk("[xHCI] Port %u: Enable Slot failed (cc=%u)\n", port_num, cc);
        return -1;
    }

    uint8_t slot_id = (ev.control >> 24) & 0xFFu;
    if (slot_id == 0 || slot_id > XHCI_MAX_SLOTS) {
        return -1;
    }

    return xhci_setup_device(slot_id, port_num, 0, 0, speed);
}

static void xhci_teardown_device(uint8_t slot_id) {
    if (slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return;
    xhci_device_t *dev = &g_devices[slot_id];
    if (!dev->present) return;

    /* If this device is a hub, first tear down all downstream children */
    if (dev->is_hub) {
        for (uint8_t s = 1; s <= XHCI_MAX_SLOTS; s++) {
            if (g_devices[s].present && g_devices[s].parent_slot == slot_id) {
                xhci_teardown_device(s);
            }
        }
    }

    /* Teardown keyboard or mouse state if this slot was hosting any */
    bool kbd_removed = false;
    bool kbd_any = false;
    for (uint32_t i = 0; i < XHCI_MAX_KBDS; i++) {
        if (g_kbds[i].active && g_kbds[i].slot_id == slot_id) {
            memset(&g_kbds[i], 0, sizeof(g_kbds[i]));
            kbd_removed = true;
        }
        if (g_kbds[i].active) kbd_any = true;
    }
    if (kbd_removed) {
        g_kbd_online = kbd_any;
        if (!kbd_any) {
            g_kbd_head = 0;
            g_kbd_tail = 0;
            __atomic_store_n(&g_kbd_raw_head, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_kbd_raw_tail, 0u, __ATOMIC_RELEASE);
            console_input_present(WIN_INPUT_KEYBOARD, false);
        }
        printk("[xHCI] Slot %u: USB Keyboard removed\n", slot_id);
    }

    bool mouse_removed = false;
    bool mouse_any = false;
    uint8_t combined_btns = 0;
    for (uint32_t i = 0; i < XHCI_MAX_MICE; i++) {
        if (g_mice[i].active && g_mice[i].slot_id == slot_id) {
            memset(&g_mice[i], 0, sizeof(g_mice[i]));
            mouse_removed = true;
        }
        if (g_mice[i].active) {
            mouse_any = true;
            combined_btns |= g_mice[i].buttons;
        }
    }
    if (mouse_removed) {
        g_mouse_online = mouse_any;
        g_mouse_buttons = combined_btns;
        if (!mouse_any) {
            g_mouse_pchanged = false;
            g_mouse_pdx = g_mouse_pdy = g_mouse_pwheel = 0;
            console_input_present(WIN_INPUT_POINTER, false);
        }
        printk("[xHCI] Slot %u: USB Mouse removed\n", slot_id);
    }

    g_hub_backoff_until[slot_id] = 0;
    memset(g_port_retries[slot_id], 0, sizeof(g_port_retries[slot_id]));

    xhci_disable_slot(slot_id);
    memset(dev, 0, sizeof(*dev));
    printk("[xHCI] Slot %u: Teardown complete\n", slot_id);
}

static void xhci_handle_root_port_change(uint8_t root_port) {
    if (root_port == 0 || root_port > g_max_ports) return;
    uintptr_t port_reg = g_xhci_op_base + XHCI_OP_PORTSC_BASE + (root_port - 1u) * 0x10u;
    uint32_t portsc = REG32(port_reg);

    /* Clear change bits (CSC, PRC, PLC, etc.) with RW1C preserve mask */
    REG32(port_reg) = (portsc & 0x0E000E00u) | (portsc & (XHCI_PORT_CSC | XHCI_PORT_PRC | XHCI_PORT_PLC));

    bool ccs = (portsc & XHCI_PORT_CCS) != 0;

    /* Find device on this root port */
    uint8_t root_dev_slot = 0;
    for (uint8_t s = 1; s <= XHCI_MAX_SLOTS; s++) {
        if (g_devices[s].present && g_devices[s].root_port == root_port && g_devices[s].parent_slot == 0) {
            root_dev_slot = s;
            break;
        }
    }

    if (!ccs && root_dev_slot != 0) {
        printk("[xHCI] Root Port %u: Disconnect detected (slot %u)\n", root_port, root_dev_slot);
        xhci_teardown_device(root_dev_slot);
    } else if (ccs && root_dev_slot == 0) {
        printk("[xHCI] Root Port %u: Connect detected, debouncing...\n", root_port);
        time_delay_us(100000);
        (void)xhci_enumerate_port(root_port);
    }
}

static void xhci_poll_hubs(void) {
    uint32_t now = (uint32_t)time_get_ms();

    for (uint8_t hub_slot = 1; hub_slot <= XHCI_MAX_SLOTS; hub_slot++) {
        if (!g_devices[hub_slot].present || !g_devices[hub_slot].is_hub) continue;
        if ((int32_t)(now - g_hub_backoff_until[hub_slot]) < 0) continue;
        uint8_t num_ports = g_devices[hub_slot].hub_num_ports;
        if (num_ports > 15u) num_ports = 15u;

        for (uint8_t p = 1; p <= num_ports; p++) {
            uint32_t port_status = 0;
            if (xhci_control_transfer(hub_slot, 0xA3, 0x00, 0, p, 4, &port_status, true) != 0) {
                g_hub_backoff_until[hub_slot] = (uint32_t)time_get_ms() + 2000u;
                break;
            }

            uint16_t status = (uint16_t)(port_status & 0xFFFFu);
            uint16_t change = (uint16_t)(port_status >> 16);

            /* Clear C_PORT_OVER_CURRENT if set */
            if (change & (1u << 3)) {
                (void)xhci_control_transfer(hub_slot, 0x23, 0x01, 19 /* C_PORT_OVER_CURRENT */, p, 0, NULL, false);
                (void)xhci_control_transfer(hub_slot, 0x23, 0x03, 8 /* PORT_POWER */, p, 0, NULL, false);
            }

            /* Find if a child is currently registered on this hub port */
            uint8_t child_slot = 0;
            for (uint8_t s = 1; s <= XHCI_MAX_SLOTS; s++) {
                if (g_devices[s].present && g_devices[s].parent_slot == hub_slot && g_devices[s].port_num == p) {
                    child_slot = s;
                    break;
                }
            }

            bool conn_change = (change & 1u) != 0;
            bool connected = (status & 1u) != 0;

            if (conn_change) {
                (void)xhci_control_transfer(hub_slot, 0x23, 0x01, 16 /* C_PORT_CONNECTION */, p, 0, NULL, false);
                g_port_retries[hub_slot][p] = 0;
                if (child_slot != 0) {
                    printk("[xHCI] Hub Slot %u Port %u: Disconnect detected (child slot %u)\n",
                           hub_slot, p, child_slot);
                    xhci_teardown_device(child_slot);
                    child_slot = 0;
                }
            } else if (!connected && child_slot != 0) {
                printk("[xHCI] Hub Slot %u Port %u: Silent disconnect (child slot %u)\n",
                       hub_slot, p, child_slot);
                xhci_teardown_device(child_slot);
                g_port_retries[hub_slot][p] = 0;
                continue;
            } else if (!connected) {
                g_port_retries[hub_slot][p] = 0;
                continue;
            } else if (child_slot != 0) {
                continue;
            }

            if (connected && child_slot == 0 && g_port_retries[hub_slot][p] < 3u) {
                if (conn_change) {
                    printk("[xHCI] Hub Slot %u Port %u: Connect detected, debouncing...\n", hub_slot, p);
                    time_delay_us(100000);
                } else {
                    g_port_retries[hub_slot][p]++;
                    printk("[xHCI] Hub Slot %u Port %u: Retrying enumeration (%u/3)...\n",
                           hub_slot, p, g_port_retries[hub_slot][p]);
                }
                if (xhci_hub_reset_and_setup_port(hub_slot, p, g_devices[hub_slot].root_port) == 0) {
                    g_port_retries[hub_slot][p] = 0;
                } else if (conn_change) {
                    g_port_retries[hub_slot][p] = 1;
                }
            }
        }
    }
}

/* Console Input Integration for physical USB Keyboard */
static void xhci_poll_events_locked(void) {
    xhci_trb_t ev;
    while (xhci_wait_event(0, &ev, 0) == 0) {
        uint8_t type = (ev.control >> 10) & 0x3Fu;
        if (type == XHCI_TRB_PORT_STATUS_CHANGE) {
            uint8_t root_port = (uint8_t)((ev.parameter >> 24) & 0xFFu);
            xhci_handle_root_port_change(root_port);
        }
    }
}

static void xhci_kbd_pump(void) {
    if (g_xhci_present && ylock_try_acquire(&g_xhci_lock)) {
        xhci_poll_events_locked();
        ylock_release(&g_xhci_lock);
    }
    uint32_t now = (uint32_t)time_get_ms();
    if (g_kbd_online && !__atomic_load_n(&g_kbd_raw_mode, __ATOMIC_ACQUIRE)) {
        for (uint32_t k = 0; k < XHCI_MAX_KBDS; k++) {
            if (!g_kbds[k].active) continue;
            uint8_t rep[16];
            uint32_t n = usbkbd_repeat(&g_kbds[k].xl, now, rep);
            for (uint32_t i = 0; i < n; i++) {
                if (g_kbd_head - g_kbd_tail < KBD_QUEUE_SIZE) {
                    g_kbd_queue[g_kbd_head % KBD_QUEUE_SIZE] = rep[i];
                    g_kbd_head++;
                }
            }
        }
    }
}

static bool xhci_kbd_has_char(void) {
    xhci_kbd_pump();
    return g_kbd_head != g_kbd_tail;
}

static int xhci_kbd_getc(void) {
    if (g_kbd_head == g_kbd_tail) return -1;
    uint8_t ch = g_kbd_queue[g_kbd_tail % KBD_QUEUE_SIZE];
    g_kbd_tail++;
    return ch;
}

static bool xhci_kbd_peek_interrupt(void) {
    xhci_kbd_pump();
    for (uint32_t i = g_kbd_tail; i != g_kbd_head; i++) {
        if (g_kbd_queue[i % KBD_QUEUE_SIZE] == 0x03) return true;
    }
    return false;
}

static const console_input_t g_in_xhci_kbd = {
    "xhci_kbd",
    xhci_kbd_has_char,
    xhci_kbd_getc,
    xhci_kbd_peek_interrupt,
    NULL,
    true
};

int xhci_init(void) {
    if (g_xhci_present) return 0;

    ylock_init(&g_xhci_lock);
    ylock_acquire(&g_xhci_lock);

    /* 1. Locate VIA VL805 on PCIe (Class 0x0C, Subclass 0x03) */
    const pci_device_t *pdev = jh7110_pcie_find_class(0x0C, 0x03);
    if (!pdev) {
        ylock_release(&g_xhci_lock);
        return -1;
    }

    if (pdev->bars[0].size == 0) {
        printk("[xHCI] Error: Controller BAR0 unallocated\n");
        ylock_release(&g_xhci_lock);
        return -1;
    }

    g_xhci_bar0 = (uintptr_t)pdev->bars[0].base;

    /* 2. Read Capability Registers */
    uint8_t caplength = REG8(g_xhci_bar0 + XHCI_CAP_CAPLENGTH);
    g_hci_version = REG16(g_xhci_bar0 + XHCI_CAP_HCIVERSION);

    uint32_t hcsparams1 = REG32(g_xhci_bar0 + XHCI_CAP_HCSPARAMS1);
    g_max_slots = hcsparams1 & 0xFFu;
    g_max_ports = (hcsparams1 >> 24) & 0xFFu;

    uint32_t hcsparams2 = REG32(g_xhci_bar0 + XHCI_CAP_HCSPARAMS2);
    g_max_scratchpad = (((hcsparams2 >> 21) & 0x1Fu) << 5) | ((hcsparams2 >> 27) & 0x1Fu);

    uint32_t hccparams1 = REG32(g_xhci_bar0 + XHCI_CAP_HCCPARAMS1);
    g_context_size = (hccparams1 & (1u << 2)) ? 64u : 32u;

    uint32_t dboff = REG32(g_xhci_bar0 + XHCI_CAP_DBOFF);
    uint32_t rtsoff = REG32(g_xhci_bar0 + XHCI_CAP_RTSOFF);

    g_xhci_op_base = g_xhci_bar0 + caplength;
    g_xhci_rt_base = g_xhci_bar0 + rtsoff;
    g_xhci_db_base = g_xhci_bar0 + dboff;

    /* 3. Halt and Reset Controller */
    REG32(g_xhci_op_base + XHCI_OP_USBCMD) &= ~XHCI_CMD_RS;
    uint64_t t0 = time_get_us();
    while ((REG32(g_xhci_op_base + XHCI_OP_USBSTS) & XHCI_STS_HCH) == 0) {
        if (time_get_us() - t0 > 100000ULL) break;
        time_delay_us(100);
    }

    REG32(g_xhci_op_base + XHCI_OP_USBCMD) |= XHCI_CMD_HCRST;
    t0 = time_get_us();
    while ((REG32(g_xhci_op_base + XHCI_OP_USBCMD) & XHCI_CMD_HCRST) ||
           (REG32(g_xhci_op_base + XHCI_OP_USBSTS) & XHCI_STS_CNR)) {
        if (time_get_us() - t0 > 200000ULL) {
            printk("[xHCI] Controller reset timeout\n");
            ylock_release(&g_xhci_lock);
            return -1;
        }
        time_delay_us(100);
    }

    /* 4. Configure MaxSlotsEn */
    uint32_t max_slots_en = (g_max_slots > XHCI_MAX_SLOTS) ? XHCI_MAX_SLOTS : g_max_slots;
    REG32(g_xhci_op_base + XHCI_OP_CONFIG) = max_slots_en;

    /* 6. Set up Scratchpads and DCBAA */
    memset(g_dcbaa, 0, sizeof(g_dcbaa));
    if (g_max_scratchpad > 0 && g_max_scratchpad <= XHCI_MAX_SCRATCHPAD) {
        for (uint32_t i = 0; i < g_max_scratchpad; i++) {
            g_scratchpad_ptrs[i] = (uintptr_t)&g_scratchpad_pages[i][0];
            xhci_flush_l2_range((uintptr_t)&g_scratchpad_pages[i][0],
                                (uintptr_t)&g_scratchpad_pages[i][0] + 4096);
        }
        xhci_flush_l2_range((uintptr_t)&g_scratchpad_ptrs[0],
                            (uintptr_t)&g_scratchpad_ptrs[g_max_scratchpad]);
        g_dcbaa[0] = (uintptr_t)&g_scratchpad_ptrs[0];
    }
    xhci_flush_l2_range((uintptr_t)&g_dcbaa[0], (uintptr_t)&g_dcbaa[max_slots_en + 1]);

    REG32(g_xhci_op_base + XHCI_OP_DCBAAP_LO) = (uint32_t)(uintptr_t)&g_dcbaa[0];
    REG32(g_xhci_op_base + XHCI_OP_DCBAAP_HI) = (uint32_t)((uintptr_t)&g_dcbaa[0] >> 32);

    /* 7. Initialize Command Ring */
    memset(g_cmd_ring, 0, sizeof(g_cmd_ring));
    g_cmd_ring[XHCI_CMD_RING_SIZE - 1u].parameter = (uintptr_t)&g_cmd_ring[0];
    g_cmd_ring[XHCI_CMD_RING_SIZE - 1u].control = (XHCI_TRB_LINK << 10) | (1u << 1) | 1u; /* TC=1, Cycle=1 */
    xhci_flush_l2_range((uintptr_t)&g_cmd_ring[0], (uintptr_t)&g_cmd_ring[XHCI_CMD_RING_SIZE]);

    g_cmd_enqueue = 0;
    g_cmd_cycle = 1;
    uintptr_t crcr_val = (uintptr_t)&g_cmd_ring[0] | 1u; /* RCS=1 */
    REG32(g_xhci_op_base + XHCI_OP_CRCR_LO) = (uint32_t)crcr_val;
    REG32(g_xhci_op_base + XHCI_OP_CRCR_HI) = (uint32_t)(crcr_val >> 32);

    /* 8. Initialize Event Ring */
    memset(g_event_ring, 0, sizeof(g_event_ring));
    xhci_flush_l2_range((uintptr_t)&g_event_ring[0], (uintptr_t)&g_event_ring[XHCI_EVENT_RING_SZ]);

    g_erst[0].seg_base = (uintptr_t)&g_event_ring[0];
    g_erst[0].seg_size = XHCI_EVENT_RING_SZ;
    g_erst[0].rsvd = 0;
    xhci_flush_l2_range((uintptr_t)&g_erst[0], (uintptr_t)(&g_erst[0] + 1));

    g_event_dequeue = 0;
    g_event_cycle = 1;

    REG32(g_xhci_rt_base + 0x20 + 0x08) = 1u; /* ERSTSZ = 1 */
    REG32(g_xhci_rt_base + 0x20 + 0x10) = (uint32_t)(uintptr_t)&g_erst[0];
    REG32(g_xhci_rt_base + 0x20 + 0x14) = (uint32_t)((uintptr_t)&g_erst[0] >> 32);
    uintptr_t erdp_val = (uintptr_t)&g_event_ring[0] | (1u << 3);
    REG32(g_xhci_rt_base + 0x20 + 0x18) = (uint32_t)erdp_val;
    REG32(g_xhci_rt_base + 0x20 + 0x1C) = (uint32_t)(erdp_val >> 32);
    REG32(g_xhci_rt_base + 0x20 + 0x00) |= (1u << 1); /* IMAN.IE = 1 */

    /* 9. Start Controller */
    REG32(g_xhci_op_base + XHCI_OP_USBCMD) |= (XHCI_CMD_RS | XHCI_CMD_INTE);
    t0 = time_get_us();
    while (REG32(g_xhci_op_base + XHCI_OP_USBSTS) & XHCI_STS_HCH) {
        if (time_get_us() - t0 > 100000ULL) break;
        time_delay_us(100);
    }

    g_xhci_present = true;

    /* 10. Power On Root Hub Ports */
    for (uint32_t p = 1; p <= g_max_ports; p++) {
        uintptr_t preg = g_xhci_op_base + XHCI_OP_PORTSC_BASE + (p - 1u) * 0x10u;
        uint32_t val = REG32(preg);
        REG32(preg) = (val & 0x0E000E00u) | XHCI_PORT_PP;
    }

    /* Wait 20 ms for port power */
    time_delay_us(20000);

    printk("[xHCI] VIA VL805 Ready: xHCI v%x.%x, %u ports, %u slots, ctx=%u B\n",
           g_hci_version >> 8, g_hci_version & 0xFFu, g_max_ports, max_slots_en, g_context_size);

    /* 11. Register console input driver for USB Keyboard */
    (void)console_input_register(&g_in_xhci_kbd);

    /* 12. Enumerate connected ports */
    for (uint8_t p = 1; p <= g_max_ports; p++) {
        (void)xhci_enumerate_port(p);
    }

    ylock_release(&g_xhci_lock);
    return 0;
}

bool xhci_is_present(void) {
    return g_xhci_present;
}

bool xhci_is_kbd_present(void) {
    return g_kbd_online;
}

void xhci_kbd_set_raw_mode(bool enable) {
    __atomic_store_n(&g_kbd_raw_mode, enable, __ATOMIC_RELEASE);
    __atomic_store_n(&g_kbd_raw_head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_kbd_raw_tail, 0u, __ATOMIC_RELEASE);
}

bool xhci_kbd_pop_raw_event(uint32_t *out_ev) {
    if (!out_ev) return false;
    uint32_t rt = g_kbd_raw_tail;
    uint32_t rh = __atomic_load_n(&g_kbd_raw_head, __ATOMIC_ACQUIRE);
    if (rt == rh && g_xhci_present && ylock_try_acquire(&g_xhci_lock)) {
        xhci_poll_events_locked();
        ylock_release(&g_xhci_lock);
        rh = __atomic_load_n(&g_kbd_raw_head, __ATOMIC_ACQUIRE);
    }
    if (rt == rh) return false;
    *out_ev = g_kbd_raw_ring[rt % KBD_RAW_RING_SIZE];
    __atomic_store_n(&g_kbd_raw_tail, rt + 1u, __ATOMIC_RELEASE);
    return true;
}

bool xhci_is_mouse_present(void) {
    return g_mouse_online;
}

void xhci_get_mouse(int *x, int *y, uint8_t *buttons, int *wheel) {
    ylock_acquire(&g_xhci_lock);
    if (x) *x = g_mouse_x;
    if (y) *y = g_mouse_y;
    if (buttons) *buttons = g_mouse_buttons;
    if (wheel) *wheel = g_mouse_wheel;
    ylock_release(&g_xhci_lock);
}

bool xhci_take_mouse(int *dx, int *dy, uint8_t *buttons, int *wheel) {
    ylock_acquire(&g_xhci_lock);
    bool changed = g_mouse_pchanged;
    *dx = g_mouse_pdx;
    *dy = g_mouse_pdy;
    *wheel = g_mouse_pwheel;
    *buttons = g_mouse_buttons;
    g_mouse_pdx = g_mouse_pdy = g_mouse_pwheel = 0;
    g_mouse_pchanged = false;
    ylock_release(&g_xhci_lock);
    return changed;
}

void xhci_poll(void) {
    if (!g_xhci_present) return;
    ylock_acquire(&g_xhci_lock);
    xhci_poll_events_locked();

    /* Periodic downstream hub port monitoring for connect/disconnect.
     * guarded by: g_xhci_lock */
    static uint32_t s_last_hub_poll = 0;
    uint32_t now = (uint32_t)time_get_ms();
    if (now - s_last_hub_poll >= 150) {
        s_last_hub_poll = now;
        xhci_poll_hubs();
    }

    ylock_release(&g_xhci_lock);
}

void xhci_cmd_summary(void) {
    if (!g_xhci_present) {
        if (xhci_init() != 0) {
            cprintf("USB: No xHCI controller found or initialization failed\n");
            return;
        }
    }

    uint32_t cmd = REG32(g_xhci_op_base + XHCI_OP_USBCMD);
    uint32_t sts = REG32(g_xhci_op_base + XHCI_OP_USBSTS);
    uint32_t hcc1 = REG32(g_xhci_bar0 + XHCI_CAP_HCCPARAMS1);

    cprintf("xHCI USB 3.0 Controller (PCIe Port 0, Bus 01:00.0):\n");
    cprintf("  Controller:        VIA Technologies VL805-Q6 (1106:3483)\n");
    cprintf("  Specification:     xHCI v%x.%x\n", g_hci_version >> 8, g_hci_version & 0xFFu);
    cprintf("  Operational State: %s (USBCMD=0x%08x, USBSTS=0x%08x)\n",
            (sts & XHCI_STS_HCH) ? "HALTED" : "RUNNING", (unsigned)cmd, (unsigned)sts);
    cprintf("  Capabilities:      HCCPARAMS1=0x%08x (PPC=%u, CSZ=%u, xECP=0x%x)\n",
            (unsigned)hcc1, (unsigned)((hcc1 >> 3) & 1), (unsigned)g_context_size, (unsigned)((hcc1 >> 8) & 0xFF));
    cprintf("  Downstream Ports:  %u Type-A ports (J11/J12)\n", (unsigned)g_max_ports);
    cprintf("  Device Slots:      %u supported, %u enabled\n",
            (unsigned)g_max_slots, (unsigned)((g_max_slots > XHCI_MAX_SLOTS) ? XHCI_MAX_SLOTS : g_max_slots));
    cprintf("  Context Size:      %u bytes\n", (unsigned)g_context_size);
    cprintf("  BAR0 MMIO Address: 0x%lx\n", (unsigned long)g_xhci_bar0);
}

void xhci_cmd_ports(void) {
    if (!g_xhci_present) {
        if (xhci_init() != 0) {
            cprintf("usb ports: xHCI not available\n");
            return;
        }
    }

    cprintf("xHCI Root Hub Ports:\n");
    cprintf("Port  Status     Speed             Power   PORTSC      Details\n");
    cprintf("----  ---------  ----------------  ------  ----------  -------------------------\n");

    ylock_acquire(&g_xhci_lock);
    for (uint8_t p = 1; p <= g_max_ports; p++) {
        uintptr_t preg = g_xhci_op_base + XHCI_OP_PORTSC_BASE + (p - 1u) * 0x10u;
        uint32_t portsc = REG32(preg);

        bool ccs = (portsc & XHCI_PORT_CCS) != 0;
        bool ped = (portsc & XHCI_PORT_PED) != 0;
        bool pp  = (portsc & XHCI_PORT_PP) != 0;
        uint8_t speed = (portsc >> XHCI_PORT_SPEED_SHIFT) & 0x0Fu;

        const char *speed_str = !ccs ? "-" :
                                (speed == XHCI_SPEED_SUPER) ? "SuperSpeed 5G" :
                                (speed == XHCI_SPEED_HIGH)  ? "High-Speed 480M" :
                                (speed == XHCI_SPEED_FULL)  ? "Full-Speed 12M" :
                                (speed == XHCI_SPEED_LOW)   ? "Low-Speed 1.5M" : "Unknown";

        const char *status_str = !ccs ? "Empty" : (ped ? "Connected" : "Disabled");

        const char *dev_info = "";
        for (uint8_t s = 1; s <= XHCI_MAX_SLOTS; s++) {
            if (g_devices[s].present && g_devices[s].root_port == p && g_devices[s].parent_slot == 0) {
                if (g_devices[s].is_hub) dev_info = "USB 2.0 Hub (Onboard)";
                else if (g_devices[s].has_hid_keyboard) dev_info = "USB Keyboard (HID)";
                else if (g_devices[s].has_hid_mouse) dev_info = "USB Mouse (HID)";
                else dev_info = "USB Device";
                break;
            }
        }

        cprintf(" %2u   %-9s  %-16s  %-6s  0x%08x  %s\n",
                (unsigned)p, status_str, speed_str, pp ? "ON" : "OFF", (unsigned)portsc, dev_info);
    }
    ylock_release(&g_xhci_lock);
}

static void xhci_print_tree_node(uint8_t slot, int depth) {
    const xhci_device_t *d = &g_devices[slot];
    const char *class_str = d->is_hub ? "Hub" :
                            (d->has_hid_keyboard && d->has_hid_mouse) ? "HID (Kbd+Mouse)" :
                            d->has_hid_keyboard ? "HID (Keyboard)" :
                            d->has_hid_mouse ? "HID (Mouse)" :
                            (d->class_code == 3) ? "HID" : "Device";
    const char *drv_str = d->is_hub ? "hub" :
                          (d->class_code == 3 || d->has_hid_keyboard || d->has_hid_mouse) ? "usbhid" : "usb";
    for (int i = 0; i < depth; i++) cprintf("    ");
    cprintf("|__ Port %u: Dev %u, If 0, Class=%s, Driver=%s, %04x:%04x\n",
            (unsigned)d->port_num, (unsigned)slot,
            class_str, drv_str, (unsigned)d->vid, (unsigned)d->pid);
    if (d->is_hub) {
        for (uint8_t c = 1; c <= XHCI_MAX_SLOTS; c++) {
            if (g_devices[c].present && g_devices[c].parent_slot == slot) {
                xhci_print_tree_node(c, depth + 1);
            }
        }
    }
}

void xhci_cmd_tree(void) {
    if (!g_xhci_present) {
        if (xhci_init() != 0) {
            cprintf("usb tree: xHCI not available\n");
            return;
        }
    }

    cprintf("xHCI USB Device Tree:\n");
    cprintf("/:  Bus 01.Port 1: Dev 1, Class=root_hub, xHCI Root Hub, %u Ports\n", (unsigned)g_max_ports);

    ylock_acquire(&g_xhci_lock);
    int count = 0;
    for (uint8_t s = 1; s <= XHCI_MAX_SLOTS; s++) {
        if (!g_devices[s].present || g_devices[s].parent_slot != 0) continue;
        count++;
        xhci_print_tree_node(s, 1);
    }
    ylock_release(&g_xhci_lock);

    if (count == 0) {
        cprintf("    (No devices currently enumerated)\n");
    }
}

void xhci_cmd_kbd(void) {
    if (!g_xhci_present) {
        cprintf("kbd: xHCI controller not present\n");
        return;
    }
    ylock_acquire(&g_xhci_lock);
    bool online = g_kbd_online;
    uint8_t first_slot = 0;
    uint16_t first_vid = 0, first_pid = 0;
    usbkbd_xlate_t first_xl;
    memset(&first_xl, 0, sizeof(first_xl));
    uint32_t kcount = 0;
    uint8_t kslots[XHCI_MAX_KBDS];
    uint16_t kvids[XHCI_MAX_KBDS], kpids[XHCI_MAX_KBDS], kmps[XHCI_MAX_KBDS];
    uint8_t kdcis[XHCI_MAX_KBDS];
    for (uint32_t i = 0; i < XHCI_MAX_KBDS; i++) {
        if (!g_kbds[i].active) continue;
        uint8_t s = g_kbds[i].slot_id;
        kslots[kcount] = s;
        kvids[kcount] = g_devices[s].vid;
        kpids[kcount] = g_devices[s].pid;
        kmps[kcount] = g_kbds[i].mps;
        kdcis[kcount] = g_kbds[i].dci;
        if (kcount == 0) {
            first_slot = s;
            first_vid = g_devices[s].vid;
            first_pid = g_devices[s].pid;
            first_xl = g_kbds[i].xl;
        }
        kcount++;
    }
    ylock_release(&g_xhci_lock);

    cprintf("USB HID Keyboard Status:\n");
    cprintf("  State:       %s\n", online ? "ONLINE" : "No keyboard detected");
    if (online) {
        cprintf("  Device Slot: Slot %u (VID=%04x PID=%04x)\n", (unsigned)first_slot, first_vid, first_pid);
        for (uint32_t i = 0; i < kcount; i++) {
            cprintf("  Active Kbd:  Slot %u (VID=%04x PID=%04x, DCI %u, MPS %u)\n",
                    (unsigned)kslots[i], kvids[i], kpids[i], (unsigned)kdcis[i], (unsigned)kmps[i]);
        }
        cprintf("  Protocol:    Boot Protocol (8-byte reports)\n");
        cprintf("  Modifiers:   0x%02x (Shift:%u Ctrl:%u Alt:%u Super:%u)\n",
                first_xl.mods,
                (first_xl.mods & 0x22) ? 1 : 0,
                (first_xl.mods & 0x11) ? 1 : 0,
                (first_xl.mods & 0x44) ? 1 : 0,
                (first_xl.mods & 0x88) ? 1 : 0);
        char hint[16];
        usbkbd_compose_hint(&first_xl, hint, sizeof(hint));
        cprintf("  Compose:     %s (state=%u)\n", hint[0] ? hint : "inactive", first_xl.compose);
        cprintf("  Typematic:   delay=%u ms, repeat=%u ms\n", USBKBD_REPEAT_DELAY, USBKBD_REPEAT_EVERY);
    }
}

void xhci_cmd_mouse(const char *arg) {
    if (!g_xhci_present) {
        cprintf("mouse: xHCI controller not present\n");
        return;
    }
    ylock_acquire(&g_xhci_lock);
    bool online = g_mouse_online;
    uint8_t slot = 0;
    uint16_t vid = 0, pid = 0;
    for (uint32_t i = 0; i < XHCI_MAX_MICE; i++) {
        if (g_mice[i].active) {
            slot = g_mice[i].slot_id;
            vid = g_devices[slot].vid;
            pid = g_devices[slot].pid;
            break;
        }
    }
    int x = g_mouse_x;
    int y = g_mouse_y;
    uint8_t btns = g_mouse_buttons;
    int wheel = g_mouse_wheel;
    ylock_release(&g_xhci_lock);

    cprintf("USB HID Mouse Status:\n");
    cprintf("  State:       %s\n", online ? "ONLINE" : "No mouse detected");
    if (!online) return;
    cprintf("  Device Slot: Slot %u (VID=%04x PID=%04x)\n", (unsigned)slot, vid, pid);
    cprintf("  Coordinates: X=%d Y=%d | Buttons: 0x%02x | Wheel: %d\n", x, y, btns, wheel);

    if (arg && strcmp(arg, "test") == 0) {
        cprintf("\nInteractive Mouse Test (press any key to exit)...\n");
        while (!console_has_char()) {
            xhci_poll();
            char left   = (g_mouse_buttons & 1u) ? 'L' : ' ';
            char middle = (g_mouse_buttons & 4u) ? 'M' : ' ';
            char right  = (g_mouse_buttons & 2u) ? 'R' : ' ';

            cprintf("\rMouse: X=%4d Y=%4d | Buttons: [%c%c%c] | Wheel: %4d ",
                    g_mouse_x, g_mouse_y, left, middle, right, g_mouse_wheel);
            time_delay_us(40000); /* 25 Hz update */
        }
        (void)console_getc();
        cprintf("\n");
    }
}
