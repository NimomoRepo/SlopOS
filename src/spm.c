/* spm 2: the Slop Package Manager. Source-based, Portage-style, and then some.
 *
 * Every package is built from its port (a SLOPBUILD + SlopScript sources) at
 * install time. On top of that:
 *   - categories (fun/slopsay), versioned dependencies (libascii>=1.0)
 *   - USE flags: per port (use=+color yell), global (make.slop), per package
 *     (package.use, or `spm use slopsay +yell`), on the command line (--use=)
 *     and in the environment ($USE). They switch sources and dependencies on
 *     and off (yell?( yell.slop )) and reach the program as USE_<flag>.
 *   - a resolver that prints the merge list first: -p (pretend), -a (ask)
 *   - a world set, `spm update` (versions, changed USE, changed sources, and
 *     relinking what was linked against a library that changed) and
 *     `spm depclean`
 *   - Manifests: every port's files are checksummed and verified before a build
 *   - slopcache: every build is kept as a binary package and reused when
 *     nothing that went into it changed
 *   - history with merge times (and estimates), tree, why, verify, sync, news
 */
#include "spm.h"
#include "lib.h"
#include "console.h"
#include "fs.h"
#include "slopscript.h"
#include "timer.h"
#include "paths.h"
#include "shell.h"
#include <stdarg.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/utsname.h>

#define SPM_VERSION "2.0"
#define SPM_SLOPC_VERSION "0.5"
#define REPO "slopports"
#define MAXPKG 128
#define MAXML 128
#define MAXFLAGS 8

typedef struct {
    char name[32], version[16], type[8], cat[24], desc[96], depends[600], sources[300], author[48], msg[160];
    char dir[FS_PATH];
    int own;                         /* not from the ports tree: spm new / spm build <dir> */
    int nflags;
    char flag[MAXFLAGS][16], fdesc[MAXFLAGS][64];
    uint8_t fdef[MAXFLAGS];
} port;

typedef struct {
    char version[16], type[8], cat[24], depends[600], use[96], file[FS_PATH], port[FS_PATH];
    char srchash[20], filehash[20], libs[200];
} rec;

/* ---------- options ---------- */
static int o_fast, o_pretend, o_ask, o_oneshot, o_verbose, o_nocache;
static char o_use[128];

/* ---------- output: Portage colours, slop content ---------- */
enum { C_GREEN = 0x0A, C_DGREEN = 0x02, C_CYAN = 0x0B, C_RED = 0x0C, C_BLUE = 0x09, C_YELLOW = 0x0E,
       C_WHITE = 0x0F, C_GREY = 0x08, C_MAG = 0x0D };
static void colored(uint8_t c, const char *s) { uint8_t o = console_get_color(); console_set_color(c); kputs(s); console_set_color(o); }
static void vline(uint8_t c, const char *pre, const char *fmt, va_list ap) {
    char buf[600];
    kvsnprintf(buf, sizeof buf, fmt, ap);
    colored(c, pre);
    kputs(buf);
    kputc('\n');
}
#define VLINE(c, pre) { va_list ap; va_start(ap, fmt); vline(c, pre, fmt, ap); va_end(ap); }
static void emsg(const char *fmt, ...) VLINE(C_GREEN, ">>> ")
static void einfo(const char *fmt, ...) VLINE(C_GREEN, " * ")
static void ewarn(const char *fmt, ...) VLINE(C_YELLOW, " * ")
static void eerror(const char *fmt, ...) VLINE(C_RED, " * ")
static void fail(const char *fmt, ...) VLINE(C_RED, "spm: error: ")
static void nap(uint32_t ms) { if (!o_fast) timer_sleep(ms); }
static void ok_tag(int good) {
    colored(C_BLUE, " [ "); colored(good ? C_GREEN : C_RED, good ? "ok" : "!!"); colored(C_BLUE, " ]\n");
}

/* ---------- small helpers ---------- */
static int valid_name(const char *s) {
    if (!*s || strlen(s) >= 32) return 0;
    for (; *s; s++) if (!(kisalpha(*s) || kisdigit(*s) || *s == '-')) return 0;
    return 1;
}
/* iterate words separated by spaces or commas */
static const char *word(const char *s, char *out, size_t n) {
    while (*s == ' ' || *s == ',' || *s == '\t') s++;
    if (!*s) return 0;
    size_t i = 0;
    while (*s && *s != ' ' && *s != ',' && *s != '\t') { if (i + 1 < n) out[i++] = *s; s++; }
    out[i] = 0;
    return s;
}
static void path2(char *out, const char *a, const char *b) { ksnprintf(out, FS_PATH, "%s/%s", a, b); }
static void append(char *dst, size_t n, const char *s) {
    size_t l = strlen(dst);
    if (l && l + 1 < n && dst[l - 1] != ' ') { dst[l++] = ' '; dst[l] = 0; }
    kstrlcpy(dst + l, s, n - l);
}
static int has_word(const char *list, const char *w) {
    char x[64];
    for (const char *s = list; (s = word(s, x, sizeof x));) if (!strcmp(x, w)) return 1;
    return 0;
}

#define FNV0 0xcbf29ce484222325ULL
static uint64_t fnv(uint64_t h, const void *d, size_t n) {
    const uint8_t *p = d;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001b3ULL; }
    return h;
}
static void hex64(uint64_t h, char *out) { ksnprintf(out, 17, "%08x%08x", (uint32_t)(h >> 32), (uint32_t)h); }
static int file_hash(const char *path, char *out) {
    fs_node *f = fs_lookup(path);
    if (!f || f->dir) { out[0] = 0; return -1; }
    hex64(fnv(FNV0, f->data, f->size), out);
    return 0;
}

/* versions: 1.10 > 1.9, 2.0 > 2.0_rc1 */
static int vercmp(const char *a, const char *b) {
    while (*a || *b) {
        if (kisdigit(*a) && kisdigit(*b)) {
            uint32_t x = 0, y = 0;
            while (kisdigit(*a)) x = x * 10 + (uint32_t)(*a++ - '0');
            while (kisdigit(*b)) y = y * 10 + (uint32_t)(*b++ - '0');
            if (x != y) return x < y ? -1 : 1;
            continue;
        }
        if (*a == '_' && !*b) return -1;
        if (*b == '_' && !*a) return 1;
        if (*a != *b) return (uint8_t)*a < (uint8_t)*b ? -1 : 1;
        a++; b++;
    }
    return 0;
}
typedef struct { char name[32], op[3], ver[16]; } atom;
static int parse_atom(const char *s, atom *a) {
    memset(a, 0, sizeof *a);
    const char *sl = strchr(s, '/');
    if (sl) s = sl + 1;
    size_t i = 0;
    while (s[i] && s[i] != '<' && s[i] != '>' && s[i] != '=') i++;
    if (!i || i >= sizeof a->name) return -1;
    memcpy(a->name, s, i);
    a->name[i] = 0;
    s += i;
    size_t k = 0;
    while ((*s == '<' || *s == '>' || *s == '=') && k < 2) a->op[k++] = *s++;
    kstrlcpy(a->ver, s, sizeof a->ver);
    if (a->op[0] && !a->ver[0]) return -1;
    return valid_name(a->name) ? 0 : -1;
}
static int satisfies(const char *ver, const atom *a) {
    if (!a->op[0]) return 1;
    int c = vercmp(ver, a->ver);
    if (!strcmp(a->op, ">=")) return c >= 0;
    if (!strcmp(a->op, "<=")) return c <= 0;
    if (!strcmp(a->op, ">")) return c > 0;
    if (!strcmp(a->op, "<")) return c < 0;
    return c == 0;
}

/* ---------- ports ---------- */
static int flag_index(const port *p, const char *f) {
    for (int i = 0; i < p->nflags; i++) if (!strcmp(p->flag[i], f)) return i;
    return -1;
}
static int valid_flag(const char *f) {
    if (!*f || strlen(f) >= 16) return 0;
    for (; *f; f++) if (!((*f >= 'a' && *f <= 'z') || kisdigit(*f) || *f == '-')) return 0;
    return 1;
}
/* Parse key=value lines into a port. Returns 0 on success. */
static int parse_port(const char *dir, port *p, int quiet) {
    char path[FS_PATH];
    memset(p, 0, sizeof *p);
    kstrlcpy(p->dir, dir, FS_PATH);
    kstrlcpy(p->type, "bin", sizeof p->type);
    path2(path, dir, "SLOPBUILD");
    fs_node *f = fs_lookup(path);
    if (!f || f->dir) { if (!quiet) fail("no SLOPBUILD in %s", dir); return -1; }
    char use[128] = "", descs[MAXFLAGS][96];
    int ndesc = 0;
    const char *s = f->data;
    while (*s) {
        const char *ls = s;
        while (*s && *s != '\n') s++;
        size_t n = (size_t)(s - ls);
        if (*s) s++;
        if (!n || ls[0] == '#') continue;
        const char *eq = memchr(ls, '=', n);
        if (!eq) continue;
        char key[24], valb[640];
        size_t kl = (size_t)(eq - ls), vl = n - kl - 1;
        if (kl >= sizeof key) continue;
        memcpy(key, ls, kl); key[kl] = 0;
        if (vl >= sizeof valb) vl = sizeof valb - 1;
        memcpy(valb, eq + 1, vl); valb[vl] = 0;
        if (!strcmp(key, "name")) kstrlcpy(p->name, valb, sizeof p->name);
        else if (!strcmp(key, "version")) kstrlcpy(p->version, valb, sizeof p->version);
        else if (!strcmp(key, "type")) kstrlcpy(p->type, valb, sizeof p->type);
        else if (!strcmp(key, "category")) kstrlcpy(p->cat, valb, sizeof p->cat);
        else if (!strcmp(key, "description")) kstrlcpy(p->desc, valb, sizeof p->desc);
        else if (!strcmp(key, "depends")) kstrlcpy(p->depends, valb, sizeof p->depends);
        else if (!strcmp(key, "sources")) kstrlcpy(p->sources, valb, sizeof p->sources);
        else if (!strcmp(key, "author")) kstrlcpy(p->author, valb, sizeof p->author);
        else if (!strcmp(key, "message")) kstrlcpy(p->msg, valb, sizeof p->msg);
        else if (!strcmp(key, "use")) kstrlcpy(use, valb, sizeof use);
        else if (!strncmp(key, "use.", 4)) {
            /* descriptions can come before or after use=; keep them by name for now */
            if (ndesc < MAXFLAGS) ksnprintf(descs[ndesc++], sizeof descs[0], "%s=%s", key + 4, valb);
        }
    }
    /* flags, and their descriptions matched up by name */
    char w[24];
    for (const char *u = use; (u = word(u, w, sizeof w));) {
        int on = w[0] == '+';
        const char *nm = w + (on || w[0] == '-');
        if (!valid_flag(nm)) { if (!quiet) fail("%s: bad USE flag '%s' (lowercase letters, digits, '-')", p->name, nm); return -1; }
        if (p->nflags == MAXFLAGS) { if (!quiet) fail("%s: more than %d USE flags", p->name, MAXFLAGS); return -1; }
        kstrlcpy(p->flag[p->nflags], nm, 16);
        p->fdef[p->nflags] = (uint8_t)on;
        size_t nl = strlen(nm);
        for (int i = 0; i < ndesc; i++)
            if (!strncmp(descs[i], nm, nl) && descs[i][nl] == '=') kstrlcpy(p->fdesc[p->nflags], descs[i] + nl + 1, sizeof p->fdesc[0]);
        p->nflags++;
    }
    if (!valid_name(p->name)) { if (!quiet) fail("%s/SLOPBUILD: missing or invalid name", dir); return -1; }
    if (strcmp(p->type, "bin") && strcmp(p->type, "lib") && strcmp(p->type, "meta")) { if (!quiet) fail("%s: type must be bin, lib or meta", p->name); return -1; }
    if (!p->sources[0] && strcmp(p->type, "meta")) { if (!quiet) fail("%s: no sources listed", p->name); return -1; }
    if (!p->version[0]) kstrlcpy(p->version, "0.0", sizeof p->version);
    char parent[FS_PATH];
    fs_parent(dir, parent);
    p->own = strcmp(parent, p_ports) != 0;
    if (!p->cat[0]) kstrlcpy(p->cat, p->own ? "local" : "misc", sizeof p->cat);
    return 0;
}
static int find_port(const char *name, port *p) {
    char dir[FS_PATH];
    if (!valid_name(name)) return -1;
    path2(dir, p_ports, name);
    return parse_port(dir, p, 1);
}
static int read_rec(const char *name, rec *r);
/* the port a package came from: the ports tree, or wherever it was built from */
static int find_port_any(const char *name, port *p) {
    if (!find_port(name, p)) return 0;
    rec r;
    if (!read_rec(name, &r) && r.port[0] && !parse_port(r.port, p, 1) && !strcmp(p->name, name)) return 0;
    return -1;
}
static const char *repo_of(const port *p) { return p->own ? "local" : REPO; }

/* edit distance, for "did you mean" */
static int lev(const char *a, const char *b) {
    int la = (int)strlen(a), lb = (int)strlen(b), d[33];
    if (la > 31 || lb > 31) return 99;
    for (int j = 0; j <= lb; j++) d[j] = j;
    for (int i = 1; i <= la; i++) {
        int prev = d[0];
        d[0] = i;
        for (int j = 1; j <= lb; j++) {
            int t = d[j], c = prev + (a[i - 1] != b[j - 1]);
            if (d[j] + 1 < c) c = d[j] + 1;
            if (d[j - 1] + 1 < c) c = d[j - 1] + 1;
            d[j] = c; prev = t;
        }
    }
    return d[lb];
}
static void no_such(const char *name) {
    fs_node *items[MAXPKG];
    int n = fs_list(p_ports, items, MAXPKG), best = 3;
    char sugg[32] = "";
    for (int i = 0; i < n; i++) {
        if (!items[i]->dir) continue;
        int d = lev(name, fs_basename(items[i]->path));
        if (d < best) { best = d; kstrlcpy(sugg, fs_basename(items[i]->path), sizeof sugg); }
    }
    if (sugg[0]) fail("no such port: %s. did you mean '%s'?", name, sugg);
    else fail("no such port: %s (see 'spm list')", name);
}
static int lookup_target(const char *arg, port *p) {
    atom a;
    if (parse_atom(arg, &a) || find_port(a.name, p)) { no_such(parse_atom(arg, &a) ? arg : a.name); return -1; }
    if (!satisfies(p->version, &a)) { fail("%s: the ports tree has %s-%s, which isn't %s%s", arg, p->name, p->version, a.op, a.ver); return -1; }
    return 0;
}

/* ---------- state: config, the installed database, world ---------- */
static char g_use[256], g_opts[64], g_features[128];
static char pkguse_buf[2048];

static void strip_quotes(char *v) {
    size_t l = strlen(v);
    if (l >= 2 && (v[0] == '"' || v[0] == '\'') && v[l - 1] == v[0]) { memmove(v, v + 1, l - 2); v[l - 2] = 0; }
}
static void load_config(void) {
    char path[FS_PATH];
    long np = sysconf(_SC_NPROCESSORS_ONLN);
    ksnprintf(g_opts, sizeof g_opts, "-j%d", (int)(np > 0 ? np : 1));
    kstrlcpy(g_features, "slopcache manifest relink news", sizeof g_features);
    g_use[0] = 0;
    path2(path, p_conf, "make.slop");
    fs_node *f = fs_lookup(path);
    if (f && !f->dir) {
        for (const char *s = f->data; *s;) {
            const char *ls = s;
            while (*s && *s != '\n') s++;
            size_t n = (size_t)(s - ls);
            if (*s) s++;
            while (n && (*ls == ' ' || *ls == '\t')) { ls++; n--; }
            if (!n || *ls == '#') continue;
            const char *eq = memchr(ls, '=', n);
            if (!eq) continue;
            char key[24], v[256];
            size_t kl = (size_t)(eq - ls), vl = n - kl - 1;
            if (kl >= sizeof key) continue;
            memcpy(key, ls, kl); key[kl] = 0;
            if (vl >= sizeof v) vl = sizeof v - 1;
            memcpy(v, eq + 1, vl); v[vl] = 0;
            strip_quotes(v);
            if (!strcmp(key, "USE")) kstrlcpy(g_use, v, sizeof g_use);
            else if (!strcmp(key, "SLOPOPTS")) kstrlcpy(g_opts, v, sizeof g_opts);
            else if (!strcmp(key, "FEATURES")) {
                char w[32];
                for (const char *x = v; (x = word(x, w, sizeof w));) {
                    if (w[0] == '-') {
                        /* drop it from the defaults */
                        char nf[128] = "", y[32];
                        for (const char *z = g_features; (z = word(z, y, sizeof y));) if (strcmp(y, w + 1)) append(nf, sizeof nf, y);
                        kstrlcpy(g_features, nf, sizeof g_features);
                    } else if (!has_word(g_features, w)) append(g_features, sizeof g_features, w);
                }
            }
        }
    }
    pkguse_buf[0] = 0;
    path2(path, p_conf, "package.use");
    f = fs_lookup(path);
    if (f && !f->dir) kstrlcpy(pkguse_buf, f->data, sizeof pkguse_buf);
}
static int feature(const char *w) { return has_word(g_features, w); }
/* the package.use line for a package: "slopsay +yell -color" -> "+yell -color" */
static void package_use(const char *name, char *out, size_t n) {
    out[0] = 0;
    for (const char *s = pkguse_buf; *s;) {
        const char *ls = s;
        while (*s && *s != '\n') s++;
        char line[256];
        size_t l = (size_t)(s - ls);
        if (*s) s++;
        if (l >= sizeof line) l = sizeof line - 1;
        memcpy(line, ls, l); line[l] = 0;
        char w[64];
        const char *rest = word(line, w, sizeof w);
        if (!rest || w[0] == '#') continue;
        atom a;
        if (!parse_atom(w, &a) && !strcmp(a.name, name)) { while (*rest == ' ') rest++; append(out, n, rest); }
    }
}
static uint32_t use_apply(const port *p, uint32_t m, const char *list) {
    char w[24];
    for (const char *s = list; (s = word(s, w, sizeof w));) {
        int on = w[0] != '-';
        const char *f = w + (w[0] == '-' || w[0] == '+');
        if (!strcmp(f, "*")) { m = on ? (1u << p->nflags) - 1 : 0; continue; }
        int i = flag_index(p, f);
        if (i >= 0) m = on ? m | (1u << i) : m & ~(1u << i);
    }
    return m;
}
static uint32_t port_use(const port *p) {
    uint32_t m = 0;
    for (int i = 0; i < p->nflags; i++) if (p->fdef[i]) m |= 1u << i;
    char pu[256];
    m = use_apply(p, m, g_use);
    package_use(p->name, pu, sizeof pu);
    m = use_apply(p, m, pu);
    const char *env = getenv("USE");
    if (env) m = use_apply(p, m, env);
    /* --use is saved to package.use for the packages named (see cmd_install);
     * with -p nothing is saved, so show it here */
    return o_pretend ? use_apply(p, m, o_use) : m;
}
static void use_string(const port *p, uint32_t m, char *out, size_t n) {
    out[0] = 0;
    for (int i = 0; i < p->nflags; i++) {
        char w[20];
        ksnprintf(w, sizeof w, "%s%s", m >> i & 1 ? "" : "-", p->flag[i]);
        append(out, n, w);
    }
}
/* flags recorded at install time ("color -yell") -> mask; -1 if unknown */
static int64_t use_mask_of(const port *p, const char *recorded) {
    uint32_t m = 0;
    char w[24];
    for (const char *s = recorded; (s = word(s, w, sizeof w));) {
        if (w[0] == '-') continue;
        int i = flag_index(p, w);
        if (i >= 0) m |= 1u << i;
    }
    return m;
}

/* "a flag?( b c ) !flag?( d )" -> the words whose conditions hold */
static void expand(const port *p, uint32_t use, const char *s, char *out, size_t n) {
    out[0] = 0;
    while (*s) {
        while (*s == ' ' || *s == ',' || *s == '\t' || *s == ')') s++;
        if (!*s) break;
        const char *t = s;
        while (*s && *s != ' ' && *s != ',' && *s != '\t' && *s != '(' && *s != ')') s++;
        size_t tl = (size_t)(s - t);
        if (tl > 1 && t[tl - 1] == '?' && *s == '(') {
            int neg = t[0] == '!';
            char fl[24];
            size_t fl_n = tl - 1 - (size_t)neg;
            if (fl_n >= sizeof fl) fl_n = sizeof fl - 1;
            memcpy(fl, t + neg, fl_n); fl[fl_n] = 0;
            const char *in = ++s;
            int depth = 1;
            while (*s) { if (*s == '(') depth++; else if (*s == ')' && !--depth) break; s++; }
            char inner[640], sub[640];
            size_t il = (size_t)(s - in);
            if (*s) s++;
            if (il >= sizeof inner) il = sizeof inner - 1;
            memcpy(inner, in, il); inner[il] = 0;
            int i = flag_index(p, fl), on = i >= 0 && (use >> i & 1);
            if (neg) on = !on;
            if (on) { expand(p, use, inner, sub, sizeof sub); if (sub[0]) append(out, n, sub); }
        } else {
            char w[64];
            if (tl >= sizeof w) tl = sizeof w - 1;
            memcpy(w, t, tl); w[tl] = 0;
            append(out, n, w);
        }
    }
}

static void db_field(fs_node *f, const char *key, char *out, size_t n) {
    out[0] = 0;
    size_t kl = strlen(key);
    for (const char *s = f->data; *s;) {
        if (!strncmp(s, key, kl) && s[kl] == '=') {
            s += kl + 1;
            size_t i = 0;
            while (*s && *s != '\n' && i + 1 < n) out[i++] = *s++;
            out[i] = 0;
            return;
        }
        while (*s && *s != '\n') s++;
        if (*s) s++;
    }
}
static int read_rec(const char *name, rec *r) {
    char path[FS_PATH];
    memset(r, 0, sizeof *r);
    if (!valid_name(name)) return -1;
    path2(path, p_db, name);
    fs_node *f = fs_lookup(path);
    if (!f || f->dir) return -1;
    db_field(f, "version", r->version, sizeof r->version);
    db_field(f, "type", r->type, sizeof r->type);
    db_field(f, "category", r->cat, sizeof r->cat);
    db_field(f, "depends", r->depends, sizeof r->depends);
    db_field(f, "use", r->use, sizeof r->use);
    db_field(f, "file", r->file, sizeof r->file);
    db_field(f, "port", r->port, sizeof r->port);
    db_field(f, "srchash", r->srchash, sizeof r->srchash);
    db_field(f, "filehash", r->filehash, sizeof r->filehash);
    db_field(f, "libs", r->libs, sizeof r->libs);
    if (!r->cat[0]) kstrlcpy(r->cat, "misc", sizeof r->cat);
    return 0;
}
static int is_installed(const char *name) { rec r; return read_rec(name, &r) == 0; }

static char world_path[FS_PATH], log_path[FS_PATH], cache_dir[FS_PATH], news_path[FS_PATH], stamp_path[FS_PATH];
static char world_buf[4096];
static void world_load(void) {
    fs_node *f = fs_lookup(world_path);
    world_buf[0] = 0;
    if (f && !f->dir) kstrlcpy(world_buf, f->data, sizeof world_buf);
}
/* world is one name per line; call fn for each */
static int world_next(const char **s, char *out, size_t n) {
    while (**s) {
        const char *ls = *s;
        while (**s && **s != '\n') (*s)++;
        size_t l = (size_t)(*s - ls);
        if (**s) (*s)++;
        while (l && (ls[l - 1] == ' ' || ls[l - 1] == '\r')) l--;
        if (!l || l >= n || ls[0] == '#') continue;
        memcpy(out, ls, l); out[l] = 0;
        return 1;
    }
    return 0;
}
static int in_world(const char *name) {
    char w[40];
    for (const char *s = world_buf; world_next(&s, w, sizeof w);) if (!strcmp(w, name)) return 1;
    return 0;
}
static void world_save(void) { fs_write(world_path, world_buf, strlen(world_buf)); }
static void world_add(const char *name) {
    if (in_world(name)) return;
    size_t l = strlen(world_buf);
    ksnprintf(world_buf + l, sizeof world_buf - l, "%s\n", name);
    world_save();
}
static void world_del(const char *name) {
    char nb[sizeof world_buf] = "";
    size_t o = 0;
    for (const char *s = world_buf; *s;) {
        const char *ls = s;
        while (*s && *s != '\n') s++;
        size_t l = (size_t)(s - ls);
        if (*s) s++;
        if (!l || (l == strlen(name) && !strncmp(ls, name, l))) continue;
        if (o + l + 2 < sizeof nb) { memcpy(nb + o, ls, l); o += l; nb[o++] = '\n'; nb[o] = 0; }
    }
    kstrlcpy(world_buf, nb, sizeof world_buf);
    world_save();
}

static void log_event(const char *act, const char *what, uint32_t ms) {
    char line[160];
    ksnprintf(line, sizeof line, "%u|%s|%s|%u\n", (uint32_t)time(0), act, what, ms);
    fs_append(log_path, line, strlen(line));
}
/* the last time it took to merge a package, in ms; 0 if never */
static uint32_t last_merge_ms(const char *name) {
    fs_node *f = fs_lookup(log_path);
    if (!f || f->dir) return 0;
    uint32_t best = 0;
    size_t nl = strlen(name);
    for (const char *s = f->data; *s;) {
        const char *ls = s;
        while (*s && *s != '\n') s++;
        const char *p1 = memchr(ls, '|', (size_t)(s - ls));
        if (p1 && !strncmp(p1 + 1, "merge|", 6)) {
            const char *w = p1 + 7, *sl = w;
            while (sl < s && *sl != '/' && *sl != '|') sl++;
            if (sl < s && *sl == '/') w = sl + 1;
            if (!strncmp(w, name, nl) && w[nl] == '-' && kisdigit(w[nl + 1])) {
                const char *bar = w;
                while (bar < s && *bar != '|') bar++;
                uint32_t ms = 0;
                for (bar++; bar < s && kisdigit(*bar); bar++) ms = ms * 10 + (uint32_t)(*bar - '0');
                best = ms;
            }
        }
        if (*s) s++;
    }
    return best;
}

/* ---------- news ---------- */
static const struct { const char *id, *date, *title, *body; } news[] = {
    { "2026-12-16-spm-2", "2026-12-16", "spm 2.0: now with USE flags, world and slopcache",
      "spm grew up. Ports have categories and USE flags, every install shows you the\n"
      "merge list first (-p to only look, -a to be asked), what you install goes into\n"
      "your world set, and 'spm update' keeps it all fresh: new versions, changed USE\n"
      "flags, changed sources, and anything linked against a library that changed.\n"
      "'spm depclean' removes what nothing needs anymore. Builds are cached as binary\n"
      "packages, so reinstalling is instant. Try: spm use slopsay +yell && spm update" },
    { "2026-12-16-manifests", "2026-12-16", "Ports are now Manifest-verified",
      "Every port in the tree ships a Manifest with the size and FNV-64 checksum of\n"
      "each of its files, and spm checks them before it builds anything. If you edit\n"
      "a port in place, run 'spm manifest <dir>' afterwards. Your own ports (spm new)\n"
      "don't need one. 'spm sync' verifies the whole tree." },
    { "2026-12-16-ports-51", "2026-12-16", "The ports tree tripled: 51 ports, and sets",
      "36 new ports: games (tictactoe, hangman, slopjack, slordle, life, codebreak, rps),\n"
      "toys (bigtext, rainbow, 8ball, excuse, slopomotive, slopquarium, slopify), text tools\n"
      "(caesar, morse, piglatin, slopsum, wordfreq), maths (factor, base, mandelbrot,\n"
      "collatz), cal, bigclock, pomodoro, passgen, roll, slopstat, and four new libraries\n"
      "(libmath, libcolor, libgrid, libfont). 'spm categories' shows the lot. New: sets.\n"
      "'spm install slop-games' (or slop-fun, slop-tools) installs a whole category." },
};
#define NNEWS ((int)(sizeof news / sizeof news[0]))
static int news_read(int i) {
    fs_node *f = fs_lookup(news_path);
    return f && !f->dir && strstr(f->data, news[i].id);
}
static int news_unread(void) {
    int n = 0;
    if (!feature("news")) return 0;
    for (int i = 0; i < NNEWS; i++) n += !news_read(i);
    return n;
}
static void news_notice(void) {
    int n = news_unread();
    if (!n) return;
    kputc('\n');
    ewarn("IMPORTANT: %d news item%s need%s reading for repository '%s'.", n, n == 1 ? "" : "s", n == 1 ? "s" : "", REPO);
    ewarn("Use 'spm news' to read news items.");
}

/* ---------- the merge list ---------- */
typedef struct {
    port p;
    uint32_t use;
    char act;            /* N new, U upgrade, D downgrade, R replace, r relink */
    char why[64], oldver[16], olduse[96];
    int target, binary;
} item;
static item ml[MAXML];
static int mln;
static char stk[16][32];
static int stkn;

static int ml_index(const char *name) {
    for (int i = 0; i < mln; i++) if (!strcmp(ml[i].p.name, name)) return i;
    return -1;
}
static void flags_header(const port *p, uint32_t use, char *out, size_t n) {
    /* one line, so line numbers in errors stay right below it */
    out[0] = 0;
    for (int i = 0; i < p->nflags; i++) {
        char w[48], id[20];
        kstrlcpy(id, p->flag[i], sizeof id);
        for (char *c = id; *c; c++) if (*c == '-') *c = '_';
        ksnprintf(w, sizeof w, "let USE_%s = %d ", id, use >> i & 1);
        kstrlcpy(out + strlen(out), w, n - strlen(out));
    }
}
/* the sources (with USE applied), concatenated. kmalloc'd; NULL with a message on error */
static char *gather(const port *p, uint32_t use, int *nfiles, int *lines, uint64_t *srch, int show) {
    char srcs[400], fname[48], path[FS_PATH];
    expand(p, use, p->sources, srcs, sizeof srcs);
    size_t cap = 1024, len = 0;
    char *src = kmalloc(cap);
    if (!src) { fail("out of memory"); return 0; }
    src[0] = 0;
    int total = 0, fi = 0;
    *lines = 0;
    for (const char *s = srcs; (s = word(s, fname, sizeof fname));) total++;
    *nfiles = total;
    uint64_t h = FNV0;
    for (const char *s = srcs; (s = word(s, fname, sizeof fname));) {
        if (strstr(fname, "..") || fname[0] == '/') { fail("%s: bad source name %s", p->name, fname); kfree(src); return 0; }
        path2(path, p->dir, fname);
        fs_node *f = fs_lookup(path);
        if (!f || f->dir) { fail("missing source file %s", path); kfree(src); return 0; }
        if (len + f->size + 2 > cap) {
            cap = (len + f->size + 2) * 2;
            char *s2 = krealloc(src, cap);
            if (!s2) { fail("out of memory"); kfree(src); return 0; }
            src = s2;
        }
        memcpy(src + len, f->data, f->size);
        len += f->size;
        src[len++] = '\n';
        src[len] = 0;
        h = fnv(fnv(h, fname, strlen(fname)), f->data, f->size);
        int fl = 0;
        for (size_t i = 0; i < f->size; i++) fl += f->data[i] == '\n';
        *lines += fl;
        if (show) {
            static const char *warn[] = {
                "slopc: warning: this code is too clean, adding slop [-Wnot-enough-slop]",
                "slopc: note: vibes are immaculate, skipping vibe check",
                "slopc: warning: function looks suspiciously like it works [-Wsuspicious-success]",
                "slopc: note: inlined 3 buzzwords for synergy",
                "slopc: warning: comment contains no emoji [-Wpedantic-slop]",
                "slopc: note: unrolled 0 loops (they were already unrolled by vibes)",
            };
            char what[96];
            int funcs = 0;
            for (const char *q = f->data; (q = strstr(q, "func ")); q += 5) if (q == f->data || q[-1] == '\n' || q[-1] == ' ') funcs++;
            ksnprintf(what, sizeof what, "%s (%d lines, %d funcs)", fname, fl, funcs);
            int pct = 10 + 50 * ++fi / total;
            char bar[16];
            for (int i = 0; i < 12; i++) bar[i] = i < pct * 12 / 100 ? '#' : '.';
            bar[12] = 0;
            uint8_t o = console_get_color();
            console_set_color(C_GREY); kprintf("  [%3d%%] ", pct);
            console_set_color(C_CYAN); kprintf("%-8s", "SLOPC");
            console_set_color(o); kprintf(" %-40.40s", what);
            console_set_color(C_GREY); kprintf("  [%s]\n", bar);
            console_set_color(o);
            nap(35);
            if (rng() % 3 == 0) { colored(C_YELLOW, warn[rng() % (sizeof warn / sizeof warn[0])]); kputc('\n'); }
        }
    }
    *srch = h;
    return src;
}
/* the program, linked and with its USE flags in front. kmalloc'd */
static char *link_item(const port *p, uint32_t use, const char *src, char *err, size_t errlen) {
    char *linked = slop_link(src, err, errlen);
    if (!linked) return 0;
    char hdr[512];
    flags_header(p, use, hdr, sizeof hdr);
    size_t hl = strlen(hdr), ll = strlen(linked);
    char *full = kmalloc(hl + ll + 2);
    if (!full) { kfree(linked); kstrlcpy(err, "out of memory", errlen); return 0; }
    memcpy(full, hdr, hl);
    full[hl] = '\n';
    memcpy(full + hl + 1, linked, ll + 1);
    kfree(linked);
    return full;
}
/* one binary package per variant: name-version-<first 8 of the key>.slopkg */
static void cache_path(const port *p, const char *key, char *out) {
    char f[80];
    ksnprintf(f, sizeof f, "%s-%s-%.8s.slopkg", p->name, p->version, key);
    path2(out, cache_dir, f);
}
/* is there a binary package for exactly this program? */
static int cache_has(const port *p, const char *key) {
    if (o_nocache || !feature("slopcache")) return 0;
    char path[FS_PATH], want[48];
    cache_path(p, key, path);
    fs_node *f = fs_lookup(path);
    ksnprintf(want, sizeof want, "#slopkg key=%s\n", key);
    return f && !f->dir && !strncmp(f->data, want, strlen(want));
}
static int predict_binary(const port *p, uint32_t use) {
    if (o_nocache || !feature("slopcache")) return 0;
    int nf, nl;
    uint64_t h;
    char *src = gather(p, use, &nf, &nl, &h, 0), err[200];
    if (!src) return 0;
    char *full = link_item(p, use, src, err, sizeof err);
    kfree(src);
    if (!full) return 0;
    char key[20];
    hex64(fnv(FNV0, full, strlen(full)), key);
    kfree(full);
    return cache_has(p, key);
}
/* the libraries a package was linked against, with the hashes of what's installed now */
static void lib_closure(const char *deps, char *out, size_t n, int depth) {
    char d[48];
    if (depth > 8) return;
    for (const char *s = deps; (s = word(s, d, sizeof d));) {
        atom a;
        rec r;
        if (parse_atom(d, &a) || read_rec(a.name, &r)) continue;
        if (strcmp(r.type, "lib")) continue;
        char entry[64], h[20];
        if (file_hash(r.file, h)) continue;
        ksnprintf(entry, sizeof entry, "%s:%s", a.name, h);
        if (!has_word(out, entry)) {
            /* by name: don't list a library twice */
            char pre[40];
            ksnprintf(pre, sizeof pre, "%s:", a.name);
            if (!strstr(out, pre)) append(out, n, entry);
        }
        lib_closure(r.depends, out, n, depth + 1);
    }
}
static int libs_changed(const rec *r, char *which, size_t n) {
    char e[64];
    for (const char *s = r->libs; (s = word(s, e, sizeof e));) {
        char *c = strchr(e, ':');
        if (!c) continue;
        *c = 0;
        rec lr;
        char h[20];
        if (read_rec(e, &lr) || file_hash(lr.file, h)) continue;
        if (strcmp(h, c + 1)) { kstrlcpy(which, e, n); return 1; }
    }
    return 0;
}
static uint64_t source_hash(const port *p, uint32_t use) {
    int nf, nl;
    uint64_t h = 0;
    char *src = gather(p, use, &nf, &nl, &h, 0);
    if (src) kfree(src);
    return h;
}

/* deep: also look at what's already installed (spm update) */
static int resolve(port *p, int force, int deep) {
    if (ml_index(p->name) >= 0) return 0;
    for (int i = 0; i < stkn; i++)
        if (!strcmp(stk[i], p->name)) { fail("dependency cycle: %s <-> %s", stk[stkn - 1], p->name); return -1; }
    if (stkn == 16) { fail("dependency chain too deep"); return -1; }
    if (mln == MAXML) { fail("that's more than %d packages. even slop has limits", MAXML); return -1; }
    kstrlcpy(stk[stkn++], p->name, 32);
    uint32_t use = port_use(p);
    char deps[640], d[48];
    expand(p, use, p->depends, deps, sizeof deps);
    int dep_in_list = 0;
    char relink[32] = "";
    for (const char *s = deps; (s = word(s, d, sizeof d));) {
        atom a;
        if (parse_atom(d, &a)) { fail("%s: bad dependency '%s'", p->name, d); stkn--; return -1; }
        rec r;
        int inst = !read_rec(a.name, &r);
        port dp;
        if (find_port_any(a.name, &dp)) {
            if (inst && satisfies(r.version, &a)) continue;
            fail("%s needs '%s', which isn't in the ports tree", p->name, d);
            stkn--; return -1;
        }
        if (!satisfies(dp.version, &a)) {
            if (inst && satisfies(r.version, &a)) continue;
            fail("%s needs %s, but the ports tree only has %s-%s", p->name, d, dp.name, dp.version);
            stkn--; return -1;
        }
        int need = !inst || !satisfies(r.version, &a) || deep;
        if (need && resolve(&dp, 0, deep)) { stkn--; return -1; }
        int k = ml_index(a.name);
        if (k >= 0 && !relink[0]) { dep_in_list = 1; kstrlcpy(relink, a.name, sizeof relink); }
    }
    stkn--;

    item it;
    memset(&it, 0, sizeof it);
    rec r;
    if (read_rec(p->name, &r)) it.act = 'N';
    else {
        kstrlcpy(it.oldver, r.version, sizeof it.oldver);
        kstrlcpy(it.olduse, r.use, sizeof it.olduse);
        int c = vercmp(p->version, r.version);
        if (c > 0) it.act = 'U';
        else if (c < 0 && force) it.act = 'D';
        else if (force) it.act = 'R';
        else if (deep) {
            char h[20], which[32];
            if (c < 0) { /* the port went backwards: leave the newer one alone */ }
            else if (!strcmp(p->type, "meta")) { /* a set: nothing built, nothing to relink */ }
            else if (use_mask_of(p, r.use) != use) { it.act = 'R'; kstrlcpy(it.why, "USE changed", sizeof it.why); }
            else if (hex64(source_hash(p, use), h), r.srchash[0] && strcmp(h, r.srchash)) { it.act = 'R'; kstrlcpy(it.why, "sources changed", sizeof it.why); }
            else if (dep_in_list && feature("relink")) { it.act = 'r'; ksnprintf(it.why, sizeof it.why, "relink: %s is being rebuilt", relink); }
            else if (feature("relink") && libs_changed(&r, which, sizeof which)) { it.act = 'r'; ksnprintf(it.why, sizeof it.why, "relink: %s changed", which); }
        }
    }
    if (!it.act) return 0;
    it.p = *p;
    it.use = use;
    it.binary = !dep_in_list && strcmp(p->type, "meta") && predict_binary(p, use);
    ml[mln++] = it;
    return 0;
}

static void print_use(const item *it) {
    if (!it->p.nflags) return;
    int64_t old = it->olduse[0] || it->act != 'N' ? use_mask_of(&it->p, it->olduse) : -1;
    kputs("  USE=\"");
    for (int i = 0; i < it->p.nflags; i++) {
        int on = it->use >> i & 1, changed = old >= 0 && it->act != 'N' && ((old >> i & 1) != (uint32_t)on);
        char w[24];
        ksnprintf(w, sizeof w, "%s%s%s", on ? "" : "-", it->p.flag[i], changed ? "*" : "");
        if (i) kputc(' ');
        colored(changed ? C_GREEN : on ? C_RED : C_BLUE, w);
    }
    kputc('"');
}
static void print_merge_list(void) {
    int nn = 0, nu = 0, nd = 0, nr = 0, nb = 0;
    uint32_t est = 0;
    int unknown = 0;
    for (int i = 0; i < mln; i++) {
        item *it = &ml[i];
        char fl[8];
        uint8_t fc;
        switch (it->act) {
        case 'N': kstrlcpy(fl, "N    ", sizeof fl); fc = C_GREEN; nn++; break;
        case 'U': kstrlcpy(fl, "   U ", sizeof fl); fc = C_CYAN; nu++; break;
        case 'D': kstrlcpy(fl, "   UD", sizeof fl); fc = C_BLUE; nd++; break;
        case 'r': kstrlcpy(fl, "  r  ", sizeof fl); fc = C_YELLOW; nr++; break;
        default: kstrlcpy(fl, "  R  ", sizeof fl); fc = C_YELLOW; nr++; break;
        }
        nb += it->binary;
        kputc('[');
        colored(it->binary ? C_MAG : C_GREEN, it->binary ? "binary" : "slop  ");
        kputs("  ");
        colored(fc, fl);
        kputs(" ] ");
        char nm[96];
        ksnprintf(nm, sizeof nm, "%s/%s-%s", it->p.cat, it->p.name, it->p.version);
        colored(C_GREEN, nm);
        colored(C_GREY, "::");
        colored(C_GREY, repo_of(&it->p));
        if (it->act == 'U' || it->act == 'D') { kputc(' '); char o[24]; ksnprintf(o, sizeof o, "[%s]", it->oldver); colored(C_BLUE, o); }
        print_use(it);
        if (it->why[0]) { char w[80]; ksnprintf(w, sizeof w, "  (%s)", it->why); colored(C_GREY, w); }
        kputc('\n');
        uint32_t ms = last_merge_ms(it->p.name);
        if (ms) est += it->binary ? ms / 4 : ms; else unknown++;
    }
    char parts[128] = "";
    char w[32];
    if (nn) { ksnprintf(w, sizeof w, "%d new", nn); append(parts, sizeof parts, w); }
    if (nu) { ksnprintf(w, sizeof w, "%s%d upgrade%s", parts[0] ? ", " : "", nu, nu > 1 ? "s" : ""); kstrlcpy(parts + strlen(parts), w, sizeof parts - strlen(parts)); }
    if (nd) { ksnprintf(w, sizeof w, "%s%d downgrade%s", parts[0] ? ", " : "", nd, nd > 1 ? "s" : ""); kstrlcpy(parts + strlen(parts), w, sizeof parts - strlen(parts)); }
    if (nr) { ksnprintf(w, sizeof w, "%s%d reinstall%s", parts[0] ? ", " : "", nr, nr > 1 ? "s" : ""); kstrlcpy(parts + strlen(parts), w, sizeof parts - strlen(parts)); }
    if (nb) { ksnprintf(w, sizeof w, "%s%d binary", parts[0] ? ", " : "", nb); kstrlcpy(parts + strlen(parts), w, sizeof parts - strlen(parts)); }
    kprintf("\nTotal: %d package%s (%s), Size of downloads: 0 KiB (all slop is local slop)\n", mln, mln == 1 ? "" : "s", parts);
    if (unknown == mln) kputs("Estimated merge time: unknown (never slopped these before)\n");
    else kprintf("Estimated merge time: %u.%us%s\n", est / 1000, est % 1000 / 100, unknown ? " + the ones spm hasn't seen yet" : "");
}
static int ask(const char *what) {
    kputc('\n');
    colored(C_WHITE, what);
    kputs(" [");
    colored(C_GREEN, "Yes");
    kputs("/");
    colored(C_RED, "No");
    kputs("] ");
    char b[16];
    int r = console_readline(b, sizeof b);
    if (r < 0) { kputc('\n'); return 0; }
    return b[0] == 'y' || b[0] == 'Y';
}

/* ---------- building one package ---------- */
static int verify_manifest(const port *p) {
    char path[FS_PATH];
    path2(path, p->dir, "Manifest");
    fs_node *mf = fs_lookup(path);
    if (!mf || mf->dir) {
        if (p->own) einfo("no Manifest (your own port): skipping checksums");
        else if (feature("manifest")) { eerror("%s has no Manifest. refusing to build unverified slop", p->name); return -1; }
        return 0;
    }
    char *m = kstrdup(mf->data);
    if (!m) return -1;
    int bad = 0;
    for (char *s = m; *s;) {
        char *ls = s;
        while (*s && *s != '\n') s++;
        if (*s) *s++ = 0;
        char kind[8], fname[64], size[16], algo[8], hex[24];
        const char *q = ls;
        if (!(q = word(q, kind, sizeof kind)) || !(q = word(q, fname, sizeof fname)) || !(q = word(q, size, sizeof size))
            || !(q = word(q, algo, sizeof algo)) || !(q = word(q, hex, sizeof hex))) continue;
        char fp[FS_PATH], h[20];
        path2(fp, p->dir, fname);
        fs_node *f = fs_lookup(fp);
        int good = f && !f->dir;
        if (good) {
            hex64(fnv(FNV0, f->data, f->size), h);
            char sz[16];
            ksnprintf(sz, sizeof sz, "%u", (uint32_t)f->size);
            good = !strcmp(h, hex) && !strcmp(sz, size);
        }
        char line[96];
        ksnprintf(line, sizeof line, "%s %s size ;-) ...", fname, algo);
        colored(C_GREEN, " * ");
        kprintf("%-58s", line);
        ok_tag(good);
        if (!good) bad++;
        nap(10);
    }
    kfree(m);
    if (bad) {
        eerror("Manifest verification failed for %s: %d file%s changed since the Manifest was made.", p->name, bad, bad > 1 ? "s" : "");
        eerror("if that was you: spm manifest %s", p->dir);
        return -1;
    }
    return 0;
}
static void check_line(const char *what, const char *result) {
    kprintf("checking %s... ", what);
    nap(25);
    colored(C_GREEN, result);
    kputc('\n');
}
static void progress(int pct, const char *tool, const char *what) {
    char bar[16];
    for (int i = 0; i < 12; i++) bar[i] = i < pct * 12 / 100 ? '#' : '.';
    bar[12] = 0;
    uint8_t o = console_get_color();
    console_set_color(C_GREY); kprintf("  [%3d%%] ", pct);
    console_set_color(C_CYAN); kprintf("%-8s", tool);
    console_set_color(o); kprintf(" %-40.40s", what);
    console_set_color(C_GREY); kprintf("  [%s]\n", bar);
    console_set_color(o);
    nap(35);
}
static char elog[8][200];
static int nelog;

static int build_item(item *it, int idx, int total) {
    port *p = &it->p;
    uint32_t t0 = timer_ms();
    char atomv[96], work[FS_PATH];
    ksnprintf(atomv, sizeof atomv, "%s/%s-%s", p->cat, p->name, p->version);
    ksnprintf(work, sizeof work, "/var/tmp/spm/%s/work", atomv);
    kputc('\n');
    colored(C_GREEN, ">>> ");
    kprintf("Slopping (");
    char n[24];
    ksnprintf(n, sizeof n, "%d", idx); colored(C_YELLOW, n);
    kputs(" of ");
    ksnprintf(n, sizeof n, "%d", total); colored(C_YELLOW, n);
    kputs(") ");
    colored(C_GREEN, atomv);
    kprintf("::%s\n", repo_of(p));

    if (feature("manifest") || p->own) { if (verify_manifest(p)) return -1; }

    if (!strcmp(p->type, "meta")) {
        /* a set: everything it lists is already merged above it in the list */
        char deps[640], rb[1200], path[FS_PATH];
        expand(p, it->use, p->depends, deps, sizeof deps);
        int n = 0;
        char d[48];
        for (const char *q = deps; (q = word(q, d, sizeof d));) n++;
        emsg("%s is a set of %d packages: nothing to compile, they're all in", atomv, n);
        ksnprintf(rb, sizeof rb, "name=%s\nversion=%s\ntype=meta\ncategory=%s\ndepends=%s\nuse=\nfile=\nport=%s\nbuilt=%u\n",
                  p->name, p->version, p->cat, deps, p->dir, (uint32_t)time(0));
        path2(path, p_db, p->name);
        if (!fs_write(path, rb, strlen(rb))) { fail("could not record %s in the database", p->name); return -1; }
        emsg("%s merged.", atomv);
        if (it->target && !o_oneshot && !in_world(p->name)) {
            emsg("Recording %s/%s in \"world\" favorites file...", p->cat, p->name);
            world_add(p->name);
        }
        log_event("merge", atomv, timer_ms() - t0);
        colored(C_GREEN, ">>> ");
        kprintf("Completed (%d of %d) ", idx, total);
        colored(C_GREEN, atomv);
        kprintf("::%s\n", repo_of(p));
        return 0;
    }

    int nfiles, lines;
    uint64_t srch;
    char err[200];
    char *src = gather(p, it->use, &nfiles, &lines, &srch, 0);
    if (!src) return -1;
    char *full = link_item(p, it->use, src, err, sizeof err);
    kfree(src);
    if (!full) { fail("link failed: %s", err); return -1; }
    char key[20], srchex[20], ustr[96];
    hex64(fnv(FNV0, full, strlen(full)), key);
    hex64(srch, srchex);
    use_string(p, it->use, ustr, sizeof ustr);
    int hit = cache_has(p, key);

    if (hit) {
        emsg("slopcache hit: %s was built before with exactly these sources, USE flags and libraries", p->name);
        emsg("Emerging binary package %s-%.8s.slopkg (skipping configure, compile and check)", atomv, key);
        nap(60);
    } else {
        emsg("Unpacking source...");
        char fname[48], srcs[400];
        expand(p, it->use, p->sources, srcs, sizeof srcs);
        for (const char *s = srcs; (s = word(s, fname, sizeof fname));) { emsg("Unpacking %s to %s", fname, work); nap(15); }
        emsg("Source unpacked in %s", work);
        emsg("Configuring source in %s ...", work);
        check_line("for a SlopScript compiler", "slopc " SPM_SLOPC_VERSION " (built in)");
        {
            struct utsname u;
            char host[96];
            uname(&u);
            ksnprintf(host, sizeof host, slop_hosted ? "%s-slop-linux-gnu (guest slop on your distro)" : "%s-slop-slopos", u.machine);
            check_line("build system type", host);
        }
        check_line("whether the slop is fresh", "yes");
        {
            char deps[640], d[48], what[64], res[300];
            expand(p, it->use, p->depends, deps, sizeof deps);
            for (const char *s = deps; (s = word(s, d, sizeof d));) {
                atom a;
                rec r;
                if (parse_atom(d, &a) || read_rec(a.name, &r)) continue;
                ksnprintf(what, sizeof what, "for %s", d);
                ksnprintf(res, sizeof res, "yes (%s-%s, %s)", a.name, r.version, r.file);
                check_line(what, res);
            }
        }
        if (p->nflags) einfo("USE=\"%s\"", ustr);
        emsg("Source configured.");
        emsg("Compiling source in %s ... (SLOPOPTS=\"%s\")", work, g_opts);
        src = gather(p, it->use, &nfiles, &lines, &srch, 1);
        if (src) kfree(src);
        {
            char what[96];
            char deps[640];
            expand(p, it->use, p->depends, deps, sizeof deps);
            ksnprintf(what, sizeof what, "%s (+ %s)", p->name, deps[0] ? deps : "no libraries");
            progress(70, "LINK", what);
        }
        if (slop_check(full, p->name, err, sizeof err)) {
            fail("build failed: %s", err);
            kfree(full);
            return -1;
        }
        {
            char what[96];
            int funcs = 0;
            for (const char *q = full; (q = strstr(q, "func ")); q += 5) if (q == full || q[-1] == '\n' || q[-1] == ' ') funcs++;
            ksnprintf(what, sizeof what, "%d lines, %d functions, 0 oopsies", lines, funcs);
            progress(85, "CHECK", what);
            progress(95, "OPTIMIZE", "-O3 -fslop -funroll-vibes");
            progress(100, "STRIP", "0 bytes removed: the slop is load-bearing");
        }
        emsg("Source compiled.");
        if (feature("slopcache")) {
            char cp[FS_PATH];
            cache_path(p, key, cp);
            size_t fl = strlen(full);
            char *pkg = kmalloc(fl + 64);
            if (pkg) {
                ksnprintf(pkg, 64, "#slopkg key=%s\n", key);
                size_t hl = strlen(pkg);
                memcpy(pkg + hl, full, fl + 1);
                fs_mkdir_p(cache_dir);
                if (fs_write(cp, pkg, hl + fl)) emsg("Writing binary package %s", cp);
                kfree(pkg);
            }
        }
    }

    /* merge */
    char dest[FS_PATH];
    if (!strcmp(p->type, "lib")) ksnprintf(dest, sizeof dest, "%s/%s.slop", p_lib, p->name);
    else ksnprintf(dest, sizeof dest, "%s/%s", p_bin, p->name);
    emsg("Merging %s to %s", atomv, slop_hosted ? p_home : "/");
    fs_node *out;
    if (!strcmp(p->type, "lib")) out = fs_write(dest, full, strlen(full));
    else {
        /* a real Linux executable: the kernel runs it through the SlopScript interpreter */
        size_t l = strlen(full);
        char *exe = kmalloc(l + FS_PATH + 8);
        out = 0;
        if (exe) {
            ksnprintf(exe, FS_PATH + 8, "#!%s\n", p_slopscript);
            size_t hl = strlen(exe);
            memcpy(exe + hl, full, l + 1);
            out = fs_write(dest, exe, hl + l);
            kfree(exe);
            if (out) chmod(dest, 0755);
        }
    }
    kfree(full);
    if (!out) { fail("could not write %s", dest); return -1; }
    colored(C_GREEN, ">>> ");
    kputs(dest);
    kputc('\n');
    rec old;
    if (!read_rec(p->name, &old) && old.file[0] && strcmp(old.file, dest)) {
        fs_remove(old.file);
        kprintf("<<<          obj %s\n", old.file);
    }
    if (it->act == 'U' || it->act == 'D') emsg("Safely unmerging already-installed instance %s-%s...", p->name, it->oldver);

    /* record it */
    char deps[640], libs[200] = "", fh[20], rb[2400];
    expand(p, it->use, p->depends, deps, sizeof deps);
    lib_closure(deps, libs, sizeof libs, 0);
    file_hash(dest, fh);
    ksnprintf(rb, sizeof rb, "name=%s\nversion=%s\ntype=%s\ncategory=%s\ndepends=%s\nuse=%s\nfile=%s\nport=%s\nsrchash=%s\nfilehash=%s\nlibs=%s\nbuilt=%u\n",
              p->name, p->version, p->type, p->cat, deps, ustr, dest, p->dir, srchex, fh, libs, (uint32_t)time(0));
    char path[FS_PATH];
    path2(path, p_db, p->name);
    if (!fs_write(path, rb, strlen(rb))) { fail("could not record %s in the database", p->name); return -1; }
    emsg("%s merged.", atomv);
    if (it->target && !o_oneshot && !in_world(p->name)) {
        emsg("Recording %s/%s in \"world\" favorites file...", p->cat, p->name);
        world_add(p->name);
    }
    uint32_t ms = timer_ms() - t0;
    log_event("merge", atomv, ms);
    colored(C_GREEN, ">>> ");
    kprintf("Completed (%d of %d) ", idx, total);
    colored(C_GREEN, atomv);
    kprintf("::%s\n", repo_of(p));
    if (p->msg[0]) {
        einfo("%s", p->msg);
        if (nelog < 8) ksnprintf(elog[nelog++], sizeof elog[0], "%s\n%s", atomv, p->msg);
    }
    return 0;
}

static int run_merge(const char *verb) {
    if (!mln) return 0;
    kputs("\nThese are the packages that would be ");
    kputs(verb);
    kputs(", in order:\n\n");
    print_merge_list();
    if (o_pretend) return 0;
    if (o_ask && !ask("Would you like to slop these packages?")) { kputs("\nQuitting. The slop will wait.\n"); return 0; }
    uint32_t t0 = timer_ms();
    nelog = 0;
    int done = 0;
    for (int i = 0; i < mln; i++) {
        if (build_item(&ml[i], i + 1, mln)) {
            kputc('\n');
            if (!done) kputs("spm: nothing was slopped. fix the error above and try again.\n");
            else kprintf("spm: %d of %d package(s) slopped before the error. fix it and run the same command again.\n", done, mln);
            return 1;
        }
        done++;
    }
    uint32_t ms = timer_ms() - t0;
    if (nelog) {
        kputc('\n');
        for (int i = 0; i < nelog; i++) {
            char *nl = strchr(elog[i], '\n');
            if (nl) *nl = 0;
            einfo("Messages for package %s:", elog[i]);
            if (nl) einfo("%s", nl + 1);
        }
    }
    kputc('\n');
    einfo("Slop index is up-to-date.");
    uint8_t c = console_get_color();
    console_set_color(C_GREEN);
    kprintf("spm: %d package(s) slopped in %u.%us. ", done, ms / 1000, ms % 1000 / 100);
    console_set_color(c);
    /* how to run the last program the user asked for */
    item *last = 0;
    for (int i = 0; i < mln; i++) if (ml[i].target) last = &ml[i];
    if (!last) kputs("everything is up to date now.\n");
    else if (!strcmp(last->p.type, "meta")) kprintf("the whole set is in: spm tree %s\n", last->p.name);
    else if (!strcmp(last->p.type, "bin") && slop_hosted && !p_bin_on_path)
        kprintf("run it with: %s/%s\n      (just %s from your next login on: your ~/.profile puts %s on PATH once it exists)\n",
                p_bin, last->p.name, last->p.name, p_bin);
    else if (!strcmp(last->p.type, "bin")) kprintf("run it with: %s\n", last->p.name);
    else kprintf("use it in your programs with: use %s\n", last->p.name);
    return 0;
}

/* ---------- commands ---------- */
static int set_pkg_use(const port *pp, int argc, char **argv, int quiet);
static void calc_deps(void) {
    kputs("Calculating dependencies... ");
    nap(120);
    colored(C_GREEN, "done!\n");
}
static int cmd_install(int argc, char **argv, int force) {
    if (argc < 1) { kputs("usage: spm install [-p] [-a] [-1] [--use=flags] <package>...\n"); return 1; }
    mln = 0; stkn = 0;
    calc_deps();
    int rc = 0;
    for (int i = 0; i < argc; i++) {
        port p;
        if (lookup_target(argv[i], &p)) { rc = 1; continue; }
        if (o_use[0] && !o_pretend) {
            /* --use sticks: what you built with is what spm update keeps */
            char copy[128], *fl[16];
            int nf = 0;
            kstrlcpy(copy, o_use, sizeof copy);
            for (char *t = strtok(copy, " ,"); t && nf < 16; t = strtok(0, " ,")) fl[nf++] = t;
            if (set_pkg_use(&p, nf, fl, 1)) return 1;
        }
        if (resolve(&p, force, 0)) { kputs("spm: nothing was slopped. fix the error above and try again.\n"); return 1; }
        if (ml_index(p.name) >= 0) ml[ml_index(p.name)].target = 1;
        else {
            rec r;
            read_rec(p.name, &r);
            kprintf("%s/%s-%s is already installed (use 'spm reinstall %s')\n", p.cat, p.name, r.version, p.name);
            if (!o_oneshot && !in_world(p.name) && !o_pretend) { world_add(p.name); emsg("Recording %s/%s in \"world\" favorites file...", p.cat, p.name); }
        }
    }
    if (rc && !mln) return 1;
    rc |= run_merge("slopped");
    news_notice();
    return rc;
}
static int cmd_update(void) {
    mln = 0; stkn = 0;
    kputs("Calculating dependencies of @world... ");
    nap(150);
    char x[40];
    int n = 0;
    for (const char *s = world_buf; world_next(&s, x, sizeof x);) {
        port p;
        n++;
        if (find_port_any(x, &p)) continue;
        if (resolve(&p, 0, 1)) { kputs("\nspm: the update was not slopped. fix the error above and try again.\n"); return 1; }
    }
    colored(C_GREEN, "done!\n");
    if (!n) { kputs("your world set is empty. 'spm install <pkg>' puts things in it.\n"); return 0; }
    if (!mln) {
        kprintf("\nNothing to slop: all %d package%s in @world (and what they need) are up to date.\n", n, n == 1 ? "" : "s");
        news_notice();
        return 0;
    }
    int rc = run_merge("slopped");
    news_notice();
    return rc;
}
static void world_closure(char keep[][32], int *nk, const char *name, int depth) {
    if (depth > 16 || *nk >= MAXPKG) return;
    for (int i = 0; i < *nk; i++) if (!strcmp(keep[i], name)) return;
    rec r;
    if (read_rec(name, &r)) return;
    kstrlcpy(keep[(*nk)++], name, 32);
    char d[48];
    for (const char *s = r.depends; (s = word(s, d, sizeof d));) {
        atom a;
        if (!parse_atom(d, &a)) world_closure(keep, nk, a.name, depth + 1);
    }
}
static int unmerge(const char *name, int quietly) {
    rec r;
    if (read_rec(name, &r)) return -1;
    if (!quietly) emsg("Unmerging %s/%s-%s...", r.cat, name, r.version);
    if (r.file[0]) { fs_remove(r.file); kprintf("<<<          obj %s\n", r.file); }
    char path[FS_PATH];
    path2(path, p_db, name);
    fs_remove(path);
    if (in_world(name)) world_del(name);
    char what[96];
    ksnprintf(what, sizeof what, "%s/%s-%s", r.cat, name, r.version);
    log_event("unmerge", what, 0);
    return 0;
}
static int cmd_depclean(void) {
    static char keep[MAXPKG][32];
    int nk = 0;
    char w[40];
    kputs("Calculating dependencies of @world... ");
    nap(120);
    for (const char *s = world_buf; world_next(&s, w, sizeof w);) world_closure(keep, &nk, w, 0);
    colored(C_GREEN, "done!\n");
    fs_node *items[MAXPKG];
    int n = fs_list(p_db, items, MAXPKG);
    char gone[MAXPKG][32];
    int ng = 0;
    for (int i = 0; i < n; i++) {
        const char *nm = fs_basename(items[i]->path);
        int k = 0;
        for (int j = 0; j < nk; j++) if (!strcmp(keep[j], nm)) k = 1;
        if (!k && ng < MAXPKG) kstrlcpy(gone[ng++], nm, 32);
    }
    if (!ng) { kputs("\nNothing to clean: everything installed is in @world or needed by it.\n"); return 0; }
    emsg("These are the packages that would be unmerged:\n");
    for (int i = 0; i < ng; i++) {
        rec r;
        read_rec(gone[i], &r);
        char nm[80];
        ksnprintf(nm, sizeof nm, " %s/%s", r.cat, gone[i]);
        colored(C_GREEN, nm);
        kprintf("\n    selected: %s\n   protected: none\n     omitted: none\n", r.version);
    }
    kprintf("\n%d package%s slop that nothing in @world needs.\n", ng, ng == 1 ? " is" : "s are");
    if (o_pretend) return 0;
    if (o_ask && !ask("Would you like to unmerge these packages?")) { kputs("\nQuitting.\n"); return 0; }
    for (int i = 0; i < ng; i++) unmerge(gone[i], 0);
    kputc('\n');
    einfo("%d package%s depcleaned. the slop has been un-slopped.", ng, ng == 1 ? "" : "s");
    return 0;
}
static int cmd_remove(int argc, char **argv) {
    if (argc < 1) { kputs("usage: spm remove <package>...\n"); return 1; }
    int rc = 0;
    for (int a = 0; a < argc; a++) {
        const char *name = argv[a];
        rec r;
        if (read_rec(name, &r)) { fail("%s is not installed", name); rc = 1; continue; }
        fs_node *items[MAXPKG];
        int n = fs_list(p_db, items, MAXPKG), blocked = 0;
        for (int i = 0; i < n && !blocked; i++) {
            const char *other = fs_basename(items[i]->path);
            int also = 0;
            for (int j = 0; j < argc; j++) if (!strcmp(argv[j], other)) also = 1;
            if (also) continue;
            rec o;
            if (read_rec(other, &o)) continue;
            char d[48];
            for (const char *s = o.depends; (s = word(s, d, sizeof d));) {
                atom at;
                if (!parse_atom(d, &at) && !strcmp(at.name, name)) {
                    fail("%s is needed by %s (see 'spm why %s')", name, other, name);
                    blocked = 1;
                    break;
                }
            }
        }
        if (blocked) { rc = 1; continue; }
        if (o_pretend) { kprintf("would remove %s/%s-%s\n", r.cat, name, r.version); continue; }
        unmerge(name, 0);
        kprintf("spm: removed %s. the slop has been un-slopped.\n", name);
    }
    return rc;
}
static int cmd_list(const char *filter) {
    fs_node *items[MAXPKG];
    int n = fs_list(p_ports, items, MAXPKG), shown = 0, bycat = 0;
    /* "spm list games": a whole category */
    for (int i = 0; i < n && filter && !bycat; i++) {
        port p;
        if (items[i]->dir && !parse_port(items[i]->path, &p, 1) && !strcmp(p.cat, filter)) bycat = 1;
    }
    for (int i = 0; i < n; i++) {
        port p;
        if (!items[i]->dir || parse_port(items[i]->path, &p, 1)) continue;
        if (bycat && strcmp(p.cat, filter)) continue;
        if (filter && !bycat && !strstr(p.name, filter) && !strstr(p.desc, filter) && !strstr(p.cat, filter)) continue;
        rec r;
        int inst = !read_rec(p.name, &r);
        char nm[64];
        ksnprintf(nm, sizeof nm, "%s/%s", p.cat, p.name);
        uint8_t c = console_get_color();
        console_set_color(inst ? C_GREEN : 0x07);
        kprintf("%c %-20s %-6s ", inst ? '*' : ' ', nm, p.version);
        console_set_color(c);
        if (inst && vercmp(p.version, r.version) > 0) colored(C_CYAN, "[update] ");
        if (!strcmp(p.type, "meta")) colored(C_MAG, "[set] ");
        kprintf("%.48s\n", p.desc);
        shown++;
    }
    if (!shown) kputs(filter ? "no ports match\n" : "the ports tree is empty\n");
    else kputs("(* = installed)\n");
    return 0;
}
static int cmd_search(const char *filter) {
    fs_node *items[MAXPKG];
    int n = fs_list(p_ports, items, MAXPKG), shown = 0;
    kputs("Searching...\n\n");
    for (int i = 0; i < n; i++) {
        port p;
        if (!items[i]->dir || parse_port(items[i]->path, &p, 1)) continue;
        if (!strstr(p.name, filter) && !strstr(p.desc, filter) && !strstr(p.cat, filter)) continue;
        rec r;
        int inst = !read_rec(p.name, &r);
        char nm[64];
        ksnprintf(nm, sizeof nm, "%s/%s", p.cat, p.name);
        colored(C_GREEN, "*  ");
        colored(C_WHITE, nm);
        kputc('\n');
        kprintf("      Latest version available: %s\n", p.version);
        kputs("      Latest version installed: ");
        if (inst) kprintf("%s\n", r.version); else colored(C_YELLOW, "[ Not Installed ]\n");
        if (p.nflags) {
            char u[96];
            use_string(&p, port_use(&p), u, sizeof u);
            kprintf("      USE flags:     %s\n", u);
        }
        kprintf("      Description:   %s\n\n", p.desc);
        shown++;
    }
    kprintf("[ Applications found : %d ]\n", shown);
    return 0;
}
static int cmd_categories(void) {
    fs_node *items[MAXPKG];
    static port ports[MAXPKG];
    int n = fs_list(p_ports, items, MAXPKG), k = 0;
    for (int i = 0; i < n; i++) if (items[i]->dir && !parse_port(items[i]->path, &ports[k], 1)) k++;
    char done[32][24];
    int nd = 0;
    for (int i = 0; i < k; i++) {
        int seen = 0;
        for (int j = 0; j < nd; j++) if (!strcmp(done[j], ports[i].cat)) seen = 1;
        if (seen || nd == 32) continue;
        kstrlcpy(done[nd++], ports[i].cat, 24);
    }
    /* sorted by name */
    for (int i = 0; i < nd; i++) for (int j = i + 1; j < nd; j++)
        if (strcmp(done[j], done[i]) < 0) { char t[24]; memcpy(t, done[i], 24); memcpy(done[i], done[j], 24); memcpy(done[j], t, 24); }
    for (int c = 0; c < nd; c++) {
        int cnt = 0;
        for (int i = 0; i < k; i++) cnt += !strcmp(ports[i].cat, done[c]);
        char head[48];
        ksnprintf(head, sizeof head, "%-10s", done[c]);
        colored(C_GREEN, head);
        kprintf(" %2d  ", cnt);
        int col = 16;
        for (int i = 0; i < k; i++) {
            if (strcmp(ports[i].cat, done[c])) continue;
            int l = (int)strlen(ports[i].name) + 1;
            if (col + l > 78) { kputs("\n                "); col = 16; }
            colored(is_installed(ports[i].name) ? C_GREEN : 0x07, ports[i].name);
            kputc(' ');
            col += l;
        }
        kputc('\n');
    }
    kprintf("\n%d ports in %d categories (green = installed). spm list <category> shows one.\n", k, nd);
    return 0;
}
static int cmd_installed(void) {
    fs_node *items[MAXPKG];
    int n = fs_list(p_db, items, MAXPKG);
    if (!n) { kputs("nothing installed yet. try: spm install slopsay\n"); return 0; }
    for (int i = 0; i < n; i++) {
        rec r;
        const char *nm = fs_basename(items[i]->path);
        if (read_rec(nm, &r)) continue;
        char full[64];
        ksnprintf(full, sizeof full, "%s/%s", r.cat, nm);
        kprintf("%c %-20s %-6s %-4s ", in_world(nm) ? '@' : ' ', full, r.version, r.type);
        if (r.use[0]) kprintf("USE=\"%s\"", r.use);
        kputc('\n');
    }
    kputs("(@ = in your world set)\n");
    return 0;
}
static int cmd_world(void) {
    int n = 0;
    char nm[40];
    for (const char *s = world_buf; world_next(&s, nm, sizeof nm);) {
        rec r;
        if (read_rec(nm, &r)) kprintf("%s (not installed)\n", nm);
        else kprintf("%s/%s\n", r.cat, nm);
        n++;
    }
    if (!n) kputs("@world is empty. everything you 'spm install' goes here (unless you use -1).\n");
    return 0;
}
static int cmd_info(const char *name) {
    port p;
    if (find_port_any(name, &p)) { no_such(name); return 1; }
    rec r;
    int inst = !read_rec(p.name, &r);
    kprintf("name:        %s/%s\nversion:     %s\ntype:        %s\ndescription: %s\n", p.cat, p.name, p.version, p.type, p.desc);
    kprintf("depends:     %s\nsources:     %s\nauthor:      %s\nport:        %s (%s)\n",
            p.depends[0] ? p.depends : "(none)", p.sources, p.author[0] ? p.author : "anonymous slopper", p.dir, repo_of(&p));
    if (p.nflags) {
        kputs("USE flags:\n");
        uint32_t m = port_use(&p);
        for (int i = 0; i < p.nflags; i++) {
            char w[24];
            ksnprintf(w, sizeof w, "%c%-13s", m >> i & 1 ? '+' : '-', p.flag[i]);
            kputs("  ");
            colored(m >> i & 1 ? C_RED : C_BLUE, w);
            kprintf("%s\n", p.fdesc[i]);
        }
    }
    if (inst) kprintf("installed:   yes, %s (%s)%s\n", r.version, r.file, in_world(p.name) ? ", in @world" : "");
    else kputs("installed:   no\n");
    return 0;
}
static int system_info(void) {
    struct utsname u;
    uname(&u);
    fs_node *items[MAXPKG];
    int nports = 0, ninst = fs_list(p_db, items, MAXPKG), nw = 0, ncache = 0;
    int n = fs_list(p_ports, items, MAXPKG);
    for (int i = 0; i < n; i++) if (items[i]->dir) nports++;
    n = fs_list(cache_dir, items, MAXPKG);
    for (int i = 0; i < n; i++) if (!items[i]->dir) ncache++;
    { char x[40]; for (const char *s = world_buf; world_next(&s, x, sizeof x);) nw++; }
    char stamp[64] = "never (spm sync)";
    fs_node *f = fs_lookup(stamp_path);
    if (f && !f->dir) kstrlcpy(stamp, f->data, sizeof stamp);
    for (char *c = stamp; *c; c++) if (*c == '\n') *c = 0;
    kprintf("spm %s (slopc %s) on SlopOS %s \"%s\"\n", SPM_VERSION, SPM_SLOPC_VERSION, SLOPOS_VERSION, SLOPOS_CODENAME);
    kputs("=================================================================\n");
    kprintf("System:      %s %s %s%s\n", u.sysname, u.release, u.machine, slop_hosted ? " (hosted: guest slop on your distro)" : "");
    kprintf("Repository:  %s at %s, %d ports, last sync: %s\n", REPO, p_ports, nports, stamp);
    kprintf("Installed:   %d package%s, %d in @world\n", ninst, ninst == 1 ? "" : "s", nw);
    kprintf("USE=\"%s\"\n", g_use);
    kprintf("FEATURES=\"%s\"\n", g_features);
    kprintf("SLOPOPTS=\"%s\"\n", g_opts);
    kprintf("Config:      %s/make.slop, %s/package.use\n", p_conf, p_conf);
    kprintf("State:       %s (world, history, news), %s (installed)\n", world_path[0] ? p_spm : "?", p_db);
    kprintf("slopcache:   %s (%d binary package%s)\n", cache_dir, ncache, ncache == 1 ? "" : "s");
    kprintf("Programs:    %s    Libraries: %s\n", p_bin, p_lib);
    return 0;
}
static void tree(const char *name, const char *prefix, int last, int depth, int root) {
    port p;
    rec r;
    int inst = !read_rec(name, &r), have = !find_port_any(name, &p);
    char line[128];
    if (!root) { kputs(prefix); kputs(last ? "`-- " : "|-- "); }
    ksnprintf(line, sizeof line, "%s/%s-%s", have ? p.cat : inst ? r.cat : "?", name, inst ? r.version : have ? p.version : "?");
    colored(C_GREEN, line);
    if (inst) colored(C_GREY, " [installed]"); else colored(C_YELLOW, " [not installed]");
    if (have && p.nflags) { char u[96]; use_string(&p, port_use(&p), u, sizeof u); kprintf("  USE=\"%s\"", u); }
    kputc('\n');
    if (!have || depth > 8) return;
    char deps[640], d[48], np[96];
    expand(&p, port_use(&p), p.depends, deps, sizeof deps);
    int cnt = 0, k = 0;
    for (const char *s = deps; (s = word(s, d, sizeof d));) cnt++;
    ksnprintf(np, sizeof np, "%s%s", prefix, root ? "" : last ? "    " : "|   ");
    for (const char *s = deps; (s = word(s, d, sizeof d));) {
        atom a;
        if (parse_atom(d, &a)) continue;
        tree(a.name, np, ++k == cnt, depth + 1, 0);
    }
}
static int cmd_why(const char *name, int depth) {
    rec r;
    if (!depth && read_rec(name, &r)) { fail("%s is not installed", name); return 1; }
    if (!depth) kprintf("%s/%s is here because:\n", r.cat, name);
    if (in_world(name)) { for (int i = 0; i <= depth; i++) kputs("  "); colored(C_GREEN, "@world"); kputs(" (you installed it)\n"); }
    fs_node *items[MAXPKG];
    int n = fs_list(p_db, items, MAXPKG), found = in_world(name);
    char names[MAXPKG][32];
    int nn = 0;
    for (int i = 0; i < n && nn < MAXPKG; i++) kstrlcpy(names[nn++], fs_basename(items[i]->path), 32);
    for (int i = 0; i < nn; i++) {
        rec o;
        if (read_rec(names[i], &o)) continue;
        char d[48];
        for (const char *s = o.depends; (s = word(s, d, sizeof d));) {
            atom a;
            if (parse_atom(d, &a) || strcmp(a.name, name)) continue;
            for (int k = 0; k <= depth; k++) kputs("  ");
            char who[80];
            ksnprintf(who, sizeof who, "%s/%s-%s", o.cat, names[i], o.version);
            colored(C_GREEN, who);
            kprintf(" needs %s\n", d);
            found = 1;
            if (depth < 6) cmd_why(names[i], depth + 1);
        }
    }
    if (!found && !depth) kprintf("  nothing! it's an orphan: 'spm depclean' would remove it.\n");
    return 0;
}
static int write_conf(const char *file, const char *data) {
    char path[FS_PATH];
    fs_mkdir_p(p_conf);
    path2(path, p_conf, file);
    return fs_write(path, data, strlen(data)) ? 0 : -1;
}
static int set_pkg_use(const port *pp, int argc, char **argv, int quiet) {
    port P = *pp, *pr = &P;
    char line[256] = "";
    package_use(pr->name, line, sizeof line);
    for (int i = 0; i < argc; i++) {
        const char *f = argv[i] + (argv[i][0] == '+' || argv[i][0] == '-');
        if (flag_index(pr, f) < 0) { fail("%s has no USE flag '%s' (see 'spm use %s')", pr->name, f, pr->name); return 1; }
        char out[256] = "", w[24];
        for (const char *s = line; (s = word(s, w, sizeof w));) {
            const char *g = w + (w[0] == '+' || w[0] == '-');
            if (strcmp(g, f)) append(out, sizeof out, w);
        }
        append(out, sizeof out, argv[i][0] == '+' ? argv[i] + 1 : argv[i]);
        kstrlcpy(line, out, sizeof line);
    }
    /* rewrite package.use: every other line as it was, then this package's */
    char data[2048] = "";
    for (const char *s = pkguse_buf; *s;) {
        const char *ls = s;
        while (*s && *s != '\n') s++;
        size_t l = (size_t)(s - ls);
        if (*s) s++;
        char first[64], tmp[256];
        if (l >= sizeof tmp) continue;
        memcpy(tmp, ls, l); tmp[l] = 0;
        atom a;
        if (word(tmp, first, sizeof first) && first[0] != '#' && !parse_atom(first, &a) && !strcmp(a.name, pr->name)) continue;
        size_t o = strlen(data);
        if (o + l + 2 < sizeof data) { memcpy(data + o, ls, l); data[o + l] = '\n'; data[o + l + 1] = 0; }
    }
    size_t o = strlen(data);
    ksnprintf(data + o, sizeof data - o, "%s/%s %s\n", pr->cat, pr->name, line);
    if (write_conf("package.use", data)) { fail("could not write %s/package.use", p_conf); return 1; }
    kstrlcpy(pkguse_buf, data, sizeof pkguse_buf);
    char u[96];
    use_string(pr, port_use(pr), u, sizeof u);
    einfo("%s/%s: USE=\"%s\"%s", pr->cat, pr->name, u, quiet ? " (saved in package.use)" : "");
    if (!quiet && is_installed(pr->name)) einfo("run 'spm update' to rebuild it with the new flags");
    return 0;
}
static int cmd_use(int argc, char **argv) {
    if (!argc) {
        kprintf("global USE (%s/make.slop): \"%s\"\n", p_conf, g_use);
        kprintf("per-package (%s/package.use):\n%s", p_conf, pkguse_buf[0] ? pkguse_buf : "  (none)\n");
        kputs("\nflags in the ports tree:\n");
        fs_node *items[MAXPKG];
        int n = fs_list(p_ports, items, MAXPKG);
        for (int i = 0; i < n; i++) {
            port p;
            if (!items[i]->dir || parse_port(items[i]->path, &p, 1)) continue;
            uint32_t m = port_use(&p);
            for (int f = 0; f < p.nflags; f++) {
                char w[24];
                ksnprintf(w, sizeof w, "%c%-13s", m >> f & 1 ? '+' : '-', p.flag[f]);
                kprintf("  %-14s ", p.name);
                colored(m >> f & 1 ? C_RED : C_BLUE, w);
                kprintf("  %s\n", p.fdesc[f]);
            }
        }
        kputs("\nchange them: spm use <pkg> +flag -flag   or for everything: spm use --global +flag\n");
        return 0;
    }
    if (!strcmp(argv[0], "--global")) {
        char nu[256];
        kstrlcpy(nu, g_use, sizeof nu);
        for (int i = 1; i < argc; i++) {
            const char *f = argv[i] + (argv[i][0] == '+' || argv[i][0] == '-');
            if (!valid_flag(f) && strcmp(f, "*")) { fail("bad flag '%s'", argv[i]); return 1; }
            /* drop any earlier mention of the flag, then add this one */
            char out[256] = "", w[24];
            for (const char *s = nu; (s = word(s, w, sizeof w));) {
                const char *g = w + (w[0] == '+' || w[0] == '-');
                if (strcmp(g, f)) append(out, sizeof out, w);
            }
            append(out, sizeof out, argv[i][0] == '+' ? argv[i] + 1 : argv[i]);
            kstrlcpy(nu, out, sizeof nu);
        }
        /* keep the rest of make.slop as it is */
        char path[FS_PATH], data[2048] = "";
        path2(path, p_conf, "make.slop");
        fs_node *f = fs_lookup(path);
        int put = 0;
        if (f && !f->dir) {
            for (const char *s = f->data; *s;) {
                const char *ls = s;
                while (*s && *s != '\n') s++;
                size_t l = (size_t)(s - ls);
                if (*s) s++;
                size_t o = strlen(data);
                if (l >= 4 && !strncmp(ls, "USE=", 4)) { ksnprintf(data + o, sizeof data - o, "USE=\"%s\"\n", nu); put = 1; }
                else if (o + l + 2 < sizeof data) { memcpy(data + o, ls, l); data[o + l] = '\n'; data[o + l + 1] = 0; }
            }
        }
        if (!put) { size_t o = strlen(data); ksnprintf(data + o, sizeof data - o, "USE=\"%s\"\n", nu); }
        if (write_conf("make.slop", data)) { fail("could not write %s", path); return 1; }
        kstrlcpy(g_use, nu, sizeof g_use);
        einfo("global USE=\"%s\"", nu);
        einfo("run 'spm update' to rebuild what that changes");
        return 0;
    }
    port p;
    if (find_port_any(argv[0], &p)) { no_such(argv[0]); return 1; }
    if (argc == 1) {
        uint32_t m = port_use(&p);
        if (!p.nflags) { kprintf("%s has no USE flags\n", p.name); return 0; }
        kprintf("USE flags for %s/%s-%s:\n", p.cat, p.name, p.version);
        for (int i = 0; i < p.nflags; i++) {
            char w[24];
            ksnprintf(w, sizeof w, "%c%-13s", m >> i & 1 ? '+' : '-', p.flag[i]);
            kputs("  ");
            colored(m >> i & 1 ? C_RED : C_BLUE, w);
            kprintf("%s (default: %s)\n", p.fdesc[i], p.fdef[i] ? "on" : "off");
        }
        return 0;
    }
    return set_pkg_use(&p, argc - 1, argv + 1, 0);
}
static int cmd_verify(int argc, char **argv) {
    fs_node *items[MAXPKG];
    char names[MAXPKG][32];
    int nn = 0, bad = 0;
    if (argc) for (int i = 0; i < argc && nn < MAXPKG; i++) kstrlcpy(names[nn++], argv[i], 32);
    else {
        int n = fs_list(p_db, items, MAXPKG);
        for (int i = 0; i < n; i++) kstrlcpy(names[nn++], fs_basename(items[i]->path), 32);
    }
    if (!nn) { kputs("nothing installed to verify\n"); return 0; }
    for (int i = 0; i < nn; i++) {
        rec r;
        if (read_rec(names[i], &r)) { fail("%s is not installed", names[i]); bad++; continue; }
        char h[20], label[96];
        if (!strcmp(r.type, "meta")) {
            ksnprintf(label, sizeof label, "%s/%s-%s", r.cat, names[i], r.version);
            kprintf(" * %-28s ", label);
            colored(C_GREEN, "ok       ");
            colored(C_GREY, "(a set: no files of its own)\n");
            continue;
        }
        int st = file_hash(r.file, h);
        ksnprintf(label, sizeof label, "%s/%s-%s", r.cat, names[i], r.version);
        kprintf(" * %-28s ", label);
        if (st) { colored(C_RED, "MISSING  "); bad++; }
        else if (r.filehash[0] && strcmp(h, r.filehash)) { colored(C_YELLOW, "MODIFIED "); bad++; }
        else colored(C_GREEN, "ok       ");
        colored(C_GREY, r.file);
        kputc('\n');
    }
    if (bad) kprintf("%d problem%s. 'spm reinstall <pkg>' puts the real slop back.\n", bad, bad == 1 ? "" : "s");
    else kprintf("all %d package%s intact. the slop is exactly as built.\n", nn, nn == 1 ? "" : "s");
    return bad ? 1 : 0;
}
static int cmd_history(const char *filter) {
    fs_node *f = fs_lookup(log_path);
    if (!f || f->dir || !f->size) { kputs("no history yet: nothing has been slopped on this machine.\n"); return 0; }
    char *data = kstrdup(f->data);
    if (!data) return 1;
    int shown = 0, merges = 0;
    uint32_t total = 0;
    for (char *s = data; *s;) {
        char *ls = s;
        while (*s && *s != '\n') s++;
        if (*s) *s++ = 0;
        char *f1 = strchr(ls, '|'), *f2 = f1 ? strchr(f1 + 1, '|') : 0, *f3 = f2 ? strchr(f2 + 1, '|') : 0;
        if (!f3) continue;
        *f1 = *f2 = *f3 = 0;
        const char *act = f1 + 1, *what = f2 + 1;
        if (filter && !strstr(what, filter)) continue;
        time_t t = (time_t)strtoul(ls, 0, 10);
        struct tm tm;
        localtime_r(&t, &tm);
        uint32_t ms = (uint32_t)strtoul(f3 + 1, 0, 10);
        kprintf("%04d-%02d-%02d %02d:%02d:%02d ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
        if (!strcmp(act, "merge")) {
            colored(C_GREEN, ">>> ");
            kprintf("%-30s merge time: %u.%us\n", what, ms / 1000, ms % 1000 / 100);
            merges++; total += ms;
        } else { colored(C_RED, "<<< "); kprintf("%s\n", what); }
        shown++;
    }
    kfree(data);
    if (!shown) kputs("no history for that\n");
    else if (merges) kprintf("\n%d merge%s, %u.%us of slopping in total\n", merges, merges == 1 ? "" : "s", total / 1000, total % 1000 / 100);
    return 0;
}
static int manifest_for(const char *dir, int write, int *nfiles) {
    fs_node *items[MAXPKG];
    char names[MAXPKG][64];
    int n = fs_list(dir, items, MAXPKG), k = 0;
    for (int i = 0; i < n && k < MAXPKG; i++)
        if (!items[i]->dir && strcmp(fs_basename(items[i]->path), "Manifest")) kstrlcpy(names[k++], fs_basename(items[i]->path), 64);
    char buf[4096] = "";
    for (int i = 0; i < k; i++) {
        char p[FS_PATH], h[20];
        path2(p, dir, names[i]);
        fs_node *f = fs_lookup(p);
        if (!f) continue;
        hex64(fnv(FNV0, f->data, f->size), h);
        size_t o = strlen(buf);
        ksnprintf(buf + o, sizeof buf - o, "%s %s %u FNV64 %s\n", strcmp(names[i], "SLOPBUILD") ? "SRC" : "SLOP", names[i], (uint32_t)f->size, h);
    }
    if (nfiles) *nfiles = k;
    if (!write) return 0;
    char mp[FS_PATH];
    path2(mp, dir, "Manifest");
    return fs_write(mp, buf, strlen(buf)) ? 0 : -1;
}
static int cmd_manifest(const char *arg) {
    char dir[FS_PATH];
    if (fs_resolve(arg, dir)) { fail("bad path"); return 1; }
    port p;
    if (parse_port(dir, &p, 0)) return 1;
    int nf;
    if (manifest_for(dir, 1, &nf)) { fail("could not write %s/Manifest", dir); return 1; }
    einfo("wrote %s/Manifest (%d files)", dir, nf);
    return 0;
}
static int cmd_sync(void) {
    emsg("Syncing repository '%s' into '%s'...", REPO, p_ports);
    emsg("Starting rsync with rsync://rsync.slop.zone/%s (it's local: the slop never left the building)", REPO);
    nap(200);
    kputs("receiving incremental file list\n");
    fs_node *items[MAXPKG];
    char dirs[MAXPKG][FS_PATH];
    int n = fs_list(p_ports, items, MAXPKG), nd = 0;
    for (int i = 0; i < n; i++) if (items[i]->dir) kstrlcpy(dirs[nd++], items[i]->path, FS_PATH);
    int ok = 0, badn = 0, missing = 0, files = 0;
    uint32_t bytes = 0;
    for (int i = 0; i < nd; i++) {
        port p;
        int nf = 0;
        if (parse_port(dirs[i], &p, 1)) continue;
        manifest_for(dirs[i], 0, &nf);
        files += nf;
        fs_node *fl[MAXPKG];
        int m = fs_list(dirs[i], fl, MAXPKG);
        for (int j = 0; j < m; j++) if (!fl[j]->dir) bytes += (uint32_t)fl[j]->size;
        char mp[FS_PATH];
        path2(mp, dirs[i], "Manifest");
        fs_node *mf = fs_lookup(mp);
        int good = -1;
        if (mf && !mf->dir) {
            good = 1;
            char *mcopy = kstrdup(mf->data);
            for (char *s = mcopy; s && *s;) {
                char *ls = s;
                while (*s && *s != '\n') s++;
                if (*s) *s++ = 0;
                char kind[8], fname[64], size[16], algo[8], hex[24], fp[FS_PATH], h[20], sz[16];
                const char *q = ls;
                if (!(q = word(q, kind, sizeof kind)) || !(q = word(q, fname, sizeof fname)) || !(q = word(q, size, sizeof size))
                    || !(q = word(q, algo, sizeof algo)) || !(q = word(q, hex, sizeof hex))) continue;
                path2(fp, dirs[i], fname);
                fs_node *f = fs_lookup(fp);
                if (!f || f->dir) { good = 0; continue; }
                hex64(fnv(FNV0, f->data, f->size), h);
                ksnprintf(sz, sizeof sz, "%u", (uint32_t)f->size);
                if (strcmp(h, hex) || strcmp(sz, size)) good = 0;
            }
            kfree(mcopy);
        }
        char nm[64];
        ksnprintf(nm, sizeof nm, "%s/%s/", p.cat, p.name);
        kprintf("%-28s", nm);
        if (good == 1) { colored(C_GREEN, "Manifest ok\n"); ok++; }
        else if (good == 0) { colored(C_RED, "Manifest MISMATCH\n"); badn++; }
        else { colored(C_YELLOW, "no Manifest\n"); missing++; }
        nap(15);
    }
    kprintf("\nNumber of files: %d (ports: %d)\nTotal file size: %u bytes\n", files, ok + badn + missing, bytes);
    kprintf("Manifests: %d ok, %d failed, %d missing\n", ok, badn, missing);
    time_t t = time(0);
    struct tm tm;
    localtime_r(&t, &tm);
    char stamp[64];
    ksnprintf(stamp, sizeof stamp, "%04d-%02d-%02d %02d:%02d:%02d\n", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    fs_write(stamp_path, stamp, strlen(stamp));
    if (badn) { eerror("%d port%s failed verification. don't build them until you know why.", badn, badn == 1 ? "" : "s"); }
    kputs("=== ");
    kprintf("Sync completed for %s\n", REPO);
    news_notice();
    return badn ? 1 : 0;
}
static int cmd_news(const char *arg) {
    int all = arg && !strcmp(arg, "all");
    int shown = 0;
    for (int i = 0; i < NNEWS; i++) {
        int read = news_read(i);
        if (read && !all) continue;
        colored(C_GREEN, "\n * ");
        colored(C_WHITE, news[i].title);
        kprintf("\n   %s  (%s)\n\n", news[i].date, news[i].id);
        kputs(news[i].body);
        kputc('\n');
        if (!read) { char l[64]; ksnprintf(l, sizeof l, "%s\n", news[i].id); fs_mkdir_p(p_spm); fs_append(news_path, l, strlen(l)); }
        shown++;
    }
    if (!shown) {
        kputs("no unread news. all news items:\n");
        for (int i = 0; i < NNEWS; i++) kprintf("  %s  %s\n", news[i].date, news[i].title);
        kputs("(spm news all: read them again)\n");
    }
    return 0;
}
static int cmd_clean(void) {
    fs_node *items[MAXPKG];
    char names[MAXPKG][FS_PATH];
    int n = fs_list(cache_dir, items, MAXPKG), k = 0;
    uint32_t bytes = 0;
    for (int i = 0; i < n; i++) if (!items[i]->dir) { bytes += (uint32_t)items[i]->size; kstrlcpy(names[k++], items[i]->path, FS_PATH); }
    for (int i = 0; i < k; i++) fs_remove(names[i]);
    einfo("removed %d binary package%s (%u bytes) from the slopcache", k, k == 1 ? "" : "s", bytes);
    return 0;
}
static int cmd_new(const char *name) {
    if (!valid_name(name)) { fail("bad package name '%s' (letters, digits, '-', '_')", name); return 1; }
    char dir[FS_PATH], path[FS_PATH], buf[600];
    path2(dir, p_myports, name);
    if (fs_lookup(dir)) { fail("%s already exists", dir); return 1; }
    if (fs_mkdir_p(dir)) { fail("could not create %s", dir); return 1; }
    path2(path, dir, "SLOPBUILD");
    ksnprintf(buf, sizeof buf, "name=%s\nversion=0.1\ntype=bin\ncategory=local\ndescription=my very own slop\n"
              "depends=libascii\nsources=main.slop\nuse=+banner\nuse.banner=print a big banner first\nauthor=you\n", name);
    fs_write(path, buf, strlen(buf));
    path2(path, dir, "main.slop");
    ksnprintf(buf, sizeof buf, "use libascii\n\nif USE_banner then print banner(\"%s\") end\nprint \"Hello from my own package!\"\n", name);
    fs_write(path, buf, strlen(buf));
    kprintf("created port %s\n  edit it:  edit %s/main.slop\n  build it: spm build %s\n  run it:   %s\n", dir, dir, dir, name);
    return 0;
}
static int cmd_build(const char *dirarg) {
    char dir[FS_PATH];
    if (fs_resolve(dirarg, dir)) { fail("bad path"); return 1; }
    port p;
    if (parse_port(dir, &p, 0)) return 1;
    mln = 0; stkn = 0;
    calc_deps();
    if (resolve(&p, 1, 0)) { kputs("spm: nothing was slopped. fix the error above and try again.\n"); return 1; }
    if (ml_index(p.name) >= 0) ml[ml_index(p.name)].target = 1;
    return run_merge("slopped");
}

static void usage(void) {
    kprintf("spm %s - the Slop Package Manager (source-based, artisanal, free-range)\n\n", SPM_VERSION);
    kputs("  spm install <pkg>...   resolve, build from source, install (alias: emerge)\n"
          "  spm update             bring @world up to date: versions, USE, sources, relinks\n"
          "  spm remove <pkg>...    uninstall (alias: unmerge)\n"
          "  spm depclean           remove what nothing in @world needs anymore\n"
          "  spm reinstall <pkg>    rebuild and reinstall\n"
          "  spm list [category]    the ports tree (spm categories: by category)\n"
          "  spm search <word>      search names, categories, descriptions\n"
          "  spm info [pkg]         a port in detail, or spm's own setup\n"
          "  spm use [pkg [+f -f]]  show or set USE flags (--global for all ports)\n"
          "  spm tree <pkg>         its dependency tree\n"
          "  spm why <pkg>          what needs an installed package\n"
          "  spm installed | world  what's installed, what you asked for\n"
          "  spm verify [pkg]       check installed files against what was built\n"
          "  spm history [pkg]      every merge and unmerge, with merge times\n"
          "  spm sync               verify the ports tree's Manifests\n"
          "  spm news               read the news\n"
          "  spm clean              empty the slopcache (binary packages)\n");
    kprintf("  spm new <name>         start your own port (in %s)\n", p_myports);
    kputs("  spm build <dir>        build and install a port from any directory\n"
          "  spm manifest <dir>     write a port's Manifest\n\n"
          "options: -p/--pretend  -a/--ask  -1/--oneshot  -f/--fast (no dramatic pauses)\n"
          "         --use=\"+flag -flag\"  --nocache  -v/--verbose\n");
    if (slop_hosted) kprintf("\nports: %s\nprograms go to %s, libraries to %s\n", p_ports, p_bin, p_lib);
}

int spm_main(int argc, char **argv) {
    fs_mkdir_p(p_db); fs_mkdir_p(p_bin); fs_mkdir_p(p_lib); fs_mkdir_p(p_spm);
    path2(world_path, p_spm, "world");
    path2(log_path, p_spm, "spm.log");
    path2(cache_dir, p_spm, "packages");
    path2(news_path, p_spm, "news-read");
    path2(stamp_path, p_spm, "timestamp");
    o_fast = o_pretend = o_ask = o_oneshot = o_verbose = o_nocache = 0;
    o_use[0] = 0;
    load_config();
    world_load();
    if (!fs_lookup(world_path)) {
        /* first run of spm 2: whatever programs are installed were asked for */
        fs_node *items[MAXPKG];
        int n = fs_list(p_db, items, MAXPKG);
        char names[MAXPKG][32];
        int k = 0;
        for (int i = 0; i < n; i++) kstrlcpy(names[k++], fs_basename(items[i]->path), 32);
        for (int i = 0; i < k; i++) { rec r; if (!read_rec(names[i], &r) && !strcmp(r.type, "bin")) world_add(names[i]); }
        world_save();
    }

    /* options can go anywhere, except among the flags of `spm use` */
    char *args[64];
    int na = 0, is_use = 0;
    for (int i = 1; i < argc && na < 64; i++) {
        char *a = argv[i];
        if (!is_use && a[0] == '-' && a[1]) {
            if (!strcmp(a, "-f") || !strcmp(a, "--fast")) { o_fast = 1; continue; }
            if (!strcmp(a, "-p") || !strcmp(a, "--pretend")) { o_pretend = 1; continue; }
            if (!strcmp(a, "-a") || !strcmp(a, "--ask")) { o_ask = 1; continue; }
            if (!strcmp(a, "-1") || !strcmp(a, "--oneshot")) { o_oneshot = 1; continue; }
            if (!strcmp(a, "-v") || !strcmp(a, "--verbose")) { o_verbose = 1; continue; }
            if (!strcmp(a, "--nocache")) { o_nocache = 1; continue; }
            if (!strncmp(a, "--use=", 6)) { kstrlcpy(o_use, a + 6, sizeof o_use); continue; }
            if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(); return 0; }
            if (!na) {
                /* combined short options: -pv, -av1 */
                int good = 1;
                for (const char *c = a + 1; *c; c++) if (!strchr("fpav1", *c)) good = 0;
                if (good) {
                    for (const char *c = a + 1; *c; c++)
                        switch (*c) { case 'f': o_fast = 1; break; case 'p': o_pretend = 1; break; case 'a': o_ask = 1; break;
                                      case '1': o_oneshot = 1; break; default: o_verbose = 1; }
                    continue;
                }
            }
        }
        if (!na && !strcmp(a, "use")) is_use = 1;
        args[na++] = a;
    }
    const char *c = na ? args[0] : "help";
    char **rest = args + 1;
    int nr = na ? na - 1 : 0;
    if (!strcmp(c, "list")) return cmd_list(nr ? rest[0] : 0);
    if (!strcmp(c, "categories") || !strcmp(c, "cats")) return cmd_categories();
    if (!strcmp(c, "search")) { if (!nr) { kputs("usage: spm search <word>\n"); return 1; } return cmd_search(rest[0]); }
    if (!strcmp(c, "installed")) return cmd_installed();
    if (!strcmp(c, "world")) return cmd_world();
    if (!strcmp(c, "info")) return nr ? cmd_info(rest[0]) : system_info();
    if (!strcmp(c, "install") || !strcmp(c, "emerge")) {
        if (nr == 1 && (!strcmp(rest[0], "@world") || !strcmp(rest[0], "world"))) return cmd_update();
        return cmd_install(nr, rest, 0);
    }
    if (!strcmp(c, "reinstall")) return cmd_install(nr, rest, 1);
    if (!strcmp(c, "update") || !strcmp(c, "upgrade")) return cmd_update();
    if (!strcmp(c, "remove") || !strcmp(c, "unmerge")) return cmd_remove(nr, rest);
    if (!strcmp(c, "depclean")) return cmd_depclean();
    if (!strcmp(c, "tree")) {
        if (!nr) { kputs("usage: spm tree <package>\n"); return 1; }
        port p;
        if (find_port_any(rest[0], &p)) { no_such(rest[0]); return 1; }
        tree(p.name, "", 1, 0, 1);
        return 0;
    }
    if (!strcmp(c, "why")) { if (!nr) { kputs("usage: spm why <package>\n"); return 1; } return cmd_why(rest[0], 0); }
    if (!strcmp(c, "use")) return cmd_use(nr, rest);
    if (!strcmp(c, "verify")) return cmd_verify(nr, rest);
    if (!strcmp(c, "history")) return cmd_history(nr ? rest[0] : 0);
    if (!strcmp(c, "sync")) return cmd_sync();
    if (!strcmp(c, "news")) return cmd_news(nr ? rest[0] : 0);
    if (!strcmp(c, "clean")) return cmd_clean();
    if (!strcmp(c, "build")) { if (!nr) { kputs("usage: spm build <port-directory>\n"); return 1; } return cmd_build(rest[0]); }
    if (!strcmp(c, "manifest")) { if (!nr) { kputs("usage: spm manifest <port-directory>\n"); return 1; } return cmd_manifest(rest[0]); }
    if (!strcmp(c, "new")) { if (!nr) { kputs("usage: spm new <name>\n"); return 1; } return cmd_new(rest[0]); }
    if (strcmp(c, "help")) fail("unknown command '%s'", c);
    usage();
    return strcmp(c, "help") ? 1 : 0;
}

int spm_list_ports(spm_pkg *out, int max) {
    fs_node *items[MAXPKG];
    int n = fs_list(p_ports, items, MAXPKG), k = 0;
    for (int i = 0; i < n && k < max; i++) {
        port p;
        if (!items[i]->dir || parse_port(items[i]->path, &p, 1)) continue;
        spm_pkg *o = &out[k++];
        kstrlcpy(o->name, p.name, sizeof o->name);
        kstrlcpy(o->version, p.version, sizeof o->version);
        kstrlcpy(o->type, p.type, sizeof o->type);
        kstrlcpy(o->desc, p.desc, sizeof o->desc);
        kstrlcpy(o->depends, p.depends, sizeof o->depends);
        o->installed = is_installed(p.name);
    }
    return k;
}
