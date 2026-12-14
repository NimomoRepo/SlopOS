/* slopsh: the SlopOS shell. */
#include "shell.h"
#include "lib.h"
#include "console.h"
#include "fs.h"
#include "io.h"
#include "timer.h"
#include "spm.h"
#include "slopscript.h"
#include "de.h"
#include "fb.h"
#include "rtc.h"
#include "linux.h"

#define MAXARGS 32

static const char *slop_a[] = { "synergistic", "blockchain-native", "AI-powered", "quantum", "artisanal",
    "web-scale", "serverless", "hyper-local", "gluten-free", "military-grade", "cloud-first", "organic" };
static const char *slop_b[] = { "paradigm", "kernel", "vibe", "pipeline", "thought leadership", "monolith",
    "microservice", "content", "synergy", "framework", "dashboard", "roadmap" };
static const char *slop_c[] = { "for the enterprise.", "that nobody asked for.", "at scale.", "with zero tests.",
    "in production.", "generated in 3 seconds.", "now with more slop.", "approved by a committee of one." };
#define N(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void logo(void) {
    uint8_t c = console_get_color();
    console_set_color(0x0A);
    kputs("  ____  _              ___  ____\n"
          " / ___|| | ___  _ __  / _ \\/ ___|\n"
          " \\___ \\| |/ _ \\| '_ \\| | | \\___ \\\n"
          "  ___) | | (_) | |_) | |_| |___) |\n"
          " |____/|_|\\___/| .__/ \\___/|____/\n");
    console_set_color(0x0E);
    kputs("               |_|   " SLOPOS_VERSION " - maximum slop, zero mistakes\n");
    console_set_color(c);
}
void shell_banner(void) { logo(); }

static int parse_args(char *line, char **argv) {
    int argc = 0;
    char *s = line, *d = line;
    while (*s) {
        while (*s == ' ') s++;
        if (!*s) break;
        if (argc == MAXARGS) break;
        argv[argc++] = d;
        int q = 0;
        while (*s && (q || *s != ' ')) {
            if (*s == '"') { q = !q; s++; continue; }
            *d++ = *s++;
        }
        if (*s) s++;
        *d++ = 0;
    }
    return argc;
}

static int resolve_or_complain(const char *cmd, const char *in, char *out) {
    if (fs_resolve(in, out)) { kprintf("%s: path too long\n", cmd); return -1; }
    return 0;
}

static void cmd_help(void) {
    uint8_t c = console_get_color();
    console_set_color(0x0E); kputs("Shell:   "); console_set_color(c);
    kputs("help clear echo color history about slopfetch mem uptime date reboot halt\n");
    console_set_color(0x0E); kputs("Files:   "); console_set_color(c);
    kputs("ls cd pwd cat write append edit rm mkdir\n");
    console_set_color(0x0E); kputs("Slop:    "); console_set_color(c);
    kputs("slop [n]   run <file.slop> [args]   spm <command>   startx\n");
    console_set_color(0x0E); kputs("Linux:   "); console_set_color(c);
    kputs("sh   linux <cmd>   + 400 BusyBox commands (grep sed awk vi find tar ...)\n\n");
    kputs("SlopOS runs real Linux programs: try  sh,  linux ls -la /,  uname -a,  vi\n"
          "Pipes and redirects (| > < ;) are handed to the Linux shell.\n"
          "Packages are built from source by spm:  spm list,  spm install slopsay\n"
          "Write your own SlopScript:  cat /usr/share/doc/slopscript.txt\n"
          "Keys: Tab completes, Up/Down = history, Ctrl-C stops a program, Ctrl-U clears.\n");
}
static void cmd_ls(int argc, char **argv) {
    char dir[FS_PATH];
    if (resolve_or_complain("ls", argc > 1 ? argv[1] : ".", dir)) return;
    fs_node *n = fs_lookup(dir);
    if (!n) { kprintf("ls: %s: no such file or directory\n", argv[1]); return; }
    if (!n->dir) { kprintf("%6u  %s\n", (uint32_t)n->size, n->path); return; }
    static fs_node *items[FS_MAX];
    int cnt = fs_list(dir, items, FS_MAX);
    uint8_t c = console_get_color();
    for (int i = 0; i < cnt; i++) {
        if (items[i]->dir) { console_set_color(0x09); kprintf("     -  %s/\n", fs_basename(items[i]->path)); }
        else { console_set_color(c); kprintf("%6u  %s\n", (uint32_t)items[i]->size, fs_basename(items[i]->path)); }
    }
    console_set_color(c);
}
static void cmd_cd(int argc, char **argv) {
    char dir[FS_PATH];
    if (resolve_or_complain("cd", argc > 1 ? argv[1] : "/home", dir)) return;
    fs_node *n = fs_lookup(dir);
    if (!n || !n->dir) { kprintf("cd: %s: not a directory\n", argc > 1 ? argv[1] : "/home"); return; }
    kstrlcpy(fs_cwd, dir, FS_PATH);
}
static void cmd_cat(int argc, char **argv) {
    if (argc < 2) { kputs("usage: cat <file>...\n"); return; }
    for (int i = 1; i < argc; i++) {
        char p[FS_PATH];
        if (resolve_or_complain("cat", argv[i], p)) continue;
        fs_node *n = fs_lookup(p);
        if (!n) { kprintf("cat: %s: no such file\n", argv[i]); continue; }
        if (n->dir) { kprintf("cat: %s: is a directory\n", argv[i]); continue; }
        kputs(n->data);
        if (n->size && n->data[n->size - 1] != '\n') kputc('\n');
    }
}
static void join(char *out, size_t n, int argc, char **argv, int from) {
    size_t len = 0;
    out[0] = 0;
    for (int i = from; i < argc; i++) {
        size_t l = strlen(argv[i]);
        if (len + l + 2 >= n) break;
        if (i > from) out[len++] = ' ';
        memcpy(out + len, argv[i], l);
        len += l;
        out[len] = 0;
    }
}
/* the raw text after the first `skip` words of a line, quotes and spacing intact */
static const char *raw_tail(const char *line, int skip) {
    const char *s = line;
    for (int i = 0; i < skip; i++) {
        while (*s == ' ') s++;
        int q = 0;
        while (*s && (q || *s != ' ')) { if (*s == '"') q = !q; s++; }
    }
    if (*s == ' ') s++;
    return s;
}
static void cmd_write(int argc, char **argv, const char *line, int append) {
    const char *name = append ? "append" : "write";
    if (argc < 2) { kprintf("usage: %s <file> <text...>\n", name); return; }
    char p[FS_PATH], text[260];
    if (resolve_or_complain(name, argv[1], p)) return;
    kstrlcpy(text, raw_tail(line, 2), sizeof text - 1);
    size_t l = strlen(text);
    text[l++] = '\n'; text[l] = 0;
    int ok = append ? fs_append(p, text, l) == 0 : fs_write(p, text, l) != 0;
    if (!ok) kprintf("%s: can't write %s\n", name, argv[1]);
}
static void cmd_rm(int argc, char **argv) {
    if (argc < 2) { kputs("usage: rm <path>...\n"); return; }
    for (int i = 1; i < argc; i++) {
        char p[FS_PATH];
        if (resolve_or_complain("rm", argv[i], p)) continue;
        int r = fs_remove(p);
        if (r == -1) kprintf("rm: %s: no such file\n", argv[i]);
        else if (r == -2) kprintf("rm: %s: directory not empty\n", argv[i]);
        else if (r == -3) kputs("rm: refusing to delete / (that's too much slop, even for us)\n");
    }
}
static void cmd_mkdir(int argc, char **argv) {
    if (argc < 2) { kputs("usage: mkdir <dir>...\n"); return; }
    for (int i = 1; i < argc; i++) {
        char p[FS_PATH];
        if (resolve_or_complain("mkdir", argv[i], p)) continue;
        if (fs_mkdir_p(p)) kprintf("mkdir: can't create %s\n", argv[i]);
    }
}

/* ---------- edit: a line editor, in the proud tradition of ed ---------- */
#define ED_MAX 400
static void cmd_edit(int argc, char **argv) {
    if (argc < 2) { kputs("usage: edit <file>\n"); return; }
    char p[FS_PATH];
    if (resolve_or_complain("edit", argv[1], p)) return;
    fs_node *n = fs_lookup(p);
    if (n && n->dir) { kprintf("edit: %s is a directory\n", argv[1]); return; }
    char **lines = kcalloc(ED_MAX * sizeof(char *));
    if (!lines) { kputs("edit: out of memory\n"); return; }
    int nl = 0;
    if (n) {
        const char *s = n->data;
        while (*s && nl < ED_MAX) {
            const char *e = s;
            while (*e && *e != '\n') e++;
            lines[nl] = kmalloc((size_t)(e - s) + 1);
            if (lines[nl]) { memcpy(lines[nl], s, (size_t)(e - s)); lines[nl][e - s] = 0; nl++; }
            s = *e ? e + 1 : e;
        }
    }
    kprintf("editing %s (%d lines). type lines to append. commands:\n"
            "  :p print   :d N delete line N   :i N insert before N   :c clear\n"
            "  :w save    :x save and quit     :q quit without saving\n", p, nl);
    int insert_at = -1;
    char buf[200];
    for (;;) {
        if (insert_at >= 0) kprintf("%3d+ ", insert_at + 1);
        else kprintf("%3d> ", nl + 1);
        if (console_readline(buf, sizeof buf) < 0) { kputs("(^C: quit without saving)\n"); break; }
        if (buf[0] == ':' && buf[1]) {
            char c = buf[1];
            int num = 0;
            for (const char *q = buf + 2; *q; q++) if (kisdigit(*q)) num = num * 10 + (*q - '0');
            if (c == 'p') { for (int i = 0; i < nl; i++) kprintf("%3d  %s\n", i + 1, lines[i]); continue; }
            if (c == 'c') { for (int i = 0; i < nl; i++) kfree(lines[i]); nl = 0; insert_at = -1; kputs("cleared\n"); continue; }
            if (c == 'd') {
                if (num < 1 || num > nl) { kputs("no such line\n"); continue; }
                kfree(lines[num - 1]);
                memmove(&lines[num - 1], &lines[num], (size_t)(nl - num) * sizeof(char *));
                nl--; insert_at = -1;
                continue;
            }
            if (c == 'i') {
                if (num < 1 || num > nl) { kputs("no such line\n"); continue; }
                insert_at = num - 1;
                continue;
            }
            if (c == 'w' || c == 'x') {
                size_t total = 0;
                for (int i = 0; i < nl; i++) total += strlen(lines[i]) + 1;
                char *out = kmalloc(total + 1);
                if (!out) { kputs("edit: out of memory\n"); continue; }
                size_t o = 0;
                for (int i = 0; i < nl; i++) { size_t l = strlen(lines[i]); memcpy(out + o, lines[i], l); o += l; out[o++] = '\n'; }
                out[o] = 0;
                if (fs_write(p, out, o)) kprintf("saved %s (%d lines)\n", p, nl);
                else kprintf("edit: can't write %s (does the directory exist?)\n", p);
                kfree(out);
                if (c == 'x') break;
                continue;
            }
            if (c == 'q') break;
            kputs("unknown command (:p :d N :i N :c :w :x :q)\n");
            continue;
        }
        if (nl == ED_MAX) { kputs("file too long\n"); continue; }
        char *l = kstrdup(buf);
        if (!l) { kputs("edit: out of memory\n"); continue; }
        if (insert_at >= 0) {
            memmove(&lines[insert_at + 1], &lines[insert_at], (size_t)(nl - insert_at) * sizeof(char *));
            lines[insert_at++] = l;
        } else lines[nl] = l;
        nl++;
    }
    for (int i = 0; i < nl; i++) kfree(lines[i]);
    kfree(lines);
}

static void cmd_slop(int argc, char **argv) {
    int n = 0;
    if (argc > 1) for (const char *s = argv[1]; kisdigit(*s); s++) n = n * 10 + (*s - '0');
    if (n < 1) n = 1;
    if (n > 20) n = 20;
    while (n--)
        kprintf("> Introducing: %s %s %s\n", slop_a[rng() % N(slop_a)], slop_b[rng() % N(slop_b)], slop_c[rng() % N(slop_c)]);
}
static void cmd_mem(void) {
    size_t total, used;
    int nodes; size_t bytes;
    heap_stats(&total, &used);
    fs_stats(&nodes, &bytes);
    kprintf("heap:   %u KiB used of %u KiB\n", (uint32_t)(used / 1024), (uint32_t)(total / 1024));
    kprintf("slopfs: %d nodes, %u bytes of files\n", nodes, (uint32_t)bytes);
}
static void cmd_uptime(void) {
    uint32_t s = timer_ms() / 1000;
    kprintf("up %u:%02u:%02u, load average: slop, slop, slop\n", s / 3600, (s / 60) % 60, s % 60);
}
static void cmd_fetch(void) {
    size_t total, used;
    heap_stats(&total, &used);
    fs_node *items[64];
    int pk = fs_list("/var/spm", items, 64);
    uint32_t s = timer_ms() / 1000;
    static const char *art[] = {
        "     .-\"\"\"-.     ", "    / .===. \\    ", "    \\/ 6 6 \\/    ", "    ( \\___/ )    ",
        " ___ooo___ooo___ ", "|  S L O P O S  |", "'---------------'", "                 " };
    char info[8][64];
    ksnprintf(info[0], 64, "root@slopbox");
    ksnprintf(info[1], 64, "------------");
    ksnprintf(info[2], 64, "OS: SlopOS %s i386", SLOPOS_VERSION);
    ksnprintf(info[3], 64, "Kernel: slopkernel (monolithic, vibes-based)");
    ksnprintf(info[4], 64, "Uptime: %u min %u s", s / 60, s % 60);
    ksnprintf(info[5], 64, "Packages: %d (spm)", pk);
    ksnprintf(info[6], 64, "Shell: slopsh");
    ksnprintf(info[7], 64, "Memory: %uKiB / %uKiB", (uint32_t)(used / 1024), (uint32_t)(total / 1024));
    uint8_t c = console_get_color();
    for (int i = 0; i < 8; i++) {
        console_set_color(0x0A); kputs(art[i]); kputs("  ");
        console_set_color(i == 0 ? 0x0E : 0x0F); kputs(info[i]); kputc('\n');
    }
    console_set_color(c);
}
static void cmd_reboot(void) {
    kputs("rebooting. the slop will return.\n");
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) {}
    outb(0x64, 0xFE);
    for (;;) __asm__ volatile("cli; hlt");
}
void system_poweroff(void) {
    outw(0x604, 0x2000);   /* QEMU */
    outw(0xB004, 0x2000);  /* Bochs, old QEMU */
    outw(0x4004, 0x3400);  /* VirtualBox */
    for (;;) __asm__ volatile("cli; hlt");
}
static void cmd_halt(void) {
    kputs("It is now safe to turn off your computer.\n");
    if (de_active) de_poweroff();
    console_flush();
    system_poweroff();
}

static int last_status;
static int run_file(const char *path, int argc, char **argv) {
    fs_node *n = fs_lookup(path);
    if (!n || n->dir) return -1;
    if (linux_is_elf(path)) { last_status = linux_run(path, argc, argv); return 0; }
    char err[200];
    char *linked = slop_link(n->data, err, sizeof err);
    if (!linked) { kprintf("%s: %s\n", fs_basename(path), err); return 1; }
    int r = slop_run(linked, fs_basename(path), argc, argv);
    kfree(linked);
    return r;
}

int shell_run_slop(const char *abs, int argc, char **argv) {
    int r = run_file(abs, argc, argv);
    return r < 0 ? 127 : r;
}

/* does the line need a real Unix shell? (unquoted | < > ; & or $( or `) */
static int needs_sh(const char *line) {
    int q = 0;
    for (const char *p = line; *p; p++) {
        if (*p == '"' || *p == '\'') q = q ? (q == *p ? 0 : q) : *p;
        else if (!q && (strchr("|<>;&`", *p) || (*p == '$' && p[1] == '('))) return 1;
    }
    return 0;
}

#define HIST 16
static char history[HIST][128];
static int hist_n;

int shell_busy;

static void cmd_date(void) {
    rtc_time t;
    rtc_read(&t);
    static const char *mon[] = { "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec" };
    kprintf("%d %s %d  %02d:%02d:%02d UTC (slop standard time)\n", t.day, mon[(t.month + 11) % 12], t.year, t.hour, t.min, t.sec);
}
static void cmd_startx(void) {
    if (de_active) { kputs("startx: SlopDE is already running. you're in it.\n"); return; }
    if (!fb_ok) {
        kputs("startx: SlopDE needs a graphics framebuffer.\n"
              "        boot the ISO's \"SlopDE\" entry (QEMU's -kernel boot is text-only).\n");
        return;
    }
    de_start();
}

static const char *builtins_list[] = { "help", "clear", "echo", "ls", "cd", "pwd", "cat", "write", "append", "edit",
    "rm", "mkdir", "spm", "slop", "color", "mem", "uptime", "date", "slopfetch", "history", "about", "reboot",
    "halt", "run", "startx", "linux", 0 };
static void shell_exec_inner(char *line);
void shell_exec(char *line) {
    shell_busy = 1;
    shell_exec_inner(line);
    shell_busy = 0;
}
static void shell_exec_inner(char *line) {
    char copy[256];
    kstrlcpy(copy, line, sizeof copy);
    char *argv[MAXARGS];
    int argc = parse_args(copy, argv);
    if (!argc) return;
    const char *c = argv[0];
    int has_bb = fs_lookup("/bin/busybox") != 0;
    int forced = !strcmp(c, "linux") && argc > 1;
    int slopsh_cmd = 0;
    for (int i = 0; builtins_list[i]; i++) if (!strcmp(c, builtins_list[i])) slopsh_cmd = 1;
    static const char *const own[] = { "write", "append", "spm", "run", "edit", "slop", 0 };
    int is_own = 0;
    for (int i = 0; own[i]; i++) if (!strcmp(c, own[i])) is_own = 1;
    int linux_cmd = 0;
    if (!slopsh_cmd && c[0] != '#') {
        char p[FS_PATH];
        if (strchr(c, '/')) linux_cmd = !fs_resolve(c, p) && linux_is_elf(p);
        else { ksnprintf(p, sizeof p, "/bin/%s", c); linux_cmd = fs_lookup(p) ? linux_is_elf(p) : (linux_is_applet(c) || !strcmp(c, "bash")); }
    }
    int flagged = 0;                            /* "ls -la", "rm -rf x": the user wants the Linux one */
    if (slopsh_cmd && !is_own && linux_is_applet(c))
        for (int i = 1; i < argc; i++) if (argv[i][0] == '-' && argv[i][1]) flagged = 1;
    if (has_bb && c[0] != '#' && (forced || linux_cmd || flagged || (!is_own && needs_sh(line)))) {
        /* hand the whole line to the Linux shell, so quotes, globs, pipes and $vars behave like Linux */
        kstrlcpy(history[hist_n % HIST], line, sizeof history[0]);
        hist_n++;
        const char *rest = line;
        while (*rest == ' ') rest++;
        if (forced) { rest += 5; while (*rest == ' ') rest++; }
        static char *shv[4];
        int interactive_sh = (!strcmp(c, "sh") || !strcmp(c, "bash") || !strcmp(c, "ash")) && argc == 1;
        shv[0] = "sh"; shv[1] = "-c"; shv[2] = (char *)rest; shv[3] = 0;
        if (interactive_sh) { shv[1] = 0; last_status = linux_run("/bin/sh", 1, shv); }
        else last_status = linux_run("/bin/sh", 3, shv);
        return;
    }
    if (c[0] != '#') {
        kstrlcpy(history[hist_n % HIST], line, sizeof history[0]);
        hist_n++;
    }
    if (c[0] == '#') return;
    if (!strcmp(c, "help")) cmd_help();
    else if (!strcmp(c, "clear")) console_clear();
    else if (!strcmp(c, "echo")) { char t[256]; join(t, sizeof t, argc, argv, 1); kprintf("%s\n", t); }
    else if (!strcmp(c, "ls")) cmd_ls(argc, argv);
    else if (!strcmp(c, "cd")) cmd_cd(argc, argv);
    else if (!strcmp(c, "pwd")) kprintf("%s\n", fs_cwd);
    else if (!strcmp(c, "cat")) cmd_cat(argc, argv);
    else if (!strcmp(c, "write")) cmd_write(argc, argv, line, 0);
    else if (!strcmp(c, "append")) cmd_write(argc, argv, line, 1);
    else if (!strcmp(c, "edit")) cmd_edit(argc, argv);
    else if (!strcmp(c, "rm")) cmd_rm(argc, argv);
    else if (!strcmp(c, "mkdir")) cmd_mkdir(argc, argv);
    else if (!strcmp(c, "spm")) spm_main(argc, argv);
    else if (!strcmp(c, "slop")) cmd_slop(argc, argv);
    else if (!strcmp(c, "color")) { console_set_color((uint8_t)(console_get_color() % 15 + 1)); kputs("New colour, same slop.\n"); }
    else if (!strcmp(c, "mem")) cmd_mem();
    else if (!strcmp(c, "uptime")) cmd_uptime();
    else if (!strcmp(c, "slopfetch")) cmd_fetch();
    else if (!strcmp(c, "history")) {
        int start = hist_n > HIST ? hist_n - HIST : 0;
        for (int i = start; i < hist_n; i++) kprintf("%3d  %s\n", i + 1, history[i % HIST]);
    }
    else if (!strcmp(c, "about")) kputs("SlopOS " SLOPOS_VERSION ": a hobby x86 OS with its own shell, filesystem,\n"
                                         "language (SlopScript) and source-based package manager (spm).\n");
    else if (!strcmp(c, "date")) cmd_date();
    else if (!strcmp(c, "startx")) cmd_startx();
    else if (!strcmp(c, "reboot")) cmd_reboot();
    else if (!strcmp(c, "halt")) cmd_halt();
    else if (!strcmp(c, "linux")) {
        if (argc < 2) { kputs("usage: linux <command> [args...]   runs the Linux (BusyBox) version, e.g. linux ls -la\n"); return; }
        char p[FS_PATH];
        if (strchr(argv[1], '/')) { if (resolve_or_complain("linux", argv[1], p)) return; }
        else ksnprintf(p, sizeof p, "/bin/%s", argv[1]);
        if (!fs_lookup(p) && !linux_is_applet(argv[1])) { kprintf("linux: %s: no such program or BusyBox applet\n", argv[1]); return; }
        if (fs_lookup(p) && !linux_is_elf(p)) { kprintf("linux: %s is not a Linux program\n", argv[1]); return; }
        last_status = linux_run(p, argc - 1, argv + 1);
    }
    else if (!strcmp(c, "run")) {
        if (argc < 2) { kputs("usage: run <file.slop> [args...]\n"); return; }
        char p[FS_PATH];
        if (resolve_or_complain("run", argv[1], p)) return;
        if (run_file(p, argc - 1, argv + 1) < 0) kprintf("run: %s: no such file\n", argv[1]);
    } else {
        char p[FS_PATH];
        if (strchr(c, '/')) { if (resolve_or_complain(c, c, p)) return; }
        else ksnprintf(p, sizeof p, "/bin/%s", c);
        if (run_file(p, argc, argv) >= 0) return;
        if (!strchr(c, '/') && (linux_is_applet(c) || !strcmp(c, "bash"))) { last_status = linux_run(p, argc, argv); return; }
        {
            kprintf("slopsh: command not found: %s", c);
            {
                char port[FS_PATH];
                ksnprintf(port, sizeof port, "/usr/ports/%s", c);
                if (!strchr(c, '/') && fs_lookup(port)) kprintf(" (try: spm install %s)", c);
            }
            kputc('\n');
        }
    }
}


static void prompt(void) {
    uint8_t c = console_get_color();
    console_set_color(0x0E); kputs("slop");
    console_set_color(0x07); kprintf(":%s", fs_cwd);
    console_set_color(0x0A); kputs("> ");
    console_set_color(c);
}
static int add_cand(char cand[][64], int n, int max, const char *s) {
    if (n >= max) return n;
    for (int i = 0; i < n; i++) if (!strcmp(cand[i], s)) return n;
    kstrlcpy(cand[n], s, 64);
    return n + 1;
}
static int complete(const char *line, int ws, char cand[][64], int max) {
    const char *word = line + ws;
    size_t wl = strlen(word);
    int n = 0;
    int first = 1;
    for (int i = 0; i < ws; i++) if (line[i] != ' ') first = 0;
    static const char *spm_cmds[] = { "list", "search", "info", "install", "reinstall", "remove", "installed", "new", "build", 0 };
    if (first) {
        for (int i = 0; builtins_list[i]; i++) if (!strncmp(builtins_list[i], word, wl)) n = add_cand(cand, n, max, builtins_list[i]);
        static fs_node *items[64];
        int k = fs_list("/bin", items, 64);
        for (int i = 0; i < k; i++) { const char *b = fs_basename(items[i]->path); if (!strncmp(b, word, wl)) n = add_cand(cand, n, max, b); }
        fs_node *al = wl ? fs_lookup("/usr/share/busybox/applets") : 0;
        for (const char *q = al ? al->data : ""; *q && n < max;) {
            const char *e = strchr(q, '\n');
            size_t l = e ? (size_t)(e - q) : strlen(q);
            char nm[64];
            if (l < sizeof nm && l >= wl && !strncmp(q, word, wl)) { memcpy(nm, q, l); nm[l] = 0; n = add_cand(cand, n, max, nm); }
            if (!e) break;
            q = e + 1;
        }
        return n;
    }
    if (!strncmp(line, "spm ", 4)) {
        int words = 0;
        for (int i = 0; i < ws; i++) if (line[i] != ' ' && (i == 0 || line[i - 1] == ' ')) words++;
        if (words == 1) {
            for (int i = 0; spm_cmds[i]; i++) if (!strncmp(spm_cmds[i], word, wl)) n = add_cand(cand, n, max, spm_cmds[i]);
            return n;
        }
        if (!strncmp(line + 4, "install ", 8) || !strncmp(line + 4, "info ", 5) || !strncmp(line + 4, "remove ", 7) || !strncmp(line + 4, "reinstall ", 10)) {
            static fs_node *items[64];
            int k = fs_list(!strncmp(line + 4, "remove ", 7) ? "/var/spm" : "/usr/ports", items, 64);
            for (int i = 0; i < k; i++) { const char *b = fs_basename(items[i]->path); if (!strncmp(b, word, wl)) n = add_cand(cand, n, max, b); }
            return n;
        }
    }
    /* paths */
    char dirpart[FS_PATH], dir[FS_PATH];
    const char *slash = 0;
    for (const char *q = word; *q; q++) if (*q == '/') slash = q;
    size_t dl = slash ? (size_t)(slash - word + 1) : 0;
    if (dl >= sizeof dirpart) return 0;
    memcpy(dirpart, word, dl); dirpart[dl] = 0;
    if (fs_resolve(dl ? dirpart : ".", dir)) return 0;
    const char *base = word + dl;
    size_t bl = strlen(base);
    static fs_node *items[FS_MAX];
    int k = fs_list(dir, items, FS_MAX);
    for (int i = 0; i < k && n < max; i++) {
        const char *b = fs_basename(items[i]->path);
        if (strncmp(b, base, bl)) continue;
        char full[64];
        ksnprintf(full, sizeof full, "%s%s%s", dirpart, b, items[i]->dir ? "/" : "");
        n = add_cand(cand, n, max, full);
    }
    return n;
}

void shell_run(void) {
    char line[256];
    static const rl_opts opts = { 1, complete, prompt };
    for (;;) {
        prompt();
        if (console_readline_ex(line, sizeof line, &opts) < 0) continue;
        shell_exec(line);
    }
}
