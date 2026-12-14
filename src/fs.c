/* SlopFS, Linux edition: the same little API the slop code always used
 * (fs_lookup gives you a node with the whole file in ->data), now backed by
 * the real Linux filesystem. Nodes are cached by path and reloaded when the
 * file changes underneath us. */
#include "fs.h"
#include "lib.h"
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <dirent.h>
#include <errno.h>

char fs_cwd[FS_PATH] = "/";
static fs_node **cache;
static int ncache, capcache;
static char empty[1];
#define FS_FILE_MAX (32u << 20)

void fs_init(void) {
    if (!getcwd(fs_cwd, sizeof fs_cwd)) kstrlcpy(fs_cwd, "/", FS_PATH);
}
int fs_chdir(const char *abs) {
    if (chdir(abs)) return -1;
    kstrlcpy(fs_cwd, abs, FS_PATH);
    return 0;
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
static fs_node *node_for(const char *abs) {
    for (int i = 0; i < ncache; i++) if (!strcmp(cache[i]->path, abs)) return cache[i];
    if (strlen(abs) >= FS_PATH) return 0;
    if (ncache == capcache) {
        int nc = capcache ? capcache * 2 : 256;
        fs_node **c = krealloc(cache, (size_t)nc * sizeof *c);
        if (!c) return 0;
        cache = c; capcache = nc;
    }
    fs_node *n = kcalloc(sizeof *n);
    if (!n) return 0;
    kstrlcpy(n->path, abs, FS_PATH);
    n->data = empty;
    cache[ncache++] = n;
    return n;
}
static void drop_data(fs_node *n) {
    if (n->data && n->data != empty) kfree(n->data);
    n->data = empty; n->cap = 0; n->loaded = 0;
}
/* refresh a node's metadata from stat(); 0 if the path exists */
static fs_node *stat_node(const char *abs, struct stat *st) {
    if (stat(abs, st)) {
        for (int i = 0; i < ncache; i++) if (!strcmp(cache[i]->path, abs)) { cache[i]->used = 0; drop_data(cache[i]); }
        return 0;
    }
    fs_node *n = node_for(abs);
    if (!n) return 0;
    int changed = !n->used || n->mtime != (int64_t)st->st_mtim.tv_sec * 1000000000 + st->st_mtim.tv_nsec
                  || n->size != (size_t)st->st_size || n->ino != (uint32_t)st->st_ino;
    n->used = 1;
    n->dir = S_ISDIR(st->st_mode);
    n->mode = st->st_mode;
    if (changed) drop_data(n);
    n->mtime = (int64_t)st->st_mtim.tv_sec * 1000000000 + st->st_mtim.tv_nsec;
    n->ino = (uint32_t)st->st_ino;
    n->size = S_ISREG(st->st_mode) ? (size_t)st->st_size : 0;
    return n;
}
fs_node *fs_lookup(const char *abs) {
    struct stat st;
    fs_node *n = stat_node(abs, &st);
    if (!n || n->dir || n->loaded || !S_ISREG(st.st_mode)) return n;
    if (n->size > FS_FILE_MAX) return n;          /* too big to slurp: metadata only */
    int fd = open(abs, O_RDONLY);
    if (fd < 0) return n;
    /* read to EOF: /proc and /sys files say they're 0 bytes long */
    size_t cap = n->size ? n->size + 1 : 4096, got = 0;
    char *d = kmalloc(cap + 1);
    while (d) {
        if (got == cap) {
            if (cap >= FS_FILE_MAX) break;
            char *nd = krealloc(d, cap * 2 + 1);
            if (!nd) break;
            d = nd; cap *= 2;
        }
        ssize_t r = read(fd, d + got, cap - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (!d) return n;
    d[got] = 0;
    n->data = d; n->size = got; n->cap = cap + 1;
    n->loaded = S_ISREG(st.st_mode) && st.st_size > 0;   /* virtual files: read fresh every time */
    if (!n->loaded) n->mtime = -1;
    return n;
}
static int parent_is_dir(const char *abs) {
    char p[FS_PATH];
    fs_parent(abs, p);
    struct stat st;
    return !stat(p, &st) && S_ISDIR(st.st_mode);
}
int fs_mkdir(const char *abs) {
    if (!parent_is_dir(abs)) return -1;
    if (mkdir(abs, 0755) && errno != EEXIST) return -1;
    struct stat st;
    return !stat(abs, &st) && S_ISDIR(st.st_mode) ? 0 : -1;
}
int fs_mkdir_p(const char *abs) {
    char p[FS_PATH];
    kstrlcpy(p, abs, FS_PATH);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    return fs_mkdir(p);
}
static int put(const char *abs, int flags, size_t off, const void *data, size_t len) {
    if (!parent_is_dir(abs)) return -1;
    int fd = open(abs, O_WRONLY | O_CREAT | flags, 0644);
    if (fd < 0) return -1;
    if (off && lseek(fd, (off_t)off, SEEK_SET) < 0) { close(fd); return -1; }
    const char *p = data;
    while (len) {
        ssize_t w = write(fd, p, len);
        if (w <= 0) { close(fd); return -1; }
        p += w; len -= (size_t)w;
    }
    return close(fd);
}
fs_node *fs_write(const char *abs, const void *data, size_t n) {
    if (put(abs, O_TRUNC, 0, data, n)) return 0;
    return fs_lookup(abs);
}
int fs_append(const char *abs, const void *data, size_t n) { return put(abs, O_APPEND, 0, data, n); }
int fs_write_at(const char *abs, size_t off, const void *data, size_t n) { return put(abs, 0, off, data, n); }
int fs_rename(const char *from, const char *to) {
    if (!rename(from, to)) return 0;
    switch (errno) {
    case ENOENT: return -1;
    case EISDIR: case ENOTDIR: return -2;
    case ENOTEMPTY: case EEXIST: return -3;
    case EINVAL: return -4;
    }
    return -1;
}
int fs_remove(const char *abs) {
    if (!strcmp(abs, "/")) return -3;
    struct stat st;
    if (lstat(abs, &st)) return -1;
    if (S_ISDIR(st.st_mode) ? rmdir(abs) : unlink(abs)) return errno == ENOTEMPTY || errno == EEXIST ? -2 : -1;
    return 0;
}
int fs_list(const char *dir, fs_node **out, int max) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while (n < max && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[FS_PATH];
        if (ksnprintf(p, sizeof p, "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", e->d_name) >= (int)sizeof p - 1) continue;
        struct stat st;
        fs_node *x = stat_node(p, &st);
        if (!x) {                                  /* a dangling symlink: still list it */
            x = node_for(p);
            if (!x) continue;
            x->used = 1; x->dir = 0; x->size = 0; x->mode = 0;
        }
        int j = n++;
        while (j > 0 && strcmp(out[j - 1]->path, x->path) > 0) { out[j] = out[j - 1]; j--; }
        out[j] = x;
    }
    closedir(d);
    return n;
}
void fs_stats(int *count, size_t *bytes) {
    struct statvfs v;
    if (statvfs("/", &v)) { *count = 0; *bytes = 0; return; }
    *count = (int)(v.f_files - v.f_ffree);
    *bytes = (size_t)((uint64_t)(v.f_blocks - v.f_bfree) * v.f_frsize);
}
