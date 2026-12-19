#include "lugalos_config.h"
#include "arch/trap.h"
#include "arch/csr.h"
#include "arch/elf.h"
#include "kernel/printk.h"
#include "kernel/hart.h"
#include "kernel/console.h"
#include "drivers/uart.h"
#include "kernel/ipc.h"
#include "kernel/chan.h"
#include "kernel/sched.h"
#include "kernel/lock.h"
#include "kernel/irq.h"
#include "kernel/uaccess.h"
#include "kernel/ticker.h"
#include "kernel/devirq.h"
#include "kernel/time.h"
#include "kernel/palloc.h"
#include "drivers/lcdterm.h"
#include <stdbool.h>
#include "fs/vfs.h"
#include "fs/vfs_ufd.h"
#if defined(CONFIG_KOBJ)
#include "kernel/kobj_sys.h"
#endif

#if defined(CONFIG_BOARD_RP2350)
#include "drivers/usb_cdc.h"
#include "arch/rp2350_bootrom.h"
#endif
#if defined(CONFIG_BOARD_ESP32P4)
#include "arch/esp32p4_intr.h"
/* U5: CONFIG_L2_CACHE_KB, the single statement of the L2 cache size. Without
 * this include the #if below sees an undefined macro as 0 and rejects every
 * legal value -- which is how it was caught. */
#include "lugalos_config.h"
#endif

#if defined(CONFIG_BOARD_ESP32C6)
#include "arch/esp32c6_intr.h"
#include "lugalos_config.h"
#endif

#if defined(CONFIG_BOARD_RP2350) || defined(CONFIG_BOARD_ESP32P4) || defined(CONFIG_BOARD_ESP32C6)
/* These boards reach memory-mapped controller registers from this file; the
 * QEMU targets use their own casts inline in the PLIC helpers below. */
#define REG(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#endif

/* SYS_CHAN_SERVE_WAIT/
 * _REPLY's own kernel-side scratch buffer, shared by every U-mode driver
 * task's serve loop (SYS_CHAN_SERVE_WAIT/_REPLY cases below). Grown from
 * the original 256 bytes (U-mode) because drivers/spisd_rp2350.c's
 * blk moves whole 512-byte SD sectors -- even a single sector already
 * overflows 256 bytes before counting its 9-byte header. Sized to one
 * sector (512) plus 64 bytes of header/opcode headroom, comfortably
 * covering blk's 521-byte request (BLK_HDR_LEN 9 + 512) and every other
 * driver's much smaller messages -- not sized past a single block
 * transfer, since drivers/spisd_rp2350.c's own chunking keeps every wire
 * message capped at one sector regardless of caller-requested count. */
#define CHAN_SERVE_KBUF_CAP 576
/* SYS_READ_FILE / SYS_WRITE_FILE's limit per call, unchanged since the data
 * was staged in a 512-byte static buffer. */
#define SYS_FILE_DATA_MAX 512u

/* identifying which external IRQ
 * fired is genuinely different hardware on each target -- there is no Rule 0
 * to apply here, only real controllers. What sits above this (devirq.h) is
 * arch-independent; this is the seam.
 *
 * The discriminator is CONFIG_BOARD_RP2350, deliberately NOT CONFIG_MODE_M:
 * QEMU RV32 is also CONFIG_MODE_M (a plain M-mode target, no S-mode
 * transition -- see entry.S), but it is not RP2350 and has none of Hazard3's
 * Xh3irq CSRs. Conflating "M-mode" with "Hazard3" here is exactly the
 * mistake that would make QEMU hide a real RP2350 divergence in the other
 * direction: not "QEMU is more permissive than hardware" but "QEMU is a
 * different CPU than hardware", and an meinext read on QEMU RV32 is an
 * illegal instruction, not a hardware validation of anything. Found by
 * exactly that: RV32 hung during boot the first time this shipped gated on
 * CONFIG_MODE_M, while RV64 (CONFIG_MODE_S, never reaches this branch) was
 * unaffected -- the asymmetry was the tell. */
#if defined(CONFIG_BOARD_RP2350)
/* Hazard3's Xh3irq external interrupt array (RP2350 datasheet §3.6.7.5
 * region; register layout confirmed against the Pico SDK's own
 * hardware/regs/rvcsr.h and hardware_irq/irq.c rather than guessed --
 * exactly the kind of RP2350-specific register work this tree has gotten
 * wrong before by not doing that (mem_domain.c's erratum E6 notes).
 *
 * meinext, plain-read (no UPDATE bit): bit 31 (NOIRQ) set means nothing is
 * both pending and enabled; otherwise bits [10:2] hold the IRQ number,
 * pre-shifted by 2 for a jump table this kernel does not use. UPDATE (bit 0)
 * is what the Pico SDK's own vectored dispatch writes to advance
 * meicontext's preemption-priority floor -- deliberately never written here:
 * this kernel has one flat interrupt priority, the same way the timer
 * interrupt is already handled with no nesting, so there is no floor to
 * track. A bare read has no side effect beyond returning the current
 * pending+enabled IRQ, which is all this needs. */
static inline uint32_t meinext_irq(bool *valid) {
    uintptr_t v;
    __asm__ __volatile__("csrr %0, 0xbe4" : "=r"(v)); /* RVCSR_MEINEXT */
    *valid = (v & 0x80000000u) == 0;
    return (uint32_t)((v >> 2) & 0x1ffu);
}
#elif defined(CONFIG_BOARD_ESP32C6)
/* ESP32-C6: the interrupt matrix and "PLIC_MX", 45.4.3.
 * See arch/esp32c6_intr.h for the shape of it. Register layout from IDF's
 * soc/esp32c6/register/soc/plic_reg.h and interrupt_matrix_reg.h.
 *
 * Enable, type and clear are one bit per line; priority is a word per line at
 * +0x10; the threshold is at +0x90. A pending *level* interrupt follows its
 * peripheral, so the driver's ISR clearing its own source is the acknowledge. */
#define C6_PLIC_BASE        0x20001000UL
#define C6_PLIC_ENABLE      (*(volatile uint32_t *)(C6_PLIC_BASE + 0x00UL))
#define C6_PLIC_TYPE        (*(volatile uint32_t *)(C6_PLIC_BASE + 0x04UL))   /* 0 level, 1 edge */
#define C6_PLIC_CLEAR       (*(volatile uint32_t *)(C6_PLIC_BASE + 0x08UL))   /* edge pending */
#define C6_PLIC_PRI(n)      (*(volatile uint32_t *)(C6_PLIC_BASE + 0x10UL + 4UL * (n)))
#define C6_PLIC_THRESH      (*(volatile uint32_t *)(C6_PLIC_BASE + 0x90UL))
#define C6_INTMTX_MAP(src)  (*(volatile uint32_t *)(0x60010000UL + 4UL * (src)))

int esp32c6_intmtx_route(uint32_t src, uint32_t line) {
    if (line < ESP32C6_IRQ_MIN || line > ESP32C6_IRQ_MAX || ((1u << line) & ESP32C6_IRQ_RESERVED_MASK)) {
        printk("[INTC] route refused: line %u is reserved or out of range\n", (unsigned)line);
        return -1;
    }
    C6_INTMTX_MAP(src) = line;
    return 0;
}
#elif defined(CONFIG_BOARD_ESP32P4)
/* ESP32-P4: the CLIC, E3.
 *
 * Not the standard one. IDF gates on CONFIG_ESP32P4_SELECTS_REV_LESS_V3 and
 * this board is v1.3, so: the interrupt threshold is a memory-mapped
 * register rather than the mintthresh CSR, and mintstatus sits at 0x346
 * instead of 0xFB1 (components/soc/esp32p4/include/soc/interrupt_reg.h says
 * both, in those words). Neither CSR is read here -- this kernel has one
 * flat interrupt priority and never asks what level it is running at -- but
 * they are why "write it against the CLIC specification" would have been
 * the wrong instruction to follow.
 *
 * Layout from TRM section 2.9.2.6's register summary, cross-checked against
 * IDF's soc/clic_reg.h, which describes the same registers through a
 * word-wide view (CLIC_INT_CTRL_REG(i): IP bit 0, IE bit 8, SHV bit 16,
 * TRIG [18:17], MODE [23:22], CTL [31:24]). Two independent descriptions
 * that agree, which is section 3.2's rule about not inferring register
 * layouts satisfied twice over.
 *
 * The per-interrupt registers are byte-sized and the TRM says so explicitly
 * ("clicintip[i], clicintie[i], clicintattr[i] and clicintctl[i] registers
 * are all byte sized"), so they are accessed as bytes here. */
#define P4_CLIC_BASE        0x20800000UL
#define P4_CLIC_CFG         (P4_CLIC_BASE + 0x0000UL)  /* mcliccfg          */
#define P4_CLIC_INFO        (P4_CLIC_BASE + 0x0004UL)  /* clicinfo (RO)     */
#define P4_CLIC_THRESH      (P4_CLIC_BASE + 0x0008UL)  /* mintthresh, TH<<24 */
#define P4_CLIC_CTRL_BASE   (P4_CLIC_BASE + 0x1000UL)
#define P4_CLIC_IP(i)       (P4_CLIC_CTRL_BASE + 4UL * (i) + 0UL)
#define P4_CLIC_IE(i)       (P4_CLIC_CTRL_BASE + 4UL * (i) + 1UL)
#define P4_CLIC_ATTR(i)     (P4_CLIC_CTRL_BASE + 4UL * (i) + 2UL)
#define P4_CLIC_CTL(i)      (P4_CLIC_CTRL_BASE + 4UL * (i) + 3UL)

/* mcliccfg, legacy (pre-v3) field positions: NVBITS bit 0 (RO, reads 1),
 * MNLBITS [4:1], NMBITS [6:5] (RO, 0 = machine mode only). The v3 silicon
 * moves MNLBITS to [3:0] and adds S/U-mode copies at [19:16] and [27:24] --
 * which is precisely why this is written out rather than borrowed from a
 * header that defines both sets and lets sdkconfig choose. */
#define P4_CLIC_CFG_MNLBITS_SHIFT 1
#define P4_CLIC_CFG_MNLBITS_MASK  (0xfu << P4_CLIC_CFG_MNLBITS_SHIFT)

/* clicintattr[i]: SHV bit 0, TRIG [2:1], MODE [7:6]. */
#define P4_CLIC_ATTR_SHV          (1u << 0)
#define P4_CLIC_ATTR_TRIG_LEVEL   (0u << 1)
#define P4_CLIC_ATTR_MODE_M       (3u << 6)

/* CLICINTCTLBITS is 3 on this implementation, so only clicintctl[7:5] are
 * writable and the low five bits read back as 1 whatever is written. 0xff is
 * therefore the maximum: level 255 under mcliccfg.MNLBITS = 0, and level 7
 * (encoded 255) under any other value of MNLBITS. That the same constant is
 * right under every encoding is the point -- see clic_init(). */
#define P4_CLIC_CTL_MAX           0xffu

#define P4_CLIC_IRQ_TIMER   7u
#define P4_CLIC_IRQ_COUNT   48u

/* The interrupt matrix (TRM chapter 13), per core: CPU0's window at
 * 0x500D6000 and CPU1's 0x800 above it (IDF reg_base.h,
 * DR_REG_INTERRUPT_CORE0_BASE = DR_REG_HPPERIPH1_BASE + 0x16000, and TRM
 * Table 9.3-2 gives INTMTX as 0x500D_6000..0x500D_6FFF).
 *
 * Unlike the CLIC, this block is *not* self-relative: there is no window
 * that means "my core". A core writing CORE0's registers routes interrupts
 * to core 0 no matter which core executed the write, so the base has to be
 * chosen from hart_id() rather than assumed -- the same mistake  * X1 found in the PLIC path here, avoided in advance this time. */
#define P4_INTMTX_CORE0     0x500D6000UL
#define P4_INTMTX_CORE_STEP 0x800UL

static inline uintptr_t p4_intmtx_base(void) {
    return P4_INTMTX_CORE0 + (uintptr_t)hart_id() * P4_INTMTX_CORE_STEP;
}

static inline volatile uint8_t *p4_clic_byte(uintptr_t addr) {
    return (volatile uint8_t *)addr;
}

/* See arch/esp32p4_intr.h. */
/* A hardware store watchpoint, for the E7 hunt.
 *
 * The RISC-V debug triggers, used from M-mode rather than from a debugger.
 * The ESP32-P4's HP core implements three (SOC_CPU_WATCHPOINTS_NUM in
 * ESP-IDF's soc_caps.h), and tcontrol.MTE is what makes them fire while the
 * hart is in M-mode -- without it a trigger configured for machine mode still
 * never hits, which is the one detail that makes this look unsupported when
 * it is merely disabled.
 *
 * Encoding follows rv_utils_set_watchpoint() in ESP-IDF's
 * components/riscv/include/riscv/rv_utils.h rather than being derived from
 * the debug spec: same silicon, and the project rule is to confirm register
 * layouts against a reference instead of inferring them. tdata2 holds a NAPOT
 * match pattern, not an address -- for a 4-byte region that is
 * (addr & ~3) | 1.
 *
 * tdata2 is written before tdata1 so the trigger is fully described before it
 * is armed; arming first would leave one instruction's worth of window in
 * which a stale pattern could fire.
 *
 * A hit raises a breakpoint exception (cause 3) with mepc pointing at the
 * storing instruction, which lands in the fatal dump at the bottom of this
 * file -- so the answer to "who wrote here?" arrives as an epc and a register
 * dump rather than as a deduction. */
/* Shrink the L2 cache so the top of L2MEM becomes usable RAM.
 *
 * This is the fix for the memory corruption chased through E7, and the bug was
 * not a memory-safety fault at all -- it was the linker script claiming memory
 * the hardware had already spoken for.
 *
 * The ESP32-P4 has 768 KB of L2MEM at 0x4ff00000, and the "L2 cache" is not a
 * separate array: it is carved out of that same L2MEM, at the top. Whatever is
 * reserved for cache duty is therefore not RAM, and writing to it looks like it
 * works -- the store completes, an immediate read returns the value -- right up
 * until the cache controller uses those bytes for what they are actually for.
 * The result is memory whose contents decay to zero with no store to blame,
 * which is exactly what the hunt saw: a hardware store watchpoint armed on the
 * word that changed never fired, and the page allocator never handed the page
 * out.
 *
 * The boot ROM leaves the cache at 256 KB, so RAM ended at 0x4ff80000 while
 * linker/esp32p4.ld handed out everything up to 0x4ffc0000. ESP-IDF's own
 * default is 128 KB (CACHE_L2_CACHE_SIZE in
 * components/esp_system/port/soc/esp32p4/Kconfig.cache), and its memory layout
 * makes the relationship explicit -- for a chip below v3, which this v1.3 part
 * is, components/esp_system/ld/esp32p4/memory.ld.in has:
 *
 *     #define SRAM_HIGH_START  0x4FF40000
 *     #define SRAM_HIGH_SIZE   0x80000 - CONFIG_CACHE_L2_CACHE_SIZE
 *
 * So asking for 128 KB moves the boundary from 0x4ff80000 to 0x4ffa0000 and
 * gives back the 128 KB that linker/esp32p4.ld now stops at.
 *
 * **Measured, U5, and the answer is "keep the 128 KB".** Once .text
 * executes in place from flash (U2) the L2 cache stops being free -- it is
 * what caches the code the CPU is now fetching over SPI -- so shrinking it
 * became a trade rather than a gift, and the plan required a measurement
 * rather than an argument.
 *
 * Boot time is the instrument: it sweeps the drivers, FAT32, 9P and the Lisp
 * init exactly once, it is already timestamped, and it turned out to be
 * dead stable -- 282 ms on three consecutive boots, to the millisecond. With
 * the L2 raised to 256 KB (and RAM correspondingly cut to 256 KB, taking the
 * heap from 372 KB to 244 KB) it was **282 ms again, three times**. Doubling
 * the cache bought nothing measurable and cost 128 KB of heap.
 *
 * That result only covered boot, which might not be L2-bound -- so it was
 * re-asked against the chess engine once enabled it here, which is
 * the CPU-bound instrument the first measurement lacked. `(perft 3)` node
 * rates across six positions differ by under 0.1% between 128 KB and 256 KB
 * (figures in cmake/board-esp32p4-nano.cmake). The 16 KB L1 instruction
 * cache evidently holds the hot loops in both cases.
 *
 * So the answer holds for a workload sweeping far more code than boot does.
 * What would still be worth re-asking it for is a *data*-heavy sweep, which
 * neither instrument is.
 *
 * For reference, the cost of XIP itself is about 7%: the same boot was
 * ~264 ms with .text RAM-resident, against 282 ms from flash.
 *
 * Safe here, and the reason is worth stating: the L2 cache caches *external*
 * memory. Internal SRAM is reached through L1 (ESP-IDF's
 * SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE), and this kernel executes entirely from
 * SRAM and reaches flash through the ROM's SPI routines rather than through a
 * memory-mapped window. So nothing we are running on or reading from moves.
 * The writeback before and the invalidate after are still done in that order,
 * because changing the geometry underneath dirty lines is not something to be
 * clever about.
 *
 * Entry points and enum values come from ESP-IDF's ROM description for this
 * revision -- components/esp_rom/esp32p4/ld/esp32p4.rom.eco0_4.ld for the
 * addresses and esp32p4/rom/cache.h for the constants -- not from inference,
 * and this must run before anything uses the heap. */
#define P4_ROM_CACHE_SET_L2_MODE   0x4fc003d4u
#define P4_ROM_CACHE_WRITEBACK_ALL 0x4fc00414u
#define P4_ROM_CACHE_INVALIDATE_ALL 0x4fc00404u
/* cache_size_t from esp32p4/rom/cache.h: 128K is 9, 256K is 10, 512K is 11.
 * Derived from CONFIG_L2_CACHE_KB so that the board file is the single place
 * the size is stated -- the linker gets the same number and asserts the RAM
 * region against it. An unsupported size is a compile error rather than a
 * ROM call with a meaningless argument. */
#if   CONFIG_L2_CACHE_KB == 128
#define P4_CACHE_SIZE_SEL    9
#elif CONFIG_L2_CACHE_KB == 256
#define P4_CACHE_SIZE_SEL    10
#elif CONFIG_L2_CACHE_KB == 512
#define P4_CACHE_SIZE_SEL    11
#else
#error "CONFIG_L2_CACHE_KB must be 128, 256 or 512 (esp32p4/rom/cache.h cache_size_t)"
#endif
#define P4_CACHE_8WAYS_ASSOC 2      /* cache_ways_t      */
#define P4_CACHE_LINE_64B    3      /* cache_line_size_t */
#define P4_CACHE_MAP_L2      (1u << 5)  /* CACHE_MAP_L2_CACHE */

/* CACHE_L2_CACHE_CACHESIZE_CONF_REG, DR_REG_CACHE_BASE (0x3ff10000) + 0x278:
 * one-hot, bit n meaning 2^(n+8) bytes -- the same encoding as cache_size_t,
 * so bit 9 is 128 KB and bit 10 256 KB. Identical in hw_ver1 and hw_ver3
 * (47.1). Read before and after the shrink so the boot log can say what the
 * ROM left, which is the number linker/esp32p4.ld's pre-shrink rule rests on
 * and which was measured on v1.3 only until 47.1. */
#define P4_L2_CACHESIZE_CONF  0x3ff10278u
static uint32_t g_l2_conf_at_boot, g_l2_conf_now;

void esp32p4_l2_cache_shrink(void) {
    void (*set_mode)(int, int, int)   = (void (*)(int, int, int))P4_ROM_CACHE_SET_L2_MODE;
    void (*writeback_all)(uint32_t)   = (void (*)(uint32_t))P4_ROM_CACHE_WRITEBACK_ALL;
    void (*invalidate_all)(uint32_t)  = (void (*)(uint32_t))P4_ROM_CACHE_INVALIDATE_ALL;

    g_l2_conf_at_boot = *(volatile uint32_t *)P4_L2_CACHESIZE_CONF;
    writeback_all(P4_CACHE_MAP_L2);
    set_mode(P4_CACHE_SIZE_SEL, P4_CACHE_8WAYS_ASSOC, P4_CACHE_LINE_64B);
    invalidate_all(P4_CACHE_MAP_L2);
    g_l2_conf_now = *(volatile uint32_t *)P4_L2_CACHESIZE_CONF;
}

static uint32_t l2_conf_kb(uint32_t conf) {
    for (unsigned n = 0; n < 32; n++)
        if (conf == (1u << n)) return (1u << (n + 8)) >> 10;
    return 0;
}

/* After the console exists: what the shrink found and left. */
void esp32p4_l2_cache_report(void) {
    printk("[L2] cache %lu KB at boot (CACHESIZE_CONF 0x%03lx), %lu KB now (0x%03lx); "
           "storage at the %s of L2MEM (chip v%u.%u)\n",
           (unsigned long)l2_conf_kb(g_l2_conf_at_boot), (unsigned long)g_l2_conf_at_boot,
           (unsigned long)l2_conf_kb(g_l2_conf_now), (unsigned long)g_l2_conf_now,
           CONFIG_ESP32P4_REV >= 300 ? "bottom" : "top",
           (unsigned)(CONFIG_ESP32P4_REV / 100), (unsigned)(CONFIG_ESP32P4_REV % 100));
}

/* --- L1 data-cache maintenance ----
 *
 * Through the boot ROM, like the flash routines in drivers/flash_esp32p4.c
 * and the L2 mode change above, and for the same reason: these sequences are
 * fiddly, already in mask ROM, and reimplementing them from the TRM would be
 * new code to get wrong for no gain.
 *
 * Addresses transcribed from ESP-IDF's own ROM linker script,
 * components/esp_rom/esp32p4/ld/esp32p4.rom.ld, and cross-checked against
 * esp32p4.rom.eco0_4.ld where they are identical:
 *
 *     Cache_Invalidate_Addr = 0x4fc003e4
 *     Cache_WriteBack_Addr  = 0x4fc003f4
 *
 * Both are `int f(uint32_t map, uint32_t addr, uint32_t size)` returning 0
 * for success and 1 for an invalid argument. CACHE_MAP_L1_DCACHE is BIT(4)
 * (esp32p4/rom/cache.h). */
#define P4_ROM_CACHE_INVALIDATE_ADDR 0x4fc003e4u
#define P4_ROM_CACHE_WRITEBACK_ADDR  0x4fc003f4u
#define P4_CACHE_MAP_L1_DCACHE       (1u << 4)

/* Rounds the range out to whole cache lines. The ROM refuses a misaligned
 * range rather than fixing it up, and a caller that passed one would get a
 * silent no-op -- which for a DMA buffer means stale data and a bug that
 * looks like flaky hardware. Rounding here makes the primitive total.
 *
 * Rounding OUT is safe for writeback (flushing a neighbouring line costs
 * nothing) and is the caller's responsibility to have earned for invalidate,
 * where touching a neighbour's line would discard its writes. The EMAC's
 * descriptors are padded to a full line each and its buffers are whole
 * multiples of one precisely so that this rounding is a no-op there. */
/* One cache-maintenance operation at a time, from any context.
 *
 * The ROM's Cache_WriteBack_Addr / Cache_Invalidate_Addr program the cache
 * controller's one set of sync registers (address, size, start) and poll for
 * done. Two at once -- the panel's flush task writing back a frame while the
 * SD driver invalidates its bounce buffer -- overwrite each other's setup:
 * one range is never done, or done over the other's addresses. On the Tab5
 * that lost SD transfers silently: a read handed back the previous sector
 * (the FAT cache filled with a directory sector, then written into the FAT)
 * and a write sent the previous bytes (a deleted directory entry came back).
 * IDF serialises every sync op the same way (esp_cache_msync(), s_spinlock).
 * Large ranges go in 32 KB chunks, IDF's default, so interrupts are never off
 * for long.
 * interrupt-shared: taken with interrupts masked, on every hart. */
static spinlock_t g_cache_op_lock = SPINLOCK_INIT;
#define P4_CACHE_OP_CHUNK (32u * 1024u)

static void p4_cache_op(uint32_t rom_fn, uint32_t map, uintptr_t start, uintptr_t end) {
    int (*op)(uint32_t, uint32_t, uint32_t) =
        (int (*)(uint32_t, uint32_t, uint32_t))(uintptr_t)rom_fn;
    while (start < end) {
        uintptr_t n = end - start > P4_CACHE_OP_CHUNK ? P4_CACHE_OP_CHUNK : end - start;
        uintptr_t f = spin_lock_irqsave(&g_cache_op_lock);
        op(map, (uint32_t)start, (uint32_t)n);
        spin_unlock_irqrestore(&g_cache_op_lock, f);
        start += n;
    }
}

static void p4_cache_range(uint32_t rom_fn, uintptr_t addr, uint32_t size) {
    uintptr_t start = addr & ~(uintptr_t)(ESP32P4_L1_CACHE_LINE - 1u);
    uintptr_t end   = (addr + size + ESP32P4_L1_CACHE_LINE - 1u) &
                      ~(uintptr_t)(ESP32P4_L1_CACHE_LINE - 1u);
    p4_cache_op(rom_fn, P4_CACHE_MAP_L1_DCACHE, start, end);
}

void esp32p4_dcache_writeback(uintptr_t addr, uint32_t size) {
    p4_cache_range(P4_ROM_CACHE_WRITEBACK_ADDR, addr, size);
}

void esp32p4_dcache_invalidate(uintptr_t addr, uint32_t size) {
    p4_cache_range(P4_ROM_CACHE_INVALIDATE_ADDR, addr, size);
}

/* 47.3: external memory (PSRAM) is cached in L1D *and* L2, so maintenance on
 * it names both (CACHE_MAP_L2_CACHE is BIT(5), esp32p4/rom/cache.h). L2's
 * line (64 B) is a multiple of L1's, so rounding to L1 lines first and
 * letting the ROM handle L2 within the same range is what IDF's
 * cache_hal_writeback_addr() amounts to. */
#define P4_CACHE_MAP_L2              (1u << 5)
static void p4_ext_cache_range(uint32_t rom_fn, uintptr_t addr, uint32_t size) {
    uintptr_t start = addr & ~(uintptr_t)63u;
    uintptr_t end   = (addr + size + 63u) & ~(uintptr_t)63u;
    p4_cache_op(rom_fn, P4_CACHE_MAP_L1_DCACHE | P4_CACHE_MAP_L2, start, end);
}

/* After the ELF loader wrote a program through the data path: its stores out
 * of the L1 data cache (writeback, which loses nothing), then both cores'
 * instruction caches dropped (they never hold dirty data), so the fetch sees
 * the new code rather than stale lines. Measured before this existed: the
 * same binary faulted differently on consecutive `exec`s -- stale memory.
 *
 * Under g_cache_op_lock with interrupts masked, like every sync operation:
 * this used to drive the sync registers directly, beside the ROM routines and
 * outside any lock, and it also invalidated the whole L2 cache after writing
 * it back -- anything a preempting task (or the other hart) wrote to PSRAM
 * between the two steps was thrown away. L2 needs nothing here: after the L1
 * writeback the new code is in L2 or memory, where the fetch finds it. */
#define P4_CACHE_MAP_L1_ICACHE_0 (1u << 0)
#define P4_CACHE_MAP_L1_ICACHE_1 (1u << 1)
void esp32p4_icache_sync(void) {
    void (*writeback_all)(uint32_t)  = (void (*)(uint32_t))P4_ROM_CACHE_WRITEBACK_ALL;
    void (*invalidate_all)(uint32_t) = (void (*)(uint32_t))P4_ROM_CACHE_INVALIDATE_ALL;
    uintptr_t f = spin_lock_irqsave(&g_cache_op_lock);
    writeback_all(P4_CACHE_MAP_L1_DCACHE);
    invalidate_all(P4_CACHE_MAP_L1_ICACHE_0 | P4_CACHE_MAP_L1_ICACHE_1);
    spin_unlock_irqrestore(&g_cache_op_lock, f);
}

void esp32p4_extmem_writeback(uintptr_t addr, uint32_t size) {
    p4_ext_cache_range(P4_ROM_CACHE_WRITEBACK_ADDR, addr, size);
}

void esp32p4_extmem_invalidate(uintptr_t addr, uint32_t size) {
    p4_ext_cache_range(P4_ROM_CACHE_INVALIDATE_ADDR, addr, size);
}

static void p4_watch_arm(uintptr_t addr, bool verbose) {
    uintptr_t pattern = (addr & ~(uintptr_t)3) | 1u;   /* 4-byte NAPOT */
    uintptr_t tdata1  = (1u << 6)    /* MACHINE: fire in M-mode        */
                      | (1u << 3)    /* USER:    and in U-mode         */
                      | (1u << 7)    /* MATCH = NAPOT                  */
                      | (1u << 1);   /* STORE                          */
    __asm__ __volatile__("csrw 0x7a0, %0" :: "r"((uintptr_t)0));            /* tselect  */
    __asm__ __volatile__("csrw 0x7a5, %0" :: "r"((uintptr_t)((1u<<3)|(1u<<7)))); /* tcontrol */
    __asm__ __volatile__("csrw 0x7a2, %0" :: "r"(pattern));                 /* tdata2   */
    __asm__ __volatile__("csrw 0x7a1, %0" :: "r"(tdata1));                  /* tdata1   */

    uintptr_t rb1 = 0, rb2 = 0, rbc = 0;
    __asm__ __volatile__("csrr %0, 0x7a1" : "=r"(rb1));
    __asm__ __volatile__("csrr %0, 0x7a2" : "=r"(rb2));
    __asm__ __volatile__("csrr %0, 0x7a5" : "=r"(rbc));
    if (verbose) {
        printk_critical("[Watch] store watch on 0x%lx: tdata1=0x%lx tdata2=0x%lx tcontrol=0x%lx\n",
                        (unsigned long)addr, (unsigned long)rb1,
                        (unsigned long)rb2, (unsigned long)rbc);
        if (rb1 == 0)
            printk_critical("[Watch] tdata1 reads back zero: triggers not usable here.\n");
    }
}

void esp32p4_watch_store(uintptr_t addr) { p4_watch_arm(addr, true); }

/* Re-assert tcontrol.MTE.
 *
 * The debug spec has trap entry do tcontrol.MPTE = MTE; MTE = 0, and mret undo
 * it -- so M-mode triggers are silent for the duration of any handler. On a
 * preemptive kernel that is not a short window: the timer ISR switches tasks
 * from inside the trap, so the mret that would restore MTE happens on a
 * different task at a different time, and MTE can stay clear across long
 * stretches of ordinary execution. A watchpoint that is armed but never fires
 * looks exactly like a store that never happened, which is the wrong
 * conclusion to draw. Cheap enough (one csrw) to redo on every switch. */
void esp32p4_watch_reenable(void) {
    __asm__ __volatile__("csrw 0x7a5, %0" :: "r"((uintptr_t)((1u<<3)|(1u<<7))));
}
void esp32p4_watch_store_quiet(uintptr_t addr) { p4_watch_arm(addr, false); }

/* Disarm. tdata1 is WARL, so zero is always a legal write, and zeroing it is
 * how ESP-IDF's rv_utils_clear_breakpoint() releases a trigger. Needed because
 * a watchpoint on a *parked* frame has to come down before its owner runs
 * again: the owner pushing a new frame at that same sp is a legitimate store,
 * and leaving the trigger armed across it reports the victim as the culprit. */
void esp32p4_watch_clear(void) {
    __asm__ __volatile__("csrw 0x7a0, %0" :: "r"((uintptr_t)0));  /* tselect */
    __asm__ __volatile__("csrw 0x7a1, %0" :: "r"((uintptr_t)0));  /* tdata1  */
}

int esp32p4_intmtx_route(uint32_t src, uint32_t clic_id) {
    if (clic_id < ESP32P4_CLIC_IRQ_MIN || clic_id > ESP32P4_CLIC_IRQ_MAX) {
        printk("[CLIC] Refusing to route source %u to line %u: "
               "only %u..%u are external interrupts\n",
               (unsigned)src, (unsigned)clic_id,
               (unsigned)ESP32P4_CLIC_IRQ_MIN, (unsigned)ESP32P4_CLIC_IRQ_MAX);
        return -1;
    }
    /* Sources 0..127 have their mapping register at offset 4*src. The chip
     * has three more (128..130) but they do not continue the run: offsets
     * 0x200..0x210 are the interrupt-status registers and the block's clock
     * gate, and the last three mapping registers resume at 0x214. So the
     * bound here is where the arithmetic stops being true, not where the
     * source list stops -- computing 4*130 would write the clock gate. If a
     * later milestone needs one of those three, it needs the offset table,
     * not a bigger constant. */
    if (src > 127u) {
        printk("[CLIC] Refusing to route source %u: only 0..127 are at "
               "offset 4*src\n", (unsigned)src);
        return -1;
    }
    /* The CLIC ID goes in bits [5:0]. The two bits above it
     * (SRC_PASS_IN_SEC, SRC_IN_SEC_FLAG) are the U-mode interrupt-remapping
     * controls this kernel does not use, so a whole-word store of the ID is
     * also the correct way to leave them clear. */
    REG(p4_intmtx_base() + 4UL * src) = clic_id;
    return 0;
}

/* See arch/esp32p4_intr.h. Same three writes arch_irq_enable() makes for a
 * device line, on the one ID it refuses -- level-triggered because the
 * CLINT asserts the timer interrupt for as long as mtime >= mtimecmp and
 * the TRM's own de-assert instruction is to move the comparator (section
 * 2.9.3.4), which is exactly what ticker_next() does on the way out of the
 * handler. */
void esp32p4_clic_timer_enable(void) {
    *p4_clic_byte(P4_CLIC_ATTR(P4_CLIC_IRQ_TIMER)) =
        (uint8_t)(P4_CLIC_ATTR_MODE_M | P4_CLIC_ATTR_TRIG_LEVEL);
    *p4_clic_byte(P4_CLIC_CTL(P4_CLIC_IRQ_TIMER)) = P4_CLIC_CTL_MAX;
    *p4_clic_byte(P4_CLIC_IE(P4_CLIC_IRQ_TIMER)) = 1;
}

/* Drop this core's active interrupt level back to zero, without leaving the
 * handler.
 *
 * E4, and the hazard that milestone existed to find. In CLIC mode taking an
 * interrupt sets mintstatus.MIL to that interrupt's level, and the effective
 * threshold is max(mintthresh.TH, mintstatus.MIL) -- so while a handler runs,
 * every interrupt at or below its level is masked. Exactly one thing lowers
 * MIL again: mret, which restores it from mcause.MPIL.
 *
 * That is fine for a handler that returns. This kernel's timer handler does
 * not: preemption works by calling sched_yield() *inside* the handler, so
 * control leaves through ctx_switch() and the mret that would restore MIL
 * stays stranded in a stack frame, unwound only when that task is resumed.
 * Every interrupt at level 255 -- which is all of them here -- stays masked
 * for as long as the switched-to task runs. The tick that would preempt it
 * is masked too, so nothing brings it back; only a cooperative yield
 * eventually unwinds the chain.
 *
 * Measured, not deduced. `clicdump` samples mintstatus from inside a loop
 * that never yields:
 *
 *     spin0 (nothing else READY):   ticks +200 over 2 s, MIL seen=0
 *     spin1 (a READY task waiting): ticks   +0 over 2 s, MIL seen=255
 *
 * 100 Hz exactly when the tick has nobody to switch to, and a dead timer the
 * moment it has. mstatus.MIE reads 1 throughout both, which is why no
 * existing test on any other target could have caught this: on RP2350 and on
 * QEMU, MIE is the whole story.
 *
 * So the level is dropped deliberately, by performing an mret that returns
 * to the next instruction:
 *
 *   - mcause.MPIL is cleared first, because that is what mret loads into MIL.
 *     Clobbering mcause is safe here: trap_handler() has already copied the
 *     cause it needs into a local, and the trap vector restores mepc and
 *     mstatus from the frame rather than from the live CSRs.
 *   - mstatus.MPIE is cleared, because mret also loads MIE from it and the
 *     rest of the handler must stay masked. The frame still holds the real
 *     MPIE, so the vector's own mret at the end restores it properly.
 *   - MPP is forced to M so the mret does not change privilege.
 *
 * The cost is one mret per interrupt on this board. The alternative designs
 * -- a trampoline that mrets into a stub which then yields, or the CLIC's own
 * mnxti -- are both larger, and neither is needed while the kernel has one
 * flat interrupt level. */
static inline void p4_drop_intlevel(void) {
    uintptr_t cause, status;
    __asm__ __volatile__("csrr %0, mcause" : "=r"(cause));
    cause &= ~((uintptr_t)0xff << 16);        /* MPIL = 0 */
    cause |= ((uintptr_t)3 << 28);            /* MPP  = M in mcause: no privilege change on mret */
    __asm__ __volatile__("csrw mcause, %0" :: "r"(cause));

    __asm__ __volatile__("csrr %0, mstatus" : "=r"(status));
    status &= ~((uintptr_t)1 << 7);           /* MPIE = 0: stay masked */
    status |= ((uintptr_t)3 << 11);           /* MPP  = M in mstatus: no privilege change */
    __asm__ __volatile__("csrw mstatus, %0" :: "r"(status));

    __asm__ __volatile__(
        "la   t0, 1f\n\t"
        "csrw mepc, t0\n\t"
        "mret\n\t"
        "1:"
        ::: "t0", "memory");
}

/* Bring the CLIC up. Called from trap_init() only.
 *
 * Order matters in one place and not in the others: everything is masked
 * before anything is unmasked. */
static void p4_clic_init(void) {
    /* 1. Every line off, before anything else.
     *
     * The ROM ran with interrupts of its own, and unlike the CLIC's *pending*
     * bits its enables have no reset this code arrives after. An enable left
     * set on a level-triggered source nobody clears is not a stray interrupt,
     * it is a permanent one: the handler returns, the condition is still
     * asserted, and the core re-enters immediately and forever. This is the
     * same hazard the RP2350 arm's meifa clearing addresses, and it is worth
     * the 45 byte writes for the same reason -- "has always been zero" is not
     * a property this boot path inherits.
     *
     * From 3 rather than 0: 0..2 are not implemented (the CLIC's first real
     * source is the software interrupt at 3). */
    for (unsigned i = 3; i < P4_CLIC_IRQ_COUNT; i++) {
        *p4_clic_byte(P4_CLIC_IE(i)) = 0;
    }

    /* 2. mcliccfg.MNLBITS = 0.
     *
     * With MNLBITS 0 the whole of clicintctl[i] encodes priority and every
     * interrupt has level 255 (TRM Table 2.9-2, first row). That is exactly
     * the shape this kernel wants: one flat level, no preemption of a
     * handler by another interrupt, and no way for an unwritten clicintctl
     * to leave a line masked.
     *
     * That last part is not hypothetical. IDF runs MNLBITS = 3, where the
     * level comes from clicintctl[7:5] -- whose reset value is 0. Level 0
     * against a threshold of 0 is masked, because the TRM's rule is "less
     * than or equal to the effective threshold are not allowed to preempt".
     * So under IDF's configuration an interrupt that is enabled, routed,
     * pending and unmasked still never fires until its clicintctl is
     * written. arch_irq_enable() writes it anyway (0xff is the maximum under
     * either encoding), so this kernel is correct whichever value MNLBITS
     * ends up holding -- but it sets the one where the failure cannot happen.
     *
     * Read-modify-write: bits 0 and [6:5] are read-only and writing back
     * what was read is the only way to leave them alone. */
    uint32_t cfg = REG(P4_CLIC_CFG);
    cfg &= ~P4_CLIC_CFG_MNLBITS_MASK;
    REG(P4_CLIC_CFG) = cfg;

    /* 3. Threshold 0: accept every level above 0, which after step 2 is
     * every interrupt there is.
     *
     * TH lives in the top 8 bits. The read-back is not a check, it is the
     * commit: IDF's rv_utils_restore_intlevel_regval() notes that "after
     * writing the threshold register, the new threshold is not directly
     * taken into account by the CPU" and forces the store with a load before
     * re-enabling MIE. Same store, same reason, same place in the order. */
    REG(P4_CLIC_THRESH) = 0;
    (void)REG(P4_CLIC_THRESH);
#ifdef P4_MINTTHRESH_CSR
    /* 47.1: from v3.0 the threshold that counts is the standard mintthresh
     * CSR (see arch/esp32p4_intr.h). Its reset value is already 0 -- the tick
     * ran on the v3.2 board before this line existed -- so this states the
     * assumption rather than fixing a fault. */
    __asm__ __volatile__("csrw " P4_MINTTHRESH_CSR ", zero");
#endif
}

#else
/* QEMU virt's PLIC -- shared by both QEMU targets, which differ only in
 * which context and cause code they see: standard PLIC convention numbers
 * hart N's M-mode context 2N and its S-mode context 2N+1, and RV64 is the
 * only target that delegates external interrupts to S-mode at all (see
 * entry.S's mideleg, CONFIG_MODE_S-only). Base, context numbering and the
 * claim/complete protocol verified against qemu/include/hw/riscv/virt.h's
 * own memory map rather than assumed, since this is the one target where
 * "standard" still deserves a source. */
#define QEMU_PLIC_BASE     0x0c000000UL
#if defined(CONFIG_MODE_S)
#define QEMU_EXT_CAUSE     9u  /* Supervisor external interrupt */
#else
#define QEMU_EXT_CAUSE     11u /* Machine external interrupt */
#endif

/* The PLIC context of the hart executing this, by the convention documented
 * above: hart N's M-mode context is 2N and its S-mode context is 2N+1.
 *
 * X1, . This used to be the
 * constant 1 (or 0), i.e. hart 0's context, baked into three separate
 * address computations -- the claim/complete register, the priority
 * threshold written at init, and the per-IRQ enable bit. §1 of that plan
 * said the interrupt controllers were "already per-hart-addressable in
 * principle", which was true of the hardware and not of this code.
 *
 * Getting it wrong is not a missing feature but active damage: a second
 * hart claiming from hart 0's context takes an interrupt out of hart 0's
 * queue, and writing hart 0's threshold from hart 1 reconfigures a context
 * that is not its own. */
static inline uint32_t plic_context(void) {
#if defined(CONFIG_BOARD_VISIONFIVE2)
    /* JH7110's hart 0 is an M-mode-only S7 monitor core (1 PLIC context: 0);
     * harts 1..4 are U74 cores with M-mode context 2*h - 1 and S-mode context
     * 2*h (contexts 2, 4, 6, 8). */
    return 2u * hart_id();
#elif defined(CONFIG_MODE_S)
    return 2u * hart_id() + 1u;
#else
    return 2u * hart_id();
#endif
}

static inline volatile uint32_t *plic_claim_reg(void) {
    return (volatile uint32_t *)
        (QEMU_PLIC_BASE + 0x200000u + plic_context() * 0x1000u + 4u);
}

static inline uint32_t plic_claim(void) {
    return *plic_claim_reg();
}
static inline void plic_complete(uint32_t irq_num) {
    *plic_claim_reg() = irq_num;
}
#endif

void trap_init(void) {
#if defined(CONFIG_BOARD_RP2350)
    /* Clear this core's external-interrupt FORCE array before enabling
     * anything.
     *
     * meifa (0xbe2) is "a read-write bit for every interrupt request; writing
     * a 1 causes the corresponding bit to become pending in meipa" -- a
     * software-triggered interrupt latch, per core, with no guaranteed reset
     * value. Transcribed from the SDK's own
     * runtime_init_per_core_h3_irq_registers (pico_crt0/crt0_riscv.S), which
     * runs this on *every* core including core 1 at launch, iterating array
     * windows 3..0 for up to 64 IRQs.
     *
     * This kernel never did it, which was survivable while only core 0
     * existed and boot_header.S had left the core in a known state. Core 1
     * comes out of the bootrom instead, having just been driven through a
     * FIFO handshake, and a stale force bit there means it takes an external
     * interrupt the instant MIE goes on -- into a handler that, for an IRQ
     * with no registered owner, printk()s. From core 1. In a storm. That is
     * a wedged board whose stopping point moves from run to run, which is
     * exactly what X7's first three attempts produced.
     *
     * Harmless on core 0, where it has always been zero; the point is that
     * "has always been" is not a property core 1 inherits. */
    for (int w = 3; w >= 0; w--) {
        __asm__ __volatile__("csrw 0xbe2, %0" :: "r"((uintptr_t)w)); /* RVCSR_MEIFA */
    }

    /* Enable M-mode External Interrupts, and only those.
     *
     * csrw rather than csrr/or/csrw, matching the SDK: it also clears MSIE
     * and MTIE, so a core arrives with exactly one interrupt source armed and
     * the timer is switched on deliberately later by ticker_arm_this_hart().
     * The read-modify-write this replaced would have carried whatever the
     * bootrom left in mie on a secondary. */
    __asm__ __volatile__("csrw mie, %0" :: "r"((uintptr_t)(1u << 11)));

    /* The global interrupt enable is NOT here (G1,
     * ). This arm used to set mstatus.MIE
     * itself, because main.c turned interrupts on only if ticker_init()
     * succeeded and that coupling was not this file's to argue with.
     * kernel/main.c now enables them unconditionally, once, after the
     * controller is up -- so there is one place that decides, and it is not
     * two of four arch arms. */
#elif defined(CONFIG_BOARD_ESP32C6)
    /* Everything off and level-triggered, one flat threshold, before any line is
     * enabled: the ROM leaves this controller however its own boot wanted it, and
     * an enabled line with a stale route is how a board takes an interrupt into a
     * vector nobody set up. mstatus.MIE is left alone (main.c turns it on after
     * ticker_init(), as everywhere); there is no mie to set on this controller. */
    C6_PLIC_ENABLE = 0;
    C6_PLIC_TYPE   = 0;
    C6_PLIC_CLEAR  = 0xffffffffu;
    C6_PLIC_THRESH = 0;
#elif defined(CONFIG_BOARD_ESP32P4)
    /* mtvt (CSR 0x307): the hardware-vectored jump table.
     *
     * This kernel does not use hardware vectoring. Every line it enables is
     * given clicintattr[i].SHV = 0, and the TRM is unambiguous about what
     * that means: "upon taking this interrupt, the CPU will jump to the
     * address configured in mtvec" -- the one vector entry.S already
     * installed, which saves a full frame and calls trap_handler(), and
     * which mcause then tells which interrupt it was. One entry point for
     * exceptions and interrupts alike, exactly as on the other three
     * targets.
     *
     * mtvt is set anyway, and the reason is the argument
     * drivers/uart_esp32p4.c makes about the console: "it works because of
     * what the loader left behind" is a property of one boot path. If
     * anything ever takes an interrupt with SHV set -- a line this file did
     * not enable, an SHV bit this file did not write, a second-stage
     * bootloader in E6 that leaves the CLIC configured differently -- the
     * core loads a word from mtvt and jumps through it. Leaving that word as
     * whatever the ROM left in the CSR turns a stray interrupt into a jump
     * to an arbitrary address. 192 bytes of table make it a jump to the trap
     * vector instead, where it is reported rather than executed.
     *
     * Aligned to 256: the CLIC specification requires the table to be
     * aligned to a power of two at least as large as itself, and 4 * 48
     * entries is 192. */
    {
        extern void trap_vector_entry(void);
        /* Filled at run time rather than with a 48-entry initializer list:
         * the list would be 48 chances to miscount, and this way the table's
         * length and the loop's bound are the same constant. It is written
         * in full before mtvt is pointed at it, so there is no window in
         * which the CSR names a table of zeroes. */
        static void (*p4_mtvt[P4_CLIC_IRQ_COUNT])(void) __attribute__((aligned(256)));
        for (unsigned i = 0; i < P4_CLIC_IRQ_COUNT; i++) {
            p4_mtvt[i] = trap_vector_entry;
        }
        __asm__ __volatile__("csrw 0x307, %0" :: "r"((uintptr_t)p4_mtvt));
    }

    p4_clic_init();

    /* No global interrupt enable here either -- see the RP2350 arm above.
     *
     * This arm set mstatus.MIE for a concrete reason: main.c enabled
     * interrupts only if ticker_init() succeeded, and on this board it did
     * not until E4 gave it a CLINT tick, so a UART interrupt that was routed,
     * enabled, pending and unmasked was still never delivered. The workaround
     * was right and its cause was in main.c, which G1 fixed there. */
#else
    /* the arch-global gate for
     * QEMU's PLIC path (both targets -- see the CONFIG_MODE_S/M split above
     * for why this is one branch, not two), mirroring ticker.c's own STIE
     * enable for the same reason: unmasking the *source* here is what makes
     * it safe for a driver's later per-IRQ PLIC enable bit to actually take
     * effect, without that driver also needing to know this CSR exists. The
     * global interrupt gate itself (sstatus.SIE / mstatus.MIE) is left alone
     * here, same as it always was -- main.c's irq_restore(IRQ_ENABLE_BIT),
     * after ticker_init(), is still what turns any of this on. */
#if defined(CONFIG_MODE_S)
    set_csr(sie, 1UL << 9);  /* SEIE */
#else
    set_csr(mie, 1UL << 11); /* MEIE -- plain M-mode QEMU RV32, not RP2350 */
#endif

    /* PLIC priority threshold for this hart's context: 0 accepts any
     * interrupt with priority > 0, i.e. every priority a driver could set
     * (arch_irq_enable() below). One flat priority level, the same choice
     * trap_handler()'s meinext path makes for RP2350 -- there is no
     * nested/preemptive interrupt priority anywhere in this kernel yet. */
    *(volatile uint32_t *)(QEMU_PLIC_BASE + 0x200000u + plic_context() * 0x1000u) = 0;
#endif
}

/* See arch/trap.h. */
void arch_irq_enable(uint32_t irq_num) {
#if defined(CONFIG_BOARD_RP2350)
    /* MEIEA (0xbe0): a window-indexed enable array. Writing INDEX (bits
     * [4:0]) selects a 16-IRQ window; the same write's WINDOW bits
     * (dependent on the CSR instruction's semantics -- csrrs here, so this
     * *sets* bits rather than replacing the whole window) OR the given mask
     * into that window's enable bits. Confirmed against the Pico SDK's
     * hazard3_irqarray_set() macro (hardware/hazard3.h) rather than derived
     * from the field description alone. */
    uint32_t index = irq_num / 16u;
    uint32_t mask  = 1u << (irq_num % 16u);
    uintptr_t v = index | ((uintptr_t)mask << 16);
    __asm__ __volatile__("csrrs zero, 0xbe0, %0" :: "r"(v)); /* RVCSR_MEIEA */
#elif defined(CONFIG_BOARD_ESP32C6)
    /* Level, priority 1, enabled -- in that order, so the line is never briefly
     * enabled carrying what the ROM left. A number outside 1..31 or in the reserved
     * set is refused: line 7, say, is the CLINT's and enabling it from a driver
     * that meant a device is a tick nobody armed. */
    if (irq_num < ESP32C6_IRQ_MIN || irq_num > ESP32C6_IRQ_MAX ||
        ((1u << irq_num) & ESP32C6_IRQ_RESERVED_MASK)) {
        printk("[INTC] arch_irq_enable(%u) refused: not an available line\n", (unsigned)irq_num);
        return;
    }
    /* interrupt-shared: C6_PLIC_TYPE / C6_PLIC_ENABLE hold every line's bit and
     * a handler masks its own line in them (radio_intr.c's stub, the trap
     * path's unclaimed-line mask): read-modify-written by tasks only with
     * interrupts masked, which on this one-core chip makes them atomic. */
    uintptr_t f = irq_save();
    C6_PLIC_TYPE &= ~(1u << irq_num);
    C6_PLIC_PRI(irq_num) = 1;
    C6_PLIC_ENABLE |= (1u << irq_num);
    irq_restore(f);
    /* And at the core: the TRM is explicit that "an M mode interrupt (external or
     * local) further needs to be unmasked at core level by setting the corresponding
     * bit in mie" -- bit n for line n -- and that the controller's pending state
     * reflects an *enabled and unmasked* signal. Without this the line is routed,
     * enabled, asserted and never taken (45.4.3: int_raw=1, ticks=0, mie=0). */
    __asm__ volatile("csrs mie, %0" :: "r"(1u << irq_num));
#elif defined(CONFIG_BOARD_ESP32P4)
    /* CLIC: describe the line, then enable it -- attributes and level first,
     * so the line is never briefly enabled while still carrying whatever the
     * ROM configured.
     *
     * The caller's number IS the CLIC interrupt ID (arch/esp32p4_intr.h),
     * which for an external interrupt is 16..47. A number outside that range
     * is refused rather than clamped: writing clicintie[3] or [7] here would
     * arm the software or timer interrupt from a call that meant to arm a
     * device, and those are E4's to arm. */
    if (irq_num < ESP32P4_CLIC_IRQ_MIN || irq_num > ESP32P4_CLIC_IRQ_MAX) {
        printk("[CLIC] arch_irq_enable(%u) refused: not an external interrupt "
               "(%u..%u)\n", (unsigned)irq_num,
               (unsigned)ESP32P4_CLIC_IRQ_MIN, (unsigned)ESP32P4_CLIC_IRQ_MAX);
        return;
    }

    /* Positive level-triggered, machine mode, not hardware vectored.
     *
     * Level, not edge, because that is what comes out of the interrupt
     * matrix: a peripheral asserts its signal and holds it until its own
     * interrupt-clear register is written. The CLIC follows -- with TRIG = 0
     * the TRM makes clicintip read-only and says "to clear it the interrupt
     * must be cleared from source", which is the correct relationship
     * between this register and a driver's ISR. Choosing edge here would
     * make the pending bit software-clearable and let a handler that forgot
     * to touch the peripheral appear to work. */
    *p4_clic_byte(P4_CLIC_ATTR(irq_num)) =
        (uint8_t)(P4_CLIC_ATTR_MODE_M | P4_CLIC_ATTR_TRIG_LEVEL);

    /* Maximum level/priority. One flat interrupt level, the same choice the
     * two branches either side of this make for their own controllers.
     * p4_clic_init() explains why this write is what makes the kernel
     * independent of mcliccfg.MNLBITS. */
    *p4_clic_byte(P4_CLIC_CTL(irq_num)) = P4_CLIC_CTL_MAX;

    *p4_clic_byte(P4_CLIC_IE(irq_num)) = 1;
#else
    /* PLIC: give the IRQ a nonzero priority (0 permanently masks it,
     * independent of any enable bit -- the PLIC spec's own "never
     * interrupt" value) and set its per-context enable bit. Priority 1 is
     * "the lowest priority that still fires", correct for a kernel with one
     * flat interrupt level. */
    *(volatile uint32_t *)(QEMU_PLIC_BASE + 4u * irq_num) = 1;
    /* The *calling* hart's context. Device drivers all initialise on hart 0,
     * so this enables where it always did -- and X2 pins driver
     * tasks there deliberately, so routing a device IRQ to a second hart is
     * a policy decision that belongs with X2 rather than a side effect of
     * whoever happened to call this. */
    volatile uint32_t *enable = (volatile uint32_t *)
        (QEMU_PLIC_BASE + 0x2000u + plic_context() * 0x80u + (irq_num / 32u) * 4u);
    *enable |= (1u << (irq_num % 32u));
#endif
}

/* See arch/trap.h. Not a general exception-handling mechanism -- deliberately
 * narrow, so it cannot accidentally mask a real fault. */
/* accepted: one access probe at a time (`peek`/`poke`); a fault in another task during
 * one is taken as the probe's. */
static volatile bool g_probe_active;
static volatile bool g_probe_faulted;

void arch_probe_begin(void) {
    g_probe_faulted = false;
    g_probe_active = true;
}

bool arch_probe_faulted(void) {
    g_probe_active = false;
    return g_probe_faulted;
}

/* Cause code of the most recent environment call. The hardware picks it by
 * the privilege level the ecall came FROM -- 8 = U-mode, 9 = S-mode,
 * 11 = M-mode -- so it is direct evidence of the level, not an inference from
 * something the kernel set itself.
 *
 * That distinction is the whole reason this exists: a U-mode task making
 * syscalls produces output identical to a kernel task making the same
 * syscalls, so "it printed" proves nothing about the mode transition. The
 * cause code does. */
static uintptr_t g_last_ecall_cause = 0;

uintptr_t arch_last_ecall_cause(void) { return g_last_ecall_cause; }

void trap_stack_panic(uintptr_t bad_sp, uintptr_t epc, uintptr_t cause, uintptr_t tval) {
    printk_critical("[FATAL] Kernel trap stack out of bounds: sp=0x%lx epc=0x%lx cause=0x%lx tval=0x%lx\n",
                    (unsigned long)bad_sp, (unsigned long)epc,
                    (unsigned long)cause, (unsigned long)tval);
    for (;;) {
        __asm__ __volatile__("wfi");
    }
}

void trap_handler(trap_frame_t *frame) {
    uintptr_t cause = frame->cause;
    /* The frame sits on the interrupted task's stack: how deep it is now. */
    sched_stack_check_sp(sched_current_pid(), (uintptr_t)frame, "a trap");
#if defined(CONFIG_BOARD_ESP32C6)
    *(volatile uint32_t *)0x600B1008u = (uint32_t)cause;      /* LP_AON stores 2,3: the last trap, for a boot that says nothing */
    *(volatile uint32_t *)0x600B100Cu = (uint32_t)frame->epc;
#endif
    uintptr_t is_interrupt = cause & ((uintptr_t)1 << (__riscv_xlen - 1));
#if defined(CONFIG_BOARD_ESP32P4)
    /* In CLIC mode mcause is not just a cause code with an interrupt bit on
     * top. It also carries the state that mret restores: MPP in [29:28],
     * MPIE at 27, and the previous interrupt level MPIL in [23:16]. The code
     * itself is EXCCODE, [11:0] -- widened from the base ISA's [30:0]
     * precisely to make room for those fields.
     *
     * So "everything except the top bit" is the wrong mask here, and wrong
     * in a way that reads as hardware trouble rather than arithmetic: the
     * first UART interrupt this kernel ever took on the P4 arrived as
     * 0x38000010, which is MPP=3, MPIE=1, MPIL=0 and, in the low twelve
     * bits, interrupt 16 -- the console, correctly routed, correctly
     * delivered, and unrecognisable to every comparison below. It fell
     * through to the "Interrupt received" line, returned without touching
     * the peripheral, and a level-triggered source re-entered immediately.
     * An interrupt controller that works perfectly and a console that
     * prints one line forever look identical from the other end of the
     * cable.
     *
     * Masking applies to exceptions too, not only interrupts: MPP and MPIE
     * are in mcause whatever kind of trap it was. */
    uintptr_t code = cause & 0xfffu;
#else
    uintptr_t code = cause & ~((uintptr_t)1 << (__riscv_xlen - 1));
#endif

    if (is_interrupt) {
#if defined(CONFIG_BOARD_ESP32P4)
        /* Before anything that could context-switch -- which is the timer
         * path below, and any device handler that unblocks a task. See
         * p4_drop_intlevel(): on this chip the handler's own interrupt level
         * outlives the handler if control leaves by a switch rather than by
         * mret, and takes every other interrupt with it. */
        p4_drop_intlevel();
#endif
        /* Timer: 7 is machine-mode, 5 is supervisor-mode. This is the
         * preemption tick. */
#if defined(CONFIG_BOARD_ESP32C6)
        /* The C6's tick is the system timer's comparator through the interrupt
         * matrix, delivered as an ordinary line (ESP32C6_IRQ_TICK), not as the
         * CLINT's 7 -- 3, 4 and 7 are the core-local interrupts and not ours. */
        if (code == ESP32C6_IRQ_TICK) {
#else
        if (code == 7 || code == 5) {
#endif
            ticker_count_tick();
#if defined(CONFIG_BOARD_ESP32C6)
            { static uint32_t n; *(volatile uint32_t *)0x600B1004u = ++n; }   /* LP_AON store 1: ticks since boot, survives a reset */
            /* 49.4: and who was running at the tick -- the return address (store 5) and
             * the task (store 6) -- so a boot that hangs silently says which task spins,
             * not only where. Store 4 is the ROM's print control, so not that one. */
            *(volatile uint32_t *)0x600B1014u = (uint32_t)frame->ra;
            *(volatile uint32_t *)0x600B1018u = (uint32_t)sched_current_pid();
            { /* 45.6 hang finder: with `radio trace on`, once a second report where the
               * interrupted code was. A spinning loop shows up here; a bus stall shows nothing. */
              extern volatile int g_kobj_trace;
              static unsigned n;
              if (g_kobj_trace && ++n % 100 == 0)
                  cprintf("[tick] epc=%08lx ra=%08lx intmtx_status=%08lx\n", (unsigned long)frame->epc, (unsigned long)frame->ra, (unsigned long)*(volatile uint32_t *)0x60010134UL);
            }
#endif
            /* Rearm FIRST. A RISC-V timer interrupt is level-triggered off
             * mtime >= mtimecmp, so it stays pending until the comparator
             * moves -- returning without rearming does not drop a tick, it
             * re-enters the handler forever. */
            ticker_next();

            /* Switch away from whatever was running. This works through the
             * ordinary cooperative ctx_switch() rather than needing a second,
             * preemption-specific path: the full register state is already
             * saved in the trap frame on this task's kernel stack, so
             * ctx_switch() only has to preserve what a C call would. When
             * something switches back, it returns here, unwinds into the trap
             * vector, and the frame restores the interrupted task exactly.
             *
             * sched_yield() is a no-op when nothing else is runnable, so an
             * idle system just takes the tick and returns. */
            sched_yield();
            return;
        }

        /* External (device) interrupt. Same CONFIG_BOARD_RP2350 discriminator
         * as the controller code above -- not CONFIG_MODE_M, because
         * QEMU RV32 is CONFIG_MODE_M without being RP2350. */
#if defined(CONFIG_BOARD_RP2350)
        if (code == 11) {
            bool valid;
            uint32_t irq_num = meinext_irq(&valid);
            if (valid) devirq_dispatch(irq_num);
            return;
        }
#elif defined(CONFIG_BOARD_ESP32C6)
        /* No claim register and nothing to acknowledge: mcause *is* the line, and for a
         * level source the driver's ISR clearing its own interrupt is the whole
         * acknowledge. A line with no handler would re-enter forever (the source is
         * still asserted on return), so it is masked on the way out -- losing an
         * interrupt nobody claimed is the strictly better failure. */
        if (code >= ESP32C6_IRQ_MIN && code <= ESP32C6_IRQ_MAX) {
            if (devirq_dispatch((uint32_t)code) != 0) {
                C6_PLIC_ENABLE &= ~(1u << code);
                printk_critical("[INTC] Masked line %u: no handler, and a level-triggered "
                                "source would re-enter forever\n", (unsigned)code);
            }
            return;
        }
#elif defined(CONFIG_BOARD_ESP32P4)
        /* CLIC (E3). There is no claim register and nothing to acknowledge:
         * mcause already holds the interrupt ID, and for a level-triggered
         * line the pending bit follows the peripheral, so the *driver's* ISR
         * writing its own interrupt-clear register is the whole acknowledge
         * path. That is why the ID is passed straight through -- the number
         * a driver attached with (arch/esp32p4_intr.h) is the number the
         * hardware reports, with no offset in between to get backwards.
         *
         * An ID with no handler is not merely unserviced here, it is fatal
         * if left alone: level-triggered means the source is still asserted
         * on return, so the core re-enters immediately, forever, printing as
         * it goes. So the line is masked on the way out. Losing an interrupt
         * nobody claimed is the strictly better failure. */
        if (code >= ESP32P4_CLIC_IRQ_MIN && code <= ESP32P4_CLIC_IRQ_MAX) {
            if (devirq_dispatch((uint32_t)code) != 0) {
                *p4_clic_byte(P4_CLIC_IE(code)) = 0;
                printk_critical("[CLIC] Masked interrupt %u: no handler, and a level-"
                       "triggered source would re-enter forever\n", (unsigned)code);
            }
            return;
        }
#else
        if (code == QEMU_EXT_CAUSE) {
            uint32_t irq_num = plic_claim();
            if (irq_num != 0) { /* 0 means "nothing claimable" per the PLIC spec */
                devirq_dispatch(irq_num);
                plic_complete(irq_num);
            }
            return;
        }
#endif
        printk_critical("\n[Trap] Interrupt received: code 0x%lx\n", (unsigned long)code);
    } else {
        /* If ecall (Environment Call from U-mode, S-mode, or M-mode) */
        if (code == 8 || code == 9 || code == 11) {
            g_last_ecall_cause = code;
            uintptr_t sys_nr = frame->a0;

            long ret = 0;
            switch (sys_nr) {
                case 0: /* SYS_EXIT / yield */
                    ret = 0;
                    break;
                case SYS_CHAN_CALL: {
                    /* SYS_CHAN_CALL(name, req, req_len, resp, resp_max)
                     *
                     * U-mode's route to a service (C3,
                     * ). Until this existed
                     * a user program could read and write files and print, and
                     * nothing else -- so "extract a kernel subsystem into a
                     * process" had no way for the result to be reachable. That
                     * is why the old register-IPC entry points were deleted
                     * rather than merely tidied: removing four stubs would have
                     * left U-mode exactly as isolated.
                     *
                     * Every buffer crosses the boundary by copy, validated
                     * against the calling task's own domain, exactly as
                     * SYS_READ_FILE does. The endpoint is named rather than
                     * addressed by pointer or pid, so a user program cannot
                     * express a reference to something it was not given.
                     *
                     * The copies are not redundant with the ones chan_call()
                     * already performs: those protect the *endpoint* from the
                     * caller's buffer changing under it, while these are what
                     * stop the kernel dereferencing a user address at all. */
                    char kname[32];
                    uint32_t req_len = (uint32_t)frame->a3;
                    uint32_t resp_max = (uint32_t)frame->a5;

                    if (strncpy_from_user(kname, frame->a1, sizeof(kname)) < 0) {
                        ret = -1;
                        break;
                    }
                    chan_endpoint_t *ep = chan_lookup(kname);
                    if (!ep) { ret = -1; break; }

                    /* Straight between the caller's memory and the endpoint's
                     * own buffers, while the endpoint is claimed (                     * review). This staged through static kreq/kresp buffers,
                     * which two harts could fill at once -- and a caller that
                     * blocked here could resume on the other hart. Copied out
                     * only after the call succeeded, and only as many bytes as
                     * the service produced. */
                    ret = chan_call_user(ep, frame->a2, req_len, frame->a4, resp_max);
                    break;
                }
                case 10: { /* SYS_PRINT(const char *) */
                    /* Copied in, never dereferenced in place. A U-mode task
                     * cannot read kernel memory, but before this it could ask
                     * the kernel to print it -- the restriction intact and
                     * entirely bypassed. */
                    char kbuf[128];
                    if (strncpy_from_user(kbuf, frame->a1, sizeof(kbuf)) < 0) {
                        ret = -1;
                        break;
                    }
                    /* console_puts(), not printk() (Y5c,
                     * ).
                     *
                     * The same argument SYS_PUTNUM below already makes -- a
                     * user program's output is not kernel diagnostics and does
                     * not belong in the log ring -- applied to the syscall
                     * that was left behind when PUTNUM and PUTCHAR moved.
                     *
                     * Invisible while both streams were synchronous; not once
                     * printk() became asynchronous. A program printing
                     * "UARGS_ARG " then a number then ":name" had its strings
                     * drained from the log while its numbers went straight to
                     * the console, so they arrived separated: every number in
                     * one clump, then all the text. Measured, not guessed --
                     * with this on printk() the suite scores 353/363, with it
                     * here 361/363. */
                    /* The whole-write boundary for this path. console_puts()
                     * used to drain on every call and this relied on that;
                     * since the drain moved to console_sync() (kernel/console.c)
                     * the boundary has to be named rather than inherited. The
                     * comment above measured what it is worth: 353/363 with
                     * the sync on printk(), 361/363 with it here. */
                    /* Under console_lock(), as every console writer is:
                     * the LCD's output batch is shared by all terminals'
                     * writers on the strength of it, and an unlocked append
                     * can step past its flush check. */
                    console_lock();
                    console_sync();
                    console_puts(kbuf);
                    console_unlock();
                    console_flush();   /* one syscall, one whole string */
                    ret = 0;
                    break;
                }
                case 11: /* SYS_PUTNUM */
                    /* Was printk("%ld", ...): a user program's numeric output
                     * has nothing to do with kernel diagnostics, but printk()
                     * appends everything it emits to the kernel log ring
                     * (kernel/printk.c), so a tight print loop (see
                     * tools/sd_root/prime.c, fib.c) flooded /proc/kmsg with
                     * program output instead of the log staying a kernel
                     * diagnostic stream. console_putc() writes straight to
                     * whichever wire is actually bound as the console,
                     * without touching the log ring. */
                    {
                        /* The magnitude in unsigned arithmetic: negating
                         * LONG_MIN, which any program can pass, is undefined
                         * -- under UBSan a halt of the whole kernel by an
                         * unprivileged program. */
                        long sval = (long)frame->a1;
                        unsigned long val = (unsigned long)sval;
                        if (sval < 0) val = 0UL - val;
                        char digits[24];
                        int n = 0;
                        do { digits[n++] = (char)('0' + (val % 10)); val /= 10; } while (val > 0);
                        console_lock();             /* see SYS_PRINT */
                        if (sval < 0) { console_putc('-'); }
                        while (n > 0) console_putc(digits[--n]);
                        console_unlock();
                    }
                    ret = 0;
                    break;
                case 12: /* SYS_PUTCHAR */
                    /* Takes a value, not a pointer, so it is already safe to
                     * call from U-mode. The pointer-taking syscalls below are
                     * NOT -- they still dereference user-supplied addresses
                     * directly, which is what B3's copy-in/copy-out step
                     * exists to fix. Until then, U-mode code must stick to
                     * value-only syscalls.
                     *
                     * console_putc(), not uart_putc(): the latter hard-codes
                     * the physical UART regardless of what the console is
                     * actually bound to (C8 port binding), and also bypassed
                     * the kernel log ring inconsistently with SYS_PUTNUM
                     * above. */
                    console_lock();             /* see SYS_PRINT */
                    console_putc((char)frame->a1);
                    console_unlock();
                    /* Flush at the end of a line, not of a character (Y5d,
                     * ).
                     *
                     * The UART's TX batch is per hart, and printk_unlock()
                     * used to be the only thing that emptied it. printk() no
                     * longer takes that lock, so a U-mode program writing
                     * character by character on hart 1 had its output sit in
                     * hart 1's batch indefinitely -- on hart 0 the shell's
                     * next cprintf() happened to flush it, which is why this
                     * looked like a second-hart bug rather than a missing
                     * flush.
                     *
                     * Flushing per-line rather than per-syscall avoids making one
                     * chan_call() per character, which is the defect batching
                     * exists to prevent. The line is the unit. A program that
                     * ends without a newline is covered by SYS_UEXIT below,
                     * which flushes before the task goes away. */
                    if ((char)frame->a1 == '\n') console_flush();
                    ret = 0;
                    break;
                case 15: /* SYS_GETCHAR (non-blocking: byte 0..255 or -1) */
                    console_flush();
                    if (console_has_char()) {
                        elf_set_waiting_stdin(sched_current_pid(), false);
                        ret = (long)(unsigned char)console_getc();
                    } else {
                        elf_set_waiting_stdin(sched_current_pid(), true);
                        ret = -1;
                    }
                    break;
                case 21: /* SYS_TICKS: the preemption tick counter */
                    /* A value, not a pointer, and read-only -- so it is safe
                     * to expose to U-mode as it stands.
                     *
                     * It exists to make U-mode preemptibility testable from
                     * inside a user program: ticker_count_tick() is reached
                     * only from the timer interrupt handler, so a program
                     * that reads this, spins without making a single syscall,
                     * and reads it again has direct evidence of whether a
                     * timer interrupt was taken while *it* was running. With
                     * interrupts masked in U-mode the count cannot move
                     * across that window, however long the spin. */
                    ret = (long)ticker_ticks();
                    break;
                case SYS_YIELD:
                    /* No pointer, no privileged state to hand out -- a plain
                     * cooperative yield: what a U-mode *driver* task needs,
                     * since its serve/poll loop must yield the way every
                     * kernel-mode driver task does via sched_yield(). */
                    sched_yield();
                    ret = 0;
                    break;
                case SYS_TIME_MS:
                    /* A value, not a pointer -- same shape as SYS_TICKS
                     * above, just wall-clock milliseconds instead of the
                     * raw preemption-tick count: what a U-mode driver
                     * task's pacing loop (e.g. heartbeat LED on/off timing)
                     * needs in place of calling time_get_ms() directly. */
                    ret = (long)time_get_ms();
                    break;
                case SYS_SLEEP_MS:
                    /* See kernel/include/kernel/ipc.h. A value, no
                     * pointer; capped at a minute so a garbage argument
                     * cannot park a driver for weeks. */
                    task_sleep_ms((uint32_t)frame->a1 > 60000u ? 60000u : (uint32_t)frame->a1);
                    ret = 0;
                    break;
                case SYS_LCD_SYNC:
                    if (frame->a1 == 0) {
                        lcdterm_sync_pre();
                    } else {
                        lcdterm_sync_post();
                    }
                    ret = 0;
                    break;
                case SYS_DELAY_US:
                    /*                      * SYS_TIME_MS's millisecond granularity is useless for a
                     * bit-bang protocol's microsecond-wide pulses (tm1638's
                     * ~3us clock high/low times). time_delay_us() itself
                     * reads RP2350's TIMER0 peripheral directly and, on this
                     * build, also services usb_cdc_task() inline inside its
                     * busy loop -- both kernel-only operations no U-mode
                     * domain has ever needed to be granted directly, so the
                     * delay runs here, in the kernel, rather than exposing
                     * that MMIO region to U-mode. Costs one ecall round-trip
                     * per call; for a display that updates a few times a
                     * second this is immaterial, and "coarse but honest" beats
                     * a calibrated busy-loop that would only be as reliable
                     * as its calibration (see user/progs/uspin.c's own
                     * SPIN_ITERATIONS comment for why that's fragile). */
                    time_delay_us((uint64_t)frame->a1);
                    ret = 0;
                    break;
                case SYS_CHAN_SERVE_WAIT: {
                    /* SYS_CHAN_SERVE_WAIT(name, buf, buf_max) -> request
                     * length, or -1. U-mode: the server half of the
                     * channel API SYS_CHAN_CALL's client half has had since
                     * C3 -- what a U-mode *driver* task needs to receive the
                     * request a chan_call() sent it. Blocks (via
                     * chan_serve_wait()'s task_block()) exactly as a
                     * kernel-mode driver task's own chan_serve_wait() call
                     * already does; SYS_CHAN_CALL calling into a task-owned
                     * endpoint already blocks its caller inside a syscall
                     * the same way, so this is not a new risk, just the
                     * same mechanism used from the other side.
                     *
                     * The endpoint's own request buffer is kernel memory
                     * (chan_register_task()'s req_buf) -- never directly
                     * readable from U-mode, so the request is copied out
                     * of it, validated against this task's domain the same
                     * way SYS_CHAN_CALL validates its own buffers. */
                    char kname[32];
                    if (strncpy_from_user(kname, frame->a1, sizeof(kname)) < 0) {
                        ret = -1;
                        break;
                    }
                    chan_endpoint_t *ep = chan_lookup(kname);
                    if (!ep) { ret = -1; break; }
                    uint32_t buf_max = (uint32_t)frame->a3;
                    if (buf_max > CHAN_SERVE_KBUF_CAP) buf_max = CHAN_SERVE_KBUF_CAP;
                    /* Copied straight from the endpoint's request buffer, not
                     * through a static one shared by every server (                     * review, as SYS_CHAN_CALL). */
                    int err;
                    uint32_t len = chan_serve_wait_user(ep, frame->a2, buf_max, &err);
                    /* Truncation is a failure, not a short read -- same
                     * discipline chan_call()'s resp_max enforces on the
                     * client side. */
                    if (len > buf_max || err) { ret = -1; break; }
                    ret = (long)len;
                    break;
                }
                case SYS_CHAN_SERVE_REPLY: {
                    /* SYS_CHAN_SERVE_REPLY(name, buf, len) -> 0, or -1. The
                     * response is copied from the task's memory straight
                     * into the endpoint's own response buffer by
                     * chan_serve_reply_user(), which also wakes
                     * the blocked caller -- mirrors SYS_CHAN_CALL's own
                     * copy-in-then-hand-to-the-endpoint shape. */
                    char kname[32];
                    if (strncpy_from_user(kname, frame->a1, sizeof(kname)) < 0) {
                        ret = -1;
                        break;
                    }
                    chan_endpoint_t *ep = chan_lookup(kname);
                    if (!ep) { ret = -1; break; }
                    uint32_t resp_len = (uint32_t)frame->a3;
                    if (resp_len > CHAN_SERVE_KBUF_CAP) { ret = -1; break; }
                    ret = chan_serve_reply_user(ep, frame->a2, resp_len);
                    break;
                }
                case SYS_UEXIT:
                    /* Y5d: push whatever this task batched before it goes.
                     *
                     * Here rather than in task_exit(), and the distinction is
                     * load-bearing: this is still an ordinary task context
                     * where blocking is allowed, and console_flush() ends in
                     * chan_call() to the uart task. Inside task_exit() the
                     * same call is what E4 proved fatal. A U-mode
                     * program whose last output has no newline -- the
                     * `user_probe` in kernel/shell.c prints "UMODE_OK" and
                     * exits -- reaches the wire because of this line. */
                    console_flush();
                    /* A U-mode task asking to end. task_exit() switches away
                     * and never returns, so this call does not come back here
                     * and the trap frame on this kernel stack is simply
                     * abandoned along with the task.
                     *
                     * a1 carries the program's return value. Recording it
                     * *here* rather than in task_exit() is what makes it
                     * mean something: this path is only reached by a task
                     * that asked to end, so a status recorded on it can
                     * never be confused with one from a task the fault
                     * handler killed. */
                    vfs_ufd_cleanup_task(sched_current_pid());
                    task_set_exit_status((long)frame->a1);
                    task_exit();
                    ret = 0; /* unreachable */
                    break;
                case SYS_REBOOT_BOOTSEL:
                    /* A U-mode task asking to reboot into BOOTSEL --
                     * drivers/usb_cdc.c's own U-mode "1200-baud touch"
                     * handler can detect the condition but cannot call
                     * rp2350_reboot_to_bootsel() itself (a bootrom
                     * ROM-table lookup and jump, privileged), the same
                     * shape SYS_UEXIT's own comment already describes.
                     * Does not return on success, same as the function
                     * it wraps; ret is only meaningful on the failure
                     * path (bootrom function not found, or a non-RP2350
                     * build, where this syscall is simply refused). */
#if defined(CONFIG_BOARD_RP2350)
                    rp2350_reboot_to_bootsel();
                    ret = -1; /* only reached if the reboot failed */
#else
                    ret = -1;
#endif
                    break;
                /* SYS_READ_FILE/SYS_WRITE_FILE stage the data through a page
                 * of this call's own. It was a static
                 * buffer per syscall -- too big for the trap stack -- shared
                 * by every caller: two harts could fill it at once, and on
                 * one hart a read that blocked in a driver task (the SD card)
                 * let another task's read into the same buffer before this
                 * one had copied it out. */
                case 13: { /* SYS_READ_FILE: vfs_read(path, buf, max_len) */
                    char kpath[128];
                    uint32_t want = (uint32_t)frame->a3;
                    if (want > SYS_FILE_DATA_MAX) want = SYS_FILE_DATA_MAX;
                    if (strncpy_from_user(kpath, frame->a1, sizeof(kpath)) < 0) {
                        ret = -1;
                        break;
                    }
                    char *kdata = (char *)palloc_pages(1);
                    if (!kdata) { ret = -1; break; }
                    int n = vfs_read(kpath, kdata, want);
                    /* Copied out only after the read succeeded, and only as
                     * many bytes as were actually produced. */
                    if (n < 0) ret = n;
                    else ret = (copy_to_user(frame->a2, kdata, (uint32_t)n) < 0) ? -1 : n;
                    palloc_free(kdata, 1);
                    break;
                }
                case 14: { /* SYS_WRITE_FILE: vfs_write(path, buf, len) */
                    char kpath[128];
                    uint32_t len = (uint32_t)frame->a3;
                    if (len > SYS_FILE_DATA_MAX) { ret = -1; break; }
                    if (strncpy_from_user(kpath, frame->a1, sizeof(kpath)) < 0) {
                        ret = -1;
                        break;
                    }
                    char *kdata = (char *)palloc_pages(1);
                    if (!kdata) { ret = -1; break; }
                    if (copy_from_user(kdata, frame->a2, len) < 0) ret = -1;
                    else ret = vfs_write(kpath, kdata, len);
                    palloc_free(kdata, 1);
                    break;
                }
                case SYS_OPEN: { /* (path, flags) -> ufd */
                    char kpath[256];
                    if (strncpy_from_user(kpath, frame->a1, sizeof(kpath)) < 0) {
                        ret = -1;
                        break;
                    }
                    ret = vfs_ufd_open(sched_current_pid(), kpath, (int)frame->a2);
                    break;
                }
                case SYS_CLOSE: { /* (ufd) -> 0/-1 */
                    ret = vfs_ufd_close(sched_current_pid(), (int)frame->a1);
                    break;
                }
                case SYS_READ: { /* (ufd, buf, len) -> bytes read */
                    uint32_t want = (uint32_t)frame->a3;
                    if (want > (uint32_t)PAGE_SIZE) want = (uint32_t)PAGE_SIZE;
                    if (want == 0) { ret = 0; break; }
                    char *kdata = (char *)palloc_pages(1);
                    if (!kdata) { ret = -1; break; }
                    int n = vfs_ufd_read(sched_current_pid(), (int)frame->a1, kdata, want);
                    if (n < 0) ret = n;
                    else ret = (copy_to_user(frame->a2, kdata, (uint32_t)n) < 0) ? -1 : n;
                    palloc_free(kdata, 1);
                    break;
                }
                case SYS_WRITE: { /* (ufd, buf, len) -> bytes written */
                    uint32_t len = (uint32_t)frame->a3;
                    if (len > (uint32_t)PAGE_SIZE) len = (uint32_t)PAGE_SIZE;
                    if (len == 0) { ret = 0; break; }
                    char *kdata = (char *)palloc_pages(1);
                    if (!kdata) { ret = -1; break; }
                    if (copy_from_user(kdata, frame->a2, len) < 0) ret = -1;
                    else ret = vfs_ufd_write(sched_current_pid(), (int)frame->a1, kdata, len);
                    palloc_free(kdata, 1);
                    break;
                }
                case SYS_LSEEK: { /* (ufd, offset, whence) -> new_offset */
                    int64_t pos = vfs_ufd_lseek(sched_current_pid(), (int)frame->a1,
                                                (int64_t)(long)frame->a2, (int)frame->a3);
                    ret = (long)pos;
                    break;
                }
                case SYS_STAT: { /* (path, lugal_stat_t *out) -> 0/-1 */
                    char kpath[256];
                    if (strncpy_from_user(kpath, frame->a1, sizeof(kpath)) < 0) {
                        ret = -1;
                        break;
                    }
                    vfs_stat_t vst;
                    if (vfs_stat(kpath, &vst) < 0) { ret = -1; break; }
                    lugal_stat_t ust = { .size = vst.size, .is_dir = vst.is_dir, ._pad = {0, 0, 0} };
                    ret = (copy_to_user(frame->a2, &ust, sizeof(ust)) < 0) ? -1 : 0;
                    break;
                }
                case SYS_FSTAT: { /* (ufd, lugal_stat_t *out) -> 0/-1 */
                    vfs_stat_t vst;
                    if (vfs_ufd_fstat(sched_current_pid(), (int)frame->a1, &vst) < 0) {
                        ret = -1;
                        break;
                    }
                    lugal_stat_t ust = { .size = vst.size, .is_dir = vst.is_dir, ._pad = {0, 0, 0} };
                    ret = (copy_to_user(frame->a2, &ust, sizeof(ust)) < 0) ? -1 : 0;
                    break;
                }
                case SYS_READDIR: { /* (ufd, index, name_out, name_max, lugal_stat_t *st) */
                    uint32_t name_max = (uint32_t)frame->a4;
                    if (name_max == 0) { ret = -1; break; }
                    if (name_max > 256u) name_max = 256u;
                    char kname[256];
                    vfs_stat_t vst = {0};
                    int rc = vfs_ufd_readdir(sched_current_pid(), (int)frame->a1,
                                             (uint32_t)frame->a2, kname, name_max,
                                             frame->a5 ? &vst : NULL);
                    if (rc < 0) { ret = rc; break; }
                    kname[name_max - 1u] = '\0';
                    uint32_t slen = 0;
                    while (kname[slen]) slen++;
                    if (copy_to_user(frame->a3, kname, slen + 1u) < 0) { ret = -1; break; }
                    if (frame->a5) {
                        lugal_stat_t ust = { .size = vst.size, .is_dir = vst.is_dir, ._pad = {0, 0, 0} };
                        if (copy_to_user(frame->a5, &ust, sizeof(ust)) < 0) { ret = -1; break; }
                    }
                    ret = rc;
                    break;
                }
                case SYS_MKDIR: { /* (path) -> 0/-1 */
                    char kpath[256];
                    if (strncpy_from_user(kpath, frame->a1, sizeof(kpath)) < 0) { ret = -1; break; }
                    ret = vfs_mkdir(kpath);
                    break;
                }
                case SYS_UNLINK: { /* (path) -> 0/-1 */
                    char kpath[256];
                    if (strncpy_from_user(kpath, frame->a1, sizeof(kpath)) < 0) { ret = -1; break; }
                    ret = vfs_remove(kpath);
                    break;
                }
                case SYS_RMDIR: { /* (path) -> 0/-1 */
                    char kpath[256];
                    if (strncpy_from_user(kpath, frame->a1, sizeof(kpath)) < 0) { ret = -1; break; }
                    ret = vfs_rmdir(kpath);
                    break;
                }
                case SYS_RENAME: { /* (from, to) -> 0/-1 */
                    char kfrom[256], kto[256];
                    if (strncpy_from_user(kfrom, frame->a1, sizeof(kfrom)) < 0 ||
                        strncpy_from_user(kto, frame->a2, sizeof(kto)) < 0) {
                        ret = -1;
                        break;
                    }
                    ret = vfs_rename(kfrom, kto);
                    break;
                }
                default:
#if defined(CONFIG_KOBJ)
                    /* 45.3b: the kernel objects a confined runtime uses
                     * (kernel/kobj_sys.c). One number per operation. */
                    if (sys_nr >= SYS_KOBJ_BASE && sys_nr < SYS_KOBJ_BASE + KOBJ_OP_COUNT) {
                        ret = kobj_syscall((unsigned)(sys_nr - SYS_KOBJ_BASE), frame->a1, frame->a2,
                                           frame->a3, frame->a4, frame->a5);
                        break;
                    }
#endif
                    printk("[Syscall] Unknown syscall nr %ld requested\n", (long)sys_nr);
                    ret = -1;
                    break;
            }

            frame->a0 = (uintptr_t)ret;
            /* Advance EPC past 4-byte ecall instruction */
            frame->epc += 4;
            return;
        }

        /* B3: a fault taken *from U-mode* kills that task instead of halting
         * the machine. Containment is the entire point of running a task in
         * U-mode -- a kernel that halts whenever a user task misbehaves has
         * enforcement but no benefit from it.
         *
         * The previous privilege level comes from the saved status word, where
         * the hardware recorded it: MPP is mstatus[12:11], SPP is sstatus[8].
         * Zero means the trap came from U-mode. */
#if defined(CONFIG_MODE_S)
        bool from_user = ((frame->status >> 8) & 1u) == 0;
#else
        bool from_user = ((frame->status >> 11) & 3u) == 0;
#endif
        if (from_user) {
            /* X5: record what the other harts were doing at this instant,
             * before the kill switches us away. A no-op unless a load is
             * running (kernel/smp.c), so it costs an ordinary fault nothing
             * but a predictable branch. */
            smp_load_note_fault();
            printk_critical("\n[Trap] User task faulted: cause %lu, epc=0x%lx, addr=0x%lx -- "
                   "terminating the task\n",
                   (unsigned long)code, (unsigned long)frame->epc,
                   (unsigned long)frame->tval);
            vfs_ufd_cleanup_task(sched_current_pid());
            task_exit(); /* switches away; never returns */
        }

        /* An illegal instruction during a deliberate hardware probe is an
         * answer, not a failure: record it and step over the instruction.
         * See arch/trap.h for why this is narrowed to cause 2 only. */
        if (g_probe_active && code == 2) {
            g_probe_faulted = true;
            frame->epc += 4; /* CSR instructions have no compressed encoding */
            return;
        }

        /* One shot per hart. A second fault while reporting the first means
         * the reporting itself is what faulted, and re-entering here would
         * report *that* -- forever.
         *
         * Not hypothetical, and not cheap: soak14/run25 caught it. The first
         * line of the dump printed, the second never did, and QEMU's
         * guest-error channel then logged
         * `reserved bits set in PTE: addr: 0x802ca000 pte: 0xffffffffffffffff`
         * **2,820,123 times** -- one address, one bad entry, a tight fault
         * loop. That run took 795 s instead of 178 s; the next occurrence
         * (run 23) ran into the 1200 s wall and reported nothing at all.
         *
         * So every truncated capture of this bug has been the handler dying
         * mid-sentence, not the console. The whole point of this path is to
         * explain a crash, and the version that faults explains less than
         * nothing: it destroys the evidence and then buries it under three
         * million lines. Halting on re-entry keeps whatever did reach the
         * wire, and keeps the run short enough to still be a test result.
         *
         * Per hart, not global: the other hart taking its own unrelated fault
         * should still get to report it. */
        {
            static volatile uint8_t in_fatal[MAX_HARTS];
            uint32_t fh = hart_id();
            if (fh < MAX_HARTS) {
                if (in_fatal[fh]) {
                    /* No printing: printing is what we are protecting against.
                     * A bare halt, and the log already holds the first fault. */
                    for (;;) { __asm__ __volatile__("wfi"); }
                }
                in_fatal[fh] = 1;
            }
        }

        /* Fatal exception hang.
         *
         * Everything printed from here down uses printk_critical(): a dump
         * that blocks is a dump that never appears, and this path is reached
         * precisely when the machinery printk() depends on may be what is
         * broken. It cannot block, cannot yield, and drops bytes rather than
         * wait -- see kernel/printk.c.
         *
         * The faulting instruction is read back and printed, but only from
         * an address that is known to be readable: a fault whose epc is
         * garbage would otherwise take a second fault inside the handler
         * that is reporting the first, and the register dump -- the whole
         * point of getting here -- would never be printed.
         *
         * The window comes from the board's own linker script (G1,
         * ). It used to be a hardcoded
         * 0x10000000..0x20082000 -- RP2350's XIP flash through its SRAM, and
         * QEMU virt's RAM -- with a CONFIG_BOARD_ESP32P4 arm bolted on when
         * that board turned out to link at 0x4FF00000 and would otherwise
         * have printed inst=0x00000000 for every fault, indistinguishable
         * from a genuine zero word.
         *
         * It is still a fact about a board; it is now stated where board
         * facts belong. _inst_lo/_inst_hi span whatever that target executes
         * from -- RAM on three of them, flash and RAM together on RP2350,
         * which runs .text in place and .ramfunc from SRAM. */
        extern char _inst_lo[];
        extern char _inst_hi[];
        const uintptr_t inst_lo = (uintptr_t)_inst_lo;
        const uintptr_t inst_hi = (uintptr_t)_inst_hi;
        uint32_t inst_val = 0;
        if (frame->epc >= inst_lo && frame->epc < inst_hi - 4u) {
            const uint8_t *p = (const uint8_t *)frame->epc;
            inst_val = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        }
        printk_critical("\n[Trap Exception] Cause: 0x%lx, epc=0x%lx, tval=0x%lx, inst=0x%08x\n",
               (unsigned long)code, (unsigned long)frame->epc, (unsigned long)frame->tval, (unsigned int)inst_val);
        printk_critical("[Trap Register Dump] a0=0x%lx, a1=0x%lx, sp=0x%lx, ra=0x%lx\n",
               (unsigned long)frame->a0, (unsigned long)frame->a1, (unsigned long)frame->sp, (unsigned long)frame->ra);

        /* Say which side of .text epc and ra fall on, rather than printing
         * two bare numbers and leaving the arithmetic to whoever reads the
         * log.
         *
         * This is not a convenience: without it, an epc in .rodata or outside
         * .text is hard to place because nm's "nearest preceding symbol" lands
         * on whatever global happens to sit below, and .rodata's string literals
         * have no symbols at all, so a jump into a string looks like a jump
         * into the unrelated array in front of it. A log that says
         * OUTSIDE-TEXT at the moment it happens cannot drift away from its
         * build. */
        {
            extern char _ktext_lo[];
            extern char _ktext_hi[];
            const uintptr_t klo = (uintptr_t)_ktext_lo, khi = (uintptr_t)_ktext_hi;
            printk_critical("[Trap Where] epc %s .text, ra %s .text  (.text 0x%lx..0x%lx)\n",
                   (frame->epc >= klo && frame->epc < khi) ? "IN" : "OUTSIDE",
                   (frame->ra  >= klo && frame->ra  < khi) ? "IN" : "OUTSIDE",
                   (unsigned long)klo, (unsigned long)khi);
        }

#if defined(CONFIG_BOARD_ESP32P4)
        /* 47.4: an access fault on the P4 is usually the cache's answer, not
         * the core's (an error response on a fill or an eviction), and the
         * cache says why: its L1/L2 "access fail" status with the failing
         * address and requester, and the flash (C) and PSRAM (S) controllers'
         * raw interrupt status. Addresses from tools/gen/p4_regs.py, equal
         * in hw_ver1 and hw_ver3. */
        if (code == 1 || code == 5 || code == 7) {
            #define P4R(a) (*(volatile uint32_t *)(uintptr_t)(a))
            printk_critical("[Trap Cache] L1 fail raw 0x%lx, L1D fail id/attr 0x%08lx addr 0x%08lx; "
                            "L2 fail raw 0x%lx id/attr 0x%08lx addr 0x%08lx; "
                            "MSPI flash int 0x%08lx, psram int 0x%08lx\n",
                            (unsigned long)P4R(0x3ff10174u), (unsigned long)P4R(0x3ff10230u),
                            (unsigned long)P4R(0x3ff10234u), (unsigned long)P4R(0x3ff102f4u),
                            (unsigned long)P4R(0x3ff10390u), (unsigned long)P4R(0x3ff10394u),
                            (unsigned long)P4R(0x5008c0c8u), (unsigned long)P4R(0x5008e0c8u));
            #undef P4R
        }
#endif

        /* Which task, and what it was standing on.
         *
         * Added while chasing E4 priostress fault, where the whole
         * dump was "ra=0, epc=0, sp=<an address>" and the first question --
         * whose stack is that? -- took a reproduction run to answer by
         * arithmetic. ctx_switch() restores ra from the word at the incoming
         * sp and then adds the frame size, so the sixteen words below sp are
         * the frame it just restored: printing them turns "the frame was
         * corrupt" from an inference into a reading. Only ever runs once, on
         * the way to a halt. */
        {
            int fpid = sched_current_pid();
            const char *fname = "?";
            int fstate = 0;
            for (uint32_t i = 0; i < MAX_TASKS; i++) {
                int p2; int s2; const char *n2;
                if (sched_task_info(i, &p2, &s2, &n2) && p2 == fpid) {
                    fname = n2 ? n2 : "?"; fstate = s2; break;
                }
            }
            printk_critical("[Trap Context] pid=%d '%s' state=%s\n",
                   fpid, fname, sched_state_name(fstate));

            uintptr_t base = frame->sp - 16 * sizeof(uintptr_t);
            if (base >= inst_lo && base + 16 * sizeof(uintptr_t) < inst_hi) {
                const uintptr_t *w = (const uintptr_t *)base;
                for (int r = 0; r < 4; r++) {
                    printk_critical("[Trap Frame] 0x%lx: %08lx %08lx %08lx %08lx\n",
                           (unsigned long)(base + (uintptr_t)r * 4 * sizeof(uintptr_t)),
                           (unsigned long)w[r*4+0], (unsigned long)w[r*4+1],
                           (unsigned long)w[r*4+2], (unsigned long)w[r*4+3]);
                }
            }
        }
        { extern void sched_dump_table(void); sched_dump_table(); }
        printk_critical("[Fatal] System halted due to unhandled exception.\n");
#if defined(CONFIG_BOARD_VISIONFIVE2)
        {
            extern bool board_reset(void);
            (void)board_reset();
        }
#endif
        while (1) {
            __asm__ __volatile__("wfi");
        }
    }
}

#if defined(CONFIG_BOARD_ESP32C6)
/* With interrupts masked: a handler masks lines in the same word (see
 * arch_irq_enable()), and an interrupted read-modify-write here would undo it. */
void esp32c6_irq_mask(uint32_t line) {
    uintptr_t f = irq_save();
    C6_PLIC_ENABLE &= ~(1u << line);
    irq_restore(f);
}
void esp32c6_irq_unmask(uint32_t line) {
    uintptr_t f = irq_save();
    C6_PLIC_ENABLE |= (1u << line);
    irq_restore(f);
}
#endif
