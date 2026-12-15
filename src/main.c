/* One binary, many names (like BusyBox): slopsh, slopde, spm, slopscript, slopfetch. */
#include "lib.h"
#include "console.h"
#include "fs.h"
#include "timer.h"
#include "shell.h"
#include "spm.h"
#include "slopscript.h"
#include "de.h"
#include "paths.h"
#include <time.h>
#include <unistd.h>

static const char *base(const char *p) {
    const char *b = p;
    for (; *p; p++) if (*p == '/') b = p + 1;
    return *b == '-' ? b + 1 : b;
}
int main(int argc, char **argv) {
    char here;
    stack_top = (uintptr_t)&here;
    paths_init();
    timer_init();
    rng_seed((uint32_t)time(0) ^ (uint32_t)getpid() << 16);
    fs_init();
    const char *me = base(argv[0]);
    if (!strcmp(me, "slopde") || !strcmp(me, "startx")) return de_main(argc, argv);
    if (!strcmp(me, "spm")) { console_init(); return spm_main(argc, argv); }
    if (!strcmp(me, "slopscript")) {
        console_init();
        if (argc < 2) { kputs("usage: slopscript <program.slop> [args...]\n"); return 2; }
        char p[FS_PATH];
        if (fs_resolve(argv[1], p) || !fs_lookup(p)) { kprintf("slopscript: %s: no such file\n", argv[1]); return 127; }
        return shell_run_slop(p, argc - 1, argv + 1);
    }
    if (!strcmp(me, "slopfetch")) { char *v[] = { "slopsh", "-c", "slopfetch", 0 }; return shell_main(3, v); }
    return shell_main(argc, argv);
}
