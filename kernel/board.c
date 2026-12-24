#include "kernel/llp_node.h"
#include "kernel/device.h"
#include "lugalos_config.h"
#include "drivers/uart.h"
#include "drivers/uart_net.h"
#include "drivers/usb_cdc.h"
#include "drivers/lcd7.h"
#include "drivers/lcdterm.h"
#include "drivers/i2c_rtc.h"
#include "drivers/i2c_bus.h"
#include "drivers/bme280.h"
#include "drivers/sensor_hub.h"
#include "drivers/at24c32.h"
#include "drivers/block.h"
#include "kernel/console.h"
#include "kernel/sched.h"
#include "kernel/printk.h"
#if defined(CONFIG_BOARD_TAB5)
#include "kernel/power.h"
#endif
#if defined(CONFIG_BOARD_RP2350)
#include "arch/rp2350_bootrom.h"
#if CONFIG_ENABLE_SPISD
#include "drivers/spisd.h"
#endif
#include "drivers/enc28j60.h"
#endif

#if defined(CONFIG_BOARD_ESP32P4)
#include "drivers/emac_esp32p4.h"
#include "drivers/sdmmc.h"
#endif

#if defined(CONFIG_BOARD_VISIONFIVE2)
#include "arch/sbi.h"
#include "drivers/sdmmc.h"
#include "drivers/emac_jh7110.h"
#include "drivers/pcie_jh7110.h"
#include "drivers/nvme.h"
#include "drivers/xhci.h"
#include "drivers/hdmi_jh7110.h"
#elif !defined(CONFIG_BOARD_RP2350) && !defined(CONFIG_BOARD_ESP32P4) && !defined(CONFIG_BOARD_ESP32C6)
#include "drivers/virtio_console.h"
#include "drivers/virtio_blk.h"
#include "drivers/virtio_net.h"
#endif

/* Per-board device tables.
 *
 * This file exists so that "which hardware does this board have" is a table
 * in one place rather than `#if defined(CONFIG_BOARD_RP2350)` blocks spliced
 * through kernel_main()'s boot sequence. The #ifs did not disappear -- they
 * were never going to, since CMake compiles a different driver set per board
 * -- but they are now confined to the declarations below instead of
 * interleaving with initialization order and 9P link policy.
 */

/* The executable region a U-mode task needs RX access to (B3).
 *
 * Must be a power-of-two-sized, self-aligned block for NAPOT, so these are
 * whole memory-map regions rather than tight bounds around .text. Coarse but
 * honest: the grant is execute+read only, so a task can run kernel code (it
 * still cannot execute a single privileged instruction) and read constants,
 * but cannot modify anything. Tight per-task code regions need user programs
 * linked separately, which is B6's ELF work. */
extern char _utext_start[];

void board_text_region(uintptr_t *base, uintptr_t *size) {
    /* The dedicated U-mode-executable page (linker: .utext), not the kernel's
     * text. Granting U-mode execute on kernel .text would stop the kernel
     * executing it under Sv39, since S-mode may not fetch instructions from a
     * page marked U. Invisible under PMP, fatal under paging -- so one page
     * of code that U-mode owns, on both. */
    *base = (uintptr_t)_utext_start;
    *size = 4096;
}

#if defined(CONFIG_BOARD_RP2350)
extern char _st7735text_start[];

void board_st7735_text_region(uintptr_t *base, uintptr_t *size) {
    *base = (uintptr_t)_st7735text_start;
    *size = 4096;
}

extern char _lcdtermtext_start[];

/* 36.6a: the screen terminal's region, linker/rp2350.ld's .lcdtermtext. 64 KB
 * NAPOT aligned, a NAPOT size, and the linker asserts the code and font fit. */
void board_lcdterm_text_region(uintptr_t *base, uintptr_t *size) {
    *base = (uintptr_t)_lcdtermtext_start;
    *size = 65536;
}

extern char _kbdtext_start[];

/* 36.8: the USB keyboard task's region, linker/rp2350.ld's .kbdtext. */
void board_kbd_text_region(uintptr_t *base, uintptr_t *size) {
    *base = (uintptr_t)_kbdtext_start;
    *size = 8192;
}

extern char _blktext_start[];

void board_blk_text_region(uintptr_t *base, uintptr_t *size) {
    *base = (uintptr_t)_blktext_start;
    *size = 4096;
}

extern char _usbtext_start[];

void board_usb_text_region(uintptr_t *base, uintptr_t *size) {
    *base = (uintptr_t)_usbtext_start;
    *size = 4096;
}

extern char _clocktext_start[];

void board_clock_text_region(uintptr_t *base, uintptr_t *size) {
    *base = (uintptr_t)_clocktext_start;
    *size = 4096;
}
#endif

/* Returns the board-configured UART0 base address (CONFIG_UART0_BASE). */
uintptr_t board_uart_base(void) {
    return CONFIG_UART0_BASE;
}

/* --- probe/get adapters ---
 * Several drivers predate the registry and return void from their init, or
 * expose their object under a differently-shaped accessor. These thin shims
 * adapt them rather than churning every driver's public signature. */

/* Reports whether a chip actually answered, not merely that the probe ran.
 *
 * This returned 0 unconditionally, so /proc/devices listed the RTC as
 * "present" on a board where nothing was on the bus -- which is exactly the
 * board where someone reads that line to find out. It cost a real
 * investigation: the registry said present, the kernel log said nothing had
 * been detected, and both were telling the truth about different things. */
static int probe_i2c_rtc(void)  { i2c_rtc_init();  return i2c_rtc_is_detected() ? 0 : -1; }
static int probe_at24c32(void)  { at24c32_init();  return 0; }
/* Q4: like the RTC above, reports whether a part actually answered rather
 * than whether the probe ran -- on a sensor persona, /proc/devices saying
 * "sensor present" when nothing is on the bus is precisely the lie that
 * costs an afternoon. Runs before i2c_task_start(), so it reaches the bus
 * directly; every later read goes through the shared task. */
static int probe_bme280(void)   {
    sensor_hub_init();
    if (sensor_hub_device_count() == 0) return -1;
    if (bme280_is_detected()) {
        bme280_register_sources();
    }
    sensor_hub_register_sources();     /* every other channel the hub's devices provide (45.11) */
    return 0;
}
/* Like probe_i2c_rtc() above: reports whether there is a device, not whether
 * the probe ran. The QEMU targets and the ESP32-P4 compile drivers/usb_cdc.c
 * down to stubs, and this used to register `usb` as present on all of them --
 * a bindable console (`console-bind "usb"`) that discards every byte, which
 * is the one way to lose a terminal with no message to say what happened. */
static int probe_usb_cdc(void)  { usb_cdc_init();  return usb_cdc_present() ? 0 : -1; }

/* Console devices, exposed so the console stream can be bound to one by name
 * at runtime (B4). `uart` is the boot console: already initialised during
 * bootstrap, so it has no probe. */
static console_dev_t g_uart_console = { .putc = uart_putc };
static void *get_uart_console(void) { return &g_uart_console; }

static console_dev_t g_usb_console = { .putc = usb_cdc_putc };
static void *get_usb_console(void)  { return &g_usb_console; }

static void *get_uart_slip(void)  { return uart_slip_get_link(); }
static void *get_uart_demux(void) { return uart_demux_get_link(); }

#if defined(CONFIG_BOARD_RP2350)
/* usb_cdc_get_net_link() already returns NULL off-RP2350, but ACM1/EP4 only
 * has a data path on this board, so it is only registered here. */
static void *get_usb_net(void) { return usb_cdc_get_net_link(); }
#if CONFIG_ENABLE_SPISD
/* The SD card as a registry entry, so `/proc/devices` and `ls /dev` agree
 * with what actually mounted. QEMU's virtio block device has been listed
 * since B0; the RP2350 card never was, which nobody noticed while the only
 * personas with a card were also the ones with a display to look at. On the
 * gateway persona -- a file server whose entire job is that card -- a disk
 * missing from the device list is a question waiting to be asked. Already
 * probed by the time this runs (kernel_main() initialises it before
 * dev_probe_all()), so there is no probe hook: just the accessor. */
static void *get_spisd(void) { return spisd_get_device(); }
#endif
#if defined(CONFIG_ETH_CS_GPIO)
/* The ENC28J60 on the gateway persona's SPI0. A netif: everything above it
 * (TCP, the 9P server) is handled by net/stack.c, reached through DEV_KIND_NETIF. */
static int   probe_enc28j60(void) { return enc28j60_init(); }
static void *get_enc28j60(void)   { return enc28j60_get_netif(); }
#endif
#elif defined(CONFIG_BOARD_ESP32C6)
/* ESP32-C6 network interface. */
#elif defined(CONFIG_BOARD_ESP32P4)
/* The P4's Ethernet MAC and the IP101GRI it drives over RMII. A netif like
 * ENC28J60 above. */
static int   probe_emac(void) { return emac_netif_init(); }
static void *get_emac(void)   { return emac_get_netif(); }
/* The microSD card in the NANO's slot, and this board's block device.
 * The driver initialises the card on first ask. */
static void *get_sdmmc(void)  { return sdmmc_get_device(); }
#elif defined(CONFIG_BOARD_VISIONFIVE2)
static int   probe_emac(void) { return emac_netif_init(); }
static void *get_emac(void)   { return emac_get_netif(); }
static void *get_sdmmc(void)  { return sdmmc_get_device(); }
#else
static int   probe_virtio_console(void) { return virtio_console_init(); }
static void *get_virtio_console(void)   { return virtio_console_get_link(); }
static int   probe_virtio_blk(void)     { return virtio_blk_init(); }
static void *get_virtio_blk(void)       { return virtio_blk_get_device(); }
static int   probe_virtio_net(void)     { return virtio_net_init(); }
static void *get_virtio_net(void)       { return virtio_net_get_netif(); }
static void *get_llp(void)              { return llp_node_p9_link(); }
#endif

/* --- The tables ---
 * Order matters: dev_probe_all() probes in registration order, and this
 * order reproduces kernel_main()'s pre-B0 sequence (rtc -> eeprom -> usb)
 * so the change is a refactor, not a reordering.
 *
 * The two virtio probes match on REG_DEVICE_ID (block=2, console=3), so they
 * cannot claim each other's MMIO slot regardless of which runs first --
 * checked before moving virtio_console's probe earlier than it used to run
 * (it was previously initialized after vfs_server_init()). */

static const dev_driver_t dev_rtc = {
    .name = "rtc", .kind = DEV_KIND_CLOCK, .probe = probe_i2c_rtc,
};
static const dev_driver_t dev_eeprom = {
    .name = "eeprom", .kind = DEV_KIND_EEPROM, .probe = probe_at24c32,
};
static const dev_driver_t dev_bme280 = {
    .name = "sensor", .kind = DEV_KIND_SENSOR, .probe = probe_bme280,
};
static const dev_driver_t dev_usb = {
    .name = "usb", .kind = DEV_KIND_CONSOLE, .wire = DEV_WIRE_ACM0, .probe = probe_usb_cdc,
    .get = get_usb_console,
};
static const dev_driver_t dev_uart = {
    .name = "uart", .kind = DEV_KIND_CONSOLE, .wire = DEV_WIRE_UART0, .get = get_uart_console,
};

#if defined(LCDTERM_PRESENT)
/* The RP2350-LCD-7's panel as a
 * console. It tees everything to the UART path, so it holds UART0 exactly as
 * `uart` does -- which keeps `p9serve` off a wire that console text is being
 * written to. No probe: the registry is probed before the panel starts, and
 * lcdterm_console_putc() draws nothing until then. The kernel binds to it once
 * lcd7_init() succeeds (kernel/main.c). */
static console_dev_t g_lcd_console = { .putc = lcdterm_console_putc };
static void *get_lcd_console(void) { return &g_lcd_console; }
static const dev_driver_t dev_lcd = {
    .name = "lcd", .kind = DEV_KIND_CONSOLE, .wire = DEV_WIRE_UART0, .get = get_lcd_console,
};
#endif

/* UART-backed 9P links: present unconditionally (the UART itself is brought
 * up during early boot bootstrap, before the registry exists), but WITHOUT
 * DEV_F_BACKGROUND_9P -- they share a wire with the console, so they stay
 * behind the explicit `p9serve` / `p9share` commands. */
static const dev_driver_t dev_uartslip = {
    .name = "uartslip", .kind = DEV_KIND_P9LINK, .wire = DEV_WIRE_UART0, .get = get_uart_slip,
};
static const dev_driver_t dev_uartdemux = {
    .name = "uartdemux", .kind = DEV_KIND_P9LINK, .flags = DEV_F_SHARES_WIRE,
    .wire = DEV_WIRE_UART0, .get = get_uart_demux,
};

#if defined(CONFIG_BOARD_RP2350)
/* ACM1 as a *console*, in addition to `usbnet` which is the same wire as a 9P
 * link . Both paths already existed in drivers/usb_cdc.c -- EP4 has a
 * write for 9P frames and this wraps it a byte at a time -- so the interface
 * that was only ever a network port can now be handed the terminal instead.
 * The two are mutually exclusive by construction: same wire, one holder.
 *
 * ACM0 is deliberately not bindable this way and stays the console. It is the
 * port a host connects to by convention and the one flash.py touches, so
 * making it stealable would mean a boot script could lock the operator out of
 * the machine it is booting. */
static void usbnet_console_putc(char c) {
    uint8_t b = (uint8_t)c;
    usb_cdc_write_net(&b, 1);
}
static console_dev_t g_usbnet_console = { .putc = usbnet_console_putc };
static void *get_usbnet_console(void) { return &g_usbnet_console; }

static const dev_driver_t dev_usbnetcon = {
    .name = "usbcon", .kind = DEV_KIND_CONSOLE, .wire = DEV_WIRE_ACM1,
    .get = get_usbnet_console,
};

#if CONFIG_ENABLE_SPISD
static const dev_driver_t dev_spisd = {
    .name = "sdblk", .kind = DEV_KIND_BLOCK, .get = get_spisd,
};
#endif
#if defined(CONFIG_UART1_BASE)
/* N5: the downlink. Deliberately WITHOUT DEV_F_BACKGROUND_9P -- on this wire
 * the gateway is the client and the board at the other end is the server, so
 * nothing here needs to answer inbound requests. It also keeps a background
 * slot free: P9_LINK_MAX_BACKGROUND is 2, and usbnet plus whatever Ethernet
 * link this persona carries are what fill it. */
static void *get_uart1(void) { return uart1_get_link(); }
static const dev_driver_t dev_uart1 = {
    .name = "uart1", .kind = DEV_KIND_P9LINK, .get = get_uart1,
};
#endif
/* An Ethernet 9P link was registered here directly (N4's `w5500net`) and
 * went with the part when the W5500 was removed,
 * so its device WAS a p9_link_t. The ENC28J60 (dev_enc28j60, below) hands
 * over Ethernet frames instead, registers as DEV_KIND_NETIF, and TCP is
 * net/stack.c's job from there; an accepted connection becomes a
 * `p9_link_t` (`tcpnet`) once the stack itself registers one, same as it
 * already does on the QEMU targets. */
static const dev_driver_t dev_usbnet = {
    .name = "usbnet", .kind = DEV_KIND_P9LINK, .flags = DEV_F_BACKGROUND_9P, .wire = DEV_WIRE_ACM1,
    .get = get_usb_net,
};
#if defined(CONFIG_LLP)
/* 9P over LLP to a radio on UART0 (header H7), once `llp host` has started the
 * node: it takes the wire over from the console. */
static void *get_llp(void) { return llp_node_p9_link(); }
static const dev_driver_t dev_llp = {
    .name = "llp", .kind = DEV_KIND_P9LINK, .wire = DEV_WIRE_UART0, .get = get_llp,
};
#endif
#if defined(CONFIG_ETH_CS_GPIO)
static const dev_driver_t dev_enc28j60 = {
    .name = "enc0", .kind = DEV_KIND_NETIF,
    .probe = probe_enc28j60, .get = get_enc28j60,
};
#endif
#elif defined(CONFIG_BOARD_ESP32C6)
/* 45.4: a stated emptiness, as the P4's was at E2 -- see the declarations above.
 * 49.3: except 9P over LLP, once `llp radio` has armed it on the USB port. */
static void *get_llp(void) { return llp_node_p9_link(); }
static const dev_driver_t dev_llp = {
    .name = "llp", .kind = DEV_KIND_P9LINK, .get = get_llp,
};
#elif defined(CONFIG_BOARD_ESP32P4)
/* ESP32-P4 device table: registers the EMAC network interface and SDMMC block
 * device. Unconditionally registered devices cover the rest. */
static const dev_driver_t dev_emac = {
    .name = "eth0", .kind = DEV_KIND_NETIF,
    .probe = probe_emac, .get = get_emac,
};
static const dev_driver_t dev_sdmmc = {
    .name = "sdblk", .kind = DEV_KIND_BLOCK, .get = get_sdmmc,
};
/* 9P over LLP to the board's C6, once `llp host` has started the node. */
static void *get_llp(void) { return llp_node_p9_link(); }
static const dev_driver_t dev_llp = {
    .name = "llp", .kind = DEV_KIND_P9LINK, .get = get_llp,
};
#elif defined(CONFIG_BOARD_VISIONFIVE2)
static const dev_driver_t dev_emac = {
    .name = "eth0", .kind = DEV_KIND_NETIF,
    .probe = probe_emac, .get = get_emac,
};
static const dev_driver_t dev_sdmmc = {
    .name = "sdblk", .kind = DEV_KIND_BLOCK, .get = get_sdmmc,
};
static void *get_nvme(void) { return (void *)nvme_get_device(); }
static const dev_driver_t dev_nvme = {
    .name = "nvme0", .kind = DEV_KIND_BLOCK, .get = get_nvme,
};
#else
static const dev_driver_t dev_vconsole = {
    .name = "vconsole", .kind = DEV_KIND_P9LINK, .flags = DEV_F_BACKGROUND_9P, .wire = DEV_WIRE_VIRTIO,
    .probe = probe_virtio_console, .get = get_virtio_console,
};
/* 49.2: 9P over LLP, once `llp host|radio` has started the node -- until
 * then get() returns NULL and the name resolves to nothing. Same wire as
 * `vconsole`: LLP takes the channel over, and the claim says so. */
static const dev_driver_t dev_llp = {
    .name = "llp", .kind = DEV_KIND_P9LINK, .wire = DEV_WIRE_VIRTIO, .get = get_llp,
};
static const dev_driver_t dev_vblk = {
    .name = "vblk", .kind = DEV_KIND_BLOCK,
    .probe = probe_virtio_blk, .get = get_virtio_blk,
};
/* VirtIO network interface. Matches virtio device id 1. */
static const dev_driver_t dev_vnet = {
    .name = "vnet", .kind = DEV_KIND_NETIF,
    .probe = probe_virtio_net, .get = get_virtio_net,
};
#endif

/* Console input sources.
 * The RP2350's uart_has_char()/uart_getc() used to open-code two sources, the
 * serial UART and USB CDC; they are registered separately here, in the order
 * the old code polled them, so the console pump reads them exactly as before
 * -- and a third (the USB keyboard) is one more registration, not a third
 * `if`. Every other board keeps its single source. */
#if defined(CONFIG_BOARD_RP2350)
static bool usb_input_has_char(void) {
    if (!usb_cdc_task_alive()) usb_cdc_task();   /* see uart_has_char() */
    return usb_cdc_has_char();
}
static int usb_input_getc(void) {
    return usb_cdc_has_char() ? (int)(unsigned char)usb_cdc_getc() : -1;
}
static const console_input_t g_in_uart = { "uart", uart_serial_has_char, uart_serial_getc, 0, 0, false };
static const console_input_t g_in_usb  = { "usb", usb_input_has_char, usb_input_getc, usb_cdc_peek_interrupt, 0, false };
#else
static int uart_input_getc(void) {
    return uart_has_char() ? (int)(unsigned char)uart_getc() : -1;
}
static const console_input_t g_in_uart = { "uart", uart_has_char, uart_input_getc, uart_peek_interrupt, 0, false };
#endif

void board_register_devices(void) {
    (void)console_input_register(&g_in_uart);
#if defined(CONFIG_BOARD_RP2350)
    (void)console_input_register(&g_in_usb);
#endif
    dev_register(&dev_rtc);
    dev_register(&dev_bme280);
    dev_register(&dev_eeprom);
    dev_register(&dev_usb);
    dev_register(&dev_uart);
#if defined(LCDTERM_PRESENT)
    dev_register(&dev_lcd);
#endif
    dev_register(&dev_uartslip);
    dev_register(&dev_uartdemux);
#if defined(CONFIG_BOARD_RP2350)
    dev_register(&dev_usbnet);
    dev_register(&dev_usbnetcon);
#if CONFIG_ENABLE_SPISD
    dev_register(&dev_spisd);
#endif
#if defined(CONFIG_UART1_BASE)
    dev_register(&dev_uart1);
#endif
#if defined(CONFIG_ETH_CS_GPIO)
    dev_register(&dev_enc28j60);
#endif
#if defined(CONFIG_LLP)
    dev_register(&dev_llp);
#endif
#elif defined(CONFIG_BOARD_ESP32C6)
    /* Nothing beyond the unconditional entries above (45.4), and LLP (49.3). */
    dev_register(&dev_llp);
#elif defined(CONFIG_BOARD_ESP32P4)
    dev_register(&dev_emac);
    dev_register(&dev_sdmmc);
    dev_register(&dev_llp);
#elif defined(CONFIG_BOARD_VISIONFIVE2)
    dev_register(&dev_emac);
    dev_register(&dev_sdmmc);
    (void)jh7110_pcie_init();
    (void)xhci_init();
    (void)jh7110_hdmi_init();
    if (nvme_init() == 0) {
        dev_register(&dev_nvme);
    }
#else
    dev_register(&dev_vconsole);
    dev_register(&dev_llp);
    dev_register(&dev_vblk);
    dev_register(&dev_vnet);
#endif
}

/* See kernel/device.h. Only RP2350 has something to ask; the QEMU targets have
 * no reset path this kernel can reach, and saying so is better than pretending
 * to reboot and continuing. */
#if defined(CONFIG_BOARD_ESP32C6)
/* 49.5: the C6's ROM restarts the whole system -- IDF's
 * esp_rom_software_reset_system(), `software_reset` in esp_rom's
 * esp32c6.rom.ld (0x40000090). The ROM's own address on purpose, not a linked
 * symbol: the radio's ROM scripts rename what they import (45.6), and this is
 * the kernel's, used once, on the way down. */
#define C6_ROM_SOFTWARE_RESET 0x40000090u
/* LP_AON_SYS_CFG_REG (lp_aon_reg.h): always-on, so it survives the reset, and
 * bit 30 tells the ROM to enter its download mode instead of booting -- what a
 * board with no reachable BOOT strap (the C6-MINI behind a P4) needs. Nothing
 * but a power cycle or a CHIP_PU reset clears it by itself -- not the ROM, not
 * esptool's reset over USB-JTAG -- so a plain reboot clears it explicitly. */
#define C6_LP_AON_SYS_CFG      0x600B1034u
#define C6_FORCE_DOWNLOAD_BOOT (1u << 30)

static void c6_reset(bool download) {
    if (download) *(volatile uint32_t *)C6_LP_AON_SYS_CFG |= C6_FORCE_DOWNLOAD_BOOT;
    else *(volatile uint32_t *)C6_LP_AON_SYS_CFG &= ~C6_FORCE_DOWNLOAD_BOOT;
    uart_flush_critical();
    ((void (*)(void))C6_ROM_SOFTWARE_RESET)();
}

bool board_reset_download(void) {
    c6_reset(true);
    return false;                      /* not reached */
}
#else
bool board_reset_download(void) { return false; }
#endif

#if defined(CONFIG_BOARD_ESP32P4)
/* The P4's ROM restarts the whole system: IDF's esp_rom_software_reset_system(),
 * `software_reset` in esp32p4.rom.ld, the same address on every revision. Its
 * own address on purpose, as the C6's above. The loader (arch/riscv/esp32p4/loader.c)
 * then picks the slot again. */
#define P4_ROM_SOFTWARE_RESET 0x4fc00094u
#endif

#if defined(CONFIG_BOARD_VISIONFIVE2)
/* U-Boot's booti (`dm_remove_devices_flags(DM_REMOVE_ACTIVE_ALL)`) calls
 * `designware_i2c_remove()` on `i2c5` (0x12050000), which gates off
 * `JH7110_I2C5_CLK_APB` (SYSCRG + 0x23c) and asserts `RSTN_U5_DW_I2C_APB`
 * (bit 17 of SYSCRG_RESET_ASSERT2 at SYSCRG + 0x300), wiping the I2C5
 * controller's registers. OpenSBI's `pm_system_reset()` only re-enables the
 * APB clock before talking to the AXP15060 PMIC (0x36 on I2C5), so we must
 * deassert I2C5's reset and restore its 100 kHz master configuration (49.5 MHz
 * apb12 clock) before invoking `sbi_system_reset()`. */
static void vf2_pmic_i2c5_reinit(void) {
    volatile uint32_t *syscrg_i2c5_clk = (volatile uint32_t *)0x1302023cUL;
    volatile uint32_t *syscrg_rst_assert2 = (volatile uint32_t *)0x13020300UL;
    volatile uint32_t *syscrg_rst_status2 = (volatile uint32_t *)0x13020310UL;
    const uint32_t rst_mask = (1u << 17); /* RSTN_U5_DW_I2C_APB = 81 */

    *syscrg_i2c5_clk |= (1u << 31);
    *syscrg_rst_assert2 &= ~rst_mask;
    for (uint32_t i = 0; i < 10000; i++) {
        if ((*syscrg_rst_status2 & rst_mask) != 0) break;
    }

    uintptr_t i2c5 = 0x12050000UL;
    *(volatile uint32_t *)(i2c5 + 0x6c) = 0;    /* DW_IC_ENABLE = 0 */
    *(volatile uint32_t *)(i2c5 + 0x14) = 219;  /* DW_IC_SS_SCL_HCNT (100 kHz @ 49.5 MHz) */
    *(volatile uint32_t *)(i2c5 + 0x18) = 219;  /* DW_IC_SS_SCL_LCNT */
    *(volatile uint32_t *)(i2c5 + 0x1c) = 60;   /* DW_IC_FS_SCL_HCNT */
    *(volatile uint32_t *)(i2c5 + 0x20) = 130;  /* DW_IC_FS_SCL_LCNT */
    *(volatile uint32_t *)(i2c5 + 0x7c) = 15;   /* DW_IC_SDA_HOLD (300 ns @ 49.5 MHz) */
    *(volatile uint32_t *)(i2c5 + 0x38) = 0;    /* DW_IC_RX_TL */
    *(volatile uint32_t *)(i2c5 + 0x3c) = 0;    /* DW_IC_TX_TL */
    *(volatile uint32_t *)(i2c5 + 0x30) = 0;    /* DW_IC_INTR_MASK */
    *(volatile uint32_t *)(i2c5 + 0x00) = 0x63; /* DW_IC_CON: master, 7-bit, SS, restart, slave_dis */
    *(volatile uint32_t *)(i2c5 + 0x6c) = 1;    /* DW_IC_ENABLE = 1 */
}
#endif

bool board_reset(void) {
#if defined(CONFIG_BOARD_RP2350)
    return rp2350_reboot();
#elif defined(CONFIG_BOARD_ESP32C6)
    c6_reset(false);
    return false;                      /* not reached */
#elif defined(CONFIG_BOARD_ESP32P4)
    uart_flush_critical();
    ((void (*)(void))P4_ROM_SOFTWARE_RESET)();
    return false;                      /* not reached */
#elif defined(CONFIG_BOARD_VISIONFIVE2)
    uart_flush_critical();
    vf2_pmic_i2c5_reinit();
    sbi_system_reset(SBI_SRST_RESET_TYPE_COLD_REBOOT, SBI_SRST_RESET_REASON_NONE);
    return false;                      /* not reached */
#else
    return false;
#endif
}

bool board_shutdown(void) {
#if defined(CONFIG_BOARD_VISIONFIVE2)
    task_sleep_ms(200);                /* let in-flight SD/NVMe writes settle */
    uart_flush_critical();
    vf2_pmic_i2c5_reinit();
    sbi_system_reset(SBI_SRST_RESET_TYPE_SHUTDOWN, SBI_SRST_RESET_REASON_NONE);
    return false;                      /* not reached */
#elif defined(CONFIG_BOARD_TAB5)
    uart_flush_critical();
    return power_shutdown("shutdown");
#else
    return false;
#endif
}

/* accepted: a pending reset's mode and delay, set by whoever asks; two
 * requests at once leave the last one's. */
static bool g_reset_download;
static uint32_t g_reset_ms;

static void reset_task(void *arg) {
    (void)arg;
    task_sleep_ms(g_reset_ms);
    printk("[Reboot] Restarting%s, as /dev/reboot was asked to...\n",
           g_reset_download ? " into the ROM's download mode" : "");
    if (g_reset_download) (void)board_reset_download();
    else (void)board_reset();
}

bool board_reset_later(bool download, uint32_t ms) {
#if defined(CONFIG_BOARD_RP2350) || defined(CONFIG_BOARD_ESP32C6) || defined(CONFIG_BOARD_ESP32P4) || defined(CONFIG_BOARD_VISIONFIVE2)
#if !defined(CONFIG_BOARD_ESP32C6)
    if (download) return false;
#endif
    g_reset_download = download;
    g_reset_ms = ms;
    return task_create("reboot", reset_task, NULL) >= 0;
#else
    (void)download; (void)ms; (void)reset_task;
    return false;
#endif
}
