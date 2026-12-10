/* host/ui/host_platform.c — POSIX/Host implementation of LugalOS UI platform services */
#define _POSIX_C_SOURCE 200809L

#include "host_platform.h"
#include "drivers/canvas1.h"
#include "drivers/font8x16.h"
#include "drivers/lcdterm.h"
#include "drivers/ramscreen.h"
#include "drivers/screen.h"
#include "drivers/touch.h"
#include "drivers/ttf_cache.h"
#include "fs/vfs.h"
#include "kernel/clipboard.h"
#include "kernel/console.h"
#include "kernel/lock.h"
#include "kernel/orient.h"
#include "kernel/palloc.h"
#include "kernel/printk.h"
#include "kernel/settings.h"
#include "kernel/time.h"
#include "net/spartan.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const host_profile_info_t k_profiles[] = {
    { HOST_PROF_RP2350, "rp2350",  800,  480, false, true,  1, 133, false },
    { HOST_PROF_LCD7B,  "lcd7b",  1024,  600, false, false, 1, 170, true  },
    { HOST_PROF_TAB5,   "tab5",   1280,  720, true,  false, 2, 293, true  },
    { HOST_PROF_VF2,    "vf2",    1920, 1080, true,  false, 2,  96, false },
};

static host_profile_info_t s_prof;
static char s_sd_root[512];
static char s_repo_sd_root[512];
static char s_repo_fonts_root[512];
static canvas1_t s_canvas;
static uint8_t *s_canvas_buf = NULL;
static uint32_t s_canvas_pages = 0;
static bool *s_quit_flag = NULL;

/* --- Tracked palloc so ASan/LSan sees clean shutdown --- */

typedef struct palloc_node {
    void *ptr;
    uint32_t pages;
    struct palloc_node *next;
} palloc_node_t;

static palloc_node_t *s_palloc_list = NULL;

static void *host_alloc_pages(uint32_t pages) {
    if (pages == 0) return NULL;
    size_t bytes = (size_t)pages * 4096u;
    void *ptr = calloc(1, bytes);
    if (!ptr) return NULL;
    palloc_node_t *n = (palloc_node_t *)malloc(sizeof(palloc_node_t));
    if (!n) { free(ptr); return NULL; }
    n->ptr = ptr;
    n->pages = pages;
    n->next = s_palloc_list;
    s_palloc_list = n;
    return ptr;
}

void *palloc_pages(uint32_t pages) {
    return host_alloc_pages(pages);
}

void *palloc_pages_bulk(uint32_t pages) {
    return host_alloc_pages(pages);
}

void palloc_free(void *ptr, uint32_t pages) {
    (void)pages;
    if (!ptr) return;
    palloc_node_t **pp = &s_palloc_list;
    while (*pp) {
        if ((*pp)->ptr == ptr) {
            palloc_node_t *victim = *pp;
            *pp = victim->next;
            free(victim->ptr);
            free(victim);
            return;
        }
        pp = &(*pp)->next;
    }
    free(ptr);
}

void pfree_pages(void *ptr, uint32_t pages) {
    palloc_free(ptr, pages);
}

/* --- Profile & Canvas --- */

static void detect_repo_sd_root(void) {
    const char *env = getenv("LUGALOS_SD_ROOT");
    if (env && env[0]) {
        snprintf(s_repo_sd_root, sizeof(s_repo_sd_root), "%s", env);
    } else {
        struct stat st;
        if (stat("tools/sd_root", &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(s_repo_sd_root, sizeof(s_repo_sd_root), "tools/sd_root");
        } else if (stat("../../tools/sd_root", &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(s_repo_sd_root, sizeof(s_repo_sd_root), "../../tools/sd_root");
        } else {
            s_repo_sd_root[0] = '\0';
        }
    }

    s_repo_fonts_root[0] = '\0';
    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *hit = strstr(exe, "/host/ui/bin/");
        if (hit) {
            *hit = '\0';
            char cand[512];
            snprintf(cand, sizeof(cand), "%s/tools/fonts", exe);
            struct stat st;
            if (stat(cand, &st) == 0 && S_ISDIR(st.st_mode)) {
                snprintf(s_repo_fonts_root, sizeof(s_repo_fonts_root), "%s", cand);
            }
            if (!s_repo_sd_root[0]) {
                snprintf(cand, sizeof(cand), "%s/tools/sd_root", exe);
                if (stat(cand, &st) == 0 && S_ISDIR(st.st_mode)) {
                    snprintf(s_repo_sd_root, sizeof(s_repo_sd_root), "%s", cand);
                }
            }
        }
    }
    if (!s_repo_fonts_root[0]) {
        struct stat st;
        if (stat("tools/fonts", &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(s_repo_fonts_root, sizeof(s_repo_fonts_root), "tools/fonts");
        } else if (stat("../../tools/fonts", &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(s_repo_fonts_root, sizeof(s_repo_fonts_root), "../../tools/fonts");
        }
    }
}

bool host_platform_init(const char *profile_name, const char *sd_root_override,
                        int w_override, int h_override) {
    s_prof = k_profiles[HOST_PROF_TAB5];
    if (profile_name && profile_name[0]) {
        bool found = false;
        for (size_t i = 0; i < sizeof(k_profiles) / sizeof(k_profiles[0]); i++) {
            if (strcmp(profile_name, k_profiles[i].name) == 0) {
                s_prof = k_profiles[i];
                found = true;
                break;
            }
        }
        if (!found) {
            fprintf(stderr, "Unknown profile '%s' (expected rp2350|lcd7b|tab5|vf2)\n",
                    profile_name);
            return false;
        }
    }
    if (w_override > 0) s_prof.width = w_override;
    if (h_override > 0) s_prof.height = h_override;

    detect_repo_sd_root();
    if (sd_root_override && sd_root_override[0]) {
        snprintf(s_sd_root, sizeof(s_sd_root), "%s", sd_root_override);
    } else {
        snprintf(s_sd_root, sizeof(s_sd_root), "%s", s_repo_sd_root);
    }

    host_platform_resize(s_prof.width, s_prof.height);
    return s_canvas_buf != NULL;
}

void host_platform_shutdown(void) {
    ttf_cache_unload();
    if (s_canvas_buf) {
        palloc_free(s_canvas_buf, s_canvas_pages);
        s_canvas_buf = NULL;
        s_canvas_pages = 0;
    }
    while (s_palloc_list) {
        palloc_node_t *n = s_palloc_list;
        s_palloc_list = n->next;
        free(n->ptr);
        free(n);
    }
}

void host_platform_resize(int w, int h) {
    if (w < 64) w = 64;
    if (h < 64) h = 64;
    s_prof.width = w;
    s_prof.height = h;
    uint32_t stride = (uint32_t)((w + 7) / 8);
    uint32_t bytes = stride * (uint32_t)h;
    uint32_t pages = (bytes + 4095u) / 4096u;
    if (pages > s_canvas_pages || !s_canvas_buf) {
        if (s_canvas_buf) palloc_free(s_canvas_buf, s_canvas_pages);
        s_canvas_buf = (uint8_t *)palloc_pages_bulk(pages);
        s_canvas_pages = s_canvas_buf ? pages : 0;
    }
    if (s_canvas_buf) {
        memset(s_canvas_buf, 0, bytes);
    }
    s_canvas.fb = s_canvas_buf;
    s_canvas.w = (uint32_t)w;
    s_canvas.h = (uint32_t)h;
    s_canvas.stride = stride;
}

const host_profile_info_t *host_profile(void) { return &s_prof; }
bool host_is_hidpi(void) { return s_prof.is_hidpi; }
bool host_is_bilevel(void) { return s_prof.is_bilevel; }
int  host_chrome_scale(void) { return s_prof.chrome_scale; }
canvas1_t *host_platform_canvas(void) { return &s_canvas; }
void host_platform_set_quit_flag(bool *quit_flag) { s_quit_flag = quit_flag; }
void host_platform_set_title(const char *title) { (void)title; }

canvas1_t *ramscreen_get_reader_backing(uint8_t rid) {
    (void)rid;
    return &s_canvas;
}

/* --- Console, Locks, Touch, Orient, Time --- */

int printk(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(stderr, fmt, ap);
    va_end(ap);
    return n;
}

int ksnprintf(char *buf, uint32_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, (size_t)cap, fmt, ap);
    va_end(ap);
    return n;
}

void console_lock_at(const char *who) { (void)who; }
void console_unlock(void) {}
void console_frame_lock(void) {}
void console_frame_unlock(void) {}
void console_set_active_win_type(uint8_t type) { (void)type; }

bool ramscreen_fullscreen(void) { return false; }
bool view_pending(void) { return false; }

uint8_t fbtext_code(uint32_t cp) {
    if ((cp >= 0x20u && cp <= 0x7eu) || (cp >= 0xa0u && cp <= 0xffu)) return (uint8_t)cp;
    unsigned lo = 0, hi = FONT8X16_MAP_COUNT;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2u;
        if (font8x16_map_cp[mid] == cp) return font8x16_map_code[mid];
        if (font8x16_map_cp[mid] < cp) lo = mid + 1u;
        else hi = mid;
    }
    return FONT8X16_REPLACEMENT;
}

bool vfs_volume_mounted(const char *name) {
    if (!name) return false;
    return strcmp(name, "sd0") == 0 || strcmp(name, "/sd0") == 0 ||
           strcmp(name, "/sd0/") == 0;
}

bool console_canvas(const uint8_t *req, uint32_t len, uint8_t *reply) {
    (void)req;
    (void)len;
    if (reply) memset(reply, 0, SCREEN_REPLY_LEN);
    return false;
}

void console_hotkey(unsigned code) {
    if (code == 27 && s_quit_flag) {
        *s_quit_flag = true;
    }
}

void ylock_acquire_at(ylock_t *l, const char *name, const char *who) {
    (void)l; (void)name; (void)who;
}
void ylock_release(ylock_t *l) { (void)l; }

bool touch_found(void) { return s_prof.has_touch; }
uint32_t touch_press_count(void) { return 0; }

unsigned lcdterm_dpi(void) { return (unsigned)s_prof.dpi; }

uint32_t orient_get(void) { return (s_prof.width >= s_prof.height) ? 0u : 1u; }
bool orient_landscape(void) { return s_prof.width >= s_prof.height; }

uint64_t time_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

uint32_t time_ms(void) {
    return (uint32_t)(time_us() / 1000ull);
}

uint64_t time_get_ms(void) {
    return time_us() / 1000ull;
}

/* --- Settings & Clipboard --- */

typedef struct {
    char key[64];
    int  val;
} host_setting_t;

static host_setting_t s_settings[] = {
    { "ui.text_size", 1 },
    { "ui.font_size", 0 },
    { "reader.theme", 0 },
    { "reader.serif", 1 },
    { "ui.theme",     0 },
};

int settings_get(const char *key) {
    if (!key) return -1;
    for (size_t i = 0; i < sizeof(s_settings) / sizeof(s_settings[0]); i++) {
        if (strcmp(s_settings[i].key, key) == 0) return s_settings[i].val;
    }
    return -1;
}

bool settings_set(const char *key, int val) {
    if (!key) return false;
    for (size_t i = 0; i < sizeof(s_settings) / sizeof(s_settings[0]); i++) {
        if (strcmp(s_settings[i].key, key) == 0) {
            s_settings[i].val = val;
            return true;
        }
    }
    return false;
}

const setting_def_t *settings_at(unsigned idx) {
    (void)idx;
    return NULL;
}

static char s_clip[CLIPBOARD_MAX];
static uint32_t s_clip_len = 0;

bool clipboard_set(const char *s, uint32_t n) {
    if (!s) { s_clip_len = 0; return true; }
    if (n > CLIPBOARD_MAX) return false;
    memcpy(s_clip, s, n);
    s_clip_len = n;
    return true;
}

int clipboard_write_at(const char *s, uint32_t n, uint32_t offset) {
    if (!s) return -1;
    if (offset == 0) return clipboard_set(s, n) ? (int)n : -1;
    if (offset != s_clip_len || offset + n > CLIPBOARD_MAX) return -1;
    memcpy(s_clip + offset, s, n);
    s_clip_len += n;
    return (int)n;
}

const char *clipboard_data(uint32_t *n) {
    if (n) *n = s_clip_len;
    return s_clip_len ? s_clip : NULL;
}

/* --- POSIX VFS --- */

#define HOST_MAX_FDS 64

typedef struct {
    bool  in_use;
    int   host_fd;
    char  host_path[1024];
    bool  is_dir;
    DIR  *dirp;
    uint32_t dir_next_idx;
} host_fd_t;

static host_fd_t s_fds[HOST_MAX_FDS];

static bool resolve_vfs_path(const char *path, char *out, size_t out_sz, bool for_write) {
    if (!path || !path[0]) return false;
    if (strncmp(path, "/sd0/", 5) == 0) {
        const char *rel = path + 5;
        if (s_sd_root[0]) {
            snprintf(out, out_sz, "%s/%s", s_sd_root, rel);
            if (for_write || access(out, F_OK) == 0) return true;
        }
        if (s_repo_sd_root[0]) {
            snprintf(out, out_sz, "%s/%s", s_repo_sd_root, rel);
            if (access(out, F_OK) == 0) return true;
        }
        if (!for_write && strncmp(rel, "fonts/", 6) == 0 && s_repo_fonts_root[0]) {
            snprintf(out, out_sz, "%s/%s", s_repo_fonts_root, rel + 6);
            if (access(out, F_OK) == 0) return true;
        }
        if (s_sd_root[0]) {
            snprintf(out, out_sz, "%s/%s", s_sd_root, rel);
            return true;
        }
        return false;
    }
    if (strcmp(path, "/sd0") == 0) {
        snprintf(out, out_sz, "%s", s_sd_root[0] ? s_sd_root : ".");
        return true;
    }
    snprintf(out, out_sz, "%s", path);
    return true;
}

int vfs_open(const char *path, int flags) {
    char host_path[1024];
    bool for_write = (flags & (VFS_O_WRITE | VFS_O_CREATE | VFS_O_TRUNC)) != 0;
    if (!resolve_vfs_path(path, host_path, sizeof(host_path), for_write)) return -ENOENT;

    int oflags = O_RDONLY;
    if ((flags & (VFS_O_READ | VFS_O_WRITE)) == (VFS_O_READ | VFS_O_WRITE)) oflags = O_RDWR;
    else if (flags & VFS_O_WRITE) oflags = O_WRONLY;
    if (flags & VFS_O_CREATE) oflags |= O_CREAT;
    if (flags & VFS_O_TRUNC) oflags |= O_TRUNC;

    int fd = open(host_path, oflags, 0644);
    if (fd < 0) return -errno;

    struct stat st;
    bool is_dir = (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode));
    for (int i = 0; i < HOST_MAX_FDS; i++) {
        if (!s_fds[i].in_use) {
            s_fds[i].in_use = true;
            s_fds[i].host_fd = fd;
            s_fds[i].host_path[0] = '\0';
            snprintf(s_fds[i].host_path, sizeof(s_fds[i].host_path), "%s", host_path);
            s_fds[i].is_dir = is_dir;
            s_fds[i].dirp = NULL;
            s_fds[i].dir_next_idx = 0;
            return i + 3;
        }
    }
    close(fd);
    return -EMFILE;
}

static host_fd_t *get_fd(int vfd) {
    int idx = vfd - 3;
    if (idx < 0 || idx >= HOST_MAX_FDS || !s_fds[idx].in_use) return NULL;
    return &s_fds[idx];
}

int vfs_close(int vfd) {
    host_fd_t *f = get_fd(vfd);
    if (!f) return -EBADF;
    if (f->dirp) {
        closedir(f->dirp);
        f->dirp = NULL;
    }
    f->dir_next_idx = 0;
    close(f->host_fd);
    f->in_use = false;
    f->host_fd = -1;
    f->host_path[0] = '\0';
    return 0;
}

int vfs_pread(int vfd, void *buf, uint32_t count, uint64_t offset) {
    host_fd_t *f = get_fd(vfd);
    if (!f) return -EBADF;
    ssize_t n = pread(f->host_fd, buf, count, (off_t)offset);
    return (n < 0) ? -errno : (int)n;
}

int vfs_pwrite(int vfd, const void *buf, uint32_t count, uint64_t offset) {
    host_fd_t *f = get_fd(vfd);
    if (!f) return -EBADF;
    ssize_t n = pwrite(f->host_fd, buf, count, (off_t)offset);
    return (n < 0) ? -errno : (int)n;
}

int vfs_fstat(int vfd, vfs_stat_t *out) {
    host_fd_t *f = get_fd(vfd);
    if (!f || !out) return -EBADF;
    struct stat hst;
    if (fstat(f->host_fd, &hst) < 0) return -errno;
    out->size = (uint32_t)hst.st_size;
    out->is_dir = S_ISDIR(hst.st_mode) ? 1u : 0u;
    return 0;
}

int vfs_stat(const char *path, vfs_stat_t *out) {
    if (!out) return -EINVAL;
    char host_path[1024];
    if (!resolve_vfs_path(path, host_path, sizeof(host_path), false)) return -ENOENT;
    struct stat hst;
    if (stat(host_path, &hst) < 0) return -errno;
    out->size = (uint32_t)hst.st_size;
    out->is_dir = S_ISDIR(hst.st_mode) ? 1u : 0u;
    return 0;
}

int vfs_readdir(int vfd, uint32_t index, char *name_out, uint32_t name_max, vfs_stat_t *stat_out) {
    host_fd_t *f = get_fd(vfd);
    if (!f || !f->is_dir || !name_out || name_max == 0) return -EBADF;
    if (!f->dirp || index < f->dir_next_idx) {
        if (f->dirp) {
            rewinddir(f->dirp);
        } else {
            f->dirp = opendir(f->host_path);
            if (!f->dirp) return -errno;
        }
        f->dir_next_idx = 0;
    }
    struct dirent *de;
    int rc = -ENOENT;
    while ((de = readdir(f->dirp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        uint32_t cur = f->dir_next_idx++;
        if (cur == index) {
            snprintf(name_out, name_max, "%s", de->d_name);
            if (stat_out) {
                char full[1280];
                snprintf(full, sizeof(full), "%s/%s", f->host_path, de->d_name);
                struct stat st;
                if (stat(full, &st) == 0) {
                    stat_out->size = (uint32_t)st.st_size;
                    stat_out->is_dir = S_ISDIR(st.st_mode) ? 1u : 0u;
                } else {
                    stat_out->size = 0;
                    stat_out->is_dir = 0u;
                }
            }
            rc = 0;
            break;
        }
    }
    return rc;
}

int vfs_mkdir(const char *path) {
    char host_path[1024];
    if (!resolve_vfs_path(path, host_path, sizeof(host_path), true)) return -ENOENT;
    return (mkdir(host_path, 0755) < 0) ? -errno : 0;
}

int vfs_remove(const char *path) {
    char host_path[1024];
    if (!resolve_vfs_path(path, host_path, sizeof(host_path), true)) return -ENOENT;
    return (unlink(host_path) < 0) ? -errno : 0;
}

int vfs_rmdir(const char *path) {
    char host_path[1024];
    if (!resolve_vfs_path(path, host_path, sizeof(host_path), true)) return -ENOENT;
    return (rmdir(host_path) < 0) ? -errno : 0;
}

int vfs_rename(const char *old_path, const char *new_path) {
    char hp1[1024], hp2[1024];
    if (!resolve_vfs_path(old_path, hp1, sizeof(hp1), true)) return -ENOENT;
    if (!resolve_vfs_path(new_path, hp2, sizeof(hp2), true)) return -ENOENT;
    return (rename(hp1, hp2) < 0) ? -errno : 0;
}

/* --- Network stub --- */

int spartan_fetch(const char *url, const char *local_dest,
                  char *redirect_out, size_t redir_sz,
                  char *err_out, size_t err_sz) {
    (void)url; (void)local_dest; (void)redirect_out; (void)redir_sz;
    if (err_out && err_sz > 0) snprintf(err_out, err_sz, "Network disabled on host UI");
    return SPARTAN_ERR_CONNECT;
}
