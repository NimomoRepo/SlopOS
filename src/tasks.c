/* SlopDE Task Manager: real Linux processes from /proc, CPU and memory
 * graphs, and an End Task button that actually ends tasks. */
#include "de_internal.h"
#include "paths.h"
#include "console.h"
#include "lib.h"
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>

#define MAXP 1024
#define HIST 60
#define T_HEAD 176
#define T_ROW 22
typedef struct { int pid, ppid; char state; uint32_t rss_kb; char name[48]; uint64_t ticks; int cpu; } proc_t;
typedef struct {
    proc_t p[MAXP];
    int n, sel_pid, scroll, sort;
    uint8_t cpu_hist[HIST], mem_hist[HIST];
    int cpu, mem_used, mem_total;
    uint64_t last_total, last_idle;
    uint32_t last_sample, kill_t;
} tasks_st;

static win *tasks_win;

static int slurp(const char *path, char *buf, int max) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int n = (int)read(fd, buf, (size_t)max - 1);
    close(fd);
    if (n < 0) n = 0;
    buf[n] = 0;
    return n;
}
static uint64_t num(const char **p) {
    while (**p == ' ') (*p)++;
    uint64_t v = 0;
    while (kisdigit(**p)) v = v * 10 + (uint64_t)(*(*p)++ - '0');
    return v;
}
static void sample(tasks_st *s) {
    char buf[4096];
    /* CPU: /proc/stat */
    if (slurp("/proc/stat", buf, sizeof buf) > 0 && !strncmp(buf, "cpu ", 4)) {
        const char *q = buf + 4;
        uint64_t v[8] = { 0 }, total = 0;
        for (int i = 0; i < 8; i++) { v[i] = num(&q); total += v[i]; }
        uint64_t idle = v[3] + v[4];
        if (s->last_total && total > s->last_total) {
            uint64_t dt = total - s->last_total, di = idle - s->last_idle;
            s->cpu = (int)((dt - di) * 100 / dt);
        }
        s->last_total = total; s->last_idle = idle;
    }
    /* memory: /proc/meminfo */
    if (slurp("/proc/meminfo", buf, sizeof buf) > 0) {
        uint32_t tot = 0, avail = 0;
        for (const char *q = buf; *q;) {
            if (!strncmp(q, "MemTotal:", 9)) { q += 9; tot = (uint32_t)num(&q); }
            else if (!strncmp(q, "MemAvailable:", 13)) { q += 13; avail = (uint32_t)num(&q); }
            while (*q && *q != '\n') q++;
            if (*q) q++;
        }
        s->mem_total = (int)(tot / 1024); s->mem_used = (int)((tot - avail) / 1024);
    }
    memmove(s->cpu_hist, s->cpu_hist + 1, HIST - 1);
    memmove(s->mem_hist, s->mem_hist + 1, HIST - 1);
    s->cpu_hist[HIST - 1] = (uint8_t)s->cpu;
    s->mem_hist[HIST - 1] = (uint8_t)(s->mem_total ? s->mem_used * 100 / s->mem_total : 0);
    /* processes: /proc/<pid>/stat */
    proc_t old[MAXP];
    int nold = s->n;
    memcpy(old, s->p, sizeof(proc_t) * (size_t)nold);
    s->n = 0;
    DIR *d = opendir("/proc");
    struct dirent *e;
    while (d && (e = readdir(d)) && s->n < MAXP) {
        if (!kisdigit(e->d_name[0])) continue;
        char path[64];
        if (slop_hosted) {                           /* on a shared desktop: your own processes */
            struct stat st;
            ksnprintf(path, sizeof path, "/proc/%s", e->d_name);
            if (stat(path, &st) || st.st_uid != getuid()) continue;
        }
        ksnprintf(path, sizeof path, "/proc/%s/stat", e->d_name);
        if (slurp(path, buf, sizeof buf) <= 0) continue;
        char *lp = strchr(buf, '('), *rp = strrchr(buf, ')');
        if (!lp || !rp) continue;
        proc_t *p = &s->p[s->n];
        memset(p, 0, sizeof *p);
        p->pid = atoi(buf);
        size_t nl = (size_t)(rp - lp - 1);
        if (nl >= sizeof p->name) nl = sizeof p->name - 1;
        memcpy(p->name, lp + 1, nl); p->name[nl] = 0;
        /* fields after "(comm)": 3=state 4=ppid ... 14=utime 15=stime ... 24=rss */
        char *fld[24];
        int nf = 0;
        for (char *t = rp + 2; *t && nf < 24;) {
            fld[nf++] = t;
            while (*t && *t != ' ') t++;
            while (*t == ' ') *t++ = 0;
        }
        if (nf < 22) continue;
        p->state = fld[0][0];
        p->ppid = atoi(fld[1]);
        p->ticks = (uint64_t)strtoull(fld[11], 0, 10) + strtoull(fld[12], 0, 10);
        p->rss_kb = (uint32_t)strtoul(fld[21], 0, 10) * 4;
        for (int i = 0; i < nold; i++)
            if (old[i].pid == p->pid) { p->cpu = (int)(p->ticks - old[i].ticks); break; }
        if (p->cpu < 0) p->cpu = 0;
        if (p->cpu > 100) p->cpu = 100;
        /* busybox applets all have comm "busybox": show what they really are */
        ksnprintf(path, sizeof path, "/proc/%d/cmdline", p->pid);
        char cl[256];
        int cn = slurp(path, cl, sizeof cl);
        if (cn > 0) {
            for (int i = 0; i < cn - 1; i++) if (!cl[i]) cl[i] = ' ';
            const char *b = cl;
            for (const char *x = cl; *x && *x != ' '; x++) if (*x == '/') b = x + 1;
            kstrlcpy(p->name, b, sizeof p->name);
        } else if (slop_hosted) {
            continue;                                /* on a full desktop, kernel threads are just noise */
        } else if (p->name[0] != '[') {             /* kernel threads */
            char k[48];
            ksnprintf(k, sizeof k, "[%s]", p->name);
            kstrlcpy(p->name, k, sizeof p->name);
        }
        s->n++;
    }
    if (d) closedir(d);
    /* sort: 0 by pid, 1 by memory, 2 by cpu */
    for (int i = 1; i < s->n; i++) {
        proc_t x = s->p[i];
        int j = i;
        while (j > 0) {
            proc_t *y = &s->p[j - 1];
            int before = s->sort == 1 ? x.rss_kb > y->rss_kb : s->sort == 2 ? x.cpu > y->cpu : x.pid < y->pid;
            if (!before) break;
            s->p[j] = *y; j--;
        }
        s->p[j] = x;
    }
    s->last_sample = de_now();
}

static void graph(const gctx *g, int x, int y, int w, int h, const uint8_t *hist, uint32_t c, const char *label, const char *val) {
    g_rrect(g, x, y, w, h, 6, 0x0d1b2a);
    for (int i = 1; i < 4; i++) g_fill(g, x + 4, y + h * i / 4, w - 8, 1, 0x1b3350);
    int px = -1, py = 0;
    for (int i = 0; i < HIST; i++) {
        int gx = x + 4 + (w - 8) * i / (HIST - 1), gy = y + h - 4 - (h - 8) * hist[i] / 100;
        g_fill(g, gx, gy, (w - 8) / (HIST - 1) + 1, y + h - 4 - gy, g_mix(0x0d1b2a, c, 60));
        if (px >= 0) g_line(g, px, py, gx, gy, 2, c);
        px = gx; py = gy;
    }
    g_text(g, &font_ui_bold, x + 10, y + 6, label, 0xdbe9ff);
    g_text(g, &font_ui_bold, x + w - 10 - g_text_w(&font_ui_bold, val), y + 6, val, c);
}
static void tasks_paint(win *w, const gctx *g, int cw, int ch) {
    tasks_st *s = w->st;
    g_fill(g, 0, 0, cw, T_HEAD, 0xe9eef5);
    char v[48];
    ksnprintf(v, sizeof v, "%d%%", s->cpu);
    int gw = (cw - 36) / 2;
    graph(g, 12, 12, gw, 92, s->cpu_hist, 0x39d353, "CPU", v);
    ksnprintf(v, sizeof v, "%d / %d MiB", s->mem_used, s->mem_total);
    graph(g, 24 + gw, 12, gw, 92, s->mem_hist, 0x3c8cff, "Memory", v);
    /* column headers (click to sort) */
    static const char *cols[] = { "PID", "Name", "State", "CPU", "Memory" };
    int cx[] = { 12, 70, cw - 260, cw - 190, cw - 120 };
    g_fill(g, 0, T_HEAD - 30, cw, 30, 0xdfe6ef);
    g_fill(g, 0, T_HEAD - 1, cw, 1, 0xc3cad4);
    for (int i = 0; i < 5; i++) {
        int active = (i == 0 && s->sort == 0) || (i == 4 && s->sort == 1) || (i == 3 && s->sort == 2);
        g_text(g, &font_ui_bold, cx[i], T_HEAD - 24, cols[i], active ? 0x1a64dc : 0x3a4656);
    }
    ksnprintf(v, sizeof v, slop_hosted ? "%d of your processes" : "%d processes", s->n);
    g_text(g, &font_ui, 12, 118, v, 0x5a6778);
    int sel_ok = 0;
    for (int i = 0; i < s->n; i++) if (s->p[i].pid == s->sel_pid) sel_ok = 1;
    ui_button(g, cw - 130, 112, 118, 28, "End Task", sel_ok ? BTN_RED : BTN_FLAT, sel_ok && in_rect(w->mx, w->my, cw - 130, 112, 118, 28));
    /* rows */
    int view = ch - T_HEAD, content = s->n * T_ROW;
    if (s->scroll > content - view) s->scroll = content - view;
    if (s->scroll < 0) s->scroll = 0;
    gctx lg = g_sub(g, 0, T_HEAD, cw, view);
    for (int i = 0; i < s->n; i++) {
        int y = i * T_ROW - s->scroll;
        if (y + T_ROW < 0 || y > view) continue;
        proc_t *p = &s->p[i];
        uint32_t fg = 0x1d2733;
        if (p->pid == s->sel_pid) { g_fill(&lg, 0, y, cw, T_ROW, 0x2f7ff5); fg = 0xffffff; }
        else if (i & 1) g_fill(&lg, 0, y, cw, T_ROW, 0xf0f3f7);
        char b[32];
        ksnprintf(b, sizeof b, "%d", p->pid);
        g_text(&lg, &font_ui, cx[0], y + 3, b, fg);
        g_text_fit(&lg, &font_ui, cx[1], y + 3, cx[2] - cx[1] - 10, p->name, fg);
        const char *st = p->state == 'R' ? "running" : p->state == 'S' ? "sleeping" : p->state == 'Z' ? "zombie" : p->state == 'T' ? "stopped" : p->state == 'I' ? "idle" : "waiting";
        g_text(&lg, &font_ui, cx[2], y + 3, st, fg);
        ksnprintf(b, sizeof b, "%d%%", p->cpu);
        g_text(&lg, &font_ui, cx[3], y + 3, b, fg);
        if (p->rss_kb) ksnprintf(b, sizeof b, "%u KiB", p->rss_kb); else kstrlcpy(b, "-", sizeof b);
        g_text(&lg, &font_ui, cx[4], y + 3, b, fg);
    }
    ui_scrollbar(g, cw - 12, T_HEAD + 2, view - 4, content, view, s->scroll);
}
static void end_task(win *w, tasks_st *s) {
    if (!s->sel_pid) return;
    if (s->sel_pid == 1 || s->sel_pid == getpid()) {
        msgbox("End Task", s->sel_pid == 1 ? "That's init. Ending it would end the slop.\nUse Turn Off instead." : "That's SlopDE itself.\nUse Log Off instead.");
        return;
    }
    uint32_t now = de_now();
    int sig = now - s->kill_t < 3000 ? SIGKILL : SIGTERM;   /* press twice to insist */
    kill(s->sel_pid, sig);
    s->kill_t = now;
    (void)w;
    sample(s);
}
static void tasks_mouse(win *w, int x, int y, int btn, int down) {
    tasks_st *s = w->st;
    if (btn != 1 || down != 1) return;
    int cw, ch;
    wm_client_size(w, &cw, &ch);
    if (in_rect(x, y, cw - 130, 112, 118, 28)) { end_task(w, s); return; }
    if (y >= T_HEAD - 30 && y < T_HEAD) {
        if (x < 70) s->sort = 0;
        else if (x >= cw - 120) s->sort = 1;
        else if (x >= cw - 190) s->sort = 2;
        sample(s);
        return;
    }
    if (y < T_HEAD) return;
    if (x >= cw - 14) { s->scroll = ui_scrollbar_click(y, T_HEAD + 2, ch - T_HEAD - 4, s->n * T_ROW, ch - T_HEAD, s->scroll); return; }
    int i = (y - T_HEAD + s->scroll) / T_ROW;
    if (i >= 0 && i < s->n) s->sel_pid = s->p[i].pid;
}
static void tasks_wheel(win *w, int dz) { tasks_st *s = w->st; s->scroll -= dz * 3 * T_ROW; }
static void tasks_key(win *w, int k) {
    tasks_st *s = w->st;
    int idx = -1;
    for (int i = 0; i < s->n; i++) if (s->p[i].pid == s->sel_pid) idx = i;
    if (k == K_DOWN && idx + 1 < s->n) s->sel_pid = s->p[idx + 1].pid;
    if (k == K_UP && idx > 0) s->sel_pid = s->p[idx - 1].pid;
    if (k == K_DEL) end_task(w, s);
}
static void tasks_closed(win *w) { (void)w; tasks_win = 0; }
void app_tasks(void) {
    if (solo_spawn("tasks", 0)) return;
    if (tasks_win) { wm_restore(tasks_win); return; }
    win *w = wm_open("Task Manager", IC_TASKS, 620, 480);
    if (!w) return;
    tasks_st *s = kcalloc(sizeof *s);
    if (!s) { wm_close(w); return; }
    w->st = s;
    w->paint = tasks_paint; w->mouse = tasks_mouse; w->wheel = tasks_wheel; w->key = tasks_key; w->closed = tasks_closed;
    w->minw = 480; w->minh = 300;
    tasks_win = w;
    if (slop_hosted) s->sort = 2;                     /* lots of processes: busiest first */
    sample(s);
}
int app_tick(void) {
    if (!tasks_win) return 0;
    tasks_st *s = tasks_win->st;
    if (de_now() - s->last_sample < 1000) return 0;
    sample(s);
    return !tasks_win->minimized;
}
