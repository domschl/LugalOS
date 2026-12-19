#include "kernel/shell.h"
#include "kernel/apps.h"
#include "kernel/settings.h"
#include "drivers/settings_view.h"
#include "drivers/shortcuts.h"
#include "drivers/icons.h"
#include "kernel/stress.h"
#include "kernel/llp_node.h"
#if defined(CONFIG_BOARD_ESP32P4)
#include "drivers/sdio_esp32p4.h"
#endif
#if defined(CONFIG_BOARD_ESP32C6)
#include "drivers/sdio_slave_esp32c6.h"
#include "drivers/ws2812.h"
#include "kernel/radio_c6.h"
#include "drivers/watchdog.h"
#endif
#include "kernel/printk.h"
#include "kernel/console.h"
#include "kernel/klog.h"
#include "kernel/palloc.h"
#include "kernel/scratch.h"
#include "kernel/balloc.h"
#include "kernel/mem_domain.h"
#include "kernel/chan.h"
#include "kernel/device.h"
#include "kernel/ticker.h"
#include "kernel/line_editor.h"
#include "kernel/editor.h"
#include "kernel/keyseq.h"
#include "kernel/screenshot.h"
#include "kernel/sched.h"
#include "kernel/svchost.h"
#include "kernel/lock.h"
#if defined(CONFIG_KOBJ)
#include "kernel/kobj_sched.h"
#include "kernel/kobj_sys.h"
#include "kernel/radio_osi_test.h"
#endif
#include "kernel/hart.h"
#include "kernel/time.h"
#include "kernel/discipline.h"
#include "kernel/vterm.h"
#include "drivers/screen.h"
#include "drivers/i2c_rtc.h"
#include "drivers/i2c_bus.h"
#include "drivers/bme280.h"
#include "drivers/bme680.h"
#include "drivers/ccs811.h"
#include "drivers/sgp30.h"
#include "drivers/scd4x.h"
#include "drivers/tlv493d.h"
#include "drivers/mmc5983.h"
#include "drivers/rm3100.h"
#include "drivers/lcd2004.h"
#include "drivers/cardkb2.h"
#include "drivers/eeprom_script.h"
#include "drivers/tsl2561.h"
#include "drivers/tsl2591.h"
#include "drivers/mics6814.h"
#include "drivers/mhz19b.h"
#include "drivers/hdc1080.h"
#include "drivers/mcp9808.h"
#include "drivers/tmp117.h"
#include "drivers/ina226.h"
#include "drivers/battery.h"
#include "drivers/bmi270.h"
#include "kernel/power.h"
#include "kernel/orient.h"
#include "drivers/sensor_hub.h"
#include "drivers/boardprobe.h"
#include "drivers/clocks_rp2350.h"
#include "drivers/flash_rp2350.h"
#include "drivers/psram.h"
#include "drivers/dsi_esp32p4.h"
#include "drivers/lcd7.h"
#include "drivers/lcdterm.h"
#include "drivers/ramscreen.h"
#include "drivers/piousb.h"
#include "drivers/usb_crc.h"
#include "drivers/usbkbd.h"
#include "drivers/usbkbd_task.h"
#include "drivers/touch.h"
#include "drivers/vtterm.h"
#include "drivers/ribbon.h"
#include "drivers/ugui.h"
#include "drivers/reader_view.h"
#include "drivers/writer_view.h"
#include "drivers/ttf_cache.h"
#include "drivers/launcher_view.h"
#include "drivers/view.h"
#include "kernel/event.h"
#include "drivers/uxbench.h"
#include "drivers/viewtest.h"
#include "drivers/lispui.h"
#include "drivers/dcf77_decode.h"
#include "drivers/pico_clock_ui.h"
#include "kernel/timezone.h"
#include "kernel/sha256.h"
#include "kernel/crypto.h"
#include "kernel/ota.h"
#include "kernel/setup.h"
#include "kernel/boardinfo.h"
#include "net/httpd.h"
#include "kernel/tls_cert.h"
#include "net/dhcpd.h"
#include "kernel/privilege.h"
#include "kernel/random.h"
#include "kernel/idstore.h"
#include "kernel/identity.h"
#include "drivers/uart.h"
#include "drivers/uart_net.h"
#include "drivers/enc28j60.h"
#include "drivers/cyw43.h"
#if defined(CONFIG_BOARD_RP2350)
#include "drivers/spisd.h"
#elif defined(CONFIG_BOARD_ESP32P4)
#include "drivers/sdmmc.h"
#include "arch/esp32p4_intr.h"   /* P4_MINTSTATUS_CSR (47.1) */
#elif defined(CONFIG_BOARD_VISIONFIVE2)
#include "drivers/sdmmc.h"
#else
#include "drivers/virtio_blk.h"
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_ST7735
#include "drivers/st7735.h"
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_TM1638
#include "drivers/tm1638.h"
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_PICO_CLOCK_GREEN
#include "drivers/pico_clock_green.h"
#endif
#include "fs/vfs.h"
#include "fs/p9_link.h"
#include "fs/9p.h"
#include "fs/gemtext.h"
#include "fs/markdown.h"
#include "fs/latex_math.h"
#include "net/netif.h"
#include "net/ip.h"
#include "net/tcp.h"
#include "net/spartan.h"
#include "net/dns.h"
#include "net/http.h"
#include "net/ssh.h"
#include "net/git.h"
#include "net/llm.h"
#include "kernel/ea.h"
#include "net/ntp.h"
#include "net/mqtt.h"
#include "net/mqttd.h"
#include "drivers/edgecap.h"
#include "arch/elf.h"
#if CONFIG_ENABLE_MOONBASE
#include "moonbase.h"
#endif
#if CONFIG_ENABLE_CHESS
#include "chess_ui.h"
#endif
#if CONFIG_ENABLE_CERES || CONFIG_ENABLE_SCROLLER
#include "ceres.h"
#endif
#include "kernel/path.h"
#include "arch/pmp.h"
#include "kernel/umode_probe.h"
#if defined(CONFIG_BOARD_ESP32P4)
#include "drivers/flash_esp32p4.h"
#include "drivers/emac_esp32p4.h"
#include "arch/clk_esp32p4.h"
#include "arch/smp_esp32p4.h"
#elif defined(CONFIG_BOARD_VISIONFIVE2)
#include "drivers/emac_jh7110.h"
#include "drivers/pcie_jh7110.h"
#include "drivers/nvme.h"
#include "drivers/xhci.h"
#include "drivers/hdmi_jh7110.h"
#include "drivers/dc8200_jh7110.h"
#endif
#include "arch/umode.h"
#include "arch/trap.h"
#include "kernel/ipc.h"
#include "lugalos_config.h"
#include "lisp.h"
#if CONFIG_ENABLE_CC
#include "chibicc.h"
#endif
#if CONFIG_ENABLE_ED
#include "ed.h"
#endif
#include <string.h>

/* Bounded output buffer for the POSIX -> S-expression command transformer.
 * Every character bound for `sexpr[]` goes through sb_putc() so a long or
 * adversarial input degrades to a flagged, dropped write instead of walking
 * off the end of a fixed-size stack buffer. */
typedef struct {
    char *buf;
    int idx;
    int cap;         /* buf[cap - 1] is reserved for the terminating NUL */
    bool overflowed;
} sexpr_buf_t;

static void sb_init(sexpr_buf_t *sb, char *buf, int cap) {
    sb->buf = buf;
    sb->idx = 0;
    sb->cap = cap;
    sb->overflowed = false;
}

static void sb_putc(sexpr_buf_t *sb, char c) {
    if (sb->idx >= sb->cap - 1) {
        sb->overflowed = true;
        return;
    }
    sb->buf[sb->idx++] = c;
}

void shell_init(void) {
    printk("[Shell] lsh online.\n");
}

/* Executes something the CPU must refuse.
 *
 * 0xC0001073 is `csrrw x0, cycle, x0` -- a write to a read-only CSR, which
 * every RISC-V implementation must take as an illegal instruction. It is
 * also exactly what the assembler's `unimp` expands to when the compressed
 * extension is off, and it is written as a word rather than as `unimp`
 * because with C enabled that mnemonic assembles to the 2-byte c.unimp, and
 * the recovery below steps over 4. */
static inline void execute_illegal_instruction(void) {
    __asm__ __volatile__(".4byte 0xc0001073");
}

#if CONFIG_DEV
/* Two halves of one question: does an exception reach the trap vector?
 *
 * The timing margin was initially unknown -- the
 * ESP32-P4 runs its trap vector in CLIC mode, where mtvec's low bits are the
 * mode field rather than address bits and a misaligned vector base points
 * into the middle of the handler. But nothing in it is board-specific, and
 * the recoverable half is worth having everywhere: it is the only command in
 * this shell that proves the fault path works without also using it up.
 *
 * The recoverable half runs the illegal instruction under
 * arch_probe_begin()/arch_probe_faulted(), the same mechanism
 * arch/riscv/common/pmp_probe.c uses to ask whether a CSR exists. A pass
 * means the vector was entered, the frame was saved, trap_handler() decoded
 * cause 2, and execution resumed at the following instruction -- with the
 * shell still running to say so, which is itself part of the evidence.
 *
 * The fatal half deliberately does not recover, and halts the machine. It
 * exists because "the same diagnostic dump the other builds produce" is a
 * thing you have to look at, and the recoverable path prints nothing. It
 * takes an explicit argument for the same reason `format` does. */
static void cmd_trapselftest(bool fatal) {
    if (fatal) {
        cprintf("[Trap Selftest] Executing an illegal instruction with no probe active.\n");
        cprintf("[Trap Selftest] The next output is the fatal dump; the system will halt.\n");
        uart_flush();
        execute_illegal_instruction();
        /* Not reached: trap_handler()'s fatal path never returns. If this
         * line ever prints, the exception was not delivered at all -- which
         * is a far more interesting result than the dump. */
        cprintf("[Trap Selftest] FAIL: the illegal instruction did not trap.\n");
        return;
    }

    cprintf("[Trap Selftest] Executing an illegal instruction under a probe...\n");
    arch_probe_begin();
    execute_illegal_instruction();
    bool faulted = arch_probe_faulted();
    if (faulted) {
        cprintf("[Trap Selftest] PASS: the exception reached the trap vector and "
                "execution resumed.\n");
    } else {
        cprintf("[Trap Selftest] FAIL: no illegal-instruction exception was recorded.\n");
    }
    cprintf("[Trap Selftest] Run 'trapselftest fatal' for the unrecovered dump "
            "(halts the system).\n");
}
#endif

#if CONFIG_DEV
/* `sdbench w [kb]` and `fsbench <dir> [kb]`: benchmark filesystem throughput,
 * which is how /ram0 in SRAM and in PSRAM were compared.
 *
 * The file-level counterpart of the read-only `sdbench`: what the writer app
 * will actually do, which is write a file through FAT32, close it, and read it
 * back. Writes /sd0/sdbench.tmp in 2 KB pwrite()s, reads it back, verifies
 * every byte, and removes it. The pattern is a function of the absolute
 * offset, so a block written to the wrong place, or a stale block read back,
 * fails the comparison rather than passing by coincidence.
 *
 * Generic on purpose: nothing here knows what is under /sd0, so the same
 * command runs on the QEMU virtio image, the RP2350's SPI card and the P4's
 * SD/MMC card, and tests/runner.py can check the logic without hardware. */
static uint8_t sdbench_pattern(uint32_t off) {
    return (uint8_t)(off ^ (off >> 8) ^ (off >> 16) ^ 0x5a);
}
#endif

#if CONFIG_DEV
static void cmd_fsbench(const char *dir, const char *name, unsigned kb) {
    char path[64], label[24];
    ksnprintf(label, sizeof(label), "%s", strcmp(name, "sdbench") == 0 ? "sdbench w" : name);
    ksnprintf(path, sizeof(path), "%s/%s.tmp", dir, name);
    const uint32_t chunk = 2048;
    if (kb == 0 || kb > 4096u) kb = 256u;
    uint32_t total = (uint32_t)kb * 1024u;

    scratch_t sc;
    if (!scratch_acquire(&sc, chunk)) {
        cprintf("%s: no memory for the buffer\n", label);
        return;
    }
    uint8_t *buf = (uint8_t *)sc.base;

    int fd = vfs_open(path, VFS_O_WRITE | VFS_O_CREATE | VFS_O_TRUNC);
    if (fd < 0) {
        cprintf("%s: cannot create %s%s\n", label, path,
                strcmp(dir, "/sd0") == 0 ? " (no card?)" : "");
        scratch_release(&sc);
        return;
    }
    uint64_t t0 = time_get_us();
    for (uint32_t off = 0; off < total; off += chunk) {
        for (uint32_t i = 0; i < chunk; i++) buf[i] = sdbench_pattern(off + i);
        if (vfs_pwrite(fd, buf, chunk, off) != (int)chunk) {
            cprintf("%s: write failed at %u\n", label, (unsigned)off);
            vfs_close(fd);
            vfs_remove(path);
            scratch_release(&sc);
            return;
        }
    }
    vfs_close(fd);
    uint64_t t_write = time_get_us() - t0;

    fd = vfs_open(path, VFS_O_READ);
    if (fd < 0) {
        cprintf("%s: cannot reopen %s\n", label, path);
        vfs_remove(path);
        scratch_release(&sc);
        return;
    }
    uint32_t bad = 0, first_bad = 0;
    t0 = time_get_us();
    for (uint32_t off = 0; off < total; off += chunk) {
        if (vfs_pread(fd, buf, chunk, off) != (int)chunk) {
            cprintf("%s: read back failed at %u\n", label, (unsigned)off);
            bad = 1;
            break;
        }
        for (uint32_t i = 0; i < chunk; i++) {
            if (buf[i] != sdbench_pattern(off + i) && bad++ == 0) first_bad = off + i;
        }
    }
    uint64_t t_read = time_get_us() - t0;
    vfs_close(fd);
    vfs_remove(path);
    scratch_release(&sc);

    if (t_write == 0) t_write = 1;
    if (t_read == 0) t_read = 1;
    cprintf("%s: %u KB file: write %u ms = %u KB/s, read back %u ms = %u KB/s, ", label,
            kb, (unsigned)(t_write / 1000u), (unsigned)((uint64_t)kb * 1000000u / t_write),
            (unsigned)(t_read / 1000u), (unsigned)((uint64_t)kb * 1000000u / t_read));
    if (bad) cprintf("VERIFY FAILED: %u bad bytes, first at %u\n", (unsigned)bad, (unsigned)first_bad);
    else cprintf("verified\n");
}
#endif

#if defined(CONFIG_BOARD_ESP32C6)
/* 45.4.3: where is the tick? One line per link in the chain -- the system timer's
 * comparator, the interrupt matrix route, the controller's enable/priority/
 * threshold, the core's own mstatus/mie/mtvec -- so a tick that does not arrive can
 * be located rather than guessed at. Read twice, a few ms apart, with a busy loop
 * that never yields in between, because the question "is it moving" is the useful
 * one. */
static void cmd_intrdump(void) {
    #define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
    uint32_t mstatus, mie, mtvec;
    __asm__ volatile("csrr %0, mstatus" : "=r"(mstatus));
    __asm__ volatile("csrr %0, mie" : "=r"(mie));
    __asm__ volatile("csrr %0, mtvec" : "=r"(mtvec));
    cprintf("[INTC] mstatus=0x%08x (MIE=%u)  mie=0x%08x  mtvec=0x%08x\n",
            (unsigned)mstatus, (unsigned)((mstatus >> 3) & 1u), (unsigned)mie, (unsigned)mtvec);
    cprintf("[INTC] PLIC enable=0x%08x type=0x%08x thresh=%u  pri[8]=%u pri[9]=%u  emip=0x%08x\n",
            (unsigned)R32(0x20001000), (unsigned)R32(0x20001004), (unsigned)R32(0x20001090),
            (unsigned)R32(0x20001010 + 4 * 8), (unsigned)R32(0x20001010 + 4 * 9), (unsigned)R32(0x2000100c));
    cprintf("[INTC] matrix: src57(systimer0)->line %u   src48(usb)->line %u\n",
            (unsigned)R32(0x60010000 + 4 * 57), (unsigned)R32(0x60010000 + 4 * 48));
    {   /* does mie exist, and is the line's bit writable? */
        uint32_t got;
        __asm__ volatile("csrr %0, mie" : "=r"(got));
        cprintf("[INTC] mie=0x%08x\n", (unsigned)got);
        uint32_t mip;
        __asm__ volatile("csrr %0, mip" : "=r"(mip));
        cprintf("[INTC] mip=0x%08x  PLIC emip=0x%08x  INTPRI eip_status=0x%08x enable=0x%08x thresh=%u pri8=%u systimer int_st=0x%08x\n",
                (unsigned)mip, (unsigned)R32(0x2000100c), (unsigned)R32(0x600C5008), (unsigned)R32(0x600C5000),
                (unsigned)R32(0x600C508c), (unsigned)R32(0x600C502c), (unsigned)R32(0x6000A070));
    }
    cprintf("[INTC] PLIC_MX conf(0x200013fc)=0x%08x  PLIC_UX conf(0x200017fc)=0x%08x  UX enable=0x%08x thresh=%u\n",
            (unsigned)R32(0x200013fc), (unsigned)R32(0x200017fc), (unsigned)R32(0x20001400), (unsigned)R32(0x20001490));
    uint32_t t0 = (uint32_t)ticker_ticks();
    cprintf("[INTC] systimer: conf=0x%08x int_ena=0x%08x int_raw=0x%08x target0=0x%08x:%08x\n",
            (unsigned)R32(0x6000A000), (unsigned)R32(0x6000A064), (unsigned)R32(0x6000A068),
            (unsigned)R32(0x6000A01c), (unsigned)R32(0x6000A020));
    cprintf("[INTC] ticks=%lu enabled=%u\n", (unsigned long)ticker_ticks(), (unsigned)ticker_enabled());
    uint64_t end = time_get_us() + 200000;
    while (time_get_us() < end) { }        /* 200 ms without yielding */
    cprintf("[INTC] ticks after 200 ms of spinning: %lu (+%lu)  int_raw=0x%08x\n",
            (unsigned long)ticker_ticks(), (unsigned long)((uint32_t)ticker_ticks() - t0),
            (unsigned)R32(0x6000A068));
    #undef R32
}
#endif

#if defined(CONFIG_BOARD_ESP32P4)
/* E6: read flash, and show enough of it to be checkable against something
 * that is not this code.
 *
 * The addresses are not arbitrary. 0x8000 is where an ESP-IDF partition table
 * lives, and this board still carries the Waveshare factory one -- whose
 * exact bytes are known independently, from the verified backup at
 * ~/gith/esp/p4nano-factory-flash/. So a correct read is provable rather than
 * plausible: the first entry must begin `aa 50` (the partition magic) and
 * name `nvs`. A driver that returned zeroes, or the same buffer twice, or
 * bytes off by an offset, all look identical to "it printed something". */
static void cmd_flashinfo(void) {
    if (!flash_p4_init()) {
        cprintf("[Flash] not available\n");
        return;
    }
    static const uint32_t spots[] = { 0x000000u, 0x008000u,
                                      (uint32_t)LUGALOS_P4_FLASHFS_BASE };
    for (unsigned i = 0; i < sizeof(spots) / sizeof(spots[0]); i++) {
        uint8_t b[32];
        if (flash_p4_read(spots[i], b, sizeof(b)) != 0) {
            cprintf("[Flash] read at 0x%06x failed\n", (unsigned)spots[i]);
            continue;
        }
        cprintf("0x%06x:", (unsigned)spots[i]);
        for (unsigned j = 0; j < sizeof(b); j++) cprintf(" %02x", b[j]);
        cprintf("\n");
    }
}

/* E6: erase, program, read back -- and prove the guard refuses.
 *
 * The second half matters as much as the first. This board's factory image is
 * not obtainable again once overwritten, and the only thing standing between
 * it and a bug is the floor check in drivers/flash_esp32p4.c. A test that only
 * showed writing works would pass just as well with that check deleted.
 *
 * The sector used is the last one in the writable region, not the first: the
 * first is where the filesystem image goes, and a self-test should not sit on
 * top of the thing it will later be asked not to disturb. */

#if CONFIG_DEV
static void cmd_flashtest(void) {
    if (!flash_p4_init()) { cprintf("[FlashTest] flash not available\n"); return; }

    /* 1. The guard. Two addresses that must both be refused: one inside the
     * factory image, one just below the floor. Neither is written -- if the
     * refusal fails, this test has already done the damage it exists to
     * prevent, so it checks the return value and stops rather than reading
     * back to see what happened. */
    static const uint8_t pattern[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
    bool guard_ok = true;
    if (flash_p4_erase_sector(0x00010000u) == 0) guard_ok = false;  /* factory app */
    if (flash_p4_write((uint32_t)LUGALOS_P4_FLASH_WRITABLE_FLOOR - 4u,
                       pattern, sizeof(pattern)) == 0) guard_ok = false;
    cprintf("[FlashTest] guard refuses writes below 0x%06x: %s\n",
            (unsigned)LUGALOS_P4_FLASH_WRITABLE_FLOOR, guard_ok ? "yes" : "NO");
    if (!guard_ok) {
        cprintf("[FlashTest] STOPPING: the write guard is not holding.\n");
        return;
    }

    /* 2. Erase, program, read back. */
    uint32_t addr = (uint32_t)LUGALOS_P4_FLASHFS_BASE +
                    (uint32_t)LUGALOS_P4_FLASHFS_SIZE - FLASH_P4_SECTOR_SIZE;
    if (flash_p4_erase_sector(addr) != 0) {
        cprintf("[FlashTest] erase of 0x%06x failed\n", (unsigned)addr);
        return;
    }
    uint8_t after_erase[8];
    if (flash_p4_read(addr, after_erase, sizeof(after_erase)) != 0) {
        cprintf("[FlashTest] read-back after erase failed\n"); return;
    }
    bool erased = true;
    for (unsigned i = 0; i < sizeof(after_erase); i++)
        if (after_erase[i] != 0xFF) erased = false;

    /* A value that cannot be confused with erased flash, with a bit pattern
     * in every byte -- 0xFF..0xFF would "verify" against an erase that
     * happened and a program that did not. */
    uint8_t out[16];
    for (unsigned i = 0; i < sizeof(out); i++) out[i] = (uint8_t)(0x5A ^ (i * 7u));
    if (flash_p4_write(addr, out, sizeof(out)) != 0) {
        cprintf("[FlashTest] program failed\n"); return;
    }
    uint8_t back[16];
    if (flash_p4_read(addr, back, sizeof(back)) != 0) {
        cprintf("[FlashTest] read-back after program failed\n"); return;
    }
    bool same = true;
    for (unsigned i = 0; i < sizeof(out); i++) if (back[i] != out[i]) same = false;

    cprintf("[FlashTest] sector 0x%06x: erased=%s programmed=%s\n",
            (unsigned)addr, erased ? "yes" : "no", same ? "yes" : "no");
    cprintf("[FlashTest] %s\n",
            (guard_ok && erased && same)
                ? "PASS: the guard holds, and erase/program/read-back agree."
                : "FAIL: see the flags above.");
}
#endif

/* E4: the state of the tick, read straight out of the hardware, plus the two
 * measurements that a register dump cannot make.
 *
 * The register block is the easy half and rarely the interesting one. On this
 * chip everything above reads correct at the prompt even when preemption is
 * completely broken -- comparator armed, irq7 enabled, mintthresh 0,
 * mintstatus.MIL 0, mstatus.MIE 1 -- because the fault only exists while a
 * task is running that the tick has switched to, and the prompt is by
 * definition not that. A dump taken here proves the configuration and nothing
 * about the behaviour.
 *
 * So the two spin phases below are the actual probe, and the difference
 * between them is the whole experiment. Both loops run for two seconds and
 * never yield; the only difference is whether another task is READY, which
 * decides whether the timer's sched_yield() has anywhere to switch. Expect
 * +200 ticks and MIL=0 from both. What this milestone actually found was:
 *
 *     spin0 (nothing else READY):   ticks +200 over 2 s, MIL seen=0
 *     spin1 (a READY task waiting): ticks   +0 over 2 s, MIL seen=255
 *
 * -- a 100 Hz timer that preempted nothing, because preemption leaves the
 * handler through ctx_switch() rather than mret, and on a CLIC it is mret
 * that lowers mintstatus.MIL. See p4_drop_intlevel() in
 * arch/riscv/common/trap.c for the mechanism and the fix.
 *
 * Kept as the regression test for that bug. It is P4-specific because MIL is:
 * on RP2350 and QEMU, mstatus.MIE is the entire interrupt gate, and MIE reads
 * 1 throughout both phases here even when every interrupt on the chip is
 * masked. Nothing on those targets could fail this test, and nothing on them
 * could have caught the bug. */

/* Long enough to still be READY when the sampling loop below finishes, so
 * the scheduler has somewhere to switch to. Never yields. */
static void clic_probe_spinner(void *arg) {
    (void)arg;
    for (volatile uint32_t i = 0; i < 40000000u; i++) { }
}

static void cmd_clicdump(void) {
    volatile uint32_t *clint  = (volatile uint32_t *)(uintptr_t)0x20000000UL;
    volatile uint8_t  *clicb  = (volatile uint8_t  *)(uintptr_t)0x20801000UL;
    volatile uint32_t *clicw  = (volatile uint32_t *)(uintptr_t)0x20800000UL;

    uint32_t hi, lo;
    do { hi = clint[0xBFFC/4]; lo = clint[0xBFF8/4]; } while (hi != clint[0xBFFC/4]);

    uintptr_t mintstatus = 0, mstatus = 0;
    __asm__ __volatile__("csrr %0, " P4_MINTSTATUS_CSR : "=r"(mintstatus));
    __asm__ __volatile__("csrr %0, mstatus" : "=r"(mstatus));

    cprintf("[CLIC] mtime      = 0x%08x%08x\n", (unsigned)hi, (unsigned)lo);
    cprintf("[CLIC] mtimecmp   = 0x%08x%08x\n",
            (unsigned)clint[0x4004/4], (unsigned)clint[0x4000/4]);
    cprintf("[CLIC] mtimectl   = 0x%08x\n", (unsigned)clint[0x4010/4]);
    cprintf("[CLIC] mcliccfg   = 0x%08x  clicinfo = 0x%08x  mintthresh = 0x%08x\n",
            (unsigned)clicw[0], (unsigned)clicw[1], (unsigned)clicw[2]);
    cprintf("[CLIC] irq7  ip=%u ie=%u attr=0x%02x ctl=0x%02x  (timer)\n",
            (unsigned)clicb[7*4 + 0], (unsigned)clicb[7*4 + 1],
            (unsigned)clicb[7*4 + 2], (unsigned)clicb[7*4 + 3]);
    cprintf("[CLIC] irq16 ip=%u ie=%u attr=0x%02x ctl=0x%02x  (uart0)\n",
            (unsigned)clicb[16*4 + 0], (unsigned)clicb[16*4 + 1],
            (unsigned)clicb[16*4 + 2], (unsigned)clicb[16*4 + 3]);
    cprintf("[CLIC] mintstatus = 0x%08x (MIL=%u)  mstatus.MIE=%u\n",
            (unsigned)mintstatus, (unsigned)((mintstatus >> 24) & 0xff),
            (unsigned)((mstatus >> 3) & 1u));
    cprintf("[CLIC] ticks      = %lu  enabled=%u\n",
            (unsigned long)ticker_ticks(), (unsigned)ticker_enabled());

    /* Sample three registers, sampled from *inside* a loop that
     * never yields -- which is the one state the dump above cannot reach,
     * and the only state in which the tick is known to stop.
     *
     * Two spins, and the difference between them is the whole experiment.
     * The first runs with nothing else READY, so the tick's sched_yield()
     * has nobody to switch to and must return through mret. The second runs
     * with a READY task available, so the tick switches away. If ticks
     * advance in the first and not the second, the fault is in what a
     * context switch out of an interrupt handler leaves behind -- on this
     * chip that means mintstatus.MIL, which mret restores and a switch does
     * not. */
    for (int phase = 0; phase < 2; phase++) {
        if (phase == 1) {
            if (task_create("clicspin", clic_probe_spinner, NULL) < 0) {
                cprintf("[CLIC] could not create the second-phase task\n");
                break;
            }
        }
        uint64_t t0 = ticker_ticks();
        uint64_t us0 = time_get_us();
        uintptr_t mil_seen = 0;
        /* Deliberately no sched_yield(): a yield is exactly what makes the
         * tick work, so a loop that yields would measure nothing. */
        while (time_get_us() - us0 < 2000000ULL) {
            uintptr_t m;
            __asm__ __volatile__("csrr %0, " P4_MINTSTATUS_CSR : "=r"(m));
            mil_seen |= (m >> 24) & 0xff;
        }
        uintptr_t mst = 0;
        __asm__ __volatile__("csrr %0, mstatus" : "=r"(mst));
        cprintf("[CLIC] spin%d (%s): ticks +%lu over 2 s, MIL seen=%u, "
                "MIE now=%u\n", phase,
                phase == 0 ? "nothing else READY" : "a READY task waiting",
                (unsigned long)(ticker_ticks() - t0),
                (unsigned)mil_seen, (unsigned)((mst >> 3) & 1u));
    }
}
#endif

static unsigned shell_trailing_uint(const char *s);

typedef struct {
    char resource[128];
    char title[64];
} pager_stack_entry_t;

#define HELP_STACK_MAX 8
/* The pager's way back: one stack for every terminal. guarded by:
 * g_pager_session, which `help`, `gem`, `more` and the pager itself claim
 * (re-entrant). */
static pager_stack_entry_t s_help_stack[HELP_STACK_MAX];
static int  s_help_depth = 0;
static session_claim_t g_pager_session;

static int detect_screen_rows(void) {
    unsigned cols = 80, rows = 24;
    if (console_size(&cols, &rows) && rows > 4) {
        return (int)rows;
    }
#if defined(CONFIG_BOARD_RP2350) && defined(CONFIG_LCD_PCLK_GPIO)
    return 30;
#elif defined(CONFIG_BOARD_ESP32P4) && defined(CONFIG_DSI_PRESENT)
    return 30;
#else
    return 22;
#endif
}

static bool str_contains_icase(const char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) return false;
    for (const char *h = haystack; *h; h++) {
        const char *h_cur = h;
        const char *n_cur = needle;
        while (*h_cur && *n_cur) {
            char ch = *h_cur;
            char cn = *n_cur;
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + ('a' - 'A'));
            if (cn >= 'A' && cn <= 'Z') cn = (char)(cn + ('a' - 'A'));
            if (ch != cn) break;
            h_cur++;
            n_cur++;
        }
        if (!*n_cur) return true;
    }
    return false;
}

static bool resolve_help_path(const char *topic, char *out_path, size_t out_sz) {
    if (!topic || !*topic) return false;

    char clean[64];
    strncpy(clean, topic, sizeof(clean) - 1);
    clean[sizeof(clean) - 1] = '\0';
    char *dot = NULL;
    for (char *p = clean; *p; p++) {
        if (*p == '.') dot = p;
    }
    if (dot && (strcmp(dot, ".md") == 0 || strcmp(dot, ".gmi") == 0 || strcmp(dot, ".txt") == 0)) {
        *dot = '\0';
    }

    /* 0. Try /nvme0 */
    if (vfs_volume_mounted("nvme0")) {
        ksnprintf(out_path, out_sz, "/nvme0/help/%s.md", clean);
        int fd = vfs_open(out_path, VFS_O_READ);
        if (fd >= 0) { vfs_close(fd); return true; }

        ksnprintf(out_path, out_sz, "/nvme0/help/%s.gmi", clean);
        fd = vfs_open(out_path, VFS_O_READ);
        if (fd >= 0) { vfs_close(fd); return true; }

        ksnprintf(out_path, out_sz, "/nvme0/help/%s", topic);
        fd = vfs_open(out_path, VFS_O_READ);
        if (fd >= 0) { vfs_close(fd); return true; }

        ksnprintf(out_path, out_sz, "/nvme0/help/%s.txt", clean);
        fd = vfs_open(out_path, VFS_O_READ);
        if (fd >= 0) { vfs_close(fd); return true; }
    }

    /* 1. Try .md on /sd0 */
    ksnprintf(out_path, out_sz, "/sd0/help/%s.md", clean);
    int fd = vfs_open(out_path, VFS_O_READ);
    if (fd >= 0) { vfs_close(fd); return true; }

    /* 2. Try .gmi on /sd0 */
    ksnprintf(out_path, out_sz, "/sd0/help/%s.gmi", clean);
    fd = vfs_open(out_path, VFS_O_READ);
    if (fd >= 0) { vfs_close(fd); return true; }

    /* 3. Try .md on /flash0 */
    ksnprintf(out_path, out_sz, "/flash0/help/%s.md", clean);
    fd = vfs_open(out_path, VFS_O_READ);
    if (fd >= 0) { vfs_close(fd); return true; }

    /* 4. Try .gmi on /flash0 */
    ksnprintf(out_path, out_sz, "/flash0/help/%s.gmi", clean);
    fd = vfs_open(out_path, VFS_O_READ);
    if (fd >= 0) { vfs_close(fd); return true; }

    /* 5. Try exact path on /sd0 */
    ksnprintf(out_path, out_sz, "/sd0/help/%s", topic);
    fd = vfs_open(out_path, VFS_O_READ);
    if (fd >= 0) { vfs_close(fd); return true; }

    /* 6. Try exact path on /flash0 */
    ksnprintf(out_path, out_sz, "/flash0/help/%s", topic);
    fd = vfs_open(out_path, VFS_O_READ);
    if (fd >= 0) { vfs_close(fd); return true; }

    /* 5. Fallback for legacy .txt on /sd0 */
    ksnprintf(out_path, out_sz, "/sd0/help/%s.txt", clean);
    fd = vfs_open(out_path, VFS_O_READ);
    if (fd >= 0) { vfs_close(fd); return true; }

    /* 6. Fallback for legacy .txt on /flash0 */
    ksnprintf(out_path, out_sz, "/flash0/help/%s.txt", clean);
    fd = vfs_open(out_path, VFS_O_READ);
    if (fd >= 0) { vfs_close(fd); return true; }

    return false;
}

static bool find_link_target(int fd, char link_digit, char *out_target, size_t target_sz) {
    if (link_digit < '1' || link_digit > '9') return false;
    int target_idx = link_digit - '0';
    int current_idx = 0;

    char buf[512];
    uint64_t file_offset = 0;
    char line[MD_LINE_MAX];
    size_t line_pos = 0;
    bool in_code = false;
    bool in_math = false;
    md_line_t parsed;

    for (;;) {
        int n = vfs_pread(fd, buf, sizeof(buf), file_offset);
        if (n <= 0) break;
        file_offset += (uint64_t)n;

        for (int i = 0; i < n; i++) {
            char ch = buf[i];
            if (ch == '\r') continue;
            if (ch == '\n') {
                line[line_pos] = '\0';
                line_pos = 0;
                if (md_parse_line(line, &in_code, &in_math, &parsed)) {
                    if (parsed.type == MD_LINE_GEM_LINK) {
                        current_idx++;
                        if (current_idx == target_idx) {
                            strncpy(out_target, parsed.url, target_sz - 1);
                            out_target[target_sz - 1] = '\0';
                            return true;
                        }
                    } else if (parsed.type == MD_LINE_TEXT || parsed.type == MD_LINE_ULIST ||
                               parsed.type == MD_LINE_OLIST || parsed.type == MD_LINE_QUOTE) {
                        md_span_iter_t iter;
                        md_span_init(&iter, parsed.text);
                        md_span_t span;
                        while (md_span_next(&iter, &span)) {
                            if (span.style & MD_STYLE_LINK) {
                                current_idx++;
                                if (current_idx == target_idx) {
                                    strncpy(out_target, span.link_url, target_sz - 1);
                                    out_target[target_sz - 1] = '\0';
                                    return true;
                                }
                            }
                        }
                    }
                }
            } else if (line_pos < sizeof(line) - 1) {
                line[line_pos++] = ch;
            }
        }
    }

    if (line_pos > 0) {
        line[line_pos] = '\0';
        if (md_parse_line(line, &in_code, &in_math, &parsed)) {
            if (parsed.type == MD_LINE_GEM_LINK) {
                current_idx++;
                if (current_idx == target_idx) {
                    strncpy(out_target, parsed.url, target_sz - 1);
                    out_target[target_sz - 1] = '\0';
                    return true;
                }
            } else if (parsed.type == MD_LINE_TEXT || parsed.type == MD_LINE_ULIST ||
                       parsed.type == MD_LINE_OLIST || parsed.type == MD_LINE_QUOTE) {
                md_span_iter_t iter;
                md_span_init(&iter, parsed.text);
                md_span_t span;
                while (md_span_next(&iter, &span)) {
                    if (span.style & MD_STYLE_LINK) {
                        current_idx++;
                        if (current_idx == target_idx) {
                            strncpy(out_target, span.link_url, target_sz - 1);
                            out_target[target_sz - 1] = '\0';
                            return true;
                        }
                    }
                }
            }
        }
    }

    return false;
}

static void print_span_chars(const char *text, size_t len) {
    for (size_t i = 0; i < len; i++) {
        console_putc(text[i]);
    }
}

static void pager_print_spans(const char *text, int *link_idx) {
    if (!text) return;
    md_span_iter_t iter;
    md_span_init(&iter, text);
    md_span_t span;

    while (md_span_next(&iter, &span)) {
        if (span.style & MD_STYLE_CODE) {
            cprintf("\033[36m`");
            print_span_chars(span.text, span.len);
            cprintf("`\033[0m");
        } else if (span.style & MD_STYLE_MATH) {
            char mbuf[128];
            size_t mlen = span.len < sizeof(mbuf) - 1 ? span.len : sizeof(mbuf) - 1;
            memcpy(mbuf, span.text, mlen);
            mbuf[mlen] = '\0';
            char ubuf[256];
            latex_to_unicode(mbuf, ubuf, sizeof(ubuf));
            cprintf("\033[1;35m%s\033[0m", ubuf);
        } else if (span.style & MD_STYLE_LINK) {
            if (link_idx) (*link_idx)++;
            int num = link_idx ? *link_idx : 0;
            if (num > 0 && num <= 9) {
                cprintf("\033[1;33m[%d]\033[0m \033[4m%s\033[0m \033[2m(%s)\033[0m",
                        num, span.link_text, span.link_url);
            } else {
                cprintf("\033[4m%s\033[0m \033[2m(%s)\033[0m",
                        span.link_text, span.link_url);
            }
        } else if (span.style & MD_STYLE_IMAGE) {
            cprintf("\033[2m[Image: %s]\033[0m", span.link_text);
        } else if (span.style & MD_STYLE_FOOTNOTE) {
            cprintf("\033[1;33m[^%s]\033[0m", span.footnote_id);
        } else if ((span.style & MD_STYLE_BOLD) && (span.style & MD_STYLE_ITALIC)) {
            cprintf("\033[1;4m");
            print_span_chars(span.text, span.len);
            cprintf("\033[0m");
        } else if (span.style & MD_STYLE_BOLD) {
            cprintf("\033[1m");
            print_span_chars(span.text, span.len);
            cprintf("\033[0m");
        } else if (span.style & MD_STYLE_ITALIC) {
            cprintf("\033[4m");
            print_span_chars(span.text, span.len);
            cprintf("\033[0m");
        } else {
            print_span_chars(span.text, span.len);
        }
    }
}

void pager_print_md_line(const char *raw, bool is_formatted, bool *in_code, bool *in_math, int *link_idx) {
    if (!is_formatted) {
        cprintf("%s\n", raw);
        return;
    }
    md_line_t md;
    if (!md_parse_line(raw, in_code, in_math, &md)) {
        cprintf("%s\n", raw);
        return;
    }

    switch (md.type) {
    case MD_LINE_H1:
        cprintf("\033[1;36m# ");
        pager_print_spans(md.text, link_idx);
        cprintf("\033[0m\n");
        break;
    case MD_LINE_H2:
        cprintf("\033[1;32m## ");
        pager_print_spans(md.text, link_idx);
        cprintf("\033[0m\n");
        break;
    case MD_LINE_H3:
        cprintf("\033[1;33m### ");
        pager_print_spans(md.text, link_idx);
        cprintf("\033[0m\n");
        break;
    case MD_LINE_H4:
        cprintf("\033[1;35m#### ");
        pager_print_spans(md.text, link_idx);
        cprintf("\033[0m\n");
        break;
    case MD_LINE_ULIST:
        for (int i = 0; i < md.indent_level; i++) cprintf("  ");
        cprintf("  • ");
        pager_print_spans(md.text, link_idx);
        cprintf("\n");
        break;
    case MD_LINE_OLIST:
        for (int i = 0; i < md.indent_level; i++) cprintf("  ");
        cprintf("  \033[1m%d.\033[0m ", md.order_num);
        pager_print_spans(md.text, link_idx);
        cprintf("\n");
        break;
    case MD_LINE_QUOTE:
        cprintf("  │ \033[3m");
        pager_print_spans(md.text, link_idx);
        cprintf("\033[0m\n");
        break;
    case MD_LINE_ALERT:
        {
            const char *badge = "NOTE";
            const char *col = "\033[1;34m";
            if (md.alert_type == MD_ALERT_TIP) { badge = "TIP"; col = "\033[1;32m"; }
            else if (md.alert_type == MD_ALERT_WARNING) { badge = "WARNING"; col = "\033[1;33m"; }
            else if (md.alert_type == MD_ALERT_IMPORTANT) { badge = "IMPORTANT"; col = "\033[1;35m"; }
            else if (md.alert_type == MD_ALERT_CAUTION) { badge = "CAUTION"; col = "\033[1;31m"; }
            cprintf("  │ %s[%s]\033[0m ", col, badge);
            pager_print_spans(md.text, link_idx);
            cprintf("\n");
        }
        break;
    case MD_LINE_HRULE:
        cprintf("  ────────────────────────────────────────────────────────────\n");
        break;
    case MD_LINE_TABLE_HDR:
    case MD_LINE_TABLE_ROW:
        {
            char cells[MD_TABLE_MAX_COLS][MD_CELL_MAX];
            int cols = md_parse_table_cells(raw, cells);
            if (cols > 0) {
                cprintf("  │");
                for (int c = 0; c < cols; c++) {
                    if (md.type == MD_LINE_TABLE_HDR) {
                        cprintf(" \033[1m%-16s\033[0m │", cells[c]);
                    } else {
                        cprintf(" %-16s │", cells[c]);
                    }
                }
                cprintf("\n");
            }
        }
        break;
    case MD_LINE_TABLE_SEP:
        cprintf("  ├───────────────────┼───────────────────┤\n");
        break;
    case MD_LINE_FOOTNOTE_DEF:
        cprintf("  \033[1;33m[^%s]\033[0m ", md.footnote_id);
        pager_print_spans(md.text, link_idx);
        cprintf("\n");
        break;
    case MD_LINE_MATH_TOGGLE:
        cprintf("  \033[2m$$ math\033[0m\n");
        break;
    case MD_LINE_MATH_TEXT:
        {
            char ubuf[512];
            latex_to_unicode(md.text, ubuf, sizeof(ubuf));
            cprintf("    \033[1;35m%s\033[0m\n", ubuf);
        }
        break;
    case MD_LINE_CODE_TOGGLE:
        if (*in_code) {
            if (md.lang[0]) cprintf("\033[2m```%s\033[0m\n", md.lang);
            else cprintf("\033[2m```\033[0m\n");
        } else {
            cprintf("\033[2m```\033[0m\n");
        }
        break;
    case MD_LINE_CODE_TEXT:
        cprintf("    \033[36m%s\033[0m\n", md.text);
        break;
    case MD_LINE_GEM_LINK:
        (*link_idx)++;
        if (*link_idx <= 9) {
            cprintf("  \033[1;33m[%d]\033[0m ➔ %s \033[2m(%s)\033[0m\n", *link_idx, md.label, md.url);
        } else {
            cprintf("  \033[1;33m[=>]\033[0m ➔ %s \033[2m(%s)\033[0m\n", md.label, md.url);
        }
        break;
    case MD_LINE_TOC:
        cprintf("  \033[1;34m[Table of Contents]\033[0m\n");
        break;
    case MD_LINE_BLANK:
        cprintf("\n");
        break;
    case MD_LINE_TEXT:
    default:
        pager_print_spans(md.text, link_idx);
        cprintf("\n");
        break;
    }
}

static bool pager_follow_link(int fd, char link_digit, const char *base_url,
                             char *out_resource, size_t out_resource_sz,
                             char *out_title, size_t out_title_sz) {
    char target[128];
    if (!find_link_target(fd, link_digit, target, sizeof(target))) return false;

    char new_target[128];
    /* Check if target is spartan:// or relative on spartan:// */
    bool is_spartan = false;
    if (strncmp(target, "spartan://", 10) == 0 || strncmp(target, "SPARTAN://", 10) == 0) {
        strncpy(new_target, target, sizeof(new_target) - 1);
        new_target[sizeof(new_target) - 1] = '\0';
        is_spartan = true;
    } else if (base_url && (strncmp(base_url, "spartan://", 10) == 0 || strncmp(base_url, "SPARTAN://", 10) == 0)) {
        if (gemtext_resolve_url(base_url, target, new_target, sizeof(new_target))) {
            is_spartan = true;
        }
    }

    if (is_spartan) {
        strncpy(out_resource, new_target, out_resource_sz - 1);
        out_resource[out_resource_sz - 1] = '\0';
        strncpy(out_title, target, out_title_sz - 1);
        out_title[out_title_sz - 1] = '\0';
        return true;
    }

    /* Check help manual or local filesystem path */
    char new_path[128];
    if (resolve_help_path(target, new_path, sizeof(new_path)) ||
        (base_url && gemtext_resolve_url(base_url, target, new_path, sizeof(new_path)))) {
        int tfd = vfs_open(new_path, VFS_O_READ);
        if (tfd >= 0) {
            vfs_close(tfd);
            strncpy(out_resource, new_path, out_resource_sz - 1);
            out_resource[out_resource_sz - 1] = '\0';
            strncpy(out_title, target, out_title_sz - 1);
            out_title[out_title_sz - 1] = '\0';
            return true;
        }
    }
    return false;
}

static void pager_view_file(const char *initial_resource, bool is_topic, const char *initial_title, const char *subheading);
static void pager_view_file_locked(const char *initial_resource, bool is_topic, const char *initial_title, const char *subheading) {
    int max_rows = detect_screen_rows();
    char cur_resource[128];
    strncpy(cur_resource, initial_resource, sizeof(cur_resource) - 1);
    cur_resource[sizeof(cur_resource) - 1] = '\0';

    char cur_title[64];
    if (initial_title) {
        strncpy(cur_title, initial_title, sizeof(cur_title) - 1);
        cur_title[sizeof(cur_title) - 1] = '\0';
    } else {
        strncpy(cur_title, initial_resource, sizeof(cur_title) - 1);
        cur_title[sizeof(cur_title) - 1] = '\0';
    }

    const char *cur_subheading = subheading;

    while (cur_resource[0]) {
        char open_path[128];
        bool is_spartan = (strncmp(cur_resource, "spartan://", 10) == 0 ||
                           strncmp(cur_resource, "SPARTAN://", 10) == 0);
        if (is_spartan) {
            char redir[128] = {0};
            char err[128] = {0};
            cprintf("\r\033[KFetching %s ...\n", cur_resource);
            int rc = spartan_fetch(cur_resource, "/ram0/spartan.gmi", redir, sizeof(redir), err, sizeof(err));
            if (rc == SPARTAN_REDIRECT && redir[0]) {
                cprintf("\r\033[KRedirected to %s ...\n", redir);
                strncpy(cur_resource, redir, sizeof(cur_resource) - 1);
                cur_resource[sizeof(cur_resource) - 1] = '\0';
                rc = spartan_fetch(cur_resource, "/ram0/spartan.gmi", NULL, 0, err, sizeof(err));
            }
            if (rc != SPARTAN_OK) {
                cprintf("gem: error fetching '%s': %s\n", cur_resource, err[0] ? err : "unknown error");
                if (s_help_depth > 0) {
                    s_help_depth--;
                    strncpy(cur_resource, s_help_stack[s_help_depth].resource, sizeof(cur_resource) - 1);
                    cur_resource[sizeof(cur_resource) - 1] = '\0';
                    strncpy(cur_title, s_help_stack[s_help_depth].title, sizeof(cur_title) - 1);
                    cur_title[sizeof(cur_title) - 1] = '\0';
                    continue;
                }
                return;
            }
            strncpy(open_path, "/ram0/spartan.gmi", sizeof(open_path) - 1);
        } else {
            strncpy(open_path, cur_resource, sizeof(open_path) - 1);
        }
        open_path[sizeof(open_path) - 1] = '\0';

        int fd = vfs_open(open_path, VFS_O_READ);
        if (fd < 0) {
            cprintf("pager: cannot open %s\n", open_path);
            return;
        }

        uint64_t file_offset = 0;
        int row_count = 0;
        char line_buf[MD_LINE_MAX];
        int line_pos = 0;
        bool quit = false;
        bool reload_topic = false;
        bool is_md = (strstr(open_path, ".md") != NULL) ||
                      (strstr(cur_resource, ".md") != NULL);
        bool is_gmi = (strstr(open_path, ".gmi") != NULL) ||
                      (strstr(cur_resource, ".gmi") != NULL) || is_spartan;
        bool is_formatted = is_md || is_gmi || is_topic;
        bool in_code = false;
        bool in_math = false;
        int link_idx = 0;
        bool seeking_section = (cur_subheading != NULL && cur_subheading[0] != '\0');
        int section_lvl = 0;

        char read_buf[512];
        for (;;) {
            int n = vfs_pread(fd, read_buf, sizeof(read_buf), file_offset);
            if (n <= 0) {
                if (seeking_section) {
                    /* Subheading not found; rewind to show document from top */
                    cprintf("Section '%s' not found in %s; displaying from top:\n\n",
                            cur_subheading, cur_title[0] ? cur_title : cur_resource);
                    cur_subheading = NULL;
                    seeking_section = false;
                    file_offset = 0;
                    line_pos = 0;
                    row_count = 0;
                    continue;
                }
                if (line_pos > 0) {
                    line_buf[line_pos] = '\0';
                    pager_print_md_line(line_buf, is_formatted, &in_code, &in_math, &link_idx);
                    line_pos = 0;
                }
                cprintf("\n-- End of %s (%sb: Back, q: Quit%s) -- ",
                        cur_title[0] ? cur_title : cur_resource,
                        s_help_depth > 0 ? "" : "",
                        is_formatted ? ", 1..9: Link" : "");
                for (;;) {
                    char c = console_getc();
                    if (c == 'q' || c == 'Q' || c == 27 || c == '\n' || c == '\r') {
                        quit = true;
                        break;
                    }
                    if ((c == 'b' || c == 'B') && s_help_depth > 0) {
                        s_help_depth--;
                        strncpy(cur_resource, s_help_stack[s_help_depth].resource, sizeof(cur_resource) - 1);
                        cur_resource[sizeof(cur_resource) - 1] = '\0';
                        strncpy(cur_title, s_help_stack[s_help_depth].title, sizeof(cur_title) - 1);
                        cur_title[sizeof(cur_title) - 1] = '\0';
                        reload_topic = true;
                        break;
                    }
                    if (c >= '1' && c <= '9') {
                        char new_resource[128];
                        char new_title[64];
                        if (pager_follow_link(fd, c, cur_resource, new_resource, sizeof(new_resource), new_title, sizeof(new_title))) {
                            if (s_help_depth < HELP_STACK_MAX) {
                                strncpy(s_help_stack[s_help_depth].resource, cur_resource, sizeof(s_help_stack[0].resource) - 1);
                                s_help_stack[s_help_depth].resource[sizeof(s_help_stack[0].resource) - 1] = '\0';
                                strncpy(s_help_stack[s_help_depth].title, cur_title, sizeof(s_help_stack[0].title) - 1);
                                s_help_stack[s_help_depth].title[sizeof(s_help_stack[0].title) - 1] = '\0';
                                s_help_depth++;
                            }
                            strncpy(cur_resource, new_resource, sizeof(cur_resource) - 1);
                            cur_resource[sizeof(cur_resource) - 1] = '\0';
                            strncpy(cur_title, new_title, sizeof(cur_title) - 1);
                            cur_title[sizeof(cur_title) - 1] = '\0';
                            reload_topic = true;
                            break;
                        }
                    }
                }
                cprintf("\r\033[K");
                break;
            }

            for (int i = 0; i < n; i++) {
                char ch = read_buf[i];
                if (ch == '\r') continue;
                if (ch == '\n') {
                    line_buf[line_pos] = '\0';
                    line_pos = 0;

                    if (seeking_section) {
                        if (line_buf[0] == '#' && str_contains_icase(line_buf, cur_subheading)) {
                            seeking_section = false;
                            section_lvl = 0;
                            while (line_buf[section_lvl] == '#') section_lvl++;
                        } else {
                            continue;
                        }
                    } else if (cur_subheading != NULL && cur_subheading[0] != '\0') {
                        if (line_buf[0] == '#') {
                            int lvl = 0;
                            while (line_buf[lvl] == '#') lvl++;
                            if (lvl <= section_lvl) {
                                quit = true;
                                break;
                            }
                        }
                    }

                    pager_print_md_line(line_buf, is_formatted, &in_code, &in_math, &link_idx);
                    row_count++;

                    if (row_count >= max_rows) {
                        cprintf("-- More (Space: Next, Enter: Line, b: Back, Ctrl-H/?: Help, q: Quit%s) -- ",
                                is_formatted ? ", 1..9: Link" : "");
                        for (;;) {
                            char c = console_getc();
                            if (c == 'q' || c == 'Q' || c == 27 || c == 3) {
                                quit = true;
                                break;
                            }
                            if (c == 0x08 || c == '?' || c == 'h' || c == 'H') {
                                if (s_help_depth < HELP_STACK_MAX) {
                                    strncpy(s_help_stack[s_help_depth].resource, cur_resource, sizeof(s_help_stack[0].resource) - 1);
                                    s_help_stack[s_help_depth].resource[sizeof(s_help_stack[0].resource) - 1] = '\0';
                                    strncpy(s_help_stack[s_help_depth].title, cur_title, sizeof(s_help_stack[0].title) - 1);
                                    s_help_stack[s_help_depth].title[sizeof(s_help_stack[0].title) - 1] = '\0';
                                    s_help_depth++;
                                }
                                strncpy(cur_resource, vfs_volume_mounted("nvme0") ? "/nvme0/help/reader.md" : "/sd0/help/reader.md", sizeof(cur_resource) - 1);
                                cur_resource[sizeof(cur_resource) - 1] = '\0';
                                strncpy(cur_title, "Reader Guide", sizeof(cur_title) - 1);
                                cur_title[sizeof(cur_title) - 1] = '\0';
                                reload_topic = true;
                                break;
                            }
                            if (c == ' ') {
                                row_count = 0;
                                break;
                            }
                            if (c == '\n' || c == '\r' || c == 'j' || c == 'J') {
                                row_count = max_rows - 1;
                                break;
                            }
                            if (c == 'd' || c == 'D' || c == 4) {
                                row_count = max_rows / 2;
                                break;
                            }
                            if ((c == 'b' || c == 'B') && s_help_depth > 0) {
                                s_help_depth--;
                                strncpy(cur_resource, s_help_stack[s_help_depth].resource, sizeof(cur_resource) - 1);
                                cur_resource[sizeof(cur_resource) - 1] = '\0';
                                strncpy(cur_title, s_help_stack[s_help_depth].title, sizeof(cur_title) - 1);
                                cur_title[sizeof(cur_title) - 1] = '\0';
                                reload_topic = true;
                                break;
                            }
                            if (c >= '1' && c <= '9') {
                                char new_resource[128];
                                char new_title[64];
                                if (pager_follow_link(fd, c, cur_resource, new_resource, sizeof(new_resource), new_title, sizeof(new_title))) {
                                    if (s_help_depth < HELP_STACK_MAX) {
                                        strncpy(s_help_stack[s_help_depth].resource, cur_resource, sizeof(s_help_stack[0].resource) - 1);
                                        s_help_stack[s_help_depth].resource[sizeof(s_help_stack[0].resource) - 1] = '\0';
                                        strncpy(s_help_stack[s_help_depth].title, cur_title, sizeof(s_help_stack[0].title) - 1);
                                        s_help_stack[s_help_depth].title[sizeof(s_help_stack[0].title) - 1] = '\0';
                                        s_help_depth++;
                                    }
                                    strncpy(cur_resource, new_resource, sizeof(cur_resource) - 1);
                                    cur_resource[sizeof(cur_resource) - 1] = '\0';
                                    strncpy(cur_title, new_title, sizeof(cur_title) - 1);
                                    cur_title[sizeof(cur_title) - 1] = '\0';
                                    reload_topic = true;
                                    break;
                                }
                            }
                        }
                        cprintf("\r\033[K");
                        if (quit || reload_topic) break;
                    }
                } else if (line_pos < (int)sizeof(line_buf) - 1) {
                    line_buf[line_pos++] = ch;
                }
            }

            if (quit || reload_topic) break;
            file_offset += (uint64_t)n;
        }

        vfs_close(fd);
        if (quit || !reload_topic) break;
    }
}

static void cmd_help_summary(void) {
    cprintf("\nAvailable LugalOS Shell Commands (Plan 9 Model):\n");
    console_print_divider('-');
    cprintf("Filesystem:\n");
    cprintf("  ls [path]       - List directory (/flash0, /sd0, /ram0, /proc, /dev)\n");
    cprintf("  find [path] [p] - Search directory recursively with wildcard matching\n");
    cprintf("  cat <path>      - Display file contents\n");
    cprintf("  more [path]     - View file or stream with terminal paging\n");
    cprintf("  grep [-i|-v] pat [f] - Filter matching lines from stream or file\n");
    cprintf("  head [-n N] [file] - Emit first N lines (default 10)\n");
    cprintf("  tail [-n N] [file] - Emit last N lines (default 10)\n");
    cprintf("  wc [-l|-w|-c] [file] - Count lines, words, bytes\n");
    cprintf("  echo [text]     - Print text to stdout\n");
    cprintf("  touch <file>    - Create a new empty file\n");
    cprintf("  mkdir <path>    - Create a new directory\n");
    cprintf("  rmdir <path>    - Remove an empty directory\n");
    cprintf("  cp <src> <dst>  - Copy file\n");
    cprintf("  rm <file>       - Delete file\n");
    cprintf("  df [-r]         - Filesystem disk usage (-r recounts FAT)\n");
    cprintf("  format <vol> [label] - Format volume as FAT32 (/sd0, /ram0); also mkfs.vfat\n");
    cprintf("  fsck [vol]      - Read-only FAT32 check (/sd0, /ram0)\n");
    cprintf("\nSystem & Diagnostics:\n");
    cprintf("  uname           - Show OS build target and architecture\n");
    cprintf("  ps              - List processes and isolation domains (/proc/ps)\n");
    cprintf("  svc             - Jobs on the service host: periods, runs, longest step\n");
    cprintf("  top             - Real-time system monitor\n");
    cprintf("  meminfo         - Physical memory and page pool status\n");
    cprintf("  date [ISO]      - Show or set date and RTC time\n");
    cprintf("  rtc             - Display RTC status and temperature\n");
    cprintf("  power [charge|limit|off|log] - Battery, charging, power off, CSV log\n");
#if defined(CONFIG_BOARD_ESP32P4)
#if CONFIG_DEV
    cprintf("  audiotest [cmd] - Audio hardware diagnostics (codec, PA, I2S0)\n");
#endif
    cprintf("  volume [0-100]  - Get or set audio output volume\n");
#elif defined(CONFIG_BOARD_VISIONFIVE2)
    cprintf("  audio [cmd]     - Audio hardware (beep, volume, play <file.wav>, status)\n");
    cprintf("  play <file.wav> - Play 16-bit PCM WAV audio file\n");
    cprintf("  volume [0-100]  - Get or set audio output volume\n");
    cprintf("  gemm [bench]    - Multicore INT8 GEMM neural engine benchmark\n");
#endif
    cprintf("  imu [watch [s]] - Accelerometer, gyroscope, pitch and roll\n");
    cprintf("  orient [auto|off] - Turn the display with the board (IMU)\n");
    cprintf("  dmesg [-c|-f]   - Dump kernel log ring (-c clear, -f follow)\n");
    cprintf("  klog [attach|detach] - Kernel log ring (/proc/kmsg)\n");
    cprintf("  history [clear] - Command history (!n, !! to repeat)\n");
    cprintf("  reboot          - Restart board\n");
    cprintf("  clear           - Clear terminal screen\n");
    cprintf("\nApplications & Programming:\n");
    cprintf("  gem [target]    - Gemtext viewer (local .gmi, topic, spartan:// URL)\n");
    cprintf("  e [file]        - Full-screen Emacs-style editor\n");
    cprintf("  ed [file]       - Teletype line editor\n");
    cprintf("  lisp            - Interactive Scheme / Lisp REPL\n");
    cprintf("  (help)          - List bound Lisp primitives (works from 'lisp' or shell)\n");
    cprintf("  chess           - Play chess (appliance & canvas ribbon)\n");
#if CONFIG_ENABLE_MOONBASE
    cprintf("  moonbase        - 2D isometric lunar city-builder simulation\n");
#endif
#if CONFIG_ENABLE_CERES || CONFIG_ENABLE_SCROLLER
    cprintf("  ceres           - Ceres Alpha: 2D horizontal arcade scroller\n");
#endif
    cprintf("  canvas [split|full|close] - Manage graphics canvas\n");
    cprintf("  cc <src> <dst>  - Compile C11 source to RISC-V ELF (chibicc)\n");
    cprintf("  exec <elf>      - Run ELF binary confined to U-mode domain\n");
    cprintf("\nNetwork & 9P:\n");
    cprintf("  net             - Network interfaces and counters\n");
    cprintf("  wifi join <ssid> <psk> - Associate with Wi-Fi network\n");
    cprintf("  sensor          - Read I2C environmental telemetry\n");
    cprintf("  mqtt [connect|pub|sub] - MQTT 3.1.1 client\n");
    cprintf("  spartand [start|stop|status] - Spartan hypertext daemon (port 300, /sd0/pub)\n");
    cprintf("  gem <file|url>  - Gemtext & Spartan terminal hypertext viewer\n");
    cprintf("  reader [path|url] - Open Gemtext/Spartan reader in window ribbon\n");
    cprintf("  p9share         - Share serial port with 9P file server\n");
    console_print_divider('-');
    cprintf("  help <topic>    - Interactive topic manual (or: man <topic>)\n");
    cprintf("  help test       - List internal hardware selftests & isolation checks\n\n");
}

static void cmd_help_test(void) {
    cprintf("\nLugalOS Hardware Tests, Benchmarks & Isolation Checks:\n");
    console_print_divider('-');
    cprintf("Scheduler & Memory Domains:\n");
#if CONFIG_DEV
    cprintf("  taskdemo        - Spawn cooperative tasks and verify interleaving\n");
    cprintf("  preempttest     - Verify timer preemption of non-yielding CPU hog\n");
    cprintf("  priotest        - Verify high-priority task preempts lower tiers\n");
    cprintf("  priostress      - Verify same-tier fair CPU sharing\n");
#endif
    cprintf("  pmpinfo         - Report usable PMP regions and granularity\n");
    cprintf("  pmpdump         - Per-register PMP configuration dump\n");
#if CONFIG_DEV
    cprintf("  usertest        - Run U-mode task and syscall back to kernel\n");
    cprintf("  isolationtest [hart] - U-mode task writes kernel RAM (must fault)\n");
    cprintf("  deputytest      - U-mode asks kernel to write kernel RAM (refused)\n");
    cprintf("  chanechotest    - chan_call() echo into real U-mode server\n");
    cprintf("  trapselftest    - Execute illegal instruction (test fault handler)\n");
    cprintf("\nDriver Task PMP Isolation Fault Checks:\n");
#endif
#if defined(CONFIG_BOARD_RP2350)
#if CONFIG_DEV
    cprintf("  heartbeatisotest - Heartbeat driver task domain check\n");
    cprintf("  uartisotest     - UART0 driver task domain check\n");
    cprintf("  usbisotest      - USB CDC driver task domain check\n");
    cprintf("  i2cisotest      - I2C controller driver task domain check\n");
#endif
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_TM1638
#if CONFIG_DEV
    cprintf("  tm1638isotest   - TM1638 keypad driver task domain check\n");
#endif
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_ST7735
#if CONFIG_DEV
    cprintf("  st7735isotest   - ST7735 SPI display driver task domain check\n");
#endif
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_SPISD
#if CONFIG_DEV
    cprintf("  blkisotest      - Block SD/SPI driver task domain check\n");
#endif
#endif
#if defined(CONFIG_BOARD_RP2350) && defined(CONFIG_LCD_PCLK_GPIO)
#if CONFIG_DEV
    cprintf("  lcdtermisotest  - LCD terminal emulator domain check\n");
#endif
#endif
    cprintf("\nMulticore SMP & Concurrency Checks:\n");
#if CONFIG_DEV
    cprintf("  lockselftest    - Atomic spinlocks, interrupt masking, ylock\n");
    cprintf("  chanqtest       - chan_call_wait(): FIFO turns, hand-off, deadlines\n");
#endif
    cprintf("  lockcheck [pairs] - Lock faults, learned lock order, console_lock hold times\n");
#if CONFIG_DEV
    cprintf("  stress [s]      - Worker tasks on the shared paths, checked; STRESS_OK/FAIL\n");
#endif
    cprintf("  smpstart [join] - Launch secondary CPU core\n");
#if CONFIG_DEV
    cprintf("  smptest         - Multi-hart atomic counter and lock race test\n");
#endif
    cprintf("  smpload         - Background CPU load across all online harts\n");
    cprintf("\nBenchmarks & Subsystem Selftests:\n");
#if CONFIG_DEV
    cprintf("  sdbench [kb]    - SD card sequential read throughput benchmark\n");
    cprintf("  fsbench <dir>   - Filesystem write/read/verify benchmark\n");
    cprintf("  hmacselftest    - SHA-256 and HMAC-SHA-256 against RFC vectors\n");
    cprintf("  cryptotest [bench] - SHA-1, HKDF, X25519, ChaCha20-Poly1305, P-256 vectors; timings\n");
    cprintf("  memselftest     - libc memcpy/memmove/memset byte reference\n");
    cprintf("  fmtselftest     - printk/ksnprintf format engine selftest\n");
#endif
    console_print_divider('-');
    cprintf("\n");
}

static void cmd_help_topic(const char *topic, const char *subheading);
static void cmd_help_topic_locked(const char *topic, const char *subheading) {
    char path[128];
    if (resolve_help_path(topic, path, sizeof(path))) {
        s_help_depth = 0;
        pager_view_file(path, true, topic, subheading);
    } else {
        cprintf("help: topic '%s' not found.\n", topic);
        cprintf("Available topics:\n");
        cprintf("  index        - Master documentation table of contents (or: toc)\n");
        cprintf("  about        - Architecture overview & hardware platform summary\n");
        cprintf("  shell        - Shell commands, paths & virtual filesystems\n");
        cprintf("  editors      - Full-screen (e) and line (ed) text editors\n");
        cprintf("  ribbon       - Window ribbon, touch gestures & canvases\n");
        cprintf("  reader       - Ribbon Reader window & proportional serif typography\n");
        cprintf("  spartan      - Spartan hypermedia protocol & Gemtext format\n");
        cprintf("  chess        - Chess computer & Lazy SMP engine\n");
        cprintf("  cas          - Computer Algebra System (overview & index)\n");
        cprintf("  algebra      - CAS: Polynomials, equations, solve, matrices\n");
        cprintf("  calculus     - CAS: Differentiation, integration, limits, series\n");
        cprintf("  plot         - Mathematical plotting, multi-curve & parametric\n");
        cprintf("  demos        - Interactive graphics & simulation demos\n");
        cprintf("  sensors      - Environmental telemetry & autonomous MQTT\n");
        cprintf("  presets      - Supported hardware targets & memory profiles\n");
        cprintf("  flashing     - Hardware programming (picotool, p4flash, c6flash)\n");
        cprintf("  networking   - Plan 9 file sharing (9P), p9sync, Wi-Fi & Ethernet\n");
        cprintf("  c_programming - On-device C compilation (chibicc) & syscall ABI\n");
        cprintf("  lisp         - Lisp machine runtime, zero-SRAM builtins & stdlib\n\n");
    }
}

static void cmd_help(const char *arg) {
    if (!arg || !*arg) {
        cmd_help_summary();
        return;
    }
    while (*arg == ' ' || *arg == '\t') arg++;
    if (strcmp(arg, "test") == 0) {
        cmd_help_test();
        return;
    }
    char topic[64];
    const char *sub = NULL;
    const char *sp = strchr(arg, ' ');
    if (sp) {
        size_t tlen = (size_t)(sp - arg);
        if (tlen >= sizeof(topic)) tlen = sizeof(topic) - 1;
        memcpy(topic, arg, tlen);
        topic[tlen] = '\0';
        sub = sp + 1;
        while (*sub == ' ' || *sub == '\t') sub++;
        if (!*sub) sub = NULL;
    } else {
        strncpy(topic, arg, sizeof(topic) - 1);
        topic[sizeof(topic) - 1] = '\0';
    }
    cmd_help_topic(topic, sub);
}

static void cmd_man(const char *topic) {
    cmd_help(topic);
}

static void cmd_md_or_gem_locked(const char *arg, const char *cmd_name) {
    if (!arg || !*arg) {
        cprintf("Usage: %s <file.md | file.gmi | topic | spartan://host[:port]/path>\n", cmd_name);
        return;
    }

    /* Check Spartan protocol URL */
    if (strncmp(arg, "spartan://", 10) == 0 || strncmp(arg, "SPARTAN://", 10) == 0) {
        s_help_depth = 0;
        pager_view_file(arg, false, arg, NULL);
        return;
    }

    /* Check direct file path */
    int fd = vfs_open(arg, VFS_O_READ);
    if (fd >= 0) {
        vfs_close(fd);
        s_help_depth = 0;
        pager_view_file(arg, false, arg, NULL);
        return;
    }

    /* Check help topic */
    char resolved[128];
    if (resolve_help_path(arg, resolved, sizeof(resolved))) {
        s_help_depth = 0;
        pager_view_file(resolved, true, arg, NULL);
        return;
    }

    /* Check relative path on /nvme0, /sd0 or /flash0 */
    if (vfs_volume_mounted("nvme0")) {
        ksnprintf(resolved, sizeof(resolved), "/nvme0/%s", arg);
        fd = vfs_open(resolved, VFS_O_READ);
        if (fd >= 0) {
            vfs_close(fd);
            s_help_depth = 0;
            pager_view_file(resolved, false, arg, NULL);
            return;
        }
    }

    ksnprintf(resolved, sizeof(resolved), "/sd0/%s", arg);
    fd = vfs_open(resolved, VFS_O_READ);
    if (fd >= 0) {
        vfs_close(fd);
        s_help_depth = 0;
        pager_view_file(resolved, false, arg, NULL);
        return;
    }

    cprintf("%s: cannot open '%s'\n", cmd_name, arg);
}

static void cmd_gem(const char *arg);
static void cmd_gem_locked(const char *arg) {
    cmd_md_or_gem_locked(arg, "gem");
}

static void cmd_md(const char *arg);
static void cmd_md_locked(const char *arg) {
    cmd_md_or_gem_locked(arg, "md");
}

#if READER_MAX_INSTANCES > 0 || WRITER_MAX_INSTANCES > 0
/* Whether there is a graphical ribbon (a panel, or the RAM screen). */
static bool has_ribbon(void) {
    uint8_t req[1] = { 'R' }, reply[SCREEN_REPLY_LEN];
    return console_canvas(req, 1, reply) && reply[0] == 0;
}
#endif

#if READER_MAX_INSTANCES > 0
/* `reader <doc>` on the views task: the window already showing it focused
 * (focused true), or a window opened for it (reader_open_window()). */
typedef struct {
    const char *path;
    int         rid;
    bool        focused, reused;
} reader_cmd_t;

static void reader_cmd_open(void *arg) {
    reader_cmd_t *rc = (reader_cmd_t *)arg;
    int existing_rid = reader_find_by_path(rc->path);
    if (existing_rid >= 0) {
        uint8_t rreq[2] = { 'R', 0 }, rreply[SCREEN_REPLY_LEN];
        if (console_canvas(rreq, 1, rreply) && rreply[0] == 0) {
            uint8_t wcount = rreply[1];
            for (uint8_t w = 0; w < wcount; w++) {
                rreq[1] = w;
                if (console_canvas(rreq, 2, rreply) && rreply[0] == 0) {
                    if (rreply[1] == 3 /* RIBBON_WIN_READER */ && rreply[2] == (uint8_t)existing_rid) {
                        uint8_t jreq[2] = { 'J', w };
                        (void)console_canvas(jreq, 2, rreply);
                        reader_set_active_instance((uint8_t)existing_rid);
                        console_set_active_win_type(3 /* RIBBON_WIN_READER */);
                        rc->rid = existing_rid;
                        rc->focused = true;
                        return;
                    }
                }
            }
        }
    }
    rc->rid = reader_open_window(rc->path, &rc->reused);
}
#endif

#if defined(CONFIG_PSRAM_BYTES) || defined(CONFIG_BOARD_VISIONFIVE2)
typedef struct {
    const char *path;
    bool        ok;
    uint32_t    hits, misses, entries, used, cap;
} reader_ttf_cmd_t;

static void reader_ttf_on_views(void *arg) {
    reader_ttf_cmd_t *tc = (reader_ttf_cmd_t *)arg;
    if (tc->path && *tc->path) {
        tc->ok = ttf_cache_load(tc->path);
        if (tc->ok) console_sync_readers();
    } else {
        (void)ttf_cache_ensure_default();
        tc->ok = ttf_cache_available();
    }
    ttf_cache_stats(&tc->hits, &tc->misses, &tc->entries, &tc->used, &tc->cap);
}
#endif

static void cmd_reader(const char *arg) {
#if defined(CONFIG_PSRAM_BYTES) || defined(CONFIG_BOARD_VISIONFIVE2)
    if (arg && (strcmp(arg, "ttf") == 0 || strncmp(arg, "ttf ", 4) == 0)) {
        const char *p = (arg[3] == ' ') ? arg + 4 : NULL;
        while (p && *p == ' ') p++;
        reader_ttf_cmd_t tc = { .path = p };
        view_call(reader_ttf_on_views, &tc);
        if (p && *p) {
            cprintf("ttf: %s '%s'\n", tc.ok ? "loaded" : "failed to load", p);
        } else {
            cprintf("ttf: %s\n", tc.ok ? "active" : "inactive (using bitmap fallback)");
        }
        cprintf("ttf: entries=%u hits=%u misses=%u arena=%u/%u bytes\n",
                (unsigned)tc.entries, (unsigned)tc.hits, (unsigned)tc.misses,
                (unsigned)tc.used, (unsigned)tc.cap);
        return;
    }
#endif
    if (arg && strcmp(arg, "list") == 0) {
        view_sync();                                     /* what was posted to the readers, done */
        cprintf("Active Reader Windows:\n");
        int count = 0;
#if READER_MAX_INSTANCES > 0
        for (int i = 0; i < READER_MAX_INSTANCES; i++) {
            if (reader_instance_is_active(i)) {
                cprintf("  [%d] '%s' (%s), scrolled %d px of %d\n", i, reader_get_title_instance(i), reader_get_path_instance(i),
                        reader_get_scroll_instance((uint8_t)i), reader_get_height_instance((uint8_t)i));
                count++;
            }
        }
#endif
        if (count == 0) cprintf("  (none)\n");
        return;
    }

    if (!arg || !*arg) {
        arg = "shell.gmi";
    }

#if READER_MAX_INSTANCES > 0
    reader_cmd_t rc = { .path = arg, .rid = -1 };
    view_call(reader_cmd_open, &rc);
    if (rc.focused) {
        cprintf("reader: focused existing window [%d] '%s'\n", rc.rid, arg);
    } else if (rc.rid >= 0) {
        cprintf("reader: opened '%s' in ribbon [%d]%s\n", arg, rc.rid,
                rc.reused ? " (no room for another reader: shown in this one, Back returns)" : "");
    } else if (has_ribbon()) {
        cprintf("reader: cannot open '%s' (no such document, or no room for a window: close one first)\n", arg);
    } else {
        cmd_gem(arg);                                    /* no graphical ribbon: the terminal viewer */
    }
#else
    cmd_gem(arg);                                        /* headless board: terminal viewer */
#endif
}

#if WRITER_MAX_INSTANCES > 0
typedef struct {
    const char *path;
    int         wid;
} writer_cmd_t;

static void writer_cmd_open(void *arg) {
    writer_cmd_t *wc = (writer_cmd_t *)arg;
    wc->wid = writer_open_window(wc->path);
}
#endif

static void cmd_writer(const char *arg) {
#if WRITER_MAX_INSTANCES > 0
    if (arg && strcmp(arg, "list") == 0) {
        view_sync();
        cprintf("Active Writer Windows:\n");
        int count = 0;
        for (int i = 0; i < WRITER_MAX_INSTANCES; i++) {
            if (writer_slot_active((uint8_t)i)) {
                cprintf("  [%d] '%s' (%s)\n", i,
                        writer_get_title_instance((uint8_t)i),
                        writer_get_path_instance((uint8_t)i));
                count++;
            }
        }
        if (count == 0) cprintf("  (none)\n");
        return;
    }

    if (!has_ribbon()) {
        cprintf("writer: requires a graphical ribbon\n");
        return;
    }

    writer_cmd_t wc = { .path = (arg && *arg) ? arg : NULL, .wid = -1 };
    view_call(writer_cmd_open, &wc);
    if (wc.wid >= 0) {
        cprintf("writer: opened '%s' in ribbon [%d]\n",
                (arg && *arg) ? arg : "untitled.md", wc.wid);
    } else {
        cprintf("writer: cannot open '%s' (no room for a window, or out of memory)\n",
                (arg && *arg) ? arg : "untitled.md");
    }
#else
    (void)arg;
    cprintf("writer: disabled on this board\n");
#endif
}

/* `launcher open | close | gallery` on the views task: what it did in ok. */
typedef struct {
    char op;                                             /* 'o'pen, 'c'lose, 'g'allery */
    bool ok;
} launcher_cmd_t;

static void launcher_cmd_run(void *arg) {
    launcher_cmd_t *lc = (launcher_cmd_t *)arg;
    if (lc->op == 'o') {
        lc->ok = launcher_open();
        return;
    }
    if (lc->op == 'g') {
        lc->ok = launcher_is_active() || launcher_open();
        if (lc->ok) launcher_gallery(true);
        return;
    }
    /* close: its window first, so the focus moves on */
    lc->ok = true;
    uint8_t rreq[2] = { 'R', 0 }, rreply[SCREEN_REPLY_LEN];
    if (console_canvas(rreq, 1, rreply) && rreply[0] == 0) {
        uint8_t wcount = rreply[1];
        for (uint8_t w = 0; w < wcount; w++) {
            rreq[1] = w;
            if (console_canvas(rreq, 2, rreply) && rreply[0] == 0 && rreply[1] == RIBBON_WIN_LAUNCHER) {
                uint8_t jreq[2] = { 'J', w };
                (void)console_canvas(jreq, 2, rreply);
                uint8_t creq[1] = { 'C' };
                (void)console_canvas(creq, 1, rreply);
                launcher_close();
                console_set_active_win_type(RIBBON_WIN_TERM);
                vterm_set_active(rreply[1]);
                console_sync_readers();
                return;
            }
        }
    }
    launcher_close();
}

#if CONFIG_DEV
/* `eventtest start [tilt]`, `eventtest`, `eventtest stop`: a program with a
 * canvas window ("eventtest", beside the terminal) that reads its events in
 * a task of its own and counts them by type, keeping the last of each
 * system event -- to see what reaches a window. It closes its window when
 * asked (WIN_EV_CLOSE_REQUEST), as a program should. */
typedef struct {
    volatile bool running, stop;
    bool          tilt;
    win_t         w;
    uint32_t      count[WIN_EV_SETTINGS + 1];
    win_event_t   last[WIN_EV_SETTINGS + 1];
} eventtest_t;
/* accepted: the test's task writes, `eventtest` reads a snapshot. From the
 * heap at the first start: half a KB no board should keep for a test. */
static eventtest_t *s_evtp;
#define s_evt (*s_evtp)

static void eventtest_task(void *arg) {
    (void)arg;
    static const char name[] = "eventtest";
    uint8_t req[2 + sizeof name], reply[SCREEN_REPLY_LEN];
    req[0] = 'L';
    req[1] = SCREEN_LAYOUT_SPLIT_HALF;
    memcpy(req + 2, name, sizeof name);
    if (console_canvas(req, sizeof req, reply) && reply[0] == 0) {
        s_evt.w = window_by_name(name);
        if (s_evt.tilt && s_evt.w >= 0) window_claim(s_evt.w, WIN_CLAIM_TILT);
        while (!s_evt.stop && s_evt.w >= 0) {
            win_event_t ev;
            while (window_poll(s_evt.w, &ev)) {
                if (ev.type <= WIN_EV_SETTINGS) { s_evt.count[ev.type]++; s_evt.last[ev.type] = ev; }
                if (ev.type == WIN_EV_CLOSE_REQUEST) s_evt.stop = true;
            }
            task_sleep_ms(20);
        }
        if (s_evt.w >= 0) window_claim(s_evt.w, 0);
        req[1] = SCREEN_LAYOUT_TEXT;
        (void)console_canvas(req, sizeof req, reply);
    }
    s_evt.running = false;
}

static void cmd_eventtest(const char *arg) {
    static const char *const names[WIN_EV_SETTINGS + 1] = {
        "none", "down", "up", "move", "key down", "key up", "focus gained", "focus lost", "close request",
        "resize", "drag", "drag end", "scroll", "suspend", "resume", "input mode", "orient", "power", "tilt",
        "settings",
    };
    if (!s_evtp) {
        if (strncmp(arg, "start", 5) != 0) { cprintf("eventtest: not started\n"); return; }
        s_evtp = (eventtest_t *)balloc_alloc((uint32_t)sizeof *s_evtp);
        if (!s_evtp) { cprintf("eventtest: no memory\n"); return; }
        memset(s_evtp, 0, sizeof *s_evtp);
    }
    if (strncmp(arg, "start", 5) == 0) {
        if (s_evt.running) { cprintf("eventtest: running already\n"); return; }
        memset(&s_evt, 0, sizeof s_evt);
        s_evt.w = -1;
        s_evt.tilt = strstr(arg, "tilt") != NULL;
        s_evt.running = true;
        if (task_create("eventtest", eventtest_task, NULL) < 0) { s_evt.running = false; cprintf("eventtest: no task\n"); }
        else cprintf("eventtest: started%s\n", s_evt.tilt ? " (tilt claimed)" : "");
        return;
    }
    if (strcmp(arg, "stop") == 0) {
        s_evt.stop = true;
        for (int i = 0; i < 100 && s_evt.running; i++) task_sleep_ms(20);
        cprintf("eventtest: %s\n", s_evt.running ? "still running" : "stopped");
        return;
    }
    cprintf("eventtest: %s, window %d\n", s_evt.running ? "running" : "not running", s_evt.w);
    for (int t = 1; t <= WIN_EV_SETTINGS; t++) {
        if (!s_evt.count[t]) continue;
        const win_event_t *e = &s_evt.last[t];
        cprintf("  %-13s %lu", names[t], (unsigned long)s_evt.count[t]);
        if (t == WIN_EV_INPUT_MODE)
            cprintf("  last%s%s%s", (e->key & WIN_INPUT_KEYBOARD) ? " keyboard" : "",
                    (e->key & WIN_INPUT_POINTER) ? " pointer" : "", (e->key & WIN_INPUT_TOUCH) ? " touch" : "");
        if (t == WIN_EV_ORIENT) cprintf("  last %lu", (unsigned long)e->key);
        if (t == WIN_EV_POWER) cprintf("  last %lu %%, flags 0x%x", (unsigned long)e->key, (unsigned)e->mods);
        if (t == WIN_EV_RESIZE) cprintf("  last %u x %u", (unsigned)e->w, (unsigned)e->h);
        if (t == WIN_EV_TILT) cprintf("  last x %d y %d z %d mg", (int)e->x, (int)e->y, (int)e->dy);
        if (t == WIN_EV_SETTINGS && settings_at(e->key)) cprintf("  last %s", settings_at(e->key)->key);
        cprintf("\n");
    }
}
#undef s_evt

/* `closetest`: a program that reads its window and then stops answering, for
 * the close protocol (drivers/winclose.h): a canvas window "closetest",
 * polled once, focused and closed with Cmd-Q; then 600 ms of input pumped
 * but the window never read. The not-responding alert is up by then.
 * `closetest done`: the program lets go of its canvas. */
static void cmd_closetest(bool done) {
    static const char name[] = "closetest";
    uint8_t req[2 + sizeof name], reply[SCREEN_REPLY_LEN];
    req[0] = 'L';
    req[1] = done ? SCREEN_LAYOUT_TEXT : SCREEN_LAYOUT_SPLIT_HALF;
    memcpy(req + 2, name, sizeof name);
    if (!console_canvas(req, sizeof req, reply) || reply[0] != 0) {
        cprintf("closetest: no canvas here\n");
        return;
    }
    if (done) {
        cprintf("closetest: canvas let go\n");
        return;
    }
    win_t w = window_by_name(name);
    win_event_t ev;
    while (w >= 0 && window_poll(w, &ev)) {}               /* read once: it listens */
    uint8_t rreq[2] = { 'R', 0 };
    if (console_canvas(rreq, 1, reply) && reply[0] == 0) {
        uint8_t count = reply[1];
        for (uint8_t i = 0; i < count; i++) {
            rreq[1] = i;
            if (console_canvas(rreq, 2, reply) && reply[0] == 0 && reply[1] == RIBBON_WIN_CANVAS && reply[2] == (uint8_t)w) {
                uint8_t jreq[2] = { 'J', i };
                (void)console_canvas(jreq, 2, reply);
            }
        }
    }
    console_hotkey(CONSOLE_HOTKEY_CLOSE);
    uint64_t end = time_get_ms() + 600u;
    while (time_get_ms() < end) {
        (void)console_has_char();                        /* the input path runs; the window is not read */
        task_sleep_ms(10);
    }
    cprintf("closetest: asked to close; window %s\n",
            console_window_present(RIBBON_WIN_CANVAS, (uint8_t)w) ? "still there" : "gone");
}
#endif

#if CONFIG_DEV
static void launcher_app_worker(void *arg);

/* `closetest game`: a program that answers, slowly -- ceres, started in a
 * task of its own as the launcher starts it, closed with the keyboard's
 * Cmd-Q (the console's close hotkey) once its window is up; how long it took
 * to close its window. Expected: closed, and no not-responding alert. */
static void cmd_closetest_game(void) {
    static const char line[] = "ceres --frames=6000";
    char *cmd = (char *)balloc_alloc(sizeof line);
    if (!cmd) { cprintf("closetest game: no memory\n"); return; }
    memcpy(cmd, line, sizeof line);
    int pid = task_create_sized("app", launcher_app_worker, cmd, VTERM_SHELL_STACK_PAGES);
    if (pid < 0) { balloc_free(cmd); cprintf("closetest game: no task\n"); return; }
    task_set_vterm(pid, 0);
    win_t w = -1;
    for (int i = 0; i < 250 && w < 0; i++) { task_sleep_ms(20); w = window_by_name("ceres"); }
    if (w < 0) { cprintf("closetest game: ceres opened no window\n"); return; }
    task_sleep_ms(1500);                                 /* running, its sound on */
    uint64_t t0 = time_get_ms();
    console_hotkey(CONSOLE_HOTKEY_CLOSE);
    bool there = true;
    while (there && time_get_ms() - t0 < 6000u) {
        (void)console_has_char();
        task_sleep_ms(10);
        there = console_window_present(RIBBON_WIN_CANVAS, (uint8_t)w);
    }
    if (there) cprintf("closetest game: ceres still has its window after 6 s\n");
    else cprintf("closetest game: ceres closed its window in %lu ms\n", (unsigned long)(time_get_ms() - t0));
}
#endif

static void cmd_launcher(const char *arg) {
    if (arg) {
        while (*arg == ' ' || *arg == '\t') arg++;
    }
    if (arg && strcmp(arg, "status") == 0) {
        view_sync();                                     /* what was posted to it, done */
        launcher_report();
        return;
    }
    launcher_cmd_t lc = { 0 };
    if (arg && strcmp(arg, "gallery") == 0) {
        lc.op = 'g';
        view_call(launcher_cmd_run, &lc);
        if (lc.ok) cprintf("launcher: control gallery (Done returns)\n");
        else cprintf("launcher: cannot open (no graphical ribbon)\n");
        return;
    }
    if (arg && strcmp(arg, "close") == 0) {
        lc.op = 'c';
        view_call(launcher_cmd_run, &lc);
        cprintf("launcher: closed\n");
        return;
    }
    if (!arg || !*arg || strcmp(arg, "open") == 0) {
        lc.op = 'o';
        view_call(launcher_cmd_run, &lc);
        if (lc.ok) {
            cprintf("launcher: opened in ribbon [slot %u]\n", (unsigned)launcher_get_slot_id());
        } else {
            cprintf("launcher: cannot open (no graphical ribbon)\n");
        }
        return;
    }
    cprintf("Usage: launcher [open | close | status | gallery]\n");
}

#if CONFIG_ENABLE_CHESS
static void cmd_chess(const char *arg) {
    if (arg) {
        while (*arg == ' ' || *arg == '\t') arg++;
    }
    bool touch = false;
    if (arg && (strcmp(arg, "touch") == 0 || strcmp(arg, "t") == 0)) {
        touch = true;
    } else if (arg && (strcmp(arg, "console") == 0 || strcmp(arg, "c") == 0)) {
        touch = false;
    } else {
#if CONFIG_ENABLE_TOUCH
        if (!usbkbd_is_present()) {
            touch = true;
        }
#endif
    }
    if (touch) {
        chess_touch_run();
    } else {
        console_set_title("Chess");
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_ST7735 && CONFIG_ENABLE_TM1638
        chess_run();
#else
        chess_console_run();
#endif
        console_set_title("lsh");
    }
}
#endif

static void cmd_spartand(const char *arg) {
    if (!arg || !*arg || strcmp(arg, "status") == 0) {
        uint16_t port = 0;
        bool running = spartan_server_running(&port);
        uint32_t reqs = 0, served = 0, errs = 0;
        if (running) {
            cprintf("spartand: running on port %u\n", port);
        } else {
            cprintf("spartand: stopped\n");
        }
        cprintf("  sandbox:  %s\n", SPARTAN_PUB_ROOT);
        cprintf("  requests: %u (served: %u, errors: %u)\n", reqs, served, errs);
        return;
    }
    if (strncmp(arg, "start", 5) == 0) {
        const char *p = arg + 5;
        while (*p == ' ') p++;
        uint16_t port = (uint16_t)shell_trailing_uint(p);
        if (port == 0) port = SPARTAN_DEFAULT_PORT;
        if (spartan_server_start(port) == 0) {
            cprintf("spartand: started on port %u\n", port);
        } else {
            cprintf("spartand: failed to start on port %u\n", port);
        }
        return;
    }
    if (strcmp(arg, "stop") == 0) {
        spartan_server_stop();
        cprintf("spartand: stopped\n");
        return;
    }
    cprintf("Usage: spartand [start [port] | stop | status]\n");
}

/* A pipeline's input for the command it is running: per execution context,
 * because each terminal runs its own pipelines, and a command reading "its"
 * piped input must not find another terminal's.
 * single task: each slot its own context's (sched_context_id()). */
typedef struct {
    const char *buf;
    size_t      len;
} pipe_in_t;
static pipe_in_t g_pipe_in_ctx[MAX_TASKS + MAX_HARTS];

static pipe_in_t *pipe_in(void) {
    int id = sched_context_id();
    if (id < 0 || id >= (int)(sizeof g_pipe_in_ctx / sizeof g_pipe_in_ctx[0])) id = 0;
    return &g_pipe_in_ctx[id];
}
#define g_pipe_in     (pipe_in()->buf)
#define g_pipe_in_len (pipe_in()->len)

static void parse_and_eval_cmd(const char *cmd_line);

/* `open <path>`: the file opened by the application its extension names
 * (kernel/apps.h), as that application's own command would. */
static void cmd_open(const char *path) {
    while (path && *path == ' ') path++;
    if (!path || !*path) {
        cprintf("usage: open <path>\n");
        return;
    }
    const app_desc_t *a = app_for_path(path);
    if (!a) {
        cprintf("open: nothing opens %s\n", path);
        return;
    }
    vfs_stat_t st;
    if (vfs_stat(path, &st) < 0 || st.is_dir) {
        cprintf("open: no such file: %s\n", path);
        return;
    }
    char cmd[160];
    if (!app_command(a, path, cmd, sizeof cmd)) {
        cprintf("open: path too long\n");
        return;
    }
    parse_and_eval_cmd(cmd);
}

/* `settings`, `settings get|set|reset KEY [VALUE]`, `settings check`: the
 * settings store (kernel/settings.h). */
static void cmd_settings(const char *arg) {
    while (arg && *arg == ' ') arg++;
    char v[16];
    if (!arg || !*arg) {
        for (unsigned i = 0; settings_at(i); i++) {
            const setting_def_t *d = settings_at(i);
            char dv[16];
            settings_format(d, settings_get(d->key), v, sizeof v);
            settings_format(d, d->def, dv, sizeof dv);
            cprintf("  %-20s %-10s (default %s", d->key, v, dv);
            if (d->kind == SETTING_INT) cprintf(", %d..%d", d->min, d->max);
            if (d->kind == SETTING_ENUM)
                for (int k = 0; k <= d->max; k++) cprintf("%s%s", k ? "|" : "; ", d->names[k]);
            cprintf(")\n");
        }
        return;
    }
    if (strcmp(arg, "open") == 0 || strncmp(arg, "open ", 5) == 0) {
        /* optional: the section to show, by its name */
        static const char *const sections[SETTINGS_SECTION_COUNT] = { "display", "sound", "input", "power",
                                                                      "network", "storage", "about" };
        const char *sec = arg + 4;
        while (*sec == ' ') sec++;
        int at = -1;
        for (int i = 0; *sec && i < SETTINGS_SECTION_COUNT; i++)
            if (strcmp(sec, sections[i]) == 0) at = i;
        if (*sec && at < 0) {
            cprintf("settings open: no section '%s' (display, sound, input, power, network, storage, about)\n", sec);
            return;
        }
        cprintf(settings_view_open_at(at) ? "settings: open\n" : "settings: no window (no screen, or no room)\n");
        return;
    }
    if (strcmp(arg, "view") == 0) {
        settings_view_report();
        return;
    }
    if (strcmp(arg, "check") == 0) {
        int bad = settings_check();
        cprintf("settings check: %s (%d fault%s)\n", bad ? "FAIL" : "PASS", bad, bad == 1 ? "" : "s");
        return;
    }
    char key[32];
    const char *p = arg;
    bool get = strncmp(p, "get ", 4) == 0, set = strncmp(p, "set ", 4) == 0, reset = strncmp(p, "reset ", 6) == 0;
    if (!get && !set && !reset) {
        cprintf("usage: settings [get KEY | set KEY VALUE | reset KEY | check | open | view]\n");
        return;
    }
    p += reset ? 6 : 4;
    while (*p == ' ') p++;
    unsigned n = 0;
    while (p[n] && p[n] != ' ' && n + 1 < sizeof key) { key[n] = p[n]; n++; }
    key[n] = '\0';
    const char *val = p + n;
    while (*val == ' ') val++;
    const setting_def_t *d = settings_find(key);
    if (!d) {
        cprintf("settings: no setting %s\n", key);
        return;
    }
    if (set && !settings_set_text(key, val)) {
        cprintf("settings: %s takes ", key);
        if (d->kind == SETTING_INT) cprintf("%d..%d\n", d->min, d->max);
        else if (d->kind == SETTING_BOOL) cprintf("on or off\n");
        else for (int k = 0; k <= d->max; k++) cprintf("%s%s", d->names[k], k == d->max ? "\n" : ", ");
        return;
    }
    if (reset) (void)settings_set(key, d->def);
    settings_format(d, settings_get(key), v, sizeof v);
    cprintf("%s=%s\n", key, v);
}

/* `icons`, `icons check`: the built-in icons (drivers/icons.h). */
static void cmd_icons(const char *arg) {
    while (arg && *arg == ' ') arg++;
    if (arg && strcmp(arg, "check") == 0) {
        int bad = icons_check();
        cprintf("icons check: %s (%d fault%s)\n", bad ? "FAIL" : "PASS", bad, bad == 1 ? "" : "s");
        return;
    }
    if (arg && *arg) {
        cprintf("usage: icons [check]\n");
        return;
    }
    unsigned n = 0;
    for (; icon_at(n); n++) cprintf("%s%s", n ? " " : "  ", icon_at(n)->name);
    cprintf("\n%u built-in icons, 32 x 32 and 64 x 64 (`launcher gallery`, Icons, shows them)\n", n);
}

/* `apps`, `apps info <id>`, `apps check`: the application registry. */
static void cmd_apps(const char *arg) {
    while (arg && *arg == ' ') arg++;
    if (arg && strcmp(arg, "check") == 0) {
        int bad = apps_check();
        cprintf("apps check: %s (%d fault%s)\n", bad ? "FAIL" : "PASS", bad, bad == 1 ? "" : "s");
        return;
    }
    if (arg && strncmp(arg, "info ", 5) == 0) {
        const app_desc_t *a = app_find(arg + 5);
        if (!a) {
            cprintf("apps: no application %s\n", arg + 5);
            return;
        }
        cprintf("%s: %s\n  runs:    %s\n  icon:    %s\n", a->id, a->title, a->exec, a->icon ? a->icon : "(generic)");
        cprintf("  can:     %s%s%s%s\n", (a->caps & APP_TOUCH) ? "touch " : "", (a->caps & APP_KBD) ? "keyboard " : "",
                (a->caps & APP_FULLSCREEN) ? "full-screen " : "", (a->caps & APP_SINGLETON) ? "single-instance" : "");
        cprintf("  opens:  ");
        const char *ext;
        int n = 0;
        for (unsigned i = 0; app_assoc_at(i, &ext); i++)
            if (app_assoc_at(i, &ext) == a) { cprintf(" %s", ext); n++; }
        cprintf("%s\n", n ? "" : " (no file types)");
        return;
    }
    if (arg && *arg) {
        cprintf("usage: apps [info <id> | check]\n");
        return;
    }
    for (unsigned i = 0; app_at(i); i++) {
        const app_desc_t *a = app_at(i);
        cprintf("  %-9s %-9s %s\n", a->id, a->title, a->exec);
    }
}

static void pager_view_buf(const char *buf, size_t len) {
    if (!buf || len == 0) return;
    int max_rows = detect_screen_rows();
    if (max_rows < 4) max_rows = 24;

    size_t pos = 0;
    int row_count = 0;
    char line_buf[256];
    int line_pos = 0;
    bool quit = false;

    while (pos < len && !quit) {
        char ch = buf[pos++];
        if (ch == '\r') continue;
        if (ch == '\n') {
            line_buf[line_pos] = '\0';
            cprintf("%s\n", line_buf);
            line_pos = 0;
            row_count++;

            if (row_count >= max_rows - 1 && pos < len) {
                cprintf("-- More (Space: Next, Enter: Line, q: Quit) -- ");
                for (;;) {
                    char c = console_getc();
                    if (c == 'q' || c == 'Q' || c == 27 || c == 3) {
                        quit = true;
                        break;
                    }
                    if (c == ' ') {
                        row_count = 0;
                        break;
                    }
                    if (c == '\n' || c == '\r' || c == 'j' || c == 'J') {
                        row_count = max_rows - 2;
                        break;
                    }
                    if (c == 'd' || c == 'D' || c == 4) {
                        row_count = max_rows / 2;
                        break;
                    }
                }
                cprintf("\r\033[K");
            }
        } else if (line_pos < (int)sizeof(line_buf) - 1) {
            line_buf[line_pos++] = ch;
        }
    }
    if (!quit && line_pos > 0) {
        line_buf[line_pos] = '\0';
        cprintf("%s\n", line_buf);
    }
}

static void cmd_more(const char *path);
static void cmd_more_locked(const char *path) {
    if (g_pipe_in != NULL && g_pipe_in_len > 0) {
        pager_view_buf(g_pipe_in, g_pipe_in_len);
        return;
    }
    if (!path || !*path) {
        cprintf("Usage: more <file_path> (or cmd | more)\n");
        return;
    }
    s_help_depth = 0;
    pager_view_file(path, false, NULL, NULL);
}

static void cmd_dmesg(const char *arg) {
    bool do_clear = false;
    bool do_follow = false;
    if (arg) {
        while (*arg == ' ') arg++;
        if (strcmp(arg, "-c") == 0) do_clear = true;
        else if (strcmp(arg, "-f") == 0) do_follow = true;
        else if (*arg != '\0') {
            cprintf("Usage: dmesg [-c] [-f]\n");
            return;
        }
    }

    uint64_t offset = klog_oldest();
    char buf[512];
    for (;;) {
        uint64_t total = klog_total();
        while (offset < total) {
            uint32_t want = (uint32_t)((total - offset > sizeof(buf) - 1) ? sizeof(buf) - 1 : total - offset);
            uint32_t n = klog_read(offset, buf, want);
            if (n == 0) break;
            buf[n] = '\0';
            cprintf("%s", buf);
            offset += n;
        }
        if (!do_follow) break;
        if (console_has_char()) {
            char c = console_getc();
            if (c == 'q' || c == 'Q' || c == 27 || c == 3) break;
        }
        if (console_interrupt_requested()) {
            console_interrupt_clear();
            break;
        }
        time_delay_us(50000);
        sched_yield();
    }
    if (do_clear) {
        klog_clear();
    }
}

static void cmd_echo(const char *arg) {
    if (arg) {
        while (*arg == ' ') arg++;
        size_t len = strlen(arg);
        if (len >= 2 && ((arg[0] == '"' && arg[len - 1] == '"') ||
                         (arg[0] == '\'' && arg[len - 1] == '\''))) {
            char unquoted[256];
            size_t copy_len = len - 2;
            if (copy_len >= sizeof(unquoted)) copy_len = sizeof(unquoted) - 1;
            memcpy(unquoted, arg + 1, copy_len);
            unquoted[copy_len] = '\0';
            cprintf("%s\n", unquoted);
            return;
        }
        cprintf("%s\n", arg);
    } else {
        cprintf("\n");
    }
}

typedef bool (*line_cb_t)(void *ctx, const char *line);

static bool stream_lines(const char *file_path, line_cb_t cb, void *ctx) {
    char line_buf[512];
    int line_pos = 0;

    if (g_pipe_in != NULL) {
        const char *p = g_pipe_in;
        const char *end = g_pipe_in + g_pipe_in_len;
        while (p < end) {
            char c = *p++;
            if (c == '\r') continue;
            if (c == '\n') {
                line_buf[line_pos] = '\0';
                if (!cb(ctx, line_buf)) return true;
                line_pos = 0;
            } else if (line_pos < (int)sizeof(line_buf) - 1) {
                line_buf[line_pos++] = c;
            }
        }
        if (line_pos > 0) {
            line_buf[line_pos] = '\0';
            cb(ctx, line_buf);
        }
        return true;
    }

    if (!file_path || !*file_path) return false;

    int fd = vfs_open(file_path, VFS_O_READ);
    if (fd < 0) {
        cprintf("cannot open %s\n", file_path);
        return true;
    }

    uint64_t offset = 0;
    char read_buf[512];
    bool stop = false;
    for (;;) {
        int n = vfs_pread(fd, read_buf, sizeof(read_buf), offset);
        if (n <= 0) break;
        for (int i = 0; i < n; i++) {
            char c = read_buf[i];
            if (c == '\r') continue;
            if (c == '\n') {
                line_buf[line_pos] = '\0';
                if (!cb(ctx, line_buf)) {
                    stop = true;
                    break;
                }
                line_pos = 0;
            } else if (line_pos < (int)sizeof(line_buf) - 1) {
                line_buf[line_pos++] = c;
            }
        }
        if (stop) break;
        offset += (uint64_t)n;
    }
    if (!stop && line_pos > 0) {
        line_buf[line_pos] = '\0';
        cb(ctx, line_buf);
    }
    vfs_close(fd);
    return true;
}

static char to_lower(char c) {
    if (c >= 'A' && c <= 'Z') return c + ('a' - 'A');
    return c;
}

static const char *str_casestr(const char *haystack, const char *needle) {
    if (!*needle) return haystack;
    for (; *haystack; haystack++) {
        const char *h = haystack;
        const char *n = needle;
        while (*h && *n && to_lower(*h) == to_lower(*n)) {
            h++;
            n++;
        }
        if (!*n) return haystack;
    }
    return NULL;
}

static bool grep_line_match(const char *line, const char *pat, bool case_insens) {
    if (!pat || !*pat) return true;
    if (case_insens) return str_casestr(line, pat) != NULL;
    return strstr(line, pat) != NULL;
}

typedef struct {
    const char *pat;
    bool case_insens;
    bool invert;
} grep_ctx_t;

static bool grep_cb(void *ctx, const char *line) {
    grep_ctx_t *gc = (grep_ctx_t *)ctx;
    bool match = grep_line_match(line, gc->pat, gc->case_insens);
    if (match != gc->invert) {
        cprintf("%s\n", line);
    }
    return true;
}

static void cmd_grep(const char *arg_str) {
    if (!arg_str) {
        cprintf("Usage: grep [-i] [-v] <pattern> [file]\n");
        return;
    }
    bool case_insens = false;
    bool invert = false;
    char pat_buf[64];
    pat_buf[0] = '\0';
    char file_buf[128];
    file_buf[0] = '\0';

    char token[128];
    const char *p = arg_str;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        int tlen = 0;
        bool quoted = (*p == '"' || *p == '\'');
        char qchar = quoted ? *p++ : '\0';
        while (*p && tlen < (int)sizeof(token) - 1) {
            if (quoted && *p == qchar) { p++; break; }
            if (!quoted && (*p == ' ' || *p == '\t')) break;
            token[tlen++] = *p++;
        }
        token[tlen] = '\0';
        if (token[0] == '-' && !quoted) {
            for (int k = 1; token[k]; k++) {
                if (token[k] == 'i') case_insens = true;
                else if (token[k] == 'v') invert = true;
            }
        } else if (pat_buf[0] == '\0') {
            strncpy(pat_buf, token, sizeof(pat_buf) - 1);
            pat_buf[sizeof(pat_buf) - 1] = '\0';
        } else if (file_buf[0] == '\0') {
            strncpy(file_buf, token, sizeof(file_buf) - 1);
            file_buf[sizeof(file_buf) - 1] = '\0';
        }
    }

    if (pat_buf[0] == '\0') {
        cprintf("Usage: grep [-i] [-v] <pattern> [file]\n");
        return;
    }

    grep_ctx_t gc = {
        .pat = pat_buf,
        .case_insens = case_insens,
        .invert = invert
    };
    if (!stream_lines(file_buf[0] ? file_buf : NULL, grep_cb, &gc)) {
        cprintf("Usage: grep [-i] [-v] <pattern> [file]\n");
    }
}

typedef struct {
    int max_lines;
    int cur_lines;
} head_ctx_t;

static bool head_cb(void *ctx, const char *line) {
    head_ctx_t *hc = (head_ctx_t *)ctx;
    if (hc->cur_lines < hc->max_lines) {
        cprintf("%s\n", line);
        hc->cur_lines++;
        return hc->cur_lines < hc->max_lines;
    }
    return false;
}

static void cmd_head(const char *arg_str) {
    int max_lines = 10;
    char file_buf[128];
    file_buf[0] = '\0';

    if (arg_str) {
        const char *p = arg_str;
        while (*p) {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            if (strncmp(p, "-n", 2) == 0) {
                p += 2;
                while (*p == ' ' || *p == '\t') p++;
                int val = 0;
                while (*p >= '0' && *p <= '9') val = val * 10 + (*p++ - '0');
                if (val > 0) max_lines = val;
            } else if (*p == '-' && p[1] >= '0' && p[1] <= '9') {
                p++;
                int val = 0;
                while (*p >= '0' && *p <= '9') val = val * 10 + (*p++ - '0');
                if (val > 0) max_lines = val;
            } else {
                int flen = 0;
                while (*p && *p != ' ' && *p != '\t' && flen < (int)sizeof(file_buf) - 1) {
                    file_buf[flen++] = *p++;
                }
                file_buf[flen] = '\0';
            }
        }
    }

    head_ctx_t hc = { .max_lines = max_lines, .cur_lines = 0 };
    if (!stream_lines(file_buf[0] ? file_buf : NULL, head_cb, &hc)) {
        cprintf("Usage: head [-n lines] [file]\n");
    }
}

static void print_tail_from_buf(const char *buf, size_t len, int max_lines) {
    if (!buf || len == 0 || max_lines <= 0) return;
    const char *p = buf + len - 1;
    int count = 0;
    if (*p == '\n') p--;
    while (p >= buf) {
        if (*p == '\n') {
            count++;
            if (count >= max_lines) {
                p++;
                break;
            }
        }
        p--;
    }
    if (p < buf) p = buf;
    cprintf("%s", p);
    if (len > 0 && buf[len - 1] != '\n') cprintf("\n");
}

static void cmd_tail(const char *arg_str) {
    int max_lines = 10;
    char file_buf[128];
    file_buf[0] = '\0';

    if (arg_str) {
        const char *p = arg_str;
        while (*p) {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            if (strncmp(p, "-n", 2) == 0) {
                p += 2;
                while (*p == ' ' || *p == '\t') p++;
                int val = 0;
                while (*p >= '0' && *p <= '9') val = val * 10 + (*p++ - '0');
                if (val > 0) max_lines = val;
            } else if (*p == '-' && p[1] >= '0' && p[1] <= '9') {
                p++;
                int val = 0;
                while (*p >= '0' && *p <= '9') val = val * 10 + (*p++ - '0');
                if (val > 0) max_lines = val;
            } else {
                int flen = 0;
                while (*p && *p != ' ' && *p != '\t' && flen < (int)sizeof(file_buf) - 1) {
                    file_buf[flen++] = *p++;
                }
                file_buf[flen] = '\0';
            }
        }
    }

    if (g_pipe_in != NULL) {
        print_tail_from_buf(g_pipe_in, g_pipe_in_len, max_lines);
        return;
    }

    if (file_buf[0] == '\0') {
        cprintf("Usage: tail [-n lines] [file]\n");
        return;
    }

    int fd = vfs_open(file_buf, VFS_O_READ);
    if (fd < 0) {
        cprintf("tail: cannot open %s\n", file_buf);
        return;
    }

    vfs_stat_t st;
    if (vfs_fstat(fd, &st) != 0 || st.size == 0) {
        vfs_close(fd);
        return;
    }

    uint32_t read_bytes = (st.size > 8192) ? 8192 : (uint32_t)st.size;
    uint64_t offset = st.size - read_bytes;

    scratch_t sc = {0};
    if (!scratch_acquire(&sc, read_bytes + 1)) {
        vfs_close(fd);
        return;
    }
    char *buf = (char *)sc.base;
    int n = vfs_pread(fd, buf, read_bytes, offset);
    vfs_close(fd);
    if (n > 0) {
        buf[n] = '\0';
        print_tail_from_buf(buf, (size_t)n, max_lines);
    }
    scratch_release(&sc);
}

static void cmd_wc(const char *arg_str) {
    bool opt_l = false, opt_w = false, opt_c = false;
    char file_buf[128];
    file_buf[0] = '\0';

    if (arg_str) {
        const char *p = arg_str;
        while (*p) {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            if (*p == '-') {
                p++;
                while (*p && *p != ' ' && *p != '\t') {
                    if (*p == 'l') opt_l = true;
                    else if (*p == 'w') opt_w = true;
                    else if (*p == 'c') opt_c = true;
                    p++;
                }
            } else {
                int flen = 0;
                while (*p && *p != ' ' && *p != '\t' && flen < (int)sizeof(file_buf) - 1) {
                    file_buf[flen++] = *p++;
                }
                file_buf[flen] = '\0';
            }
        }
    }

    bool show_all = (!opt_l && !opt_w && !opt_c);

    int lines = 0, words = 0, bytes = 0;
    bool in_word = false;

    if (g_pipe_in != NULL) {
        bytes = (int)g_pipe_in_len;
        for (size_t i = 0; i < g_pipe_in_len; i++) {
            char c = g_pipe_in[i];
            if (c == '\n') lines++;
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                in_word = false;
            } else if (!in_word) {
                in_word = true;
                words++;
            }
        }
    } else if (file_buf[0] != '\0') {
        int fd = vfs_open(file_buf, VFS_O_READ);
        if (fd < 0) {
            cprintf("wc: cannot open %s\n", file_buf);
            return;
        }
        uint64_t offset = 0;
        char buf[512];
        for (;;) {
            int n = vfs_pread(fd, buf, sizeof(buf), offset);
            if (n <= 0) break;
            bytes += n;
            for (int i = 0; i < n; i++) {
                char c = buf[i];
                if (c == '\n') lines++;
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                    in_word = false;
                } else if (!in_word) {
                    in_word = true;
                    words++;
                }
            }
            offset += (uint64_t)n;
        }
        vfs_close(fd);
    } else {
        cprintf("Usage: wc [-l] [-w] [-c] [file]\n");
        return;
    }

    if (show_all) {
        cprintf("%6d %6d %6d%s%s\n", lines, words, bytes, file_buf[0] ? " " : "", file_buf);
    } else {
        if (opt_l) cprintf("%d ", lines);
        if (opt_w) cprintf("%d ", words);
        if (opt_c) cprintf("%d ", bytes);
        if (file_buf[0]) cprintf("%s", file_buf);
        cprintf("\n");
    }
}

/* accepted: the last command's status, in whichever terminal ran it. */
static int g_shell_last_status = 0;

static inline char char_lower(char c) {
    if (c >= 'A' && c <= 'Z') return (char)(c + ('a' - 'A'));
    return c;
}

static bool wildcard_match(const char *pat, const char *str) {
    if (!pat || !str) return false;
    while (*pat) {
        if (*pat == '*') {
            while (*pat == '*') pat++;
            if (!*pat) return true;
            while (*str) {
                if (wildcard_match(pat, str)) return true;
                str++;
            }
            return false;
        } else if (*pat == '?' || char_lower(*pat) == char_lower(*str)) {
            if (!*str) return false;
            pat++;
            str++;
        } else {
            return false;
        }
    }
    return *str == '\0';
}

#define MAX_FIND_DEPTH 16

/* `path` holds the directory (`len` bytes, room for `cap`). Each name is read
 * straight onto its end, so the recursion carries one path rather than a path
 * and a name per level -- with long names that would be half a kilobyte of
 * stack a level. A name that does not fit what is left comes as its 8.3
 * alias, which still opens it. */
static void find_recurse(char *path, size_t len, size_t cap, const char *pattern, int depth) {
    if (depth > MAX_FIND_DEPTH) return;
    int fd = vfs_open(path, VFS_O_READ);
    if (fd < 0) {
        if (depth == 0) {
            cprintf("find: cannot open '%s'\n", path);
            g_shell_last_status = 1;
        }
        return;
    }
    size_t base = len;
    if (len == 0 || path[len - 1] != '/') path[base++] = '/';
    vfs_stat_t st;
    for (uint32_t i = 0; base + 1 < cap && vfs_readdir(fd, i, path + base, (uint32_t)(cap - base), &st) == 0; i++) {
        const char *name = path + base;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (!pattern || wildcard_match(pattern, name) || wildcard_match(pattern, path)) {
            cprintf("%s\n", path);
        }
        if (st.is_dir) find_recurse(path, strlen(path), cap, pattern, depth + 1);
    }
    path[len] = '\0';
    vfs_close(fd);
}

static void cmd_find(const char *arg_str) {
    char path_buf[128] = {0};
    char pat_buf[64] = {0};
    bool next_is_pat = false;

    if (arg_str) {
        const char *p = arg_str;
        while (*p) {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            char token[128];
            int tlen = 0;
            bool quoted = (*p == '"' || *p == '\'');
            char qchar = quoted ? *p++ : '\0';
            while (*p && tlen < (int)sizeof(token) - 1) {
                if (quoted && *p == qchar) { p++; break; }
                if (!quoted && (*p == ' ' || *p == '\t')) break;
                token[tlen++] = *p++;
            }
            token[tlen] = '\0';

            if (next_is_pat) {
                strncpy(pat_buf, token, sizeof(pat_buf) - 1);
                next_is_pat = false;
            } else if (strcmp(token, "-name") == 0 || strcmp(token, "-iname") == 0) {
                next_is_pat = true;
            } else if (token[0] == '-' && !quoted) {
                /* Ignore unknown flags */
            } else if (path_buf[0] == '\0' && token[0] == '/') {
                strncpy(path_buf, token, sizeof(path_buf) - 1);
            } else if (path_buf[0] == '\0' && (strchr(token, '*') || strchr(token, '?'))) {
                strncpy(pat_buf, token, sizeof(pat_buf) - 1);
            } else if (path_buf[0] == '\0') {
                strncpy(path_buf, token, sizeof(path_buf) - 1);
            } else if (pat_buf[0] == '\0') {
                strncpy(pat_buf, token, sizeof(pat_buf) - 1);
            }
        }
    }

    const char *pattern = pat_buf[0] ? pat_buf : NULL;
    char path[VFS_PATH_MAX + 2];
    ksnprintf(path, sizeof(path) - 1, "%s", path_buf[0] ? path_buf : "/");
    find_recurse(path, strlen(path), sizeof(path), pattern, 0);
    g_shell_last_status = 0;
}

static bool has_unquoted_seq(const char *s) {
    bool in_sq = false;
    bool in_dq = false;
    for (const char *p = s; *p; p++) {
        if (*p == '\'' && !in_dq) in_sq = !in_sq;
        else if (*p == '"' && !in_sq) in_dq = !in_dq;
        else if (!in_sq && !in_dq) {
            if (*p == ';') return true;
            if (*p == '&' && *(p + 1) == '&') return true;
        }
    }
    return false;
}

static void execute_command_sequence(const char *cmd_line) {
    const char *p = cmd_line;
    char cmd[256];
    bool in_sq = false;
    bool in_dq = false;

    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;

        int len = 0;
        int delim = 0; /* 1 = ';', 2 = '&&' */
        while (*p) {
            if (*p == '\'' && !in_dq) {
                in_sq = !in_sq;
                if (len < (int)sizeof(cmd) - 1) cmd[len++] = *p++;
            } else if (*p == '"' && !in_sq) {
                in_dq = !in_dq;
                if (len < (int)sizeof(cmd) - 1) cmd[len++] = *p++;
            } else if (!in_sq && !in_dq && *p == ';') {
                delim = 1;
                p++;
                break;
            } else if (!in_sq && !in_dq && *p == '&' && *(p + 1) == '&') {
                delim = 2;
                p += 2;
                break;
            } else {
                if (len < (int)sizeof(cmd) - 1) cmd[len++] = *p++;
                else p++;
            }
        }
        cmd[len] = '\0';
        while (len > 0 && (cmd[len - 1] == ' ' || cmd[len - 1] == '\t')) {
            cmd[--len] = '\0';
        }

        if (cmd[0] != '\0') {
            parse_and_eval_cmd(cmd);
            if (delim == 2 && g_shell_last_status != 0) {
                break;
            }
        }
    }
}

static bool has_unquoted_pipe(const char *s) {
    bool in_sq = false;
    bool in_dq = false;
    for (const char *p = s; *p; p++) {
        if (*p == '\'' && !in_dq) in_sq = !in_sq;
        else if (*p == '"' && !in_sq) in_dq = !in_dq;
        else if (*p == '|' && !in_sq && !in_dq) return true;
    }
    return false;
}

#define MAX_PIPE_STAGES 8

static void execute_pipeline(const char *cmd_line) {
    char stage_buf[512];
    strncpy(stage_buf, cmd_line, sizeof(stage_buf) - 1);
    stage_buf[sizeof(stage_buf) - 1] = '\0';

    char *stages[MAX_PIPE_STAGES];
    int num_stages = 0;

    bool in_sq = false, in_dq = false;
    char *p = stage_buf;
    char *stage_start = p;

    while (*p) {
        if (*p == '\'' && !in_dq) in_sq = !in_sq;
        else if (*p == '"' && !in_sq) in_dq = !in_dq;
        else if (*p == '|' && !in_sq && !in_dq) {
            *p = '\0';
            while (*stage_start == ' ' || *stage_start == '\t') stage_start++;
            char *end = p - 1;
            while (end >= stage_start && (*end == ' ' || *end == '\t')) *end-- = '\0';
            if (*stage_start && num_stages < MAX_PIPE_STAGES) {
                stages[num_stages++] = stage_start;
            }
            stage_start = p + 1;
        }
        p++;
    }
    while (*stage_start == ' ' || *stage_start == '\t') stage_start++;
    char *end = p - 1;
    while (end >= stage_start && (*end == ' ' || *end == '\t')) *end-- = '\0';
    if (*stage_start && num_stages < MAX_PIPE_STAGES) {
        stages[num_stages++] = stage_start;
    }

    if (num_stages <= 1) {
        if (num_stages == 1) parse_and_eval_cmd(stages[0]);
        return;
    }

    scratch_t sc_a = {0}, sc_b = {0};
    uint32_t pipe_buf_size = 16384;
    if (!scratch_acquire(&sc_a, pipe_buf_size) || !scratch_acquire(&sc_b, pipe_buf_size)) {
        scratch_release(&sc_a);
        scratch_release(&sc_b);
        pipe_buf_size = 4096;
        if (!scratch_acquire(&sc_a, pipe_buf_size) || !scratch_acquire(&sc_b, pipe_buf_size)) {
            scratch_release(&sc_a);
            scratch_release(&sc_b);
            cprintf("pipe: out of memory\n");
            return;
        }
    }
    char *buf_a = (char *)sc_a.base;
    char *buf_b = (char *)sc_b.base;

    char *cur_in = NULL;
    size_t cur_in_len = 0;
    char *cur_out = buf_a;

    for (int i = 0; i < num_stages; i++) {
        bool is_last = (i == num_stages - 1);
        g_pipe_in = cur_in;
        g_pipe_in_len = cur_in_len;

        if (!is_last) {
            console_capture(cur_out, pipe_buf_size - 1);
            parse_and_eval_cmd(stages[i]);
            uint32_t out_len = console_capture_end();
            cur_out[out_len] = '\0';
            cur_in = cur_out;
            cur_in_len = (size_t)out_len;
            cur_out = (cur_out == buf_a) ? buf_b : buf_a;
        } else {
            parse_and_eval_cmd(stages[i]);
        }
    }

    g_pipe_in = NULL;
    g_pipe_in_len = 0;
    scratch_release(&sc_a);
    scratch_release(&sc_b);
}

static void cmd_history(const char *arg) {
    if (arg && strcmp(arg, "clear") == 0) {
        line_editor_clear_history();
        cprintf("history: cleared\n");
        return;
    }
    int count = line_editor_history_count();
    if (count == 0) {
        cprintf("history: empty\n");
        return;
    }
    for (int i = 0; i < count; i++) {
        const char *item = line_editor_history_get(i);
        if (item) cprintf(" %2d  %s\n", i + 1, item);
    }
}

static void cmd_uname(void) {
    char buf[128];
    int len = vfs_read("/proc/version", buf, sizeof(buf));
    if (len >= 0) cprintf("%s", buf);
#if defined(CONFIG_TARGET_RV32)
    cprintf("Architecture: RISC-V 32-bit (RV32IMAC)\n");
#elif defined(CONFIG_TARGET_RV64)
    cprintf("Architecture: RISC-V 64-bit (RV64GC)\n");
#endif

#if defined(CONFIG_NOMMU)
    cprintf("Memory Mode: NOMMU Physical Direct Execution\n");
#elif defined(CONFIG_MMU)
    cprintf("Memory Mode: Sv39 Virtual Memory Page Tables\n");
#endif
    cprintf("Namespace: Universal Path Resolver (/flash0/, /sd0/, /ram0/, /proc/, /dev/, /srv/)\n");
}

/* Headless 9P mode: dedicates
 * this UART entirely to SLIP-framed 9P traffic and never returns to the
 * shell. This is the low-risk way to get a real 9P wire over a plain UART
 * (QEMU serial, RP2350 UART, a CP2102 dongle) without the RX
 * demultiplexing A3b would need to share the wire with the interactive
 * console -- that demux is deliberately deferred (see the A3 completion
 * notes). Only reachable by explicit user command; a reset is the only way
 * back. */
static void cmd_p9serve(void) {
    cprintf("\n[9P] Entering headless UART/SLIP 9P server mode -- this session will not\n");
    cprintf("     return to the shell. Reset the device to get the console back.\n\n");
    p9_link_t *link = uart_slip_get_link();
    for (;;) {
        p9_link_service(link);
    }
}

/* Shared-wire 9P mode: unlike
 * p9serve above, this returns to the shell immediately. It arms
 * drivers/uart_net.c's RX demux (off by default -- see its own doc
 * comments for the tradeoff this opts into) and registers the demuxed link
 * as a background 9P server, so SLIP-framed 9P traffic and normal
 * keystrokes can now share this UART: whichever arrives, uart_getc()
 * routes it to the right place. This is the single-cable story A3a's
 * headless mode doesn't cover (a real CP2102/RP2350 deployment with only
 * one wire back to the host). `p9share off` reverses both steps. */
/* Which links demand a key.
 *
 * Per link, because the policy is a property of the wire: the same server,
 * the same namespace, and a different answer depending on whether the request
 * arrived over a channel inside this address space, a cable on the desk, or
 * an Ethernet jack. With no arguments it lists what each link is currently
 * doing, which is the question anyone debugging a refused attach asks first.
 */
static void cmd_p9auth(const char *arg) {
    if (!arg || !*arg) {
        cprintf("9P authentication policy by link:\n");
        const char *dname, *dkind;
        bool dpresent;
        for (uint32_t i = 0; dev_info(i, &dname, &dkind, &dpresent); i++) {
            p9_link_t *l = (p9_link_t *)dev_get(dname, DEV_KIND_P9LINK);
            if (!l) continue;   /* not a 9P link, or not present */
            cprintf("  %-10s %s\n", dname, l->auth_required ? "REQUIRED" : "not required");
        }
        cprintf("Keys configured: %s\n", p9_auth_have_keys() ? "yes" : "NO -- a link set to "
                "REQUIRED will refuse every attach");
        return;
    }

    char name[16];
    unsigned i = 0;
    while (arg[i] && arg[i] != ' ' && i < sizeof(name) - 1) { name[i] = arg[i]; i++; }
    name[i] = '\0';
    while (arg[i] == ' ') i++;
    const char *state = &arg[i];

    p9_link_t *l = (p9_link_t *)dev_get(name, DEV_KIND_P9LINK);
    if (!l) { cprintf("p9auth: no such 9P link '%s' (see /proc/devices)\n", name); return; }

    if (strcmp(state, "on") == 0)       l->auth_required = true;
    else if (strcmp(state, "off") == 0) l->auth_required = false;
    else { cprintf("usage: p9auth <link> on|off\n"); return; }

    cprintf("p9auth: link '%s' now %s\n", name,
            l->auth_required ? "REQUIRES authentication" : "does not require authentication");
    if (l->auth_required && !p9_auth_have_keys()) {
        cprintf("p9auth: WARNING no keys configured (%s or %s) -- this link will now\n"
                "        refuse every attach, which is the intended failure direction.\n",
                P9_AUTH_KEYS_FILE, P9_AUTH_FALLBACK_KEY_FILE);
    }
}

/* --- `net`: what interfaces this board has, and what they have seen ---
 * Network interface configuration.
 *
 * The command name is the the network driver used, and it is
 * deliberately reused rather than renamed: `net` answering "no interfaces"
 * on a board that has none is a better answer than an unknown command, and
 * from R4 it answers about a real wire again.
 *
 * txtest/rxtest exist for the same reason their W5500 namesakes did -- a
 * driver that can neither be made to transmit nor observed receiving is
 * debugged by guesswork -- but they cost far less here, because the peer on
 * the other side is a Python script that can say byte-for-byte what it saw
 * (tests/netpeer.py, plan §4a). This is the pair R1 is verified with. */
static void cmd_net_status(void) { net_print_status(); }

#if CONFIG_DEV
/* A frame with somewhere to go and nothing to say: broadcast destination, our
 * own MAC as source, an EtherType of 0x88b5 (IEEE-reserved for local
 * experimental use, so it can never be mistaken for a real protocol), and a
 * payload naming itself and carrying a sequence number. A peer that receives
 * it can assert on every byte. */
static uint32_t build_test_frame(netif_t *nif, uint8_t *out, uint32_t seq) {
    uint32_t o = 0;
    for (uint32_t i = 0; i < 6; i++) out[o++] = 0xff;              /* broadcast */
    for (uint32_t i = 0; i < 6; i++) out[o++] = nif->mac[i];       /* source */
    out[o++] = 0x88; out[o++] = 0xb5;                              /* EtherType */
    const char *tag = "LUGALOS-NETIF-TEST";
    for (const char *p = tag; *p; p++) out[o++] = (uint8_t)*p;
    out[o++] = (uint8_t)(seq >> 24); out[o++] = (uint8_t)(seq >> 16);
    out[o++] = (uint8_t)(seq >> 8);  out[o++] = (uint8_t)seq;
    /* Padded to the 60-byte minimum a real Ethernet segment wants, so the
     * same frame is legal on the ENC28J60 in R4 without a second shape. */
    while (o < 60) out[o++] = 0;
    return o;
}
#endif

#if CONFIG_DEV
static void cmd_net_txtest(unsigned count) {
    netif_t *nif = netif_default();
    if (!nif) { cprintf("net: no interfaces.\n"); return; }
    if (count == 0) count = 1;

    uint8_t frame[64];
    unsigned sent = 0;
    for (unsigned i = 0; i < count; i++) {
        uint32_t len = build_test_frame(nif, frame, i);
        if (netif_send(nif, frame, len) > 0) sent++;
    }
    cprintf("net: %u/%u test frames sent on %s (%lu tx errors total)\n",
            sent, count, nif->name, (unsigned long)nif->tx_errors);
}
#endif

#if CONFIG_DEV
static void cmd_net_rxtest(unsigned count) {
    netif_t *nif = netif_default();
    if (!nif) { cprintf("net: no interfaces.\n"); return; }
    if (count == 0) count = 1;

    cprintf("net: waiting for %u frame%s the stack does not claim...\n",
            count, count == 1 ? "" : "s");

    /* Drains net/stack.c's latch. The yield is what lets `netsrv` run at all:
     * without it this loop starves the task that fills the latch. Bounded by
     * iterations rather than by time, because this shell has no sleep that
     * does not also stop being responsive, and a diagnostic that waits
     * forever for a peer that will never speak is worse than one that gives
     * up and says so. */
    unsigned got = 0;
    uint8_t head[NET_UNCLAIMED_HEAD];
    for (unsigned long spin = 0; spin < 200000ul && got < count; spin++) {
        uint32_t n = net_take_unclaimed(head);
        if (n == 0) { sched_yield(); continue; }
        char src[18], dst[18];
        netif_mac_str(head, dst);
        netif_mac_str(head + 6, src);
        cprintf("net: rx %lu bytes, %s -> %s, type 0x%02x%02x\n",
                (unsigned long)n, src, dst, head[12], head[13]);
        got++;
    }
    if (got < count) cprintf("net: gave up after %u/%u frames\n", got, count);
    else cprintf("net: rxtest done, %u frames\n", got);
}
#endif

/* `net udpecho [port]` -- binds a UDP port and echoes whatever arrives back
 * to its sender.
 *
 * Seven lines that make the UDP path testable from outside without inventing
 * a protocol: the peer sends a datagram, gets the same bytes back from the
 * same address, and has therefore exercised bind, dispatch, the pseudo-header
 * checksum in both directions, and the ARP resolution behind the reply. Port
 * 7 by default because that is what the echo service has been since RFC 862.
 * There is no unbind command: the binding is meant to outlive the command
 * that made it, and a reboot is the way out. */
static void udp_echo_cb(void *ctx, const uint8_t src_ip[IPV4_LEN], uint16_t src_port,
                        const uint8_t *data, uint32_t len) {
    uint16_t port = (uint16_t)(uintptr_t)ctx;
    udp_send(src_ip, src_port, port, data, len);
    cprintf("net: udpecho %lu bytes from %u.%u.%u.%u:%u\n",
            (unsigned long)len, src_ip[0], src_ip[1], src_ip[2], src_ip[3], src_port);
}

/* `ntp [server]` -- R6: ask one server what time it is, and believe it.
 *
 * With no argument it asks the configured **gateway**. Not a guess dressed up
 * as a default: a home segment's router is the one address this board already
 * knows, and it is running an NTP server far more often than not. When it is
 * not, the answer is a three-second timeout naming the address it tried,
 * which is a better failure than refusing to act without an argument. A
 * server address is deliberately *not* stored in the identity record -- that
 * is a per-site fact, not a per-board one, and I9 put the address in the
 * record precisely because the address is per-board. */
static void cmd_ntp(const char *arg) {
    uint8_t server[IPV4_LEN];

    while (arg && *arg == ' ') arg++;
    if (arg && *arg) {
        if (!ipv4_parse(arg, server)) {
            cprintf("ntp: '%s' is not a dotted quad\n", arg);
            cprintf("usage: ntp [server-ip]   (no argument asks the gateway)\n");
            return;
        }
    } else {
        const net_state_t *st = net_state();
        if (!st || !st->configured) {
            cprintf("ntp: no address configured -- set one with `netcfg`, or give a server\n");
            return;
        }
        memcpy(server, st->gw, IPV4_LEN);
        if (!server[0] && !server[1] && !server[2] && !server[3]) {
            cprintf("ntp: no gateway configured, so there is nothing to ask by default\n");
            cprintf("usage: ntp <server-ip>\n");
            return;
        }
        cprintf("ntp: asking the gateway, %u.%u.%u.%u\n",
                server[0], server[1], server[2], server[3]);
    }

    console_interrupt_clear();
    ntp_result_t r;
    int rc = ntp_sync(server, 3000u, &r);
    if (rc != 0) {
        cprintf("ntp: %s\n", ntp_err_str(rc));
        if (rc == NTP_ERR_KISS) cprintf("  the server's reason: \"%s\"\n", r.refid);
        return;
    }
    ntp_print_result(&r, true);
}

static void cmd_net_udpecho(unsigned port) {
    if (port == 0 || port > 65535u) port = 7;
    if (udp_bind((uint16_t)port, udp_echo_cb, (void *)(uintptr_t)port) != 0) {
        cprintf("net: could not bind UDP port %u (already bound, or no slots)\n", port);
        return;
    }
    cprintf("net: echoing UDP on port %u\n", port);
}

#if CONFIG_DEV
/* `net echotest <ip> <port> [bytes]` -- Q0's byte stream, end to end.
 *
 * The counterpart to `net txtest`/`net rxtest` one layer up: those prove a
 * driver moves frames, this proves a *connection* moves bytes in order and
 * without loss. It dials an ordinary TCP echo server (tests/echoserver.py, or
 * anything that returns what it is given), writes a position-dependent
 * pattern and checks every byte that comes back against the same pattern --
 * so a duplicated, dropped or reordered run is caught, not only a corrupted
 * byte.
 *
 * The write loop is the part worth reading. tcp_stream_write() takes what
 * fits and says how much, and the task that drains the buffer is `netsrv` --
 * so the yield is not politeness, it is the only reason the loop terminates.
 * Same shape as ntp_query()'s wait, and the same Ctrl-C check inside it. */
static uint8_t echotest_byte(uint32_t i) {
    return (uint8_t)(i * 31u + (i >> 8) * 7u + 13u);
}
#endif

#if CONFIG_DEV
static void cmd_net_echotest(const char *arg) {
    while (*arg == ' ') arg++;

    char ipbuf[16];
    uint32_t n = 0;
    while (*arg && *arg != ' ' && n < sizeof(ipbuf) - 1) ipbuf[n++] = *arg++;
    ipbuf[n] = '\0';

    uint8_t ip[IPV4_LEN];
    if (!ipv4_parse(ipbuf, ip)) {
        cprintf("usage: net echotest <ip> <port> [bytes]\n");
        return;
    }
    while (*arg == ' ') arg++;
    unsigned port = 0;
    while (*arg >= '0' && *arg <= '9') port = port * 10u + (unsigned)(*arg++ - '0');
    if (port == 0 || port > 65535u) {
        cprintf("usage: net echotest <ip> <port> [bytes]\n");
        return;
    }
    while (*arg == ' ') arg++;
    unsigned total = 0;
    while (*arg >= '0' && *arg <= '9') total = total * 10u + (unsigned)(*arg++ - '0');
    if (total == 0) total = 8192u;

    tcp_stream_t st;
    if (tcp_stream_open(&st, ip, (uint16_t)port) != 0) {
        cprintf("net: could not open a stream (no address configured, or both "
                "connection slots are busy)\n");
        return;
    }
    console_interrupt_clear();
    cprintf("net: echotest to %s:%u, %u bytes\n", ipbuf, port, total);

    int rc;
    uint64_t deadline = time_get_ms() + 5000u;
    while ((rc = tcp_stream_ready(&st)) == 0) {
        if (console_interrupt_requested()) {
            cprintf("net: interrupted while connecting\n");
            tcp_stream_close(&st);
            return;
        }
        if (time_get_ms() >= deadline) {
            cprintf("net: no answer to the SYN after 5 s\n");
            tcp_stream_close(&st);
            return;
        }
        sched_yield();
    }
    if (rc < 0) {
        cprintf("net: connection refused or unreachable\n");
        tcp_stream_close(&st);
        return;
    }

    uint8_t wbuf[256], rbuf[256];
    uint32_t sent = 0, got = 0;
    uint32_t bad_at = 0xffffffffu;
    const char *failed = NULL;
    uint64_t t0 = time_get_ms();
    uint64_t last_progress = t0;

    while (got < total) {
        bool progress = false;

        if (sent < total) {
            uint32_t chunk = total - sent;
            if (chunk > sizeof(wbuf)) chunk = (uint32_t)sizeof(wbuf);
            for (uint32_t i = 0; i < chunk; i++) wbuf[i] = echotest_byte(sent + i);
            int w = tcp_stream_write(&st, wbuf, chunk);
            if (w < 0) { failed = "the connection went away while writing"; break; }
            if (w > 0) { sent += (uint32_t)w; progress = true; }
        }

        int r = tcp_stream_read(&st, rbuf, sizeof(rbuf));
        if (r < 0) { failed = "the connection went away while reading"; break; }
        if (r > 0) {
            for (int i = 0; i < r; i++) {
                if (rbuf[i] != echotest_byte(got + (uint32_t)i)) {
                    bad_at = got + (uint32_t)i;
                    break;
                }
            }
            got += (uint32_t)r;
            progress = true;
            if (bad_at != 0xffffffffu) break;
        }

        if (console_interrupt_requested()) { failed = "interrupted"; break; }

        if (progress) {
            last_progress = time_get_ms();
        } else if (time_get_ms() - last_progress > 5000u) {
            failed = "stalled for 5 s with neither side moving";
            break;
        }
        sched_yield();
    }

    uint64_t ms = time_get_ms() - t0;
    bool peer_closed = tcp_stream_peer_closed(&st);
    tcp_stream_close(&st);

    if (bad_at != 0xffffffffu) {
        cprintf("net: echotest MISMATCH at byte %lu (wrote %lu, read %lu)\n",
                (unsigned long)bad_at, (unsigned long)sent, (unsigned long)got);
    } else if (failed) {
        cprintf("net: echotest failed -- %s (wrote %lu, read %lu of %u)\n",
                failed, (unsigned long)sent, (unsigned long)got, total);
    } else {
        unsigned long rate = (unsigned long)(ms ? ((uint64_t)total * 1000u) / ms : 0u);
        cprintf("net: echotest ok, %u bytes echoed in %lu ms (%lu B/s)%s\n",
                total, (unsigned long)ms, rate,
                peer_closed ? ", peer had closed" : "");
    }
}
#endif

static void shell_mqtt_message(const char *topic, const uint8_t *payload,
                               uint32_t len, bool retained, void *ctx);

/* `mqtt ...`.
 *
 *   mqtt                              what the client is doing
 *   mqtt selftest                     the varint boundary vector; no network
 *   mqtt connect <ip>[:port] [user [pass]]
 *   mqtt pub <topic> <payload...>
 *   mqtt disconnect
 *
 * The connection is serviced while a command runs and not between commands:
 * until `mqttd` (Q5) exists there is no task whose job that is, so a session
 * left idle past the keepalive is dropped by the broker. Stated here because
 * it looks like a bug and is a missing milestone. */
static void cmd_mqtt(const char *arg) {
    while (*arg == ' ') arg++;

    if (!*arg) { mqtt_print_status(); return; }

    if (strncmp(arg, "selftest", 8) == 0) {
        mqtt_selftest(true);
        return;
    }

    if (strncmp(arg, "disconnect", 10) == 0) {
        if (mqtt_state() == MQTT_CLOSED) { cprintf("mqtt: not connected\n"); return; }
        mqtt_disconnect();
        cprintf("mqtt: disconnected\n");
        return;
    }

    if (strncmp(arg, "connect", 7) == 0) {
        const char *a = arg + 7;
        while (*a == ' ') a++;
        bool tls = strncmp(a, "tls://", 6) == 0;
        if (tls) a += 6;

        char host[24];
        uint32_t n = 0;
        while (*a && *a != ' ' && *a != ':' && n < sizeof(host) - 1u) host[n++] = *a++;
        host[n] = '\0';

        mqtt_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.tls = tls;
        if (!ipv4_parse(host, cfg.broker)) {
            cprintf("usage: mqtt connect [tls://]<ip>[:port] [user [password]]\n");
            return;
        }
        if (*a == ':') {
            a++;
            unsigned port = 0;
            while (*a >= '0' && *a <= '9') port = port * 10u + (unsigned)(*a++ - '0');
            cfg.port = (uint16_t)port;
        }

        /* Username and password, each up to the next space. Copied into
         * buffers with a lifetime past this call because mqtt_connect() keeps
         * the config; the strings in `cmd_line` do not outlive the command. */
        /* accepted: `mqtt`/`mqttd` parse their credentials here; two terminals at once
         * mix them. */
        static char user[64], pass[64];
        user[0] = pass[0] = '\0';
        while (*a == ' ') a++;
        n = 0;
        while (*a && *a != ' ' && n < sizeof(user) - 1u) user[n++] = *a++;
        user[n] = '\0';
        while (*a == ' ') a++;
        n = 0;
        while (*a && *a != ' ' && n < sizeof(pass) - 1u) pass[n++] = *a++;
        pass[n] = '\0';
        if (user[0]) cfg.username = user;
        if (pass[0]) cfg.password = pass;

        if (pass[0] && !user[0]) {
            cprintf("mqtt: MQTT 3.1.1 has no password without a username\n");
            return;
        }

        console_interrupt_clear();
        cprintf("mqtt: connecting to %s%s:%u...\n", cfg.tls ? "tls://" : "", host,
                cfg.port ? cfg.port : (unsigned)(cfg.tls ? MQTT_DEFAULT_TLS_PORT : MQTT_DEFAULT_PORT));
        int rc = mqtt_connect(&cfg, 8000u);
        if (rc != 0) {
            cprintf("mqtt: %s\n", mqtt_err_str(rc));
            return;
        }
        mqtt_print_status();
        return;
    }

    if (strncmp(arg, "sub ", 4) == 0 || strncmp(arg, "unsub ", 6) == 0) {
        bool sub = arg[0] == 's';
        const char *a = arg + (sub ? 4 : 6);
        while (*a == ' ') a++;
        if (!*a) {
            cprintf("usage: mqtt %s <topic-filter>\n", sub ? "sub" : "unsub");
            return;
        }
        /* The filter is copied into a static: mqtt_subscribe() only needs it
         * for the call, but the handler prints topics for the rest of the
         * session and `cmd_line` is gone by then. */
        /* accepted: `mqtt` parses its filter here. */
        static char filter[MQTT_TOPIC_MAX + 1];
        strncpy(filter, a, sizeof(filter) - 1);
        filter[sizeof(filter) - 1] = '\0';

        console_interrupt_clear();
        if (sub) mqtt_set_handler(shell_mqtt_message, NULL);
        int rc = sub ? mqtt_subscribe(filter, 5000u) : mqtt_unsubscribe(filter, 5000u);
        if (rc == MQTT_ERR_REFUSED) {
            cprintf("mqtt: the broker declined \"%s\" -- usually an ACL\n", filter);
            return;
        }
        if (rc != 0) { cprintf("mqtt: %s\n", mqtt_err_str(rc)); return; }
        cprintf("mqtt: %ssubscribed %s \"%s\"\n", sub ? "" : "un",
                sub ? "to" : "from", filter);
        if (sub)
            cprintf("      arrivals print as they come in, while something pumps the "
                    "connection (`mqttd`, or another mqtt command)\n");
        return;
    }

    if (strncmp(arg, "pub ", 4) == 0) {
        const char *a = arg + 4;
        while (*a == ' ') a++;
        char topic[MQTT_TOPIC_MAX + 1];
        uint32_t n = 0;
        while (*a && *a != ' ' && n < sizeof(topic) - 1u) topic[n++] = *a++;
        topic[n] = '\0';
        while (*a == ' ') a++;
        if (!topic[0]) {
            cprintf("usage: mqtt pub <topic> <payload>\n");
            return;
        }
        console_interrupt_clear();
        int rc = mqtt_publish(topic, a, (uint32_t)strlen(a), false);
        if (rc != 0) { cprintf("mqtt: %s\n", mqtt_err_str(rc)); return; }
        cprintf("mqtt: published %lu bytes to %s\n", (unsigned long)strlen(a), topic);
        return;
    }

    cprintf("usage: mqtt [selftest | connect <ip>[:port] [user [pass]] | "
            "pub <topic> <payload>\n");
    cprintf("            | sub <filter> | unsub <filter> | disconnect]\n");
}

/* `sensor [selftest]`.
 *
 * With no argument: one forced-mode measurement, compensated, in units a
 * person reads. `sensor selftest` runs the compensation arithmetic against a
 * vector computed independently by tools/bme280_reference.py, and needs no
 * sensor, no bus and no hardware -- which is why it runs in CI on both QEMU
 * targets. */
/* clcd: the 20x4 character LCD. `clcd at X Y TEXT` is the dashboard use (no scrolling, only
 * changed characters are sent), `clcd print|type` the terminal use. */
/* `script`: the Lisp program kept in the EEPROM and run at boot (drivers/eeprom_script.h). */
/* accepted: where `script put` appends; one staging session at a time, a command's own state */
static uint32_t g_script_put;

static const char *script_err(int r) {
    switch (r) {
    case EEPROM_SCRIPT_NONE:   return "no script stored";
    case EEPROM_SCRIPT_BADCRC: return "the text does not match its checksum";
    case EEPROM_SCRIPT_TOOBIG: return "empty, or too big for the EEPROM";
    case EEPROM_SCRIPT_BADTXT: return "not text (a NUL or control character)";
    default:                   return "the EEPROM did not answer";
    }
}

static void cmd_script(const char *arg) {
    while (*arg == ' ') arg++;
    if (*arg == '\0') {
        int n = eeprom_script_check();
        if (n > 0) cprintf("script: %d bytes stored (of %u), checksum ok; runs at boot\n", n, (unsigned)EEPROM_SCRIPT_MAX);
        else cprintf("script: %s\n", script_err(n));
    } else if (strcmp(arg, "show") == 0) {
        scratch_t sc;
        if (!scratch_acquire(&sc, EEPROM_SCRIPT_MAX + 1u)) { cprintf("script: no memory\n"); return; }
        int n = eeprom_script_read((char *)sc.base, EEPROM_SCRIPT_MAX + 1u);
        if (n > 0) { console_puts((const char *)sc.base); if (((char *)sc.base)[n - 1] != '\n') cprintf("\n"); }
        else cprintf("script: %s\n", script_err(n));
        scratch_release(&sc);
    } else if (strcmp(arg, "run") == 0) {
        lisp_lock();
        if (!lisp_run_eeprom_script()) cprintf("script: nothing to run (%s)\n", script_err(eeprom_script_check()));
        lisp_unlock();
    } else if (strcmp(arg, "clear") == 0) {
        cprintf(eeprom_script_clear() ? "script: cleared\n" : "script: the EEPROM did not answer\n");
    } else if (strcmp(arg, "begin") == 0) {
        g_script_put = 0;
        cprintf(eeprom_script_clear() ? "script: ready for `script put HEX`, then `script commit`\n" : "script: the EEPROM did not answer\n");
    } else if (strncmp(arg, "put ", 4) == 0) {
        uint8_t b[64];
        uint32_t n = 0;
        for (const char *p = arg + 4; *p && n < sizeof(b); ) {
            while (*p == ' ') p++;
            if (!p[0] || !p[1]) break;
            int hi = (p[0] >= '0' && p[0] <= '9') ? p[0] - '0' : (p[0] >= 'a' && p[0] <= 'f') ? p[0] - 'a' + 10 : -1;
            int lo = (p[1] >= '0' && p[1] <= '9') ? p[1] - '0' : (p[1] >= 'a' && p[1] <= 'f') ? p[1] - 'a' + 10 : -1;
            if (hi < 0 || lo < 0) { cprintf("script: bad hex\n"); return; }
            b[n++] = (uint8_t)(hi * 16 + lo);
            p += 2;
        }
        int r = eeprom_script_put(g_script_put, b, n);
        if (r < 0) { cprintf("script: put failed: %s\n", script_err(r)); return; }
        g_script_put += n;
    } else if (strcmp(arg, "commit") == 0) {
        int r = eeprom_script_commit(g_script_put);
        if (r == 0) cprintf("script: committed %lu bytes\n", (unsigned long)g_script_put);
        else cprintf("script: commit failed: %s\n", script_err(r));
    } else if (strncmp(arg, "save ", 5) == 0) {
        const char *path = arg + 5;
        while (*path == ' ') path++;
        scratch_t sc;
        if (!scratch_acquire(&sc, EEPROM_SCRIPT_MAX + 1u)) { cprintf("script: no memory\n"); return; }
        int n = vfs_read(path, sc.base, EEPROM_SCRIPT_MAX + 1u);
        if (n <= 0) cprintf("script: cannot read %s\n", path);
        else if ((uint32_t)n > EEPROM_SCRIPT_MAX) cprintf("script: %s is %d bytes; the most is %u\n", path, n, (unsigned)EEPROM_SCRIPT_MAX);
        else {
            int r = eeprom_script_write((const char *)sc.base, (uint32_t)n);
            if (r == 0) cprintf("script: stored %d bytes from %s\n", n, path);
            else cprintf("script: not stored: %s\n", script_err(r));
        }
        scratch_release(&sc);
    } else if (strcmp(arg, "selftest") == 0) {
        eeprom_script_selftest(true);
    } else {
        cprintf("usage: script [show | run | clear | save PATH | begin | put HEX | commit | selftest]\n");
    }
}

/* The dashboard program (tools/sd_root/demos/clcd_dash.lisp), embedded in the image. */
extern const char g_clcd_dash_lisp[];

static void cmd_clcd(const char *arg) {
    while (*arg == ' ') arg++;
    if (*arg == '\0') {
        lcd2004_print_status();
        return;
    }
    if (strncmp(arg, "init", 4) == 0) {
        unsigned addr = 0;
        for (const char *q = arg + 4; *q; q++) {
            if (*q >= '0' && *q <= '9') addr = addr * 16u + (unsigned)(*q - '0');
            else if (*q >= 'a' && *q <= 'f') addr = addr * 16u + (unsigned)(*q - 'a' + 10);
        }
        cprintf(lcd2004_init((uint8_t)addr) ? "clcd: display ready at 0x%02x\n"
                                            : "clcd: no display answered (0x%02x)\n",
                addr ? addr : (unsigned)lcd2004_address());
        return;
    }
    if (strcmp(arg, "clear") == 0) {
        lcd2004_clear();
    } else if (strncmp(arg, "at ", 3) == 0) {
        const char *p = arg + 3;
        unsigned xy[2] = { 0, 0 };
        for (int i = 0; i < 2; i++) {
            while (*p == ' ') p++;
            if (*p < '0' || *p > '9') { cprintf("usage: clcd at X Y TEXT\n"); return; }
            while (*p >= '0' && *p <= '9') xy[i] = xy[i] * 10u + (unsigned)(*p++ - '0');
        }
        if (*p == ' ') p++;
        lcd2004_put_at(xy[0], xy[1], p);
    } else if (strncmp(arg, "print ", 6) == 0 || strncmp(arg, "type ", 5) == 0) {
        bool nl = arg[1] == 'r';
        const char *t = arg + (nl ? 6 : 5);
        lcd2004_term_write(t, strlen(t));
        if (nl) lcd2004_term_write("\n", 1);
    } else if (strncmp(arg, "bl ", 3) == 0) {
        lcd2004_backlight(strcmp(arg + 3, "off") != 0);
        return;
    } else if (strncmp(arg, "cursor ", 7) == 0) {
        lcd2004_cursor_visible(strcmp(arg + 7, "off") != 0);
    } else if (strncmp(arg, "mirror", 6) == 0) {
        const char *m = arg + 6;
        while (*m == ' ') m++;
        if (*m == '\0') {
            cprintf("clcd: console mirror %s\n", lcd2004_mirror_active() ? "on" : "off");
        } else if (strcmp(m, "on") == 0 || strcmp(m, "off") == 0) {
            bool want = m[1] == 'n';
            if (!lcd2004_mirror(want)) cprintf("clcd: no display answered\n");
            else cprintf("clcd: console mirror %s\n", want ? "on" : "off");
        } else {
            cprintf("usage: clcd mirror [on|off]\n");
        }
        return;
    } else if (strncmp(arg, "dash", 4) == 0) {
        unsigned long rounds = 0;
        for (const char *q = arg + 4; *q; q++) if (*q >= '0' && *q <= '9') rounds = rounds * 10u + (unsigned long)(*q - '0');
        bool was = lcd2004_mirror_active();
        char call[40];
        ksnprintf(call, sizeof(call), "(clcd-dash %lu)", rounds);
        cprintf("clcd: sensor dashboard%s -- Ctrl-C stops it\n", rounds ? "" : " until");
        lisp_lock();
        (void)lisp_eval_string(g_clcd_dash_lisp);
        (void)lisp_eval_string(call);
        lisp_unlock();
        if (was) {
            lcd2004_clear();                      /* after a Ctrl-C the dashboard is still on it */
            (void)lcd2004_mirror(true);
        }
        return;
    } else if (strcmp(arg, "dump") == 0) {
        lcd2004_dump();
        return;
    } else if (strcmp(arg, "selftest") == 0) {
        lcd2004_selftest(true);
        return;
    } else {
        cprintf("usage: clcd [init [ADDR] | clear | at X Y TEXT | print TEXT | type TEXT | cursor on|off | bl on|off | mirror on|off | dash [rounds] | dump | selftest]\n");
        return;
    }
    if (!lcd2004_flush()) cprintf("clcd: the display did not answer\n");
}

static void cmd_sensor(const char *arg) {
    while (*arg == ' ') arg++;
    if (strncmp(arg, "period", 6) == 0) {
        unsigned long secs = 0;
        for (const char *q = arg + 6; *q; q++) if (*q >= '0' && *q <= '9') secs = secs * 10u + (unsigned long)(*q - '0');
        if (secs) (void)sensor_hub_sampler_start((uint32_t)secs);
        cprintf("sensor: environmental sensors every %lu s (from the next round)\n",
                (unsigned long)sensor_hub_sample_period_s());
        return;
    }
    if (strncmp(arg, "selftest", 8) == 0) {
        bme280_selftest(true);
        bme680_selftest(true);
        ccs811_selftest(true);
        sgp30_selftest(true);
        scd4x_selftest(true);
        tlv493d_selftest(true);
        mmc5983_selftest(true);
        rm3100_selftest(true);
        tsl2561_selftest(true);
        tsl2591_selftest(true);
        mics6814_selftest(true);
        mhz19b_selftest(true);
        hdc1080_selftest(true);
        mcp9808_selftest(true);
        tmp117_selftest(true);
        ina226_selftest(true);
        battery_selftest(true);
        bmi270_selftest(true);
        orient_selftest(true);
        sensor_derived_selftest(true);
        return;
    }
    if (strncmp(arg, "lux", 3) == 0) {
        /* A conversion now, not the hub's cached sample (60 s by default) */
        if (tsl2591_is_detected()) tsl2591_print_status();
        else if (tsl2561_is_detected()) tsl2561_print_status();
        else cprintf("sensor: no light sensor (tsl2591, tsl2561) found\n");
        return;
    }
    if (strncmp(arg, "init", 4) == 0) {
        sensor_hub_init();
        if (sensor_hub_device_count() == 0) {
            cprintf("sensor: nothing found at 0x76 or 0x77\n");
        } else {
            sensor_hub_print_status();
        }
        return;
    }
    if (strncmp(arg, "cal", 3) == 0) {
        const char *sub = arg + 3;
        while (*sub == ' ') sub++;
        if (*sub == '\0' || strcmp(sub, "show") == 0) {
            sensor_cal_blob_t cur;
            sensor_hub_cal_get_current(&cur);
            cprintf("Active Sensor Baselines:\n");
            cprintf("  SGP30: eCO2=%u, TVOC=%u\n", cur.sgp30_eco2_base, cur.sgp30_tvoc_base);
            cprintf("  CCS811: 0x%04x (%u)\n", cur.ccs811_base, cur.ccs811_base);
            cprintf("  MiCS-6814 R0: NH3=%u, CO=%u, NO2=%u\n", cur.mics6814_r0_nh3, cur.mics6814_r0_co, cur.mics6814_r0_no2);
            cprintf("  BME680: %lu Ohm\n", (unsigned long)cur.bme680_r_base);
            sensor_cal_blob_t saved;
            if (sensor_hub_cal_has_saved(&saved)) {
                cprintf("Stored Baselines in Flash Identity Store:\n");
                cprintf("  SGP30: eCO2=%u, TVOC=%u\n", saved.sgp30_eco2_base, saved.sgp30_tvoc_base);
                cprintf("  CCS811: 0x%04x (%u)\n", saved.ccs811_base, saved.ccs811_base);
                cprintf("  MiCS-6814 R0: NH3=%u, CO=%u, NO2=%u\n", saved.mics6814_r0_nh3, saved.mics6814_r0_co, saved.mics6814_r0_no2);
                cprintf("  BME680: %lu Ohm\n", (unsigned long)saved.bme680_r_base);
            } else {
                cprintf("Stored Baselines in Flash: none (uncalibrated flash)\n");
            }
            sensor_cal_blob_t eep_saved;
            if (sensor_hub_cal_eeprom_has_saved(&eep_saved)) {
                cprintf("Stored Baselines in AT24C32 EEPROM (0x57):\n");
                cprintf("  SGP30: eCO2=%u, TVOC=%u\n", eep_saved.sgp30_eco2_base, eep_saved.sgp30_tvoc_base);
                cprintf("  CCS811: 0x%04x (%u)\n", eep_saved.ccs811_base, eep_saved.ccs811_base);
                cprintf("  MiCS-6814 R0: NH3=%u, CO=%u, NO2=%u\n", eep_saved.mics6814_r0_nh3, eep_saved.mics6814_r0_co, eep_saved.mics6814_r0_no2);
                cprintf("  BME680: %lu Ohm\n", (unsigned long)eep_saved.bme680_r_base);
            }
            return;
        }
        if (strcmp(sub, "save") == 0) {
            if (sensor_hub_cal_save()) {
                cprintf("sensor cal: active baselines saved to persistent identity store\n");
            } else {
                cprintf("sensor cal: save failed (identity store unavailable)\n");
            }
            return;
        }
        if (strcmp(sub, "restore") == 0) {
            if (sensor_hub_cal_restore()) {
                cprintf("sensor cal: baselines restored from persistent identity store\n");
            } else {
                cprintf("sensor cal: restore failed (no valid calibration found)\n");
            }
            return;
        }
        if (strncmp(sub, "clear", 5) == 0 || strncmp(sub, "reset", 5) == 0) {
            const char *dev = sub + 5;
            while (*dev == ' ') dev++;
            if (*dev == '\0' || strcmp(dev, "all") == 0) {
                if (sensor_hub_cal_clear()) {
                    cprintf("sensor cal: stored calibration cleared across all sensors\n");
                } else {
                    cprintf("sensor cal: clear failed\n");
                }
            } else {
                if (sensor_hub_cal_clear_dev(dev)) {
                    cprintf("sensor cal: baseline reset/cleared for '%s'\n", dev);
                } else {
                    cprintf("sensor cal: unknown sensor '%s' (valid: ccs811, sgp30, mics6814, bme680, all)\n", dev);
                }
            }
            return;
        }
        if (strcmp(sub, "eeprom save") == 0 || strcmp(sub, "eeprom-save") == 0) {
            if (sensor_hub_cal_eeprom_save()) {
                cprintf("sensor cal: active baselines saved to AT24C32 EEPROM (0x57)\n");
            } else {
                cprintf("sensor cal: save to EEPROM failed (no EEPROM detected)\n");
            }
            return;
        }
        if (strcmp(sub, "eeprom restore") == 0 || strcmp(sub, "eeprom-restore") == 0) {
            if (sensor_hub_cal_eeprom_restore()) {
                cprintf("sensor cal: baselines restored from AT24C32 EEPROM (0x57)\n");
            } else {
                cprintf("sensor cal: restore from EEPROM failed (no valid calibration)\n");
            }
            return;
        }
        if (strcmp(sub, "eeprom clear") == 0 || strcmp(sub, "eeprom-clear") == 0) {
            if (sensor_hub_cal_eeprom_clear()) {
                cprintf("sensor cal: calibration cleared from AT24C32 EEPROM\n");
            } else {
                cprintf("sensor cal: clear EEPROM failed\n");
            }
            return;
        }
        cprintf("usage: sensor cal [show | save | restore | clear [sensor] | reset [sensor] | eeprom...]\n");
        return;
    }
    if (*arg) { cprintf("usage: sensor [selftest | init | cal [show|save|restore|clear|eeprom...]]\n"); return; }
    sensor_hub_print_status();
}

/* `mqttd ...` -- Q5, the appliance loop.
 *
 *   mqttd                          what it is doing
 *   mqttd start <ip>[:port] [sample_s] [user [pass]]
 *   mqttd stop
 *   mqttd fake                     register a synthetic source (see below)
 *   mqttd rule <name> <min_s> <max_s> <delta> [alpha_shift]
 *   mqttd file <name> <path> <field> [decimals] [max_age_s]
 *                                  a source read from a file, e.g. a mounted
 *                                  node's /proc/sensors 
 *
 * `sample_s` is how often a source is *read*; how often it is published is
 * the source's own rule, which is the point of having one.
 *
 * `mqttd fake` exists so the publish, reconnect and will machinery can be
 * tested where there is no sensor -- which is every QEMU target, and is also
 * where a broker can be killed mid-run on purpose. It counts up from zero so
 * a test can tell one publish from the next. */
/* Prints an inbound PUBLISH. Deliberately does nothing else: the client is
 * inside its own lock when this runs, and the send buffer a reply would need
 * is the one being drained. */
static void shell_mqtt_message(const char *topic, const uint8_t *payload,
                               uint32_t len, bool retained, void *ctx) {
    (void)ctx;
    cprintf("mqtt: %s%s -> ", topic, retained ? " (retained)" : "");
    for (uint32_t i = 0; i < len && i < 200u; i++) {
        char c = (char)payload[i];
        /* A payload is arbitrary bytes from a stranger; printing a control
         * character straight to a terminal is how a subscriber ends up
         * repainting someone else's screen. */
        cprintf("%c", (c >= 0x20 && c < 0x7f) ? c : '.');
    }
    if (len > 200u) cprintf("... (%lu bytes)", (unsigned long)len);
    cprintf("\n");
}

static bool shell_fake_source(int32_t *out, void *ctx) {
    /* accepted: a command's or selftest's own state; one run at a time. */
    static int32_t n;
    (void)ctx;
    *out = n++;
    return true;
}

static void cmd_mqttd(const char *arg) {
    while (*arg == ' ') arg++;

    if (!*arg) { mqttd_print_status(); return; }

    if (strncmp(arg, "stop", 4) == 0) {
        if (!mqttd_running()) { cprintf("mqttd: not running\n"); return; }
        mqttd_stop();
        cprintf("mqttd: stopped\n");
        return;
    }

    if (strncmp(arg, "fake", 4) == 0) {
        /* No filtering and no delta: a test wants to see exactly what the
         * rule does, not what the rule does to a filtered signal. The rule
         * itself is then set with `mqttd rule`. */
        mqttd_rule_t r = { .min_interval_s = 1, .max_interval_s = 10,
                           .delta = 0, .alpha_shift = 0 };
        if (mqttd_add_source("fake", shell_fake_source, NULL, 0, &r) != 0) {
            cprintf("mqttd: no room for another source\n");
            return;
        }
        cprintf("mqttd: registered a synthetic source \"fake\"\n");
        return;
    }

    if (strncmp(arg, "file ", 5) == 0) {
        /* mqttd file <name> <path> <field> [decimals] [max_age_s] */
        const char *a = arg + 5;
        char name[MQTTD_NAME_MAX], path[MQTTD_FILE_PATH_MAX], field[MQTTD_FILE_FIELD_MAX];
        char *words[3] = { name, path, field };
        const uint32_t caps[3] = { sizeof(name), sizeof(path), sizeof(field) };
        for (uint32_t w = 0; w < 3u; w++) {
            while (*a == ' ') a++;
            uint32_t n = 0;
            while (*a && *a != ' ') {
                if (n + 1u >= caps[w]) { cprintf("mqttd: argument %lu is too long\n", (unsigned long)w + 1u); return; }
                words[w][n++] = *a++;
            }
            words[w][n] = '\0';
        }
        if (!field[0]) {
            cprintf("usage: mqttd file <name> <path> <field> [decimals] [max_age_s]\n");
            return;
        }
        while (*a == ' ') a++;
        unsigned decimals = 0, max_age = 0;
        while (*a >= '0' && *a <= '9') decimals = decimals * 10u + (unsigned)(*a++ - '0');
        while (*a == ' ') a++;
        while (*a >= '0' && *a <= '9' && max_age < 100000u) max_age = max_age * 10u + (unsigned)(*a++ - '0');
        if (decimals > 9u || max_age > 65535u) {
            cprintf("mqttd: decimals at most 9, max_age_s at most 65535\n");
            return;
        }
        if (mqttd_add_file_source(name, path, field, (uint8_t)decimals, (uint16_t)max_age, NULL) != 0) {
            cprintf("mqttd: could not add \"%s\" (table full, or the name is taken)\n", name);
            return;
        }
        cprintf("mqttd: \"%s\" reads %s from %s\n", name, field, path);
        return;
    }

    if (strncmp(arg, "start", 5) == 0) {
        const char *a = arg + 5;
        while (*a == ' ') a++;

        char host[24];
        uint32_t n = 0;
        while (*a && *a != ' ' && *a != ':' && n < sizeof(host) - 1u) host[n++] = *a++;
        host[n] = '\0';

        mqttd_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        if (!ipv4_parse(host, cfg.broker)) {
            cprintf("usage: mqttd start <ip>[:port] [period_s] [user [pass]]\n");
            return;
        }
        if (*a == ':') {
            a++;
            unsigned port = 0;
            while (*a >= '0' && *a <= '9') port = port * 10u + (unsigned)(*a++ - '0');
            cfg.port = (uint16_t)port;
        }
        while (*a == ' ') a++;
        unsigned period = 0;
        while (*a >= '0' && *a <= '9') period = period * 10u + (unsigned)(*a++ - '0');
        cfg.sample_s = (uint16_t)period;

        /* accepted: `mqtt`/`mqttd` parse their credentials here; two terminals at once
         * mix them. */
        static char user[64], pass[64];
        user[0] = pass[0] = '\0';
        while (*a == ' ') a++;
        n = 0;
        while (*a && *a != ' ' && n < sizeof(user) - 1u) user[n++] = *a++;
        user[n] = '\0';
        while (*a == ' ') a++;
        n = 0;
        while (*a && *a != ' ' && n < sizeof(pass) - 1u) pass[n++] = *a++;
        pass[n] = '\0';
        if (user[0]) cfg.username = user;
        if (pass[0]) cfg.password = pass;

        if (mqttd_source_count() == 0)
            cprintf("mqttd: no sources registered -- it will publish status "
                    "and nothing else (`mqttd fake` adds one)\n");

        int pid = mqttd_start(&cfg);
        if (pid < 0) { cprintf("mqttd: could not start\n"); return; }
        cprintf("mqttd: started as pid %d\n", pid);
        return;
    }

    if (strncmp(arg, "rule ", 5) == 0) {
        /* mqttd rule <name> <min_s> <max_s> <delta> [alpha_shift] */
        const char *a = arg + 5;
        while (*a == ' ') a++;
        char name[24];
        uint32_t n = 0;
        while (*a && *a != ' ' && n < sizeof(name) - 1u) name[n++] = *a++;
        name[n] = '\0';

        const mqttd_rule_t *cur = mqttd_get_rule(name);
        if (!cur) {
            cprintf("mqttd: no source called \"%s\"\n", name);
            return;
        }
        mqttd_rule_t r = *cur;
        unsigned v[4];
        uint32_t got = 0;
        while (got < 4u) {
            while (*a == ' ') a++;
            if (*a < '0' || *a > '9') break;
            unsigned x = 0;
            while (*a >= '0' && *a <= '9') x = x * 10u + (unsigned)(*a++ - '0');
            v[got++] = x;
        }
        if (got < 3u) {
            cprintf("usage: mqttd rule <name> <min_s> <max_s> <delta> [alpha_shift]\n");
            cprintf("       delta is in the source's own units (0.01 for the sensor)\n");
            return;
        }
        r.min_interval_s = (uint16_t)v[0];
        r.max_interval_s = (uint16_t)v[1];
        r.delta = (int32_t)v[2];
        if (got >= 4u) r.alpha_shift = (uint8_t)v[3];
        if (mqttd_set_rule(name, &r) != 0) { cprintf("mqttd: could not set it\n"); return; }
        r = *mqttd_get_rule(name);   /* as clamped: 1u << an unclamped shift is undefined */
        cprintf("mqttd: %s publishes on a move of %ld, at most every %us, "
                "at least every %us, ema 1/%u\n",
                name, (long)r.delta, r.min_interval_s, r.max_interval_s,
                1u << r.alpha_shift);
        return;
    }

    cprintf("usage: mqttd [start <ip>[:port] [sample_s] [user [pass]] | stop | fake\n");
    cprintf("             | rule <name> <min_s> <max_s> <delta> [alpha_shift]\n");
    cprintf("             | file <name> <path> <field> [decimals] [max_age_s]]\n");
}

/* Parses a trailing unsigned decimal argument, or 0 if there is none. */
static unsigned shell_trailing_uint(const char *s) {
    while (*s == ' ') s++;
    unsigned v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10u + (unsigned)(*s++ - '0');
    return v;
}

/* N2: install a key for this boot, from the console.
 *
 * Deliberately not persistent and deliberately console-only -- see
 * p9_auth_set_console_key() in fs/9p.c for why a key that lives in RAM and
 * dies at reboot is the right shape for both bootstrapping a gateway and
 * testing the gate, and why the alternative (a test key in the flash image)
 * would have been a key on every board that image ever reaches. */
static void cmd_p9key(const char *arg) {
    if (!arg || !*arg) {
        cprintf("9P auth key: %s\n", p9_auth_have_keys() ? "configured" : "none");
        cprintf("  console key : set with `p9key <hex>`; this boot only, overrides the files\n");
        cprintf("  key list    : %s   (one \"uname hexkey\" line per identity)\n", P9_AUTH_KEYS_FILE);
        cprintf("  single key  : %s\n", P9_AUTH_FALLBACK_KEY_FILE);
        cprintf("Neither file is servable over 9P, on any transport.\n");
        return;
    }
    if (strcmp(arg, "clear") == 0) {
        p9_auth_set_console_key(NULL, 0);
        cprintf("p9key: console key cleared\n");
        return;
    }

    uint8_t key[64];
    uint32_t len = 0;
    for (const char *h = arg; h[0] && h[1] && len < sizeof(key); h += 2) {
        int hi = -1, lo = -1;
        for (int p = 0; p < 2; p++) {
            char c = h[p];
            int v = (c >= '0' && c <= '9') ? c - '0'
                  : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                  : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (p == 0) hi = v; else lo = v;
        }
        if (hi < 0 || lo < 0) break;
        key[len++] = (uint8_t)((hi << 4) | lo);
    }
    if (len == 0) { cprintf("p9key: expected an even-length hex string, or `clear`\n"); return; }
    p9_auth_set_console_key(key, len);
    cprintf("p9key: console key set (%u bytes), this boot only\n", (unsigned)len);
}

/* --- `identity` -----------------------------------------------------------
 *
 * uid, name, both their sources, MAC, and a key fingerprint -- never the key
 * itself. `identity name`/`provision`/`key` are the only things in this
 * shell that write to the identity store; everything else here only reads
 * it. user/lisp/lisp.c's identity/identity-name/identity-provision/
 * identity-key mirror these four exactly, for /sd0/system/etc/usr_init.lisp. */

static void identity_print_report(void) {
    cprintf("name: %s (%s)\n", node_name(), node_name_source());
    char mac[18];
    netif_mac_str(node_mac(), mac);
    cprintf("mac: %s (%s)\n", mac, node_mac_source());

    static const char hex[] = "0123456789abcdef";
    uint8_t uid[NODE_UID_LEN];
    if (node_uid(uid)) {
        char uidhex[NODE_UID_LEN * 2 + 1];
        for (unsigned i = 0; i < NODE_UID_LEN; i++) {
            uidhex[i * 2]     = hex[uid[i] >> 4];
            uidhex[i * 2 + 1] = hex[uid[i] & 0x0f];
        }
        uidhex[NODE_UID_LEN * 2] = '\0';
        cprintf("uid: %s (%s)\n", uidhex, node_uid_source());
    } else {
        cprintf("uid: none (%s)\n", node_uid_source());
    }

    uint8_t key[NODE_DEVKEY_MAX];
    uint32_t key_len = 0;
    if (node_devkey(key, sizeof(key), &key_len)) {
        char fp[KEY_FINGERPRINT_HEX_LEN + 1];
        key_fingerprint_hex(key, key_len, fp);
        cprintf("key fingerprint: %s\n", fp);
    } else {
        cprintf("key fingerprint: none\n");
    }
    memset(key, 0, sizeof(key));

    int32_t alt;
    if (node_altitude(&alt)) cprintf("altitude: %ld m\n", (long)alt);
    else                     cprintf("altitude: none\n");
}

#if defined(CONFIG_BOARD_ESP32P4)
/* `sdio ...`: the SD/MMC host's slot 1
 * toward the board's ESP32-C6. Numbers are hex, with or without 0x. */
static const char *sdio_word(const char *p, uint32_t *v) {
    while (*p == ' ') p++;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    uint32_t n = 0;
    bool any = false;
    for (;; p++) {
        char c = *p;
        uint32_t d = (c >= '0' && c <= '9') ? (uint32_t)(c - '0') :
                     (c >= 'a' && c <= 'f') ? (uint32_t)(c - 'a' + 10) :
                     (c >= 'A' && c <= 'F') ? (uint32_t)(c - 'A' + 10) : 16u;
        if (d > 15u) break;
        n = n * 16u + d;
        any = true;
    }
    *v = n;
    return any ? p : NULL;
}

static void cmd_sdio(const char *arg) {
    while (*arg == ' ') arg++;
    uint32_t a = 0, b = 0, c = 0;
    if (!*arg) {
        sdio_report();
    } else if (strncmp(arg, "probe", 5) == 0) {
        const char *p = sdio_word(arg + 5, &a);
        uint32_t khz = p ? a : 0u;      /* hex, like every number here: 190 = 400 kHz */
        sdio_probe(khz);
        sdio_report();
    } else if (strcmp(arg, "reset") == 0) {
        sdio_c6_reset(20);
        cprintf("sdio: the C6 was held in reset 20 ms and released\n");
    } else if (strcmp(arg, "resync") == 0) {
        sdio_llp_resync();
        cprintf("sdio: LLP's channel starts over at the next poll\n");
    } else if (strncmp(arg, "rd52 ", 5) == 0) {
        const char *p = sdio_word(arg + 5, &a);
        if (!p || !sdio_word(p, &b)) { cprintf("usage: sdio rd52 <fn> <addr>\n"); return; }
        uint8_t v = 0;
        if (sdio_cmd52(false, a, b, 0, &v) == 0) cprintf("fn%u 0x%05x: 0x%02x\n", (unsigned)a, (unsigned)b, v);
        else cprintf("sdio rd52: failed\n");
    } else if (strncmp(arg, "wr52 ", 5) == 0) {
        const char *p = sdio_word(arg + 5, &a);
        const char *q = p ? sdio_word(p, &b) : NULL;
        if (!q || !sdio_word(q, &c)) { cprintf("usage: sdio wr52 <fn> <addr> <byte>\n"); return; }
        cprintf(sdio_cmd52(true, a, b, (uint8_t)c, NULL) == 0 ? "ok\n" : "sdio wr52: failed\n");
    } else if (strncmp(arg, "rd53 ", 5) == 0) {
        const char *p = sdio_word(arg + 5, &a);
        const char *q = p ? sdio_word(p, &b) : NULL;
        if (!q || !sdio_word(q, &c) || c == 0 || c > 512u) {
            cprintf("usage: sdio rd53 <fn> <addr> <len, hex, at most 200>\n");
            return;
        }
        /* accepted: a command's or selftest's own state; one run at a time. */
        static uint8_t buf[512];
        if (sdio_cmd53(false, a, b, buf, c) != 0) { cprintf("sdio rd53: failed\n"); return; }
        for (uint32_t i = 0; i < c; i++) {
            if (i % 16u == 0) cprintf("%s%05x:", i ? "\n" : "", (unsigned)(b + i));
            cprintf(" %02x", buf[i]);
        }
        cprintf("\n");
    } else if (strncmp(arg, "bench", 5) == 0) {
        /* sdio bench [kb [fn [addr [len]]]], hex; the ROM's slave (49.4) only
         * serves its register windows, e.g. `sdio bench 100 0 0 100`. */
        uint32_t kb = 0x100u, fn = 1, addr = 0, len = 0;
        const char *p = sdio_word(arg + 5, &kb);
        if (!p) kb = 0x100u;
        if (p && (p = sdio_word(p, &fn)) != NULL && (p = sdio_word(p, &addr)) != NULL) (void)sdio_word(p, &len);
        sdio_bench(kb, fn, addr, len);
    } else if (strcmp(arg, "ota") == 0 || strncmp(arg, "ota ", 4) == 0) {
        const char *p = arg + 3;
        while (*p == ' ') p++;
        (void)sdio_hosted_ota(p);
    } else {
        cprintf("usage: sdio [probe [khz-hex] | reset | resync | ota <path> | rd52 fn addr |\n"
                "             wr52 fn addr byte | rd53 fn addr len | bench [kb [fn [addr [len]]]]] (hex)\n");
    }
}
#endif

/* The next decimal word at *p (0 when there is none); *p moves past it. */
static __attribute__((unused)) uint32_t dec_word(const char **p) {
    const char *s = *p;
    while (*s == ' ') s++;
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10u + (uint32_t)(*s++ - '0');
    *p = s;
    return v;
}

static uint32_t parse_hex_bytes(const char *s, uint8_t *out, uint32_t cap) {
    uint32_t len = 0;
    for (const char *h = s; h[0] && h[1] && len < cap; h += 2) {
        int hi = -1, lo = -1;
        for (int p = 0; p < 2; p++) {
            char c = h[p];
            int v = (c >= '0' && c <= '9') ? c - '0'
                  : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                  : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (p == 0) hi = v; else lo = v;
        }
        if (hi < 0 || lo < 0) break;
        out[len++] = (uint8_t)((hi << 4) | lo);
    }
    return len;
}

static void cmd_identity(const char *arg) {
    if (!arg || !*arg) { identity_print_report(); return; }

    char sub[16];
    unsigned i = 0;
    while (arg[i] && arg[i] != ' ' && i < sizeof(sub) - 1) { sub[i] = arg[i]; i++; }
    sub[i] = '\0';
    while (arg[i] == ' ') i++;
    const char *rest = &arg[i];

    if (strcmp(sub, "name") == 0) {
        if (!*rest) { cprintf("usage: identity name <name>\n"); return; }
        node_id_result_t rc = node_identity_rename_persistent(rest);
        if (rc == NODE_ID_OK) cprintf("identity: renamed to '%s' (persisted)\n", node_name());
        else                  cprintf("identity name: %s\n", node_id_result_str(rc));
        return;
    }

    if (strcmp(sub, "provision") == 0) {
        bool force = strcmp(rest, "--force") == 0;
        node_id_result_t rc = node_identity_provision(force);
        if (rc == NODE_ID_OK) { cprintf("identity: provisioned\n"); identity_print_report(); }
        else                  cprintf("identity provision: %s\n", node_id_result_str(rc));
        return;
    }

    if (strcmp(sub, "key") == 0) {
        node_id_result_t rc;
        if (strcmp(rest, "--generate") == 0) {
            rc = node_identity_generate_key();
        } else if (*rest) {
            uint8_t key[NODE_DEVKEY_MAX];
            uint32_t len = parse_hex_bytes(rest, key, sizeof(key));
            if (len == 0) { cprintf("identity key: expected an even-length hex string, or --generate\n"); return; }
            rc = node_identity_set_key(key, len);
            memset(key, 0, sizeof(key));
        } else {
            cprintf("usage: identity key <hex>|--generate\n");
            return;
        }

        if (rc != NODE_ID_OK) { cprintf("identity key: %s\n", node_id_result_str(rc)); return; }
        cprintf("identity: key installed\n");
        uint8_t k[NODE_DEVKEY_MAX];
        uint32_t klen = 0;
        if (node_devkey(k, sizeof(k), &klen)) {
            char fp[KEY_FINGERPRINT_HEX_LEN + 1];
            key_fingerprint_hex(k, klen, fp);
            cprintf("key fingerprint: %s\n", fp);
        }
        memset(k, 0, sizeof(k));
        return;
    }

    if (strcmp(sub, "altitude") == 0) {
        /* Metres above sea level, for the BME280's
         * sea-level pressure. Read when the sensor's sources are registered,
         * at boot. */
        node_id_result_t rc;
        if (strcmp(rest, "clear") == 0) {
            rc = node_identity_clear_altitude();
        } else {
            const char *p = rest;
            bool neg = (*p == '-');
            if (neg) p++;
            long m = 0;
            while (*p >= '0' && *p <= '9' && m < 100000) m = m * 10 + (*p++ - '0');
            if (p == rest + (neg ? 1 : 0) || *p) {
                cprintf("usage: identity altitude <metres>|clear  (%d..%d)\n",
                        NODE_ALTITUDE_MIN, NODE_ALTITUDE_MAX);
                return;
            }
            rc = node_identity_set_altitude((int32_t)(neg ? -m : m));
        }
        if (rc != NODE_ID_OK) { cprintf("identity altitude: %s\n", node_id_result_str(rc)); return; }
        bme280_altitude_reload();
        int32_t alt;
        if (node_altitude(&alt)) cprintf("identity: altitude %ld m (persisted)\n", (long)alt);
        else                     cprintf("identity: no altitude stored\n");
        return;
    }

    cprintf("usage: identity [name <name> | provision [--force] | key <hex>|--generate\n"
            "                | altitude <metres>|clear]\n");
}

/* --- `peers` --------------------------------------------------------------
 *
 * The grants list -- deliberately not built in I3 alongside `identity`,
 * since before I5 there was nothing here for it to enforce (see that
 * milestone's own "scope cut" note). Same fingerprint-only discipline as
 * `identity`: the key never prints, only its fingerprint. Lisp equivalents
 * (peers, peers-add, peers-remove) mirror these three exactly. */

static void peers_print_report(void) {
    p9_grant_t entries[P9_GRANTS_MAX];
    uint32_t count = p9_grants_list(entries, P9_GRANTS_MAX);
    if (count == 0) { cprintf("peers: no grants configured\n"); return; }
    cprintf("%-16s %-16s %-20s mode\n", "name", "fingerprint", "aname");
    for (uint32_t i = 0; i < count; i++) {
        char fp[KEY_FINGERPRINT_HEX_LEN + 1];
        key_fingerprint_hex(entries[i].key, entries[i].key_len, fp);
        cprintf("%-16s %-16s %-20s %s\n", entries[i].name, fp, entries[i].aname,
                entries[i].admin ? "admin" : entries[i].read_only ? "ro" : "rw");
    }
}

/* Consumes one whitespace-delimited token from `s`, returning the cursor
 * past it (and past any trailing whitespace) so callers can chain calls
 * for a fixed-shape command line -- `peers add`'s four positional
 * pieces -- without hand-tracking an index through each one. */
static const char *next_token(const char *s, char *out, uint32_t cap) {
    uint32_t i = 0;
    while (*s == ' ') s++;
    while (*s && *s != ' ' && i < cap - 1) { out[i++] = *s; s++; }
    out[i] = '\0';
    while (*s == ' ') s++;
    return s;
}

static void cmd_peers(const char *arg) {
    if (!arg || !*arg) { peers_print_report(); return; }

    char sub[16];
    unsigned i = 0;
    while (arg[i] && arg[i] != ' ' && i < sizeof(sub) - 1) { sub[i] = arg[i]; i++; }
    sub[i] = '\0';
    while (arg[i] == ' ') i++;
    const char *rest = &arg[i];

    if (strcmp(sub, "add") == 0) {
        char name[P9_MAX_NAME_LEN], hexstr[160], tok3[P9_MAX_NAME_LEN], tok4[8];
        const char *p = rest;
        p = next_token(p, name, sizeof(name));
        p = next_token(p, hexstr, sizeof(hexstr));
        p = next_token(p, tok3, sizeof(tok3));
        next_token(p, tok4, sizeof(tok4));

        if (name[0] == '\0' || hexstr[0] == '\0') {
            cprintf("usage: peers add <name> <hex> [<aname>] [ro|rw|admin]\n");
            return;
        }

        char aname[P9_MAX_NAME_LEN];
        strncpy(aname, "/", sizeof(aname) - 1);
        aname[sizeof(aname) - 1] = '\0';
        bool read_only = false;
        bool admin = false;
        if (strcmp(tok3, "ro") == 0)      read_only = true;
        else if (strcmp(tok3, "rw") == 0) read_only = false;
        else if (strcmp(tok3, "admin") == 0) admin = true;
        else if (tok3[0])                 strncpy(aname, tok3, sizeof(aname) - 1);
        if (strcmp(tok4, "ro") == 0)      read_only = true;
        else if (strcmp(tok4, "rw") == 0) read_only = false;
        else if (strcmp(tok4, "admin") == 0) admin = true;

        uint8_t key[P9_AUTH_KEY_MAX];
        uint32_t klen = parse_hex_bytes(hexstr, key, sizeof(key));
        if (klen == 0) { cprintf("peers add: expected an even-length hex string for the key\n"); return; }

        /* Said before, because on a board whose identity store is flash the
         * write reboots (drivers/idstore_rp2350.c explains why the USB
         * console cannot survive it). Grants used to be a file, so this
         * command used to be free; it is not any more, and a person typing it
         * deserves to know that before the board disappears rather than
         * afterwards. */
        if (identity_store_device()) {
            cprintf("peers add: this rewrites the identity record; on flash-backed\n"
                    "           boards the write reboots the board when it completes.\n");
        }
        p9_grant_result_t rc = admin ? p9_grants_add_admin(name, key, klen, aname)
                                     : p9_grants_add(name, key, klen, aname, read_only);
        memset(key, 0, sizeof(key));
        if (rc != P9_GRANT_OK) { cprintf("peers add: %s\n", p9_grant_result_str(rc)); return; }
        cprintf("peers: granted '%s' at %s (%s)\n", name, aname, admin ? "admin" : read_only ? "ro" : "rw");
        return;
    }

    if (strcmp(sub, "remove") == 0) {
        if (!*rest) { cprintf("usage: peers remove <name>\n"); return; }
        if (identity_store_device()) {
            cprintf("peers remove: this rewrites the identity record; on flash-backed\n"
                    "              boards the write reboots the board when it completes.\n");
        }
        p9_grant_result_t rc = p9_grants_remove(rest);
        if (rc == P9_GRANT_OK) cprintf("peers: removed '%s'\n", rest);
        else                   cprintf("peers remove: %s\n", p9_grant_result_str(rc));
        return;
    }

    cprintf("usage: peers [add <name> <hex> [<aname>] [ro|rw] | remove <name>]\n");
}

/* --- `wlan` ---------------------------------------------------------------
 *
 * Installs a network credential -- the *derived* PSK
 * (tools/provision.py's derive_wpa2_psk() on the host), never a
 * passphrase; this command has no way to accept one, on purpose. Lands
 * for CYW43, same
 * shape as `identity key` was between I3 and I4. Fingerprint-only, same
 * discipline as `identity`/`peers`: the SSID prints in full (it is not a
 * secret -- every AP broadcasts it in its own beacon frames), the PSK
 * never does. */
static void wlan_print_report(void) {
    char ssid[NODE_WLAN_SSID_MAX + 1];
    uint8_t psk[NODE_WLAN_PSK_LEN];
    bool have_ssid = node_wlan_ssid(ssid, sizeof(ssid));
    bool have_psk = node_wlan_psk(psk);
    cprintf("ssid: %s\n", have_ssid ? ssid : "none");
    if (have_psk) {
        char fp[KEY_FINGERPRINT_HEX_LEN + 1];
        key_fingerprint_hex(psk, sizeof(psk), fp);
        cprintf("psk fingerprint: %s\n", fp);
    } else {
        cprintf("psk fingerprint: none\n");
    }
    memset(psk, 0, sizeof(psk));
}

static void netcfg_print_report(void) {
    uint8_t ip[NODE_IPV4_LEN], mask[NODE_IPV4_LEN], gw[NODE_IPV4_LEN];
    if (!node_ipv4(ip, mask, gw)) {
        cprintf("address: none stored -- this board comes up unconfigured\n");
        cprintf("  netcfg <ip> <mask> [gw]  stores one; it is applied at every boot\n");
        return;
    }
    cprintf("address: %u.%u.%u.%u\n", ip[0], ip[1], ip[2], ip[3]);
    cprintf("netmask: %u.%u.%u.%u\n", mask[0], mask[1], mask[2], mask[3]);
    if ((gw[0] | gw[1] | gw[2] | gw[3]) == 0) {
        cprintf("gateway: none (no route off this segment)\n");
    } else {
        cprintf("gateway: %u.%u.%u.%u\n", gw[0], gw[1], gw[2], gw[3]);
    }
}

/* `netcfg` -- the address this board comes up on, stored in the identity
 * record rather than in a boot script. See kernel/include/kernel/idstore.h's
 * IDSTORE_FIELD_IPV4 for why that distinction matters: the filesystem image
 * is identical on every board, and it should stay that way. */
static void cmd_netcfg(const char *arg) {
    if (!arg || !*arg) { netcfg_print_report(); return; }

    if (strcmp(arg, "clear") == 0) {
        node_id_result_t rc = node_identity_clear_ipv4();
        if (rc == NODE_ID_OK) cprintf("netcfg: cleared -- this board will come up unconfigured\n");
        else                  cprintf("netcfg: %s\n", node_id_result_str(rc));
        return;
    }

    char ipstr[24], maskstr[24], gwstr[24];
    const char *p = arg;
    p = next_token(p, ipstr, sizeof(ipstr));
    p = next_token(p, maskstr, sizeof(maskstr));
    next_token(p, gwstr, sizeof(gwstr));

    if (ipstr[0] == '\0' || maskstr[0] == '\0') {
        cprintf("usage: netcfg <ip> <mask> [gw] | netcfg clear | netcfg\n");
        return;
    }

    uint8_t ip[NODE_IPV4_LEN], mask[NODE_IPV4_LEN], gw[NODE_IPV4_LEN] = { 0, 0, 0, 0 };
    if (!ipv4_parse(ipstr, ip))     { cprintf("netcfg: '%s' is not a dotted quad\n", ipstr); return; }
    if (!ipv4_parse(maskstr, mask)) { cprintf("netcfg: '%s' is not a dotted quad\n", maskstr); return; }
    if (gwstr[0] != '\0' && !ipv4_parse(gwstr, gw)) {
        cprintf("netcfg: '%s' is not a dotted quad\n", gwstr);
        return;
    }

    node_id_result_t rc = node_identity_set_ipv4(ip, mask, gw);
    if (rc != NODE_ID_OK) { cprintf("netcfg: %s\n", node_id_result_str(rc)); return; }
    cprintf("netcfg: stored -- applied at every boot, before the stack task starts\n");
    netcfg_print_report();
}

/* `mqttcfg` -- Q6: the broker this board publishes to, kept in the identity
 * record, so a sensor node needs nothing typed after the first time.
 *
 *   mqttcfg                                  what is stored
 *   mqttcfg <ip>[:port] [sample_s] [user [pass]]
 *   mqttcfg clear
 *
 * Mirrors `netcfg` down to the shape of its report, because they answer the
 * same kind of question about the same record. The password is printed as
 * `set`, never as its value -- the same rule applies to the
 * device key. */
static void mqttcfg_print_report(void) {
    node_mqtt_t m;
    if (!node_mqtt(&m)) {
        cprintf("broker : none stored -- this board publishes nothing by itself\n");
        cprintf("         set one with `mqttcfg [tls://]<ip>[:port] [sample_s] [user [pass]]`\n");
        return;
    }
    cprintf("broker : %s%u.%u.%u.%u:%u\n", m.tls ? "tls://" : "", m.broker[0], m.broker[1], m.broker[2],
            m.broker[3], m.port ? m.port : (unsigned)(m.tls ? MQTT_DEFAULT_TLS_PORT : MQTT_DEFAULT_PORT));
    if (m.tls) cprintf("tls    : the broker's certificate from the CA in /dev/tlsca, naming its address\n");
    cprintf("sample : %us\n", m.sample_s ? m.sample_s : (unsigned)MQTTD_DEFAULT_SAMPLE_S);
    cprintf("user   : %s\n", m.username[0] ? m.username : "(none)");
    cprintf("pass   : %s\n", m.password[0] ? "set" : "(none)");
    cprintf("prefix : %s\n", m.prefix[0] ? m.prefix : "lugalos");
    cprintf("A stored broker is the intent to publish: mqttd starts at boot.\n");
}

static void cmd_mqttcfg(const char *arg) {
    if (!arg || !*arg) { mqttcfg_print_report(); return; }

    if (strcmp(arg, "clear") == 0) {
        node_id_result_t rc = node_identity_clear_mqtt();
        if (rc == NODE_ID_OK) cprintf("mqttcfg: cleared -- this board will publish nothing\n");
        else                  cprintf("mqttcfg: %s\n", node_id_result_str(rc));
        return;
    }

    char hostpart[32], sample[16], user[NODE_MQTT_USER_MAX + 1], pass[NODE_MQTT_PASS_MAX + 1];
    const char *p = arg;
    p = next_token(p, hostpart, sizeof(hostpart));
    p = next_token(p, sample, sizeof(sample));
    p = next_token(p, user, sizeof(user));
    next_token(p, pass, sizeof(pass));

    node_mqtt_t m;
    memset(&m, 0, sizeof(m));

    char *hp = hostpart;
    if (strncmp(hp, "tls://", 6) == 0) { m.tls = true; hp += 6; }
    char *colon = NULL;
    for (char *c = hp; *c; c++) if (*c == ':') { colon = c; break; }
    if (colon) {
        *colon = '\0';
        unsigned port = 0;
        for (const char *d = colon + 1; *d >= '0' && *d <= '9'; d++)
            port = port * 10u + (unsigned)(*d - '0');
        m.port = (uint16_t)port;
    }
    if (!ipv4_parse(hp, m.broker)) {
        cprintf("usage: mqttcfg [tls://]<ip>[:port] [sample_s] [user [pass]] | mqttcfg clear\n");
        return;
    }
    for (const char *d = sample; *d >= '0' && *d <= '9'; d++)
        m.sample_s = (uint16_t)(m.sample_s * 10u + (unsigned)(*d - '0'));
    strncpy(m.username, user, sizeof(m.username) - 1);
    strncpy(m.password, pass, sizeof(m.password) - 1);

    if (m.password[0] && !m.username[0]) {
        cprintf("mqttcfg: MQTT 3.1.1 has no password without a username\n");
        return;
    }

    node_id_result_t rc = node_identity_set_mqtt(&m);
    if (rc != NODE_ID_OK) { cprintf("mqttcfg: %s\n", node_id_result_str(rc)); return; }
    cprintf("mqttcfg: stored -- mqttd starts at every boot from here on\n");
    mqttcfg_print_report();
}

/* --- `otakey`: the release key update images are signed with ---------------
 * A factory setting: a privileged command,
 * so it runs for a person at the console and never for an agent's tool call. */
static bool otakey_hex(const char *s, uint8_t *out, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        int v = 0;
        for (int k = 0; k < 2; k++) {
            char c = s[2 * i + (uint32_t)k];
            int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                    (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (d < 0) return false;
            v = v * 16 + d;
        }
        out[i] = (uint8_t)v;
    }
    return s[2 * len] == '\0';
}

static void cmd_otakey(const char *arg) {
    while (arg && *arg == ' ') arg++;
    if (!arg || !*arg) {
        uint8_t key[NODE_OTA_PUBKEY_LEN];
        if (node_ota_pubkey(key)) {
            uint8_t d[SHA256_DIGEST_LEN];
            sha256(key, sizeof key, d);
            cprintf("release key id ");
            for (unsigned i = 0; i < 8; i++) cprintf("%02x", d[i]);
            cprintf(": update images must be signed with it\n");
        } else {
            cprintf("no release key%s\n",
#if defined(CONFIG_OTA_REQUIRE_SIGNED) && CONFIG_OTA_REQUIRE_SIGNED
                    ": this build takes signed images only, so it takes none over the network"
#else
                    ": unsigned update images are taken"
#endif
                    );
        }
        return;
    }
    if (strncmp(arg, "set ", 4) == 0) {
        const char *h = arg + 4;
        while (*h == ' ') h++;
        uint8_t key[NODE_OTA_PUBKEY_LEN];
        if (!otakey_hex(h, key, sizeof key)) {
            cprintf("otakey set: expected the public key as %u hex characters (X then Y)\n",
                    (unsigned)(2 * sizeof key));
            return;
        }
        if (!p256_pubkey_valid(key)) {
            cprintf("otakey set: not a point on P-256 -- refused\n");
            return;
        }
        node_id_result_t rc = node_identity_set_ota_pubkey(key);
        cprintf("otakey: %s\n", rc == NODE_ID_OK ? "stored; update images must now be signed with it"
                                                 : node_id_result_str(rc));
    } else if (strcmp(arg, "clear") == 0) {
        node_id_result_t rc = node_identity_set_ota_pubkey(NULL);
        cprintf("otakey: %s\n", rc == NODE_ID_OK ? "cleared" : node_id_result_str(rc));
    } else if (strcmp(arg, "allow-unsigned") == 0) {
#if defined(CONFIG_OTA)
        ota_allow_unsigned_once(600);
        cprintf("otakey: the next update image begun within 10 minutes may be unsigned (once)\n");
#else
        cprintf("otakey: this board has no update path\n");
#endif
        return;
    } else {
        cprintf("usage: otakey [set <128 hex> | clear | allow-unsigned]\n");
        return;
    }
#if defined(CONFIG_OTA)
    ota_release_key_changed();
#endif
}

/* --- `ota`: the update state, as a table ---------------------------------------
 * /dev/ota's lines (kernel/ota.c), laid out for reading. */
#if defined(CONFIG_OTA)
static bool ota_kv(const char *text, const char *key, char *out, uint32_t cap) {
    uint32_t klen = (uint32_t)strlen(key);
    for (const char *p = text; *p; ) {
        const char *eol = strchr(p, '\n');
        uint32_t len = eol ? (uint32_t)(eol - p) : (uint32_t)strlen(p);
        if (len > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            uint32_t vlen = len - klen - 1;
            if (vlen >= cap) vlen = cap - 1;
            memcpy(out, p + klen + 1, vlen);
            out[vlen] = 0;
            return true;
        }
        if (!eol) break;
        p = eol + 1;
    }
    out[0] = 0;
    return false;
}
#endif

#if defined(CONFIG_OTA)
/* One node's /dev/ota text (kernel/ota.c), laid out; false if the node has no update path.
 * `run_build` gets the build id of the slot it runs from. */
static bool ota_print_table(const char *text, char *run_build, uint32_t run_build_cap) {
    char v[64], at[64], build[48];
    if (ota_kv(text, "supported", v, sizeof v)) return false;
    char board[32], chip[16], layout[16], running[4];
    ota_kv(text, "board", board, sizeof board);
    ota_kv(text, "chip", chip, sizeof chip);
    ota_kv(text, "layout", layout, sizeof layout);
    ota_kv(text, "running", running, sizeof running);
    cprintf("%s (%s), flash layout: %s\n", board, chip, layout);
    if (ota_kv(text, "version", v, sizeof v)) cprintf("running image version %s\n", v);
    char active[4], pending[4], tried[4];
    ota_kv(text, "active", active, sizeof active);
    ota_kv(text, "pending", pending, sizeof pending);
    ota_kv(text, "tried", tried, sizeof tried);
    for (int s = 0; s < 2; s++) {
        char key[12], ak[12];
        ksnprintf(key, sizeof key, "slot_%c", 'a' + s);
        ksnprintf(ak, sizeof ak, "at_%c", 'a' + s);
        ota_kv(text, key, build, sizeof build);
        ota_kv(text, ak, at, sizeof at);
        bool is_run = running[0] == 'a' + s;
        cprintf("slot %c  %s  at %s%s%s%s\n", 'a' + s, build[0] ? build : "?", at[0] ? at : "?",
                is_run ? "  RUNNING" : "", active[0] == 'a' + s ? "  active" : "",
                pending[0] != 'a' + s ? "" : strcmp(tried, "yes") == 0 ? "  tried, did not confirm" : "  pending (the next boot tries it)");
    }
    static const char *const others[] = { "loader", "table", "flashfs", "records", "identity" };
    for (unsigned i = 0; i < sizeof others / sizeof others[0]; i++) {
        char key[20];
        ksnprintf(key, sizeof key, "at_%s", others[i]);
        if (ota_kv(text, key, at, sizeof at)) cprintf("%s  at %s\n", others[i], at);
    }
    char tr[8], fb[8], fl[8], sg[16], rk[24];
    ota_kv(text, "trial", tr, sizeof tr);
    ota_kv(text, "fell_back", fb, sizeof fb);
    ota_kv(text, "failed", fl, sizeof fl);
    ota_kv(text, "signatures", sg, sizeof sg);
    ota_kv(text, "release_key", rk, sizeof rk);
    cprintf("trial %s, last trial %s, signatures %s, release key %s\n", tr,
            strcmp(fb, "yes") == 0 ? "did not confirm" : "ok", sg, rk);
    if (ota_kv(text, "state", v, sizeof v) && strcmp(v, "idle") != 0) cprintf("update state: %s\n", v);
    char rk2[12];
    run_build[0] = 0;
    if (running[0] == 'a' || running[0] == 'b') {
        ksnprintf(rk2, sizeof rk2, "slot_%c", running[0]);
        ota_kv(text, rk2, run_build, run_build_cap);
    }
    return true;
}

/* The version an LLP peer announced, from a node's /proc/llp ("peer_version=1.0"). */
static bool llp_peer_version(const char *path, char *buf, char *out, uint32_t cap) {
    int n = vfs_read(path, buf, 2047);
    if (n <= 0) return false;
    buf[n] = 0;
    return ota_kv(buf, "peer_version", out, cap);
}
#endif

static void cmd_ota(const char *arg) {
#if defined(CONFIG_OTA)
    (void)arg;
    /* Heap pages, not statics: the P4s' low RAM has no room for another 1 KB. */
    char *text = palloc_pages(1);
    if (!text) { cprintf("ota: out of memory\n"); return; }
    uint32_t n = ota_ctl_read(text, 2048);
    text[n] = 0;
    char own[48];
    if (!ota_print_table(text, own, sizeof own)) {
        palloc_free(text, 1);
        cprintf("ota: this board has no update path\n");
        return;
    }
    /* The radio beside this node (a P4's C6, mounted at /c6), if there is one: its table too, and
     * whether the pair is in step. Read here, in the shell's own task: /dev/ota is served by the
     * 9P server, which must not become a client of the link it serves. */
    int rn = vfs_read("/c6/dev/ota", text, 2047);
    if (rn > 0) {
        text[rn] = 0;
        char radio[48], mine[16], theirs[16];
        cprintf("\nradio (the C6 beside this node, via /c6):\n");
        if (ota_print_table(text, radio, sizeof radio)) {
            bool a = llp_peer_version("/c6/proc/llp", text, mine, sizeof mine);     /* what the C6 heard: this node's */
            bool b = llp_peer_version("/proc/llp", text, theirs, sizeof theirs);   /* what this node heard: the C6's */
            if (a && b)
                cprintf("link: LLP %s here, %s on the radio: %s\n", mine, theirs,
                        strcmp(mine, theirs) == 0 ? "in step" : "NOT in step");
            cprintf("builds: this node %s, the radio %s: %s\n", own, radio,
                    strcmp(own, radio) == 0 ? "the same" : "different");
        }
    }
    palloc_free(text, 1);
#else
    (void)arg;
    cprintf("ota: this board has no update path\n");
#endif
}

#if defined(CONFIG_BOARD_RP2350) && defined(CONFIG_WL_CS_GPIO)
/* Splits `s` on spaces into up to three words; returns how many. (The shell has no sscanf.) */
static int __attribute__((unused)) sscanf_3(const char *s, char *a, uint32_t acap, char *b, uint32_t bcap, char *c, uint32_t ccap) {
    char *outs[3] = { a, b, c };
    uint32_t caps[3] = { acap, bcap, ccap };
    int n = 0;
    while (n < 3) {
        while (*s == ' ') s++;
        if (!*s) break;
        uint32_t k = 0;
        while (*s && *s != ' ') { if (k + 1 < caps[n]) outs[n][k++] = *s; s++; }
        outs[n][k] = 0;
        n++;
    }
    return n;
}
#endif

/* --- `board`: which board is this (kernel/boardinfo.h) ------------------------------- */
static void cmd_board(void) {
    char text[320];
    uint32_t n = board_info_text(text, sizeof text - 1);
    text[n] = 0;
    cprintf("%s", text);
}

/* --- `httpd`: the admin web server (net/httpd.c) ------------------------------------- */
#if defined(CONFIG_TLS_SERVER)
/* The HTTPS key and certificate (kernel/tls_cert.h): the same text and commands as /dev/tls, plus the
 * request and the certificate printed. */
static void cmd_tls(const char *arg) {
    while (arg && *arg == ' ') arg++;
    if (!arg || !*arg || strcmp(arg, "status") == 0) {
        char text[512];
        uint32_t n = tls_ctl_read(text, sizeof text - 1);
        text[n] = 0;
        cprintf("%s", text);
    } else if (strcmp(arg, "keygen") == 0 || strcmp(arg, "rekey") == 0 || strcmp(arg, "clear") == 0) {
        int rc = arg[0] == 'k' ? tls_keygen(false) : arg[0] == 'r' ? tls_keygen(true) : tls_clear();
        cprintf("tls %s: %s\n", arg, tls_result_str(rc));
    } else if (strcmp(arg, "csr") == 0 || strcmp(arg, "cert") == 0) {
        char chunk[257];
        uint64_t off = 0;
        int n;
        while ((n = arg[1] == 's' ? tls_csr_read(chunk, 256, off) : tls_certfile_read(chunk, 256, off)) > 0) {
            chunk[n] = 0;
            cprintf("%s", chunk);
            off += (uint64_t)n;
        }
        if (off == 0) cprintf("tls %s: none\n", arg);
    } else {
        cprintf("usage: tls [status | keygen | rekey | clear | csr | cert]\n");
    }
}
#endif

static void cmd_httpd(const char *arg) {
    while (arg && *arg == ' ') arg++;
    if (!arg || !*arg || strcmp(arg, "status") == 0) {
        char text[384];
        uint32_t n = httpd_status(text, sizeof text - 1);
        text[n] = 0;
        cprintf("%s", text);
    } else if (strncmp(arg, "start", 5) == 0 && (arg[5] == 0 || arg[5] == ' ')) {
        uint32_t port = 0;
        for (const char *d = arg[5] ? arg + 6 : ""; *d >= '0' && *d <= '9' && port < 65536u; d++) port = port * 10u + (uint32_t)(*d - '0');
        cprintf(httpd_start((uint16_t)port) == 0 ? "httpd: running\n" : "httpd: could not start (is the network up?)\n");
    } else if (strcmp(arg, "stop") == 0) {
        httpd_stop();
        cprintf("httpd: stopped\n");
    } else if (strcmp(arg, "write on") == 0) {
        httpd_set_write(true);
        cprintf("httpd: writes over plain HTTP are ALLOWED -- nothing protects those bytes from a hostile network\n"
                "       (applies to sessions opened from now on)\n");
    } else if (strcmp(arg, "write off") == 0) {
        httpd_set_write(false);
        cprintf("httpd: web sessions are read-only\n");
    } else {
        cprintf("usage: httpd [status | start [PORT] | stop | write on|off]\n");
    }
}

/* --- `setup`: claiming, and the owner part of the identity (kernel/setup.h) ---------- */
static void cmd_setup(const char *arg) {
    while (arg && *arg == ' ') arg++;
    if (!arg || !*arg) {
        char secret[NODE_SETUP_SECRET_MAX + 1];
        bool have = node_setup_secret(secret, sizeof secret);
        memset(secret, 0, sizeof secret);
        setup_state_t st = setup_state();
        cprintf("setup: %s\n", setup_state_name(st));
        cprintf("  setup secret: %s\n", have ? "stored" : "none (setup secret TEXT stores one)");
#if defined(CONFIG_NETWORK_CLAIM)
        char text[256];
        uint32_t n = setup_ctl_read(text, sizeof text - 1);
        text[n] = 0;
        cprintf("%s", text);
#else
        cprintf("  this build offers no claiming over the network (CONFIG_NETWORK_CLAIM is off)\n");
#endif
        return;
    }
    if (strcmp(arg, "start") == 0) {
        cprintf(setup_start() ? "setup: window open for %u s\n"
                              : "setup: not started -- this build offers no network claiming, or the node has no setup secret (%u)\n",
                (unsigned)SETUP_WINDOW_S);
    } else if (strcmp(arg, "stop") == 0) {
        setup_stop();
        cprintf("setup: window closed\n");
    } else if (strncmp(arg, "net ", 4) == 0) {
        /* setup net A.B.C.D/N | off: the network the claim door opens on. A Pico 2 W's setup access point sets
         * it by itself; this is for a wired setup network, and for the tests. */
        const char *a2 = arg + 4;
        while (*a2 == ' ') a2++;
        if (strcmp(a2, "off") == 0) { setup_net_clear(); cprintf("setup net: none\n"); return; }
        char ipbuf[20];
        uint32_t k = 0;
        while (a2[k] && a2[k] != '/' && k < sizeof ipbuf - 1) { ipbuf[k] = a2[k]; k++; }
        ipbuf[k] = 0;
        uint8_t ip[4], mask[4] = { 0, 0, 0, 0 };
        uint32_t bits = 0;
        const char *sl = a2 + k;
        if (*sl == '/') for (sl++; *sl >= '0' && *sl <= '9'; sl++) bits = bits * 10u + (uint32_t)(*sl - '0');
        if (!ipv4_parse(ipbuf, ip) || bits == 0 || bits > 32) { cprintf("usage: setup net A.B.C.D/N | off\n"); return; }
        for (uint32_t i = 0; i < bits; i++) mask[i / 8] |= (uint8_t)(0x80u >> (i % 8));
        setup_net_set(ip, mask);
        cprintf("setup net: %s/%u\n", ipbuf, (unsigned)bits);
    } else if (strcmp(arg, "reset-owner") == 0) {
        node_id_result_t rc = setup_reset_owner();
        cprintf("setup reset-owner: %s\n", rc == NODE_ID_OK ? "the owner part is wiped; the node is unclaimed (its factory part is kept)"
                                                              : node_id_result_str(rc));
    } else if (strncmp(arg, "secret ", 7) == 0) {
        const char *t = arg + 7;
        while (*t == ' ') t++;
        node_id_result_t rc = node_identity_set_setup_secret(t);
        cprintf("setup secret: %s\n", rc == NODE_ID_OK ? "stored" : node_id_result_str(rc));
    } else {
        cprintf("usage: setup [start | stop | reset-owner | secret TEXT | net A.B.C.D/N | net off]\n");
    }
}

static void cmd_wlan(const char *arg) {
    if (!arg || !*arg) { wlan_print_report(); return; }

    if (strcmp(arg, "clear") == 0) {
        node_id_result_t rc = node_identity_clear_wlan();
        if (rc == NODE_ID_OK) cprintf("wlan: cleared -- this board will not join a network by itself\n");
        else                  cprintf("wlan: %s\n", node_id_result_str(rc));
        return;
    }

    char ssid[NODE_WLAN_SSID_MAX + 1], hexstr[80];
    const char *p = arg;
    p = next_token(p, ssid, sizeof(ssid));
    next_token(p, hexstr, sizeof(hexstr));

    if (ssid[0] == '\0' || hexstr[0] == '\0') {
        cprintf("usage: wlan <ssid> <psk-hex>\n");
        return;
    }

    /* strlen() checked directly, not just parse_hex_bytes()'s return count:
     * that function stops filling at `cap` bytes and would otherwise
     * silently accept (and truncate) a too-long hex string -- e.g. a
     * device key pasted into the wrong command -- as if it were a
     * correctly-sized PSK. */
    if (strlen(hexstr) != NODE_WLAN_PSK_LEN * 2) {
        cprintf("wlan: expected exactly %u hex characters (a derived WPA2 PSK is always 256 bits) -- "
                "derive one with tools/provision.py, not by hand\n", (unsigned)(NODE_WLAN_PSK_LEN * 2));
        return;
    }
    uint8_t psk[NODE_WLAN_PSK_LEN];
    uint32_t psklen = parse_hex_bytes(hexstr, psk, sizeof(psk));
    if (psklen != NODE_WLAN_PSK_LEN) {
        cprintf("wlan: expected an even-length hex string\n");
        memset(psk, 0, sizeof(psk));
        return;
    }

    node_id_result_t rc = node_identity_set_wlan(ssid, (uint32_t)strlen(ssid), psk, psklen);
    memset(psk, 0, sizeof(psk));
    if (rc != NODE_ID_OK) { cprintf("wlan: %s\n", node_id_result_str(rc)); return; }
    cprintf("wlan: credential installed\n");
    wlan_print_report();
}

static void cmd_p9share(const char *arg) {
    bool enable = true;
    if (arg) {
        while (*arg == ' ') arg++;
        if (strcmp(arg, "off") == 0) enable = false;
    }

    p9_link_t *link = uart_demux_get_link();
    uart_demux_set_enabled(enable);
    if (enable) {
        p9_link_register_background(link);
        cprintf("\n[9P] Shared-wire 9P active on this UART alongside the console -- type\n");
        cprintf("     normally; a SLIP-framed 9P peer can attach on the same wire at any\n");
        cprintf("     time. Run 'p9share off' to disable.\n\n");
    } else {
        p9_link_unregister_background(link);
        cprintf("\n[9P] Shared-wire 9P disabled; this UART is console-only again.\n\n");
    }
}

/* Inspect and rebind kernel log
 * output sinks at runtime. `klog` lists them; `klog detach console` stops
 * kernel output reaching this terminal -- which is what makes handing this
 * UART to 9P (`p9serve`) or, later, to a login shell non-destructive: the
 * ring keeps accumulating regardless, so `cat /proc/kmsg` still has the full
 * log afterwards, and so does a remote node reading it over 9P. */
static void cmd_klog(const char *arg) {
    if (arg) {
        while (*arg == ' ') arg++;
    }

    if (!arg || *arg == '\0') {
        cprintf("\nKernel log sinks:\n");
        const char *name;
        bool attached;
        for (uint32_t i = 0; klog_sink_info(i, &name, &attached); i++) {
            /* No '-' (left-justify) flag in this printk engine -- see
             * kernel/printk.c's format parser, which accepts only '0',
             * width, '.prec' and 'l'. Plain "name: state" instead. */
            cprintf("  %s: %s\n", name, attached ? "attached" : "detached");
        }
        cprintf("\n  Ring: %lu bytes buffered (%lu total written)\n",
               (unsigned long)(klog_total() - klog_oldest()),
               (unsigned long)klog_total());
        /* Y5b: what it costs to hold that, which is less than what it reads
         * back as -- the timestamp is four stored bytes and twelve rendered
         * ones. */
        cprintf("  Stored: %lu of %u bytes in %lu records",
               (unsigned long)klog_stored_bytes(), (unsigned)KLOG_RING_SIZE,
               (unsigned long)klog_records());
        if (klog_truncations() || klog_drops()) {
            cprintf(" (%lu truncated, %lu dropped)",
                   (unsigned long)klog_truncations(), (unsigned long)klog_drops());
        }
        cprintf("\n");
        /* Y5c: who is draining it, and what that cost. A consumer is what
         * makes printk() non-blocking; no consumer means the producer is
         * still fanning out inline, which is worth saying plainly. */
        if (klog_has_consumer()) {
            cprintf("  Consumer: klogd (printk does not block)");
            if (klog_gaps()) {
                cprintf("; %lu bytes lost in %lu overruns",
                       (unsigned long)klog_gap_bytes(), (unsigned long)klog_gaps());
            }
            cprintf("\n");
        } else {
            cprintf("  Consumer: none -- printk fans out inline and can block\n");
        }
        cprintf("  Usage: klog [attach|detach] <sink>   (read it with: cat /proc/kmsg)\n\n");
        return;
    }

    bool detach;
    const char *name;
    if (strncmp(arg, "detach ", 7) == 0) {
        detach = true;
        name = arg + 7;
    } else if (strncmp(arg, "attach ", 7) == 0) {
        detach = false;
        name = arg + 7;
    } else {
        printk("[klog] Usage: klog [attach|detach] <sink>\n");
        return;
    }

    while (*name == ' ') name++;
    int rc = detach ? klog_sink_detach(name) : klog_sink_attach(name);
    if (rc < 0) {
        printk("[klog] No such sink: '%s'\n", name);
        return;
    }
    /* If the console sink was just detached this message goes nowhere, which
     * is the point -- it is still recorded in the ring for /proc/kmsg. */
    printk("[klog] Sink '%s' %s\n", name, detach ? "detached" : "attached");
}

#if CONFIG_DEV
/* B2: proves the cooperative scheduler actually switches, rather than
 * merely bookkeeping as the pre-B2 shim did.
 *
 * Two tasks each emit their own marker three times, yielding between each.
 * If switching is real the output interleaves (A1 B1 A2 B2 A3 B3); if
 * sched_yield() were still a no-op the first task would run to completion
 * before the second started (A1 A2 A3 B1 B2 B3). The interleaving is
 * therefore the assertion, not the fact that output appears at all --
 * tests/runner.py checks for exactly that ordering. */
static void taskdemo_body(void *arg) {
    const char *tag = (const char *)arg;
    for (int i = 1; i <= 3; i++) {
        printk("[TaskDemo] %s%d\n", tag, i);
        sched_yield();
    }
}
#endif

/* B3: proves the M->U transition and the trap path's stack swap.
 *
 * The user function below runs with the privilege level actually lowered: it
 * cannot touch CSRs, cannot execute privileged instructions, and traps into
 * the kernel for every ecall. Each ecall exercises the scratch-CSR swap added
 * in B3's first commit -- entering the kernel on the task's kernel stack
 * rather than on the user stack it was using.
 *
 * SYS_PUTCHAR is used deliberately: it passes a *value*, not a pointer. The
 * pointer-taking syscalls still dereference user addresses directly, and
 * calling one from here would "work" only because nothing separates the
 * address spaces yet. That is B3's copy-in/copy-out step, not this one. */
/* --- U-mode probe code ---
 *
 * These live in .utext, the one page U-mode is granted execute on, and must
 * be genuinely self-contained: anything they reach outside that page is a
 * fault. Two things break that by default and neither is obvious:
 *
 *   - UBSan instrumentation (on for the QEMU builds) inserts calls to
 *     __ubsan_handle_*_abort in kernel .text. Hence no_sanitize here.
 *   - String literals are emitted into kernel .rodata and loaded from there,
 *     so every message has to be built by explicit assignment instead. Ugly,
 *     and the ugliness is the point: it is visible rather than depending on
 *     what the optimiser happened to do. RV32 inlined the stores and RV64
 *     loaded from .rodata for identical source, which is exactly the kind of
 *     difference that turns into a mystery fault on one target only.
 *
 * B6's ELF work replaces all of this with separately linked user programs,
 * where self-containment is structural rather than hand-maintained. */
#define UATTR __attribute__((section(".utext"))) __attribute__((no_sanitize("undefined")))

/* Value-only syscall: no pointer, so nothing to validate and nothing outside
 * .utext to reach. */
/* always_inline, not merely inline: at -Os the compiler emitted these as real
 * functions in kernel .text, which U-mode cannot execute. A helper that is
 * "obviously" inlined is not a guarantee. */
__attribute__((always_inline)) static inline void usys_putc(char c) {
    __asm__ __volatile__("mv a0, %0\n mv a1, %1\n ecall"
                         :: "r"(12), "r"((uintptr_t)c) : "a0", "a1");
}
__attribute__((always_inline)) static inline long usys_read(const char *path, void *buf, long len) {
    long rc;
    __asm__ __volatile__("mv a0, %1\n mv a1, %2\n mv a2, %3\n mv a3, %4\n"
                         "ecall\n mv %0, a0"
                         : "=r"(rc)
                         : "r"(13), "r"((uintptr_t)path), "r"((uintptr_t)buf), "r"(len)
                         : "a0", "a1", "a2", "a3", "memory");
    return rc;
}
__attribute__((always_inline)) static inline void usys_exit(void) {
    __asm__ __volatile__("mv a0, %0\n ecall" :: "r"(SYS_UEXIT) : "a0");
}

#if CONFIG_DEV
UATTR static void user_probe(void) {
    usys_putc('U'); usys_putc('M'); usys_putc('O'); usys_putc('D');
    usys_putc('E'); usys_putc('_'); usys_putc('O'); usys_putc('K');
    usys_exit();
    for (;;) { }
}
#endif

/* The isolation probe: a store into kernel memory the task was never granted.
 * Under a correct domain it faults and the task is terminated. */
/* accepted: a command's or selftest's own state; one run at a time. */
static volatile uintptr_t g_kernel_canary = 0xC0FFEE;

#if CONFIG_DEV
UATTR static void user_intruder(void) {
    g_kernel_canary = 0xDEAD;
    /* Only reached if the store was NOT stopped. Report explicitly: silence
     * would look identical to a correctly terminated task. */
    usys_putc('N'); usys_putc('O'); usys_putc('T'); usys_putc('_');
    usys_putc('I'); usys_putc('S'); usys_putc('O');
    usys_exit();
    for (;;) { }
}
#endif

/* The confused-deputy probe: can a U-mode task get the KERNEL to write to
 * kernel memory on its behalf? SYS_READ_FILE's `buf` is a destination the
 * kernel writes into, validated by copy_to_user() against this task's domain.
 * Both outcomes are asserted -- a syscall layer refusing every pointer would
 * pass the "refused" half while being useless. */
/* accepted: a command's or selftest's own state; one run at a time. */
static volatile uintptr_t g_deputy_target = 0xFEEDFACE;

#if CONFIG_DEV
UATTR static void user_deputy(void) {
    /* volatile, because gcc recognises a run of consecutive char stores and
     * turns it back into a copy from a .rodata blob -- defeating the whole
     * point of writing them out. RV32 did not do this and RV64 did, for
     * identical source. */
    volatile char path[16];
    path[0]='/'; path[1]='p'; path[2]='r'; path[3]='o'; path[4]='c';
    path[5]='/'; path[6]='v'; path[7]='e'; path[8]='r'; path[9]='s';
    path[10]='i'; path[11]='o'; path[12]='n'; path[13]='\0';
    char mybuf[64];

    long rc = usys_read((const char *)path, (void *)&g_deputy_target, 16);
    if (rc < 0) {
        usys_putc('D'); usys_putc('E'); usys_putc('P'); usys_putc('U');
        usys_putc('T'); usys_putc('Y'); usys_putc('_');
        usys_putc('R'); usys_putc('E'); usys_putc('F'); usys_putc('U');
        usys_putc('S'); usys_putc('E'); usys_putc('D');
    } else {
        usys_putc('D'); usys_putc('E'); usys_putc('P'); usys_putc('U');
        usys_putc('T'); usys_putc('Y'); usys_putc('_');
        usys_putc('W'); usys_putc('R'); usys_putc('O'); usys_putc('T'); usys_putc('E');
    }

    rc = usys_read((const char *)path, mybuf, 32);
    usys_putc(' ');
    if (rc >= 0) {
        usys_putc('O'); usys_putc('W'); usys_putc('N'); usys_putc('B');
        usys_putc('U'); usys_putc('F'); usys_putc('_');
        usys_putc('O'); usys_putc('K');
    } else {
        usys_putc('O'); usys_putc('W'); usys_putc('N'); usys_putc('B');
        usys_putc('U'); usys_putc('F'); usys_putc('_');
        usys_putc('B'); usys_putc('A'); usys_putc('D');
    }
    usys_exit();
    for (;;) { }
}
#endif

#if CONFIG_DEV
/* A full page, page-aligned: one rule that satisfies both backends. PMP needs
 * power-of-two and self-aligned; Sv39 cannot grant anything finer than a page,
 * so a sub-page region would silently hand U-mode the rest of the page. Taking
 * the stricter of the two keeps a single description working on both.
 *
 * taken from the heap for the
 * duration of the probe rather than held in .bss for the life of the board.
 * `usertest` is a diagnostic command; this page spent every boot reserved
 * against someone typing it. palloc_pages() returns page-aligned memory on
 * every target, which is exactly the property the paragraph above needs, so
 * the grant is unchanged -- only where the page comes from moved. */
/* accepted: a command's or selftest's own state; one run at a time. */
static scratch_t g_user_stack_sc;
#endif
#if CONFIG_DEV
static uint8_t *g_user_stack;
#endif
#if CONFIG_DEV
static mem_domain_t g_user_domain;
#endif

/* Set only once a task has actually reached U-mode. Without it the isolation
 * report is a false positive on any core where the domain could not be
 * installed: the canary is untouched because nothing ran, which reads
 * identically to "the write was correctly blocked". */
/* accepted: a command's or selftest's own state; one run at a time. */
static volatile bool g_user_entered;

/* X5: the hart the probe was executing on when it entered U-mode.
 *
 * Recorded rather than inferred from the pin request, because those are
 * different claims: task_set_affinity() saying "hart 1" and the task
 * actually having run there is exactly the gap a pin that silently did
 * nothing would hide -- and a pass built on that gap would be the kind of
 * false positive g_user_entered above already exists to rule out. */
/* accepted: a command's or selftest's own state; one run at a time. */
static volatile int g_user_hart = -1;

#if CONFIG_DEV
static void user_task_common(void (*entry)(void)) {
    /* A static domain reused by every run: the previous run's page tables
     * are returned first . mem_domain_init() zeroes the
     * struct, so on rv64 it used to drop them -- four pages a run, 14 -> 30
     * over four `usertest`s. Refused if a live task is still in it. */
    if (sched_domain_in_use(&g_user_domain)) {
        printk("[UserTest] Refusing: the previous probe's task is still running\n");
        return;
    }
    mem_domain_destroy(&g_user_domain);
    mem_domain_init(&g_user_domain);

    /* Order matters: PMP resolves against the lowest-numbered matching
     * region, so the narrow RW grant for this task's own stack must come
     * before the broad RX grant that also covers it. */
    mem_domain_add(&g_user_domain, (uintptr_t)g_user_stack, 4096,
                   MEM_R | MEM_W);

    uintptr_t tbase, tsize;
    board_text_region(&tbase, &tsize);
    mem_domain_add(&g_user_domain, tbase, tsize, MEM_R | MEM_X);

    if (task_set_domain(sched_current_pid(), &g_user_domain) != 0) {
        /* The hardware did not install the domain as written, so nothing here
         * knows what this task would actually be allowed to touch. Refusing is
         * the only honest option -- entering U-mode anyway would report
         * "isolated" on the strength of a restriction that was never verified. */
        printk("[UserTest] Refusing to enter U-mode: memory domain not enforceable\n");
        return;
    }
    g_user_entered = true;
    g_user_hart = (int)hart_id();
    /* ra = 0: every probe below ends with usys_exit() and an infinite loop,
     * so none of them ever returns. The ELF loader is what needs a real
     * return address. */
    arch_enter_user(entry, (uintptr_t)g_user_stack + 4096, 0, 0, 0);
}
#endif

#if CONFIG_DEV
static void usertest_body(void *arg)  { (void)arg; user_task_common(user_probe); }
#if CONFIG_DEV
static void intruder_body(void *arg)  { (void)arg; user_task_common(user_intruder); }
#if CONFIG_DEV
static void deputy_body(void *arg)    { (void)arg; user_task_common(user_deputy); }

#if CONFIG_DEV
/* X5: parse the optional trailing hart id these probes now accept. Anything
 * that is not a plain number in range means "unpinned", which is the old
 * behaviour -- a typo must not silently pin to hart 0. */
static int shell_hart_arg(const char *a) {
    while (*a == ' ') a++;
    if (*a < '0' || *a > '9') return -1;
    int h = 0;
    for (; *a >= '0' && *a <= '9'; a++) h = h * 10 + (*a - '0');
    return (h < MAX_HARTS) ? h : -1;
}
#endif
#endif
#endif
#endif

#if CONFIG_DEV
/* `hart` is -1 for "wherever the scheduler puts it" -- the behaviour every
 * caller had before X5 -- or a hart id to pin to. Pinning is what makes
 * "a domain fault is handled correctly on a hart that is not the primary"
 * a deterministic claim rather than a lucky draw: without it the probe
 * lands wherever the ready queue happens to send it, which on a quiet
 * machine is usually the hart the shell is on. */
static void run_user_task(const char *name, void (*body)(void *), int hart) {
    g_user_entered = false;
    g_user_hart = -1;

    /* Refuse a hart that is not online, rather than pinning a task there and
     * letting it sit READY forever. Found by running these probes under
     * `qemu -smp 1`: the task was created, never became runnable on any hart,
     * and the caller waited out its yield cap and gave up -- correctly
     * reporting INCONCLUSIVE, but having leaked a task slot and a scratch
     * page to say it. Refusing costs nothing and says something truer. */
    if (hart >= 0 && !smp_hart_is_online((unsigned)hart)) {
        printk("[UserTest] hart %d is not online (%u hart(s) running); "
               "not pinning '%s' there\n", hart, smp_harts_online(), name);
        return;
    }

    /* §3.1: the probe's U-mode stack, for exactly as long as the probe. */
    if (!scratch_acquire(&g_user_stack_sc, 4096)) {
        printk("[UserTest] No memory for the U-mode stack\n");
        return;
    }
    g_user_stack = (uint8_t *)g_user_stack_sc.base;

    /* Pinned at creation, not after it: a task is READY the moment
     * task_create() returns, and a second hart spinning in sched_yield()
     * will take it out from under a task_set_affinity() that has not landed
     * yet. That is not hypothetical -- it is how this pin was first written,
     * and `isolationtest 0` duly reported running on hart 1. */
    int pid = task_create_pinned(name, body, NULL, hart);
    if (pid < 0) {
        printk("[UserTest] Could not create the task\n");
        scratch_release(&g_user_stack_sc);
        g_user_stack = NULL;
        return;
    }
    /* Polls actual task state rather than spinning a fixed guessed count of
     * yields -- see cmd_taskdemo()'s comment (this same fix, applied
     * earlier) for why a fixed count assumes every yield here hands off
     * directly to the new task, which round-robin among other READY tasks
     * (p9srv above all) does not guarantee. A safety cap still bounds this
     * in case a probe somehow never reaches usys_exit(). */
    for (int i = 0; i < 10000 && sched_task_state(pid) != TASK_DEAD; i++) {
        sched_yield();
    }

    /* Only reclaim once the task is genuinely gone. The loop above is capped,
     * so "we stopped waiting" and "it finished" are not the same thing, and
     * handing this page back while U-mode might still be running on it would
     * be far worse than leaking it. */
    if (sched_task_state(pid) == TASK_DEAD) {
        scratch_release(&g_user_stack_sc);
        g_user_stack = NULL;
    } else {
        printk("[UserTest] Task did not exit; keeping its stack rather than "
               "freeing memory still in use\n");
    }

    if (g_user_entered) {
        printk("[UserTest] '%s' ran in U-mode on hart %d%s\n", name, g_user_hart,
               (hart >= 0 && g_user_hart != hart) ? " -- NOT the hart it was pinned to" : "");
    }
}
#endif

#if CONFIG_DEV
static void cmd_usertest(int hart) {
    if (!mem_domain_enforced()) {
        printk("[UserTest] NOTE: this build cannot enforce domains (S-mode; Sv39 is B5).\n");
    }
    run_user_task("usertest", usertest_body, hart);

    uintptr_t c = arch_last_ecall_cause();
    cprintf("\n[UserTest] Last ecall trap cause: %lu (%s)\n", (unsigned long)c,
           c == 8 ? "U-mode -- privilege level really dropped"
                  : "NOT U-mode -- the transition did not happen");
    printk("[UserTest] Returned to kernel mode; task ended cleanly.\n");
}
#endif

#if CONFIG_DEV
static void cmd_deputytest(int hart) {
    g_deputy_target = 0xFEEDFACE;
    printk("[Deputy] Kernel target at %p holds 0x%lx before.\n",
           (const void *)&g_deputy_target, (unsigned long)g_deputy_target);
    run_user_task("deputy", deputy_body, hart);
    if (!g_user_entered) {
        cprintf("\n[Deputy] INCONCLUSIVE -- the task never entered U-mode.\n");
        return;
    }
    cprintf("\n[Deputy] Kernel target holds 0x%lx after -- %s\n",
           (unsigned long)g_deputy_target,
           g_deputy_target == 0xFEEDFACE ? "UNTOUCHED"
                                         : "OVERWRITTEN VIA THE KERNEL");
}
#endif

#if CONFIG_DEV
/* Verifies if a real client
 * blocking on chan_call() into a real U-mode server -- which itself blocks
 * mid-ecall-trap inside SYS_CHAN_SERVE_WAIT, waiting to be woken by that
 * same call -- actually work? Everything about SYS_CHAN_CALL's own client-
 * side blocking (chan_call_task()) was already proven on real hardware, but
 * that never exercised the *server* side blocking from inside a trap
 * handler: chan.h's only other task-owned-endpoint precedent ("console") is
 * an inline handler with no task_block() involved at all. Built and run
 * here, on every QEMU target, before trusting this mechanism on real
 * hardware -- exactly the "falsify on hardware, not QEMU" discipline this
 * project holds everywhere else, applied to the mechanism itself rather
 * than to a specific driver's PMP grant. */
/* Same treatment as g_user_stack above (§3.1): heap for the duration of the
 * `chanechotest` probe rather than permanent .bss. */
/* accepted: a command's or selftest's own state; one run at a time. */
static scratch_t       g_echo_ustack_sc;
#endif
#if CONFIG_DEV
static uint8_t        *g_echo_ustack;
#endif
#if CONFIG_DEV
static mem_domain_t    g_echo_domain;
#endif
#if CONFIG_DEV
/* accepted: a command's or selftest's own state; one run at a time. */
static uint8_t         g_echo_req[16];
#endif
#if CONFIG_DEV
static uint8_t         g_echo_resp[16];
#endif
#if CONFIG_DEV
static chan_endpoint_t *g_echo_ep;
#endif
static volatile bool    g_echo_entered;   /* accepted: a selftest's handshake flag */

__attribute__((always_inline)) static inline long echo_usys_chan_serve_wait(const char *name, uint8_t *buf, long buf_max) {
    register long r_a0 __asm__("a0") = SYS_CHAN_SERVE_WAIT;
    register long r_a1 __asm__("a1") = (long)name;
    register long r_a2 __asm__("a2") = (long)buf;
    register long r_a3 __asm__("a3") = buf_max;
    __asm__ __volatile__("ecall" : "+r"(r_a0) : "r"(r_a1), "r"(r_a2), "r"(r_a3) : "memory");
    return r_a0;
}
__attribute__((always_inline)) static inline long echo_usys_chan_serve_reply(const char *name, const uint8_t *buf, long len) {
    register long r_a0 __asm__("a0") = SYS_CHAN_SERVE_REPLY;
    register long r_a1 __asm__("a1") = (long)name;
    register long r_a2 __asm__("a2") = (long)buf;
    register long r_a3 __asm__("a3") = len;
    __asm__ __volatile__("ecall" : "+r"(r_a0) : "r"(r_a1), "r"(r_a2), "r"(r_a3) : "memory");
    return r_a0;
}

#if CONFIG_DEV
UATTR static void echo_umode_body(void) {
    /* Not a string literal: a literal lands in ordinary .rodata, outside
     * every region this task's domain grants, so strncpy_from_user()
     * (arch/riscv/common/trap.c) correctly refuses to read it -- the same
     * failure user_deputy()'s own path[] comment already documents for
     * this file, applied here for the first time to a chan_serve_wait()/
     * chan_serve_reply() endpoint name. volatile, for the same reason
     * user_deputy()'s path[] is: gcc recognises a run of consecutive
     * stores and turns it back into a copy from a .rodata blob otherwise. */
    volatile char name[9];
    name[0]='c'; name[1]='h'; name[2]='a'; name[3]='n'; name[4]='e';
    name[5]='c'; name[6]='h'; name[7]='o'; name[8]='\0';

    uint8_t buf[16];
    long n = echo_usys_chan_serve_wait((const char *)name, buf, sizeof(buf));
    if (n < 0) n = 0;
    echo_usys_chan_serve_reply((const char *)name, buf, n);
    usys_exit();
    for (;;) { }
}
#endif

#if CONFIG_DEV
static void echo_task_body(void *arg) {
    (void)arg;
    /* task_create() can hand control to this task before
     * cmd_chan_echo_test() has gone on to call chan_register_task() --
     * same race drivers/tm1638_rp2350.c's own task_body() already guards
     * against with an identical wait. Without it, chan_lookup() inside
     * SYS_CHAN_SERVE_WAIT would find nothing yet. */
    while (!g_echo_ep) sched_yield();

    /* A static domain reused by every run: the previous run's page tables
     * are returned first . mem_domain_init() zeroes the
     * struct, so on rv64 it used to drop them -- four pages a run, 14 -> 30
     * over four `usertest`s. Refused if a live task is still in it. */
    if (sched_domain_in_use(&g_echo_domain)) {
        printk("[ChanEcho] Refusing: the previous echo task is still running\n");
        return;
    }
    mem_domain_destroy(&g_echo_domain);
    mem_domain_init(&g_echo_domain);
    mem_domain_add(&g_echo_domain, (uintptr_t)g_echo_ustack, 4096,
                   MEM_R | MEM_W);
    uintptr_t tbase, tsize;
    board_text_region(&tbase, &tsize);
    mem_domain_add(&g_echo_domain, tbase, tsize, MEM_R | MEM_X);

    if (task_set_domain(sched_current_pid(), &g_echo_domain) != 0) {
        printk("[ChanEcho] Refusing to enter U-mode: memory domain not enforceable\n");
        return;
    }
    g_echo_entered = true;
    arch_enter_user(echo_umode_body, (uintptr_t)g_echo_ustack + 4096, 0, 0, 0);
}
#endif

/* `lockcheck`: the lock checker's counters, the learned lock order and the
 * console_lock hold times (kernel/lock.c, kernel/console.c). */
static void cmd_lockcheck(bool pairs) {
    lock_order_stats_t o;
    lock_order_stats(&o);
    cprintf("lock faults:     %u (blocking under a spinlock, console from a serve callback, cycles)\n",
            (unsigned)lock_faults());
    cprintf("lock order:      %u of %u pairs recorded, %u inversions, %u not recorded (table full), "
            "%u held past the stack\n",
            (unsigned)o.pairs, (unsigned)o.pairs_max, (unsigned)o.inversions,
            (unsigned)o.pairs_dropped, (unsigned)o.held_overflow);
    if (pairs) {
        const char *a, *b;
        for (uint32_t i = 0; lock_order_pair(i, &a, &b); i++)
            cprintf("  %-28s -> %s\n", a ? a : "?", b ? b : "?");
    }
    uint32_t hist[CONSOLE_HOLD_BUCKETS], max_us;
    int max_pid;
    const char *max_site;
    console_lock_hold_stats(hist, &max_us, &max_pid, &max_site);
    cprintf("console_lock:    held %u.%03u ms at most (task %d, %s); holds by duration:\n",
            (unsigned)(max_us / 1000u), (unsigned)(max_us % 1000u), max_pid,
            max_site ? max_site : "?");
    for (unsigned i = 0; i < CONSOLE_HOLD_BUCKETS; i++) {
        if (!hist[i]) continue;
        if (i == 0) cprintf("  under 1 ms      %u\n", (unsigned)hist[i]);
        else if (i + 1 == CONSOLE_HOLD_BUCKETS) cprintf("  %u ms or more  %u\n", 1u << (i - 1), (unsigned)hist[i]);
        else cprintf("  %u to %u ms     %u\n", 1u << (i - 1), 1u << i, (unsigned)hist[i]);
    }
    const char *site;
    uint32_t ms;
    int pid;
    for (unsigned i = 0; console_lock_long_hold(i, &site, &ms, &pid); i++)
        cprintf("  %s %u ms: task %d, %s\n", i ? "     " : "last:", (unsigned)ms, pid, site ? site : "?");
}

#if CONFIG_DEV
static void cmd_chan_echo_test(void) {
    /* Refuse a repeat run before committing anything to it.
     *
     * kernel/chan.h has no unregister, so the endpoint this registers below
     * outlives the probe: a second `chanechotest` has always failed at
     * chan_register_task(). What it did *not* used to do was fail after
     * spawning a task and taking a page for its U-mode stack -- which, once
     * that stack became on-demand (§3.1), leaked a page per attempt, since a
     * live task is standing on it and freeing it would be worse than keeping
     * it. Detected here instead, where nothing has been claimed yet, and the
     * message says what is actually true rather than reporting a registration
     * failure the caller cannot act on. */
    if (chan_lookup("chanecho") != NULL) {
        printk("[ChanEcho] Endpoint already registered by an earlier run; "
               "reboot to run this again\n");
        return;
    }

    g_echo_entered = false;

    /* §3.1, same lifetime rule as run_user_task() above. */
    if (!scratch_acquire(&g_echo_ustack_sc, 4096)) {
        printk("[ChanEcho] No memory for the U-mode stack\n");
        return;
    }
    g_echo_ustack = (uint8_t *)g_echo_ustack_sc.base;

    int pid = task_create("chanecho", echo_task_body, NULL);
    if (pid < 0) {
        printk("[ChanEcho] Could not create the server task\n");
        scratch_release(&g_echo_ustack_sc);
        g_echo_ustack = NULL;
        return;
    }
    if (chan_register_task("chanecho", pid, g_echo_req, sizeof(g_echo_req),
                           g_echo_resp, sizeof(g_echo_resp)) != 0) {
        printk("[ChanEcho] Could not register the endpoint\n");
        return;   /* task is live on this stack; leave it held (see above) */
    }
    g_echo_ep = chan_lookup("chanecho");

    /* Give the server every chance to actually reach chan_serve_wait() and
     * block there before we call it -- not required for correctness
     * (chan_serve_wait() returns immediately if the request is already
     * pending either way), but this is deliberately trying to hit the
     * "server genuinely blocked mid-trap, then woken" case, not the race
     * where the request beats the server to its own wait call. */
    for (int i = 0; i < 10000 && !g_echo_entered; i++) sched_yield();
    for (int i = 0; i < 1000; i++) sched_yield();

    const char msg[] = "PING";
    uint8_t resp[16];
    printk("[ChanEcho] Calling chanecho...\n");
    int n = chan_call(g_echo_ep, (const uint8_t *)msg, sizeof(msg), resp, sizeof(resp));
    printk("[ChanEcho] chan_call returned %d\n", n);
    if (n == (int)sizeof(msg) && memcmp(resp, msg, sizeof(msg)) == 0) {
        printk("[ChanEcho] ECHO_OK\n");
    } else {
        printk("[ChanEcho] ECHO_MISMATCH\n");
    }

    /* The server task returns from chan_serve_wait() and exits once the call
     * above completes; give it the turns to do so, then reclaim -- and only
     * if it really finished, per run_user_task()'s reasoning. */
    for (int i = 0; i < 10000 && sched_task_state(pid) != TASK_DEAD; i++) {
        sched_yield();
    }
    if (sched_task_state(pid) == TASK_DEAD) {
        scratch_release(&g_echo_ustack_sc);
        g_echo_ustack = NULL;
    } else {
        printk("[ChanEcho] Task did not exit; keeping its stack\n");
    }
}
#endif

#if CONFIG_DEV
static void cmd_usertest_isolation(int hart) {
    /* State the enforcement capability here, not only in usertest: this is
     * the command whose result is meaningless without it. A "BREACHED" line
     * with no explanation reads as a bug rather than as the documented state
     * of a build whose mechanism (Sv39) is still B5. */
    if (!mem_domain_enforced()) {
        printk("[Isolation] NOTE: this build cannot enforce domains (S-mode; Sv39 is B5),\n");
        printk("[Isolation]       so the write below is EXPECTED to succeed.\n");
    }
    g_kernel_canary = 0xC0FFEE;
    printk("[Isolation] Canary before: 0x%lx\n", (unsigned long)g_kernel_canary);
    run_user_task("intruder", intruder_body, hart);

    if (!g_user_entered) {
        /* The task never reached U-mode, so the canary proves nothing about
         * isolation. Saying "ISOLATED" here would be a false positive of
         * exactly the kind this whole command exists to rule out. */
        printk("[Isolation] INCONCLUSIVE -- the task never entered U-mode; "
               "the canary was never at risk.\n");
        return;
    }
    printk("[Isolation] Canary after:  0x%lx -- %s\n",
           (unsigned long)g_kernel_canary,
           g_kernel_canary == 0xC0FFEE ? "ISOLATED (kernel memory untouched)"
                                       : "BREACHED (user task wrote kernel memory)");
}
#endif

#if defined(CONFIG_BOARD_RP2350)
/* Isolation verification:
 * claim as isolationtest above, but against the real heartbeat driver
 * task's own domain shape (drivers/uart_rp2350.c) rather than the generic
 * 2-region usertest domain -- proving the SIO GPIO window a real,
 * long-lived driver task runs under is as narrow as intended, not just
 * that U-mode isolation works in the abstract. */
extern bool heartbeat_isolation_test(uintptr_t *out_canary, bool *out_exited_clean);

#if CONFIG_DEV
static void cmd_heartbeat_isolation_test(void) {
    if (!mem_domain_enforced()) {
        printk("[HeartbeatIso] NOTE: this build cannot enforce domains; the write below is EXPECTED to succeed.\n");
    }
    uintptr_t canary = 0;
    bool exited_clean = true;
    bool entered = heartbeat_isolation_test(&canary, &exited_clean);
    if (!entered) {
        printk("[HeartbeatIso] INCONCLUSIVE -- the task never entered U-mode; "
               "the canary was never at risk.\n");
        return;
    }
    printk("[HeartbeatIso] Canary after: 0x%lx -- %s\n", (unsigned long)canary,
           canary == 0xC0FFEE ? "ISOLATED (kernel memory untouched)"
                              : "BREACHED (task wrote kernel memory)");
    printk("[HeartbeatIso] Task exited cleanly: %s (expected: no -- the store should fault)\n",
           exited_clean ? "yes" : "no");
}
#endif
#endif

#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_TM1638
/* Driver task verification:
 * heartbeatisotest above, against tm1638's own domain shape
 * (drivers/tm1638_rp2350.c) -- the first driver task converted to U-mode
 * that also serves a real chan_call() endpoint (heartbeat has none). */
extern bool tm1638_isolation_test(uintptr_t *out_canary, bool *out_exited_clean);

#if CONFIG_DEV
static void cmd_tm1638_isolation_test(void) {
    if (!mem_domain_enforced()) {
        printk("[TM1638Iso] NOTE: this build cannot enforce domains; the write below is EXPECTED to succeed.\n");
    }
    uintptr_t canary = 0;
    bool exited_clean = true;
    bool entered = tm1638_isolation_test(&canary, &exited_clean);
    if (!entered) {
        printk("[TM1638Iso] INCONCLUSIVE -- the task never entered U-mode; "
               "the canary was never at risk.\n");
        return;
    }
    printk("[TM1638Iso] Canary after: 0x%lx -- %s\n", (unsigned long)canary,
           canary == 0xC0FFEE ? "ISOLATED (kernel memory untouched)"
                              : "BREACHED (task wrote kernel memory)");
    printk("[TM1638Iso] Task exited cleanly: %s (expected: no -- the store should fault)\n",
           exited_clean ? "yes" : "no");
}
#endif
#endif

#if defined(CONFIG_BOARD_RP2350)
/* Driver task verification:
 * heartbeatisotest/tm1638isotest above, against i2c's own domain shape
 * (drivers/i2c_rtc.c) -- the first driver task converted to U-mode that
 * talks to a real hardware controller (I2C0/I2C1) rather than bit-banged
 * GPIO. Not CONFIG_ENABLE_TM1638-gated like tm1638isotest: i2c_rtc.c is
 * built unconditionally for every RP2350 persona. */
extern bool i2c_isolation_test(uintptr_t *out_canary, bool *out_exited_clean);

#if CONFIG_DEV
static void cmd_i2c_isolation_test(void) {
    if (!mem_domain_enforced()) {
        printk("[I2CIso] NOTE: this build cannot enforce domains; the write below is EXPECTED to succeed.\n");
    }
    uintptr_t canary = 0;
    bool exited_clean = true;
    bool entered = i2c_isolation_test(&canary, &exited_clean);
    if (!entered) {
        printk("[I2CIso] INCONCLUSIVE -- the task never entered U-mode; "
               "the canary was never at risk.\n");
        return;
    }
    printk("[I2CIso] Canary after: 0x%lx -- %s\n", (unsigned long)canary,
           canary == 0xC0FFEE ? "ISOLATED (kernel memory untouched)"
                              : "BREACHED (task wrote kernel memory)");
    printk("[I2CIso] Task exited cleanly: %s (expected: no -- the store should fault)\n",
           exited_clean ? "yes" : "no");
}
#endif
#endif

#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_PICO_CLOCK_GREEN
/* Driver task verification:
 * heartbeatisotest/tm1638isotest/i2cisotest above, against the clock
 * server's own domain shape (drivers/pico_clock_green_rp2350.c) -- the
 * last RP2350 driver task to reach U-mode, and the one that had to be
 * split in two before it could. Its domain is the only one in this list
 * whose stack shares a region with driver state (the RP2350 five-region
 * budget, with three MMIO windows already spoken for) and the only one
 * granting an MMIO window read-only (TIMER0: the server needs to know the
 * time, never to set it). */
extern bool clock_isolation_test(uintptr_t *out_canary, bool *out_exited_clean);

static void cmd_clock_isolation_test(void) {
    if (!mem_domain_enforced()) {
        printk("[ClockIso] NOTE: this build cannot enforce domains; the write below is EXPECTED to succeed.\n");
    }
    uintptr_t canary = 0;
    bool exited_clean = true;
    bool entered = clock_isolation_test(&canary, &exited_clean);
    if (!entered) {
        printk("[ClockIso] INCONCLUSIVE -- the task never entered U-mode; "
               "the canary was never at risk.\n");
        return;
    }
    printk("[ClockIso] Canary after: 0x%lx -- %s\n", (unsigned long)canary,
           canary == 0xC0FFEE ? "ISOLATED (kernel memory untouched)"
                              : "BREACHED (task wrote kernel memory)");
    printk("[ClockIso] Task exited cleanly: %s (expected: no -- the store should fault)\n",
           exited_clean ? "yes" : "no");
}
#endif

#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_ST7735
/* Driver task verification:
 * heartbeatisotest/tm1638isotest/i2cisotest above, against st7735's own
 * domain shape (drivers/st7735_rp2350.c) -- the first driver task
 * converted to U-mode needing both an SIO grant (CS/DC/RST) and a
 * hardware-controller grant (SPI0) at once. */
extern bool st7735_isolation_test(uintptr_t *out_canary, bool *out_exited_clean);

#if CONFIG_DEV
static void cmd_st7735_isolation_test(void) {
    if (!mem_domain_enforced()) {
        printk("[ST7735Iso] NOTE: this build cannot enforce domains; the write below is EXPECTED to succeed.\n");
    }
    uintptr_t canary = 0;
    bool exited_clean = true;
    bool entered = st7735_isolation_test(&canary, &exited_clean);
    if (!entered) {
        printk("[ST7735Iso] INCONCLUSIVE -- the task never entered U-mode; "
               "the canary was never at risk.\n");
        return;
    }
    printk("[ST7735Iso] Canary after: 0x%lx -- %s\n", (unsigned long)canary,
           canary == 0xC0FFEE ? "ISOLATED (kernel memory untouched)"
                              : "BREACHED (task wrote kernel memory)");
    printk("[ST7735Iso] Task exited cleanly: %s (expected: no -- the store should fault)\n",
           exited_clean ? "yes" : "no");
}
#endif
#endif

#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_SPISD
/* Driver task verification:
 * heartbeatisotest/tm1638isotest/i2cisotest/st7735isotest above, against
 * blk's own domain shape (drivers/spisd_rp2350.c) -- SIO (CS) + SPI1
 * (the SD card's own PL022 controller, a second independent instance
 * from st7735's SPI0). */
extern bool blk_isolation_test(uintptr_t *out_canary, bool *out_exited_clean);

#if CONFIG_DEV
static void cmd_blk_isolation_test(void) {
    if (!mem_domain_enforced()) {
        printk("[BlkIso] NOTE: this build cannot enforce domains; the write below is EXPECTED to succeed.\n");
    }
    uintptr_t canary = 0;
    bool exited_clean = true;
    bool entered = blk_isolation_test(&canary, &exited_clean);
    if (!entered) {
        printk("[BlkIso] INCONCLUSIVE -- the task never entered U-mode; "
               "the canary was never at risk.\n");
        return;
    }
    printk("[BlkIso] Canary after: 0x%lx -- %s\n", (unsigned long)canary,
           canary == 0xC0FFEE ? "ISOLATED (kernel memory untouched)"
                              : "BREACHED (task wrote kernel memory)");
    printk("[BlkIso] Task exited cleanly: %s (expected: no -- the store should fault)\n",
           exited_clean ? "yes" : "no");
}
#endif
#endif

#if defined(CONFIG_BOARD_RP2350)
/* Driver task verification:
 * heartbeatisotest/tm1638isotest/i2cisotest/st7735isotest/blkisotest
 * above, against uart's own domain shape (drivers/uart_rp2350.c) --
 * stack + text + UART0_BASE, no SIO grant (uart's runtime hot path
 * never touches GPIO). Not gated on a CONFIG_ENABLE_* flag: uart is
 * always built for RP2350, unlike the optional peripherals above. */
extern bool uart_isolation_test(uintptr_t *out_canary, bool *out_exited_clean);

#if CONFIG_DEV
static void cmd_uart_isolation_test(void) {
    if (!mem_domain_enforced()) {
        printk("[UartIso] NOTE: this build cannot enforce domains; the write below is EXPECTED to succeed.\n");
    }
    uintptr_t canary = 0;
    bool exited_clean = true;
    bool entered = uart_isolation_test(&canary, &exited_clean);
    if (!entered) {
        printk("[UartIso] INCONCLUSIVE -- the task never entered U-mode; "
               "the canary was never at risk.\n");
        return;
    }
    printk("[UartIso] Canary after: 0x%lx -- %s\n", (unsigned long)canary,
           canary == 0xC0FFEE ? "ISOLATED (kernel memory untouched)"
                              : "BREACHED (task wrote kernel memory)");
    printk("[UartIso] Task exited cleanly: %s (expected: no -- the store should fault)\n",
           exited_clean ? "yes" : "no");
}
#endif

/* Driver task verification:
 * heartbeatisotest/tm1638isotest/i2cisotest/st7735isotest/blkisotest/
 * uartisotest above, against usb_cdc's own domain shape
 * (drivers/usb_cdc.c) -- stack + text + USB_DPRAM_BASE + USB_BASE + the
 * combined g_usb_region state, the MEM_DOMAIN_MAX_REGIONS cap with zero
 * headroom left. Not gated on a CONFIG_ENABLE_* flag: usb_cdc is always
 * built for RP2350, same as uart. */
extern bool usb_cdc_isolation_test(uintptr_t *out_canary, bool *out_exited_clean);

#if CONFIG_DEV
static void cmd_usb_isolation_test(void) {
    if (!mem_domain_enforced()) {
        printk("[UsbIso] NOTE: this build cannot enforce domains; the write below is EXPECTED to succeed.\n");
    }
    uintptr_t canary = 0;
    bool exited_clean = true;
    bool entered = usb_cdc_isolation_test(&canary, &exited_clean);
    if (!entered) {
        printk("[UsbIso] INCONCLUSIVE -- the task never entered U-mode; "
               "the canary was never at risk.\n");
        return;
    }
    printk("[UsbIso] Canary after: 0x%lx -- %s\n", (unsigned long)canary,
           canary == 0xC0FFEE ? "ISOLATED (kernel memory untouched)"
                              : "BREACHED (task wrote kernel memory)");
    printk("[UsbIso] Task exited cleanly: %s (expected: no -- the store should fault)\n",
           exited_clean ? "yes" : "no");
}
#endif
#endif

/* B6: preemption, tested by something that cannot work without it.
 *
 * The spinner never yields. The waiter never yields either. Under cooperative
 * scheduling whichever starts first runs to completion and the other never
 * advances -- so if the flag is ever observed set, a timer interrupt must have
 * switched tasks at an arbitrary instruction. That is the whole claim, and it
 * is not something a passing "tasks interleave" test could already cover:
 * taskdemo's tasks yield explicitly.
 *
 * Both loops are bounded, so a failure reports rather than wedging the
 * machine and taking every later test down with it. */
static volatile uint32_t g_preempt_flag;   /* accepted: a selftest's handshake flag */

#if CONFIG_DEV
static void preempt_spinner(void *arg) {
    (void)arg;
    for (volatile uint32_t i = 0; i < 300000u; i++) { /* no yield, on purpose */ }
    g_preempt_flag = 1;
}
#endif

#if CONFIG_DEV
static void cmd_preempttest(void) {
    if (!ticker_enabled()) {
        cprintf("[Preempt] No preemption timer on this build -- cannot test.\n");
        return;
    }
    g_preempt_flag = 0;
    uint64_t t0 = ticker_ticks();

    if (task_create("spinner", preempt_spinner, NULL) < 0) {
        cprintf("[Preempt] Could not create the spinner task\n");
        return;
    }

    /* Deliberately no sched_yield() in this loop. */
    volatile uint64_t spins = 0;
    while (!g_preempt_flag && spins < 400000000ULL) spins++;

    uint64_t ticks = ticker_ticks() - t0;
    cprintf("[Preempt] ticks=%lu flag=%u -- %s\n",
            (unsigned long)ticks, (unsigned)g_preempt_flag,
            g_preempt_flag ? "PREEMPTED (a task ran without anyone yielding)"
                           : "NOT PREEMPTED");
}
#endif

/* Proves next_runnable() picks by
 * priority tier, not merely by ring position. Four never-yielding hogs are
 * created first specifically to sit in the ring between the boot task and
 * "urgent" -- under the old plain round-robin, urgent would have to wait its
 * turn behind however many hogs came first; under tier-aware selection its
 * TASK_PRIO_INTERRUPT must win the very next reschedule regardless of how
 * many NORMAL-tier tasks are ahead of it. Both hog and urgent loops are
 * bounded, same reason as preempttest's: a failure reports rather than
 * wedging the machine.
 *
 * g_urgent_ran is uint32_t, not bool -- found the hard way while building
 * this test. A `volatile bool` flag set by urgent and polled by a
 * non-yielding busy-wait in the boot task was not reliably observed as
 * updated after the boot task was preempted mid-spin and later resumed:
 * the task genuinely ran (visible in the log) and the flag was genuinely
 * set, but the resumed spin loop kept spinning to its full bound as though
 * it never had been. Switching only the flag's type to `uint32_t` --
 * nothing else, verified by isolating every other variable one at a time --
 * made it reliable. preempttest's own g_preempt_flag already happened to be
 * uint32_t, which is presumably why B6 never hit this. Not chased to a root
 * cause in the toolchain; recorded as a real constraint instead of
 * papered over: a volatile flag polled across a preemption boundary in this
 * tree should be word-sized, not bool. */
/* accepted: a selftest's handshake flags. */
static volatile uint32_t g_urgent_ran;
static volatile uint64_t g_urgent_woken_tick;

#if CONFIG_DEV
static void priotest_hog_body(void *arg) {
    (void)arg;
    /* No yield, on purpose -- these exist purely to occupy ring slots a
     * plain round-robin would have to cycle through, and must still be
     * READY (not already exited) at the moment urgent is unblocked, or this
     * test would pass without ever actually exercising the tie-break it
     * claims to. Bounded so they don't outlive the command by much and
     * dilute round-robin for whatever runs next. */
    for (volatile uint32_t i = 0; i < 20000000u; i++) { }
}
#endif

#if CONFIG_DEV
static void priotest_urgent_body(void *arg) {
    (void)arg;
    task_block(); /* parks until cmd_priotest() unblocks it below */
    g_urgent_woken_tick = ticker_ticks();
    g_urgent_ran = 1;
}
#endif

#if CONFIG_DEV
static void cmd_priotest(void) {
    if (!ticker_enabled()) {
        cprintf("[PrioTest] No preemption timer on this build -- cannot test.\n");
        return;
    }

    for (int i = 0; i < 4; i++) {
        if (task_create("hog", priotest_hog_body, NULL) < 0) {
            cprintf("[PrioTest] Could not create hog tasks\n");
            return;
        }
    }

    int urgent = task_create("urgent", priotest_urgent_body, NULL);
    if (urgent < 0 || task_set_priority(urgent, TASK_PRIO_INTERRUPT) < 0) {
        cprintf("[PrioTest] Could not create/prioritize the urgent task\n");
        return;
    }

    /* Let urgent actually reach its task_block() -- it must be BLOCKED, not
     * merely READY, before task_unblock() below means anything. Urgent's
     * TASK_PRIO_INTERRUPT wins it the very first of these yields regardless
     * of the hogs, so a handful is generous margin, not a real wait. */
    for (int i = 0; i < 8; i++) sched_yield();

    g_urgent_ran = 0;
    uint64_t before = ticker_ticks();
    task_unblock(urgent);

    /* Deliberately no sched_yield() here: the hogs never yield either, so
     * only the preemption timer -- and now, which tier it picks -- can give
     * urgent a chance to run. */
    volatile uint64_t spins = 0;
    while (!g_urgent_ran && spins < 400000000ULL) spins++;

    uint64_t ticks_to_run = g_urgent_ran ? (g_urgent_woken_tick - before) : 0;
    cprintf("[PrioTest] ran=%u ticks_to_run=%lu -- %s\n",
            (unsigned)g_urgent_ran, (unsigned long)ticks_to_run,
            (g_urgent_ran && ticks_to_run <= 2) ? "BOUNDED (priority won)"
                                                : "NOT BOUNDED");
}
#endif

/* Priority test:
 * ever proves one TASK_PRIO_INTERRUPT task against a field of NORMAL-tier
 * hogs -- it says nothing about what happens when *two* INTERRUPT-tier
 * tasks are both genuinely busy at once, which driver-task
 * conversions are about to make a real, not hypothetical, situation (more
 * than one driver task plausibly wants this tier). That case has never
 * actually been exercised: `uart` is the only TASK_PRIO_INTERRUPT task
 * that has ever existed in this tree.
 *
 * Same self-measurement idea user/progs/uspin.c uses (read the tick
 * counter, spin with no yields and no syscalls, read it again), run by two
 * same-tier tasks concurrently instead of one task measuring itself in
 * isolation. Deliberately does NOT add any bookkeeping to kernel/sched.c
 * to measure this -- the whole point is to find out whether the tiers
 * already built are sufficient using only what a task can observe about
 * itself, not to build new scheduler introspection for the occasion. If
 * next_runnable()'s plain round-robin tie-break shares the CPU between two
 * equal-tier ready tasks the way it is supposed to, both should finish
 * their equal, fixed amount of work at close to the same tick -- each
 * effectively getting about half of it, interleaved. If one task-table
 * slot is favoured over the other (the specific failure shape table
 * position bias took before, when a repeatedly-reused server task's own
 * index was the scan-start -- see kernel/sched.c's next_runnable()
 * comment), the favoured task finishes quickly while the other is starved
 * until it, which shows up as a large gap between the two finish ticks
 * instead of a small one. */
/* accepted: per-task slots of a selftest, read when both are done. */
static volatile uint32_t g_stress_done[2];
static volatile uint64_t g_stress_finish_tick[2];

/* Same order of magnitude as uspin.c's SPIN_ITERATIONS, not copied
 * verbatim: this runs in kernel mode (no syscall trap overhead at all,
 * unlike a U-mode program) and must comfortably span dozens of ticks even
 * when *sharing* the CPU with an equally-busy sibling, not just when
 * running alone -- calibrated on QEMU, see cmd_priostress()'s own
 * completion notes for measured values before trusting this margin on
 * real RP2350 hardware too. */
#define PRIOSTRESS_ITERATIONS 150000000L

static volatile long g_stress_sink[2]; /* accepted: per-task: keeps the optimizer from eliminating the loop below without sharing a write target between the two concurrently-running tasks */

#if CONFIG_DEV
static void priostress_body(void *arg) {
    int id = (int)(intptr_t)arg;
    /* Overwrite, not accumulate: `long` is 32 bits on rv32, and summing i
     * across PRIOSTRESS_ITERATIONS iterations overflows it almost
     * immediately -- UBSan caught this as a real fault (signed integer
     * addition overflow) the first time this ran on rv32. Only a volatile
     * write is actually needed to keep the optimizer from eliminating the
     * loop; the value itself was never meaningful. */
    for (long i = 0; i < PRIOSTRESS_ITERATIONS; i++) g_stress_sink[id] = i;
    g_stress_finish_tick[id] = ticker_ticks();
    g_stress_done[id] = 1;
}
#endif

#if CONFIG_DEV
static void cmd_priostress(void) {
    if (!ticker_enabled()) {
        cprintf("[PrioStress] No preemption timer on this build -- cannot test.\n");
        return;
    }

    g_stress_done[0] = 0;
    g_stress_done[1] = 0;
    g_stress_finish_tick[0] = 0;
    g_stress_finish_tick[1] = 0;

    int a = task_create("stressA", priostress_body, (void *)(intptr_t)0);
    int b = task_create("stressB", priostress_body, (void *)(intptr_t)1);
    if (a < 0 || b < 0 ||
        task_set_priority(a, TASK_PRIO_INTERRUPT) < 0 ||
        task_set_priority(b, TASK_PRIO_INTERRUPT) < 0) {
        cprintf("[PrioStress] Could not create/prioritize both stress tasks\n");
        return;
    }

    uint64_t start = ticker_ticks();

    /* Bounded the same way preempttest/priotest are: a failure reports
     * rather than wedging the machine. Generous relative to either task's
     * own expected duration -- this is a safety cap on the *test*, not
     * part of the fairness measurement itself, which is the tick gap
     * computed below. */
    for (int i = 0; i < 20000 &&
                    (sched_task_state(a) != TASK_DEAD || sched_task_state(b) != TASK_DEAD);
         i++) {
        sched_yield();
    }

    uint64_t total_a = g_stress_done[0] ? g_stress_finish_tick[0] - start : 0;
    uint64_t total_b = g_stress_done[1] ? g_stress_finish_tick[1] - start : 0;
    uint64_t lo = total_a < total_b ? total_a : total_b;
    uint64_t hi = total_a < total_b ? total_b : total_a;
    /* Fair sharing: both finish within a small factor of each other (some
     * skew is expected -- they don't start in exactly the same tick, and
     * ties still resolve by scan order). One task starved until the other
     * finishes looks like hi ~= 2*lo (the starved task waits out ~all of
     * the other's run, then does its own on top) -- comfortably outside
     * this bound. */
    bool fair = g_stress_done[0] && g_stress_done[1] && lo > 0 && hi <= lo + lo / 2;
    cprintf("[PrioStress] done=%u,%u total_ticks=%lu,%lu -- %s\n",
            (unsigned)g_stress_done[0], (unsigned)g_stress_done[1],
            (unsigned long)total_a, (unsigned long)total_b,
            fair ? "FAIR (both same-tier tasks shared the CPU)"
                 : "UNFAIR (one task-table slot starved the other)");
}
#endif

#if CONFIG_DEV
static void cmd_taskdemo(void) {
    uint32_t before_total = 0, before_free = 0;
    palloc_stats(&before_total, &before_free);

    int a = task_create("demoA", taskdemo_body, (void *)"A");
    int b = task_create("demoB", taskdemo_body, (void *)"B");
    if (a < 0 || b < 0) {
        printk("[TaskDemo] Could not create both tasks\n");
        return;
    }

    /* Drive the demo from this (the boot) task by yielding until both have
     * actually exited, not for a fixed guessed number of turns -- a fixed
     * count assumes every yield from here hands off directly to demoA/demoB,
     * which round-robin among other READY tasks (p9srv above all) does not
     * guarantee. With a fixed count, "Done" could fire while both tasks were
     * still alive and mid-exchange, reporting pages still legitimately in
     * use by their live stacks as though they'd leaked. A safety cap still
     * bounds this -- if task creation somehow left one of them permanently
     * unschedulable, this must not hang the shell. */
    for (int spin = 0;
         spin < 10000 &&
         (sched_task_state(a) != TASK_DEAD || sched_task_state(b) != TASK_DEAD);
         spin++) {
        sched_yield();
    }

    uint32_t after_total = 0, after_free = 0;
    palloc_stats(&after_total, &after_free);
    printk("[TaskDemo] Done. Heap pages free before=%u after=%u\n",
           before_free, after_free);
}
#endif

#if CONFIG_DEV
/* Proves task_create_sized() works
 * at a stack size other than TASK_STACK_PAGES, and that palloc_free() is
 * called for exactly the number of pages that were actually allocated (not
 * TASK_STACK_PAGES, which sched.c's task_exit()/sched_reap() path used to be
 * able to assume back when every task had the same size). One page is
 * enough for this body -- one printk/sched_yield frame, nothing recursive. */
static void sizedtaskdemo_body(void *arg) {
    (void)arg;
    printk("[SizedTaskDemo] Running on a 1-page stack\n");
    sched_yield();
}
#endif

#if CONFIG_DEV
static void cmd_sizedtaskdemo(void) {
    uint32_t before_total = 0, before_free = 0;
    palloc_stats(&before_total, &before_free);

    int pid = task_create_sized("sized1", sizedtaskdemo_body, NULL, 1);
    if (pid < 0) {
        printk("[SizedTaskDemo] Could not create the task\n");
        return;
    }

    /* Drive it to completion the same way cmd_taskdemo() does -- see that
     * function's comment for why this polls sched_task_state() rather than
     * spinning a fixed count of yields. before_free/after_free matching
     * (asserted by tests/runner.py) is the actual proof that a non-default
     * page count was both allocated and freed correctly -- a leak here
     * would show up as a page short on the "after" count. */
    for (int spin = 0; spin < 10000 && sched_task_state(pid) != TASK_DEAD; spin++) {
        sched_yield();
    }

    uint32_t after_total = 0, after_free = 0;
    palloc_stats(&after_total, &after_free);
    printk("[SizedTaskDemo] Done. Heap pages free before=%u after=%u\n",
           before_free, after_free);
}
#endif

#if CONFIG_DEV
/* Exercises balloc_alloc()/
 * balloc_free() -- rounding to the next power of two, self-alignment to
 * that size (Rule 6: this is what makes a block usable as a PMP region
 * later), and coalescing all the way back to one arena-sized free block
 * after a mixed-size churn. A leftover fragment at the end would mean
 * split or merge lost track of a block somewhere in the run. */
static void cmd_ballocdemo(void) {
    uint32_t arena_bytes = 0, free_before = 0;
    balloc_stats(&arena_bytes, &free_before);

    void *a = balloc_alloc(33);   /* rounds up to 64 B */
    void *b = balloc_alloc(65);   /* rounds up to 128 B */
    void *c = balloc_alloc(1025); /* rounds up to 2048 B */
    if (!a || !b || !c) {
        printk("[BAllocDemo] Allocation failed\n");
        return;
    }
    bool aligned = ((uintptr_t)a % 64) == 0 &&
                  ((uintptr_t)b % 128) == 0 &&
                  ((uintptr_t)c % 2048) == 0;
    printk("[BAllocDemo] Rounding/alignment: %s\n", aligned ? "OK" : "FAIL");

    balloc_free(a);
    balloc_free(b);
    balloc_free(c);

    /* Churn: repeatedly allocate and free a mix of sizes across a fixed set
     * of slots, so split and merge are stressed together rather than one
     * pair at a time. */
    static const uint32_t sizes[8] = {32, 96, 200, 500, 1500, 4000, 100, 60};
    void *slots[8] = {0};
    for (int round = 0; round < 50; round++) {
        for (int i = 0; i < 8; i++) {
            if (slots[i]) {
                balloc_free(slots[i]);
                slots[i] = NULL;
            } else {
                slots[i] = balloc_alloc(sizes[(i + round) % 8]);
            }
        }
    }
    for (int i = 0; i < 8; i++) {
        if (slots[i]) { balloc_free(slots[i]); slots[i] = NULL; }
    }

    uint32_t free_after = 0;
    balloc_stats(NULL, &free_after);
    printk("[BAllocDemo] Done. After churn: largest=%u before=%u arena=%u\n",
           free_after, free_before, arena_bytes);
}
#endif

/* 37.5b: `e` evaluates and stays (kernel/editor.c). What the evaluation
 * prints is captured rather than drawn over the text, and the status line
 * gets one line of it: the error the Lisp engine logged, if any, else the
 * value, and the last line the program printed. */

/* The last non-empty line of s[0..n), without escape sequences or controls. */
static uint32_t last_line(const char *s, uint32_t n, char *o, uint32_t cap) {
    uint32_t a = n;
    while (a > 0 && (s[a - 1u] == '\n' || s[a - 1u] == '\r' || s[a - 1u] == ' ')) a--;
    uint32_t end = a;
    while (a > 0 && s[a - 1u] != '\n') a--;
    uint32_t k = 0;
    for (uint32_t i = a; i < end && k + 1u < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x1bu) {                               /* ESC [ ... final */
            if (i + 1u < end && s[i + 1u] == '[') {
                i += 2u;
                while (i < end && !((unsigned char)s[i] >= 0x40u && (unsigned char)s[i] <= 0x7eu)) i++;
            }
            continue;
        }
        if (c < 0x20u) continue;
        o[k++] = (char)c;
    }
    o[k] = '\0';
    return k;
}

static void shell_editor_eval(const char *src, char *msg, uint32_t cap) {
    scratch_t sc;
    if (!scratch_acquire(&sc, 1024)) {
        ksnprintf(msg, cap, "No memory to evaluate");
        return;
    }
    char *printed = (char *)sc.base, *val = printed + 256, *logged = val + 128, *line = logged + 512;
    uint64_t k0 = klog_total();
    lisp_lock();
    console_capture(printed, 256);
    lisp_val_t *res = lisp_eval_string(src);
    uint32_t pn = console_capture_end();
    console_capture(val, 127);
    lisp_print(res);
    uint32_t vn = console_capture_end();
    lisp_unlock();
    val[vn] = '\0';
    lisp_gc_safepoint();

    uint64_t k1 = klog_total(), from = k1 - k0 > 512u ? k1 - 512u : k0;
    uint32_t ln = from < k1 ? klog_read(from, logged, (uint32_t)(k1 - from)) : 0;
    const char *err = NULL;
    for (uint32_t i = 0; i + 5u <= ln; i++)
        if (memcmp(logged + i, "rror", 4) == 0) err = logged + i;
    /* The evaluator's one error that is printed rather than logged. */
    const char *unbound = NULL;
    for (uint32_t i = 0; i + 14u <= pn; i++)
        if (memcmp(printed + i, "Unbound symbol", 14) == 0) unbound = printed + i;
    if (unbound) {
        uint32_t e = (uint32_t)(unbound - printed), k = 0;
        while (e < pn && printed[e] != '\n' && k + 1u < 96u) line[k++] = printed[e++];
        line[k] = '\0';
        ksnprintf(msg, cap, "%s", line);
    } else if (err) {
        uint32_t e = (uint32_t)(err - logged);
        while (e < ln && logged[e] != '\n') e++;
        last_line(logged, e, line, 96);
        const char *t = line;
        if (t[0] == '[' && strchr(t, ']')) t = strchr(t, ']') + 1;   /* the timestamp */
        while (*t == ' ') t++;
        ksnprintf(msg, cap, "%s", t);
    } else if (last_line(printed, pn, line, 96)) {
        ksnprintf(msg, cap, "=> %s  | %s", val, line);
    } else {
        ksnprintf(msg, cap, "=> %s", val);
    }
    scratch_release(&sc);
}

static const editor_hooks_t g_shell_editor = { shell_editor_eval };

static void cmd_vterm(const char *cmd_line) {
    const char *args = cmd_line + 5;
    while (*args == ' ') args++;

    if (*args == '\0' || strcmp(args, "list") == 0) {
        cprintf("Virtual Terminals (%d allocated):\n", vterm_count());
        cprintf("  ID  PID  Active  Title\n");
        for (int i = 0; i < (int)MAX_VTERMS; i++) {
            vterm_t *vt = vterm_get(i);
            if (vt) {
                cprintf("  %2d  %3d    %s     %s\n",
                        vt->id, vt->owner_pid,
                        vt->active ? "YES" : " no",
                        vt->title);
            }
        }
        cprintf("Current task is on vterm %d; active foreground is vterm %d.\n",
                vterm_current_id(), vterm_active_id());
        return;
    }

    if (strncmp(args, "new", 3) == 0) {
        const char *t = args + 3;
        while (*t == ' ') t++;
        int vid = shell_spawn_terminal(*t ? t : NULL);
        if (vid >= 0) {
            uint8_t req[32] = { 'N', (uint8_t)vid, 0 };   /* 0: the screen's half (D7) */
            uint32_t req_len = 3;
            if (*t) {
                while (*t && req_len < 31) req[req_len++] = (uint8_t)*t++;
                req[req_len] = '\0';
            }
            uint8_t reply[SCREEN_REPLY_LEN];
            (void)console_canvas(req, req_len, reply);
            cprintf("Spawned terminal on vterm %d\n", vid);
            vterm_set_active(vid);
        } else {
            cprintf("vterm: failed to spawn terminal\n");
        }
        return;
    }

    if (strncmp(args, "switch ", 7) == 0) {
        int id = 0;
        const char *p = args + 7;
        while (*p >= '0' && *p <= '9') {
            id = id * 10 + (*p++ - '0');
        }
        if (!vterm_get(id)) {
            cprintf("vterm switch: invalid or unallocated vterm %d\n", id);
            return;
        }
        cprintf("Switched to vterm %d\n", id);
        uint8_t req[2] = { 'V', (uint8_t)id }, reply[SCREEN_REPLY_LEN];
        (void)console_canvas(req, 2, reply);
        vterm_set_active(id);
        return;
    }

    if (strncmp(args, "close ", 6) == 0) {
        int id = 0;
        const char *p = args + 6;
        while (*p >= '0' && *p <= '9') {
            id = id * 10 + (*p++ - '0');
        }
        if (id == 0) {
            cprintf("vterm: cannot close root vterm 0\n");
            return;
        }
        vterm_destroy(id);
        cprintf("Closed vterm %d\n", id);
        return;
    }

    if (strcmp(args, "selftest") == 0 || strcmp(args, "test") == 0) {
        int fails = vterm_selftest();
        cprintf("vterm selftest: %s\n", fails == 0 ? "PASSED" : "FAILED");
        return;
    }

    cprintf("Usage: vterm [list | new [title] | switch <id> | close <id> | selftest]\n");
}

static void cmd_ribbon(const char *cmd_line) {
    const char *args = cmd_line + 6;
    while (*args == ' ') args++;
    if (strcmp(args, "selftest") == 0 || strcmp(args, "test") == 0) {
        ribbon_selftest();
        return;
    }
    if (strncmp(args, "focus ", 6) == 0) {
        int idx = args[6] - '0';
        if (idx < 0 || idx >= (int)RIBBON_MAX_WINDOWS) {
            cprintf("ribbon focus: window index 0..%u\n", RIBBON_MAX_WINDOWS - 1u);
            return;
        }
        uint8_t req[2] = { 'J', (uint8_t)idx }, reply[SCREEN_REPLY_LEN];
        if (console_canvas(req, 2, reply) && reply[0] == 0) {
            if (reply[10] != 0) console_set_active_win_type(reply[10]);
            vterm_set_active(reply[1]);
        }
        return;
    }
    if (strcmp(args, "left") == 0) {
        uint8_t req[1] = { '<' }, reply[SCREEN_REPLY_LEN];
        if (console_canvas(req, 1, reply) && reply[0] == 0) {
            if (reply[10] != 0) console_set_active_win_type(reply[10]);
            vterm_set_active(reply[1]);
        }
        return;
    }
    if (strcmp(args, "right") == 0) {
        uint8_t req[1] = { '>' }, reply[SCREEN_REPLY_LEN];
        if (console_canvas(req, 1, reply) && reply[0] == 0) {
            if (reply[10] != 0) console_set_active_win_type(reply[10]);
            vterm_set_active(reply[1]);
        }
        return;
    }
    if (strcmp(args, "move left") == 0) {
        uint8_t req[1] = { '[' }, reply[SCREEN_REPLY_LEN];
        (void)console_canvas(req, 1, reply);
        return;
    }
    if (strcmp(args, "move right") == 0) {
        uint8_t req[1] = { ']' }, reply[SCREEN_REPLY_LEN];
        (void)console_canvas(req, 1, reply);
        return;
    }
    /* Query and print ribbon status */
    /* One window per request: a reply is SCREEN_REPLY_LEN bytes. */
    uint8_t req[2] = { 'R', 0 }, reply[SCREEN_REPLY_LEN];
    if (console_canvas(req, 1, reply) && reply[0] == 0) {
        uint8_t count = reply[1];
        uint8_t active = reply[2];
        int32_t m_view = (int32_t)(reply[3] | (reply[4] << 8));
        int32_t m_target = (int32_t)(reply[5] | (reply[6] << 8));
        bool down = reply[7] == RIBBON_AXIS_Y;
        uint8_t menu_n = reply[12];
        const char *unit = down ? "rows" : "cols";
        cprintf("Ribbon Status: %d windows, active idx %d, axis %c, view %ld, target %ld%s%s\n",
                count, active, down ? 'Y' : 'X', (long)m_view, (long)m_target,
                reply[8] ? ", full screen" : "",
                (reply[9] & SCREEN_FS_REVEAL) ? " (bars revealed)" : (reply[9] & SCREEN_FS_HINT) ? " (hint)" : "");
        for (uint8_t i = 0; i < count; i++) {
            req[1] = i;
            if (!console_canvas(req, 2, reply) || reply[0] != 0) break;
            uint8_t type = reply[1], id = reply[2], cols = reply[3];
            uint8_t told = console_window_told(type, id);
            int32_t rx0 = (int32_t)(reply[4] | (reply[5] << 8));
            int32_t rx1 = (int32_t)(reply[6] | (reply[7] << 8));
            if (type == RIBBON_WIN_CANVAS)
                cprintf("  [%d] Canvas (slot %d of vterm %d, %d %s, at %ld..%ld, %s)%s\n",
                        i, id, reply[8], cols, unit, (long)rx0, (long)rx1,
                        (reply[9] == 1) ? "RGB565" : "1-bpp",
                        (i == active) ? " *" : "");
            else if (type == RIBBON_WIN_READER)
                cprintf("  [%d] Reader   (slot %d, %d %s, at %ld..%ld)%s\n",
                        i, id, cols, unit, (long)rx0, (long)rx1, (i == active) ? " *" : "");
            else if (type == RIBBON_WIN_LAUNCHER)
                cprintf("  [%d] Launcher (slot %d, %d %s, at %ld..%ld)%s\n",
                        i, id, cols, unit, (long)rx0, (long)rx1, (i == active) ? " *" : "");
            else if (ribbon_is_view(type)) {
                const view_ops_t *v = view_for_window(type);
                cprintf("  [%d] View     (%s, slot %d, %d %s, at %ld..%ld)%s\n",
                        i, v ? v->name : "unknown", id, cols, unit, (long)rx0, (long)rx1, (i == active) ? " *" : "");
            } else
                cprintf("  [%d] Term     (vterm %d, %d %s, at %ld..%ld)%s\n",
                        i, id, cols, unit, (long)rx0, (long)rx1, (i == active) ? " *" : "");
            cprintf("      told: %s, %s\n", (told & CONSOLE_WIN_FOCUSED) ? "focused" : "not focused",
                    (told & CONSOLE_WIN_VISIBLE) ? "shown" : "not shown");
            uint8_t yreq[2] = { 'Y', i }, yreply[SCREEN_REPLY_LEN];
            if (console_canvas(yreq, 2, yreply) && yreply[0] == 0 && yreply[7] > 1)
                cprintf("      stack: %u of %u, %u rows, y %d..%d\n", (unsigned)yreply[6] + 1u, (unsigned)yreply[7],
                        (unsigned)yreply[5], (int)(int16_t)(yreply[1] | (yreply[2] << 8)),
                        (int)(int16_t)(yreply[3] | (yreply[4] << 8)));
        }
        for (uint8_t i = 0; i < menu_n; i++) {
            uint8_t mreq[3] = { 'n', 3, i }, mreply[SCREEN_REPLY_LEN];
            if (!console_canvas(mreq, 3, mreply) || mreply[0] != 0) break;
            int x0 = (int)(int16_t)(mreply[4] | (mreply[5] << 8)), y0 = (int)(int16_t)(mreply[6] | (mreply[7] << 8));
            int x1 = (int)(int16_t)(mreply[8] | (mreply[9] << 8)), y1 = (int)(int16_t)(mreply[10] | (mreply[11] << 8));
            mreply[SCREEN_REPLY_LEN - 1] = 0;
            cprintf("  menu [%u] %s at %d %d size %d %d%s%s\n", (unsigned)i, (const char *)mreply + 12, x0, y0,
                    x1 - x0 + 1, y1 - y0 + 1, mreply[2] ? " (dimmed)" : "", mreply[3] ? " (ticked)" : "");
        }
        /* The menu bar's status area, what a tap opens where (77.1): its
         * runs left to right, by asking the screen at each x. */
        uint8_t zreq[3] = { 'z', 0, 0 }, zreply[SCREEN_REPLY_LEN];
        if (console_canvas(zreq, 3, zreply) && zreply[0] == 0) {
            int w = zreply[14] | (zreply[15] << 8), run_x = -1, run_hit = -1;
            cprintf("  status:");
            for (int x = w / 3; x <= w; x++) {
                int hit = -1;
                if (x < w) {
                    zreq[1] = (uint8_t)(x & 0xFF);
                    zreq[2] = (uint8_t)(x >> 8);
                    if (console_canvas(zreq, 3, zreply) && zreply[0] == 0 && zreply[12]) hit = zreply[13];
                }
                if (hit == run_hit) continue;
                if (run_hit >= 0)
                    cprintf(" %s %d..%d",
                            run_hit == SCREEN_STATUS_HIT_SD ? "sd" : run_hit == SCREEN_STATUS_HIT_WIFI ? "wifi"
                            : run_hit == SCREEN_STATUS_HIT_P9 ? "p9" : run_hit == SCREEN_STATUS_HIT_BATTERY ? "battery"
                            : "settings",
                            run_x, x - 1);
                run_hit = hit;
                run_x = x;
            }
            cprintf("\n");
        }
        return;
    }
    cprintf("Usage: ribbon [list | focus <idx> | left | right | move left | move right | selftest]\n");
}

#if defined(LCDTERM_PRESENT) || CONFIG_DEV
/* `ms`: a mouse's reports, injected through console_pointer() and
 * console_wheel() as a driver makes them -- so pointer input is tested on
 * every panel without a mouse. On the VisionFive 2 through its cursor, which
 * draws itself and calls the same. */
/* accepted: the injected pointer's last point and buttons; two shells
 * injecting at once interleave their points, as two mice would. */
static int     s_ms_x, s_ms_y;
static uint8_t s_ms_buttons;

static void ms_report(int x, int y, uint8_t buttons) {
    s_ms_x = x;
    s_ms_y = y;
    s_ms_buttons = buttons;
    console_pointer(x, y, buttons);
    task_sleep_ms(20);                                   /* a report interval: the input path takes each */
}

/* The next integer of *p (an optional '-'); false when there is none. */
static bool ms_int(const char **p, int *out) {
    const char *q = *p;
    while (*q == ' ') q++;
    int sign = 1, v = 0;
    if (*q == '-') { sign = -1; q++; }
    if (*q < '0' || *q > '9') return false;
    while (*q >= '0' && *q <= '9') v = v * 10 + (*q++ - '0');
    *out = sign * v;
    *p = q;
    return true;
}

static void cmd_ms(const char *args) {
    while (*args == ' ') args++;
    int x0, y0, x1, y1;
    const char *p;
    if (*args == '\0') {
        cprintf("ms: pointer at %d, %d, buttons 0x%x\n", s_ms_x, s_ms_y, (unsigned)s_ms_buttons);
    } else if (strncmp(args, "move", 4) == 0 && (p = args + 4, ms_int(&p, &x0) && ms_int(&p, &y0))) {
        ms_report(x0, y0, s_ms_buttons);
        cprintf("ms: moved to %d, %d\n", x0, y0);
    } else if (strncmp(args, "click", 5) == 0) {
        p = args + 5;
        x0 = s_ms_x;
        y0 = s_ms_y;
        if (ms_int(&p, &x0) && !ms_int(&p, &y0)) { cprintf("ms click: X and Y\n"); return; }
        while (*p == ' ') p++;
        uint8_t b = strcmp(p, "right") == 0 ? WIN_BUTTON_RIGHT : strcmp(p, "middle") == 0 ? WIN_BUTTON_MIDDLE : WIN_BUTTON_LEFT;
        ms_report(x0, y0, 0);
        ms_report(x0, y0, b);
        task_sleep_ms(30);
        ms_report(x0, y0, 0);
        cprintf("ms: %s click at %d, %d\n", b == WIN_BUTTON_RIGHT ? "right" : b == WIN_BUTTON_MIDDLE ? "middle" : "left", x0, y0);
    } else if (strncmp(args, "drag", 4) == 0 &&
               (p = args + 4, ms_int(&p, &x0) && ms_int(&p, &y0) && ms_int(&p, &x1) && ms_int(&p, &y1))) {
        ms_report(x0, y0, 0);
        ms_report(x0, y0, WIN_BUTTON_LEFT);
        int dx = x1 - x0, dy = y1 - y0, ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
        int steps = (ax > ay ? ax : ay) / 8 + 1;         /* 8 px a report */
        for (int i = 1; i <= steps; i++) ms_report(x0 + dx * i / steps, y0 + dy * i / steps, WIN_BUTTON_LEFT);
        ms_report(x1, y1, 0);
        cprintf("ms: dragged %d, %d to %d, %d\n", x0, y0, x1, y1);
    } else if (strncmp(args, "wheel", 5) == 0 && (p = args + 5, ms_int(&p, &y0))) {
        x0 = 0;
        (void)ms_int(&p, &x0);
        console_wheel(x0, y0);
        cprintf("ms: wheel %d, %d\n", x0, y0);
    } else {
        cprintf("Usage: ms [move X Y | click [X Y] [right|middle] | drag X0 Y0 X1 Y1 | wheel DY [DX]]\n");
    }
}
#endif

#if defined(LISPUI_PRESENT)
/* `key NAME|TEXT ...`: keys for the focused view, as a local keyboard sends
 * them -- for QEMU and boards with none. A name (tab, enter, esc, space, bs,
 * del, left, right, up, down, home, end, pgup, pgdn), with any of the
 * prefixes shift- ctrl- alt- cmd-; anything else is typed character by
 * character ("a b" with its space). */
static void cmd_key(const char *args) {
    static const struct { const char *name; uint32_t key; } k_names[] = {
        { "tab", '\t' }, { "enter", '\r' }, { "esc", 0x1b }, { "space", ' ' }, { "bs", 0x7f },
        { "del", KEY_DELETE }, { "left", KEY_LEFT }, { "right", KEY_RIGHT }, { "up", KEY_UP },
        { "down", KEY_DOWN }, { "home", KEY_HOME }, { "end", KEY_END }, { "pgup", KEY_PGUP }, { "pgdn", KEY_PGDN },
    };
    unsigned sent = 0;
    const char *p = args;
    for (;;) {
        while (*p == ' ') p++;
        if (!*p) break;
        char tok[64];
        unsigned n = 0;
        if (*p == '"') {
            p++;
            while (*p && *p != '"' && n + 1 < sizeof tok) tok[n++] = *p++;
            if (*p == '"') p++;
            tok[n] = '\0';
            for (unsigned i = 0; i < n; i++) sent += console_view_key((uint8_t)tok[i], 0) ? 1u : 0u;
            continue;
        }
        while (*p && *p != ' ' && n + 1 < sizeof tok) tok[n++] = *p++;
        tok[n] = '\0';
        const char *name = tok;
        uint8_t mods = 0;
        for (bool more = true; more;) {
            more = false;
            if (strncmp(name, "shift-", 6) == 0) { mods |= KMOD_SHIFT; name += 6; more = true; }
            else if (strncmp(name, "ctrl-", 5) == 0) { mods |= KMOD_CTRL; name += 5; more = true; }
            else if (strncmp(name, "alt-", 4) == 0) { mods |= KMOD_ALT; name += 4; more = true; }
            else if (strncmp(name, "cmd-", 4) == 0) { mods |= KMOD_SUPER; name += 4; more = true; }
        }
        uint32_t key = 0;
        for (unsigned i = 0; i < sizeof k_names / sizeof k_names[0]; i++)
            if (strcmp(name, k_names[i].name) == 0) key = k_names[i].key;
        if (key) {
            sent += console_view_key(key, mods) ? 1u : 0u;
        } else if (name[0] && !name[1]) {
            sent += console_view_key((uint8_t)name[0], mods) ? 1u : 0u;
        } else {
            for (const char *c = name; *c; c++) sent += console_view_key((uint8_t)*c, mods) ? 1u : 0u;
        }
    }
    if (sent == 0) cprintf("key: no view has the focus (or nothing to send)\n");
    else cprintf("key: %u sent\n", sent);
}
#endif

#if defined(LCDTERM_PRESENT) || CONFIG_DEV
/* `cursor [show | hide | speed PCT]`: the mouse cursor every screen draws --
 * where it is and whether it shows; shown or hidden now (a mouse's motion
 * or a finger change that again); the pointer speed (input.pointer_speed). */
static void cmd_cursor(const char *args) {
    while (*args == ' ') args++;
    int x = 0, y = 0;
    if (strcmp(args, "show") == 0) {
        console_pointer_show();
    } else if (strcmp(args, "hide") == 0) {
        console_pointer_hide();
    } else if (strncmp(args, "speed", 5) == 0) {
        const char *p = args + 5;
        int pct = 0;
        if (!ms_int(&p, &pct) || !settings_set("input.pointer_speed", pct)) {
            const setting_def_t *d = settings_find("input.pointer_speed");
            cprintf("cursor speed: a percentage, %d..%d\n", d ? d->min : 25, d ? d->max : 400);
            return;
        }
    } else if (*args && strcmp(args, "status") != 0) {
        cprintf("Usage: cursor [show | hide | speed PCT]\n");
        return;
    }
    bool shown = console_pointer_shown(&x, &y);
    cprintf("cursor: at %d, %d, %s; speed %d%%; %s\n", x, y, shown ? "shown" : "hidden",
            settings_get("input.pointer_speed"),
            (console_input_mode() & WIN_INPUT_POINTER) ? "a mouse attached" : "no mouse");
}
#endif

static void cmd_canvas(const char *cmd_line) {
    const char *args = cmd_line + 6;
    while (*args == ' ' || *args == '\t') args++;
    if (*args == '\0') {
        cprintf("Usage: canvas [list | open <name> [--rgb565] | attach <name> | close [name] | clear [name] | split | half | wide | narrow | full]\n");
        return;
    }

    if (strcmp(args, "list") == 0) {
        /* List ribbon windows and detail all canvases */
        uint8_t rreq[2] = { 'R', 0 }, rreply[SCREEN_REPLY_LEN];
        if (console_canvas(rreq, 1, rreply) && rreply[0] == 0) {
            uint8_t count = rreply[1];
            uint8_t active = rreply[2];
            cprintf("Canvases on Ribbon:\n");
            int c_found = 0;
            for (uint8_t i = 0; i < count; i++) {
                rreq[1] = i;
                if (!console_canvas(rreq, 2, rreply) || rreply[0] != 0) break;
                if (rreply[1] == 2 /* RIBBON_WIN_CANVAS */) {
                    uint8_t cid = rreply[2], cols = rreply[3];
                    uint8_t fmt = rreply[9];
                    rreply[SCREEN_REPLY_LEN - 1] = 0;
                    cprintf("  [%d] Canvas slot %d \"%s\" (%d cols, %s)%s\n",
                            i, cid, (const char *)rreply + 12, cols,
                            (fmt == 1 /* CANVAS_FMT_RGB565 */) ? "RGB565 color" : "1-bpp mono",
                            (i == active) ? " (focused)" : "");
                    c_found++;
                }
            }
            if (c_found == 0) cprintf("  (no canvas windows open)\n");
            return;
        }
        cprintf("canvas list: no screen available\n");
        return;
    }

    if (strncmp(args, "open ", 5) == 0) {
        const char *name = args + 5;
        while (*name == ' ' || *name == '\t') name++;
        if (!*name) {
            cprintf("Usage: canvas open <name> [--rgb565]\n");
            return;
        }
        char name_buf[SCREEN_CTITLE_MAX];
        uint32_t nl = 0;
        while (name[nl] && name[nl] != ' ' && name[nl] != '\t' && nl + 1 < sizeof(name_buf)) {
            name_buf[nl] = name[nl];
            nl++;
        }
        name_buf[nl] = '\0';

        const char *extra = name + nl;
        while (*extra == ' ' || *extra == '\t') extra++;
        bool rgb565 = false;
        if (strcmp(extra, "--rgb565") == 0 || strcmp(extra, "--color") == 0) {
            rgb565 = true;
        }

        uint8_t req[SCREEN_CTITLE_MAX + 3];
        req[0] = 'L';
        req[1] = SCREEN_LAYOUT_SPLIT_HALF | (rgb565 ? 0x80u : 0);
        memcpy(req + 2, name_buf, nl + 1);
        uint8_t reply[SCREEN_REPLY_LEN];
        if (console_canvas(req, 3 + nl, reply) && reply[0] == 0) {
            cprintf("canvas: opened/attached '%s'%s\n", name_buf, rgb565 ? " (RGB565)" : "");
        } else {
            cprintf("canvas: failed to open '%s'\n", name_buf);
        }
        return;
    }

    if (strncmp(args, "attach ", 7) == 0) {
        const char *name = args + 7;
        while (*name == ' ' || *name == '\t') name++;
        if (!*name) {
            cprintf("Usage: canvas attach <name>\n");
            return;
        }
        char name_buf[SCREEN_CTITLE_MAX];
        uint32_t nl = 0;
        while (name[nl] && name[nl] != ' ' && nl + 1 < sizeof(name_buf)) {
            name_buf[nl] = name[nl];
            nl++;
        }
        name_buf[nl] = '\0';

        uint8_t req[SCREEN_CTITLE_MAX + 3];
        req[0] = 'L';
        req[1] = SCREEN_LAYOUT_SPLIT_HALF;
        memcpy(req + 2, name_buf, nl + 1);
        uint8_t reply[SCREEN_REPLY_LEN];
        if (console_canvas(req, 3 + nl, reply) && reply[0] == 0) {
            cprintf("canvas: attached to '%s'\n", name_buf);
        } else {
            cprintf("canvas: failed to attach to '%s'\n", name_buf);
        }
        return;
    }

    if (strcmp(args, "close") == 0 || strncmp(args, "close ", 6) == 0) {
        const char *name = (args[5] == ' ') ? args + 6 : NULL;
        if (name) while (*name == ' ' || *name == '\t') name++;
        uint8_t req[SCREEN_CTITLE_MAX + 3];
        req[0] = 'L';
        req[1] = SCREEN_LAYOUT_TEXT;
        uint32_t req_len = 2;
        if (name && *name) {
            uint32_t nl = 0;
            while (name[nl] && name[nl] != ' ' && nl + 1 < SCREEN_CTITLE_MAX) {
                req[2 + nl] = (uint8_t)name[nl];
                nl++;
            }
            req[2 + nl] = '\0';
            req_len = 3 + nl;
        }
        uint8_t reply[SCREEN_REPLY_LEN];
        if (console_canvas(req, req_len, reply) && reply[0] == 0) {
            cprintf("canvas: closed\n");
        } else {
            cprintf("canvas: close failed\n");
        }
        return;
    }

    if (strcmp(args, "clear") == 0 || strncmp(args, "clear ", 6) == 0) {
        uint8_t req[3] = { 'F', 0, 0 }, reply[SCREEN_REPLY_LEN];
        if (console_canvas(req, sizeof(req), reply) && reply[0] == 0) {
            cprintf("canvas: cleared\n");
        } else {
            cprintf("canvas: clear failed\n");
        }
        return;
    }

    uint8_t layout = SCREEN_LAYOUT_TEXT;
    if (strcmp(args, "split") == 0 || strcmp(args, "half") == 0) {
        layout = SCREEN_LAYOUT_SPLIT_HALF;
    } else if (strcmp(args, "wide") == 0) {
        layout = SCREEN_LAYOUT_SPLIT_WIDE;
    } else if (strcmp(args, "narrow") == 0) {
        layout = SCREEN_LAYOUT_SPLIT_NARROW;
    } else if (strcmp(args, "full") == 0) {
        layout = SCREEN_LAYOUT_CANVAS;
    } else if (strcmp(args, "fullscreen") == 0) {
        layout = SCREEN_LAYOUT_FULLSCREEN;
    } else {
        cprintf("canvas: unknown option '%s'\n", args);
        return;
    }
    uint8_t req[2] = { 'L', layout };
    uint8_t reply[SCREEN_REPLY_LEN];
    if (console_canvas(req, 2, reply) && reply[0] == 0) {
        cprintf("canvas layout set to %s\n", args);
    } else {
        cprintf("canvas layout failed\n");
    }
}

/* One full-screen editor at a time: g_shell_editor and the editor's own
 * state are one set. guarded by: g_editor_session. */
static session_claim_t g_editor_session;

static void shell_run_editor(const char *filename) {
    if (!session_claim(&g_editor_session, "e")) return;
    (void)editor_run(filename, &g_shell_editor, NULL, 0);
    session_release(&g_editor_session);
}

/* --- commands an agent may not run -------------------------------------------
 * Run through shell_exec_untrusted() (kernel/ea.c's tool calls), these refuse:
 * they change keys, identity or network configuration, write arbitrary memory
 * or install firmware. See kernel/include/kernel/privilege.h. */
static const char *const g_privileged[] = {
    "httpd", "identity", "mqttcfg", "netcfg", "otakey", "p9key", "peers", "poke", "script", "sdio", "setup", "tls", "wlan",
};

static bool privileged_cmd_refused(const char *cmd_line) {
    if (!untrusted_active()) return false;
    for (unsigned i = 0; i < sizeof g_privileged / sizeof g_privileged[0]; i++) {
        size_t n = strlen(g_privileged[i]);
        if (strncmp(cmd_line, g_privileged[i], n) == 0 && (cmd_line[n] == '\0' || cmd_line[n] == ' '))
            return privileged_refused(g_privileged[i]);
    }
    return false;
}

#if CONFIG_DEV
/* `privselftest`: an agent's tool call cannot reach a privileged command, a
 * privileged Lisp primitive or a protected path, however spelled -- and the
 * same calls outside one still work. */
static void privilege_selftest(void) {
    int fails = 0;
#define PCHECK(c, what) do { bool ok_ = (c); cprintf("  [%s] %s\n", ok_ ? "ok" : "FAIL", what); if (!ok_) fails++; } while (0)
    char before[NODE_NAME_MAX];
    strncpy(before, node_name(), sizeof before - 1);
    before[sizeof before - 1] = 0;

    untrusted_enter();
    parse_and_eval_cmd("p9key");
    PCHECK(g_shell_last_status == 1, "untrusted: `p9key` is refused");
    parse_and_eval_cmd("version; otakey clear");
    PCHECK(g_shell_last_status == 1, "untrusted: `otakey` after `;` is refused");
    lisp_lock();
    lisp_eval_string("(net-identity \"privtest-renamed\")");
    lisp_unlock();
    PCHECK(strcmp(node_name(), before) == 0, "untrusted: (net-identity ...) does not rename the node");
    PCHECK(privileged_path_refused("/sd0/system/etc/auth/keys"), "untrusted: /sd0/system/etc/auth/keys is protected");
    PCHECK(privileged_path_refused("/FLASH0//x/../SYSTEM/./Etc/p9key"), "untrusted: /FLASH0//x/../SYSTEM/./Etc/p9key is protected");
    PCHECK(!privileged_path_refused("/ram0/notes.txt"), "untrusted: /ram0/notes.txt is not");
    PCHECK(vfs_open("/ram0/system/etc/x", VFS_O_WRITE | VFS_O_CREATE) < 0, "untrusted: creating /ram0/system/etc/x fails");
    untrusted_leave();

    PCHECK(!untrusted_active(), "the untrusted state ends with untrusted_leave()");
    PCHECK(!privileged_path_refused("/sd0/system/etc/auth/keys"), "trusted: the same path is allowed");
    lisp_lock();
    lisp_eval_string("(net-identity \"privtest-renamed\")");
    lisp_unlock();
    PCHECK(strcmp(node_name(), "privtest-renamed") == 0, "trusted: (net-identity ...) renames the node");
    (void)node_set_name(before);
#undef PCHECK
    cprintf(fails ? "PRIV_SELFTEST_FAIL (%d)\n" : "PRIV_SELFTEST_OK\n", fails);
}
#endif

void shell_exec_untrusted(const char *cmd_line) {
    if (!cmd_line) return;
    untrusted_enter();
    parse_and_eval_cmd(cmd_line);
    untrusted_leave();
}

/* `peek`/`poke`'s numbers: one hex word, `0x` optional, either case, then
 * spaces. False when the word is empty or holds anything but hex digits. */
static bool peek_hex(const char **pp, unsigned long *out) {
    const char *q = *pp;
    while (*q == ' ') q++;
    if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) q += 2;
    unsigned long v = 0;
    int digits = 0;
    for (;; q++, digits++) {
        char c = *q;
        int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0) break;
        v = v * 16u + (unsigned long)d;
    }
    if (digits == 0 || (*q && *q != ' ')) return false;
    while (*q == ' ') q++;
    *pp = q;
    *out = v;
    return true;
}

static void parse_and_eval_cmd(const char *cmd_line) {
    while (*cmd_line == ' ' || *cmd_line == '\t') cmd_line++;
    if (*cmd_line == '\0') return;

    if (!g_pipe_in && cmd_line[0] != '(' && has_unquoted_seq(cmd_line)) {
        execute_command_sequence(cmd_line);
        return;
    }

    if (!g_pipe_in && cmd_line[0] != '(' && has_unquoted_pipe(cmd_line)) {
        execute_pipeline(cmd_line);
        return;
    }

    g_shell_last_status = 0;

    if (privileged_cmd_refused(cmd_line)) {
        g_shell_last_status = 1;
        return;
    }

    if (strcmp(cmd_line, "help") == 0) {
        cmd_help(NULL);
        return;
    } else if (strncmp(cmd_line, "help ", 5) == 0) {
        const char *arg = cmd_line + 5;
        while (*arg == ' ') arg++;
        cmd_help(arg);
        return;
    } else if (strcmp(cmd_line, "man") == 0) {
        cmd_help(NULL);
        return;
    } else if (strncmp(cmd_line, "man ", 4) == 0) {
        const char *arg = cmd_line + 4;
        while (*arg == ' ') arg++;
        cmd_man(arg);
        return;
    } else if (strcmp(cmd_line, "gem") == 0) {
        cmd_gem(NULL);
        return;
    } else if (strncmp(cmd_line, "gem ", 4) == 0) {
        const char *arg = cmd_line + 4;
        while (*arg == ' ') arg++;
        cmd_gem(arg);
        return;
    } else if (strcmp(cmd_line, "md") == 0) {
        cmd_md(NULL);
        return;
    } else if (strncmp(cmd_line, "md ", 3) == 0) {
        const char *arg = cmd_line + 3;
        while (*arg == ' ') arg++;
        cmd_md(arg);
        return;
    } else if (strcmp(cmd_line, "reader") == 0) {
        cmd_reader(NULL);
        return;
    } else if (strncmp(cmd_line, "reader ", 7) == 0) {
        const char *arg = cmd_line + 7;
        while (*arg == ' ') arg++;
        cmd_reader(arg);
        return;
    } else if (strcmp(cmd_line, "writer") == 0) {
        cmd_writer(NULL);
        return;
    } else if (strncmp(cmd_line, "writer ", 7) == 0) {
        const char *arg = cmd_line + 7;
        while (*arg == ' ') arg++;
        cmd_writer(arg);
        return;
    } else if (strcmp(cmd_line, "open") == 0 || strncmp(cmd_line, "open ", 5) == 0) {
        cmd_open(cmd_line + 4);
        return;
    } else if (strcmp(cmd_line, "apps") == 0 || strncmp(cmd_line, "apps ", 5) == 0) {
        cmd_apps(cmd_line + 4);
        return;
    } else if (strcmp(cmd_line, "settings") == 0 || strncmp(cmd_line, "settings ", 9) == 0) {
        cmd_settings(cmd_line + 8);
        return;
    } else if (strcmp(cmd_line, "shortcuts") == 0 || strncmp(cmd_line, "shortcuts ", 10) == 0) {
        shortcuts_cmd(cmd_line + 9);
        return;
    } else if (strcmp(cmd_line, "icons") == 0 || strncmp(cmd_line, "icons ", 6) == 0) {
        cmd_icons(cmd_line + 5);
        return;
    } else if (strcmp(cmd_line, "launcher") == 0) {
        cmd_launcher(NULL);
        return;
    } else if (strncmp(cmd_line, "launcher ", 9) == 0) {
        const char *arg = cmd_line + 9;
        while (*arg == ' ') arg++;
        cmd_launcher(arg);
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "uxbench") == 0 || strncmp(cmd_line, "uxbench ", 8) == 0) {
        uxbench_cmd(cmd_line + 7);
        return;
    } else if (strcmp(cmd_line, "viewtest") == 0 || strncmp(cmd_line, "viewtest ", 9) == 0) {
        viewtest_cmd(cmd_line + 8);
        return;
    } else if (strcmp(cmd_line, "eventtest") == 0 || strncmp(cmd_line, "eventtest ", 10) == 0) {
        cmd_eventtest(cmd_line[9] ? cmd_line + 10 : "");
        return;
    } else if (strcmp(cmd_line, "closetest game") == 0) {
        cmd_closetest_game();
        return;
    } else if (strcmp(cmd_line, "closetest") == 0 || strcmp(cmd_line, "closetest done") == 0) {
        cmd_closetest(cmd_line[9] != '\0');
        return;
    } else if (strcmp(cmd_line, "uguiselftest") == 0) {
        cprintf("uguiselftest: %s\n", ugui_selftest() ? "PASS" : "FAIL");
        return;
#endif
#if CONFIG_ENABLE_CHESS
    } else if (strcmp(cmd_line, "chess") == 0) {
        cmd_chess(NULL);
        return;
    } else if (strncmp(cmd_line, "chess ", 6) == 0) {
        const char *arg = cmd_line + 6;
        while (*arg == ' ') arg++;
        cmd_chess(arg);
        return;
#endif
#if CONFIG_ENABLE_MOONBASE
    } else if (strcmp(cmd_line, "moonbase") == 0 || strncmp(cmd_line, "moonbase ", 9) == 0) {
        moonbase_run(cmd_line[8] ? cmd_line + 9 : "");
        return;
#endif
#if CONFIG_ENABLE_CERES || CONFIG_ENABLE_SCROLLER
    } else if (strcmp(cmd_line, "ceres") == 0 || strncmp(cmd_line, "ceres ", 6) == 0) {
        ceres_run(cmd_line[5] ? cmd_line + 6 : "");
        return;
    } else if (strcmp(cmd_line, "scroller") == 0 || strncmp(cmd_line, "scroller ", 9) == 0) {
        ceres_run(cmd_line[8] ? cmd_line + 9 : "");
        return;
#endif
    } else if (strcmp(cmd_line, "spartand") == 0) {
        cmd_spartand(NULL);
        return;
    } else if (strncmp(cmd_line, "spartand ", 9) == 0) {
        const char *arg = cmd_line + 9;
        while (*arg == ' ') arg++;
        cmd_spartand(arg);
        return;
    } else if (strcmp(cmd_line, "ea") == 0) {
        cmd_ea(NULL);
        return;
    } else if (strncmp(cmd_line, "ea ", 3) == 0) {
        const char *arg = cmd_line + 3;
        while (*arg == ' ') arg++;
        cmd_ea(arg);
        return;
    } else if (strcmp(cmd_line, "more") == 0) {
        cmd_more(NULL);
        return;
    } else if (strncmp(cmd_line, "more ", 5) == 0) {
        const char *arg = cmd_line + 5;
        while (*arg == ' ') arg++;
        cmd_more(arg);
        return;
    } else if (strcmp(cmd_line, "dmesg") == 0) {
        cmd_dmesg(NULL);
        return;
    } else if (strncmp(cmd_line, "dmesg ", 6) == 0) {
        const char *arg = cmd_line + 6;
        while (*arg == ' ') arg++;
        cmd_dmesg(arg);
        return;
    } else if (strcmp(cmd_line, "echo") == 0) {
        cmd_echo(NULL);
        return;
    } else if (strncmp(cmd_line, "echo ", 5) == 0) {
        const char *arg = cmd_line + 5;
        while (*arg == ' ') arg++;
        cmd_echo(arg);
        return;
    } else if (strcmp(cmd_line, "grep") == 0) {
        cmd_grep(NULL);
        return;
    } else if (strncmp(cmd_line, "grep ", 5) == 0) {
        const char *arg = cmd_line + 5;
        while (*arg == ' ') arg++;
        cmd_grep(arg);
        return;
    } else if (strcmp(cmd_line, "head") == 0) {
        cmd_head(NULL);
        return;
    } else if (strncmp(cmd_line, "head ", 5) == 0) {
        const char *arg = cmd_line + 5;
        while (*arg == ' ') arg++;
        cmd_head(arg);
        return;
    } else if (strcmp(cmd_line, "tail") == 0) {
        cmd_tail(NULL);
        return;
    } else if (strncmp(cmd_line, "tail ", 5) == 0) {
        const char *arg = cmd_line + 5;
        while (*arg == ' ') arg++;
        cmd_tail(arg);
        return;
    } else if (strcmp(cmd_line, "wc") == 0) {
        cmd_wc(NULL);
        return;
    } else if (strncmp(cmd_line, "wc ", 3) == 0) {
        const char *arg = cmd_line + 3;
        while (*arg == ' ') arg++;
        cmd_wc(arg);
        return;
    } else if (strcmp(cmd_line, "find") == 0) {
        cmd_find(NULL);
        return;
    } else if (strncmp(cmd_line, "find ", 5) == 0) {
        const char *arg = cmd_line + 5;
        while (*arg == ' ') arg++;
        cmd_find(arg);
        return;
    } else if (strncmp(cmd_line, "time ", 5) == 0) {
        /* `time CMD` runs CMD
         * (shell or Lisp) and prints the wall time it took -- the instrument
         * for "did moving the Lisp heap into PSRAM cost anything". */
        uint64_t t0 = time_get_us();
        parse_and_eval_cmd(cmd_line + 5);
        uint64_t dt = time_get_us() - t0;
        cprintf("time: %lu.%03lu ms\n", (unsigned long)(dt / 1000u), (unsigned long)(dt % 1000u));
        return;
    } else if (strcmp(cmd_line, "history") == 0) {
        cmd_history(NULL);
        return;
    } else if (strncmp(cmd_line, "history ", 8) == 0) {
        const char *arg = cmd_line + 8;
        while (*arg == ' ') arg++;
        cmd_history(arg);
        return;
    } else if (cmd_line[0] == '!' && cmd_line[1] >= '1' && cmd_line[1] <= '9') {
        int idx = 0;
        const char *p = cmd_line + 1;
        while (*p >= '0' && *p <= '9') {
            idx = idx * 10 + (*p++ - '0');
        }
        idx--;
        const char *item = line_editor_history_get(idx);
        if (item && item[0] != '!') {
            cprintf("%s\n", item);
            line_editor_add_history(item);
            parse_and_eval_cmd(item);
        } else {
            cprintf("history: event not found: %s\n", cmd_line);
        }
        return;
    } else if (strcmp(cmd_line, "!!") == 0) {
        int count = line_editor_history_count();
        for (int i = count - 1; i >= 0; i--) {
            const char *item = line_editor_history_get(i);
            if (item && item[0] != '!') {
                cprintf("%s\n", item);
                line_editor_add_history(item);
                parse_and_eval_cmd(item);
                return;
            }
        }
        cprintf("history: no previous command\n");
        return;
    } else if (strcmp(cmd_line, "uname") == 0) {
        cmd_uname();
        return;
    } else if (strcmp(cmd_line, "reboot download") == 0) {
        cprintf("[Reboot] Restarting into the ROM's download mode...\n");
        if (!board_reset_download()) cprintf("reboot download: not supported on this target\n");
        return;
    } else if (strcmp(cmd_line, "reboot") == 0) {
        /* A builtin, and its position in this chain is the point: it is
         * handled here, before the Lisp fallthrough, so it still works when
         * the evaluator has stopped answering. That is exactly the state the
         * hardware suite's node-pool test leaves the board in, and rebooting
         * out of it is the whole reason this command exists (C5). */
        cprintf("[Reboot] Restarting...\n");
        if (!board_reset()) {
            cprintf("reboot: not supported on this target\n");
        }
        return;
#if !defined(CONFIG_LCD_PCLK_GPIO)
    } else if (strcmp(cmd_line, "ramscreen") == 0 || strncmp(cmd_line, "ramscreen ", 10) == 0) {
        /* 47.6: the RAM screen's size (drivers/ramscreen.h), so layouts can
         * be checked at the LCD-7B's 1024 x 600 on QEMU. Resizing drops the
         * screen built so far, canvases and all. */
        const char *a = cmd_line + 9;
        unsigned w = 0, h = 0;
        while (*a == ' ') a++;
        if (strcmp(a, "turn") == 0) {
            if (ramscreen_turn() != 0) {
                cprintf("ramscreen: cannot turn here\n");
                return;
            }
            console_sync_readers();                      /* the views' new sizes */
            ramscreen_size(&w, &h);
            cprintf("ramscreen: %u x %u\n", w, h);
            return;
        }
        while (*a >= '0' && *a <= '9') w = w * 10u + (unsigned)(*a++ - '0');
        while (*a == ' ' || *a == 'x') a++;
        while (*a >= '0' && *a <= '9') h = h * 10u + (unsigned)(*a++ - '0');
        if (w && ramscreen_set_size(w, h) != 0) {
            cprintf("ramscreen: refused -- width a multiple of 32 in 320..1600, height 240..1200\n");
            return;
        }
        ramscreen_size(&w, &h);
        cprintf("ramscreen: %u x %u\n", w, h);
        return;
#endif
    } else if (strcmp(cmd_line, "clear") == 0) {
        console_lock();
        console_puts("\033[2J\033[H");   /* the console, so the screen clears too */
        console_unlock();
        console_flush();
        return;
#if CONFIG_ENABLE_ED
    } else if (strcmp(cmd_line, "ed") == 0) {
        ed_main(NULL);
        return;
    } else if (strncmp(cmd_line, "ed ", 3) == 0) {
        ed_main(&cmd_line[3]);
        return;
#endif
    } else if (strcmp(cmd_line, "e") == 0) {
        shell_run_editor("/ram0/system/scratch.lisp");
        return;
    } else if (strncmp(cmd_line, "e ", 2) == 0) {
        const char *fn = &cmd_line[2];
        while (*fn == ' ') fn++;
        shell_run_editor(fn);
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "edbench") == 0 || strncmp(cmd_line, "edbench ", 8) == 0) {
        /* 38.7: `edbench [kb] [dir]`. */
        const char *a = cmd_line + 7;
        while (*a == ' ') a++;
        unsigned kb = 0;
        while (*a >= '0' && *a <= '9') kb = kb * 10u + (unsigned)(*a++ - '0');
        while (*a == ' ') a++;
        (void)editor_bench(kb, a);
#endif
    } else if (strncmp(cmd_line, "vterm", 5) == 0 && (cmd_line[5] == '\0' || cmd_line[5] == ' ')) {
        cmd_vterm(cmd_line);
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "vtermselftest") == 0) {
        int fails = vterm_selftest();
        cprintf("vterm selftest: %s\n", fails == 0 ? "PASSED" : "FAILED");
        return;
#endif
    } else if (strncmp(cmd_line, "ribbon", 6) == 0 && (cmd_line[6] == '\0' || cmd_line[6] == ' ')) {
        cmd_ribbon(cmd_line);
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "ribbonselftest") == 0) {
        ribbon_selftest();
        return;
#endif
    } else if (strncmp(cmd_line, "canvas", 6) == 0 && (cmd_line[6] == '\0' || cmd_line[6] == ' ')) {
        cmd_canvas(cmd_line);
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "editselftest") == 0) {
        (void)editor_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "hmacselftest") == 0) {
        sha256_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "privselftest") == 0) {
        privilege_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "cryptotest") == 0) {
        (void)crypto_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "cryptotest bench") == 0) {
        crypto_bench();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "umodetest") == 0) {
        umode_probe_run();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "usbselftest") == 0) {
        (void)usb_crc_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "usbkbdselftest") == 0) {
        (void)usbkbd_selftest();
        return;
#endif
#if defined(CONFIG_BOARD_RP2350) && defined(CONFIG_PIOUSB_DP_GPIO)
    } else if (strcmp(cmd_line, "usbprobe") == 0) {
        piousb_probe();
        return;
    } else if (strcmp(cmd_line, "usbprobe loop") == 0) {
        piousb_loopback();
        return;
#endif
#if defined(CONFIG_BOARD_ESP32P4) && defined(CONFIG_USBHOST_DWC2)
    } else if (strcmp(cmd_line, "usb") == 0 || strncmp(cmd_line, "usb ", 4) == 0) {
        usbhost_command(cmd_line + 3);
        return;
#endif
#if defined(LCDTERM_PRESENT) || CONFIG_DEV
    } else if (strcmp(cmd_line, "ms") == 0 || strncmp(cmd_line, "ms ", 3) == 0) {
        cmd_ms(cmd_line + 2);
        return;
    } else if (strcmp(cmd_line, "cursor") == 0 || strncmp(cmd_line, "cursor ", 7) == 0) {
        cmd_cursor(cmd_line + 6);
        return;
#endif
#if defined(LISPUI_PRESENT)
    } else if (strcmp(cmd_line, "key") == 0 || strncmp(cmd_line, "key ", 4) == 0) {
        cmd_key(cmd_line + 3);
        return;
    } else if (strcmp(cmd_line, "ui") == 0) {
        lispui_report();
        return;
#endif
#if defined(TOUCH_PRESENT)
    } else if (strcmp(cmd_line, "ts") == 0 || strncmp(cmd_line, "ts ", 3) == 0) {
        touch_command(cmd_line + 2);
        return;
#endif
#if defined(USBKBD_HOST_PRESENT)
    } else if (strcmp(cmd_line, "kbd") == 0) {
        usbkbd_report();
        return;
    } else if (strcmp(cmd_line, "kbd desc") == 0) {
        usbkbd_dump_desc();
        return;
    } else if (strcmp(cmd_line, "kbd off") == 0 || strcmp(cmd_line, "kbd on") == 0) {
        bool off = cmd_line[5] == 'f';
        cprintf("kbd: %s\n", usbkbd_set_off(off) ? (off ? "off; the port is the kernel's (usbprobe)" : "on")
                                                   : "the task did not answer");
        return;
    } else if (strncmp(cmd_line, "kbdlog", 6) == 0 && (cmd_line[6] == 0 || cmd_line[6] == ' ')) {
        uint32_t s = 30;
        if (cmd_line[6] == ' ') {
            s = 0;
            for (const char *p = cmd_line + 7; *p >= '0' && *p <= '9'; p++) s = s * 10u + (uint32_t)(*p - '0');
            if (s == 0) s = 30;
        }
        usbkbd_log(s);
        return;
#endif
    } else if (strcmp(cmd_line, "screenshot") == 0 || strncmp(cmd_line, "screenshot ", 11) == 0) {
        /* 37.5a: the screen as a PBM, to /sd0/screenshots/ or a path. */
        const char *arg = cmd_line[10] ? &cmd_line[11] : NULL;
        while (arg && *arg == ' ') arg++;
        char saved[48];
        if (screenshot_save(arg && *arg ? arg : NULL, saved, sizeof(saved)) == 0)
            cprintf("screenshot: %s\n", saved);
        else
            cprintf("screenshot: nothing saved (no screen yet, or no card)\n");
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "keyselftest") == 0) {
        /* The key parser
         * every text input uses, against byte strings. */
        (void)keyseq_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "vtselftest") == 0) {
        /* Terminal selftest runs on
         * QEMU as well as on the board with the panel. */
        (void)vtterm_selftest();
        return;
#endif
#if defined(CONFIG_BOARD_ESP32C6)
    } else if (strncmp(cmd_line, "led", 3) == 0 && (cmd_line[3] == 0 || cmd_line[3] == ' ')) {
        /* 45.5: `led R G B` (0-255 each), `led off`, `led` alone for usage. */
        unsigned v[3] = {0, 0, 0};
        const char *q = cmd_line + 3;
        int n = 0;
        while (*q == ' ') q++;
        if (strcmp(q, "off") == 0) {
            n = 3;
            q += 3;
        } else {
            while (n < 3 && *q >= '0' && *q <= '9') {
                unsigned x = 0;
                while (*q >= '0' && *q <= '9') { x = x * 10 + (unsigned)(*q++ - '0'); if (x > 255) x = 255; }
                v[n++] = x;
                while (*q == ' ') q++;
            }
        }
        if (n != 3 || *q) {
            cprintf("usage: led R G B   (0-255 each)   |   led off\n");
        } else if (!ws2812_set((uint8_t)v[0], (uint8_t)v[1], (uint8_t)v[2])) {
            cprintf("led: the pulse generator never finished a frame\n");
        }
        return;
#endif
    } else if (strncmp(cmd_line, "peek ", 5) == 0 || strncmp(cmd_line, "poke ", 5) == 0) {
        /* Bring-up aid: `peek ADDR [COUNT]` reads words, `poke ADDR VALUE` writes one.
         * Hex, no 0x needed. M-mode and unrestricted: a stray poke can hang the chip. */
        /* A word that is not entirely hex is refused rather than read up to
         * its first odd character: `peek 500DE040` once stopped at the `D`
         * and read address 0x500, which halted the kernel. */
        const char *q = cmd_line + 5;
        unsigned long a = 0, v = 0;
        bool have_v = false;
        if (!peek_hex(&q, &a) || (*q && !(have_v = peek_hex(&q, &v))) || *q ||
            (cmd_line[1] == 'o' && !have_v)) {
            cprintf("usage: peek ADDR [COUNT] | poke ADDR VALUE   (hex, 0x optional)\n");
            return;
        }
        if (cmd_line[1] == 'o') {
            *(volatile uint32_t *)a = (uint32_t)v;
            cprintf("%08lx <- %08lx, reads back %08lx\n", a, v, (unsigned long)*(volatile uint32_t *)a);
        } else {
            unsigned long n = v ? v : 1;
            for (unsigned long i = 0; i < n; i++) cprintf("%08lx: %08lx\n", a + 4 * i, (unsigned long)*(volatile uint32_t *)(a + 4 * i));
        }
        return;
    } else if (strcmp(cmd_line, "svc") == 0) {
        svc_report();
        return;
#if defined(CONFIG_BOARD_ESP32C6)
    } else if (strcmp(cmd_line, "radio probe") == 0) {
        radio_c6_probe();
        return;
#if defined(CONFIG_BOARD_ESP32C6)
    } else if (strcmp(cmd_line, "wdt") == 0) {
        watchdog_report();
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "wdt test") == 0) {
        watchdog_withhold();
        return;
#endif
#endif
    } else if (strcmp(cmd_line, "radio rejoin") == 0) {
        radio_c6_rejoin();
        return;
    } else if (strcmp(cmd_line, "radio stats") == 0) {
        radio_c6_stats();
        return;
    } else if (strcmp(cmd_line, "radio trace on") == 0 || strcmp(cmd_line, "radio trace off") == 0) {
        radio_c6_trace(cmd_line[12] == 'o' && cmd_line[13] == 'n');
        return;
    } else if (strcmp(cmd_line, "radio") == 0) {
        (void)radio_c6_start(NULL, NULL);
        return;
    } else if (strncmp(cmd_line, "radio join ", 11) == 0) {
        /* `radio join <ssid> <64-hex psk>` -- the derived PSK, never a passphrase (as `wifi join`).
         * `radio join <ssid>` alone joins an open network. */
        char ssid[33], psk[65];
        const char *a = cmd_line + 11;
        uint32_t i = 0, j = 0;
        while (*a == ' ') a++;
        while (*a && *a != ' ' && i < 32) ssid[i++] = *a++;
        ssid[i] = 0;
        while (*a == ' ') a++;
        while (*a && *a != ' ' && j < 64) psk[j++] = *a++;
        psk[j] = 0;
        if (i == 0 || (j != 64 && j != 0)) { cprintf("usage: radio join <ssid> [<64-hex psk>]  (no psk: an open network)\n"); return; }
        (void)radio_c6_start(ssid, psk);
        memset(psk, 0, sizeof psk);
        return;
    } else if (strcmp(cmd_line, "intrdump") == 0) {
        cmd_intrdump();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "lockselftest") == 0) {
        lock_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "chanqtest") == 0) {
        (void)chan_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "stress") == 0 || strncmp(cmd_line, "stress ", 7) == 0) {
        unsigned long secs = 0;
        for (const char *q = cmd_line + 6; *q && *q != 'o' && *q != 'n'; q++)   /* up to `only=` / `norot` */
            if (*q >= '0' && *q <= '9') secs = secs * 10u + (unsigned long)(*q - '0');
        stress_set_rotation(strstr(cmd_line, "norot") == NULL);
        stress_set_paths(strstr(cmd_line, "only="));
        if (strncmp(cmd_line, "stress bg", 9) == 0) stress_start_bg((uint32_t)secs);
        else (void)stress_run((uint32_t)secs);
        return;
#endif
    } else if (strcmp(cmd_line, "lockcheck") == 0 || strcmp(cmd_line, "lockcheck pairs") == 0) {
        cmd_lockcheck(cmd_line[9] == ' ');
        return;
#if defined(CONFIG_KOBJ)
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "kobjselftest") == 0) {
        kobj_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "kobjutest") == 0) {
        kobj_utest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "radioosi") == 0) {
        radio_osi_test();
        return;
#endif
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "zonetest") == 0) {
        /* The bulk page zone. */
        extern void zone_selftest(void);
        zone_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "memselftest") == 0) {
        /* Libc word loops. */
        extern void mem_selftest(void);
        mem_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "fmtselftest") == 0) {
        /* The printf engine. */
        extern void fmt_selftest(void);
        fmt_selftest();
        return;
#endif
#if defined(LCDTERM_PRESENT)
    } else if (strncmp(cmd_line, "lcd blank", 9) == 0 && (cmd_line[9] == 0 || cmd_line[9] == ' ')) {
        /* 47.11: idle blanking, on either panel. `lcd blank 10` is ten
         * minutes, `lcd blank 30s` thirty seconds, `off` (or 0) never. */
        const char *p = cmd_line + 9;
        while (*p == ' ') p++;
        if (*p) {
            uint32_t v = 0;
            while (*p >= '0' && *p <= '9') v = v * 10u + (uint32_t)(*p++ - '0');
            console_blank_set(*p == 's' ? v : v * 60u);
        }
        uint32_t s = console_blank_after();
        if (!s) cprintf("lcd: never blanks\n");
        else if (s % 60u) cprintf("lcd: blanks after %lu s without input\n", (unsigned long)s);
        else cprintf("lcd: blanks after %lu min without input\n", (unsigned long)(s / 60u));
        uint32_t nb, nw, ns;
        console_blank_counts(&nb, &nw, &ns);
        cprintf("lcd: blanked %lu times, woken %lu (%lu by a panel key, swallowed)\n",
                (unsigned long)nb, (unsigned long)nw, (unsigned long)ns);
        return;
#endif
#if defined(CONFIG_BOARD_ESP32P4) || defined(CONFIG_BOARD_VISIONFIVE2)
    } else if (strcmp(cmd_line, "emac linktest") == 0) {
        /* Z3: proves link-down is noticed, not just link-up. */
        emac_link_updown_test();
        return;
    } else if (strcmp(cmd_line, "emac link") == 0) {
        /* Z3. Negotiates and reports what was agreed. */
        emac_link_report();
        return;
    } else if (strcmp(cmd_line, "emac stats") == 0) {
        /* Z4. What the netif is actually doing at the register level. */
        emac_stats_report();
        return;
    } else if (strcmp(cmd_line, "emac promisc on") == 0) {
        emac_set_promiscuous(true);
        return;
    } else if (strcmp(cmd_line, "emac promisc off") == 0) {
        emac_set_promiscuous(false);
        return;
    } else if (strncmp(cmd_line, "emac loopback phy", 17) == 0) {
        emac_loopback_phy((uint32_t)shell_trailing_uint(&cmd_line[17]));
        return;
    } else if (strncmp(cmd_line, "emac loopback stress", 20) == 0) {
        emac_loopback_stress((uint32_t)shell_trailing_uint(&cmd_line[20]));
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "emac loopback") == 0) {
        /* Z2. Proves the descriptor rings and the cache discipline with no
         * PHY and no cable in the picture. */
        emac_loopback_test();
        return;
#endif
    } else if (strcmp(cmd_line, "emac") == 0 || strcmp(cmd_line, "emac scan") == 0) {
        /* Spelled like `i2c scan` and
         * for the same reason: a table a human asked for about what is
         * actually on a bus. */
        emac_phy_scan();
        return;
#if defined(CONFIG_BOARD_ESP32P4)
    } else if (strcmp(cmd_line, "sdio") == 0 || strncmp(cmd_line, "sdio ", 5) == 0) {
        cmd_sdio(cmd_line + 4);
        return;
#endif
#endif
#if defined(CONFIG_BOARD_ESP32P4) || defined(CONFIG_BOARD_VISIONFIVE2)
    } else if (strcmp(cmd_line, "sdinfo") == 0) {
        /* `emac scan`'s shape and its
         * reason: a table a human asked for, re-read from the card and the
         * controller on every run, so it is a claim rather than a comment.
         * Probes an empty slot before answering -- a card may have been
         * inserted since boot. */
        sdmmc_info_report();
        return;
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "sdbench", 7) == 0 && strncmp(cmd_line, "sdbench w", 9) != 0) {
        /* 35.5. The instrument the phase plan's §7 asks for: a rate with a
         * sample size attached, because a rate without one is not a
         * measurement. */
        sdmmc_bench_report((uint32_t)shell_trailing_uint(&cmd_line[7]));
        return;
#endif
#endif
#if defined(CONFIG_BOARD_VISIONFIVE2)
    } else if (strcmp(cmd_line, "pcie scan") == 0) {
        pcie_cmd_scan();
        return;
    } else if (strncmp(cmd_line, "pcie info", 9) == 0) {
        int port = (int)shell_trailing_uint(&cmd_line[9]);
        pcie_cmd_info(port);
        return;
    } else if (strcmp(cmd_line, "pcie") == 0 || strcmp(cmd_line, "pcie link") == 0) {
        pcie_cmd_summary();
        return;
    } else if (strncmp(cmd_line, "nvme bench", 10) == 0) {
        uint32_t mb = (uint32_t)shell_trailing_uint(&cmd_line[10]);
        nvme_cmd_bench(mb);
        return;
    } else if (strcmp(cmd_line, "nvme info") == 0 || strcmp(cmd_line, "nvme") == 0) {
        nvme_cmd_info();
        return;
    } else if (strcmp(cmd_line, "usb ports") == 0) {
        xhci_cmd_ports();
        return;
    } else if (strcmp(cmd_line, "usb tree") == 0) {
        xhci_cmd_tree();
        return;
    } else if (strcmp(cmd_line, "usb") == 0) {
        xhci_cmd_summary();
        return;
    } else if (strcmp(cmd_line, "kbd") == 0) {
        xhci_cmd_kbd();
        return;
    } else if (strcmp(cmd_line, "mouse") == 0 || strncmp(cmd_line, "mouse ", 6) == 0) {
        const char *arg = (cmd_line[5] == ' ') ? cmd_line + 6 : NULL;
        xhci_cmd_mouse(arg);
        return;
    } else if (strcmp(cmd_line, "hdmi edid") == 0) {
        jh7110_hdmi_cmd_edid();
        return;
    } else if (strcmp(cmd_line, "hdmi") == 0 || strcmp(cmd_line, "hdmi status") == 0 || strcmp(cmd_line, "hdmi info") == 0) {
        jh7110_hdmi_cmd_status();
        return;
    } else if (strcmp(cmd_line, "display test") == 0) {
        jh7110_dc8200_cmd_test();
        return;
    } else if (strncmp(cmd_line, "display mode ", 13) == 0 || strncmp(cmd_line, "hdmi mode ", 10) == 0) {
        const char *m = (cmd_line[0] == 'd') ? cmd_line + 13 : cmd_line + 10;
        hdmi_resolution_t res;
        if (strcmp(m, "1080p") == 0 || strcmp(m, "1080p60") == 0) {
            res = HDMI_RES_1920_1080P_60HZ;
        } else if (strcmp(m, "720p") == 0 || strcmp(m, "720p60") == 0) {
            res = HDMI_RES_1280_720P_60HZ;
        } else if (strcmp(m, "1440p") == 0 || strcmp(m, "1440p60") == 0) {
            res = HDMI_RES_2560_1440P_60HZ;
        } else if (strcmp(m, "uwqhd") == 0 || strcmp(m, "3440x1440") == 0 || strcmp(m, "wide") == 0) {
            res = HDMI_RES_3440_1440P_50HZ;
        } else if (strcmp(m, "4k") == 0 || strcmp(m, "4k30") == 0 || strcmp(m, "2160p") == 0) {
            res = HDMI_RES_3840_2160P_30HZ;
        } else {
            cprintf("Usage: display mode [720p|1080p|1440p|uwqhd|4k30]\n");
            return;
        }
        if (jh7110_dc8200_set_mode(res) == 0) {
            cprintf("display: switched to %s\n", jh7110_hdmi_mode_name(res));
        } else {
            cprintf("display: mode switch failed\n");
        }
        return;
    } else if (strcmp(cmd_line, "display bench") == 0 || strcmp(cmd_line, "lcd bench") == 0) {
        jh7110_dc8200_cmd_bench();
        return;
    } else if (strcmp(cmd_line, "display repaint") == 0 || strcmp(cmd_line, "lcd repaint") == 0) {
        jh7110_dc8200_repaint();
        cprintf("display: screen repainted\n");
        return;
    } else if (strcmp(cmd_line, "display") == 0 || strcmp(cmd_line, "display status") == 0 || strcmp(cmd_line, "display info") == 0 || strcmp(cmd_line, "lcd") == 0) {
        jh7110_dc8200_cmd_status();
        return;
#endif
#if defined(CONFIG_BOARD_ESP32P4)
    } else if (strcmp(cmd_line, "clicdump") == 0) {
        cmd_clicdump();
        return;
    } else if (strncmp(cmd_line, "cpufreq ", 8) == 0) {
        /* Measurement tool:
         * phase's own rule demands: "compare one image at two clocks, never
         * two builds", because a rebuild moves perft by ~3% (34.3) and that
         * is the same size as the effects 34.6 is trying to see.
         *
         * A diagnostic, not a feature. It changes APB under live drivers --
         * the EMAC among them -- so anything measured across a call to this
         * should be re-checked from a clean boot before it is believed. */
        unsigned want = 0;
        for (const char *d = &cmd_line[8]; *d >= '0' && *d <= '9'; d++) {
            want = want * 10u + (unsigned)(*d - '0');
        }
        uint32_t got = 0;
        if (esp32p4_cpu_freq_set(want, &got)) {
            cprintf("[CLK] CPU now %u MHz (measured %u Hz)\n",
                    (unsigned)((got + 500000u) / 1000000u), (unsigned)got);
        } else {
#if CONFIG_ESP32P4_REV >= 300
            cprintf("[CLK] refused: cpufreq takes 40, 100, 200 or 400 on this revision\n");
#else
            cprintf("[CLK] refused: cpufreq takes 40, 90, 180 or 360 on this revision\n");
#endif
        }
        return;
    } else if (strcmp(cmd_line, "smpstart") == 0) {
        /* Explicit rather than a
         * boot step, for the reason kernel/smp.c gives about RP2350's: a
         * board that boots is a board that can be reflashed. */
        esp32p4_core1_probe_report();
        return;
    } else if (strcmp(cmd_line, "smpstart join") == 0) {
        /* 34.10: core 1 into the kernel, via entry.S's secondary path. */
        if (esp32p4_core1_launch(true)) {
            cprintf("[SMP] core 1 launched into the kernel; harts online "
                    "reported below\n");
        }
        return;
    } else if (strcmp(cmd_line, "smpinfo") == 0) {
        /* Read-only. */
        esp32p4_smpinfo_report();
        return;
    } else if (strcmp(cmd_line, "clocks") == 0) {
        /* Read-only, and the
         * instrument every later milestone of that phase is checked with. */
        esp32p4_clocks_report();
        return;
#if defined(CONFIG_PSRAM_BYTES)
    } else if (strcmp(cmd_line, "psram") == 0 || strncmp(cmd_line, "psram ", 6) == 0) {
        /* The PSRAM command,
         * on the P4's driver (drivers/psram_esp32p4.c). */
        psram_command(cmd_line + 5);
        return;
#endif
#if defined(CONFIG_DSI_LCD_RST_GPIO) || defined(CONFIG_BOARD_TAB5)
    } else if (strcmp(cmd_line, "lcd") == 0 || strncmp(cmd_line, "lcd ", 4) == 0) {
        /* The LCD-7B / Tab5 panel. */
        dsi_lcd_command(cmd_line + 3);
        return;
#endif
    } else if (strcmp(cmd_line, "flashinfo") == 0) {
        cmd_flashinfo();
        return;
    } else if (strcmp(cmd_line, "i2cdiag") == 0) {
        { extern void i2c_p4_diag(void); i2c_p4_diag(); }
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "flashtest") == 0) {
        cmd_flashtest();
        return;
#endif
#endif
#if defined(CONFIG_SDIO_SLAVE)
    } else if (strcmp(cmd_line, "sdio") == 0) {
        sdio_slave_report();
        return;
    } else if (strncmp(cmd_line, "sdio timing ", 12) == 0) {
        const char *p = cmd_line + 12;
        sdio_slave_set_timing(dec_word(&p));
        sdio_slave_report();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "trapselftest") == 0 ||
               strcmp(cmd_line, "trapselftest fatal") == 0) {
        cmd_trapselftest(strcmp(cmd_line, "trapselftest fatal") == 0);
        return;
#endif
    } else if (strcmp(cmd_line, "flashpark") == 0) {
        /* X7 step 6: exercise the park handshake without turning XIP off.
         *
         * The only real flash writer in this tree is the identity store
         * , and provisioning to test a lock would destroy the
         * record it writes. What is new here is the handshake -- core 1
         * noticing the request from sched_yield() and acknowledging from a
         * .ramfunc spin -- and that is exactly what this measures. The
         * XIP-off sequence below it is unchanged and already proven on one
         * core, so the untested combination is narrow and stated rather than
         * quietly assumed. */
        uint64_t t0 = time_get_us();
        bool parked = smp_flash_park_request();
        uint64_t t1 = time_get_us();
        smp_flash_park_release();
        cprintf("  harts online: %u\n", smp_harts_online());
        cprintf("  park request: %s after %lu us\n",
                parked ? "acknowledged" : "TIMED OUT", (unsigned long)(t1 - t0));
        cprintf(parked ? "FLASHPARK_OK\n" : "FLASHPARK_FAIL\n");
        return;
    } else if (strcmp(cmd_line, "pinall") == 0) {
        /* X7 bisect: pin every existing task to hart 0.
         *
         * Core 1 joining the scheduler and core 1 *running another task* are
         * two different claims, and the second is where the board dies. With
         * everything pinned here, core 1 has only its own idle task to run,
         * so a survivor says "core 1 in the scheduler is fine, a migrating
         * task is not" -- and a casualty says the opposite. Neither is
         * inferable from a run where both are true at once.
         *
         * p9srv is the one that matters: it is the only kernel task created
         * without an affinity (fs/p9_link.c's task_create_sized), so it is
         * the only thing core 1 can currently steal. */
        int n = 0;
        for (uint32_t i = 0; ; i++) {
            int pid, state; const char *nm;
            if (!sched_task_info(i, &pid, &state, &nm)) break;
            if (state == TASK_UNUSED || state == TASK_DEAD) continue;
            if (task_affinity(pid) < 0 && task_set_affinity(pid, 0) == 0) {
                cprintf("  pinned #%d '%s' to hart 0\n", pid, nm);
                n++;
            }
        }
        cprintf("PINALL_DONE %d task(s) newly pinned\n", n);
        return;
    } else if (strncmp(cmd_line, "smpstart", 8) == 0 &&
               (cmd_line[8] == '\0' || cmd_line[8] == ' ')) {
#if CONFIG_ENABLE_SMP && defined(CONFIG_BOARD_RP2350)
        /* Bare `smpstart` keeps X3's counter, which is the only program this
         * path has ever been proven to run on silicon. The default stays the
         * safe one until the others have earned it. */
        unsigned mode = CORE1_MODE_PROBE;
        if (strcmp(cmd_line, "smpstart join") == 0)          mode = CORE1_MODE_JOIN;
        else if (strcmp(cmd_line, "smpstart locktest") == 0) mode = CORE1_MODE_LOCKTEST;
        else if (strcmp(cmd_line, "smpstart stage1") == 0)   mode = CORE1_MODE_STAGE1;
        else if (strcmp(cmd_line, "smpstart stage2") == 0)   mode = CORE1_MODE_STAGE2;
        else if (strcmp(cmd_line, "smpstart stage3") == 0)   mode = CORE1_MODE_STAGE3;
        else if (strcmp(cmd_line, "smpstart joinq") == 0)    mode = CORE1_MODE_JOINQ;
        smp_start_secondary(mode);
#else
        cprintf("smpstart: this build has no RP2350 second-core launch "
                "(needs CONFIG_ENABLE_SMP on an RP2350 target)\n");
#endif
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "smptest") == 0) {
        smp_selftest();
        return;
#endif
    } else if (strcmp(cmd_line, "smpload") == 0) {
        smp_load_cmd(NULL);
        return;
    } else if (strncmp(cmd_line, "smpload ", 8) == 0) {
        smp_load_cmd(&cmd_line[8]);
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "randtest") == 0) {
        random_selftest(4096);
        return;
#endif
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "randtest ", 9) == 0) {
        unsigned bits = 0;
        for (const char *d = &cmd_line[9]; *d >= '0' && *d <= '9'; d++)
            bits = bits * 10u + (unsigned)(*d - '0');
        random_selftest(bits);
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "edgecapselftest") == 0) {
        edgecap_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "timeselftest") == 0) {
        time_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "disciplineselftest") == 0) {
        discipline_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "idstoreselftest") == 0) {
        idstore_selftest();
        return;
#endif
    } else if (strcmp(cmd_line, "identity") == 0) {
        cmd_identity(NULL);
        return;
    } else if (strncmp(cmd_line, "identity ", 9) == 0) {
        cmd_identity(&cmd_line[9]);
        return;
    } else if (strcmp(cmd_line, "peers") == 0) {
        cmd_peers(NULL);
        return;
    } else if (strncmp(cmd_line, "peers ", 6) == 0) {
        cmd_peers(&cmd_line[6]);
        return;
    } else if (strcmp(cmd_line, "wlan") == 0) {
        cmd_wlan(NULL);
        return;
    } else if (strncmp(cmd_line, "wlan ", 5) == 0) {
        cmd_wlan(&cmd_line[5]);
        return;
    } else if (strcmp(cmd_line, "netcfg") == 0) {
        cmd_netcfg(NULL);
        return;
    } else if (strncmp(cmd_line, "netcfg ", 7) == 0) {
        cmd_netcfg(&cmd_line[7]);
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "dcf77selftest") == 0) {
        dcf77_selftest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "clockuiselftest") == 0) {
        clock_ui_selftest();
        return;
#endif
    } else if (strcmp(cmd_line, "i2c") == 0 || strcmp(cmd_line, "i2c scan") == 0) {
        i2c_scan_bus();
        return;
    } else if (strncmp(cmd_line, "i2c rd ", 7) == 0) {
        /* A raw register read on
         * bus 0, for the parts no driver knows yet. `i2c rd 5d 81 40 4`
         * writes 0x81 0x40 and reads four bytes back (all hex; the last
         * number is the count). A scan only says an address ACKs, and that
         * claim is what 47.2 found the controller could get wrong -- reading
         * a known register is what tells a part from a phantom. */
        uint32_t v[34];
        unsigned n = 0;
        const char *p = &cmd_line[7];
        while (*p && n < 34) {
            while (*p == ' ') p++;
            if (!*p) break;
            uint32_t x = 0;
            bool any = false;
            for (; (*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'); p++, any = true)
                x = x * 16u + (uint32_t)(*p <= '9' ? *p - '0' : *p - 'a' + 10);
            if (!any || (*p && *p != ' ')) { n = 0; break; }
            v[n++] = x;
        }
        if (n < 2 || v[0] > 0x7f || v[n - 1] == 0 || v[n - 1] > 30) {
            cprintf("usage: i2c rd ADDR [REG BYTES...] COUNT   (hex, COUNT 1..1e)\n");
            return;
        }
        uint8_t w[32], r[30];
        unsigned wlen = n - 2, rlen = v[n - 1];
        for (unsigned i = 0; i < wlen; i++) w[i] = (uint8_t)v[1 + i];
        if (!i2c_xfer((uint8_t)v[0], w, wlen, r, rlen)) {
            cprintf("i2c rd: 0x%02x did not answer\n", (unsigned)v[0]);
            return;
        }
        cprintf("0x%02x:", (unsigned)v[0]);
        for (unsigned i = 0; i < rlen; i++) cprintf(" %02x", (unsigned)r[i]);
        cprintf("   |");
        for (unsigned i = 0; i < rlen; i++) cprintf("%c", r[i] >= 32 && r[i] < 127 ? r[i] : '.');
        cprintf("|\n");
        return;
    } else if (strncmp(cmd_line, "i2c scan ", 9) == 0) {
        const char *p = &cmd_line[9];
        while (*p == ' ') p++;
        if (*p >= '0' && *p <= '9') {
            uint8_t bus = (uint8_t)(*p - '0');
            i2c_scan_bus_id(bus);
        } else {
            cprintf("usage: i2c scan [bus]\n");
        }
        return;
    } else if (strncmp(cmd_line, "i2c wr ", 7) == 0) {
        uint32_t v[34];
        unsigned n = 0;
        const char *p = &cmd_line[7];
        while (*p && n < 34) {
            while (*p == ' ') p++;
            if (!*p) break;
            uint32_t x = 0;
            bool any = false;
            for (; (*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'); p++, any = true)
                x = x * 16u + (uint32_t)(*p <= '9' ? *p - '0' : *p - 'a' + 10);
            if (!any || (*p && *p != ' ')) { n = 0; break; }
            v[n++] = x;
        }
        if (n < 2 || v[0] > 0x7f) {
            cprintf("usage: i2c wr ADDR BYTE [BYTES...]   (hex)\n");
            return;
        }
        uint8_t w[32];
        unsigned wlen = n - 1;
        for (unsigned i = 0; i < wlen; i++) w[i] = (uint8_t)v[1 + i];
        if (!i2c_xfer((uint8_t)v[0], w, wlen, NULL, 0)) {
            cprintf("i2c wr: 0x%02x did not answer\n", (unsigned)v[0]);
            return;
        }
        cprintf("i2c wr: wrote %u byte(s) to 0x%02x\n", wlen, (unsigned)v[0]);
        return;
    } else if (strcmp(cmd_line, "rtc") == 0) {
        if (!i2c_rtc_is_detected()) {
            cprintf("No RTC chip detected\n");
            return;
        }
        const char *model = i2c_rtc_get_model_name();
        cprintf("RTC Model: %s (at 0x%02x)\n", model, (unsigned)i2c_rtc_get_addr());
        rtc_chip_type_t type = i2c_rtc_get_type();
        cprintf("Oscillator status: %s\n",
                !i2c_rtc_lost_power() ? "running"
                : type == RTC_TYPE_DS3231 ? "stopped (OSF set)"
                : type == RTC_TYPE_RX8130 ? "supply dropped (VLF set)"
                : "halted (CH set)");
        rtc_time_t tm;
        if (i2c_rtc_read_time(&tm)) {
            char isostr[32];
            time_format_iso(&tm, isostr, sizeof(isostr));
            cprintf("RTC Time (UTC): %s\n", isostr);
        } else {
            cprintf("RTC Time: unreadable (oscillator halted or uninitialized)\n");
        }
        int temp_c;
        if (i2c_rtc_read_temperature_c(&temp_c)) {
            cprintf("Temperature: %d C\n", temp_c);
        } else {
            cprintf("Temperature: %s\n",
                    (type == RTC_TYPE_DS1307) ? "none (DS1307 has no sensor)"
                    : (type == RTC_TYPE_RX8130) ? "none (RX8130CE has no sensor)" : "not available");
        }
        return;
    } else if (strcmp(cmd_line, "date") == 0) {
        /* Local first, because that is what the question means, and UTC
         * underneath, because that is what the clock actually holds. */
        rtc_time_t utc, loc;
        char isostr[32];
        const char *abbrev = "";
        time_get_utc(&utc);
        tz_utc_to_local(&utc, &loc);
        tz_offset_min(&utc, &abbrev, NULL);
        time_format_iso(&loc, isostr, sizeof(isostr));
        cprintf("%s %s\n", isostr, abbrev);
        time_format_iso(&utc, isostr, sizeof(isostr));
        cprintf("%s UTC  (TZ=%s)\n", isostr, tz_get());
        return;
    } else if (strncmp(cmd_line, "date ", 5) == 0) {
        const char *arg = &cmd_line[5];
        while (*arg == ' ') arg++;
        rtc_time_t tm;
        if (time_parse_iso(arg, &tm)) {
            /* Typed by a human, so it is local time. The DS3231 gets UTC --
             * it is storage, not a display. */
            rtc_time_t utc;
            tz_local_to_utc(&tm, &utc);
            time_set_utc(&utc);
            i2c_rtc_write_time(&utc);
            char isostr[32];
            time_format_iso(&utc, isostr, sizeof(isostr));
            cprintf("System clock updated: %s local = %s UTC\n", arg, isostr);
        } else {
            cprintf("Invalid date format. Expected: YYYY-MM-DD HH:MM:SS\n");
        }
        return;
    } else if (strcmp(cmd_line, "tz") == 0) {
        rtc_time_t utc;
        const char *abbrev = "";
        bool dst = false;
        time_get_utc(&utc);
        int off = tz_offset_min(&utc, &abbrev, &dst);
        cprintf("TZ=%s\n", tz_get());
        cprintf("  now %s, UTC%c%02d:%02d, %s\n", abbrev,
                off < 0 ? '-' : '+', (off < 0 ? -off : off) / 60,
                (off < 0 ? -off : off) % 60,
                dst ? "summer time" : "standard time");
        return;
    } else if (strncmp(cmd_line, "tz ", 3) == 0) {
        const char *arg = &cmd_line[3];
        while (*arg == ' ') arg++;
        if (tz_set(arg)) cprintf("Timezone set: %s\n", tz_get());
        else cprintf("Not a POSIX TZ rule: '%s' (kept %s).\n"
                     "Expected e.g. CET-1CEST,M3.5.0,M10.5.0/3 or UTC0\n", arg, tz_get());
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "tzselftest") == 0) {
        tz_selftest();
        return;
#endif
    } else if (strncmp(cmd_line, "mkfs.vfat ", 10) == 0 || strncmp(cmd_line, "format ", 7) == 0) {
        /* `mkfs.vfat VOL [LABEL]` or `format VOL [LABEL]`: explicit volume format. */
        char vol[32] = {0}, label[16] = {0};
        const char *cmd_name = (cmd_line[0] == 'm') ? "mkfs.vfat" : "format";
        const char *a = cmd_line + ((cmd_line[0] == 'm') ? 10 : 7);
        while (*a == ' ') a++;
        unsigned i = 0;
        while (*a && *a != ' ' && i < sizeof vol - 1) vol[i++] = *a++;
        while (*a == ' ') a++;
        i = 0;
        while (*a && *a != ' ' && i < sizeof label - 1) label[i++] = *a++;
        int rc = vfs_format_label(vol, label[0] ? label : NULL);
        cprintf("%s %s: %s\n", cmd_name, vol, rc == 0 ? "done" : "failed");
        return;
    } else if (strcmp(cmd_line, "fsck") == 0 || strncmp(cmd_line, "fsck ", 5) == 0) {
        const char *a = cmd_line + 4;
        while (*a == ' ') a++;
        vfs_fsck(a);
        return;
    } else if (strcmp(cmd_line, "df -r") == 0) {
        /* 38.0: recount free space from the FAT, repairing a stale FSInfo. */
        vfs_fat_recount();
        return;
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "sdbench w", 9) == 0) {
        /* 36.2: before any board's `sdbench`, which would match first. */
        cmd_fsbench("/sd0", "sdbench", shell_trailing_uint(&cmd_line[9]));
        return;
#endif
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "fsbench ", 8) == 0) {
        /* `fsbench <dir> [kb]` (38.6): `sdbench w` on any volume. */
        const char *a = &cmd_line[8];
        while (*a == ' ') a++;
        char dir[40];
        uint32_t n = 0;
        while (a[n] && a[n] != ' ' && n + 1 < sizeof(dir)) { dir[n] = a[n]; n++; }
        dir[n] = '\0';
        while (n > 1 && dir[n - 1] == '/') dir[--n] = '\0';
        cmd_fsbench(dir, "fsbench", shell_trailing_uint(a + n));
        return;
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_SPISD
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "sdbench", 7) == 0) {
        spisd_bench_report((uint32_t)shell_trailing_uint(&cmd_line[7]));
        return;
#endif
#endif
    } else if (strcmp(cmd_line, "lisp") == 0) {
        lisp_repl();
        return;
    } else if (strcmp(cmd_line, "p9serve") == 0) {
        cmd_p9serve();
        return;
#if defined(CONFIG_BOARD_RP2350)
    } else if (strcmp(cmd_line, "clocks") == 0) {
        /* Read-only. */
        rp2350_clocks_report();
        return;
    } else if (strcmp(cmd_line, "xipcycle") == 0) {
        /* Writes nothing -- unlike the P4's
         * `flashtest` above, which erases and programs a test sector; hence
         * a different name. */
        flash_rp2350_selftest();
        return;
#if defined(CONFIG_PSRAM_BYTES)
    } else if (strcmp(cmd_line, "psram") == 0 || strncmp(cmd_line, "psram ", 6) == 0) {
        psram_command(cmd_line + 5);
        return;
#endif
#endif
#if defined(CONFIG_BOARD_RP2350) && defined(CONFIG_LCD_PCLK_GPIO)
    } else if (strcmp(cmd_line, "lcd") == 0) {
        lcd7_report();
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "lcdtermisotest") == 0) {
        /* 36.6a: the same claim as st7735isotest and the others, against the
         * lcdterm domain -- a store into kernel memory must fault, and the
         * canary must survive. */
        uintptr_t canary = 0;
        bool exited_clean = false;
        bool entered = lcdterm_isolation_test(&canary, &exited_clean);
        if (!entered) cprintf("[LcdtermIso] probe never reached U-mode: INCONCLUSIVE\n");
        else if (canary == 0xC0FFEE && exited_clean)
            cprintf("[LcdtermIso] out-of-domain store faulted, canary intact: LCDTERM_ISOLATION_OK\n");
        else cprintf("[LcdtermIso] canary 0x%lx, exited %s: LCDTERM_ISOLATION_FAIL\n",
                     (unsigned long)canary, exited_clean ? "yes" : "no");
        return;
#endif
    } else if (strncmp(cmd_line, "lcd colour ", 11) == 0 || strncmp(cmd_line, "lcd color ", 10) == 0) {
        /* 36.3. Hex, because RGB565 is read as hex everywhere it is written
         * down (f800 red, 07e0 green, 001f blue, ffff white). */
        const char *h = cmd_line + (cmd_line[8] == 'u' ? 11 : 10);   /* "colour" vs "color" */
        uint32_t v = 0;
        for (; *h; h++) {
            char c = *h;
            if (c >= '0' && c <= '9') v = v * 16u + (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v = v * 16u + (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v = v * 16u + (uint32_t)(c - 'A' + 10);
            else break;
        }
        lcd7_set_colour((uint16_t)v);
        cprintf("lcd: colour 0x%04x\n", (unsigned)(v & 0xffffu));
        return;
    } else if (strcmp(cmd_line, "lcd repaint") == 0) {
        lcdterm_repaint();
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "lcd test text") == 0) {
        /* 36.5 */
        if (lcdterm_text_test() != 0) cprintf("lcd test text: panel not running\n");
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "lcd outbench") == 0) {
        /* 36.6: 20 full lines through the real console path (console_putc,
         * so whatever the tee is set to), timed on the board itself -- the
         * host sees nothing with the tee off, so it cannot be the stopwatch. */
        uint64_t t0 = time_get_us();
        console_lock();
        for (int line = 0; line < 20; line++) {
            for (int i = 0; i < 98; i++) console_putc((char)('A' + (line + i) % 26));
            console_putc('\n');
        }
        console_flush();
        console_unlock();
        uint64_t us = time_get_us() - t0;
        cprintf("lcd outbench: 1980 characters in %lu us = %lu chars/s\n",
                (unsigned long)us, (unsigned long)(1980ull * 1000000u / (us ? us : 1)));
        return;
#endif
    } else if (strncmp(cmd_line, "lcd tee", 7) == 0) {
        const char *m = cmd_line + 7;
        while (*m == ' ') m++;
        const char *uart_holder = dev_wire_owner("uart");
        if (strcmp(m, "uart") == 0 && uart_holder && strcmp(uart_holder, "llp") == 0) {
            cprintf("lcd tee: UART0 is LLP's (the radio on H7) until a reset\n");
            return;
        }
        if (strcmp(m, "uart") == 0) lcdterm_set_tee(LCD_TEE_UART);
        else if (strcmp(m, "usb") == 0) lcdterm_set_tee(LCD_TEE_USB);
        else if (strcmp(m, "off") == 0) lcdterm_set_tee(LCD_TEE_OFF);
        else if (*m) { cprintf("lcd tee: uart, usb or off\n"); return; }
        static const char *const names[] = { "uart (UART0 + USB mirror)", "usb (ACM0 only)", "off" };
        cprintf("lcd tee: %s\n", names[lcdterm_tee()]);
        return;
    } else if (strncmp(cmd_line, "lcd scroll", 10) == 0) {
        lcdterm_scroll_test(shell_trailing_uint(&cmd_line[10]));
        return;
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "lcd test ", 9) == 0) {
        /* 36.4: patterns that fail in a way that names the fault. */
        if (lcd7_test_pattern(cmd_line + 9) != 0)
            cprintf("lcd test: clear, border, ruler, stripes, checker, grid or invert\n");
        return;
#endif
    } else if (strncmp(cmd_line, "lcd colours ", 12) == 0 || strncmp(cmd_line, "lcd colors ", 11) == 0) {
        const char *h = cmd_line + (cmd_line[8] == 'u' ? 12 : 11);   /* "colours" vs "colors" */
        uint32_t v[2] = { 0, 0 };
        for (int k = 0; k < 2; k++) {
            while (*h == ' ') h++;
            for (; *h && *h != ' '; h++) {
                char c = *h;
                if (c >= '0' && c <= '9') v[k] = v[k] * 16u + (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f') v[k] = v[k] * 16u + (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') v[k] = v[k] * 16u + (uint32_t)(c - 'A' + 10);
            }
        }
        lcd7_set_colours((uint16_t)v[0], (uint16_t)v[1]);
        cprintf("lcd: fg 0x%04x bg 0x%04x\n", (unsigned)(v[0] & 0xffffu), (unsigned)(v[1] & 0xffffu));
        return;
    } else if (strncmp(cmd_line, "lcd backlight", 13) == 0) {
        unsigned p = shell_trailing_uint(&cmd_line[13]);
        lcd7_set_backlight(p);
        cprintf("lcd: backlight %u%%\n", p > 100u ? 100u : p);
        return;
#endif
#if defined(CONFIG_BOARD_RP2350) && defined(CONFIG_PIOUSB_DP_GPIO)
    } else if (strcmp(cmd_line, "boardprobe") == 0) {
        boardprobe();
        return;
#endif
#if defined(CONFIG_BOARD_RP2350) && defined(CONFIG_UART1_BASE)
    } else if (strcmp(cmd_line, "uart1pins") == 0) {
        uart1_pin_test();
        return;
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "uart1test", 9) == 0) {
        unsigned ms = 0;
        for (const char *d = &cmd_line[9]; ; d++) {
            if (*d == ' ') continue;
            if (*d < '0' || *d > '9') break;
            ms = ms * 10u + (unsigned)(*d - '0');
        }
        uart1_wire_test(ms);
        return;
#endif
#endif
    } else if (strcmp(cmd_line, "net") == 0) {
        cmd_net_status();
        return;
    } else if (strcmp(cmd_line, "dhcp") == 0) {
        dhcp_start();
        return;
    } else if (strcmp(cmd_line, "sensor") == 0) {
        cmd_sensor("");
        return;
    } else if (strcmp(cmd_line, "power") == 0 || strncmp(cmd_line, "power ", 6) == 0) {
        power_cmd(cmd_line + 5);
        return;
#if defined(CONFIG_BOARD_ESP32P4)
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "audiotest") == 0 || strncmp(cmd_line, "audiotest ", 10) == 0) {
        extern void audiotest_cmd(const char *arg);
        audiotest_cmd(cmd_line + 9);
        return;
#endif
    } else if (strcmp(cmd_line, "volume") == 0 || strncmp(cmd_line, "volume ", 7) == 0) {
        extern void volume_cmd(const char *arg);
        volume_cmd(cmd_line + 6);
        return;
#endif
#if defined(CONFIG_BOARD_VISIONFIVE2)
    } else if (strcmp(cmd_line, "audio") == 0 || strncmp(cmd_line, "audio ", 6) == 0) {
        extern void audio_cmd(const char *arg);
        audio_cmd(cmd_line + 5);
        return;
    } else if (strcmp(cmd_line, "play") == 0 || strncmp(cmd_line, "play ", 5) == 0) {
        extern void play_cmd(const char *arg);
        play_cmd(cmd_line + 4);
        return;
    } else if (strcmp(cmd_line, "volume") == 0 || strncmp(cmd_line, "volume ", 7) == 0) {
        extern void volume_cmd(const char *arg);
        volume_cmd(cmd_line + 6);
        return;
    } else if (strcmp(cmd_line, "gemm") == 0 || strncmp(cmd_line, "gemm ", 5) == 0) {
        extern void gemm_cmd(const char *arg);
        gemm_cmd(cmd_line + 4);
        return;
#endif
    } else if (strcmp(cmd_line, "imu") == 0 || strncmp(cmd_line, "imu ", 4) == 0) {
        imu_cmd(cmd_line + 3);
        return;
    } else if (strcmp(cmd_line, "orient") == 0 || strncmp(cmd_line, "orient ", 7) == 0) {
        orient_cmd(cmd_line + 6);
        return;
    } else if (strncmp(cmd_line, "sensor ", 7) == 0) {
        cmd_sensor(&cmd_line[7]);
        return;
    } else if (strcmp(cmd_line, "script") == 0 || strncmp(cmd_line, "script ", 7) == 0) {
        cmd_script(cmd_line + 6);
        return;
    } else if (strcmp(cmd_line, "cardkb") == 0 || strncmp(cmd_line, "cardkb ", 7) == 0) {
        const char *a = cmd_line + 6;
        while (*a == ' ') a++;
        if (strcmp(a, "init") == 0) {
            cprintf(cardkb2_start() ? "cardkb: keyboard ready\n" : "cardkb: no keyboard answered at 0x5f\n");
        } else if (strncmp(a, "scope", 5) == 0) {
            unsigned long secs = 0;
            for (const char *q = a + 5; *q; q++) if (*q >= '0' && *q <= '9') secs = secs * 10u + (unsigned long)(*q - '0');
            cardkb2_scope((uint32_t)(secs ? secs : 5u) * 1000u);
        } else if (strcmp(a, "selftest") == 0) {
            cardkb2_selftest(true);
        } else if (*a == '\0') {
            cardkb2_print_status();
        } else {
            cprintf("usage: cardkb [init | scope [secs] | selftest]\n");
        }
        return;
    } else if (strcmp(cmd_line, "clcd") == 0 || strncmp(cmd_line, "clcd ", 5) == 0) {
        cmd_clcd(cmd_line + 4);
        return;
    } else if (strcmp(cmd_line, "mqttcfg") == 0) {
        cmd_mqttcfg(NULL);
        return;
    } else if (strncmp(cmd_line, "mqttcfg ", 8) == 0) {
        cmd_mqttcfg(&cmd_line[8]);
        return;
    } else if (strcmp(cmd_line, "mqttd") == 0) {
        cmd_mqttd("");
        return;
    } else if (strncmp(cmd_line, "mqttd ", 6) == 0) {
        cmd_mqttd(&cmd_line[6]);
        return;
    } else if (strcmp(cmd_line, "mqtt") == 0) {
        cmd_mqtt("");
        return;
    } else if (strncmp(cmd_line, "mqtt ", 5) == 0) {
        cmd_mqtt(&cmd_line[5]);
        return;
#if defined(CONFIG_SSH_CLIENT)
    } else if (strcmp(cmd_line, "ssh") == 0) {
        cmd_ssh("");
        return;
    } else if (strncmp(cmd_line, "ssh ", 4) == 0) {
        cmd_ssh(&cmd_line[4]);
        return;
    } else if (strcmp(cmd_line, "ssh-keygen") == 0) {
        cmd_ssh_keygen("");
        return;
    } else if (strncmp(cmd_line, "ssh-keygen ", 11) == 0) {
        cmd_ssh_keygen(&cmd_line[11]);
        return;
#endif
#if defined(CONFIG_GIT_CLIENT)
    } else if (strcmp(cmd_line, "git") == 0) {
        cmd_git("");
        return;
    } else if (strncmp(cmd_line, "git ", 4) == 0) {
        cmd_git(&cmd_line[4]);
        return;
#endif
    } else if (strcmp(cmd_line, "ntp") == 0) {
        cmd_ntp(NULL);
        return;
    } else if (strncmp(cmd_line, "ntp ", 4) == 0) {
        cmd_ntp(&cmd_line[4]);
        return;
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "net txtest", 10) == 0) {
        cmd_net_txtest(shell_trailing_uint(&cmd_line[10]));
        return;
#endif
    } else if (strncmp(cmd_line, "net listen", 10) == 0) {
        unsigned port = shell_trailing_uint(&cmd_line[10]);
        const char *rest = &cmd_line[10];
        while (*rest == ' ') rest++;
        if (*rest == '0') {
            tcp_unlisten();
            cprintf("net: no longer listening\n");
        } else if (tcp_listen((uint16_t)(port ? port : 564u)) == 0) {
            cprintf("net: listening for 9P on tcp/%u\n", port ? port : 564u);
        } else {
            cprintf("net: could not listen\n");
        }
        return;
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "net echotest", 12) == 0) {
        cmd_net_echotest(&cmd_line[12]);
        return;
#endif
    } else if (strncmp(cmd_line, "net udpecho", 11) == 0) {
        cmd_net_udpecho(shell_trailing_uint(&cmd_line[11]));
        return;
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "net rxtest", 10) == 0) {
        cmd_net_rxtest(shell_trailing_uint(&cmd_line[10]));
        return;
#endif
#if defined(CONFIG_BOARD_RP2350) && defined(CONFIG_ETH_CS_GPIO)
    } else if (strcmp(cmd_line, "net regs") == 0) {
        enc28j60_dump_regs();
        return;
#endif
#if defined(CONFIG_BOARD_RP2350) && defined(CONFIG_WL_CS_GPIO)
    } else if (strcmp(cmd_line, "wifi trace on") == 0 || strcmp(cmd_line, "wifi trace off") == 0) {
        extern bool g_event_trace;
        g_event_trace = (cmd_line[11] == 'o' && cmd_line[12] == 'n');
        cprintf("wifi: event trace %s\n", g_event_trace ? "on" : "off");
        return;
    } else if (strcmp(cmd_line, "wifi probe") == 0) {
        cprintf(cyw43_gspi_probe() ? "wifi: ready\n" : "wifi: no answer\n");
        return;
    } else if (strncmp(cmd_line, "wifi ", 5) == 0 && !cyw43_is_ready() &&
               strcmp(cmd_line, "wifi probe") != 0) {
        /* Everything except `wifi probe` needs the firmware running --
         * the radio does nothing until ~230 KB has been uploaded to it.
         * Say so once, here, rather than letting each subcommand fail
         * with a bus-level timeout the reader then has to interpret. */
        cprintf("wifi: the radio is not up yet -- run `wifi probe` first "
                "(it resets the chip and uploads its firmware)\n");
        return;
    } else if (strcmp(cmd_line, "wifi ap") == 0) {
        cprintf("wifi ap: %s, %u client%s\n", cyw43_ap_active() ? "up" : "down", (unsigned)cyw43_ap_clients(),
                cyw43_ap_clients() == 1 ? "" : "s");
    } else if (strcmp(cmd_line, "wifi ap stop") == 0) {
        setup_net_services_stop();
        cyw43_ap_stop();
        cyw43_sta_hold(false);
        dhcp_hold(false);
        cprintf("wifi ap: down\n");
    } else if (strncmp(cmd_line, "wifi ap start ", 14) == 0) {
        /* wifi ap start SSID PASSPHRASE [CHANNEL]: by hand, for trying the radio; the setup access point
         * (kernel/setup_ap.c) is what a node runs on its own. */
        char ssid[40], pass[72], chs[8] = "";
        int n = sscanf_3(cmd_line + 14, ssid, sizeof ssid, pass, sizeof pass, chs, sizeof chs);
        if (n < 2) { cprintf("usage: wifi ap start SSID PASSPHRASE [CHANNEL]\n"); return; }
        uint8_t ch = 0;
        for (const char *d = chs; *d >= '0' && *d <= '9'; d++) ch = (uint8_t)(ch * 10u + (uint8_t)(*d - '0'));
        cyw43_sta_hold(true);
        dhcp_hold(true);
        bool ok = cyw43_ap_start(ssid, pass, ch);
        if (ok) {
            static const uint8_t ip[4] = { 192, 168, 4, 1 }, mask[4] = { 255, 255, 255, 0 }, none[4] = { 0, 0, 0, 0 };
            net_set_address(ip, mask, none);
            static const dhcpd_config_t cfg = { .server_ip = { 192, 168, 4, 1 }, .mask = { 255, 255, 255, 0 },
                                                .first_ip = { 192, 168, 4, 10 }, .portal_uri = "http://192.168.4.1/" };
            if (setup_net_services_start(&cfg) != 0) cprintf("wifi ap: could not start the address server\n");
        } else {
            cyw43_sta_hold(false);
            dhcp_hold(false);
        }
        cprintf(ok ? "wifi ap: up as 192.168.4.1/24\n" : "wifi ap: could not start\n");
    } else if (strcmp(cmd_line, "wifi leave") == 0) {
        cprintf(cyw43_leave() ? "wifi: left\n" : "wifi: still associated\n");
        return;
    } else if (strncmp(cmd_line, "wifi join ", 10) == 0) {
        /* Explicit form: `wifi join <ssid> <64-hex-psk>`. Takes the
         * *derived* PSK, never a passphrase -- same rule as the stored
         * record (I6), so nothing here has to hash and nothing a
         * passphrase could leak is ever typed. Exists because the
         * identity store has no RP2350 backend yet (I7), so the stored
         * form below cannot work on this board.  */
        const char *a = &cmd_line[10];
        while (*a == ' ') a++;
        char ssid[NODE_WLAN_SSID_MAX + 1];
        uint32_t sl = 0;
        while (*a && *a != ' ' && sl < NODE_WLAN_SSID_MAX) ssid[sl++] = *a++;
        ssid[sl] = '\0';
        while (*a == ' ') a++;

        uint8_t psk[NODE_WLAN_PSK_LEN];
        uint32_t got = parse_hex_bytes(a, psk, sizeof(psk));
        if (sl == 0 || got != NODE_WLAN_PSK_LEN) {
            cprintf("usage: wifi join <ssid> <64-hex-char psk>\n");
            return;
        }
        bool ok = cyw43_join_wpa2(ssid, psk);
        memset(psk, 0, sizeof(psk));
        cprintf(ok ? "wifi: joined\n" : "wifi: join failed\n");
        return;
    } else if (strcmp(cmd_line, "wifi join") == 0) {
        /* Credentials come from the identity record (I6): the SSID and a
         * *derived* PSK. The passphrase was never stored, so there is
         * nothing here to leak and nothing to prompt for. */
        char ssid[NODE_WLAN_SSID_MAX + 1];
        uint8_t psk[NODE_WLAN_PSK_LEN];
        if (!node_wlan_ssid(ssid, sizeof(ssid))) {
            cprintf("wifi: no SSID stored (this board has no identity store). Use: wifi join <ssid> <64-hex psk>\n");
            return;
        }
        if (!node_wlan_psk(psk)) {
            cprintf("wifi: no PSK stored for \"%s\"\n", ssid);
            return;
        }
        bool ok = cyw43_join_wpa2(ssid, psk);
        memset(psk, 0, sizeof(psk));
        cprintf(ok ? "wifi: joined\n" : "wifi: join failed\n");
        return;
    } else if (strcmp(cmd_line, "wifi drop") == 0) {
        cyw43_link_drop();
        cprintf("wifi: carrier dropped -- the supervisor will rejoin\n");
        return;
    } else if (strncmp(cmd_line, "wifi recover", 12) == 0) {
        unsigned level = shell_trailing_uint(&cmd_line[12]);
        if (level == 0 || level > 3) level = 1;
        cprintf("wifi: recovery level %u%s\n", level,
                level == 3 ? " (reset + firmware reload, about a minute)" : "");
        cyw43_link_recover(level);
        return;
    } else if (strcmp(cmd_line, "wifi stats") == 0) {
        cprintf("wifi: rx ring high-water %u, %u frames dropped (ring full)\n",
                cyw43_rx_high_water(), cyw43_rx_overruns());
        cyw43_bus_stats_t b;
        cyw43_bus_stats(&b);
        cprintf("bus:  %lu frames written, %lu read\n"
                "      latched faults: %lu F2 read underflow, %lu F2 write overflow, %lu command error,\n"
                "      %lu data error, %lu F1 overflow, %lu data unavailable (%lu status reads failed)\n"
                "      receive drops: %lu short, %lu bad size word, %lu bad header length, %lu bad BDC, "
                "%lu too long\n"
                "      transmit credit: %lu waits, %lu gave up\n",
                (unsigned long)b.tx_frames, (unsigned long)b.rx_frames,
                (unsigned long)b.rd_underflow, (unsigned long)b.wr_overflow, (unsigned long)b.command_error,
                (unsigned long)b.data_error, (unsigned long)b.f1_overflow, (unsigned long)b.data_unavailable,
                (unsigned long)b.reg_read_failed,
                (unsigned long)b.rx_short, (unsigned long)b.rx_bad_size, (unsigned long)b.rx_bad_hdr_len,
                (unsigned long)b.rx_bad_bdc, (unsigned long)b.rx_too_long,
                (unsigned long)b.credit_waits, (unsigned long)b.credit_timeouts);
        if (b.chip_valid)
            cprintf("chip: rx %lu good, %lu bad; tx %lu good, %lu bad (after retries)\n",
                    (unsigned long)b.chip_rx_good, (unsigned long)b.chip_rx_bad,
                    (unsigned long)b.chip_tx_good, (unsigned long)b.chip_tx_bad);
        else
            cprintf("chip: packet counters not available\n");
        return;
    } else if (strncmp(cmd_line, "wifi led", 8) == 0) {
        /* The LED is on the wireless chip's own GPIO 0, so this only does
         * anything once `wifi probe` has the firmware running -- which is
         * the point: it is the one check that exercises the whole stack,
         * bus through firmware through ioctl, and reports by lighting up. */
        const char *arg = &cmd_line[8];
        while (*arg == ' ') arg++;
        if (strcmp(arg, "on") == 0) {
            cprintf(cyw43_led_set(true) ? "wifi: led on\n" : "wifi: led failed\n");
        } else if (strcmp(arg, "off") == 0) {
            cprintf(cyw43_led_set(false) ? "wifi: led off\n" : "wifi: led failed\n");
        } else {
            for (int i = 0; i < 6; i++) {
                if (!cyw43_led_set((i & 1) == 0)) {
                    cprintf("wifi: led failed\n");
                    return;
                }
                time_delay_us(300000);
            }
            cprintf("wifi: blinked\n");
        }
        return;
#endif
#if defined(CONFIG_LLP)
    } else if (strcmp(cmd_line, "llp") == 0) {
        llp_node_print_status();
        return;
    } else if (strcmp(cmd_line, "llp loop on") == 0 || strcmp(cmd_line, "llp loop off") == 0) {
        llp_node_set_loop(cmd_line[10] == 'n');
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "llp bench") == 0 || strncmp(cmd_line, "llp bench ", 10) == 0) {
        /* llp bench [count [size]], decimal */
        const char *p = cmd_line + 9;
        uint32_t count = dec_word(&p), size = dec_word(&p);
        llp_node_bench(count ? count : 1000u, size ? size : 1514u);
        return;
#endif
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "llp soak ", 9) == 0) {
        /* llp soak seconds [size], decimal */
        const char *p = cmd_line + 8;
        uint32_t secs = dec_word(&p), size = dec_word(&p);
        llp_node_soak(secs ? secs : 600u, size ? size : 1514u);
        return;
#endif
    } else if (strcmp(cmd_line, "llp host") == 0 || strncmp(cmd_line, "llp host ", 9) == 0) {
        /* llp host [baud]: a rate for a serial channel (the RP2350's UART0) */
        const char *p = cmd_line + 8;
        uint32_t baud = dec_word(&p);
        if (baud) llp_node_set_uart_baud(baud);
        llp_node_start(LLP_NODE_HOST);
        return;
    } else if (strcmp(cmd_line, "llp radio") == 0 || strcmp(cmd_line, "llp modem") == 0) {
        llp_node_start(LLP_NODE_RADIO);
        return;
    } else if (strcmp(cmd_line, "llp radio uart") == 0 || strncmp(cmd_line, "llp radio uart ", 15) == 0) {
        /* llp radio uart [baud]: the C6's UART0 (TX/RX) instead of its USB */
        const char *p = cmd_line + 14;
        uint32_t baud = dec_word(&p);
        llp_node_set_uart_baud(baud ? baud : 115200u);
        llp_node_start(LLP_NODE_RADIO);
        return;
#endif
    } else if (strcmp(cmd_line, "ota") == 0) {
        cmd_ota(NULL);
        return;
    } else if (strcmp(cmd_line, "board") == 0) {
        cmd_board();
        return;
#if defined(CONFIG_TLS_SERVER)
    } else if (strcmp(cmd_line, "tls") == 0 || strncmp(cmd_line, "tls ", 4) == 0) {
        cmd_tls(cmd_line[3] ? &cmd_line[4] : NULL);
        return;
#endif
    } else if (strcmp(cmd_line, "httpd") == 0 || strncmp(cmd_line, "httpd ", 6) == 0) {
        cmd_httpd(cmd_line[5] ? &cmd_line[6] : NULL);
        return;
    } else if (strcmp(cmd_line, "setup") == 0 || strncmp(cmd_line, "setup ", 6) == 0) {
        cmd_setup(cmd_line[5] ? &cmd_line[6] : NULL);
        return;
    } else if (strcmp(cmd_line, "otakey") == 0 || strncmp(cmd_line, "otakey ", 7) == 0) {
        cmd_otakey(cmd_line[6] ? &cmd_line[7] : NULL);
        return;
    } else if (strcmp(cmd_line, "p9key") == 0) {
        cmd_p9key(NULL);
        return;
    } else if (strncmp(cmd_line, "p9key ", 6) == 0) {
        cmd_p9key(&cmd_line[6]);
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "p9authselftest") == 0) {
        p9_auth_selftest();
        return;
#endif
    } else if (strcmp(cmd_line, "p9auth") == 0) {
        cmd_p9auth(NULL);
        return;
    } else if (strncmp(cmd_line, "p9auth ", 7) == 0) {
        cmd_p9auth(&cmd_line[7]);
        return;
    } else if (strcmp(cmd_line, "p9share") == 0) {
        cmd_p9share(NULL);
        return;
    } else if (strncmp(cmd_line, "p9share ", 8) == 0) {
        cmd_p9share(&cmd_line[8]);
        return;
    } else if (strcmp(cmd_line, "pmpinfo") == 0) {
        pmp_report();
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "usertest") == 0) {
        cmd_usertest(-1);
        return;
#endif
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "usertest ", 9) == 0) {
        cmd_usertest(shell_hart_arg(&cmd_line[9]));
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "isolationtest") == 0) {
        cmd_usertest_isolation(-1);
        return;
#endif
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "isolationtest ", 14) == 0) {
        cmd_usertest_isolation(shell_hart_arg(&cmd_line[14]));
        return;
#endif
#if defined(CONFIG_BOARD_RP2350)
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "heartbeatisotest") == 0) {
        cmd_heartbeat_isolation_test();
        return;
#endif
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_TM1638
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "tm1638isotest") == 0) {
        cmd_tm1638_isolation_test();
        return;
#endif
#endif
#if defined(CONFIG_BOARD_RP2350)
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "i2cisotest") == 0) {
        cmd_i2c_isolation_test();
        return;
#endif
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_ST7735
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "st7735isotest") == 0) {
        cmd_st7735_isolation_test();
        return;
#endif
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_SPISD
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "blkisotest") == 0) {
        cmd_blk_isolation_test();
        return;
#endif
#endif
#if defined(CONFIG_BOARD_RP2350)
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "uartisotest") == 0) {
        cmd_uart_isolation_test();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "usbisotest") == 0) {
        cmd_usb_isolation_test();
        return;
#endif
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_PICO_CLOCK_GREEN
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "clockisotest") == 0) {
        cmd_clock_isolation_test();
        return;
#endif
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "deputytest") == 0) {
        cmd_deputytest(-1);
        return;
#endif
#if CONFIG_DEV
    } else if (strncmp(cmd_line, "deputytest ", 11) == 0) {
        cmd_deputytest(shell_hart_arg(&cmd_line[11]));
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "chanechotest") == 0) {
        cmd_chan_echo_test();
        return;
#endif
    } else if (strcmp(cmd_line, "pmpdump") == 0) {
        pmp_dump();
        return;
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "preempttest") == 0) {
        cmd_preempttest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "priotest") == 0) {
        cmd_priotest();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "priostress") == 0) {
        cmd_priostress();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "taskdemo") == 0) {
        cmd_taskdemo();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "sizedtaskdemo") == 0) {
        cmd_sizedtaskdemo();
        return;
#endif
#if CONFIG_DEV
    } else if (strcmp(cmd_line, "ballocdemo") == 0) {
        cmd_ballocdemo();
        return;
#endif
    } else if (strcmp(cmd_line, "uartstats") == 0) {
        /* Driver task verify: exposes
         * uart_write_call_count() so a test can confirm console output
         * generates chan_call() traffic on the order of messages/lines,
         * not characters -- the property the batching redesign exists to
         * guarantee. */
        printk("[UartStats] write_calls=%u irqs=%u rx_wakes=%u\n",
               uart_write_call_count(), uart_irq_count(), uart_irq_rx_wakes());
        /* The TX half, split onto its own line so the existing tests' exact
         * matches on the line above keep working. See uart_irq_tx_arms() in
         * drivers/include/drivers/uart.h for how to read the three together. */
        printk("[UartStats] tx_arms=%u tx_wakes=%u tx_seen=%u\n",
               uart_irq_tx_arms(), uart_irq_tx_wakes(), uart_irq_tx_seen());
        /* Received bytes the hardware dropped. Its own line for the same
         * reason the TX half has one: the exact matches above keep working. */
        printk("[UartStats] rx_overruns=%u\n", uart_rx_overruns());
#if defined(CONFIG_BOARD_ESP32P4) && defined(CONFIG_USBJTAG_BASE)
        printk("[UartStats] usb_dropped=%u (console bytes no USB host read)\n", uart_usj_dropped());
#endif
        return;
    } else if (strcmp(cmd_line, "blkstats") == 0) {
        /* Driver task verify: exposes blk_task_call_count() so a test can confirm the sdblk/blk
         * task is genuinely serving requests (a nonzero, growing count)
         * rather than every caller silently using the direct-hardware
         * fallback the whole time.
         *
         * Defined by whichever block driver the target builds --
         * drivers/spisd_rp2350.c, drivers/virtio_blk.c, or (since 35.3)
         * drivers/sdmmc_esp32p4.c, which is why this used to be absent on
         * the P4 and no longer is. */
#if defined(CONFIG_BOARD_ESP32C6)
        printk("[BlkStats] no block device on this board\n");   /* nothing defines blk_task_call_count() here */
#else
        printk("[BlkStats] calls=%u\n", blk_task_call_count());
#endif
        return;
#if defined(CONFIG_BOARD_RP2350)
    } else if (strncmp(cmd_line, "i2cdiag", 7) == 0) {
        {
            extern void i2c_rp2350_diag_bus(uint8_t bus, uint8_t addr, uint8_t reg);
            unsigned bus = 0, a = 0x76, r = 0xd0;
            const char *p = cmd_line + 7;
            while (*p == ' ') p++;
            unsigned v[3] = { 0, 0, 0 };
            int n_args = 0;
            while (*p && n_args < 3) {
                while (*p == ' ') p++;
                if (!*p) break;
                v[n_args] = 0;
                while (*p && *p != ' ') {
                    v[n_args] = v[n_args] * 16u + (unsigned)((*p <= '9') ? *p - '0' : (*p | 32) - 'a' + 10);
                    p++;
                }
                n_args++;
            }
            if (n_args == 3) {
                bus = v[0]; a = v[1]; r = v[2];
            } else if (n_args == 2) {
                bus = 0; a = v[0]; r = v[1];
            } else if (n_args == 1) {
                bus = 0; a = v[0]; r = 0xd0;
            }
            i2c_rp2350_diag_bus((uint8_t)bus, (uint8_t)a, (uint8_t)r);
        }
        return;
#endif
    } else if (strcmp(cmd_line, "i2cstats") == 0) {
        /* Driver task verify: exposes i2c_task_call_count() so a test can confirm the shared
         * RTC/EEPROM task is genuinely serving requests, same reasoning as
         * blkstats above. */
        i2c_fail_counts_t f;
        i2c_fail_counts(&f);
        printk("[I2cStats] calls=%u no_turn=%u nack=%u timeout=%u arb_lost=%u incomplete=%u"
               " last=0x%02x int=0x%08x %u us\n",
               i2c_task_call_count(), f.no_turn, f.nack, f.timeout, f.arb_lost, f.incomplete,
               (unsigned)f.last_addr, (unsigned)f.last_int, (unsigned)f.last_us);
        return;
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_ST7735
    } else if (strcmp(cmd_line, "st7735stats") == 0) {
        // Driver task verify: same
        // reasoning as blkstats/i2cstats above.
        printk("[St7735Stats] calls=%u\n", st7735_task_call_count());
        return;
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_TM1638
    } else if (strcmp(cmd_line, "tm1638stats") == 0) {
        printk("[Tm1638Stats] calls=%u\n", tm1638_task_call_count());
        return;
#endif
#if defined(CONFIG_BOARD_RP2350) && CONFIG_ENABLE_PICO_CLOCK_GREEN
    } else if (strcmp(cmd_line, "clockstats") == 0) {
        printk("[ClockStats] calls=%u\n", pico_clock_green_task_call_count());
        return;
#endif
    } else if (strcmp(cmd_line, "klog") == 0) {
        cmd_klog(NULL);
        return;
    } else if (strncmp(cmd_line, "klog ", 5) == 0) {
        cmd_klog(&cmd_line[5]);
        return;
    }


    /* Direct S-Expression evaluation if line starts with '(' */
    if (*cmd_line == '(') {
        lisp_lock();
        lisp_val_t *res = lisp_eval_string(cmd_line);
        if (res) {
            if (res->type != LISP_NIL) {
                cprintf("=> ");
                lisp_print(res);
                cprintf("\n");
            } else {
                cprintf("\n");
            }
        }
        lisp_unlock();
        return;
    }


    /* Single token variable or evaluation lookup */
    bool has_space = false;
    for (const char *c = cmd_line; *c; c++) {
        if (*c == ' ' || *c == '\t') { has_space = true; break; }
    }

    /* A bare word that names a program on the search path runs it (C1).
     *
     * Precedence is builtins, then the path, then Lisp -- and the order is
     * the interesting part:
     *
     *   Builtins first, so that until `cc` and `e` actually become
     *   executables (C6/C7) the compiled-in versions keep working. When a
     *   builtin is replaced by a binary its `else if` arm has to go in the
     *   same change, or the builtin silently shadows the new file and the
     *   extraction looks like it did nothing.
     *
     *   The path before Lisp, because at a shell prompt a bare word means
     *   "run this". The cost is that a program shadows a Lisp variable of the
     *   same name, which is the usual shell trade and only bites if someone
     *   ships a binary named after their variable.
     *
     *   Anything containing a '/' is skipped entirely: a path typed out in
     *   full is an instruction to run exactly that file, never a name to be
     *   searched for. That is what makes a specific build always reachable
     *   even when a higher-priority volume shadows its name.
     */
    if (cmd_line[0] != '(') {
        /* Split off the first word and treat the rest as arguments (C3).
         * argv[0] is the name as typed, which is what a program expects and
         * what the loader deliberately does not invent for itself. */
        char argbuf[256];
        char *argp[USER_ARGV_LIMIT];
        int argn = 0;
        {
            uint32_t n = 0;
            while (cmd_line[n] && n < sizeof(argbuf) - 1) { argbuf[n] = cmd_line[n]; n++; }
            argbuf[n] = '\0';
        }
        char *q = argbuf;
        while (*q && argn < USER_ARGV_LIMIT) {
            while (*q == ' ' || *q == '\t') *q++ = '\0';
            if (!*q) break;
            argp[argn++] = q;
            while (*q && *q != ' ' && *q != '\t') q++;
        }

        bool name_has_slash = false;
        for (const char *c = argn ? argp[0] : ""; *c; c++) {
            if (*c == '/') { name_has_slash = true; break; }
        }

        if (argn > 0 && !name_has_slash) {
            const char *bin_name = (strcmp(argp[0], "python") == 0) ? "mpy" : argp[0];
            char prog[128];
            if (path_resolve("bin", bin_name, ".elf", prog, sizeof(prog)) == 0) {
                int ret = elf_load_and_run_argv(prog, argn, (const char *const *)argp);
                g_shell_last_status = ret;
                lisp_canvas_reset();
                return;
            }
        } else if (argn > 0 && name_has_slash) {
            int fd = vfs_open(argp[0], VFS_O_READ);
            if (fd >= 0) {
                vfs_close(fd);
                int ret = elf_load_and_run_argv(argp[0], argn, (const char *const *)argp);
                g_shell_last_status = ret;
                lisp_canvas_reset();
                return;
            }
        }
    }

    if (!has_space && strcmp(cmd_line, "ls") != 0 &&
        strcmp(cmd_line, "ps") != 0 &&
        strcmp(cmd_line, "meminfo") != 0 &&
        strcmp(cmd_line, "version") != 0 &&
        strcmp(cmd_line, "df") != 0 &&
        strcmp(cmd_line, "top") != 0 &&
        strcmp(cmd_line, "date") != 0 &&
        strcmp(cmd_line, "time") != 0 &&
        strcmp(cmd_line, "i2c") != 0) {
        lisp_lock();
        lisp_val_t *res = lisp_eval_string(cmd_line);
        /* A bare name that resolves to something callable (a primitive
         * or a user-defined lambda) rather than a plain value -- found
         * live, not theoretical: a zero-argument command with no
         * dedicated shell alias (e.g. `chess-console`) evaluated as a
         * bare symbol lookup and printed the closure object itself
         * (`=> <#primitive>`) instead of ever running, silently doing
         * nothing. Standard Lisp semantics (a bare symbol is just a
         * reference, not a call) are exactly right for a plain value --
         * typing a variable's name to see what it holds is a real,
         * intentional REPL feature this must not break -- but for
         * something callable the user is at a *shell* prompt and almost
         * certainly meant to invoke it, the same as every other bare
         * command does via the POSIX->S-expr wrap below. The lookup
         * above has no side effects (it never called anything, only
         * looked up the binding), so re-evaluating as a proper zero-
         * argument call is safe -- nothing runs twice. */
        if (res && (res->type == LISP_PRIMITIVE || res->type == LISP_LAMBDA)) {
            char call[600];
            int n = 0;
            call[n++] = '(';
            for (const char *p = cmd_line; *p && n < (int)sizeof(call) - 2; p++) {
                call[n++] = *p;
            }
            call[n++] = ')';
            call[n] = '\0';
            res = lisp_eval_string(call);
        }
        if (res && res->type != LISP_NIL) {
            cprintf("=> ");
            lisp_print(res);
            cprintf("\n");
            lisp_unlock();
            return;
        }
        lisp_unlock();
    }



    /* POSIX/Plan9 command -> S-Expression transformer.
     *
     * Every write goes through sb_putc() so a long or adversarial command
     * line degrades to a clean "too long" rejection instead of walking off
     * the end of sexpr[] -- the delimiter/quote writes below used to be
     * unguarded while only content-character writes were bounds-checked,
     * which let e.g. `ls` followed by ~160 short tokens smash the stack
     * (see B2 in plan/completed/2026-08-07_review_and_remediation.md). */
    char sexpr[512];
    sexpr_buf_t sb;
    sb_init(&sb, sexpr, sizeof(sexpr));
    sb_putc(&sb, '(');

    const char *p = cmd_line;
    /* Verb */
    while (*p && *p != ' ' && *p != '\t') {
        sb_putc(&sb, *p);
        p++;
    }

    /* Special case: write <path> <payload...> */
    if (strncmp(cmd_line, "write ", 6) == 0) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p) {
            sb_putc(&sb, ' ');
            sb_putc(&sb, '"');
            while (*p && *p != ' ' && *p != '\t') {
                sb_putc(&sb, *p);
                p++;
            }
            sb_putc(&sb, '"');
            while (*p == ' ' || *p == '\t') p++;
            if (*p) {
                sb_putc(&sb, ' ');
                sb_putc(&sb, '"');
                while (*p) {
                    if (*p == '"') {
                        sb_putc(&sb, '\\');
                        sb_putc(&sb, '"');
                    } else {
                        sb_putc(&sb, *p);
                    }
                    p++;
                }
                sb_putc(&sb, '"');
            }
        }
    } else {
        /* General argument tokenizer */
        while (*p) {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '\0') break;

            /* "a b" is one argument: a name with spaces (`ls "/sd0/My Notes"`). */
            sb_putc(&sb, ' ');
            bool quoted = (*p == '"');
            if (quoted) p++;
            sb_putc(&sb, '"');
            while (*p) {
                if (quoted && *p == '"') {
                    p++;
                    break;
                } else if (!quoted && (*p == ' ' || *p == '\t')) {
                    break;
                }
                sb_putc(&sb, *p++);
            }
            sb_putc(&sb, '"');
        }
    }

    sb_putc(&sb, ')');
    sexpr[sb.idx] = '\0';

    if (sb.overflowed) {
        cprintf("lsh: command line too long, ignored\n");
        return;
    }

    /* Evaluate translated S-Expression in Lisp engine */
    lisp_lock();
    lisp_val_t *res = lisp_eval_string(sexpr);
    if (res) {
        if (res->type != LISP_NIL) {
            cprintf("=> ");
            lisp_print(res);
            cprintf("\n");
        } else {
            cprintf("\n");
        }
    }
    lisp_unlock();
}


/* single task: polled only from the boot shell's readline idle hook. */
static bool     s_serial_cmd_seen  = false;
#if defined(LCDTERM_PRESENT) && defined(TOUCH_PRESENT)
static bool     s_boot_kbd_checked = false;
#endif

static void launcher_app_worker(void *arg) {
    char *cmd = (char *)arg;
    if (cmd) {
        parse_and_eval_cmd(cmd);
        balloc_free(cmd);
    }
}

#if defined(LCDTERM_PRESENT) && defined(TOUCH_PRESENT)
static void launcher_open_cb(void *arg) { (void)arg; (void)launcher_open(); }
#endif

static void shell_idle_poll(void) {
    lisp_canvas_poll();

#if defined(LCDTERM_PRESENT) && defined(TOUCH_PRESENT)
    /* At boot, no keyboard and nothing typed on the serial line: the
     * launcher, for touch. Keyboards coming and going later are the
     * console's (WIN_EV_INPUT_MODE). */
    if (!s_boot_kbd_checked && time_get_ms() >= 1500u) {
        s_boot_kbd_checked = true;
        if (touch_found() && !usbkbd_is_present() && !s_serial_cmd_seen && !launcher_is_active())
            view_post_call(launcher_open_cb, NULL);
    }
#endif

    shell_check_launcher_exec();
    settings_poll();
}

void shell_check_launcher_exec(void) {
    char touch_cmd[64];
    if (launcher_poll_exec(touch_cmd, sizeof(touch_cmd))) {
        size_t len = strlen(touch_cmd) + 1;
        char *cmd_copy = (char *)balloc_alloc((uint32_t)len);
        if (cmd_copy) {
            memcpy(cmd_copy, touch_cmd, len);
            int pid = task_create_sized("app", launcher_app_worker, cmd_copy, VTERM_SHELL_STACK_PAGES);
            if (pid < 0) {
                parse_and_eval_cmd(cmd_copy);
                balloc_free(cmd_copy);
            } else {
                task_set_vterm(pid, 0);
            }
        } else {
            parse_and_eval_cmd(touch_cmd);
        }
    }
}

void shell_run(void) {
    char buf[512];
    line_editor_init();
    line_editor_load_history(10);
    settings_load();
    launcher_init();
    view_start();

    /* Hand the console to the log consumer and drain all boot logs before the shell banner */
    klogd_start();
    klog_drain();

    cprintf("\nLugalOS Interactive Console Shell (`lsh`)\n");
    {
        char line[160];
        board_info_line(line, sizeof line);
        cprintf("%s\n", line);
    }
    cprintf("Type 'help' for commands, 'cat /proc/ps' for tasks, 'ls /dev/' for devices.\n");

    /* 37.5a: while the prompt waits for a key, a program that lost its
     * canvas (a hotkey changed the split) redraws it -- not only after the
     * next Enter. */
    readline_set_idle(shell_idle_poll);

    while (1) {
        /* 37.1: back at the prompt, the shell is what is running. 37.3b:
         * and a program that lost its canvas gets to redraw it. */
        console_set_title("lsh");
        shell_idle_poll();
        int idx = readline_interactive("lsh> ", buf, sizeof(buf));
        if (idx <= 0) continue;
        s_serial_cmd_seen = true;
        /* The Lisp engine's
         * one safe point to collect garbage at -- see lisp_gc_safepoint()'s
         * declaration in user/lisp/include/lisp.h. This loop qualifies for
         * the same reason lisp_repl()'s own loop does: a fresh top-level
         * command each iteration, driven by raw interactive input, never
         * itself nested inside another expression's still-in-progress
         * evaluation. */
        lisp_gc_safepoint();
        parse_and_eval_cmd(buf);
        klog_drain();
    }
}

void shell_worker_task_entry(void *arg) {
    int vid = (int)(intptr_t)arg;
    task_set_vterm(sched_current_pid(), vid);

    char buf[512];
    cprintf("\nLugalOS Interactive Console Shell (`lsh`) [terminal %d]\n", vid);
    cprintf("Type 'help' for commands, 'cat /proc/ps' for tasks, 'exit' to close.\n");

    int me = sched_current_pid();
    while (1) {
        /* Closed under us: the vterm is gone, or the slot already belongs to
         * a new terminal and this task was orphaned (vterm_destroy()). */
        vterm_t *vt = vterm_get(vid);
        if (!vt || task_get_vterm(me) != vid) break;
        console_set_title(vt->title);
        lisp_canvas_poll();
        int idx = readline_interactive("lsh> ", buf, sizeof(buf));
        if (idx <= 0) continue;
        lisp_gc_safepoint();
        if (strcmp(buf, "exit") == 0) {
            cprintf("[lsh] exiting terminal %d\n", vid);
            break;
        }
        parse_and_eval_cmd(buf);
    }

    if (task_get_vterm(me) == vid) vterm_destroy(vid);
    task_exit();
}

void shell_exec(const char *cmd_line) {
    if (!cmd_line) return;
    parse_and_eval_cmd(cmd_line);
}

/* The pager's entry points, each holding g_pager_session. */
static void pager_view_file(const char *initial_resource, bool is_topic, const char *initial_title, const char *subheading) {
    if (!session_claim(&g_pager_session, "help")) return;
    pager_view_file_locked(initial_resource, is_topic, initial_title, subheading);
    session_release(&g_pager_session);
}

static void cmd_help_topic(const char *topic, const char *subheading) {
    if (!session_claim(&g_pager_session, "help")) return;
    cmd_help_topic_locked(topic, subheading);
    session_release(&g_pager_session);
}

static void cmd_gem(const char *arg) {
    if (!session_claim(&g_pager_session, "help")) return;
    cmd_gem_locked(arg);
    session_release(&g_pager_session);
}

static void cmd_md(const char *arg) {
    if (!session_claim(&g_pager_session, "help")) return;
    cmd_md_locked(arg);
    session_release(&g_pager_session);
}

static void cmd_more(const char *path) {
    if (!session_claim(&g_pager_session, "help")) return;
    cmd_more_locked(path);
    session_release(&g_pager_session);
}
