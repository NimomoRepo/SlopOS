/* SlopFS: a flat table of absolute paths living entirely in RAM. */
#include "fs.h"
#include "lib.h"

static fs_node nodes[FS_MAX];
char fs_cwd[FS_PATH] = "/";

void fs_init(void) {
    memset(nodes, 0, sizeof nodes);
    nodes[0].used = nodes[0].dir = 1;
    kstrlcpy(nodes[0].path, "/", FS_PATH);
}

int fs_resolve(const char *in, char *out) {
    char tmp[FS_PATH * 2 + 2];
    if (in[0] == '/') kstrlcpy(tmp, in, sizeof tmp);
    else ksnprintf(tmp, sizeof tmp, "%s/%s", fs_cwd, in);
    char *comp[64];
    int n = 0;
    char *p = tmp;
    while (*p) {
        while (*p == '/') *p++ = 0;
        if (!*p) break;
        char *s = p;
        while (*p && *p != '/') p++;
        if (*p) *p++ = 0;
        if (!strcmp(s, ".")) continue;
        if (!strcmp(s, "..")) { if (n) n--; continue; }
        if (n == 64) return -1;
        comp[n++] = s;
    }
    if (!n) { kstrlcpy(out, "/", FS_PATH); return 0; }
    size_t len = 0;
    for (int i = 0; i < n; i++) {
        size_t l = strlen(comp[i]);
        if (len + 1 + l >= FS_PATH) return -1;
        out[len++] = '/';
        memcpy(out + len, comp[i], l);
        len += l;
    }
    out[len] = 0;
    return 0;
}

fs_node *fs_lookup(const char *abs) {
    for (int i = 0; i < FS_MAX; i++)
        if (nodes[i].used && !strcmp(nodes[i].path, abs)) return &nodes[i];
    return 0;
}
const char *fs_basename(const char *abs) {
    const char *s = abs, *b = abs;
    for (; *s; s++) if (*s == '/' && s[1]) b = s + 1;
    return b;
}
void fs_parent(const char *abs, char *out) {
    kstrlcpy(out, abs, FS_PATH);
    char *last = 0;
    for (char *s = out; *s; s++) if (*s == '/') last = s;
    if (!last || last == out) kstrlcpy(out, "/", FS_PATH);
    else *last = 0;
}
static fs_node *alloc_node(const char *abs) {
    if (strlen(abs) >= FS_PATH) return 0;
    for (int i = 0; i < FS_MAX; i++) if (!nodes[i].used) {
        memset(&nodes[i], 0, sizeof nodes[i]);
        nodes[i].used = 1;
        kstrlcpy(nodes[i].path, abs, FS_PATH);
        return &nodes[i];
    }
    return 0;
}
static int parent_is_dir(const char *abs) {
    char par[FS_PATH];
    fs_parent(abs, par);
    fs_node *p = fs_lookup(par);
    return p && p->dir;
}
int fs_mkdir(const char *abs) {
    fs_node *n = fs_lookup(abs);
    if (n) return n->dir ? 0 : -1;
    if (!parent_is_dir(abs)) return -1;
    n = alloc_node(abs);
    if (!n) return -1;
    n->dir = 1;
    return 0;
}
int fs_mkdir_p(const char *abs) {
    char buf[FS_PATH];
    kstrlcpy(buf, abs, FS_PATH);
    for (char *s = buf + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        if (fs_mkdir(buf)) return -1;
        *s = '/';
    }
    return fs_mkdir(buf);
}
fs_node *fs_write(const char *abs, const void *data, size_t len) {
    fs_node *n = fs_lookup(abs);
    if (n && n->dir) return 0;
    if (!n) {
        if (!parent_is_dir(abs)) return 0;
        n = alloc_node(abs);
        if (!n) return 0;
    }
    char *buf = kmalloc(len + 1);
    if (!buf) { if (!n->data) n->used = 0; return 0; }
    memcpy(buf, data, len);
    buf[len] = 0;
    kfree(n->data);
    n->data = buf;
    n->size = len;
    n->cap = len + 1;
    return n;
}
int fs_append(const char *abs, const void *data, size_t len) {
    fs_node *n = fs_lookup(abs);
    if (!n) return fs_write(abs, data, len) ? 0 : -1;
    if (n->dir) return -1;
    if (n->size + len + 1 > n->cap) {           /* grow geometrically: Linux programs append in small chunks */
        size_t cap = n->cap < 64 ? 64 : n->cap;
        while (cap < n->size + len + 1) cap *= 2;
        char *buf = krealloc(n->data, cap);
        if (!buf) return -1;
        n->data = buf;
        n->cap = cap;
    }
    memcpy(n->data + n->size, data, len);
    n->size += len;
    n->data[n->size] = 0;
    return 0;
}
int fs_write_at(const char *abs, size_t off, const void *data, size_t len) {
    fs_node *n = fs_lookup(abs);
    if (!n || n->dir) return -1;
    if (off > n->size) {                        /* a hole: fill with zeros */
        size_t gap = off - n->size;
        char *z = kcalloc(gap + 1);
        if (!z) return -1;
        int r = fs_append(abs, z, gap);
        kfree(z);
        if (r) return -1;
    }
    size_t inside = n->size - off;              /* bytes that overwrite existing content */
    if (inside > len) inside = len;
    memcpy(n->data + off, data, inside);
    if (len > inside) return fs_append(abs, (const char *)data + inside, len - inside);
    return 0;
}
int fs_rename(const char *from, const char *to) {
    fs_node *n = fs_lookup(from);
    if (!n) return -1;
    if (n == &nodes[0]) return -4;
    if (!strcmp(from, to)) return 0;
    size_t fl = strlen(from);
    if (!strncmp(to, from, fl) && to[fl] == '/') return -4;
    char par[FS_PATH];
    fs_parent(to, par);
    fs_node *pn = fs_lookup(par);
    if (!pn || !pn->dir) return -1;
    fs_node *t = fs_lookup(to);
    if (t) {
        if (n->dir && !t->dir) return -2;
        if (!n->dir && t->dir) return -2;
        if (fs_remove(to) == -2) return -3;
    }
    size_t tl = strlen(to);
    for (int i = 0; i < FS_MAX; i++) {
        if (!nodes[i].used) continue;
        char *p = nodes[i].path;
        if (!strcmp(p, from)) kstrlcpy(p, to, FS_PATH);
        else if (n->dir && !strncmp(p, from, fl) && p[fl] == '/') {
            char tmp[FS_PATH];
            if (tl + strlen(p + fl) >= FS_PATH) continue;
            ksnprintf(tmp, sizeof tmp, "%s%s", to, p + fl);
            kstrlcpy(p, tmp, FS_PATH);
        }
    }
    return 0;
}
static int is_child(const char *dir, const char *path) {
    size_t l = strlen(dir);
    if (!strcmp(dir, "/")) l = 0;
    if (strncmp(dir, path, l) || path[l] != '/' || !path[l + 1]) return 0;
    return strchr(path + l + 1, '/') == 0;
}
int fs_remove(const char *abs) {
    fs_node *n = fs_lookup(abs);
    if (!n) return -1;
    if (n == &nodes[0]) return -3;
    if (n->dir)
        for (int i = 0; i < FS_MAX; i++)
            if (nodes[i].used && is_child(abs, nodes[i].path)) return -2;
    kfree(n->data);
    memset(n, 0, sizeof *n);
    return 0;
}
int fs_list(const char *dir, fs_node **out, int max) {
    int n = 0;
    for (int i = 0; i < FS_MAX && n < max; i++)
        if (nodes[i].used && is_child(dir, nodes[i].path)) {
            fs_node *x = &nodes[i];
            int j = n++;
            while (j > 0 && strcmp(out[j - 1]->path, x->path) > 0) { out[j] = out[j - 1]; j--; }
            out[j] = x;
        }
    return n;
}
static size_t octal(const uint8_t *s, int n) {
    size_t v = 0;
    for (int i = 0; i < n && s[i]; i++) {
        if (s[i] == ' ') continue;
        if (s[i] < '0' || s[i] > '7') break;
        v = v * 8 + (s[i] - '0');
    }
    return v;
}
int fs_load_tar(const uint8_t *p, size_t len) {
    size_t off = 0;
    int files = 0;
    while (off + 512 <= len) {
        const uint8_t *h = p + off;
        if (!h[0]) break;
        char name[256], abs[FS_PATH];
        char nm[101], pre[156];
        memcpy(nm, h, 100); nm[100] = 0;
        memcpy(pre, h + 345, 155); pre[155] = 0;
        if (pre[0] && !memcmp(h + 257, "ustar", 5)) ksnprintf(name, sizeof name, "%s/%s", pre, nm);
        else kstrlcpy(name, nm, sizeof name);
        size_t size = octal(h + 124, 12);
        char type = (char)h[156];
        off += 512;
        if (off + size > len) break;
        if (!fs_resolve(name, abs) && strcmp(abs, "/")) {
            /* fs_resolve is relative to fs_cwd, which is "/" at boot */
            if (type == '5') fs_mkdir_p(abs);
            else if (type == '0' || type == 0) {
                char par[FS_PATH];
                fs_parent(abs, par);
                fs_mkdir_p(par);
                if (fs_write(abs, p + off, size)) files++;
            }
        }
        off += (size + 511) & ~(size_t)511;
    }
    return files;
}
void fs_stats(int *count, size_t *bytes) {
    int c = 0; size_t b = 0;
    for (int i = 0; i < FS_MAX; i++) if (nodes[i].used) { c++; b += nodes[i].size; }
    *count = c; *bytes = b;
}
