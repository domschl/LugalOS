#include "lugalos_config.h"
#include "kernel/meminfo.h"
#include "kernel/hart.h"

.section .text.entry
.global _start
.global trap_vector_entry

#if __riscv_xlen == 64
#define REG_S sd
#define REG_L ld
#define REGBYTES 8
#else
#define REG_S sw
#define REG_L lw
#define REGBYTES 4
#endif

_start:
#if defined(CONFIG_SBI)
    /* 64-byte RISC-V Linux Image header (Documentation/riscv/boot-image-header.rst)
     * validated by U-Boot's `booti 0x40200000 - ${fdtcontroladdr}`. */
    .option push
    .option norvc
    j _sbi_start                        /* 0x00: code0 (4 bytes) */
    .word 0                             /* 0x04: code1 */
    .dword 0x200000                     /* 0x08: text_offset (2 MB from 0x40000000) */
    .dword _bss_end - _start            /* 0x10: image_size */
    .dword 0                            /* 0x18: flags (little-endian) */
    .word 2                             /* 0x20: version (0.2) */
    .word 0                             /* 0x24: res1 */
    .dword 0                            /* 0x28: res2 */
    .ascii "RISCV\0\0\0"                /* 0x30: magic */
    .ascii "RSC\x05"                    /* 0x38: magic2 */
    .word 0                             /* 0x3c: res3 */
    .option pop

_sbi_start:
    /* U-Boot's booti enters in S-mode on all active U74 harts (1..4) via
     * smp_call_function() with a0 = hartid, a1 = DTB physical address.
     * Designate hart 1 as the primary boot hart; park harts 2..4 immediately
     * so they do not share _stack_top or race the .bss clear. */
    csrw sie, zero
    csrci sstatus, 2                    /* clear sstatus.SIE */
    li t0, 0x6000
    csrc sstatus, t0                    /* clear sstatus.FS (FPU disabled in kernel) */
    fence.i
    mv tp, a0                           /* park raw hartid in tp across .bss clear */
    mv s2, a1                           /* preserve DTB physical address across .bss clear */
    la t0, trap_vector_entry
    csrw stvec, t0
    li t0, 1
#if CONFIG_ENABLE_SMP
    bne tp, t0, .Lsbi_secondary
#else
    bne tp, t0, .Lsecondary_hart_loop
#endif
    la sp, _stack_top
#else
    /* Only hart 0 executes kernel_main; secondaries park below (or, with
     * CONFIG_ENABLE_SMP on QEMU, fall through to the secondary path).
     *
     * This used to say "RP2350 boots both cores". It does not: measured
     * 2026-09-04, core 1 sits in the bootrom until sent the SIO FIFO launch
     * sequence. On RP2350 the mhartid test here is dead code. On QEMU both
     * harts really do arrive. See kernel/smp.c. */
    csrr t0, mhartid
#if !CONFIG_ENABLE_SMP || defined(CONFIG_BOARD_RP2350)
    bnez t0, .Lsecondary_hart_loop
#endif

    /* Park the raw hart id until .bss has been cleared and
     * SETUP_HART_POINTER can turn it into this hart's record pointer.
     *
     * It has to be captured *here*, not there: on CONFIG_MODE_S this code
     * mret's down to S-mode a few instructions below, and mhartid is an
     * M-mode CSR -- reading it after the transition traps as an illegal
     * instruction. tp survives the transition, the .data copy and the .bss
     * clear, none of which touch it. */
    mv tp, t0

    /* Setup Machine trap vector base address first.
     *
     * Not on the C6: its mtvec is hardwired to *vectored* mode and its base must
     * be 256-byte aligned (measured, 45.3a: writing 0x40800200 reads back
     * 0x40800201), so the vector is a table, installed below once the flash that
     * holds the rest of the kernel is mapped. Until then a trap goes to the ROM's
     * own handler, which is the right place for one that happens before this
     * kernel can report anything. */
#if !defined(CONFIG_BOARD_ESP32C6)
    la t0, trap_vector_entry
    csrw mtvec, t0
#endif

    /* Disable M-mode interrupts */
    csrw mstatus, zero

    /* Setup stack pointer.
     *
     * The SMP branches in this file are QEMU-only (`&& !CONFIG_BOARD_RP2350`
     * throughout): RP2350 never executes _start at all -- it enters at
     * _reset_handler in arch/riscv/rp2350/boot_header.S, and its core 1 is
     * launched into core1_entry there by the bootrom rather than released
     * from a spin loop here. Two boot paths, and this is the other one.
     *
     * Every hart needs its own; sharing one would have two harts pushing to
     * the same address before either reaches C. Hart 0 keeps the linker's
     * boot stack, secondaries get .stack_secondary (see linker/rv64_mmu.ld).
     * Only hart 1 is supported, which MAX_HARTS already says. */
#if CONFIG_ENABLE_SMP && !defined(CONFIG_BOARD_RP2350)
    beqz tp, .Lprimary_stack
    la sp, _stack_secondary_top
    j .Lhave_stack
.Lprimary_stack:
#endif
    la sp, _stack_top
.Lhave_stack:

#if defined(CONFIG_BOARD_ESP32P4)
#if CONFIG_ENABLE_SMP
    /* Hart 0 only. 34.10, .
     *
     * Core 1 enters here too -- its boot address is `_start`, so it takes the
     * same path and the same secondary branch below. It must not take *this*
     * block: the watchdogs were disarmed once at boot and re-disarming them is
     * merely pointless, but esp32p4_xip_map() disables the L2 cache, rewrites
     * the flash MMU and re-enables it, and doing that underneath a core 0 that
     * is executing from the window being remapped is not pointless at all.
     *
     * The other secondary-hart guards in this file sit lower, after .data and
     * .bss; this one has to be here because what follows it is unsafe rather
     * than merely redundant. */
    bnez tp, .Lp4_skip_boot_setup
#endif
    /* Map flash into the CPU's address space, before anything else.
     * U2, .
     *
     * On this board .text and .rodata are not in RAM -- they are fetched
     * from the flash window at 0x40000000, which nothing has pointed at the
     * OS image yet. So *every instruction after this point that is not in
     * .boot* depends on this call having happened, including the .bss clear
     * below and every `call` in the rest of this file.
     *
     * It goes here, immediately after the stack exists, because that is the
     * earliest point a C function can be called at all and the latest point
     * that is still safe. Everything above runs from .boot (this file) and
     * touches only CSRs and linker symbols; nothing above dereferences
     * .rodata or calls into the kernel.
     *
     * esp32p4_xip_map() is in .boot.text beside this code. It reports
     * nothing: there is no console for several hundred milliseconds yet, and
     * its own .rodata would be in the window it has not mapped. */
    /* The ROM armed two watchdogs for the second-stage image it just
     * loaded. Disarm them before anything slow happens -- a full boot takes
     * longer than they allow, and the symptom is a kernel that reaches its
     * shell and then resets. See xip_esp32p4.c. */
    /* What the loader passed (drivers/include/drivers/ota_esp32p4.h): a0 its
     * magic, a1 the XIP half's flash address, a2 flags, a3 the slot. Kept in
     * saved registers across the watchdog call, then handed to the mapping. */
    mv s2, a0
    mv s3, a1
    mv s4, a2
    mv s5, a3
    call esp32p4_boot_wdt_disable
    mv a0, s2
    mv a1, s3
    mv a2, s4
    mv a3, s5
    call esp32p4_xip_map
#if CONFIG_ENABLE_SMP
.Lp4_skip_boot_setup:
#endif
#endif

#if defined(CONFIG_BOARD_ESP32C6)
    /* the C6 boots like the P4's U2 -- one boot
     * path with new first steps, not a second stage with its own entry.
     *
     * .text and .rodata are in the flash window at 0x42000000, which nothing has
     * pointed at the OS image yet, so every instruction after this point that is
     * not in .boot depends on esp32c6_xip_map() having run. Both functions are in
     * .boot.text beside this code and touch only registers and ROM (see
     * arch/riscv/common/xip_esp32c6.c for why they may not use a string, a table
     * or a call into the kernel). The watchdogs first: a boot from flash arms
     * two the ROM expects the bootloader to disarm. */
    /* Boot breadcrumbs: LP_AON store register 0 (0x600B1000) survives a reset, so after a boot that
     * says nothing -- no console, no LED -- `peek 600b1000` from a RAM-loaded kernel says how far
     * this one got: 0x10 entry, 0x11 watchdogs off, 0x12 flash mapped, then kernel/main.c's. */
    /* What the loader passed (drivers/include/drivers/ota_esp32c6.h): a0 its
     * magic, a1 the XIP half's flash address, a2 flags, a3 the slot. Kept in
     * saved registers across the watchdog call, then handed to the mapping. */
    mv s2, a0
    mv s3, a1
    mv s4, a2
    mv s5, a3
    li t1, 0x600B1000
    li t2, 0x10
    sw t2, 0(t1)
    call esp32c6_boot_wdt_disable
    li t1, 0x600B1000
    li t2, 0x11
    sw t2, 0(t1)
    mv a0, s2
    mv a1, s3
    mv a2, s4
    mv a3, s5
    call esp32c6_xip_map
    li t1, 0x600B1000
    li t2, 0x12
    sw t2, 0(t1)

    /* The trap vector, now that the table is reachable: vectored mode (the
     * hardware forces it), base 256-aligned (trap_vector_table below). */
    la t0, trap_vector_table
    ori t0, t0, 1
    csrw mtvec, t0
#endif

#if defined(CONFIG_MODE_S)
    /* Configure PMP0 to grant S/U-mode full access to all memory */
    li t0, -1
    csrw pmpaddr0, t0
    li t0, 0x1f
    csrw pmpcfg0, t0

    /* Let S-mode read the time counter. `rdtime` is not a plain instruction:
     * it traps as illegal unless M-mode grants it via mcounteren.TM. The
     * timer code reads the current time before programming a deadline, so
     * without this the whole path looks like "Sstc unavailable" when in fact
     * it was the clock read that faulted. Bits 0..2 are CY, TM, IR. */
    li t0, 0x7
    csrw mcounteren, t0

    /* Unlock Sstc so S-mode can program its own timer via stimecmp.
     * Without menvcfg.STCE the CSR access traps, and this build has no SBI
     * firmware underneath to ask instead -- entry.S performs the M->S
     * transition itself. menvcfg is a 64-bit CSR on RV64; STCE is bit 63. */
    li t0, 1
    slli t0, t0, 63
    csrs 0x30a, t0          /* menvcfg */

    /* Delegate all exceptions and interrupts to S-mode */
    li t0, 0xffff
    csrw mideleg, t0
    csrw medeleg, t0

    /* Set mstatus.MPP = 01 (Supervisor Mode: bits 12:11 = 01) */
    csrr t0, mstatus
    li t1, ~(3 << 11)
    and t0, t0, t1
    li t1, (1 << 11)
    or t0, t0, t1
    csrw mstatus, t0

    /* Set mepc to S-mode entry point */
    la t0, s_mode_start
    csrw mepc, t0

    /* Enter S-mode via mret */
    mret

s_mode_start:
    /* Setup Supervisor trap vector base address */
    la t0, trap_vector_entry
    csrw stvec, t0
#endif
#endif /* CONFIG_SBI */

#if CONFIG_ENABLE_SMP && !defined(CONFIG_BOARD_RP2350) && !defined(CONFIG_SBI)
    /* Everything above is per-hart CSR state and every hart must do it for
     * itself. Everything below -- the .data copy, the .bss clear, the stack
     * paint -- is one-time image setup that exactly one hart may do. */
    bnez tp, .Lsecondary_wait
#endif

    /* Copy .data section from Flash to SRAM if _sidata != _data_start */
    la t0, _sidata
    la t1, _data_start
    la t2, _data_end
    beq t0, t1, .Lskip_data_copy
.Lcopy_data_loop:
    bgeu t1, t2, .Lskip_data_copy
    REG_L t3, 0(t0)
    REG_S t3, 0(t1)
    addi t0, t0, REGBYTES
    addi t1, t1, REGBYTES
    j .Lcopy_data_loop
.Lskip_data_copy:

    /* Clear BSS section */
    la t0, _bss_start
    la t1, _bss_end

1:
    bgeu t0, t1, 2f
    REG_S zero, 0(t0)
    addi t0, t0, REGBYTES
    j 1b

2:
#if defined(CONFIG_SBI)
    /* Record the boot hart id and DTB physical address after .bss is zeroed. */
    la t0, g_boot_hart
    sw tp, 0(t0)
    la t0, g_dtb_pa
    sd s2, 0(t0)
#endif
    /* Paint the unused boot stack so its high-water mark can be recovered
     * later (kernel/meminfo.c, /proc/meminfo). [_stack_bottom, sp) is exactly
     * the part nothing has touched: sp is still _stack_top for the primary
     * hart -- the .data copy and .bss clear above use no stack, and anything
     * that did would have pushed *below* sp and already returned. So this
     * cannot clobber live data no matter what precedes it.
     *
     * Deliberately last, after .bss is cleared: .bss and .stack are adjacent
     * in most of the linker scripts here, and clearing .bss with a length
     * that ran past _bss_end would silently erase the paint rather than
     * corrupt anything, making the bug look like "the stack is never used".
     * (linker/esp32p4.ld is the exception -- it puts the stack at the top of
     * its region with the unused remainder between, so an overflow there has
     * somewhere harmless to go first. The ordering below is right either
     * way, and this comment is the reason it is not merely accidental.)
     *
     * t0-t2 are all dead at this point (the copy and clear loops are done).
     *
     * NOTE: this is the *QEMU* boot path only. RP2350 enters at
     * _reset_handler in arch/riscv/rp2350/boot_header.S and never runs any of
     * the code above, which is why the paint is a shared macro rather than
     * something written out here. */
    PAINT_BOOT_STACK t0, t1, t2

    /* tp stops being the raw hart id and becomes this hart's record (S0,
     * kernel/include/kernel/hart.h). After the .bss clear above, because
     * g_harts lives in .bss. Before the first call, because the trap vector
     * dereferences tp on every kernel trap from here on. */
    SETUP_HART_POINTER t0, t1

    /* Jump to C kernel entry point */
    call kernel_main

    /* Hang if kernel_main returns or for secondary harts */
3:
.Lsecondary_hart_loop:
    wfi
    j 3b

#if CONFIG_ENABLE_SMP && defined(CONFIG_SBI)
.Lsbi_secondary:
    /* Only U74 application harts 2..4 may join the scheduler; hart 0 is the
     * M-mode S7 monitor core and must never enter S-mode kernel code.
     * Give each secondary hart (tp = 2..4) its own 16 KB slice of the 64 KB
     * .stack_secondary region: sp = _stack_secondary_bottom + (tp - 1) * 16384. */
    li t0, 2
    bltu tp, t0, .Lsecondary_hart_loop
    li t0, MAX_HARTS
    bgeu tp, t0, .Lsecondary_hart_loop
    la sp, _stack_secondary_bottom
    addi t0, tp, -1
    slli t0, t0, 14
    add sp, sp, t0
    j .Lsecondary_wait
#endif

#if CONFIG_ENABLE_SMP && !defined(CONFIG_BOARD_RP2350)
/* --- Secondary hart entry ---
 *
 * Reached with this hart's own CSRs configured, its own stack, and the raw
 * hart id still in tp. It must not touch memory the primary has not finished
 * preparing, so it waits here for an explicit release.
 *
 * The release is a *magic value*, not "nonzero", and that is deliberate.
 * g_smp_release lives in .bss, which the primary is in the middle of
 * clearing while this loop runs -- so before that clear the word holds
 * whatever the RAM held, and a nonzero test could let this hart through into
 * a kernel whose .bss is half-zeroed. Requiring one specific 32-bit value
 * makes an accidental release vanishingly unlikely, and the primary writes
 * it only after SETUP_HART_POINTER and kernel_main have had their turn. Same
 * reasoning as STACK_POISON's choice of a byte-uniform improbable pattern.
 */
.Lsecondary_wait:
    la t0, g_smp_release
    li t2, SMP_RELEASE_MAGIC
1:
    lw t1, 0(t0)
    bne t1, t2, 1b

    /* Safe now: .bss is cleared, so g_harts is zeroed and this hart may take
     * its record. */
    SETUP_HART_POINTER t0, t1
    call secondary_main
    /* secondary_main() does not return; if it ever does, park. */
    j .Lsecondary_hart_loop
#endif

/* --- Trap CSR names, by privilege mode ---
 * The two builds differ only in which CSR set they use, never in structure:
 * Rule 0 applied to the trap path. */
#if defined(CONFIG_MODE_S)
#define CSR_SCRATCH sscratch
#define CSR_EPC     sepc
#define CSR_STATUS  sstatus
#define CSR_CAUSE   scause
#define CSR_TVAL    stval
#else
#define CSR_SCRATCH mscratch
#define CSR_EPC     mepc
#define CSR_STATUS  mstatus
#define CSR_CAUSE   mcause
#define CSR_TVAL    mtval
#endif

#define TRAP_FRAME_SIZE (36 * REGBYTES)

/* Interrupt / Exception vector entry point.
 *
 * B3: the trap path now switches stacks, which U-mode requires -- a trap from
 * user code must not keep running on the user's stack, or a task could hand
 * the kernel a bogus (or hostile) sp. Before B3 this vector simply reused the
 * interrupted sp, which is fine while only the kernel ever traps.
 *
 * The invariant is one line, and everything here follows from it:
 *
 *     CSR_SCRATCH holds a pointer to THIS HART'S RECORD (hart_t, see
 *     kernel/include/kernel/hart.h) while U-mode is running, and ZERO while
 *     the kernel is running.
 *
 * So a single csrrw both switches stacks and reveals where the trap came
 * from: if the swapped-in value is non-zero we were in U-mode and now hold
 * the hart record (whose first word is the kernel stack to switch onto); if
 * it is zero we were already in the kernel and the swap is simply undone. No
 * separate "am I in user mode" flag exists to get out of sync with reality.
 *
 * S0 changed *what* the CSR
 * points at -- the kernel sp used to sit in the register itself and now sits
 * in the record's first word -- and nothing about the shape of the test. The
 * substance got slightly stronger on the way past: the non-zero value being
 * branched on is now a .bss address fixed at link time rather than a stack
 * pointer, so "a task whose sp is somehow zero looks like a kernel trap" is
 * no longer expressible.
 *
 * The other half of S0 is `tp`. While the kernel executes, tp holds this
 * hart's record; while U-mode executes, tp belongs to the user program. The
 * vector below is where the swap happens in each direction, which is why the
 * frame's tp slot is written in the two paths separately rather than in the
 * common save block: on the way in from U-mode the slot has to receive the
 * *user's* tp, taken before the kernel's is installed over it. */
/* 16-byte aligned everywhere, 64 on the ESP32-P4.
 *
 * mtvec's low bits are not address bits, and on this chip they are not ours
 * to choose either: the P4's CLIC hardwires MODE to 3 (E0 section 8, and E1
 * read `MTVEC : 0x4ff00003` off the factory app's own crash dump before we
 * had written a line). The RISC-V CLIC specification makes mtvec[5:2]
 * reserved in that mode, so a base that is not 64-byte aligned can come back
 * truncated -- and a truncated vector base points into the middle of this
 * function, which presents as an unexplained hang on the first exception
 * rather than as anything to do with alignment.
 *
 * 64 bytes costs at most 48 bytes of padding once, in a section that is
 * already page-aligned around it. The other targets keep 16 because their
 * mtvec is in direct or vectored mode, where only bits [1:0] are the mode
 * field. */
#if defined(CONFIG_BOARD_ESP32C6)
/* The C6's vector table (45.4.2). mtvec is forced to vectored mode: a synchronous
 * exception enters at BASE, interrupt n at BASE + 4*n, and BASE must be 256-byte
 * aligned or the hardware rounds it down into whatever precedes it (found the
 * hard way in 45.3a: a handler at an unaligned address restarted the program from
 * _start). 32 interrupt lines, one slot each, every slot a jump to the one
 * handler below -- which decodes mcause itself, exactly as on every other target.
 * `.option norvc` keeps each jump 4 bytes so the slots are where the hardware looks. */
.align 8
.global trap_vector_table
trap_vector_table:
    .option push
    .option norvc
    .rept 32
    j trap_vector_entry
    .endr
    .option pop
#endif
#if defined(CONFIG_BOARD_ESP32P4)
.align 6
#else
.align 4
#endif
trap_vector_entry:
    csrrw sp, CSR_SCRATCH, sp
    bnez sp, .Ltrap_from_user

    /* Zero came back: this was a kernel trap, so CSR_SCRATCH was 0 and now
     * holds the interrupted sp. Undo the swap to restore both. tp already
     * holds this hart's record -- the kernel never stops holding it -- so the
     * frame's tp slot just receives it back unchanged. */
    csrrw sp, CSR_SCRATCH, sp
    addi sp, sp, -TRAP_FRAME_SIZE

    /* Zero-memory-write stack bounds guard: catch nested-trap underflow before
     * any store can wrap below RAM into MMIO/flash. Park t0 in CSR_SCRATCH
     * (known 0 on kernel entry). */
    csrw CSR_SCRATCH, t0
    la t0, _ram_start
    bltu sp, t0, .Ltrap_sp_underflow
    la t0, _ram_end
    addi t0, t0, -TRAP_FRAME_SIZE
    bgtu sp, t0, .Ltrap_sp_underflow
    csrr t0, CSR_SCRATCH
    csrw CSR_SCRATCH, zero

    REG_S tp,  3*REGBYTES(sp)
    j .Ltrap_save

.Ltrap_sp_underflow:
    csrw CSR_SCRATCH, zero
    mv a0, sp
    csrr a1, CSR_EPC
    csrr a2, CSR_CAUSE
    csrr a3, CSR_TVAL
    la sp, _stack_top
    call trap_stack_panic
.Ltrap_sp_halt:
    wfi
    j .Ltrap_sp_halt

.Ltrap_from_user:
    /* sp holds this hart's record, CSR_SCRATCH holds the user's sp, and tp is
     * still whatever the user program had in it.
     *
     * There is no stack to spill onto yet -- the user's is not trustworthy
     * and the kernel's is what we are about to go and fetch -- so one
     * register is spilled into the record itself (hart_t::tmp exists for
     * exactly these eight instructions and nothing else). */
    REG_S t0,  HART_OFF_TMP(sp)
    mv t0, sp                          /* t0 = this hart's record */
    REG_L sp,  HART_OFF_KERNEL_SP(t0)  /* onto the task's kernel stack */
    addi sp, sp, -TRAP_FRAME_SIZE
    REG_S tp,  3*REGBYTES(sp)          /* the USER's tp, before it is replaced */
    mv tp, t0                          /* kernel invariant: tp = hart record */
    REG_L t0,  HART_OFF_TMP(tp)        /* and the user's t0 back, for the frame */

.Ltrap_save:
    REG_S ra,  0*REGBYTES(sp)
    REG_S gp,  2*REGBYTES(sp)
    REG_S t0,  4*REGBYTES(sp)
    REG_S t1,  5*REGBYTES(sp)
    REG_S t2,  6*REGBYTES(sp)
    REG_S s0,  7*REGBYTES(sp)
    REG_S s1,  8*REGBYTES(sp)
    REG_S a0,  9*REGBYTES(sp)
    REG_S a1, 10*REGBYTES(sp)
    REG_S a2, 11*REGBYTES(sp)
    REG_S a3, 12*REGBYTES(sp)
    REG_S a4, 13*REGBYTES(sp)
    REG_S a5, 14*REGBYTES(sp)
    REG_S a6, 15*REGBYTES(sp)
    REG_S a7, 16*REGBYTES(sp)
    REG_S s2, 17*REGBYTES(sp)
    REG_S s3, 18*REGBYTES(sp)
    REG_S s4, 19*REGBYTES(sp)
    REG_S s5, 20*REGBYTES(sp)
    REG_S s6, 21*REGBYTES(sp)
    REG_S s7, 22*REGBYTES(sp)
    REG_S s8, 23*REGBYTES(sp)
    REG_S s9, 24*REGBYTES(sp)
    REG_S s10, 25*REGBYTES(sp)
    REG_S s11, 26*REGBYTES(sp)
    REG_S t3, 27*REGBYTES(sp)
    REG_S t4, 28*REGBYTES(sp)
    REG_S t5, 29*REGBYTES(sp)
    REG_S t6, 30*REGBYTES(sp)

    /* The interrupted sp. For a user trap CSR_SCRATCH holds it (the csrrw
     * above parked it there); for a kernel trap CSR_SCRATCH is zero and the
     * interrupted sp is simply this frame's base plus its size.
     *
     * Filling this slot correctly also fixes a long-standing inaccuracy: the
     * pre-B3 vector stored the *already-decremented* sp here, so every
     * "[Trap Register Dump] ... sp=" line ever printed reported the trap
     * frame's own address rather than the sp that was interrupted. t0's
     * original value is already saved above, so it is free as a temp. */
    csrr t0, CSR_SCRATCH
    bnez t0, .Ltrap_sp_known
    addi t0, sp, TRAP_FRAME_SIZE
.Ltrap_sp_known:
    REG_S t0, 1*REGBYTES(sp)

    /* Re-establish the kernel invariant for the duration of the handler. */
    csrw CSR_SCRATCH, zero

    /* Save EPC, status, cause, tval */
    csrr t0, CSR_EPC
    csrr t1, CSR_STATUS
    csrr t2, CSR_CAUSE
    csrr t3, CSR_TVAL

    REG_S t0, 31*REGBYTES(sp)
    REG_S t1, 32*REGBYTES(sp)
    REG_S t2, 33*REGBYTES(sp)
    REG_S t3, 34*REGBYTES(sp)

    /* Pass trap_frame pointer (sp) to C handler */
    mv a0, sp
    call trap_handler

    /* Restore EPC, status and cause */
    REG_L t0, 31*REGBYTES(sp)
    REG_L t1, 32*REGBYTES(sp)
    REG_L t2, 33*REGBYTES(sp)
    csrw CSR_EPC, t0
    csrw CSR_STATUS, t1
    csrw CSR_CAUSE, t2

    /* If this return goes to U-mode, park the kernel stack pointer in this
     * hart's record and point CSR_SCRATCH at the record, so the *next* trap
     * can switch back. t1 still holds the status word and t0/t1 are restored
     * below, so both are free as temps; tp still holds the record, because it
     * is not restored from the frame until the block below.
     *
     * Previous privilege lives in different bits per mode: SPP is bit 8 of
     * sstatus, MPP is bits 12:11 of mstatus. Non-zero means we are returning
     * to a privileged mode and the invariant stays at zero. */
#if defined(CONFIG_MODE_S)
    li t0, (1 << 8)
    and t0, t1, t0
#elif defined(CONFIG_BOARD_ESP32P4)
    /* On CLIC, previous privilege mode lives in mcause[29:28] (t2), not mstatus (t1) */
    li t0, (3 << 28)
    and t0, t2, t0
#else
    li t0, (3 << 11)
    and t0, t1, t0
#endif
    bnez t0, .Ltrap_exit_kernel
    addi t0, sp, TRAP_FRAME_SIZE
    REG_S t0, HART_OFF_KERNEL_SP(tp)
    csrw CSR_SCRATCH, tp
    /* Returning to U-mode: give the user program its own tp back. This is
     * the ONLY path that reloads tp from the frame -- see the kernel case
     * below for why. */
    REG_L tp,  3*REGBYTES(sp)
.Ltrap_exit_kernel:
    /* Returning to kernel mode: tp is left exactly as it is, deliberately
     * NOT reloaded from the frame (X1,
     * ).
     *
     * The frame's copy was written when this trap was taken, and names
     * whichever hart took it. A task can be preempted on one hart and
     * resumed on another -- that is the entire point of a shared ready queue
     * -- and restoring tp from its frame would hand the *new* hart the *old*
     * hart's record. It would then read the wrong g_current[], schedule a
     * task already running elsewhere, and both harts would execute the same
     * stack.
     *
     * That is not hypothetical: it is what this did before the fix, and the
     * symptom was hart 1 adopting hart 0's identity mid-boot and re-running
     * the primary's init sequence in a loop.
     *
     * tp already holds *this* hart's record -- the trap vector set it on
     * entry and nothing since has changed it -- so the correct action is
     * none at all. */

    /* Restore general registers */
    REG_L ra,  0*REGBYTES(sp)
    REG_L gp,  2*REGBYTES(sp)
    /* tp deliberately absent: restored above, and only for a U-mode return. */
    REG_L t0,  4*REGBYTES(sp)
    REG_L t1,  5*REGBYTES(sp)
    REG_L t2,  6*REGBYTES(sp)
    REG_L s0,  7*REGBYTES(sp)
    REG_L s1,  8*REGBYTES(sp)
    REG_L a0,  9*REGBYTES(sp)
    REG_L a1, 10*REGBYTES(sp)
    REG_L a2, 11*REGBYTES(sp)
    REG_L a3, 12*REGBYTES(sp)
    REG_L a4, 13*REGBYTES(sp)
    REG_L a5, 14*REGBYTES(sp)
    REG_L a6, 15*REGBYTES(sp)
    REG_L a7, 16*REGBYTES(sp)
    REG_L s2, 17*REGBYTES(sp)
    REG_L s3, 18*REGBYTES(sp)
    REG_L s4, 19*REGBYTES(sp)
    REG_L s5, 20*REGBYTES(sp)
    REG_L s6, 21*REGBYTES(sp)
    REG_L s7, 22*REGBYTES(sp)
    REG_L s8, 23*REGBYTES(sp)
    REG_L s9, 24*REGBYTES(sp)
    REG_L s10, 25*REGBYTES(sp)
    REG_L s11, 26*REGBYTES(sp)
    REG_L t3, 27*REGBYTES(sp)
    REG_L t4, 28*REGBYTES(sp)
    REG_L t5, 29*REGBYTES(sp)
    REG_L t6, 30*REGBYTES(sp)

    /* Unconditional, and correct for both kernel and user returns because the
     * slot always holds the true interrupted sp (see the entry path). Must be
     * the last frame access: it overwrites the base register. */
    REG_L sp, 1*REGBYTES(sp)

#if defined(CONFIG_MODE_S)
    sret
#else
    mret
#endif
