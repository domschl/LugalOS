/* drivers/ui_fs.c — Shared UI Path & ASCII Case-Folding Helpers
 *
 * Freestanding C, zero FPU, zero writable statics.
 */

#include "drivers/ui_fs.h"

#include <string.h>

int ui_ci_strcmp(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        char ca = ui_ascii_lower(*a);
        char cb = ui_ascii_lower(*b);
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
        a++;
        b++;
    }
    return (int)(unsigned char)ui_ascii_lower(*a) - (int)(unsigned char)ui_ascii_lower(*b);
}

bool ui_ci_ends_with_n(const char *name, const char *ext, size_t ext_len) {
    if (!name || !ext) return false;
    size_t nlen = strlen(name);
    if (nlen < ext_len) return false;
    const char *tail = name + nlen - ext_len;
    for (size_t i = 0; i < ext_len; i++) {
        if (ui_ascii_lower(tail[i]) != ui_ascii_lower(ext[i])) return false;
    }
    return true;
}

bool ui_ci_ends_with(const char *name, const char *ext) {
    return ext ? ui_ci_ends_with_n(name, ext, strlen(ext)) : false;
}

bool ui_ci_contains(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return true;
    if (!hay) return false;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && ui_ascii_lower(p[i]) == ui_ascii_lower(needle[i])) {
            i++;
        }
        if (i == nl) return true;
    }
    return false;
}

bool ui_ext_matches_filter(const char *name, const char *filter) {
    if (!filter || !filter[0]) return true;
    if (!name) return false;
    const char *p = filter;
    while (*p) {
        while (*p == ';') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != ';') e++;
        if (ui_ci_ends_with_n(name, p, (size_t)(e - p))) return true;
        p = e;
    }
    return false;
}

const char *ui_path_last_slash(const char *s) {
    const char *last = NULL;
    for (; s && *s; s++) {
        if (*s == '/') last = s;
    }
    return last;
}

const char *ui_path_basename(const char *path) {
    if (!path) return "";
    const char *b = path;
    for (const char *p = path; *p; p++) {
        if (*p == '/' && p[1]) b = p + 1;
    }
    return b;
}

void ui_path_strip_trailing_slashes(char *path) {
    if (!path) return;
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') {
        path[--n] = '\0';
    }
}

bool ui_path_join(char *out, size_t cap, const char *dir, const char *name) {
    if (!out || cap == 0) return false;
    if (!name) name = "";
    size_t nl = strlen(name);
    if (!dir || !dir[0] || (dir[0] == '.' && dir[1] == '\0')) {
        size_t copy = (nl < cap - 1) ? nl : (cap - 1);
        memcpy(out, name, copy);
        out[copy] = '\0';
        return nl < cap;
    }
    size_t dl = strlen(dir);
    size_t need_sep = (dir[dl - 1] != '/') ? 1u : 0u;
    size_t pos = 0;
    size_t dcopy = (dl < cap - 1) ? dl : (cap - 1);
    memcpy(out, dir, dcopy);
    pos += dcopy;
    if (need_sep && pos < cap - 1) {
        out[pos++] = '/';
    }
    size_t rem = cap - 1 - pos;
    size_t ncopy = (nl < rem) ? nl : rem;
    memcpy(out + pos, name, ncopy);
    out[pos + ncopy] = '\0';
    return (dl + need_sep + nl) < cap;
}

void ui_path_parent(const char *dir, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!dir) dir = "";
    size_t dl = strlen(dir);
    size_t copy = (dl < cap - 1) ? dl : (cap - 1);
    if (out != dir) memmove(out, dir, copy);
    out[copy] = '\0';
    ui_path_strip_trailing_slashes(out);
    char *sl = (char *)ui_path_last_slash(out);
    if (!sl) {
        if (cap >= 2) {
            out[0] = '.';
            out[1] = '\0';
        } else {
            out[0] = '\0';
        }
    } else if (sl == out) {
        out[1] = '\0';
    } else {
        *sl = '\0';
    }
}
