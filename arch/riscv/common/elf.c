#include "arch/elf.h"
#include "arch/umode.h"
#include "arch/vmm.h"
#include "fs/vfs.h"
#include "kernel/console.h"
#include "kernel/lock.h"   /* waitfor_target(), for the stall report below */
#include "kernel/mem_domain.h"
#include "kernel/palloc.h"
#include "kernel/printk.h"
#include "kernel/sched.h"
#include <string.h>

#if defined(CONFIG_BOARD_ESP32P4)
/* arch/riscv/common/xip_esp32p4.c. Declared here rather than in a header
 * because these P4 boot helpers have none -- entry.S calls its sibling
 * esp32p4_xip_map() by name the same way. */
void esp32p4_icache_sync(void);
#endif

/* Loading and running a user program.
 *
 * ## What changed, and why it is the point of the milestone
 *
 * This loader used to copy a binary into a page and *call it*, from a
 * privileged mode, on the kernel's own stack:
 *
 *     mv sp, a0 ; jalr ra, a1, 0 ; mv sp, s0
 *
 * That is not running a program, it is inlining an untrusted byte string into
 * the kernel. `exec` runs whatever is on the SD card, so anything it loaded
 * could touch any device register, write any kernel structure, and execute
 * privileged instructions -- with hardware isolation fully implemented (B3's
 * PMP, B5's Sv39) and simply not applied to the one code path that most
 * needed it.
 *
 * A loaded program now runs as a task in U-mode under a memory domain that
 * grants it exactly three pages: its text, its data, and its stack. Nothing
 * else in the address space is reachable, and every pointer it hands to a
 * syscall is validated against that same domain by kernel/uaccess.c.
 *
 * This is also what makes the U-mode self-containment structural rather than
 * hand-maintained. kernel/shell.c's probes live in a `.utext` section and
 * must avoid, by discipline, anything the compiler might place in kernel
 * .text or .rodata -- hence the `no_sanitize`, `always_inline` and `volatile`
 * workarounds there, each of which was added after a mystery fault. A
 * separately linked program cannot have that problem: its .rodata is in its
 * own image because there is no other image to put it in.
 *
 * ## The image model, and why it is shaped by PMP
 *
 * A user image is two pages, allocated as one naturally aligned block:
 *
 *     page 0   .text + .rodata        R|X
 *     page 1   .data + .bss           R|W
 *     (separate) one page of stack    R|W
 *
 * The alignment is not tidiness. A PMP region must be power-of-two sized and
 * self-aligned (NAPOT, see kernel/mem_domain.h), so granting the two pages
 * different permissions requires them to sit inside one aligned block --
 * within which each page-sized piece is separately expressible. A merely
 * contiguous pair is not, and the loader would have had to widen a grant or
 * abandon W^X. Hence palloc_pages_aligned().
 *
 * Sv39 needs none of that; it takes the same layout anyway, per Rule 0
 * (§5.1). One image model, both builds, so the constraint is exercised
 * everywhere rather than only where it is enforced.
 *
 * The last 16 bytes of page 0 are reserved for an exit stub -- see
 * install_exit_stub() for why a program needs one.
 *
 * ## One slot per program, released when it exits (C2)
 *
 * This used to be a *single* slot, allocated once and reused, so only one user
 * program could exist at a time. That was not laziness: the Sv39 backend
 * caches a page table per domain and nothing could free a page-table tree, so
 * a domain per exec would have leaked several pages every time. Reusing one
 * slot kept the domain -- and its page table -- built exactly once.
 *
 * C2 added the missing free path (vmm_free_table, and mem_domain_destroy on
 * top of it), so a program can now own its image, its user stack and its
 * domain, and hand all three back when it ends.
 *
 * The slots are a fixed table rather than a dynamic list. A process descriptor
 * is a few dozen bytes and a list of them would want an allocator that hands
 * out sub-page objects, which this kernel deliberately does not have (see
 * kernel/palloc.h). The bound is on descriptors, not on memory: what actually
 * limits concurrent programs is pages, and on RP2350 that arrives first --
 * three pages of image and stack each, out of a fifteen-page heap.
 *
 * ## Reaping, and why it is not automatic
 *
 * A program's pages cannot be freed by the program itself; it is running on
 * them. They are freed by reap_finished(), which runs at the start of every
 * load and can be asked for explicitly. That is the same shape as the
 * scheduler's stack reaper (kernel/sched.c) and for the same reason -- the
 * one difference being that a task's kernel stack is reaped by the *next*
 * task, whereas nothing schedules on a user image, so the next loader call is
 * the natural point.
 */

#define EXIT_STUB_BYTES  16u

/* The largest image the loader will attempt, in pages.
 *
 * Not a memory reservation -- what actually limits an image is whether the
 * heap can place a naturally aligned run that size (see the note on NAPOT
 * placement below). This only bounds the arithmetic and keeps a corrupt
 * header from asking for something absurd before any of that is checked. */
#define USER_IMAGE_MAX_PAGES 1024u

/* How many of a domain's regions the image may use. One is kept back for the
 * program's stack, which every image needs and which is granted separately. */
#define USER_IMAGE_MAX_REGIONS (MEM_DOMAIN_MAX_REGIONS - 1)

/* Everything a user program may occupy in its first page: the exit stub sits
 * at the top of it (see install_exit_stub). */
#define USER_TEXT_MAX ((uint32_t)PAGE_SIZE - EXIT_STUB_BYTES)

/* How many programs may be resident at once. The real limit is pages -- three
 * per program plus its kernel stack -- so this only has to be large enough not
 * to be the thing that binds first. */
#define USER_PROC_MAX 4

typedef struct {
    bool          in_use;
    int           pid;        /* -1 until the task exists */
    uint8_t      *image;      /* image_pages pages, naturally aligned */
    uint32_t      image_pages;  /* rounded up to a power of two for NAPOT */
    uint32_t      span_pages;   /* what the program actually spans */
    uint8_t      *ustack;     /* one page */
    uintptr_t     entry;
    uintptr_t     user_sp;    /* below the argv block, not the page top */
    uintptr_t     argv_addr;  /* a user address inside this program's stack page */
    int           argc;
    bool          has_exit_stub;
    bool          waiting_stdin;
    mem_domain_t  domain;
} user_proc_t;

/* Most of the stack page stays stack. A program that wants more argument
 * space than this has outgrown being invoked from a command line. */
#define USER_ARGV_MAX_BYTES 512
#define USER_ARGV_MAX_COUNT USER_ARGV_LIMIT

/* guarded by: g_elf_lock for taking, filling and reaping slots (two
 * terminals may start programs at once); a running program's slot is its
 * own until it is reaped. The header buffer in load_into_slot() too. */
static user_proc_t g_procs[USER_PROC_MAX];
static ylock_t     g_elf_lock;

/* Releases one slot's pages and its domain. The caller must have established
 * that the task is dead: on the MMU build this frees the page table, and
 * doing that to a running task would pull the ground out from under it. */
static void proc_release(user_proc_t *p) {
    if (!p->in_use) return;
    mem_domain_destroy(&p->domain);
    if (p->image) palloc_free(p->image, p->image_pages);
    if (p->ustack) palloc_free(p->ustack, 1);
    p->image = NULL;
    p->ustack = NULL;
    p->pid = -1;
    p->in_use = false;
}

/* Returns the resources of every program whose task has ended. See the file
 * header on why this is not automatic. */
static int reap_finished(void) {
    int reaped = 0;
    for (int i = 0; i < USER_PROC_MAX; i++) {
        user_proc_t *p = &g_procs[i];
        if (!p->in_use || p->pid < 0) continue;
        /* Asked by domain, not by pid. task_create() recycles DEAD slots, so
         * a pid recorded here can by now belong to a different, living task --
         * in which case this slot would never be reaped and its three pages
         * would be stranded for the rest of the boot. The domain pointer is
         * unique to this slot for as long as the slot is in use, so it answers
         * the question actually being asked. */
        if (sched_domain_in_use(&p->domain)) continue;
        proc_release(p);
        reaped++;
    }
    return reaped;
}

/* Grants [first_page, first_page + count) of the image, in NAPOT pieces
 *.
 *
 * A PMP region must be power-of-two sized and self-aligned, and a segment's
 * page count is under no obligation to be either. The standard decomposition
 * applies: at each step take the largest power of two that both divides the
 * current offset and fits in what is left. A 5-page span at offset 0 becomes
 * 4 + 1; at offset 1 it becomes 1 + 4.
 *
 * This is what makes an image bigger than two pages expressible at all
 * without giving up W^X. The alternative considered and rejected was to round
 * each segment up to a power of two and place them at matching boundaries,
 * which forces text and data to be the same size -- fine when both are one
 * page, absurd when a program has 12 KB of code and 108 KB of pools.
 *
 * Returns the number of regions added, or -1 if the span needs more than
 * `budget` of them. Refusing is right: a partially granted segment is a
 * program that faults somewhere in its own data.
 */
static int grant_napot_span(mem_domain_t *d, uintptr_t base, uint32_t first,
                            uint32_t count, uint8_t perms, int budget) {
    int used = 0;
    uint32_t off = first;
    uint32_t left = count;

    while (left > 0) {
        /* Largest power-of-two page run that is aligned at `off` and fits. */
        uint32_t piece = 1;
        while ((piece << 1) <= left && ((off & ((piece << 1) - 1)) == 0)) {
            piece <<= 1;
        }
        if (used >= budget) return -1;
        if (mem_domain_add(d, base + (uintptr_t)off * PAGE_SIZE,
                           (uintptr_t)piece * PAGE_SIZE, perms) != 0) {
            return -1;
        }
        used++;
        off += piece;
        left -= piece;
    }
    return used;
}

/* Lays out argc/argv at the top of the program's own stack page and leaves
 * `user_sp` below it.
 *
 * The stack page, not the data page, for two reasons. The data page holds the
 * program's .data and .bss, and a program that happens to use all of it would
 * find its globals overwritten by its own arguments -- a corruption that would
 * depend on how big the program is. And the stack page is already R|W in the
 * task's domain and already has a natural free end, which is what the classic
 * Unix layout uses it for.
 *
 * The addresses written into the vector are *user* addresses. Both memory
 * models identity-map the image and stack, so the kernel's pointer and the
 * program's pointer are the same number here -- which is worth stating rather
 * than relying on silently, because the day a model stops identity-mapping,
 * this is the function that has to change.
 *
 * Layout, growing down from the top of the page:
 *
 *     [page top]  argument strings, packed, each NUL-terminated
 *                 argv[] -- argc pointers plus a NULL terminator
 *     argv ---->
 *                 ... the program's stack, growing down from user_sp
 *
 * Returns false if the arguments do not fit, leaving the slot untouched: a
 * silently truncated argument list is a wrong answer, and the program would
 * have no way to tell.
 */
static bool build_argv(user_proc_t *p, int argc, const char *const *argv) {
    uintptr_t top = (uintptr_t)p->ustack + PAGE_SIZE;
    uintptr_t limit = top - USER_ARGV_MAX_BYTES;

    if (argc < 0) argc = 0;
    if (argc > USER_ARGV_MAX_COUNT) {
        printk("[ELF Error] %d arguments; at most %d are supported\n",
               argc, USER_ARGV_MAX_COUNT);
        return false;
    }

    /* Strings first, from the top down, so the vector below them can point at
     * their final addresses. */
    uintptr_t sp = top;
    uintptr_t slots[USER_ARGV_MAX_COUNT];
    for (int i = argc - 1; i >= 0; i--) {
        const char *a = argv && argv[i] ? argv[i] : "";
        uint32_t len = 0;
        while (a[len]) len++;
        if (len + 1u > sp - limit) {
            printk("[ELF Error] Arguments exceed the %d-byte argument area\n",
                   USER_ARGV_MAX_BYTES);
            return false;
        }
        sp -= (len + 1u);
        memcpy((void *)sp, a, len + 1);
        slots[i] = sp;
    }

    /* Then the vector, naturally aligned. */
    sp &= ~(uintptr_t)(sizeof(uintptr_t) - 1);
    sp -= (uintptr_t)(argc + 1) * sizeof(uintptr_t);
    if (sp < limit) {
        printk("[ELF Error] Arguments exceed the %d-byte argument area\n",
               USER_ARGV_MAX_BYTES);
        return false;
    }
    uintptr_t *vec = (uintptr_t *)sp;
    for (int i = 0; i < argc; i++) vec[i] = slots[i];
    vec[argc] = 0; /* argv[argc] == NULL, as every C program is entitled to expect */

    p->argv_addr = sp;
    p->argc = argc;
    /* 16-byte aligned: the ABI's stack alignment, and the compiler is entitled
     * to assume it from the first instruction. */
    p->user_sp = sp & ~(uintptr_t)15;
    return true;
}

/* Claims a free slot and builds its image, stack and domain. */
static user_proc_t *proc_alloc(uint32_t image_pages) {
    user_proc_t *p = NULL;
    for (int i = 0; i < USER_PROC_MAX; i++) {
        if (!g_procs[i].in_use) { p = &g_procs[i]; break; }
    }
    if (!p) {
        printk("[ELF Error] All %d user process slots are in use\n", USER_PROC_MAX);
        return NULL;
    }

    /* Naturally aligned to its own size: a PMP region must be NAPOT, and the
     * sub-regions granted inside this block can only be aligned if the block
     * itself is (see grant_segment_regions).
     *
     * This is where an image larger than the heap can place is refused, and
     * the diagnostic says *placement* rather than "out of memory" because
     * those are different problems with different fixes. A k-page run needs a
     * k-page-aligned address, and on a small heap the alignment binds long
     * before the free page count does -- which is the whole reason C5 ran
     * before C4. */
    /* The bulk class: on the LCD-7 the image
     * runs from PSRAM through the XIP cache, under the same PMP regions --
     * a compute-bound program measured 279 ms there against 299 ms from
     * SRAM, which shares its bus with the panel's scan-out. Where the bulk
     * zone cannot place it, the fast zone does, counted as a fallback. The
     * user stack stays in SRAM. */
#if defined(CONFIG_BOARD_ESP32P4)
    /* On ESP32-P4 internal fast SRAM has abundant free pages (70+ pages) and running
     * small user programs from fast internal SRAM avoids external PSRAM cache line
     * refill latency and potential cache coherency hazards. Falls back to bulk PSRAM. */
    p->image = (uint8_t *)palloc_pages_aligned(image_pages, image_pages);
    if (!p->image) p->image = (uint8_t *)palloc_pages_bulk_aligned(image_pages, image_pages);
#else
    p->image = (uint8_t *)palloc_pages_bulk_aligned(image_pages, image_pages);
#endif
    if (!p->image) {
        uint32_t total = 0, free_pg = 0, run = 0;
        palloc_stats(&total, &free_pg);
        palloc_extra_stats(NULL, &run);
        printk("[ELF Error] Cannot place a %u-page image: it needs a "
               "%u-page-aligned run, and the heap has %u pages free with a "
               "largest run of %u\n", image_pages, image_pages, free_pg, run);
        return NULL;
    }
    p->image_pages = image_pages;

    p->ustack = (uint8_t *)palloc_pages(1);
    if (!p->ustack) {
        printk("[ELF Error] No memory for a user stack\n");
        palloc_free(p->image, image_pages);
        p->image = NULL;
        return NULL;
    }

    mem_domain_init(&p->domain);
    /* Narrowest first. PMP resolves an address against the lowest-numbered
     * matching region, so a narrow grant added before a broader overlapping
     * one cannot be silently widened by it. */
    mem_domain_add(&p->domain, (uintptr_t)p->ustack, PAGE_SIZE, MEM_R | MEM_W);

    p->pid = -1;
    p->in_use = true;
    return p;
}

/* A compiled `main` ends by *returning*, not by calling exit -- so ra has to
 * point at something before the program's first instruction runs, and that
 * something has to be executable by U-mode and inside the task's own domain.
 * This stub is it, planted in the last 16 bytes of the text page:
 *
 *     mv   a1, a0      ; carry main's return value across
 *     li   a0, 20      ; SYS_UEXIT
 *     ecall
 *     j    .           ; unreachable; a landing pad, not a loop
 *
 * Without it the kernel had to enter U-mode with whatever ra happened to
 * hold, and a program returning normally jumped to a wild address -- reported
 * by the fault handler as a task that had misbehaved, which is exactly the
 * wrong story about a program that did the most ordinary thing possible.
 *
 * Written as encoded words rather than assembly because it is data here: it
 * is copied into a page the kernel does not execute. Both XLENs use the same
 * encodings (all three are base-ISA instructions). */
static void install_exit_stub(uint8_t *text_page) {
    static const uint32_t stub[4] = {
        0x00050593u, /* mv   a1, a0            (addi a1, a0, 0)  */
        0x01400513u, /* li   a0, 20            (addi a0, x0, 20) */
        0x00000073u, /* ecall                                     */
        0x0000006fu, /* j    .                 (jal x0, 0)        */
    };
    memcpy(text_page + PAGE_SIZE - EXIT_STUB_BYTES, stub, sizeof(stub));
}

/* One PT_LOAD segment, already narrowed to the fields this loader uses. */
typedef struct {
    uint32_t off;      /* offset in the file */
    uint32_t vaddr;    /* offset within the image */
    uint32_t filesz;
    uint32_t memsz;
    uint32_t flags;    /* ELF p_flags; decides R|X vs R|W (C4) */
} seg_t;

/* Reads and validates the ELF headers, filling `segs`. Returns the number of
 * loadable segments, or -1.
 *
 * Header validation closes B12. Everything here used to be taken on trust:
 * e_phoff indexed a buffer with no bound, e_phnum controlled a loop over it,
 * p_offset became a read pointer, and a size computed by subtraction
 * underflowed to ~4 GB when the offset exceeded the file. Every offset is now
 * checked against the real file size, and every addition is checked for
 * overflow *before* use rather than after -- `(fsize - phoff) / phdr_size <
 * phnum` instead of `phoff + phnum * phdr_size`, which can wrap. */
static int parse_headers(const char *path, const uint8_t *hdr, uint32_t hdrlen,
                         uint32_t fsize, seg_t *segs, int max_segs,
                         uintptr_t *entry_out) {
    if (hdrlen < 5 || memcmp(hdr, ELF_MAGIC, 4) != 0) {
        printk("[ELF Error] '%s' is not a valid ELF binary (bad magic)\n", path);
        return -1;
    }

    uint8_t elf_class = hdr[4]; /* 1: 32-bit, 2: 64-bit */
    uint32_t ehdr_size, phdr_size;
    if (elf_class == 1) {
        ehdr_size = sizeof(elf32_ehdr_t);
        phdr_size = sizeof(elf32_phdr_t);
    } else if (elf_class == 2) {
        ehdr_size = sizeof(elf64_ehdr_t);
        phdr_size = sizeof(elf64_phdr_t);
    } else {
        printk("[ELF Error] Invalid ELF class %d\n", elf_class);
        return -1;
    }

    if (fsize < ehdr_size || hdrlen < ehdr_size) {
        printk("[ELF Error] '%s' truncated: %u bytes, header needs %u\n",
               path, fsize, ehdr_size);
        return -1;
    }

    uint32_t phoff, phnum, phentsize;
    uint16_t machine;
    if (elf_class == 1) {
        const elf32_ehdr_t *e = (const elf32_ehdr_t *)hdr;
        machine = e->e_machine;
        *entry_out = e->e_entry;
        phoff = e->e_phoff; phnum = e->e_phnum; phentsize = e->e_phentsize;
    } else {
        const elf64_ehdr_t *e = (const elf64_ehdr_t *)hdr;
        machine = e->e_machine;
        *entry_out = (uintptr_t)e->e_entry;
        /* Range-checked before narrowing: narrowing first would let a huge
         * 64-bit offset alias a small in-range one. */
        if (e->e_phoff > fsize) {
            printk("[ELF Error] '%s': program headers past end of file\n", path);
            return -1;
        }
        phoff = (uint32_t)e->e_phoff; phnum = e->e_phnum; phentsize = e->e_phentsize;
    }

    if (machine != EM_RISCV) {
        printk("[ELF Error] Unsupported machine architecture 0x%x\n", machine);
        return -1;
    }
    if (phnum > 0 && phentsize != phdr_size) {
        printk("[ELF Error] '%s': program header size %u, expected %u\n",
               path, phentsize, phdr_size);
        return -1;
    }

    if (phnum > 0) {
        /* Must fit in the file... */
        if (phoff > fsize || (fsize - phoff) / phdr_size < phnum) {
            printk("[ELF Error] '%s': program header table (%u entries at 0x%x) "
                   "does not fit in %u bytes\n", path, phnum, phoff, fsize);
            return -1;
        }
        /* ...and in the prefix that was actually read. A linker puts the
         * program headers immediately after the ELF header; one that does not
         * is a layout this loader has never been asked to handle, so it is
         * reported as unsupported rather than silently mis-read. */
        if (phoff > hdrlen || (hdrlen - phoff) / phdr_size < phnum) {
            printk("[ELF Error] '%s': program headers at 0x%x lie beyond the "
                   "first %u bytes; unsupported layout\n", path, phoff, hdrlen);
            return -1;
        }
    }

    const uint64_t max_bytes = (uint64_t)USER_IMAGE_MAX_PAGES * (uint64_t)PAGE_SIZE;
    int nseg = 0;
    for (uint32_t i = 0; i < phnum; i++) {
        uint32_t p_type, p_off, p_filesz, p_vaddr, p_memsz, p_flags = 0;
        if (elf_class == 1) {
            const elf32_phdr_t *ph = (const elf32_phdr_t *)(hdr + phoff) + i;
            p_type = ph->p_type; p_off = ph->p_offset; p_filesz = ph->p_filesz;
            p_vaddr = ph->p_vaddr; p_memsz = ph->p_memsz; p_flags = ph->p_flags;
        } else {
            const elf64_phdr_t *ph = (const elf64_phdr_t *)(hdr + phoff) + i;
            p_type = ph->p_type;
            if (ph->p_offset > fsize || ph->p_filesz > fsize ||
                ph->p_vaddr > max_bytes || ph->p_memsz > max_bytes) {
                /* Out of range in 64 bits; the checks below would be
                 * meaningless after narrowing, so decide here. */
                if (ph->p_type != PT_LOAD) continue;
                printk("[ELF Error] '%s': segment %u lies past end of file\n", path, i);
                return -1;
            }
            p_off = (uint32_t)ph->p_offset; p_filesz = (uint32_t)ph->p_filesz;
            p_vaddr = (uint32_t)ph->p_vaddr; p_memsz = (uint32_t)ph->p_memsz;
            p_flags = ph->p_flags;
        }
        if (p_type != PT_LOAD) continue;
        if (p_memsz == 0) continue;

        if ((uint64_t)p_vaddr > max_bytes || (uint64_t)p_memsz > max_bytes ||
            (uint64_t)p_vaddr > max_bytes - (uint64_t)p_memsz) {
            printk("[ELF Error] '%s': segment %u (0x%x + %u) exceeds image limit\n",
                   path, i, p_vaddr, p_memsz);
            return -1;
        }
        if ((p_flags & (PF_W | PF_X)) == (PF_W | PF_X)) {
            printk("[ELF Error] '%s': segment %u violates W^X (both PF_W and PF_X)\n",
                   path, i);
            return -1;
        }
        if (p_off > fsize || (fsize - p_off) < p_filesz) {
            printk("[ELF Error] '%s': segment %u (0x%x + %u) past end of file (%u)\n",
                   path, i, p_off, p_filesz, fsize);
            return -1;
        }
        if (p_filesz > p_memsz) {
            printk("[ELF Error] '%s': segment %u has %u file bytes in %u memory bytes\n",
                   path, i, p_filesz, p_memsz);
            return -1;
        }
        /* Reject page-level overlap between any two PT_LOAD segments. */
        uint32_t first_i = p_vaddr / (uint32_t)PAGE_SIZE;
        uint32_t last_i  = (p_vaddr + p_memsz + (uint32_t)PAGE_SIZE - 1u) / (uint32_t)PAGE_SIZE;
        for (int j = 0; j < nseg; j++) {
            uint32_t first_j = segs[j].vaddr / (uint32_t)PAGE_SIZE;
            uint32_t last_j  = (segs[j].vaddr + segs[j].memsz + (uint32_t)PAGE_SIZE - 1u)
                               / (uint32_t)PAGE_SIZE;
            if (first_i < last_j && first_j < last_i) {
                printk("[ELF Error] '%s': segment %u overlaps segment %d at page level\n",
                       path, i, j);
                return -1;
            }
        }
        if (nseg >= max_segs) {
            printk("[ELF Error] '%s': more than %d loadable segments\n", path, max_segs);
            return -1;
        }
        segs[nseg].off = p_off;
        segs[nseg].vaddr = p_vaddr;
        segs[nseg].filesz = p_filesz;
        segs[nseg].memsz = p_memsz;
        segs[nseg].flags = p_flags;
        nseg++;
    }

    if (nseg == 0) {
        /* No loadable segment: fall back to "everything after the ELF header",
         * which is what a flat blob from this project's own `cc` looks like.
         * The subtraction is guarded -- unguarded, an offset past the end
         * underflowed to a ~4 GB size. */
        if (ehdr_size > fsize) {
            printk("[ELF Error] '%s': no loadable segment and no body\n", path);
            return -1;
        }
        segs[0].off = ehdr_size;
        segs[0].vaddr = 0;
        segs[0].filesz = fsize - ehdr_size;
        segs[0].memsz = segs[0].filesz;
        /* A flat blob is code: this fallback exists for the output of this
         * project's own `cc`, which emits an entry point and nothing else. */
        segs[0].flags = PF_R | PF_X;
        if (segs[0].memsz == 0) {
            printk("[ELF Error] '%s': loadable segment is empty\n", path);
            return -1;
        }
        nseg = 1;
    }

    return nseg;
}

/* How many pages the image needs, rounded up to a power of two -- or 0 if the
 * segments describe something this loader will not load (C4).
 *
 * The size comes from the program rather than from a constant here, which is
 * the substance of C4: an image used to be exactly two pages because
 * linker/user.ld asserted it at link time, and growing one meant editing the
 * loader. A power of two because the whole block has to be NAPOT-aligned for
 * the sub-region grants inside it to be expressible at all.
 */
static uint32_t image_span_pages(const char *path, const seg_t *segs, int nseg,
                                 uint32_t *span_out, bool *exit_stub_out) {
    uint32_t high = 0;
    bool has_stub = true;

    for (int i = 0; i < nseg; i++) {
        uint32_t start = segs[i].vaddr;
        uint32_t end = start + segs[i].memsz; /* both bounded above already */
        if (end < start) {
            printk("[ELF Error] '%s': segment %d wraps (0x%x + %u)\n",
                   path, i, start, segs[i].memsz);
            return 0;
        }
        if (end > high) high = end;

        /* Small user.ld images fit page 0 under USER_TEXT_MAX so the loader
         * plants an exit stub at the top of page 0; larger multi-page .text
         * images (linker/user_large.ld) use crt0 -> SYS_UEXIT directly. */
        if (start < (uint32_t)PAGE_SIZE && end > USER_TEXT_MAX) {
            has_stub = false;
        }
    }
    if (exit_stub_out) *exit_stub_out = has_stub;

    if (high == 0) {
        printk("[ELF Error] '%s': image is empty\n", path);
        return 0;
    }

    uint32_t pages = (high + (uint32_t)PAGE_SIZE - 1) / (uint32_t)PAGE_SIZE;
    uint32_t pow2 = 1;
    while (pow2 < pages) pow2 <<= 1;
    if (span_out) *span_out = pages;

    if (pow2 > USER_IMAGE_MAX_PAGES) {
        printk("[ELF Error] '%s': image spans %u pages, more than the %u-page "
               "maximum\n", path, pages, USER_IMAGE_MAX_PAGES);
        return 0;
    }
    return pow2;
}

/* The task body. Installs the domain, then leaves for U-mode and does not
 * come back: the task ends either at the exit stub or at a fault. */
static void user_program_body(void *arg) {
    user_proc_t *p = (user_proc_t *)arg;
    if (!p || !p->in_use) return;

    if (task_set_domain(sched_current_pid(), &p->domain) != 0) {
        /* The hardware did not install the domain as written, so nothing here
         * knows what this program would actually be allowed to touch.
         * Refusing is the only honest option: entering U-mode anyway would
         * run untrusted code under a restriction nobody verified. */
        printk("[ELF Error] Memory domain not installed as written; "
               "refusing to run the program\n");
        return;
    }

    arch_enter_user((void (*)(void))p->entry,
                    p->user_sp,
                    p->has_exit_stub ? ((uintptr_t)p->image + PAGE_SIZE - EXIT_STUB_BYTES) : 0u,
                    (uintptr_t)p->argc, p->argv_addr);
}

/* Applies LREL base-offset relocations from a PT_NOTE ("LREL") section
 * produced by tools/pack_pie_relocs.py for multi-page U-mode binaries. */
static int apply_pie_relocs(const char *path, int fd, const uint8_t *hdr,
                            uint32_t fsize, uint8_t *image, uint32_t image_bytes,
                            bool has_exit_stub) {
    uint8_t elf_class = hdr[4];
    uint32_t phoff = 0, phnum = 0;
    if (elf_class == 1) {
        const elf32_ehdr_t *e = (const elf32_ehdr_t *)hdr;
        phoff = e->e_phoff;
        phnum = e->e_phnum;
    } else {
        const elf64_ehdr_t *e = (const elf64_ehdr_t *)hdr;
        phoff = (uint32_t)e->e_phoff;
        phnum = e->e_phnum;
    }

    uint32_t note_off = 0, note_sz = 0;
    for (uint32_t i = 0; i < phnum; i++) {
        uint32_t p_type, p_off, p_filesz;
        if (elf_class == 1) {
            const elf32_phdr_t *ph = (const elf32_phdr_t *)(hdr + phoff) + i;
            p_type = ph->p_type; p_off = ph->p_offset; p_filesz = ph->p_filesz;
        } else {
            const elf64_phdr_t *ph = (const elf64_phdr_t *)(hdr + phoff) + i;
            if (ph->p_offset > fsize || ph->p_filesz > fsize - ph->p_offset) continue;
            p_type = ph->p_type;
            p_off = (uint32_t)ph->p_offset;
            p_filesz = (uint32_t)ph->p_filesz;
        }
        if (p_type == 4u /* PT_NOTE */ && p_filesz >= 8u &&
            p_off <= fsize && p_filesz <= fsize - p_off) {
            uint8_t nhdr[8];
            if (vfs_pread(fd, nhdr, sizeof(nhdr), p_off) == (int)sizeof(nhdr) &&
                nhdr[0] == 'L' && nhdr[1] == 'R' && nhdr[2] == 'E' && nhdr[3] == 'L') {
                note_off = p_off;
                note_sz = p_filesz;
                break;
            }
        }
    }
    if (note_sz == 0) return 0;

    uint32_t hdr_words[2];
    if (vfs_pread(fd, hdr_words, sizeof(hdr_words), note_off) != (int)sizeof(hdr_words)) {
        return -1;
    }
    uint32_t count = hdr_words[1];
    if (count > (note_sz - 8u) / 4u) {
        printk("[ELF Error] '%s': malformed LREL table\n", path);
        return -1;
    }

    uint32_t ptr_sz = (elf_class == 1) ? 4u : 8u;
    uint32_t chunk[128];
    uint32_t pos = 0;
    while (pos < count) {
        uint32_t n = count - pos;
        if (n > 128u) n = 128u;
        uint32_t bytes = n * 4u;
        if (vfs_pread(fd, chunk, bytes, note_off + 8u + pos * 4u) != (int)bytes) {
            return -1;
        }
        for (uint32_t i = 0; i < n; i++) {
            uint32_t off = chunk[i];
            if (ptr_sz > image_bytes || off > image_bytes - ptr_sz) {
                printk("[ELF Error] '%s': reloc offset 0x%x out of bounds\n", path, off);
                return -1;
            }
            if (has_exit_stub &&
                off < (uint32_t)PAGE_SIZE &&
                off + ptr_sz > (uint32_t)PAGE_SIZE - EXIT_STUB_BYTES) {
                printk("[ELF Error] '%s': reloc offset 0x%x overlaps exit stub\n", path, off);
                return -1;
            }
            if (elf_class == 1) {
                uint32_t val;
                memcpy(&val, image + off, sizeof(val));
                val += (uint32_t)(uintptr_t)image;
                memcpy(image + off, &val, sizeof(val));
            } else {
                uint64_t val;
                memcpy(&val, image + off, sizeof(val));
                val += (uint64_t)(uintptr_t)image;
                memcpy(image + off, &val, sizeof(val));
            }
        }
        pos += n;
    }
    return 0;
}

/* Loads `path` into a fresh slot and starts it. Returns the slot, or NULL --
 * having released anything it had claimed. Does not wait. */
static user_proc_t * load_into_slot(const char *path, int argc,
                                   const char *const *argv);
static user_proc_t * load_into_slot_locked(const char *path, int argc,
                                   const char *const *argv) {
    if (!path) return NULL;

    /* Before claiming anything: a finished program's three pages are exactly
     * what this load is about to ask for, and on RP2350's fifteen-page heap
     * that is the difference between the second program starting and not. */
    reap_finished();

    int fd = vfs_open(path, VFS_O_READ);
    if (fd < 0) {
        printk("[ELF Error] Failed to open '%s'\n", path);
        return NULL;
    }

    vfs_stat_t st;
    if (vfs_fstat(fd, &st) < 0) {
        printk("[ELF Error] Failed to stat '%s'\n", path);
        vfs_close(fd);
        return NULL;
    }
    uint32_t fsize = st.size;

    /* Big enough for an ELF header plus a normal program header table, and
     * static because it is far too large for a task's kernel stack. Read and
     * fully consumed before any task is created, so concurrent programs do not
     * make this shared buffer a hazard: loading is done from the caller's
     * thread of control, one at a time. */
    /* guarded by: g_elf_lock (the load). */
    static uint8_t hdrbuf[1024];
    uint32_t want = fsize < sizeof(hdrbuf) ? fsize : (uint32_t)sizeof(hdrbuf);
    int got = vfs_pread(fd, hdrbuf, want, 0);
    if (got < 0 || (uint32_t)got != want) {
        printk("[ELF Error] Failed to read the header of '%s' (%d of %u bytes)\n",
               path, got, want);
        vfs_close(fd);
        return NULL;
    }

    seg_t segs[4];
    uintptr_t entry_off = 0;
    int nseg = parse_headers(path, hdrbuf, (uint32_t)got, fsize, segs,
                             (int)(sizeof(segs) / sizeof(segs[0])), &entry_off);
    if (nseg < 0) {
        vfs_close(fd);
        return NULL;
    }

    uint32_t span_pages = 0;
    bool has_exit_stub = true;
    uint32_t image_pages = image_span_pages(path, segs, nseg, &span_pages, &has_exit_stub);
    if (image_pages == 0) {
        vfs_close(fd);
        return NULL;
    }

    uint32_t entry_limit = has_exit_stub ? USER_TEXT_MAX : (span_pages * (uint32_t)PAGE_SIZE);
    bool entry_in_exec = false;
    for (int i = 0; i < nseg; i++) {
        if ((segs[i].flags & PF_X) &&
            entry_off >= segs[i].vaddr &&
            entry_off < (uintptr_t)segs[i].vaddr + segs[i].memsz) {
            entry_in_exec = true;
            break;
        }
    }
    if (!entry_in_exec || (has_exit_stub && entry_off < (uint32_t)PAGE_SIZE && entry_off >= entry_limit) ||
        entry_off >= (uintptr_t)span_pages * (uint32_t)PAGE_SIZE) {
        printk("[ELF Error] '%s': entry point 0x%lx is outside an executable text segment\n",
               path, (unsigned long)entry_off);
        vfs_close(fd);
        return NULL;
    }

    user_proc_t *p = proc_alloc(image_pages);
    if (!p) {
        vfs_close(fd);
        return NULL;
    }
    p->has_exit_stub = has_exit_stub;
    p->waiting_stdin = false;

    /* Zeroed before loading. palloc_pages() already returns zeroed memory, so
     * this is belt and braces for the .bss of a segment whose memsz exceeds
     * its filesz -- and it stays because the guarantee that matters is "a
     * program never sees the previous one's data", which should not depend on
     * a property of the allocator two layers away. */
    memset(p->image, 0, image_pages * (uint32_t)PAGE_SIZE);

    for (int i = 0; i < nseg; i++) {
        if (segs[i].filesz == 0) continue; /* .bss-only: the zeroing above is it */
        int n = vfs_pread(fd, p->image + segs[i].vaddr, segs[i].filesz, segs[i].off);
        if (n < 0 || (uint32_t)n != segs[i].filesz) {
            printk("[ELF Error] '%s': segment %d read %d of %u bytes\n",
                   path, i, n, segs[i].filesz);
            vfs_close(fd);
            proc_release(p);
            return NULL;
        }
    }
    if (apply_pie_relocs(path, fd, hdrbuf, fsize, p->image,
                         span_pages * (uint32_t)PAGE_SIZE, has_exit_stub) < 0) {
        vfs_close(fd);
        proc_release(p);
        return NULL;
    }
    vfs_close(fd);

    /* Grant each segment what its own p_flags declare, as NAPOT pieces inside
     * the block (C4). W^X therefore follows from what the linker said rather
     * than from the loader assuming which page is which. */
    int regions = 0;
    for (int i = 0; i < nseg; i++) {
        uint32_t first = segs[i].vaddr / (uint32_t)PAGE_SIZE;
        uint32_t last  = (segs[i].vaddr + segs[i].memsz + (uint32_t)PAGE_SIZE - 1)
                         / (uint32_t)PAGE_SIZE;
        if (last <= first) continue;

        uint8_t perms = (segs[i].flags & PF_X) ? (uint8_t)(MEM_R | MEM_X)
                                               : (uint8_t)(MEM_R | MEM_W);
        int n = grant_napot_span(&p->domain, (uintptr_t)p->image, first,
                                 last - first, perms,
                                 USER_IMAGE_MAX_REGIONS - regions);
        if (n < 0) {
            printk("[ELF Error] '%s': segment %d (pages %u..%u) needs more "
                   "memory regions than the %d available; a segment whose page "
                   "count is not a power of two costs one region per set bit\n",
                   path, i, first, last, USER_IMAGE_MAX_REGIONS);
            /* fd is already closed above; closing it again would release a
             * handle this call no longer owns. */
            proc_release(p);
            return NULL;
        }
        regions += n;
    }

    if (p->has_exit_stub) install_exit_stub(p->image);

    /* The kernel just wrote instructions through the data path. Without this
     * the core may execute whatever the instruction fetch already had cached
     * for those addresses -- most visibly, the *previous* program. */
    __asm__ __volatile__(
        "fence rw, rw; .option push; .option arch, +zifencei; fence.i; .option pop"
        ::: "memory");

#if defined(CONFIG_BOARD_ESP32P4)
    /* And on this chip `fence.i` is not sufficient on its own.
     *
     * Internal memory is reached through L1, and L1 data is writeback, so the
     * stores above can still be dirty in the D-cache when the fetch of those
     * same addresses misses I-cache and reads L2/RAM instead. Measured on the
     * board 2026-09-15: the same binary faulted two different ways on
     * consecutive attempts -- cause 2 at entry+4 once, cause 7 at entry+0 the
     * next -- which is stale memory, not a bad image or a wrong entry offset.
     * See esp32p4_icache_sync() for why the writeback precedes the
     * invalidate. */
    esp32p4_icache_sync();
#endif

    p->entry = (uintptr_t)p->image + entry_off;

    if (!build_argv(p, argc, argv)) {
        proc_release(p);
        return NULL;
    }

    printk("[ELF] '%s': %d segment(s), %d arg(s), entry 0x%lx -> U-mode task\n",
           path, nseg, p->argc, (unsigned long)entry_off);

    p->span_pages = span_pages;

    p->pid = task_create("uprog", user_program_body, p);
    if (p->pid < 0) {
        printk("[ELF Error] Could not create a task for '%s'\n", path);
        proc_release(p);
        return NULL;
    }

    /* Bound here rather than only in the task body, which is what makes the
     * reaper's question answerable: between task_create() and the body's first
     * instruction the task exists but has no domain, and a reaper asking "does
     * any live task use this domain?" would say no and free the image out from
     * under a program that had not started yet. The body still sets it -- that
     * call is where the *verification* lives, and it must run on the task's own
     * hart to be meaningful. */
    task_set_domain(p->pid, &p->domain);
    return p;
}

void elf_image_stats(uint32_t *alloc_pages, uint32_t *used_pages) {
    uint32_t alloc = 0, used = 0;
    for (int i = 0; i < USER_PROC_MAX; i++) {
        if (!g_procs[i].in_use) continue;
        alloc += g_procs[i].image_pages;
        used  += g_procs[i].span_pages;
    }
    if (alloc_pages) *alloc_pages = alloc;
    if (used_pages) *used_pages = used;
}

int elf_spawn(const char *path) {
    return elf_spawn_argv(path, 0, NULL);
}

int elf_spawn_argv(const char *path, int argc, const char *const *argv) {
    user_proc_t *p = load_into_slot(path, argc, argv);
    return p ? p->pid : -1;
}

int elf_load_and_run(const char *path) {
    return elf_load_and_run_argv(path, 0, NULL);
}

void elf_set_waiting_stdin(int pid, bool waiting) {
    if (pid < 0) return;
    for (int i = 0; i < USER_PROC_MAX; i++) {
        if (g_procs[i].in_use && g_procs[i].pid == pid) {
            __atomic_store_n(&g_procs[i].waiting_stdin, waiting, __ATOMIC_RELEASE);
            return;
        }
    }
}

int elf_load_and_run_argv(const char *path, int argc, const char *const *argv) {
    user_proc_t *p = load_into_slot(path, argc, argv);
    if (!p) return -1;
    int pid = p->pid;

    /* Wait for it. Bounded, so a program that never ends cannot wedge the
     * shell silently -- and reported honestly when the bound is hit, because
     * the slot really is still in use at that point. */
    const uint32_t max_yields = 2000000u;
    /* Report once, long before the bound, what the child is actually doing.
     *
     * Without this the only evidence of a stuck program is silence: the loop
     * below spins two million times, far past any test's timeout, so from
     * outside it is indistinguishable from a hung kernel -- which is exactly
     * how it has presented. Three hung guests were caught in a 12-run soak
     * showing `Created task #7 'uprog'` and then nothing at all: no output,
     * no fault, no exit.
     *
     * The three facts below are chosen to separate the candidate causes on
     * sight, because the failure is not reproducible in isolation and a report
     * that needs a second run to interpret is worth little:
     *
     *   state    READY means runnable and not being run -- a scheduler
     *            problem. BLOCKED means waiting for something, and `waitfor`
     *            then says what. RUNNING means it is genuinely still
     *            computing, on this hart or another.
     *   waitfor  the task it is waiting for, or -1. A number here turns
     *            "stuck" into a named edge, which is what graph is
     *            for.
     *   stack    how much of its stack it has touched. Near zero means it was
     *            created and never executed an instruction; anything
     *            substantial means it ran and then stopped. Those are very
     *            different bugs.
     *
     * 100000 yields rather than the full bound: unambiguously abnormal (a
     * merely slow program finishes far sooner) and early enough that the
     * report reaches the log while a test is still watching. */
    const uint32_t report_after = 100000u;
    bool reported = false;
    uint32_t spins = 0;
    while (sched_task_state(pid) != TASK_DEAD && spins < max_yields) {
        /* Used to also pump usb_cdc_task() here directly: on RP2350 a user
         * program that computes for a while enters the kernel only on its
         * own syscalls and on timer ticks, and this loop was the only other
         * thing running, so nothing else drained the CDC TX ring for the
         * duration -- a spinning program's own output never appeared at
         * all, initially mistaken for a preemption failure rather than a
         * missing poll. drivers/usb_cdc.c now runs
         * its own background task guaranteed a scheduled turn regardless of
         * what this loop does, so sched_yield() alone is enough for it (and
         * everything else) to get serviced. */
        sched_yield();
        if (__atomic_load_n(&p->waiting_stdin, __ATOMIC_ACQUIRE)) {
            spins = 0;
        } else {
            spins++;
        }
        if (spins == report_after && !reported) {
            reported = true;
            int st = sched_task_state(pid);
            const char *sn = (st == TASK_READY)   ? "READY"
                           : (st == TASK_RUNNING) ? "RUNNING"
                           : (st == TASK_BLOCKED) ? "BLOCKED"
                           : (st == TASK_DEAD)    ? "DEAD" : "?";
            printk("[ELF] '%s' pid %d has not finished after %u yields: "
                   "state=%s waitfor=%d stack=%u/%u\n",
                   path, pid, spins, sn, waitfor_target(pid),
                   (unsigned)sched_stack_used(pid),
                   (unsigned)sched_stack_size(pid));
        }
    }

    if (sched_task_state(pid) != TASK_DEAD) {
        /* Left running, and its slot left claimed -- which is now a statement
         * about one program rather than about the whole machine: other
         * programs can still be loaded, and this one's pages come back at the
         * next load once its task finally ends. */
        printk("[ELF] '%s' is still running after %u yields; leaving it\n",
               path, max_yields);
        return -1;
    }

    long status = 0;
    if (!sched_task_exited_cleanly(pid, &status)) {
        /* The trap handler has already said what the fault was. Saying so
         * again here is what distinguishes it from a program that returned 0:
         * an exit status alone cannot, since 0 is an ordinary return value. */
        cprintf("[ELF] '%s' was terminated before it could exit\n", path);
        return -1;
    }

    /* The console, not the log: this is the answer to a command someone
     * typed. `klog detach console` must not swallow a program's exit status
     * (C0). */
    cprintf("[ELF] '%s' returned %ld\n", path, status);
    return (int)status;
}

/* Under g_elf_lock: the load, not the run. */
static user_proc_t *load_into_slot(const char *path, int argc,
                                   const char *const *argv) {
    ylock_acquire(&g_elf_lock);
    user_proc_t * r = load_into_slot_locked(path, argc, argv);
    ylock_release(&g_elf_lock);
    return r;
}
