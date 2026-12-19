#include "fuzz_common.h"
#include "arch/elf.h"
#include "fs/vfs.h"
#include "kernel/mem_domain.h"
#include "kernel/sched.h"

#include <stdlib.h>
#include <string.h>

/* Minimal host stubs to fuzz the unmodified parse_headers()/image_span_pages()/
 * apply_pie_relocs() paths of arch/riscv/common/elf.c. */
static const uint8_t *g_img;
static uint32_t g_img_len;

int vfs_open(const char *path, int flags) { (void)path; (void)flags; return 0; }
int vfs_fstat(int fd, vfs_stat_t *st) {
    (void)fd;
    memset(st, 0, sizeof(*st));
    st->size = g_img_len;
    return 0;
}
int vfs_pread(int fd, void *buf, uint32_t count, uint64_t offset) {
    (void)fd;
    if (offset >= g_img_len) return 0;
    uint32_t avail = g_img_len - (uint32_t)offset;
    uint32_t take = count < avail ? count : avail;
    memcpy(buf, g_img + offset, take);
    return (int)take;
}
int vfs_close(int fd) { (void)fd; return 0; }

void mem_domain_init(mem_domain_t *d) { memset(d, 0, sizeof(*d)); }
int mem_domain_add(mem_domain_t *d, uintptr_t base, uintptr_t size, uint8_t perms) {
    (void)d; (void)base; (void)size; (void)perms;
    return 0;
}
void mem_domain_destroy(mem_domain_t *d) { (void)d; }
#ifndef PAGE_SIZE
#define PAGE_SIZE 4096u
#endif

int task_set_domain(int pid, mem_domain_t *d) { (void)pid; (void)d; return 0; }
bool sched_domain_in_use(const mem_domain_t *d) { (void)d; return false; }
int sched_current_pid(void) { return 1; }
int task_create(const char *name, void (*entry)(void *), void *arg) {
    (void)name; (void)entry; (void)arg;
    return -1; /* stop before entering U-mode; triggers full proc_release() cleanup */
}
int sched_task_state(int pid) { (void)pid; return TASK_DEAD; }
void sched_yield(void) {}
bool sched_task_exited_cleanly(int pid, long *status) { (void)pid; (void)status; return false; }
uint32_t sched_stack_used(int pid) { (void)pid; return 0; }
uint32_t sched_stack_size(int pid) { (void)pid; return 0; }
int waitfor_target(int pid) { (void)pid; return -1; }
void arch_enter_user(void (*entry)(void), uintptr_t sp, uintptr_t ra,
                     uintptr_t a0, uintptr_t a1) {
    (void)entry; (void)sp; (void)ra; (void)a0; (void)a1;
}

void *palloc_pages_aligned(uint32_t count, uint32_t align) {
    (void)align;
    return calloc(count, PAGE_SIZE);
}
void *palloc_pages_bulk_aligned(uint32_t count, uint32_t align) {
    (void)align;
    return calloc(count, PAGE_SIZE);
}
void palloc_stats(uint32_t *total, uint32_t *free_pg) {
    if (total) *total = 1024;
    if (free_pg) *free_pg = 512;
}
void palloc_extra_stats(uint32_t *unused, uint32_t *largest_run) {
    (void)unused;
    if (largest_run) *largest_run = 512;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 65536u) return 0;
    g_img = data;
    g_img_len = (uint32_t)size;
    (void)elf_spawn("/fuzz.elf");
    return 0;
}
