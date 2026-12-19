/*
 * chibicc - Main Entry Point & LugalOS VFS Integration
 * Copyright (c) 2020 Rui Ueyama
 * License: MIT License
 * Adapted for LugalOS Freestanding RISC-V Microkernel Architecture
 */

#include "chibicc.h"
#include "arch/elf.h"
#include "fs/vfs.h"
#include "kernel/printk.h"
#ifndef HOST_TEST
#include "kernel/console.h"
#define printk cprintf
#endif
#include "kernel/lock.h"
#include <string.h>

#define CHIBICC_BUF_SIZE 4096

/* Arena-backed (C6): see user/chibicc/pools.c. Both were function-scope
 * statics, which is the same memory under a narrower name. */
/* guarded by: g_lisp_lock: the compiler runs only from the `cc` primitive, inside an
 * evaluation. */
static char    *src_buf;
static uint8_t *elf_buf;

bool main_pools_init(void) {
    src_buf = (char *)chibicc_pool_alloc(CHIBICC_BUF_SIZE);
    elf_buf = (uint8_t *)chibicc_pool_alloc(CHIBICC_BUF_SIZE);
    return src_buf && elf_buf;
}

void main_pools_clear(void) {
    src_buf = NULL;
    elf_buf = NULL;
}

static int compile_inner(const char *src_path, const char *dst_elf_path);

/* The arena is held for exactly the duration of a compile (C6). Wrapped rather
 * than released at each `return` inside: compile_inner() has half a dozen
 * failure exits, and one of them forgetting would leak 112 KB on a 160 KB
 * heap -- a bug that only shows up on the *next* command. */
/* One compile at a time. The compiler is its globals and one
 * arena, and with a shell in every terminal two of them can run `cc` at
 * once: the second used to find the arena held, take it for a nested
 * compile and share it -- and whichever finished first freed it under the
 * other. A ylock is re-entrant for its task, so a nested compile still
 * passes. */
static ylock_t g_cc_lock;

int chibicc_compile(const char *src_path, const char *dst_elf_path) {
    if (!src_path || !dst_elf_path) return -1;
    ylock_acquire(&g_cc_lock);
    int rc = -1;
    if (chibicc_pools_acquire()) {
        rc = compile_inner(src_path, dst_elf_path);
        chibicc_pools_release();
    }
    ylock_release(&g_cc_lock);
    return rc;
}

static int compile_inner(const char *src_path, const char *dst_elf_path) {


    int bytes = vfs_read(src_path, src_buf, CHIBICC_BUF_SIZE);
    if (bytes <= 0) {
        printk("[chibicc Error] Failed to read C source file '%s'\n", src_path);
        return -1;
    }
    /* vfs_read() stops at CHIBICC_BUF_SIZE - 1 bytes. A source that filled
     * them may have been cut short, and the cut-off program used to compile
     * -- silently, if the cut fell between two functions. */
    if (bytes >= CHIBICC_BUF_SIZE - 1) {
        printk("[chibicc Error] '%s' is larger than cc's %d-byte source buffer\n",
               src_path, CHIBICC_BUF_SIZE - 2);
        return -1;
    }
    src_buf[bytes] = '\0';

    printk("[chibicc] Preprocessing '%s'...\n", src_path);
    char *preprocessed_src = preprocess(src_buf, src_path);
    if (!preprocessed_src) {
        printk("[chibicc Error] Preprocessing '%s' failed\n", src_path);
        return -1;
    }

    printk("[chibicc] Tokenizing '%s'...\n", src_path);
    Token *tok = tokenize(preprocessed_src);
    if (!tok) {
        printk("[chibicc Error] Tokenization failed\n");
        return -1;
    }

    printk("[chibicc] Parsing C AST...\n");
    Function *prog = parse(tok);
    if (!prog) {
        printk("[chibicc Error] Parsing failed\n");
        return -1;
    }
    if (chibicc_parse_failed) {
        printk("[chibicc Error] '%s' did not parse; no binary written\n", src_path);
        return -1;
    }
    if (chibicc_pool_exhausted) {
        printk("[chibicc Error] Compiler pool exhausted while compiling '%s'; "
               "refusing to emit a possibly-corrupted binary\n", src_path);
        return -1;
    }
    printk("[chibicc] AST parsed successfully!\n");

    memset(elf_buf, 0, CHIBICC_BUF_SIZE);

#if defined(CONFIG_TARGET_RV64)
    elf64_ehdr_t *ehdr = (elf64_ehdr_t *)elf_buf;
    memcpy(ehdr->e_ident, ELF_MAGIC, 4);
    ehdr->e_ident[4] = 2; // ELFCLASS64
    ehdr->e_ident[5] = 1; // ELFDATA2LSB
    ehdr->e_ident[6] = 1; // EV_CURRENT
    ehdr->e_type = 2;     // ET_EXEC
    ehdr->e_machine = EM_RISCV;
    ehdr->e_version = 1;
    ehdr->e_entry = 0;
    ehdr->e_phoff = sizeof(elf64_ehdr_t);
    ehdr->e_ehsize = sizeof(elf64_ehdr_t);
    ehdr->e_phentsize = sizeof(elf64_phdr_t);
    ehdr->e_phnum = 1;

    elf64_phdr_t *phdr = (elf64_phdr_t *)(elf_buf + sizeof(elf64_ehdr_t));
    phdr->p_type = PT_LOAD;
    phdr->p_flags = 5; // RX (W^X)
    phdr->p_offset = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
    phdr->p_vaddr = 0;
    phdr->p_paddr = 0;

    int code_start = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
#else
    elf32_ehdr_t *ehdr = (elf32_ehdr_t *)elf_buf;
    memcpy(ehdr->e_ident, ELF_MAGIC, 4);
    ehdr->e_ident[4] = 1; // ELFCLASS32
    ehdr->e_ident[5] = 1; // ELFDATA2LSB
    ehdr->e_ident[6] = 1; // EV_CURRENT
    ehdr->e_type = 2;     // ET_EXEC
    ehdr->e_machine = EM_RISCV;
    ehdr->e_version = 1;
    ehdr->e_entry = 0;
    ehdr->e_phoff = sizeof(elf32_ehdr_t);
    ehdr->e_ehsize = sizeof(elf32_ehdr_t);
    ehdr->e_phentsize = sizeof(elf32_phdr_t);
    ehdr->e_phnum = 1;

    elf32_phdr_t *phdr = (elf32_phdr_t *)(elf_buf + sizeof(elf32_ehdr_t));
    phdr->p_type = PT_LOAD;
    phdr->p_flags = 5; // RX (W^X)
    phdr->p_offset = sizeof(elf32_ehdr_t) + sizeof(elf32_phdr_t);
    phdr->p_vaddr = 0;
    phdr->p_paddr = 0;

    int code_start = sizeof(elf32_ehdr_t) + sizeof(elf32_phdr_t);
#endif

    printk("[chibicc] Generating RISC-V Machine Code...\n");
    int code_len = codegen(prog, elf_buf + code_start, CHIBICC_BUF_SIZE - code_start);
    if (code_len < 0) {
        printk("[chibicc Error] Code generation for '%s' failed; no binary written\n", src_path);
        return -1;
    }
    int total_elf_size = code_start + code_len;

    phdr->p_filesz = code_len;
    phdr->p_memsz = code_len;

    /* Write generated ELF binary to disk via VFS */
    printk("[chibicc] Writing ELF binary to VFS...\n");
    vfs_write(dst_elf_path, elf_buf, total_elf_size);
    printk("[chibicc] Build clean: generated %d-byte RISC-V ELF binary at '%s'\n",
           total_elf_size, dst_elf_path);
    return 0;
}

uint32_t main_pools_bytes(void) {
    return CHIBICC_BUF_SIZE * 2u;
}
