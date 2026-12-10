/* drivers/writer_vault.c — Directory-Tree Vault Index & Note Operations
 *
 * Freestanding C, zero FPU, zero writable statics.
 */

#include "drivers/writer_vault.h"
#include "fs/vfs.h"
#include "kernel/palloc.h"
#include "kernel/printk.h"

#include <string.h>

#define WVAULT_PAGE_SIZE 4096u

static const char *find_last_slash(const char *s) {
    const char *last = NULL;
    for (; s && *s; s++) {
        if (*s == '/') last = s;
    }
    return last;
}

static char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int ci_strcmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = ascii_lower(*a);
        char cb = ascii_lower(*b);
        if (ca != cb) return (unsigned char)ca - (unsigned char)cb;
        a++;
        b++;
    }
    return (unsigned char)ascii_lower(*a) - (unsigned char)ascii_lower(*b);
}

static bool ci_ends_with(const char *s, const char *sfx) {
    size_t sl = strlen(s);
    size_t xl = strlen(sfx);
    if (sl < xl) return false;
    return ci_strcmp(s + sl - xl, sfx) == 0;
}

static bool ci_contains(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return true;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && ascii_lower(p[i]) == ascii_lower(needle[i])) {
            i++;
        }
        if (i == nl) return true;
    }
    return false;
}

static bool is_note_filename(const char *name) {
    return ci_ends_with(name, ".md") || ci_ends_with(name, ".markdown") ||
           ci_ends_with(name, ".txt") || ci_ends_with(name, ".gmi");
}

static bool is_valid_item_name(const char *name) {
    if (!name || !name[0] || name[0] == '.') return false;
    for (const char *p = name; *p; p++) {
        if (*p == '/' || *p == '\\') return false;
    }
    return true;
}

bool writer_vault_init(writer_vault_t *v) {
    if (!v) return false;
    memset(v, 0, sizeof(*v));
    if (WRITER_VAULT_MAX_ENTRIES == 0) return false;

    uint32_t eb = WRITER_VAULT_MAX_ENTRIES * (uint32_t)sizeof(writer_vault_entry_t);
    uint32_t ep = (eb + WVAULT_PAGE_SIZE - 1u) / WVAULT_PAGE_SIZE;
    v->entries = (writer_vault_entry_t *)palloc_pages_bulk(ep);
    if (!v->entries) return false;
    v->entry_pages = ep;
    v->entry_cap = WRITER_VAULT_MAX_ENTRIES;

    uint32_t vb = WRITER_VAULT_MAX_ENTRIES * (uint32_t)sizeof(uint16_t);
    uint32_t vp = (vb + WVAULT_PAGE_SIZE - 1u) / WVAULT_PAGE_SIZE;
    v->vis_map = (uint16_t *)palloc_pages_bulk(vp);
    if (!v->vis_map) {
        writer_vault_free(v);
        return false;
    }
    v->vis_pages = vp;
    return true;
}

void writer_vault_free(writer_vault_t *v) {
    if (!v) return;
    if (v->entries) palloc_free(v->entries, v->entry_pages);
    if (v->vis_map) palloc_free(v->vis_map, v->vis_pages);
    memset(v, 0, sizeof(*v));
}

static void strip_trailing_slashes(char *p) {
    size_t l = strlen(p);
    while (l > 1 && p[l - 1u] == '/') {
        p[--l] = '\0';
    }
}

static void sort_entries_slice(writer_vault_entry_t *entries, uint32_t first, uint32_t last) {
    for (uint32_t i = first + 1u; i < last; i++) {
        writer_vault_entry_t key = entries[i];
        uint32_t j = i;
        while (j > first) {
            const writer_vault_entry_t *prev = &entries[j - 1u];
            bool swap = false;
            if (key.is_dir != prev->is_dir) {
                swap = key.is_dir > prev->is_dir;
            } else {
                swap = ci_strcmp(key.name, prev->name) < 0;
            }
            if (!swap) break;
            entries[j] = entries[j - 1u];
            j--;
        }
        entries[j] = key;
    }
}

typedef struct {
    char    rel[192];
    uint8_t expanded;
} prev_exp_t;

static uint8_t lookup_prev_expanded(const prev_exp_t *prev, uint32_t prev_n,
                                    const char *rel, uint8_t depth) {
    for (uint32_t i = 0; i < prev_n; i++) {
        if (strcmp(prev[i].rel, rel) == 0) return prev[i].expanded;
    }
    if (depth == 0) return 1u;
    return 0u;
}

static void scan_dir_rec(writer_vault_t *v, const char *rel_dir, uint8_t depth,
                         int16_t parent_idx, const prev_exp_t *prev, uint32_t prev_n) {
    if (depth >= WRITER_VAULT_MAX_DEPTH || v->entry_count >= v->entry_cap) return;

    char full_dir[512];
    if (rel_dir[0]) {
        if (strcmp(v->root, "/") == 0) ksnprintf(full_dir, sizeof(full_dir), "/%s", rel_dir);
        else ksnprintf(full_dir, sizeof(full_dir), "%s/%s", v->root, rel_dir);
    } else {
        ksnprintf(full_dir, sizeof(full_dir), "%s", v->root);
    }

    int fd = vfs_open(full_dir, VFS_O_READ);
    if (fd < 0) return;

    uint32_t first = v->entry_count;
    char name[64];
    vfs_stat_t st;
    for (uint32_t idx = 0; v->entry_count < v->entry_cap; idx++) {
        int rc = vfs_readdir(fd, idx, name, sizeof(name), &st);
        if (rc < 0) break;
        if (name[0] == '.') continue;
        if (!st.is_dir && !is_note_filename(name)) continue;

        writer_vault_entry_t *e = &v->entries[v->entry_count++];
        memset(e, 0, sizeof(*e));
        if (rel_dir[0]) {
            ksnprintf(e->rel_path, sizeof(e->rel_path), "%s/%s", rel_dir, name);
        } else {
            ksnprintf(e->rel_path, sizeof(e->rel_path), "%s", name);
        }
        ksnprintf(e->name, sizeof(e->name), "%s", name);
        e->depth = depth;
        e->is_dir = st.is_dir ? 1u : 0u;
        e->parent_idx = parent_idx;
        if (e->is_dir) {
            e->expanded = lookup_prev_expanded(prev, prev_n, e->rel_path, depth);
        }
    }
    vfs_close(fd);

    uint32_t last = v->entry_count;
    sort_entries_slice(v->entries, first, last);

    for (uint32_t i = first; i < last; i++) {
        if (v->entries[i].is_dir) {
            scan_dir_rec(v, v->entries[i].rel_path, (uint8_t)(depth + 1u),
                         (int16_t)i, prev, prev_n);
        }
    }
}

static void emit_visible_rec(writer_vault_t *v, int16_t parent_idx, uint8_t depth) {
    if (depth >= WRITER_VAULT_MAX_DEPTH) return;
    for (uint32_t i = 0; i < v->entry_count; i++) {
        writer_vault_entry_t *e = &v->entries[i];
        if (e->parent_idx != parent_idx) continue;
        e->visible = 1u;
        v->vis_map[v->vis_count++] = (uint16_t)i;
        if (e->is_dir && e->expanded) {
            emit_visible_rec(v, (int16_t)i, (uint8_t)(depth + 1u));
        }
    }
}

void writer_vault_rebuild_visible(writer_vault_t *v) {
    if (!v || !v->entries || !v->vis_map) return;
    for (uint32_t i = 0; i < v->entry_count; i++) {
        v->entries[i].visible = 0u;
    }
    v->vis_count = 0;
    emit_visible_rec(v, -1, 0);
}

bool writer_vault_scan(writer_vault_t *v, const char *root_dir) {
    if (!v || !root_dir || !root_dir[0]) return false;
    if (!v->entries && !writer_vault_init(v)) return false;

    char clean_root[256];
    ksnprintf(clean_root, sizeof(clean_root), "%s", root_dir);
    strip_trailing_slashes(clean_root);

    bool same_root = (v->active && strcmp(v->root, clean_root) == 0);
    prev_exp_t *prev = NULL;
    uint32_t prev_n = 0;
    uint32_t prev_cap = WVAULT_PAGE_SIZE / (uint32_t)sizeof(prev_exp_t);
    if (same_root) {
        prev = (prev_exp_t *)palloc_pages_bulk(1u);
        if (prev) {
            for (uint32_t i = 0; i < v->entry_count && prev_n < prev_cap; i++) {
                if (v->entries[i].is_dir) {
                    ksnprintf(prev[prev_n].rel, sizeof(prev[prev_n].rel), "%s",
                              v->entries[i].rel_path);
                    prev[prev_n].expanded = v->entries[i].expanded;
                    prev_n++;
                }
            }
        }
    }

    ksnprintf(v->root, sizeof(v->root), "%s", clean_root);
    v->entry_count = 0;
    v->vis_count = 0;
    v->active = true;

    scan_dir_rec(v, "", 0, -1, prev, prev_n);
    if (prev) palloc_free(prev, 1u);
    writer_vault_rebuild_visible(v);
    return true;
}

bool writer_vault_toggle_dir(writer_vault_t *v, int entry_idx) {
    if (!v || entry_idx < 0 || (uint32_t)entry_idx >= v->entry_count) return false;
    writer_vault_entry_t *e = &v->entries[entry_idx];
    if (!e->is_dir) return false;
    e->expanded = e->expanded ? 0u : 1u;
    writer_vault_rebuild_visible(v);
    return true;
}

void writer_vault_full_path(const writer_vault_t *v, int entry_idx, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!v || entry_idx < 0 || (uint32_t)entry_idx >= v->entry_count) return;
    const char *rel = v->entries[entry_idx].rel_path;
    if (strcmp(v->root, "/") == 0) ksnprintf(out, (uint32_t)cap, "/%s", rel);
    else ksnprintf(out, (uint32_t)cap, "%s/%s", v->root, rel);
}

int writer_vault_find_path(const writer_vault_t *v, const char *full_path) {
    if (!v || !full_path || !v->active) return -1;
    char buf[512];
    for (uint32_t i = 0; i < v->entry_count; i++) {
        writer_vault_full_path(v, (int)i, buf, sizeof(buf));
        if (strcmp(buf, full_path) == 0) return (int)i;
    }
    return -1;
}

static void normalize_path(const char *in, char *out, size_t cap) {
    const char *segs[32];
    size_t seg_lens[32];
    int nseg = 0;
    bool abs = (in[0] == '/');

    const char *p = in;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != '/') p++;
        size_t slen = (size_t)(p - start);
        if (slen == 1 && start[0] == '.') continue;
        if (slen == 2 && start[0] == '.' && start[1] == '.') {
            if (nseg > 0) nseg--;
            continue;
        }
        if (nseg < 32) {
            segs[nseg] = start;
            seg_lens[nseg] = slen;
            nseg++;
        }
    }

    size_t pos = 0;
    if (abs && pos + 1u < cap) out[pos++] = '/';
    for (int i = 0; i < nseg; i++) {
        if (i > 0 && pos + 1u < cap) out[pos++] = '/';
        for (size_t k = 0; k < seg_lens[i] && pos + 1u < cap; k++) {
            out[pos++] = segs[i][k];
        }
    }
    if (pos == 0 && cap > 1u) out[pos++] = '.';
    out[pos] = '\0';
}

int writer_vault_resolve_link(const writer_vault_t *v, const char *cur_full_path,
                               const char *target, char *out_full_path, size_t cap) {
    if (!target || !target[0] || !out_full_path || cap == 0) return -1;
    out_full_path[0] = '\0';

    /* Ignore external schemes */
    if (strncmp(target, "http://", 7) == 0 || strncmp(target, "https://", 8) == 0 ||
        strncmp(target, "spartan://", 10) == 0) {
        return -1;
    }

    /* Wikilink: [[note]] or [[sub/note|Alias]] or [[note#sec]] */
    if (target[0] == '[' && target[1] == '[') {
        char clean[192];
        const char *p = target + 2;
        size_t n = 0;
        while (p[n] && !(p[n] == ']' && p[n + 1] == ']') &&
               p[n] != '|' && p[n] != '#' && n + 1u < sizeof(clean)) {
            clean[n] = p[n];
            n++;
        }
        clean[n] = '\0';
        if (clean[0] == '\0' || !v) return -1;

        char clean_md[196];
        ksnprintf(clean_md, sizeof(clean_md), "%s.md", clean);
        for (uint32_t i = 0; i < v->entry_count; i++) {
            const writer_vault_entry_t *e = &v->entries[i];
            if (e->is_dir) continue;
            if (ci_strcmp(e->rel_path, clean) == 0 || ci_strcmp(e->rel_path, clean_md) == 0 ||
                ci_strcmp(e->name, clean) == 0 || ci_strcmp(e->name, clean_md) == 0) {
                writer_vault_full_path(v, (int)i, out_full_path, cap);
                return (int)i;
            }
        }
        return -1;
    }

    /* Strip #fragment */
    char rel[256];
    size_t rl = 0;
    while (target[rl] && target[rl] != '#' && rl + 1u < sizeof(rel)) {
        rel[rl] = target[rl];
        rl++;
    }
    rel[rl] = '\0';
    if (rel[0] == '\0') return -1;

    char joined[512];
    if (rel[0] == '/') {
        ksnprintf(joined, sizeof(joined), "%s", rel);
    } else if (cur_full_path && cur_full_path[0]) {
        const char *slash = find_last_slash(cur_full_path);
        if (slash) {
            size_t dlen = (size_t)(slash - cur_full_path);
            if (dlen >= sizeof(joined)) dlen = sizeof(joined) - 1u;
            memcpy(joined, cur_full_path, dlen);
            joined[dlen] = '\0';
            ksnprintf(joined + dlen, (uint32_t)(sizeof(joined) - dlen), "/%s", rel);
        } else {
            ksnprintf(joined, sizeof(joined), "%s", rel);
        }
    } else if (v && v->root[0]) {
        ksnprintf(joined, sizeof(joined), "%s/%s", v->root, rel);
    } else {
        ksnprintf(joined, sizeof(joined), "%s", rel);
    }

    normalize_path(joined, out_full_path, cap);
    if (v) {
        int idx = writer_vault_find_path(v, out_full_path);
        if (idx >= 0) return idx;
    }
    vfs_stat_t st;
    if (vfs_stat(out_full_path, &st) == 0 && !st.is_dir) return 0;
    return -1;
}

int writer_vault_filter(const writer_vault_t *v, const char *query,
                         uint16_t *out_indices, int max_out) {
    if (!v || !out_indices || max_out <= 0) return 0;
    int n = 0;
    for (uint32_t i = 0; i < v->entry_count && n < max_out; i++) {
        if (v->entries[i].is_dir) continue;
        if (!query || !query[0] || ci_contains(v->entries[i].rel_path, query)) {
            out_indices[n++] = (uint16_t)i;
        }
    }
    return n;
}

bool writer_vault_create_note(writer_vault_t *v, const char *dir_rel, const char *name,
                              char *out_full_path, size_t cap) {
    if (!v || !v->active || !is_valid_item_name(name)) return false;

    char fname[72];
    if (strchr(name, '.')) {
        ksnprintf(fname, sizeof(fname), "%s", name);
    } else {
        ksnprintf(fname, sizeof(fname), "%s.md", name);
    }

    char full[512];
    if (dir_rel && dir_rel[0]) {
        if (strcmp(v->root, "/") == 0) ksnprintf(full, sizeof(full), "/%s/%s", dir_rel, fname);
        else ksnprintf(full, sizeof(full), "%s/%s/%s", v->root, dir_rel, fname);
    } else {
        if (strcmp(v->root, "/") == 0) ksnprintf(full, sizeof(full), "/%s", fname);
        else ksnprintf(full, sizeof(full), "%s/%s", v->root, fname);
    }

    int fd = vfs_open(full, VFS_O_WRITE | VFS_O_CREATE);
    if (fd < 0) return false;
    vfs_close(fd);

    if (out_full_path && cap > 0) {
        ksnprintf(out_full_path, (uint32_t)cap, "%s", full);
    }
    return writer_vault_scan(v, v->root);
}

bool writer_vault_create_folder(writer_vault_t *v, const char *dir_rel, const char *name) {
    if (!v || !v->active || !is_valid_item_name(name)) return false;
    char full[512];
    if (dir_rel && dir_rel[0]) {
        if (strcmp(v->root, "/") == 0) ksnprintf(full, sizeof(full), "/%s/%s", dir_rel, name);
        else ksnprintf(full, sizeof(full), "%s/%s/%s", v->root, dir_rel, name);
    } else {
        if (strcmp(v->root, "/") == 0) ksnprintf(full, sizeof(full), "/%s", name);
        else ksnprintf(full, sizeof(full), "%s/%s", v->root, name);
    }
    if (vfs_mkdir(full) < 0) return false;
    return writer_vault_scan(v, v->root);
}

bool writer_vault_rename(writer_vault_t *v, int entry_idx, const char *new_name,
                         char *out_full_path, size_t cap) {
    if (!v || !v->active || entry_idx < 0 || (uint32_t)entry_idx >= v->entry_count) return false;
    if (!is_valid_item_name(new_name)) return false;

    const writer_vault_entry_t *e = &v->entries[entry_idx];
    char old_full[512];
    writer_vault_full_path(v, entry_idx, old_full, sizeof(old_full));

    char new_full[512];
    const char *slash = find_last_slash(e->rel_path);
    if (slash) {
        size_t dlen = (size_t)(slash - e->rel_path);
        char dir_rel[192];
        if (dlen >= sizeof(dir_rel)) dlen = sizeof(dir_rel) - 1u;
        memcpy(dir_rel, e->rel_path, dlen);
        dir_rel[dlen] = '\0';
        if (strcmp(v->root, "/") == 0) ksnprintf(new_full, sizeof(new_full), "/%s/%s", dir_rel, new_name);
        else ksnprintf(new_full, sizeof(new_full), "%s/%s/%s", v->root, dir_rel, new_name);
    } else {
        if (strcmp(v->root, "/") == 0) ksnprintf(new_full, sizeof(new_full), "/%s", new_name);
        else ksnprintf(new_full, sizeof(new_full), "%s/%s", v->root, new_name);
    }

    if (vfs_rename(old_full, new_full) < 0) return false;
    if (out_full_path && cap > 0) {
        ksnprintf(out_full_path, (uint32_t)cap, "%s", new_full);
    }
    return writer_vault_scan(v, v->root);
}

bool writer_vault_delete(writer_vault_t *v, int entry_idx) {
    if (!v || !v->active || entry_idx < 0 || (uint32_t)entry_idx >= v->entry_count) return false;
    char full[512];
    writer_vault_full_path(v, entry_idx, full, sizeof(full));
    int rc = v->entries[entry_idx].is_dir ? vfs_rmdir(full) : vfs_remove(full);
    if (rc < 0) return false;
    return writer_vault_scan(v, v->root);
}
