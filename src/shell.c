/* slopsh: the SlopOS shell. */
#include "shell.h"
#include "lib.h"
#include "console.h"
#include "fs.h"
#include "timer.h"
#include "spm.h"
#include "slopscript.h"
#include "de.h"
#include "fb.h"
#include "rtc.h"
#include "paths.h"
#include <unistd.h>
#include <stdio.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <termios.h>
#include <errno.h>
#include <stdlib.h>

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
    kputs("help clear echo color history about slopfetch mem uptime date reboot halt exit\n");
    console_set_color(0x0E); kputs("Files:   "); console_set_color(c);
    kputs("ls cd pwd cat write append edit rm mkdir\n");
    console_set_color(0x0E); kputs("Slop:    "); console_set_color(c);
    kputs("slop [n]   run <file.slop> [args]   spm <command>   startx\n");
    console_set_color(0x0E); kputs("Linux:   "); console_set_color(c);
    if (slop_hosted) {
        kputs("sh   linux <cmd>   + every program on your system\n\n");
        kputs("This is SlopOS's shell, visiting your distro. Anything it doesn't know runs as usual:\n"
              "pipes and redirects (| > < ;) go to /bin/sh. Your files are untouched.\n");
        kprintf("Packages are built from source by spm into %s:  spm list,  spm install slopsay\n", p_bin);
    } else {
        kputs("sh   linux <cmd>   + 400 BusyBox commands (grep sed awk vi find tar top ...)\n\n");
        kputs("SlopOS is Linux: try  sh,  ls -la /,  uname -a,  top,  vi,  ps\n"
              "Pipes and redirects (| > < ;) are handed to the Linux shell (BusyBox sh).\n"
              "Packages are built from source by spm:  spm list,  spm install slopsay\n");
    }
    kprintf("Write your own SlopScript:  cat %s\n"
            "Keys: Tab completes, Up/Down = history, Ctrl-C stops a program, Ctrl-U clears.\n", p_doc);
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
    if (resolve_or_complain("cd", argc > 1 ? argv[1] : p_home, dir)) return;
    fs_node *n = fs_lookup(dir);
    if (!n || !n->dir) { kprintf("cd: %s: not a directory\n", argc > 1 ? argv[1] : p_home); return; }
    if (fs_chdir(dir)) kprintf("cd: %s: permission denied\n", argv[1]);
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
static void meminfo(uint32_t *total_kb, uint32_t *avail_kb) {
    *total_kb = *avail_kb = 0;
    fs_node *n = fs_lookup("/proc/meminfo");
    if (!n) return;
    for (const char *p = n->data; *p;) {
        uint32_t *dst = !strncmp(p, "MemTotal:", 9) ? total_kb : !strncmp(p, "MemAvailable:", 13) ? avail_kb : 0;
        if (dst) { const char *q = p; while (*q && !kisdigit(*q)) q++; while (kisdigit(*q)) *dst = *dst * 10 + (uint32_t)(*q++ - '0'); }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
}
static void cmd_mem(void) {
    size_t total, used;
    int nodes; size_t bytes;
    uint32_t mt, ma;
    meminfo(&mt, &ma);
    heap_stats(&total, &used);
    fs_stats(&nodes, &bytes);
    kprintf("memory: %u MiB used of %u MiB (Linux)\n", (mt - ma) / 1024, mt / 1024);
    kprintf("heap:   %u KiB used by slopsh\n", (uint32_t)(used / 1024));
    kprintf("slopfs: %d nodes, %u KiB of files (tmpfs, in RAM)\n", nodes, (uint32_t)(bytes / 1024));
}
static void cmd_uptime(void) {
    uint32_t s = uptime_s();
    kprintf("up %u:%02u:%02u, load average: slop, slop, slop\n", s / 3600, (s / 60) % 60, s % 60);
}
static int count_dir(const char *d) { static fs_node *items[FS_MAX]; return fs_list(d, items, FS_MAX); }
static void cmd_fetch(void) {
    uint32_t mt, ma;
    meminfo(&mt, &ma);
    struct utsname u;
    uname(&u);
    int pk = count_dir(p_db);
    uint32_t s = uptime_s();
    static const char *art[] = {
        "     .-\"\"\"-.     ", "    / .===. \\    ", "    \\/ 6 6 \\/    ", "    ( \\___/ )    ",
        " ___ooo___ooo___ ", "|  S L O P O S  |", "'---------------'", "                 ", "                 " };
    char info[9][80];
    ksnprintf(info[0], 80, "%s@%s", getenv("USER") ? getenv("USER") : "root", u.nodename);
    ksnprintf(info[1], 80, "------------");
    char host_os[64] = "Linux";
    if (slop_hosted) {
        fs_node *osr = fs_lookup("/etc/os-release");
        const char *pn = osr ? strstr(osr->data, "PRETTY_NAME=") : 0;
        if (pn) {
            pn += 12;
            if (*pn == '"') pn++;
            size_t l = strcspn(pn, "\"\n");
            if (l >= sizeof host_os) l = sizeof host_os - 1;
            memcpy(host_os, pn, l); host_os[l] = 0;
        }
        if (!strncmp(host_os, "SlopOS", 6))   /* the Cinnamon edition: SlopOS is the distro */
            ksnprintf(info[2], 80, "OS: %s %s", host_os, u.machine);
        else
            ksnprintf(info[2], 80, "OS: %s + SlopOS %s %s", host_os, SLOPOS_VERSION, u.machine);
    } else
    ksnprintf(info[2], 80, "OS: SlopOS %s (Linux distribution) %s", SLOPOS_VERSION, u.machine);
    ksnprintf(info[3], 80, "Kernel: Linux %s", u.release);
    ksnprintf(info[4], 80, "Uptime: %u min %u s", s / 60, s % 60);
    if (slop_hosted) ksnprintf(info[5], 80, "Packages: %d (spm)", pk);
    else ksnprintf(info[5], 80, "Packages: %d (spm), %d (busybox)", pk, count_dir("/bin") + count_dir("/sbin") + count_dir("/usr/bin") + count_dir("/usr/sbin"));
    ksnprintf(info[6], 80, "Shell: slopsh");
    const char *xdg = getenv("XDG_CURRENT_DESKTOP");
    const char *sde = getenv("SLOPDE");
    const char *host_de = xdg && !strcmp(xdg, "X-Cinnamon") ? "Cinnamon" : xdg;
    if (slop_hosted && xdg && *xdg && (!sde || !strcmp(sde, "app")))
        ksnprintf(info[7], 80, "DE: %s (+ SlopDE apps)", host_de);
    else if (slop_hosted && xdg && *xdg) ksnprintf(info[7], 80, "DE: SlopDE, in a %s window", host_de);
    else if (slop_hosted) ksnprintf(info[7], 80, "DE: none here (SlopDE apps: slopde --app)");
    else ksnprintf(info[7], 80, "DE: SlopDE");
    ksnprintf(info[8], 80, "Memory: %uMiB / %uMiB", (mt - ma) / 1024, mt / 1024);
    uint8_t c = console_get_color();
    for (int i = 0; i < 9; i++) {
        console_set_color(0x0A); kputs(art[i]); kputs("  ");
        console_set_color(i == 0 ? 0x0E : 0x0F); kputs(info[i]); console_set_color(c); kputc('\n');
    }
}
static int run_argv(char *const argv[]);
static int not_on_your_pc(void) {
    if (!slop_hosted) return 0;
    kputs("slopsh: not today. this is your real computer, not SlopOS; use your desktop's menu.\n");
    return 1;
}
static void cmd_reboot(void) {
    if (not_on_your_pc()) return;
    kputs("rebooting. the slop will return.\n");
    char *v[] = { "/sbin/reboot", 0 };
    run_argv(v);
}
void system_poweroff(void) {
    char *v[] = { "/sbin/poweroff", 0 };
    run_argv(v);
}
static void cmd_halt(void) {
    if (not_on_your_pc()) return;
    kputs("It is now safe to turn off your computer.\n");
    console_flush();
    system_poweroff();
}

static int last_status;
static int job_control;
/* run a program in the foreground and wait for it: its own process group
 * gets the terminal (so Ctrl-C and Ctrl-Z go to it), we get it back after */
static int run_argv(char *const argv[]) {
    console_raw(0);
    console_flush();
    pid_t pid = fork();
    if (pid < 0) { console_raw(1); kputs("slopsh: can't fork\n"); return 127; }
    if (pid == 0) {
        if (job_control) { setpgid(0, 0); tcsetpgrp(0, getpid()); }
        signal(SIGINT, SIG_DFL); signal(SIGQUIT, SIG_DFL); signal(SIGTSTP, SIG_DFL);
        signal(SIGTTOU, SIG_DFL); signal(SIGTTIN, SIG_DFL); signal(SIGPIPE, SIG_DFL);
        execv(argv[0], argv);
        dprintf(2, "slopsh: %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    if (job_control) { setpgid(pid, pid); tcsetpgrp(0, pid); }
    int st = 0;
    for (;;) {
        pid_t r = waitpid(pid, &st, WUNTRACED);
        if (r < 0) { st = 127 << 8; break; }
        if (WIFSTOPPED(st)) {                     /* Ctrl-Z: slopsh has no jobs, so keep it running */
            dprintf(1, "\r\nslopsh: no job control here, resuming %s\r\n", argv[0]);
            kill(job_control ? -pid : pid, SIGCONT);
            continue;
        }
        break;
    }
    if (job_control) tcsetpgrp(0, getpgrp());
    console_raw(1);
    if (WIFSIGNALED(st)) {
        int sig = WTERMSIG(st);
        const char *m = sig == SIGSEGV ? "Segmentation fault" : sig == SIGKILL ? "Killed" : sig == SIGILL ? "Illegal instruction"
                      : sig == SIGFPE ? "Floating point exception" : sig == SIGABRT ? "Aborted" : sig == SIGTERM ? "Terminated"
                      : sig == SIGBUS ? "Bus error" : 0;
        if (m) kprintf("%s\n", m);
        else if (sig == SIGINT) kputc('\n');
        return 128 + sig;
    }
    return WEXITSTATUS(st);
}
static int has_sh(void) { return access("/bin/sh", X_OK) == 0; }
static int run_sh(const char *cmdline) {
    char *v[] = { "/bin/sh", "-c", (char *)cmdline, 0 };
    return run_argv(v);
}
/* is this file a SlopScript program? (not ELF, not another interpreter's
 * script). Only peeks at the start: executables can be big. */
static int is_slop_path(const char *path) {
    char head[128];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); return 0; }
    ssize_t n = read(fd, head, sizeof head - 1);
    close(fd);
    if (n < 0) return 0;
    head[n] = 0;
    if (n >= 4 && !memcmp(head, "\x7f" "ELF", 4)) return 0;
    if (n >= 2 && head[0] == '#' && head[1] == '!') {
        char *nl = strchr(head, '\n');
        if (nl) *nl = 0;
        return strstr(head, "slopscript") != 0;
    }
    return 1;
}
/* find a command in $PATH; 0 if none */
static int find_cmd(const char *c, char *out) {
    if (strchr(c, '/')) return !fs_resolve(c, out) && access(out, F_OK) == 0;
    const char *path = getenv("PATH");
    if (!path) path = "/usr/local/bin:/bin:/sbin:/usr/bin:/usr/sbin";
    while (*path) {
        const char *e = strchr(path, ':');
        size_t l = e ? (size_t)(e - path) : strlen(path);
        if (l && l + strlen(c) + 2 < FS_PATH) {
            memcpy(out, path, l);
            ksnprintf(out + l, FS_PATH - l, "/%s", c);
            struct stat st;
            if (!stat(out, &st) && S_ISREG(st.st_mode) && (st.st_mode & 0111)) return 1;
        }
        if (!e) break;
        path = e + 1;
    }
    return 0;
}
static int run_file(const char *path, int argc, char **argv) {
    struct stat st;
    if (stat(path, &st) || S_ISDIR(st.st_mode)) return -1;
    if (!is_slop_path(path)) {
        char *v[34];
        int k = 0;
        v[k++] = (char *)path;
        for (int i = 1; i < argc && k < 33; i++) v[k++] = argv[i];
        v[k] = 0;
        last_status = run_argv(v);
        return 0;
    }
    fs_node *n = fs_lookup(path);
    if (!n) return -1;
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
    if (getenv("SLOPDE") && strcmp(getenv("SLOPDE"), "app")) { kputs("startx: SlopDE is already running. you're in it.\n"); return; }
    if (slop_hosted ? !getenv("DISPLAY") : access("/dev/fb0", R_OK | W_OK) != 0) {
        if (slop_hosted) kputs("startx: SlopDE opens in a window on your desktop, but there's no X display ($DISPLAY).\n");
        else kputs("startx: SlopDE needs a graphics framebuffer (/dev/fb0).\n"
              "        boot the ISO's \"SlopDE\" entry (QEMU's -kernel boot is text-only).\n");
        return;
    }
    char *v[] = { (char *)p_slopde, 0 };
    last_status = run_argv(v);
}

static const char *builtins_list[] = { "help", "clear", "echo", "ls", "cd", "pwd", "cat", "write", "append", "edit",
    "rm", "mkdir", "spm", "slop", "color", "mem", "uptime", "date", "slopfetch", "history", "about", "reboot",
    "halt", "run", "startx", "linux", "exit", "logout", 0 };
static void shell_exec_inner(char *line);
void shell_exec(char *line) {
    shell_busy = 1;
    shell_exec_inner(line);
    shell_busy = 0;
}
static int is_builtin(const char *c) {
    for (int i = 0; builtins_list[i]; i++) if (!strcmp(c, builtins_list[i])) return 1;
    return 0;
}
static int want_exit;
static void shell_exec_inner(char *line) {
    char copy[1024];
    kstrlcpy(copy, line, sizeof copy);
    char *argv[MAXARGS + 1];
    int argc = parse_args(copy, argv);
    argv[argc] = 0;
    if (!argc) return;
    const char *c = argv[0];
    if (c[0] == '#') return;
    kstrlcpy(history[hist_n % HIST], line, sizeof history[0]);
    hist_n++;
    int sh = has_sh();
    int forced = !strcmp(c, "linux");
    static const char *const own[] = { "write", "append", "spm", "run", "edit", "slop", "startx", "exit", "logout", 0 };
    int is_own = 0;
    for (int i = 0; own[i]; i++) if (!strcmp(c, own[i])) is_own = 1;
    char p[FS_PATH];
    int flagged = 0;                            /* "ls -la", "rm -rf x": the user wants the Linux one */
    if (is_builtin(c) && !is_own && find_cmd(c, p))
        for (int i = 1; i < argc; i++) if (argv[i][0] == '-' && argv[i][1]) flagged = 1;
    if (sh && !is_own && (forced || flagged || needs_sh(line))) {
        const char *rest = line;
        while (*rest == ' ') rest++;
        if (forced) {
            rest += 5;
            while (*rest == ' ') rest++;
            if (!*rest) { kputs("usage: linux <command> [args...]   runs the Linux (BusyBox) version, e.g. linux ls -la\n"); return; }
        }
        last_status = run_sh(rest);
        return;
    }
    if (!strcmp(c, "help")) cmd_help();
    else if (!strcmp(c, "clear")) console_clear();
    else if (!strcmp(c, "echo")) { char t[1024]; join(t, sizeof t, argc, argv, 1); kprintf("%s\n", t); }
    else if (!strcmp(c, "ls")) cmd_ls(argc, argv);
    else if (!strcmp(c, "cd")) cmd_cd(argc, argv);
    else if (!strcmp(c, "pwd")) kprintf("%s\n", fs_cwd);
    else if (!strcmp(c, "cat")) cmd_cat(argc, argv);
    else if (!strcmp(c, "write")) cmd_write(argc, argv, line, 0);
    else if (!strcmp(c, "append")) cmd_write(argc, argv, line, 1);
    else if (!strcmp(c, "edit")) cmd_edit(argc, argv);
    else if (!strcmp(c, "rm")) cmd_rm(argc, argv);
    else if (!strcmp(c, "mkdir")) cmd_mkdir(argc, argv);
    else if (!strcmp(c, "spm")) last_status = spm_main(argc, argv);
    else if (!strcmp(c, "slop")) cmd_slop(argc, argv);
    else if (!strcmp(c, "color")) { console_set_color((uint8_t)(console_get_color() % 15 + 1)); kputs("New colour, same slop.\n"); }
    else if (!strcmp(c, "mem")) cmd_mem();
    else if (!strcmp(c, "uptime")) cmd_uptime();
    else if (!strcmp(c, "slopfetch")) cmd_fetch();
    else if (!strcmp(c, "history")) {
        int start = hist_n > HIST ? hist_n - HIST : 0;
        for (int i = start; i < hist_n; i++) kprintf("%3d  %s\n", i + 1, history[i % HIST]);
    }
    else if (!strcmp(c, "about")) kputs("SlopOS " SLOPOS_VERSION ": a Linux distribution with its own desktop (SlopDE), shell,\n"
                                         "language (SlopScript) and source-based package manager (spm).\n");
    else if (!strcmp(c, "date")) cmd_date();
    else if (!strcmp(c, "startx")) cmd_startx();
    else if (!strcmp(c, "reboot")) cmd_reboot();
    else if (!strcmp(c, "halt") || !strcmp(c, "poweroff")) cmd_halt();
    else if (!strcmp(c, "exit") || !strcmp(c, "logout")) {
        want_exit = 1;
        if (argc > 1) { last_status = 0; for (const char *q = argv[1]; kisdigit(*q); q++) last_status = last_status * 10 + (*q - '0'); }
    }
    else if (!strcmp(c, "linux")) kputs("usage: linux <command> [args...]   runs the Linux (BusyBox) version, e.g. linux ls -la\n");
    else if (!strcmp(c, "run")) {
        if (argc < 2) { kputs("usage: run <file.slop> [args...]\n"); return; }
        if (resolve_or_complain("run", argv[1], p)) return;
        if (run_file(p, argc - 1, argv + 1) < 0) kprintf("run: %s: no such file\n", argv[1]);
    } else if (find_cmd(c, p)) {
        struct stat st;
        if (!stat(p, &st) && S_ISDIR(st.st_mode)) { kprintf("slopsh: %s: is a directory\n", c); return; }
        if (is_slop_path(p)) { last_status = run_file(p, argc, argv); return; }
        if (sh && !strchr(c, '/')) { last_status = run_sh(line); return; }   /* quotes, globs and $vars, Linux-style */
        run_file(p, argc, argv);
    } else {
        kprintf("slopsh: command not found: %s", c);
        char port[FS_PATH];
        ksnprintf(port, sizeof port, "/usr/ports/%s", c);
        if (!strchr(c, '/') && fs_lookup(port)) kprintf(" (try: spm install %s)", c);
        kputc('\n');
        last_status = 127;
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
    static const char *spm_cmds[] = { "list", "search", "info", "install", "reinstall", "remove", "installed", "update", "depclean",
                                      "use", "tree", "why", "world", "verify", "history", "sync", "news", "clean", "new", "build", "manifest", "categories", 0 };
    if (first) {
        for (int i = 0; builtins_list[i]; i++) if (!strncmp(builtins_list[i], word, wl)) n = add_cand(cand, n, max, builtins_list[i]);
        static fs_node *items[FS_MAX];
        const char *path = getenv("PATH");
        char pd[FS_PATH];
        for (const char *ps = path ? path : "/usr/local/bin:/bin:/usr/bin"; *ps && n < max;) {
            size_t pl = strcspn(ps, ":");
            if (pl < sizeof pd) { memcpy(pd, ps, pl); pd[pl] = 0; } else pd[0] = 0;
            ps += pl + (ps[pl] == ':');
            if (!pd[0]) continue;
            int k = fs_list(pd, items, FS_MAX);
            for (int i = 0; i < k; i++) { const char *b = fs_basename(items[i]->path); if (!strncmp(b, word, wl)) n = add_cand(cand, n, max, b); }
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
        static const char *takes_port[] = { "install ", "info ", "reinstall ", "use ", "tree ", 0 }, *takes_inst[] = { "remove ", "why ", "verify ", 0 };
        int tp = 0, ti = 0;
        for (int i = 0; takes_port[i]; i++) if (!strncmp(line + 4, takes_port[i], strlen(takes_port[i]))) tp = 1;
        for (int i = 0; takes_inst[i]; i++) if (!strncmp(line + 4, takes_inst[i], strlen(takes_inst[i]))) ti = 1;
        if (tp || ti) {
            static fs_node *items[128];
            int k = fs_list(ti ? p_db : p_ports, items, 128);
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

static void motd(void) {
    if (slop_hosted) {
        uint8_t c = console_get_color();
        console_set_color(0x0A);
        kputs("Welcome to slopsh, SlopOS's shell, visiting your distro.\n\n"
              "  help                  what can I do?\n"
              "  spm list              ports you can build from source\n"
              "  spm install slopsay   build and install your first package (into ~/.local/bin)\n"
              "  slopfetch             show off\n"
              "  startx                SlopDE, in a window\n");
        console_set_color(c);
        return;
    }
    fs_node *m = fs_lookup("/etc/motd");
    if (m && m->size) {
        uint8_t c = console_get_color();
        console_set_color(0x0A);
        kputs(m->data);
        console_set_color(c);
    }
}
static int interactive(void) {
    char line[1024];
    static const rl_opts opts = { 1, complete, prompt };
    for (;;) {
        prompt();
        int r = console_readline_ex(line, sizeof line, &opts);
        if (r == -2) { kputs("logout\n"); break; }
        if (r < 0) continue;
        shell_exec(line);
        if (want_exit) break;
    }
    return last_status;
}
static int boot_wants_desktop(void) {
    fs_node *c = fs_lookup("/proc/cmdline");
    char *tty = ttyname(0);
    return c && strstr(c->data, "slopde") && tty && !strcmp(tty, "/dev/tty1") && !getenv("SLOPDE");
}
int shell_main(int argc, char **argv) {
    int login = argv[0][0] == '-' || (argc > 1 && !strcmp(argv[1], "--login"));
    console_init();
    job_control = console_is_tty() && tcgetpgrp(0) == getpgrp();
    signal(SIGTTOU, SIG_IGN); signal(SIGTTIN, SIG_IGN); signal(SIGTSTP, SIG_IGN);
    if (console_is_tty()) { signal(SIGINT, SIG_IGN); signal(SIGQUIT, SIG_IGN); }
    if (argc > 2 && !strcmp(argv[1], "-c")) {
        char line[1024];
        kstrlcpy(line, argv[2], sizeof line);
        shell_exec(line);
        return last_status;
    }
    if (argc > 1 && argv[1][0] != '-') {            /* slopsh script.sh: one command per line */
        char p[FS_PATH];
        fs_node *n = fs_resolve(argv[1], p) ? 0 : fs_lookup(p);
        if (!n || n->dir) { kprintf("slopsh: %s: no such file\n", argv[1]); return 127; }
        char *text = kstrdup(n->data);
        for (char *s = text; s && *s && !want_exit;) {
            char *e = strchr(s, '\n');
            if (e) *e = 0;
            char line[1024];
            kstrlcpy(line, s, sizeof line);
            shell_exec(line);
            s = e ? e + 1 : 0;
        }
        kfree(text);
        return last_status;
    }
    if (login && !slop_hosted) {
        if (!getenv("HOME") || !strcmp(getenv("HOME"), "/")) setenv("HOME", "/home", 1);
        setenv("PATH", "/usr/local/bin:/bin:/sbin:/usr/bin:/usr/sbin", 1);
        if (!getenv("USER")) setenv("USER", "root", 1);
        if (!getenv("TERM")) setenv("TERM", "linux", 1);
        setenv("SHELL", "/usr/bin/slopsh", 1);
        setenv("ENV", "/etc/shrc", 1);
        const char *home = getenv("HOME");
        if (!fs_chdir(home)) {}
        if (boot_wants_desktop()) { cmd_startx(); console_clear(); }
        logo();
        kputc('\n');
        motd();
        kputc('\n');
    } else if (console_is_tty() && getenv("SLOPDE")) {
        logo();
        kputc('\n');
        motd();
        kputc('\n');
    }
    return interactive();
}
