#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "paths.h"
#include "lib.h"

#ifdef SLOP_HOST
int slop_hosted = 1;
#else
int slop_hosted = 0;
#endif
int p_bin_on_path = 1;
const char *p_ports = "/usr/ports", *p_bin = "/usr/local/bin", *p_lib = "/lib", *p_db = "/var/spm", *p_spm = "/var/lib/spm", *p_conf = "/etc/spm",
           *p_myports = "/home/ports", *p_home = "/home", *p_doc = "/usr/share/doc/slopscript.txt",
           *p_self = "/usr/bin/slopsh", *p_slopscript = "/usr/bin/slopscript", *p_slopde = "/usr/bin/slopde", *p_data = "/usr/share/slopos";

static const char *join(const char *a, const char *b) {
    size_t n = strlen(a) + strlen(b) + 2;
    char *s = malloc(n);
    ksnprintf(s, n, "%s/%s", a, b);
    return s;
}
static char *dir_of(const char *p) {
    char *d = kstrdup(p), *s = strrchr(d, '/');
    if (s && s != d) *s = 0; else if (s) s[1] = 0;
    return d;
}

void paths_init(void) {
    if (!slop_hosted) return;
    /* this binary: <prefix>/bin/slopsh, so the data is in <prefix>/share/slopos */
    static char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) { exe[n] = 0; p_self = exe; }
    char *bindir = dir_of(p_self);
    p_slopscript = join(bindir, "slopscript");
    p_slopde = join(bindir, "slopde");
    const char *data = getenv("SLOP_DATA");      /* for running straight out of a build tree */
    p_data = data && *data ? data : join(dir_of(bindir), "share/slopos");
    p_ports = join(p_data, "ports");
    p_doc = join(p_data, "doc/slopscript.txt");

    const char *home = getenv("HOME");
    p_home = home && *home ? home : "/tmp";
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *state = join(xdg && *xdg == '/' ? xdg : join(p_home, ".local/share"), "slopos");
    p_lib = join(state, "lib");
    p_db = join(state, "installed");
    p_spm = join(state, "spm");
    const char *xc = getenv("XDG_CONFIG_HOME");
    p_conf = join(xc && *xc == '/' ? xc : join(p_home, ".config"), "spm");
    p_myports = join(state, "ports");
    p_bin = join(p_home, ".local/bin");

    /* make sure what spm installs is on PATH for everything we start */
    const char *path = getenv("PATH");
    if (!path) path = "/usr/local/bin:/usr/bin:/bin";
    size_t bl = strlen(p_bin);
    int have = 0;
    for (const char *s = path; *s;) {
        const char *e = strchr(s, ':');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        if (l == bl && !strncmp(s, p_bin, l)) have = 1;
        s += l + (e ? 1 : 0);
    }
    p_bin_on_path = have;
    if (!have) {
        size_t m = bl + strlen(path) + 2;
        char *np = malloc(m);
        ksnprintf(np, m, "%s:%s", p_bin, path);
        setenv("PATH", np, 1);
    }
}
