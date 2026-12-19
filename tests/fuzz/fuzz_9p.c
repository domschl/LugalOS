#include "fuzz_common.h"
#include "fs/9p.h"
#include "fs/vfs.h"
#include "kernel/identity.h"
#include "kernel/setup.h"

#include <stdlib.h>
#include <string.h>

/* Minimal in-memory VFS backing store for fuzzing fs/9p.c. */
#define FZ_NODES 8
static struct {
    char     path[64];
    int      is_dir;
    uint8_t  data[256];
    uint32_t size;
    int      used;
} g_ns[FZ_NODES];
static struct { int node; int open; } g_fd[VFS_MAX_HANDLES];

static void ns_reset(void) {
    memset(g_ns, 0, sizeof(g_ns));
    memset(g_fd, 0, sizeof(g_fd));
    strcpy(g_ns[0].path, "/"); g_ns[0].is_dir = 1; g_ns[0].used = 1;
    strcpy(g_ns[1].path, "/sd0"); g_ns[1].is_dir = 1; g_ns[1].used = 1;
    strcpy(g_ns[2].path, "/sd0/a.txt"); g_ns[2].size = 16; g_ns[2].used = 1;
    memcpy(g_ns[2].data, "0123456789abcdef", 16);
}

static int ns_find(const char *path) {
    if (!path) return -1;
    while (path[0] == '/' && path[1] == '/') path++;
    for (int i = 0; i < FZ_NODES; i++) {
        if (g_ns[i].used && strcmp(g_ns[i].path, path) == 0) return i;
    }
    return -1;
}

int vfs_open(const char *path, int flags) {
    int n = ns_find(path);
    if (n < 0 && (flags & VFS_O_CREATE)) {
        for (int i = 0; i < FZ_NODES; i++) {
            if (!g_ns[i].used) {
                strncpy(g_ns[i].path, path, sizeof(g_ns[i].path) - 1u);
                g_ns[i].used = 1;
                n = i;
                break;
            }
        }
    }
    if (n < 0) return -1;
    for (int f = 0; f < VFS_MAX_HANDLES; f++) {
        if (!g_fd[f].open) { g_fd[f].open = 1; g_fd[f].node = n; return f; }
    }
    return -1;
}

int vfs_pread(int fd, void *buf, uint32_t count, uint64_t offset) {
    if (fd < 0 || fd >= VFS_MAX_HANDLES || !g_fd[fd].open) return -1;
    int n = g_fd[fd].node;
    if (offset >= g_ns[n].size) return 0;
    uint32_t k = g_ns[n].size - (uint32_t)offset;
    if (k > count) k = count;
    memcpy(buf, g_ns[n].data + offset, k);
    return (int)k;
}

int vfs_pwrite(int fd, const void *buf, uint32_t count, uint64_t offset) {
    if (fd < 0 || fd >= VFS_MAX_HANDLES || !g_fd[fd].open) return -1;
    int n = g_fd[fd].node;
    if (g_ns[n].is_dir || offset > sizeof(g_ns[n].data)) return -1;
    uint32_t room = (uint32_t)(sizeof(g_ns[n].data) - offset);
    uint32_t k = count < room ? count : room;
    memcpy(g_ns[n].data + offset, buf, k);
    if (offset + k > g_ns[n].size) g_ns[n].size = (uint32_t)(offset + k);
    return (int)k;
}

int vfs_readdir(int fd, uint32_t index, char *name_out, uint32_t name_max, vfs_stat_t *st) {
    (void)fd; (void)index; (void)name_out; (void)name_max; (void)st;
    return -1;
}
int vfs_close(int fd) {
    if (fd >= 0 && fd < VFS_MAX_HANDLES) g_fd[fd].open = 0;
    return 0;
}
int vfs_stat(const char *path, vfs_stat_t *st) {
    int n = ns_find(path);
    if (n < 0) return -1;
    memset(st, 0, sizeof(*st));
    st->is_dir = g_ns[n].is_dir;
    st->size = g_ns[n].size;
    return 0;
}
int vfs_fstat(int fd, vfs_stat_t *st) {
    if (fd < 0 || fd >= VFS_MAX_HANDLES || !g_fd[fd].open) return -1;
    int n = g_fd[fd].node;
    memset(st, 0, sizeof(*st));
    st->is_dir = g_ns[n].is_dir;
    st->size = g_ns[n].size;
    return 0;
}
int vfs_mkdir(const char *path) { (void)path; return -1; }
int vfs_remove(const char *path) {
    int n = ns_find(path);
    if (n < 3) return -1;
    g_ns[n].used = 0;
    return 0;
}
int vfs_rename(const char *oldp, const char *newp) { (void)oldp; (void)newp; return -1; }
bool vfs_path_is_secret(const char *path) {
    return path && (strstr(path, "/auth") != NULL || strstr(path, "p9key") != NULL);
}
bool idstore_path_is_secret(const char *path) {
    return path && strstr(path, "/dev/idstore") != NULL;
}
bool setup_is_open(void) { return false; }
bool setup_is_claim_link(const void *conn) { (void)conn; return false; }
bool setup_net_contains(const uint8_t ip[4]) { (void)ip; return false; }
bool setup_unauth_attach_ok(void) { return false; }
int vfs_rmdir(const char *path) { (void)path; return -1; }
block_dev_t *identity_store_device(void) { return NULL; }
bool node_devkey(uint8_t *out, uint32_t cap, uint32_t *len_out) {
    (void)out; (void)cap;
    if (len_out) *len_out = 0;
    return false;
}
bool node_grants(char *out, uint32_t cap, uint32_t *len_out) {
    (void)out; (void)cap;
    if (len_out) *len_out = 0;
    return false;
}
node_id_result_t node_identity_set_grants(const char *text, uint32_t len) {
    (void)text; (void)len;
    return NODE_ID_ERR_NO_BACKEND;
}
bool node_p9_key_load(uint8_t *out, uint32_t max, uint32_t *len) {
    (void)out; (void)max; (void)len; return false;
}
uint32_t node_p9_grants(p9_grant_t *out, uint32_t cap) { (void)out; (void)cap; return 0; }
const char *node_name(void) { return "fuzznode"; }

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 2u || size > 65536u) return 0;

    ns_reset();
    p9_auth_policy_t policy = (data[0] & 1u) ? P9_AUTH_REQUIRED : P9_AUTH_NOT_REQUIRED;
    if (data[0] & 2u) policy = P9_AUTH_REQUIRED_RO;

    uint8_t resp[P9_MAX_MSIZE];
    const uint8_t *p = data + 1u;
    size_t left = size - 1u;

    /* Feed either a single raw message or a sequence of length-prefixed 9P frames. */
    if (data[0] & 4u) {
        for (int i = 0; i < 16 && left >= 4u; i++) {
            uint32_t flen = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                            ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
            if (flen < 7u || flen > left) break;
            (void)p9_server_process(p, flen, resp, sizeof(resp), policy);
            p += flen;
            left -= flen;
        }
    } else {
        uint32_t flen = left > P9_MAX_MSIZE ? P9_MAX_MSIZE : (uint32_t)left;
        (void)p9_server_process(p, flen, resp, sizeof(resp), policy);
    }
    return 0;
}
