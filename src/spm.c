/* spm: the Slop Package Manager. Source-based: every package is built from
 * its port (SLOPBUILD + SlopScript sources) at install time. */
#include "spm.h"
#include "lib.h"
#include "console.h"
#include "fs.h"
#include "slopscript.h"

#define PORTS "/usr/ports"
#define DB    "/var/spm"
#define MAXPKG 64

typedef struct {
    char name[32], version[16], type[8], desc[96], depends[128], sources[128], author[48];
    char dir[FS_PATH];
} port;

static void heading(const char *s) {
    uint8_t c = console_get_color();
    console_set_color(0x0E); kputs("==> "); console_set_color(0x0F); kputs(s); kputc('\n');
    console_set_color(c);
}
static void step(const char *fmt, const char *a, const char *b) {
    uint8_t c = console_get_color();
    console_set_color(0x0B); kputs("  -> "); console_set_color(c);
    kprintf(fmt, a, b);
    kputc('\n');
}
static void fail(const char *fmt, const char *a, const char *b) {
    uint8_t c = console_get_color();
    console_set_color(0x0C); kputs("spm: error: "); console_set_color(c);
    kprintf(fmt, a, b);
    kputc('\n');
}

static int valid_name(const char *s) {
    if (!*s || strlen(s) >= 32) return 0;
    for (; *s; s++) if (!(kisalpha(*s) || kisdigit(*s) || *s == '-')) return 0;
    return 1;
}

/* Parse key=value lines into a port. Returns 0 on success. */
static int parse_port(const char *dir, port *p, int quiet) {
    char path[FS_PATH];
    memset(p, 0, sizeof *p);
    kstrlcpy(p->dir, dir, FS_PATH);
    kstrlcpy(p->type, "bin", sizeof p->type);
    ksnprintf(path, sizeof path, "%s/SLOPBUILD", dir);
    fs_node *f = fs_lookup(path);
    if (!f || f->dir) { if (!quiet) fail("no SLOPBUILD in %s%s", dir, ""); return -1; }
    const char *s = f->data;
    while (*s) {
        const char *ls = s;
        while (*s && *s != '\n') s++;
        size_t n = (size_t)(s - ls);
        if (*s) s++;
        if (!n || ls[0] == '#') continue;
        const char *eq = 0;
        for (size_t i = 0; i < n; i++) if (ls[i] == '=') { eq = ls + i; break; }
        if (!eq) continue;
        char key[16], valb[128];
        size_t kl = (size_t)(eq - ls), vl = n - kl - 1;
        if (kl >= sizeof key) continue;
        memcpy(key, ls, kl); key[kl] = 0;
        if (vl >= sizeof valb) vl = sizeof valb - 1;
        memcpy(valb, eq + 1, vl); valb[vl] = 0;
        if (!strcmp(key, "name")) kstrlcpy(p->name, valb, sizeof p->name);
        else if (!strcmp(key, "version")) kstrlcpy(p->version, valb, sizeof p->version);
        else if (!strcmp(key, "type")) kstrlcpy(p->type, valb, sizeof p->type);
        else if (!strcmp(key, "description")) kstrlcpy(p->desc, valb, sizeof p->desc);
        else if (!strcmp(key, "depends")) kstrlcpy(p->depends, valb, sizeof p->depends);
        else if (!strcmp(key, "sources")) kstrlcpy(p->sources, valb, sizeof p->sources);
        else if (!strcmp(key, "author")) kstrlcpy(p->author, valb, sizeof p->author);
    }
    if (!valid_name(p->name)) { if (!quiet) fail("%s/SLOPBUILD: missing or invalid name%s", dir, ""); return -1; }
    if (strcmp(p->type, "bin") && strcmp(p->type, "lib")) { if (!quiet) fail("%s: type must be bin or lib%s", p->name, ""); return -1; }
    if (!p->sources[0]) { if (!quiet) fail("%s: no sources listed%s", p->name, ""); return -1; }
    if (!p->version[0]) kstrlcpy(p->version, "0.0", sizeof p->version);
    return 0;
}
static int find_port(const char *name, port *p) {
    char dir[FS_PATH];
    if (!valid_name(name)) return -1;
    ksnprintf(dir, sizeof dir, PORTS "/%s", name);
    return parse_port(dir, p, 1);
}
static fs_node *installed(const char *name) {
    char path[FS_PATH];
    ksnprintf(path, sizeof path, DB "/%s", name);
    return fs_lookup(path);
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
/* iterate space-separated words */
static const char *word(const char *s, char *out, size_t n) {
    while (*s == ' ' || *s == ',') s++;
    if (!*s) return 0;
    size_t i = 0;
    while (*s && *s != ' ' && *s != ',') { if (i + 1 < n) out[i++] = *s; s++; }
    out[i] = 0;
    return s;
}

/* ---------- build ---------- */
static char stack_names[16][32];
static int stack_n;
static int installed_now;

static int build(port *p, int force);

static int build_deps(port *p) {
    char d[32];
    for (const char *s = p->depends; (s = word(s, d, sizeof d));) {
        for (int i = 0; i < stack_n; i++)
            if (!strcmp(stack_names[i], d)) { fail("dependency cycle: %s <-> %s", p->name, d); return -1; }
        if (installed(d)) continue;
        port dp;
        if (find_port(d, &dp)) { fail("%s needs '%s', which isn't in the ports tree", p->name, d); return -1; }
        if (build(&dp, 0)) return -1;
    }
    return 0;
}

static int build(port *p, int force) {
    if (!force && installed(p->name)) return 0;
    if (stack_n == 16) { fail("dependency chain too deep%s%s", "", ""); return -1; }
    kstrlcpy(stack_names[stack_n++], p->name, 32);
    int r = build_deps(p);
    stack_n--;
    if (r) return -1;

    char title[96];
    ksnprintf(title, sizeof title, "Building %s %s (%s)", p->name, p->version, p->type);
    heading(title);
    step("source: %s%s", p->dir, "");

    /* concatenate sources */
    size_t cap = 1024, len = 0;
    char *src = kmalloc(cap);
    if (!src) { fail("out of memory%s%s", "", ""); return -1; }
    src[0] = 0;
    char fname[48], path[FS_PATH];
    int nfiles = 0, lines = 0;
    for (const char *s = p->sources; (s = word(s, fname, sizeof fname));) {
        ksnprintf(path, sizeof path, "%s/%s", p->dir, fname);
        fs_node *f = fs_lookup(path);
        if (!f || f->dir) { fail("missing source file %s%s", path, ""); kfree(src); return -1; }
        if (len + f->size + 2 > cap) {
            cap = (len + f->size + 2) * 2;
            char *s2 = krealloc(src, cap);
            if (!s2) { fail("out of memory%s%s", "", ""); kfree(src); return -1; }
            src = s2;
        }
        memcpy(src + len, f->data, f->size);
        len += f->size;
        src[len++] = '\n';
        src[len] = 0;
        for (size_t i = 0; i < f->size; i++) lines += f->data[i] == '\n';
        nfiles++;
    }
    char nbuf[16], lbuf[16];
    ksnprintf(nbuf, sizeof nbuf, "%d", nfiles);
    ksnprintf(lbuf, sizeof lbuf, "%d", lines);
    step("compiling %s file(s), %s lines of artisanal SlopScript", nbuf, lbuf);

    char err[200];
    char *linked = slop_link(src, err, sizeof err);
    kfree(src);
    if (!linked) { fail("link failed: %s%s", err, ""); return -1; }
    step("linked against: %s%s", p->depends[0] ? p->depends : "(nothing)", "");
    if (slop_check(linked, p->name, err, sizeof err)) {
        fail("build failed: %s%s", err, "");
        kfree(linked);
        return -1;
    }
    step("syntax check: ok%s%s", "", "");

    char dest[FS_PATH];
    if (!strcmp(p->type, "lib")) ksnprintf(dest, sizeof dest, "/lib/%s.slop", p->name);
    else ksnprintf(dest, sizeof dest, "/bin/%s", p->name);
    fs_node *out = fs_write(dest, linked, strlen(linked));
    kfree(linked);
    if (!out) { fail("could not write %s%s", dest, ""); return -1; }
    step("installed %s%s", dest, "");

    char rec[400];
    ksnprintf(rec, sizeof rec, "name=%s\nversion=%s\ntype=%s\ndepends=%s\nfile=%s\nport=%s\n",
              p->name, p->version, p->type, p->depends, dest, p->dir);
    ksnprintf(path, sizeof path, DB "/%s", p->name);
    if (!fs_write(path, rec, strlen(rec))) { fail("could not record %s in the database", p->name, ""); return -1; }
    installed_now++;
    return 0;
}

/* ---------- commands ---------- */
static int cmd_list(const char *filter) {
    fs_node *items[MAXPKG];
    int n = fs_list(PORTS, items, MAXPKG);
    int shown = 0;
    for (int i = 0; i < n; i++) {
        port p;
        if (!items[i]->dir || parse_port(items[i]->path, &p, 1)) continue;
        if (filter && !strstr(p.name, filter) && !strstr(p.desc, filter)) continue;
        int inst = installed(p.name) != 0;
        uint8_t c = console_get_color();
        console_set_color(inst ? 0x0A : 0x07);
        kprintf("%c %-12s %-6s %-4s ", inst ? '*' : ' ', p.name, p.version, p.type);
        console_set_color(c);
        kprintf("%.52s\n", p.desc);
        shown++;
    }
    if (!shown) kputs(filter ? "no ports match\n" : "the ports tree is empty\n");
    else kputs("(* = installed)\n");
    return 0;
}
static int cmd_installed(void) {
    fs_node *items[MAXPKG];
    int n = fs_list(DB, items, MAXPKG);
    if (!n) { kputs("nothing installed yet. try: spm install slopsay\n"); return 0; }
    for (int i = 0; i < n; i++) {
        char v[16], t[8];
        db_field(items[i], "version", v, sizeof v);
        db_field(items[i], "type", t, sizeof t);
        kprintf("%-12s %-6s %s\n", fs_basename(items[i]->path), v, t);
    }
    return 0;
}
static int cmd_info(const char *name) {
    port p;
    if (find_port(name, &p)) { fail("no such port: %s%s", name, ""); return 1; }
    kprintf("name:        %s\nversion:     %s\ntype:        %s\ndescription: %s\n", p.name, p.version, p.type, p.desc);
    kprintf("depends:     %s\nsources:     %s\nauthor:      %s\nport:        %s\n",
            p.depends[0] ? p.depends : "(none)", p.sources, p.author[0] ? p.author : "anonymous slopper", p.dir);
    kprintf("installed:   %s\n", installed(p.name) ? "yes" : "no");
    return 0;
}
static int install_port(port *p, int force) {
    stack_n = 0;
    installed_now = 0;
    if (!force && installed(p->name)) { kprintf("%s is already installed (use 'spm reinstall %s')\n", p->name, p->name); return 0; }
    if (build(p, 1)) { kputs("spm: nothing was slopped. fix the error above and try again.\n"); return 1; }
    uint8_t c = console_get_color();
    console_set_color(0x0A);
    kprintf("spm: %d package(s) built and installed. ", installed_now);
    console_set_color(c);
    if (!strcmp(p->type, "bin")) kprintf("run it with: %s\n", p->name);
    else kprintf("use it in your programs with: use %s\n", p->name);
    return 0;
}
static int cmd_install(int argc, char **argv, int force) {
    if (argc < 3) { kputs("usage: spm install <package>...\n"); return 1; }
    int rc = 0;
    for (int i = 2; i < argc; i++) {
        port p;
        if (find_port(argv[i], &p)) { fail("no such port: %s (see 'spm list')", argv[i], ""); rc = 1; continue; }
        if (install_port(&p, force)) rc = 1;
    }
    return rc;
}
static int cmd_build(const char *dirarg) {
    char dir[FS_PATH];
    if (fs_resolve(dirarg, dir)) { fail("bad path%s%s", "", ""); return 1; }
    port p;
    if (parse_port(dir, &p, 0)) return 1;
    return install_port(&p, 1);
}
static int cmd_remove(const char *name) {
    fs_node *rec = installed(name);
    if (!rec) { fail("%s is not installed%s", name, ""); return 1; }
    fs_node *items[MAXPKG];
    int n = fs_list(DB, items, MAXPKG);
    for (int i = 0; i < n; i++) {
        char deps[128], d[32];
        db_field(items[i], "depends", deps, sizeof deps);
        for (const char *s = deps; (s = word(s, d, sizeof d));)
            if (!strcmp(d, name)) {
                fail("%s is needed by %s", name, fs_basename(items[i]->path));
                return 1;
            }
    }
    char file[FS_PATH];
    db_field(rec, "file", file, sizeof file);
    if (file[0]) fs_remove(file);
    fs_remove(rec->path);
    kprintf("spm: removed %s. the slop has been un-slopped.\n", name);
    return 0;
}
static int cmd_new(const char *name) {
    if (!valid_name(name)) { fail("bad package name '%s' (letters, digits, '-', '_')", name, ""); return 1; }
    char dir[FS_PATH], path[FS_PATH], buf[512];
    ksnprintf(dir, sizeof dir, "/home/ports/%s", name);
    if (fs_lookup(dir)) { fail("%s already exists", dir, ""); return 1; }
    if (fs_mkdir_p(dir)) { fail("could not create %s", dir, ""); return 1; }
    ksnprintf(path, sizeof path, "%s/SLOPBUILD", dir);
    ksnprintf(buf, sizeof buf, "name=%s\nversion=0.1\ntype=bin\ndescription=my very own slop\ndepends=libascii\nsources=main.slop\nauthor=you\n", name);
    fs_write(path, buf, strlen(buf));
    ksnprintf(path, sizeof path, "%s/main.slop", dir);
    ksnprintf(buf, sizeof buf, "use libascii\n\nprint banner(\"%s\")\nprint \"Hello from my own package!\"\n", name);
    fs_write(path, buf, strlen(buf));
    kprintf("created port %s\n  edit it:  edit %s/main.slop\n  build it: spm build %s\n  run it:   %s\n", dir, dir, dir, name);
    return 0;
}

int spm_main(int argc, char **argv) {
    fs_mkdir_p(DB); fs_mkdir_p("/bin"); fs_mkdir_p("/lib");
    const char *c = argc > 1 ? argv[1] : "help";
    if (!strcmp(c, "list")) return cmd_list(0);
    if (!strcmp(c, "search")) { if (argc < 3) { kputs("usage: spm search <word>\n"); return 1; } return cmd_list(argv[2]); }
    if (!strcmp(c, "installed")) return cmd_installed();
    if (!strcmp(c, "info")) { if (argc < 3) { kputs("usage: spm info <package>\n"); return 1; } return cmd_info(argv[2]); }
    if (!strcmp(c, "install")) return cmd_install(argc, argv, 0);
    if (!strcmp(c, "reinstall")) return cmd_install(argc, argv, 1);
    if (!strcmp(c, "remove")) {
        if (argc < 3) { kputs("usage: spm remove <package>...\n"); return 1; }
        int rc = 0;
        for (int i = 2; i < argc; i++) rc |= cmd_remove(argv[i]);
        return rc;
    }
    if (!strcmp(c, "build")) { if (argc < 3) { kputs("usage: spm build <port-directory>\n"); return 1; } return cmd_build(argv[2]); }
    if (!strcmp(c, "new")) { if (argc < 3) { kputs("usage: spm new <name>\n"); return 1; } return cmd_new(argv[2]); }
    kputs("spm - the Slop Package Manager (source-based, artisanal, free-range)\n\n"
          "  spm list               ports you can install\n"
          "  spm search <word>      search names and descriptions\n"
          "  spm info <pkg>         details about a port\n"
          "  spm install <pkg>...   build from source and install (with dependencies)\n"
          "  spm reinstall <pkg>    rebuild and reinstall\n"
          "  spm remove <pkg>...    uninstall\n"
          "  spm installed          what's installed\n"
          "  spm new <name>         start your own port in /home/ports/<name>\n"
          "  spm build <dir>        build and install a port from any directory\n");
    return strcmp(c, "help") ? 1 : 0;
}
