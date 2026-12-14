/* slop-linux: run unmodified, statically linked Linux i386 programs.
 *
 * Programs talk to us through int 0x80 with the real Linux syscall numbers.
 * Files live in SlopFS, the terminal is the SlopOS console, and processes
 * get their own address space. There is one CPU and no scheduler: fork()
 * runs the child to completion first, then returns to the parent. That is
 * enough for a shell, scripts and pipelines (a pipe is an unbounded buffer
 * and the writer runs before the reader). */
#include "linux.h"
#include "cpu.h"
#include "lib.h"
#include "console.h"
#include "fs.h"
#include "timer.h"
#include "rtc.h"
#include "shell.h"
#include "io.h"

#define NFD 32
#define NPROC 16
#define NZOMBIE 16

enum { EPERM = 1, ENOENT, ESRCH, EINTR, EIO, ENXIO, E2BIG, ENOEXEC, EBADF, ECHILD, EAGAIN, ENOMEM, EACCES, EFAULT,
       EBUSY = 16, EEXIST, EXDEV, ENODEV, ENOTDIR, EISDIR, EINVAL, ENFILE, EMFILE, ENOTTY, ESPIPE = 29, EROFS = 30, EPIPE = 32,
       ENOSPC = 28, ERANGE = 34, ENAMETOOLONG = 36, ENOSYS = 38, ENOTEMPTY = 39, ENOTSUP = 95, EAFNOSUPPORT = 97 };

enum { F_TTY = 1, F_FILE, F_DIR, F_PIPE, F_NULL, F_ZERO, F_RANDOM, F_MEM };
typedef struct pipe_s { char *buf; uint32_t len, cap, rpos; int readers, writers; } pipe_s;
typedef struct file {
    int type, refs, flags, wr_end;
    uint32_t off;
    char path[FS_PATH];
    pipe_s *pipe;
    char *mem;
    uint32_t memlen;
} file;

#define KSTACK (256u << 10)
#define PIPE_SOFT (64u << 10)
enum { P_FREE, P_RUN, P_BLOCK, P_DEAD };
enum { B_CHILD = 1, B_PREAD, B_PWRITE, B_TTY, B_SLEEP, B_SIG };
typedef struct proc {
    uint8_t fx[512] __attribute__((aligned(16)));   /* FPU/SSE state while in the kernel */
    int state, pid, ppid, top;
    int bkind, bpid, eof_kick;                  /* what we're blocked on */
    void *bobj;
    uint32_t deadline;                          /* for B_TTY: wake at this time too (0 = never) */
    uint32_t *pd;
    file *fd[NFD];
    uint32_t cloexec;
    uint32_t brk_lo, brk, mmap_next;
    uint64_t tls[TLS_COUNT];
    char exe[FS_PATH], cwd[FS_PATH];
    uint8_t *kstack;
    uint32_t kesp;
    uint32_t umask;
    int status, pgid;
    uint32_t sigpend, sigmask, oldmask;         /* signals 1..32 as bits 0..31 */
    int restore_oldmask;
    struct { uint32_t handler, flags, restorer, mask; } act[33];
    struct { int pid, status; } zombie[NZOMBIE];
    int nzombie;
} proc;

static proc procs[NPROC];
static proc *cur;
static int next_pid = 100;
static uint32_t sched_esp;
static int sigint_pending, top_status, tty_pgrp;
static uint8_t default_fx[512] __attribute__((aligned(16)));
static file tty_file = { F_TTY, 1 << 30, 2, 0, 0, "/dev/tty", 0, 0, 0 };
static uint32_t boot_epoch;
static int have_fx;

/* ---------- small helpers ---------- */
static int uok(uint32_t p, uint32_t n) { return p >= USER_LO && p + n <= USER_HI && p + n >= p; }
#define UPTR(T, p) ((T *)(uintptr_t)(p))
static int ustr(uint32_t p, char *out, size_t max) {
    if (!uok(p, 1)) return -EFAULT;
    for (size_t i = 0; i < max; i++) {
        if (!uok(p + i, 1)) return -EFAULT;
        out[i] = *UPTR(char, p + i);
        if (!out[i]) return 0;
    }
    return -ENAMETOOLONG;
}
static uint32_t now_epoch(void) { return boot_epoch + timer_ms() / 1000; }
static uint32_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (uint32_t)(era * 146097 + doe - 719468);
}
static uint32_t hash_path(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h | 1; }

/* ---------- applets ---------- */
int linux_is_applet(const char *name) {
    fs_node *n = fs_lookup("/usr/share/busybox/applets");
    if (!n || !fs_lookup("/bin/busybox") || !*name) return 0;
    size_t l = strlen(name);
    for (const char *p = n->data; *p;) {
        const char *e = strchr(p, '\n');
        size_t k = e ? (size_t)(e - p) : strlen(p);
        if (k == l && !strncmp(p, name, l)) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

/* ---------- terminal (termios) ---------- */
#define ISIG 0x1
#define ICANON 0x2
#define ECHO 0x8
#define ICRNL 0x100
static struct { uint32_t iflag, oflag, cflag, lflag; uint8_t line, cc[19]; } tty;
static uint8_t tty_q[64];
static int tty_qn;
static char tty_line[512];
static int tty_line_len, tty_line_pos;
static int tty_eof;
static void tty_reset(void) {
    memset(&tty, 0, sizeof tty);
    tty.iflag = ICRNL | 0x2000;                 /* ICRNL | IXON-ish */
    tty.oflag = 0x5;                            /* OPOST | ONLCR */
    tty.cflag = 0xbf;                           /* B38400 CS8 CREAD */
    tty.lflag = ISIG | ICANON | ECHO | 0x10 | 0x20 | 0x200 | 0x800 | 0x8000;
    static const uint8_t cc[19] = { 3, 28, 127, 21, 4, 0, 1, 0, 17, 19, 26, 0, 18, 15, 23, 22, 0 };
    memcpy(tty.cc, cc, sizeof cc);
    tty_qn = 0; tty_line_len = tty_line_pos = 0; tty_eof = 0;
}
static void tty_qpush_s(const char *s) { while (*s && tty_qn < (int)sizeof tty_q) tty_q[tty_qn++] = (uint8_t)*s++; }
static void kill_self(int sig) __attribute__((noreturn));
static int block(int kind, void *obj, uint32_t deadline);
static void send_signal(proc *q, int sig);
/* pull keys from the console into tty_q, translated the way a Linux terminal would send them */
static void tty_pump(void) {
    if (console_break()) {
        if (tty.lflag & ISIG) sigint_pending = 1;
        else if (tty_qn < (int)sizeof tty_q) tty_q[tty_qn++] = 3;
    }
    int c;
    while (tty_qn < (int)sizeof tty_q - 8 && (c = console_trygetc()) >= 0) {
        switch (c) {
        case K_UP: tty_qpush_s("\x1b[A"); break;
        case K_DOWN: tty_qpush_s("\x1b[B"); break;
        case K_RIGHT: tty_qpush_s("\x1b[C"); break;
        case K_LEFT: tty_qpush_s("\x1b[D"); break;
        case K_HOME: tty_qpush_s("\x1b[H"); break;
        case K_END: tty_qpush_s("\x1b[F"); break;
        case K_DEL: tty_qpush_s("\x1b[3~"); break;
        case K_PGUP: tty_qpush_s("\x1b[5~"); break;
        case K_PGDN: tty_qpush_s("\x1b[6~"); break;
        case '\b': tty_q[tty_qn++] = 127; break;
        case '\n': tty_q[tty_qn++] = (tty.iflag & ICRNL) ? '\n' : '\r'; break;
        default: tty_q[tty_qn++] = (uint8_t)c;
        }
    }
}
static int tty_qpop(void) {
    if (!tty_qn) return -1;
    int c = tty_q[0];
    memmove(tty_q, tty_q + 1, (size_t)--tty_qn);
    return c;
}
static int tty_readable(void) {
    tty_pump();
    return tty_qn > 0 || tty_line_pos < tty_line_len || tty_eof;
}
static int tty_read(char *buf, uint32_t n) {
    if (!(tty.lflag & ICANON)) {
        uint32_t got = 0;
        int vmin = tty.cc[6], vtime = tty.cc[5];
        uint32_t start = timer_ms();
        for (;;) {
            tty_pump();
            while (got < n && tty_qn) buf[got++] = (char)tty_qpop();
            if (got >= n || (got && got >= (uint32_t)(vmin ? vmin : 1))) break;
            if (!vmin && (!vtime || timer_ms() - start >= (uint32_t)vtime * 100)) break;
            if (block(B_TTY, 0, vmin ? 0 : start + (uint32_t)vtime * 100) && !got) return -EINTR;
        }
        if (tty.lflag & ECHO) for (uint32_t i = 0; i < got; i++) if (buf[i] >= 32 && buf[i] < 127) kputc(buf[i]);
        return (int)got;
    }
    if (tty_line_pos >= tty_line_len) {
        if (tty_eof) { tty_eof = 0; return 0; }
        tty_line_len = tty_line_pos = 0;
        for (;;) {
            tty_pump();
            int c = tty_qpop();
            if (c < 0) { if (block(B_TTY, 0, 0)) return -EINTR; continue; }
            if (c == 4) {                       /* Ctrl-D */
                if (!tty_line_len) return 0;
                break;
            }
            if (c == 127 || c == 8) {
                if (tty_line_len) { tty_line_len--; if (tty.lflag & ECHO) kputs("\b \b"); }
                continue;
            }
            if (c == 21) { while (tty_line_len) { tty_line_len--; if (tty.lflag & ECHO) kputs("\b \b"); } continue; }
            if (c == 27) {                      /* swallow escape sequences in cooked mode */
                for (int k = 0; k < 4; k++) { uint32_t t = timer_ms(); int d; while ((d = tty_qpop()) < 0 && timer_ms() - t < 30) tty_pump(); if (d < 0 || (d >= 'A' && d <= 'Z') || d == '~') break; }
                continue;
            }
            if (c == '\r') c = '\n';
            if (c == '\n') {
                if (tty_line_len < (int)sizeof tty_line) tty_line[tty_line_len++] = '\n';
                if (tty.lflag & ECHO) kputc('\n');
                break;
            }
            if (c < 32 && c != '\t') continue;
            if (tty_line_len < (int)sizeof tty_line - 1) {
                tty_line[tty_line_len++] = (char)c;
                if (tty.lflag & ECHO) kputc((char)c);
            }
        }
    }
    int k = 0;
    while ((uint32_t)k < n && tty_line_pos < tty_line_len) buf[k++] = tty_line[tty_line_pos++];
    return k;
}
static void tty_write(const char *s, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) kputc(s[i]);
}

/* ---------- files ---------- */
static file *file_new(int type) {
    file *f = kcalloc(sizeof(file));
    if (f) { f->type = type; f->refs = 1; }
    return f;
}
static void file_get(file *f) { if (f) f->refs++; }
static void file_put(file *f) {
    if (!f || f == &tty_file) return;
    if (--f->refs > 0) return;
    if (f->type == F_PIPE && f->pipe) {
        pipe_s *p = f->pipe;
        if (f->wr_end) p->writers--; else p->readers--;
        if (p->readers <= 0 && p->writers <= 0) { kfree(p->buf); kfree(p); }
    }
    kfree(f->mem);
    kfree(f);
}
static int fd_alloc(proc *p, int min) {
    for (int i = min; i < NFD; i++) if (!p->fd[i]) return i;
    return -EMFILE;
}
static file *fd_get(int fd) { return (fd >= 0 && fd < NFD) ? cur->fd[fd] : 0; }

/* /proc and /dev */
static int is_dev(const char *abs) { return !strncmp(abs, "/dev/", 5); }
static char *proc_content(const char *abs, uint32_t *len) {
    char *b = kmalloc(2048);
    if (!b) return 0;
    b[0] = 0;
    size_t total, used;
    heap_stats(&total, &used);
    uint32_t up = timer_ms();
    if (!strcmp(abs, "/proc/version"))
        ksnprintf(b, 2048, "Linux version 6.6.6-slop (slopkernel@slopbox) (SlopOS " SLOPOS_VERSION ", hand-made slop) #1 SMP PREEMPT_SLOP\n");
    else if (!strcmp(abs, "/proc/uptime"))
        ksnprintf(b, 2048, "%u.%02u %u.%02u\n", up / 1000, up % 1000 / 10, up / 1000, up % 1000 / 10);
    else if (!strcmp(abs, "/proc/loadavg"))
        ksnprintf(b, 2048, "0.69 0.42 0.13 1/%d %d\n", 1, next_pid);
    else if (!strcmp(abs, "/proc/meminfo")) {
        uint32_t tk = (uint32_t)(total / 1024), fk = (uint32_t)((total - used) / 1024);
        ksnprintf(b, 2048, "MemTotal:       %8u kB\nMemFree:        %8u kB\nMemAvailable:   %8u kB\nBuffers:               0 kB\n"
                  "Cached:                0 kB\nSwapCached:            0 kB\nSlop:           %8u kB\nSwapTotal:             0 kB\nSwapFree:              0 kB\n",
                  tk, fk, fk, (uint32_t)(used / 1024));
    } else if (!strcmp(abs, "/proc/cpuinfo"))
        ksnprintf(b, 2048, "processor\t: 0\nvendor_id\t: SlopIntel\nmodel name\t: Slop(R) Core(TM) i686 @ vibes GHz\nflags\t\t: fpu tsc cmov sse sse2 slop\nbogomips\t: 69.42\n\n");
    else if (!strcmp(abs, "/proc/mounts") || !strcmp(abs, "/proc/self/mounts"))
        ksnprintf(b, 2048, "slopfs / slopfs rw,relatime 0 0\nproc /proc proc rw 0 0\ndevtmpfs /dev devtmpfs rw 0 0\n");
    else if (!strcmp(abs, "/proc/filesystems"))
        ksnprintf(b, 2048, "nodev\tslopfs\nnodev\tproc\n");
    else { kfree(b); return 0; }
    *len = (uint32_t)strlen(b);
    return b;
}
static void make_virtual_nodes(void) {
    static const char *const devs[] = { "/dev/null", "/dev/zero", "/dev/tty", "/dev/console", "/dev/urandom", "/dev/random",
        "/dev/stdin", "/dev/stdout", "/dev/stderr", 0 };
    static const char *const prc[] = { "/proc/version", "/proc/uptime", "/proc/loadavg", "/proc/meminfo", "/proc/cpuinfo",
        "/proc/mounts", "/proc/filesystems", 0 };
    fs_mkdir_p("/dev"); fs_mkdir_p("/proc/self"); fs_mkdir_p("/tmp"); fs_mkdir_p("/usr/bin"); fs_mkdir_p("/sbin");
    for (int i = 0; devs[i]; i++) if (!fs_lookup(devs[i])) fs_write(devs[i], "", 0);
    for (int i = 0; prc[i]; i++) if (!fs_lookup(prc[i])) fs_write(prc[i], "", 0);
    if (!fs_lookup("/proc/self/exe")) fs_write("/proc/self/exe", "", 0);
}

/* resolve a user path, relative to dirfd for the *at() calls */
#define AT_FDCWD (-100)
static int upath_at(int dirfd, uint32_t up, char *abs) {
    char raw[FS_PATH];
    int r = ustr(up, raw, sizeof raw);
    if (r) return r;
    if (!raw[0]) return -ENOENT;
    char save[FS_PATH];
    kstrlcpy(save, fs_cwd, FS_PATH);
    if (raw[0] != '/' && dirfd != AT_FDCWD) {
        file *f = fd_get(dirfd);
        if (!f) return -EBADF;
        if (f->type != F_DIR) return -ENOTDIR;
        kstrlcpy(fs_cwd, f->path, FS_PATH);
    }
    r = fs_resolve(raw, abs) ? -ENAMETOOLONG : 0;
    kstrlcpy(fs_cwd, save, FS_PATH);
    if (!r && !strcmp(abs, "/proc/self/exe") && cur) kstrlcpy(abs, cur->exe, FS_PATH);
    if (!r && !strcmp(abs, "/dev/stdin")) kstrlcpy(abs, "/dev/tty", FS_PATH);
    return r;
}

static int do_open(const char *abs, uint32_t flags) {
    int acc = flags & 3;
    file *f = 0;
    if (is_dev(abs)) {
        if (!strcmp(abs, "/dev/null")) f = file_new(F_NULL);
        else if (!strcmp(abs, "/dev/zero")) f = file_new(F_ZERO);
        else if (!strcmp(abs, "/dev/urandom") || !strcmp(abs, "/dev/random")) f = file_new(F_RANDOM);
        else if (!strcmp(abs, "/dev/tty") || !strcmp(abs, "/dev/console") || !strcmp(abs, "/dev/stdout") || !strcmp(abs, "/dev/stderr")) { f = &tty_file; }
    }
    if (!f && !strncmp(abs, "/proc/", 6)) {
        uint32_t len;
        char *c = proc_content(abs, &len);
        if (c) { f = file_new(F_MEM); if (!f) { kfree(c); return -ENOMEM; } f->mem = c; f->memlen = len; }
    }
    if (!f) {
        fs_node *n = fs_lookup(abs);
        if (n && (flags & 0x40) && (flags & 0x80)) return -EEXIST;
        if (!n) {
            if (!(flags & 0x40)) return -ENOENT;
            n = fs_write(abs, "", 0);
            if (!n) { char par[FS_PATH]; fs_parent(abs, par); fs_node *pn = fs_lookup(par); return !pn ? -ENOENT : !pn->dir ? -ENOTDIR : -ENOSPC; }
        }
        if (n->dir) {
            if (acc) return -EISDIR;
            f = file_new(F_DIR);
        } else {
            if (flags & 0x10000) return -ENOTDIR;
            if ((flags & 0x200) && acc) fs_write(abs, "", 0);
            f = file_new(F_FILE);
        }
        if (!f) return -ENOMEM;
        kstrlcpy(f->path, abs, FS_PATH);
    }
    if (f != &tty_file) f->flags = (int)flags;
    int fd = fd_alloc(cur, 0);
    if (fd < 0) { file_put(f); return fd; }
    cur->fd[fd] = f;
    if (flags & 0x80000) cur->cloexec |= 1u << fd; else cur->cloexec &= ~(1u << fd);
    return fd;
}

static int file_read(file *f, char *buf, uint32_t n) {
    switch (f->type) {
    case F_TTY: return tty_read(buf, n);
    case F_NULL: return 0;
    case F_ZERO: memset(buf, 0, n); return (int)n;
    case F_RANDOM: for (uint32_t i = 0; i < n; i++) buf[i] = (char)rng(); return (int)n;
    case F_DIR: return -EISDIR;
    case F_MEM: {
        if (f->off >= f->memlen) return 0;
        uint32_t k = f->memlen - f->off < n ? f->memlen - f->off : n;
        memcpy(buf, f->mem + f->off, k); f->off += k; return (int)k;
    }
    case F_PIPE: {
        pipe_s *p = f->pipe;
        if (f->wr_end) return -EBADF;
        uint32_t avail;
        while (!(avail = p->len - p->rpos)) {
            if (p->writers <= 0 || cur->eof_kick) { cur->eof_kick = 0; return 0; }
            if (block(B_PREAD, p, 0)) return -EINTR;
        }
        uint32_t k = avail < n ? avail : n;
        memcpy(buf, p->buf + p->rpos, k);
        p->rpos += k;
        if (p->rpos == p->len) p->rpos = p->len = 0;
        else if (p->rpos > PIPE_SOFT) { memmove(p->buf, p->buf + p->rpos, p->len - p->rpos); p->len -= p->rpos; p->rpos = 0; }
        return (int)k;
    }
    case F_FILE: {
        if ((f->flags & 3) == 1) return -EBADF;
        fs_node *nd = fs_lookup(f->path);
        if (!nd || f->off >= nd->size) return 0;
        uint32_t k = (uint32_t)nd->size - f->off < n ? (uint32_t)nd->size - f->off : n;
        memcpy(buf, nd->data + f->off, k); f->off += k; return (int)k;
    }
    }
    return -EBADF;
}
static int file_write(file *f, const char *buf, uint32_t n) {
    switch (f->type) {
    case F_TTY: tty_write(buf, n); return (int)n;
    case F_NULL: case F_ZERO: case F_RANDOM: return (int)n;
    case F_DIR: return -EISDIR;
    case F_MEM: return -EACCES;
    case F_PIPE: {
        pipe_s *p = f->pipe;
        if (!f->wr_end) return -EBADF;
        while (p->readers > 0 && p->len - p->rpos >= PIPE_SOFT && !cur->eof_kick) if (block(B_PWRITE, p, 0)) return -EINTR;
        cur->eof_kick = 0;
        if (p->readers <= 0) return -EPIPE;
        if (p->len + n > (8u << 20)) return -EPIPE;
        if (p->len + n > p->cap) {
            uint32_t cap = p->cap ? p->cap : 4096;
            while (cap < p->len + n) cap *= 2;
            char *nb = krealloc(p->buf, cap);
            if (!nb) return -ENOMEM;
            p->buf = nb; p->cap = cap;
        }
        memcpy(p->buf + p->len, buf, n); p->len += n;
        return (int)n;
    }
    case F_FILE: {
        if (!(f->flags & 3)) return -EBADF;
        fs_node *nd = fs_lookup(f->path);
        if (!nd) nd = fs_write(f->path, "", 0);
        if (!nd) return -ENOENT;
        if (f->flags & 0x400) f->off = (uint32_t)nd->size;
        if (f->off == nd->size) { if (fs_append(f->path, buf, n)) return -ENOSPC; }
        else if (fs_write_at(f->path, f->off, buf, n)) return -ENOSPC;
        f->off += n;
        return (int)n;
    }
    }
    return -EBADF;
}

/* ---------- stat ---------- */
typedef struct { uint32_t mode, size, ino, nlink; uint32_t rdev; } kstat;
static int stat_path(const char *abs, kstat *st) {
    fs_node *n = fs_lookup(abs);
    if (!n) return -ENOENT;
    memset(st, 0, sizeof *st);
    st->ino = hash_path(abs);
    st->nlink = n->dir ? 2 : 1;
    if (n->dir) st->mode = 040755;
    else if (is_dev(abs)) { st->mode = 020666; st->rdev = (1 << 8) | 3; }
    else {
        int exec = (n->size >= 4 && !memcmp(n->data, "\x7f" "ELF", 4)) || (n->size >= 2 && n->data[0] == '#' && n->data[1] == '!')
                   || !strncmp(abs, "/bin/", 5) || !strncmp(abs, "/usr/bin/", 9) || !strncmp(abs, "/sbin/", 6);
        st->mode = exec ? 0100755 : 0100644;
        st->size = (uint32_t)n->size;
        if (!strncmp(abs, "/proc/", 6) && strcmp(abs, "/proc/self/exe")) st->mode = 0100444;
    }
    return 0;
}
static int stat_file(file *f, kstat *st) {
    memset(st, 0, sizeof *st);
    switch (f->type) {
    case F_TTY: st->mode = 020620; st->rdev = (4 << 8) | 1; st->ino = 3; st->nlink = 1; return 0;
    case F_NULL: case F_ZERO: case F_RANDOM: st->mode = 020666; st->ino = 4; st->nlink = 1; return 0;
    case F_PIPE: st->mode = 010600; st->ino = 5; st->nlink = 1; return 0;
    case F_MEM: st->mode = 0100444; st->size = f->memlen; st->ino = hash_path(f->path); st->nlink = 1; return 0;
    default: return stat_path(f->path, st);
    }
}
static void put_stat64(uint32_t up, const kstat *s) {
    uint8_t *b = UPTR(uint8_t, up);
    memset(b, 0, 96);
    *(uint64_t *)(b + 0) = 0x801;               /* st_dev */
    *(uint32_t *)(b + 12) = s->ino;
    *(uint32_t *)(b + 16) = s->mode;
    *(uint32_t *)(b + 20) = s->nlink;
    *(uint64_t *)(b + 32) = s->rdev;
    *(uint64_t *)(b + 44) = s->size;
    *(uint32_t *)(b + 52) = 4096;
    *(uint64_t *)(b + 56) = (s->size + 511) / 512;
    *(uint32_t *)(b + 64) = boot_epoch;
    *(uint32_t *)(b + 72) = boot_epoch;
    *(uint32_t *)(b + 80) = boot_epoch;
    *(uint64_t *)(b + 88) = s->ino;
}
static void put_statx(uint32_t up, const kstat *s) {
    uint8_t *b = UPTR(uint8_t, up);
    memset(b, 0, 256);
    *(uint32_t *)(b + 0) = 0x7ff;               /* STATX_BASIC_STATS */
    *(uint32_t *)(b + 4) = 4096;
    *(uint32_t *)(b + 16) = s->nlink;
    *(uint16_t *)(b + 28) = (uint16_t)s->mode;
    *(uint64_t *)(b + 32) = s->ino;
    *(uint64_t *)(b + 40) = s->size;
    *(uint64_t *)(b + 48) = (s->size + 511) / 512;
    for (int o = 64; o <= 112; o += 16) *(int64_t *)(b + o) = boot_epoch;
    *(uint32_t *)(b + 128) = s->rdev >> 8;
    *(uint32_t *)(b + 132) = s->rdev & 0xff;
    *(uint32_t *)(b + 136) = 8;
    *(uint32_t *)(b + 140) = 1;
}

/* ---------- processes and the scheduler ----------
 * Cooperative: a process runs until it blocks (on a child, a pipe, a sleep
 * or the keyboard) or exits; then the scheduler, on the shell's stack,
 * picks the next one that can make progress. */
static proc *proc_alloc(void) {
    for (int i = 0; i < NPROC; i++) if (procs[i].state == P_FREE) {
        uint8_t *ks = kmalloc(KSTACK);
        if (!ks) return 0;
        memset(&procs[i], 0, sizeof procs[i]);
        procs[i].state = P_BLOCK;               /* not runnable until prepared */
        procs[i].kstack = ks;
        procs[i].pid = next_pid++;
        procs[i].umask = 022;
        memcpy(procs[i].fx, default_fx, sizeof default_fx);
        return &procs[i];
    }
    return 0;
}
static proc *find_pid(int pid) {
    for (int i = 0; i < NPROC; i++) if (procs[i].state != P_FREE && procs[i].pid == pid) return &procs[i];
    return 0;
}
static void proc_close_fds(proc *p) {
    for (int i = 0; i < NFD; i++) { file_put(p->fd[i]); p->fd[i] = 0; }
}
static void tls_install(proc *p) { for (int i = 0; i < TLS_COUNT; i++) tls_set(i, p ? p->tls[i] : 0); }
/* give p a kernel stack that will iret into user mode with *frame */
static void proc_prepare(proc *p, const regs *frame) {
    uint32_t *sp = (uint32_t *)(p->kstack + KSTACK);
    sp -= sizeof(regs) / 4;
    memcpy(sp, frame, sizeof(regs));
    *--sp = (uint32_t)proc_entry;
    for (int i = 0; i < 4; i++) *--sp = 0;      /* ebp ebx esi edi */
    p->kesp = (uint32_t)sp;
    p->state = P_RUN;
}
void proc_bootstrap(void) {
    if (have_fx) __asm__ volatile("fxrstor (%0)" :: "r"(cur->fx) : "memory");
}
static int live_children(proc *p, int pid) {
    int n = 0;
    for (int i = 0; i < NPROC; i++) {
        proc *q = &procs[i];
        if ((q->state == P_RUN || q->state == P_BLOCK) && q->ppid == p->pid && (pid <= 0 || q->pid == pid)) n++;
    }
    return n;
}
static int has_zombie(proc *p, int pid) {
    for (int i = 0; i < p->nzombie; i++) if (pid <= 0 || p->zombie[i].pid == pid) return 1;
    return 0;
}
/* p is gone: tell its parent, orphan its children, drop its files */
static void proc_died(proc *p, int status) {
    p->state = P_DEAD;
    p->status = status;
    if (p->top) top_status = status;
    proc_close_fds(p);
    proc *par = find_pid(p->ppid);
    if (par && par->state != P_DEAD && par->nzombie < NZOMBIE) {
        par->zombie[par->nzombie].pid = p->pid;
        par->zombie[par->nzombie].status = status;
        par->nzombie++;
        send_signal(par, 17);
    }
    for (int i = 0; i < NPROC; i++) if (procs[i].state != P_FREE && procs[i].ppid == p->pid) procs[i].ppid = 0;
}
static void proc_reap(proc *p) {
    if (pd_current() == p->pd) pd_switch(0);
    pd_free(p->pd);
    kfree(p->kstack);
    memset(p, 0, sizeof *p);
    p->state = P_FREE;
}
static void to_scheduler(void) {
    kstrlcpy(cur->cwd, fs_cwd, FS_PATH);
    kswitch(&cur->kesp, sched_esp);
}
static int sig_default_ignored(int sig);
static uint32_t sig_ignored_mask(proc *p) {
    uint32_t m = 0;
    for (int i = 1; i <= 32; i++)
        if (i != 9 && (p->act[i].handler == 1 || (p->act[i].handler == 0 && sig_default_ignored(i)))) m |= 1u << (i - 1);
    return m;
}
static int sig_deliverable(proc *p) {
    p->sigpend &= ~sig_ignored_mask(p);
    return (p->sigpend & ~p->sigmask) != 0;
}
static int block(int kind, void *obj, uint32_t deadline) {
    if (sig_deliverable(cur)) return 1;
    cur->state = P_BLOCK;
    cur->bkind = kind;
    cur->bobj = obj;
    cur->deadline = deadline;
    to_scheduler();
    return sig_deliverable(cur);
}
static void proc_exit(int status) __attribute__((noreturn));
static void proc_exit(int status) {
    proc_died(cur, status);
    to_scheduler();
    for (;;) __asm__ volatile("hlt");          /* not reached: the scheduler never resumes the dead */
}
static const char *signame(int sig) {
    switch (sig) {
    case 2: return ""; case 4: return "Illegal instruction"; case 5: return "Trace/breakpoint trap";
    case 6: return "Aborted"; case 8: return "Floating point exception"; case 9: return "Killed";
    case 11: return "Segmentation fault"; case 13: return ""; case 15: return "Terminated";
    }
    return "Killed by a slop signal";
}
static void kill_self(int sig) {
    if (cur->top && *signame(sig)) kprintf("%s\n", signame(sig));
    proc_exit(sig & 0x7f);
}
/* ---------- signals ---------- */
#define SA_RESTART 0x10000000u
#define SA_NODEFER 0x40000000u
#define SA_RESETHAND 0x80000000u
#define SA_SIGINFO 0x4u
#define SA_RESTORER 0x04000000u
static int sig_default_ignored(int sig) { return sig == 17 || sig == 18 || sig == 20 || sig == 21 || sig == 22 || sig == 23 || sig == 28 || sig == 19; }
static void send_signal(proc *q, int sig) {
    if (!q || sig < 1 || sig > 32 || (q->state != P_RUN && q->state != P_BLOCK)) return;
    uint32_t bit = 1u << (sig - 1), h = q->act[sig].handler;
    if (sig != 9 && h == 1) return;             /* SIG_IGN */
    if (sig != 9 && h == 0 && sig_default_ignored(sig)) return;
    if (sig == 9 || (h == 0 && !(q->sigmask & bit))) {   /* default action: die */
        if (q == cur) { q->sigpend |= bit; return; }
        proc_died(q, sig);
        return;
    }
    q->sigpend |= bit;
}
/* Ctrl-C: SIGINT to the terminal's foreground process group */
static void deliver_sigint(void) {
    sigint_pending = 0;
    kputs("^C\n");
    int hit = 0;
    for (int i = 0; i < NPROC; i++) {
        proc *q = &procs[i];
        if ((q->state == P_RUN || q->state == P_BLOCK) && tty_pgrp && q->pgid == tty_pgrp) { send_signal(q, 2); hit = 1; }
    }
    if (!hit) for (int i = 0; i < NPROC; i++) if (procs[i].state == P_RUN || procs[i].state == P_BLOCK) send_signal(&procs[i], 2);
}
/* on the way back to user mode: run a handler (or the default action) */
static void deliver_signals(regs *r, uint32_t nr, uint32_t ret) {
    for (;;) {
        uint32_t ready = cur->sigpend & ~cur->sigmask;
        if (!ready) break;
        int sig = 1;
        while (!(ready & (1u << (sig - 1)))) sig++;
        uint32_t bit = 1u << (sig - 1);
        cur->sigpend &= ~bit;
        uint32_t h = cur->act[sig].handler, fl = cur->act[sig].flags;
        if (h == 1 && sig != 9) continue;
        if (h == 0 || sig == 9) { if (sig_default_ignored(sig)) continue; kill_self(sig); }
        /* restart an interrupted syscall after the handler, if asked */
        if ((int32_t)ret == -EINTR && (fl & SA_RESTART) && nr != 179 && nr != 29 && nr != 162 && nr != 407) { r->eip -= 2; r->eax = nr; }
        uint32_t f = ((r->useresp - 1024) & ~15u) - 4;   /* (f + 4) is 16-aligned, as the ABI wants */
        if (!uok(f, 960)) kill_self(11);
        uint8_t *F = UPTR(uint8_t, f);
        memset(F, 0, 900);
        uint32_t tramp = f + 356;
        F[356] = 0xb8; *(uint32_t *)(F + 357) = 173; F[361] = 0xcd; F[362] = 0x80;   /* mov eax,173; int 0x80 */
        *(uint32_t *)(F + 0) = (fl & SA_RESTORER) && cur->act[sig].restorer ? cur->act[sig].restorer : tramp;
        *(uint32_t *)(F + 4) = (uint32_t)sig;
        *(uint32_t *)(F + 8) = f + 100;
        *(uint32_t *)(F + 12) = f + 228;
        memcpy(F + 16, r, sizeof(regs));
        *(uint32_t *)(F + 92) = cur->restore_oldmask ? cur->oldmask : cur->sigmask;
        *(uint32_t *)(F + 96) = 0x5105f00d;
        *(int *)(F + 100) = sig;                /* siginfo: signo, errno, code */
        *(uint32_t *)(F + 228 + 108) = *(uint32_t *)(F + 92);   /* uc_sigmask */
        memcpy(F + 388, cur->fx, 512);
        cur->restore_oldmask = 0;
        cur->sigmask |= cur->act[sig].mask | ((fl & SA_NODEFER) ? 0 : bit);
        cur->sigmask &= ~((1u << 8) | (1u << 18));   /* KILL and STOP can't be blocked */
        if (fl & SA_RESETHAND) cur->act[sig].handler = 0;
        r->useresp = f;
        r->eip = h;
        r->eax = (uint32_t)sig;
        r->edx = f + 100;
        r->ecx = f + 228;
        r->cs = SEL_UCODE;
        r->ds = r->es = r->ss = SEL_UDATA;
        r->eflags = (r->eflags & ~0x100u) | 0x202;
        (void)SA_SIGINFO;
        break;                                  /* one handler at a time; the rest at the next exit */
    }
}
static uint32_t sys_sigreturn(regs *r, int rt) {
    uint32_t ctx = r->useresp + (rt ? 12 : 8);
    uint8_t *F = UPTR(uint8_t, ctx - 16);
    if (!uok(ctx - 16, 900) || *(uint32_t *)(F + 96) != 0x5105f00d) kill_self(11);
    regs saved;
    memcpy(&saved, F + 16, sizeof saved);
    cur->sigmask = *(uint32_t *)(F + 92) & ~((1u << 8) | (1u << 18));
    memcpy(cur->fx, F + 388, 512);
    saved.cs = SEL_UCODE;
    saved.ss = SEL_UDATA;
    if ((saved.ds & 3) != 3) saved.ds = SEL_UDATA;
    if ((saved.es & 3) != 3) saved.es = SEL_UDATA;
    if (saved.fs && (saved.fs & 3) != 3) saved.fs = 0;
    if (saved.gs && (saved.gs & 3) != 3) saved.gs = 0;
    saved.eflags = (saved.eflags & 0xCD5u) | 0x202;
    *r = saved;
    return r->eax;
}

static int can_run(proc *p) {
    if (p->state == P_RUN) return 1;
    if (p->state != P_BLOCK) return 0;
    if (sig_deliverable(p)) return 1;           /* signals interrupt any wait */
    pipe_s *pp = p->bobj;
    switch (p->bkind) {
    case B_CHILD: return has_zombie(p, p->bpid) || !live_children(p, p->bpid);
    case B_PREAD: return pp->len > pp->rpos || pp->writers <= 0;
    case B_PWRITE: return pp->len - pp->rpos < PIPE_SOFT || pp->readers <= 0;
    case B_TTY: return tty_readable() || (p->deadline && (int32_t)(timer_ms() - p->deadline) >= 0);
    case B_SLEEP: return (int32_t)(timer_ms() - p->deadline) >= 0;
    }
    return 0;
}
static void run_proc(proc *p) {
    cur = p;
    p->state = P_RUN;
    pd_switch(p->pd);
    tls_install(p);
    kstrlcpy(fs_cwd, p->cwd, FS_PATH);
    tss.esp0 = (uint32_t)p->kstack + KSTACK;
    kstack_base = (uintptr_t)p->kstack;
    kswitch(&sched_esp, p->kesp);
    kstack_base = 0;
    cur = 0;
}
/* run until the top process is gone; returns its wait status */
static int schedule(proc *top) {
    int toppid = top->pid, rr = 0;
    for (;;) {
        for (int i = 0; i < NPROC; i++) if (procs[i].state == P_DEAD) proc_reap(&procs[i]);
        if (!find_pid(toppid)) break;
        if (sigint_pending) deliver_sigint();
        for (int i = 0; i < NPROC; i++) if (procs[i].state == P_DEAD) proc_reap(&procs[i]);
        if (!find_pid(toppid)) break;
        proc *n = 0;
        for (int k = 0; k < NPROC && !n; k++) {
            proc *q = &procs[(rr + k) % NPROC];
            if (q->state != P_FREE && q->state != P_DEAD && can_run(q)) { n = q; rr = (rr + k + 1) % NPROC; }
        }
        if (n) { run_proc(n); continue; }
        int waiting = 0;                        /* someone waiting on time or the keyboard? then idle */
        for (int i = 0; i < NPROC; i++) if (procs[i].state == P_BLOCK && (procs[i].bkind == B_TTY || procs[i].bkind == B_SLEEP)) waiting = 1;
        if (waiting) { tty_pump(); cpu_relax(); continue; }
        /* everyone is waiting on everyone: break the tie at a pipe */
        proc *v = 0;
        for (int i = 0; i < NPROC && !v; i++)
            if (procs[i].state == P_BLOCK && (procs[i].bkind == B_PREAD || procs[i].bkind == B_PWRITE)) v = &procs[i];
        if (v) { v->eof_kick = 1; v->state = P_RUN; continue; }
        break;                                  /* should not happen */
    }
    /* whatever is left (background jobs) goes down with the top process */
    for (int i = 0; i < NPROC; i++) if (procs[i].state != P_FREE) { if (procs[i].state != P_DEAD) proc_died(&procs[i], 9); proc_reap(&procs[i]); }
    pd_switch(0);
    tls_install(0);
    return top_status;
}

/* ---------- ELF loading ---------- */
typedef struct { uint8_t ident[16]; uint16_t type, machine; uint32_t version, entry, phoff, shoff, flags;
                 uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } elf_hdr;
typedef struct { uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align; } elf_phdr;

static int is_elf(const fs_node *n) { return n && !n->dir && n->size >= 52 && !memcmp(n->data, "\x7f" "ELF", 4); }
int linux_is_elf(const char *abs) { return is_elf(fs_lookup(abs)); }

/* load into the current address space and fill in a fresh user frame */
static int elf_load(proc *p, const char *abs, char **argv, char **envp, regs *fr) {
    fs_node *n = fs_lookup(abs);
    if (!n || n->dir) return -ENOENT;
    if (!is_elf(n)) return -ENOEXEC;
    const elf_hdr *h = (const elf_hdr *)n->data;
    if (h->ident[4] != 1 || h->ident[5] != 1 || h->machine != 3 || (h->type != 2 && h->type != 3)) {
        kprintf("slop-linux: %s: not an i386 Linux program (64-bit? ARM? slop?)\n", fs_basename(abs));
        return -ENOEXEC;
    }
    if (h->phoff + (uint32_t)h->phnum * sizeof(elf_phdr) > n->size) return -ENOEXEC;
    const elf_phdr *ph = (const elf_phdr *)(n->data + h->phoff);
    uint32_t base = h->type == 3 ? USER_LO : 0, end = 0, phdr_va = 0;
    for (int i = 0; i < h->phnum; i++) if (ph[i].type == 3) {
        kprintf("slop-linux: %s is dynamically linked. SlopOS has no ld.so (yet): use a static build.\n", fs_basename(abs));
        return -ENOEXEC;
    }
    for (int i = 0; i < h->phnum; i++) {
        const elf_phdr *s = &ph[i];
        if (s->type != 1 || !s->memsz) continue;
        uint32_t va = s->vaddr + base;
        if (!uok(va, s->memsz) || s->offset + s->filesz > n->size || s->filesz > s->memsz) return -ENOEXEC;
        if (vm_map_range(va, va + s->memsz)) return -ENOMEM;
        memcpy(UPTR(void, va), n->data + s->offset, s->filesz);
        memset(UPTR(uint8_t, va + s->filesz), 0, s->memsz - s->filesz);
        if (va + s->memsz > end) end = va + s->memsz;
        if (h->phoff >= s->offset && h->phoff < s->offset + s->filesz) phdr_va = va + (h->phoff - s->offset);
    }
    if (!end) return -ENOEXEC;
    p->brk_lo = p->brk = (end + 4095) & ~4095u;
    p->mmap_next = USER_MMAP_LO;

    /* the initial stack: strings, then auxv/envp/argv/argc */
    if (vm_map_range(USER_STACK_TOP - (128u << 10), USER_STACK_TOP)) return -ENOMEM;
    uint32_t sp = USER_STACK_TOP - 16;
    int argc = 0, envc = 0;
    while (argv[argc]) argc++;
    while (envp[envc]) envc++;
    uint32_t aptr[64], eptr[64];
    if (argc > 64 || envc > 64) return -E2BIG;
    for (int i = envc - 1; i >= 0; i--) { size_t l = strlen(envp[i]) + 1; sp -= l; memcpy(UPTR(void, sp), envp[i], l); eptr[i] = sp; }
    for (int i = argc - 1; i >= 0; i--) { size_t l = strlen(argv[i]) + 1; sp -= l; memcpy(UPTR(void, sp), argv[i], l); aptr[i] = sp; }
    size_t el = strlen(abs) + 1; sp -= el; memcpy(UPTR(void, sp), abs, el); uint32_t execfn = sp;
    sp -= 5; memcpy(UPTR(void, sp), "i686", 5); uint32_t plat = sp;
    sp &= ~15u; sp -= 16;
    for (int i = 0; i < 16; i++) UPTR(uint8_t, sp)[i] = (uint8_t)rng();
    uint32_t rnd = sp;
    uint32_t edx_feat = 0;
    { uint32_t a = 1, b, c, d; __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d)); edx_feat = d; }
    uint32_t aux[][2] = { { 3, phdr_va }, { 4, sizeof(elf_phdr) }, { 5, h->phnum }, { 6, 4096 }, { 7, 0 }, { 8, 0 },
        { 9, h->entry + base }, { 11, 0 }, { 12, 0 }, { 13, 0 }, { 14, 0 }, { 15, plat }, { 16, edx_feat }, { 17, 100 },
        { 23, 0 }, { 25, rnd }, { 26, 0 }, { 31, execfn }, { 0, 0 } };
    int naux = sizeof aux / sizeof aux[0];
    uint32_t words = 1 + (uint32_t)argc + 1 + (uint32_t)envc + 1 + (uint32_t)naux * 2;
    sp -= words * 4;
    sp &= ~15u;
    uint32_t *w = UPTR(uint32_t, sp);
    *w++ = (uint32_t)argc;
    for (int i = 0; i < argc; i++) *w++ = aptr[i];
    *w++ = 0;
    for (int i = 0; i < envc; i++) *w++ = eptr[i];
    *w++ = 0;
    for (int i = 0; i < naux; i++) { *w++ = aux[i][0]; *w++ = aux[i][1]; }

    memset(fr, 0, sizeof *fr);
    fr->eip = h->entry + base;
    fr->useresp = sp;
    fr->cs = SEL_UCODE;
    fr->ss = fr->ds = fr->es = fr->fs = fr->gs = SEL_UDATA;
    fr->eflags = 0x202;                         /* IF: the PIT tick may interrupt user code */
    kstrlcpy(p->exe, abs, FS_PATH);
    memset(p->tls, 0, sizeof p->tls);
    tls_install(p);
    return 0;
}

/* find what to execute: ELF, #! script, busybox applet, or SlopScript */
#define EXEC_ELF 1
#define EXEC_SLOP 2
static int exec_resolve(const char *abs, char **argv, char *target, char **nargv, int max, char *scratch) {
    fs_node *n = fs_lookup(abs);
    int argc = 0;
    while (argv[argc]) argc++;
    if (!n) {
        const char *b = fs_basename(abs);
        if (linux_is_applet(b) || !strcmp(b, "bash")) {
            kstrlcpy(target, "/bin/busybox", FS_PATH);
            int k = 0;
            nargv[k++] = !strcmp(b, "bash") ? (char *)"sh" : argv[0];
            for (int i = 1; i < argc && k < max - 1; i++) nargv[k++] = argv[i];
            nargv[k] = 0;
            return EXEC_ELF;
        }
        return -ENOENT;
    }
    if (n->dir) return -EACCES;
    if (is_elf(n)) {
        kstrlcpy(target, abs, FS_PATH);
        for (int i = 0; i <= argc && i < max; i++) nargv[i] = argv[i];
        return EXEC_ELF;
    }
    if (n->size > 2 && n->data[0] == '#' && n->data[1] == '!') {
        /* #!interp [arg] */
        size_t i = 2, k = 0;
        while (i < n->size && n->data[i] == ' ') i++;
        while (i < n->size && n->data[i] != '\n' && k < 200) scratch[k++] = n->data[i++];
        scratch[k] = 0;
        char *interp = scratch, *arg = 0;
        for (char *q = scratch; *q; q++) if (*q == ' ') { *q = 0; arg = q + 1; while (*arg == ' ') arg++; if (!*arg) arg = 0; break; }
        char iabs[FS_PATH];
        if (fs_resolve(interp, iabs)) return -ENOEXEC;
        int j = 0;
        char *tmp[64];
        tmp[j++] = interp;
        if (arg) tmp[j++] = arg;
        tmp[j++] = (char *)abs;
        for (int q = 1; q < argc && j < 63; q++) tmp[j++] = argv[q];
        tmp[j] = 0;
        int r = exec_resolve(iabs, tmp, target, nargv, max, scratch + 256);
        return r == EXEC_SLOP ? -ENOEXEC : r;
    }
    /* anything else in SlopOS is SlopScript */
    kstrlcpy(target, abs, FS_PATH);
    for (int i = 0; i <= argc && i < max; i++) nargv[i] = argv[i];
    return EXEC_SLOP;
}

/* copy a user argv/envp into one kernel block */
static char **copy_strv(uint32_t uv, char **dst, int max, char **pool, char *pool_end) {
    int k = 0;
    if (uv) {
        if (!uok(uv, 4)) return 0;
        for (;; k++) {
            if (k >= max - 1 || !uok(uv + 4 * (uint32_t)k, 4)) return 0;
            uint32_t s = UPTR(uint32_t, uv)[k];
            if (!s) break;
            if (ustr(s, *pool, (size_t)(pool_end - *pool))) return 0;
            dst[k] = *pool;
            *pool += strlen(*pool) + 1;
        }
    }
    dst[k] = 0;
    return dst;
}

static char **default_env(void) {
    static char cols[24], lines[24];
    ksnprintf(cols, sizeof cols, "COLUMNS=%d", con_w);
    ksnprintf(lines, sizeof lines, "LINES=%d", con_h);
    static char *env[] = { "HOME=/home", "PATH=/bin:/usr/bin:/sbin:/usr/sbin", "TERM=linux", "USER=root", "LOGNAME=root",
        "SHELL=/bin/sh", "HOSTNAME=slopbox", "PS1=\\[\\e[1;32m\\]\\u@slopbox\\[\\e[0m\\]:\\[\\e[1;34m\\]\\w\\[\\e[0m\\]\\$ ",
        "LANG=C", "ENV=/etc/shrc", "SLOP=maximum", cols, lines, 0 };
    return env;
}

/* the shell's entry point: run a Linux program in the foreground */
int linux_run(const char *abs, int argc, char **argv_in) {
    static char *argv[64];
    if (argc > 63) argc = 63;
    for (int i = 0; i < argc; i++) argv[i] = argv_in[i];
    argv[argc] = 0;
    if (!paging_ok()) { kputs("slop-linux: not enough memory for Linux programs (need paging + a frame pool)\n"); return 127; }
    char target[FS_PATH];
    static char *nargv[64];
    static char scratch[1024];
    int kind = exec_resolve(abs, argv, target, nargv, 64, scratch);
    if (kind != EXEC_ELF) { kprintf("slop-linux: %s: cannot execute\n", abs); return 126; }
    proc *p = proc_alloc();
    if (!p) { kputs("slop-linux: out of memory\n"); return 127; }
    p->top = 1;
    p->ppid = 1;
    p->pgid = p->pid;
    tty_pgrp = p->pid;
    kstrlcpy(p->cwd, fs_cwd, FS_PATH);
    for (int i = 0; i < 3; i++) p->fd[i] = &tty_file;
    p->pd = pd_new();
    if (!p->pd) { proc_reap(p); kputs("slop-linux: out of memory\n"); return 127; }
    char saved_cwd[FS_PATH];
    kstrlcpy(saved_cwd, fs_cwd, FS_PATH);
    tty_reset();
    proc *prev = cur;
    cur = p;
    pd_switch(p->pd);
    regs fr;
    int r = elf_load(p, target, nargv, default_env(), &fr);
    cur = prev;
    pd_switch(0);
    if (r) {
        proc_reap(p);
        if (r == -ENOMEM) kputs("slop-linux: out of memory\n");
        return 126;
    }
    uint8_t col = console_get_color();
    proc_prepare(p, &fr);
    top_status = 0;
    int st = schedule(p);
    kstrlcpy(fs_cwd, saved_cwd, FS_PATH);
    tty_reset();
    console_set_color(col);
    return (st & 0x7f) ? 128 + (st & 0x7f) : (st >> 8) & 0xff;
}

/* ---------- syscalls ---------- */
static int sys_execve(regs *r) {
    static char pool[96 * 1024];
    char *pp = pool, *pend = pool + sizeof pool;
    static char *argv[64], *envp[64], *nargv[64];
    char path[FS_PATH], abs[FS_PATH];
    int e = upath_at(AT_FDCWD, r->ebx, abs);
    if (e) return e;
    (void)path;
    if (!copy_strv(r->ecx, argv, 64, &pp, pend) || !copy_strv(r->edx, envp, 64, &pp, pend)) return -E2BIG;
    if (!argv[0]) { argv[0] = (char *)fs_basename(abs); argv[1] = 0; }
    char target[FS_PATH];
    static char scratch[1024];
    int kind = exec_resolve(abs, argv, target, nargv, 64, scratch);
    if (kind < 0) return kind;
    if (kind == EXEC_SLOP) {
        /* a SlopScript program: run it right here, then leave */
        int argc = 0;
        while (nargv[argc]) argc++;
        int rc = shell_run_slop(target, argc, nargv);
        proc_exit((rc & 0xff) << 8);
    }
    uint32_t *old = cur->pd;
    uint32_t *pd = pd_new();
    if (!pd) return -ENOMEM;
    pd_switch(pd);
    cur->pd = pd;
    regs fr;
    e = elf_load(cur, target, nargv, envp, &fr);
    if (e) { cur->pd = old; pd_switch(old); pd_free(pd); tls_install(cur); return e; }
    pd_free(old);
    for (int i = 0; i < NFD; i++) if ((cur->cloexec >> i) & 1) { file_put(cur->fd[i]); cur->fd[i] = 0; }
    cur->cloexec = 0;
    for (int i = 1; i <= 32; i++) if (cur->act[i].handler != 1) { cur->act[i].handler = 0; cur->act[i].flags = 0; }
    cur->sigpend &= ~sig_ignored_mask(cur);
    *r = fr;
    return 0;
}
static int sys_fork(regs *r, uint32_t flags, uint32_t newsp, uint32_t ctid) {
    if (flags & 0x100) return -ENOSYS;          /* CLONE_VM: no threads in SlopOS */
    proc *c = proc_alloc();
    if (!c) return -EAGAIN;
    c->ppid = cur->pid;
    for (int i = 0; i < NFD; i++) { c->fd[i] = cur->fd[i]; file_get(c->fd[i]); }
    c->cloexec = cur->cloexec;
    c->brk_lo = cur->brk_lo; c->brk = cur->brk; c->mmap_next = cur->mmap_next;
    memcpy(c->tls, cur->tls, sizeof c->tls);
    kstrlcpy(c->exe, cur->exe, FS_PATH);
    kstrlcpy(cur->cwd, fs_cwd, FS_PATH);
    kstrlcpy(c->cwd, cur->cwd, FS_PATH);
    c->umask = cur->umask;
    c->pd = pd_clone(cur->pd);
    if (!c->pd) { proc_close_fds(c); proc_reap(c); return -ENOMEM; }
    memcpy(c->fx, cur->fx, sizeof c->fx);
    memcpy(c->act, cur->act, sizeof c->act);
    c->sigmask = cur->sigmask;
    c->pgid = cur->pgid;
    regs cf = *r;
    cf.eax = 0;
    if (newsp) cf.useresp = newsp;
    if ((flags & 0x01000000) && ctid && uok(ctid, 4)) {   /* CLONE_CHILD_SETTID */
        pd_switch(c->pd);
        *UPTR(uint32_t, ctid) = (uint32_t)c->pid;
        pd_switch(cur->pd);
    }
    proc_prepare(c, &cf);                       /* the child runs once we block or wait */
    return c->pid;
}
static int sys_wait4(int pid, uint32_t ustatus, int options) {
    if (pid < -1) pid = -1;
    while (!has_zombie(cur, pid)) {
        if (!live_children(cur, pid)) return -ECHILD;
        if (options & 1) return 0;              /* WNOHANG */
        cur->bpid = pid;
        if (block(B_CHILD, 0, 0)) return -EINTR;
    }
    for (int i = 0; i < cur->nzombie; i++) {
        if (pid > 0 && cur->zombie[i].pid != pid) continue;
        int zp = cur->zombie[i].pid, st = cur->zombie[i].status;
        memmove(&cur->zombie[i], &cur->zombie[i + 1], sizeof cur->zombie[0] * (size_t)(cur->nzombie - i - 1));
        cur->nzombie--;
        if (ustatus && uok(ustatus, 4)) *UPTR(int, ustatus) = st;
        return zp;
    }
    return -ECHILD;
}
static uint32_t sys_brk(uint32_t want) {
    if (!want || want < cur->brk_lo || want >= USER_MMAP_LO) return cur->brk;
    uint32_t oldtop = (cur->brk + 4095) & ~4095u, newtop = (want + 4095) & ~4095u;
    if (newtop > oldtop) { if (vm_map_range(oldtop, newtop)) return cur->brk; }
    else if (newtop < oldtop) vm_unmap_range(newtop, oldtop);
    cur->brk = want;
    return cur->brk;
}
static uint32_t sys_mmap(uint32_t addr, uint32_t len, uint32_t prot, uint32_t flags, int fd, uint32_t off) {
    (void)prot;
    if (!len) return (uint32_t)-EINVAL;
    len = (len + 4095) & ~4095u;
    file *f = 0;
    if (!(flags & 0x20)) {                      /* file mapping: we copy (MAP_PRIVATE semantics) */
        f = fd_get(fd);
        if (!f) return (uint32_t)-EBADF;
        if (f->type != F_FILE && f->type != F_MEM && f->type != F_ZERO) return (uint32_t)-ENODEV;
    }
    uint32_t va;
    if (flags & 0x10) {                         /* MAP_FIXED */
        if ((addr & 4095) || !uok(addr, len)) return (uint32_t)-EINVAL;
        va = addr;
        vm_unmap_range(va, va + len);
    } else {
        if (cur->mmap_next + len > USER_STACK_TOP - USER_STACK_MAX) return (uint32_t)-ENOMEM;
        va = cur->mmap_next;
        cur->mmap_next += len + 4096;
    }
    if (vm_map_range(va, va + len)) { vm_unmap_range(va, va + len); return (uint32_t)-ENOMEM; }
    memset(UPTR(void, va), 0, len);
    if (f && f->type == F_FILE) {
        fs_node *n = fs_lookup(f->path);
        if (n && off < n->size) { uint32_t k = (uint32_t)n->size - off < len ? (uint32_t)n->size - off : len; memcpy(UPTR(void, va), n->data + off, k); }
    } else if (f && f->type == F_MEM && off < f->memlen) {
        uint32_t k = f->memlen - off < len ? f->memlen - off : len;
        memcpy(UPTR(void, va), f->mem + off, k);
    }
    return va;
}

static int sys_getdents64(file *f, uint32_t ubuf, uint32_t count) {
    if (!f || f->type != F_DIR) return f ? -ENOTDIR : -EBADF;
    if (!uok(ubuf, count)) return -EFAULT;
    static fs_node *items[FS_MAX];
    int n = fs_list(f->path, items, FS_MAX);
    uint32_t pos = 0;
    for (;;) {
        int idx = (int)f->off;
        const char *name;
        uint32_t ino;
        uint8_t type;
        if (idx == 0) { name = "."; ino = hash_path(f->path); type = 4; }
        else if (idx == 1) { name = ".."; ino = 2; type = 4; }
        else if (idx - 2 < n) { fs_node *it = items[idx - 2]; name = fs_basename(it->path); ino = hash_path(it->path); type = it->dir ? 4 : is_dev(it->path) ? 2 : 8; }
        else break;
        uint32_t nl = (uint32_t)strlen(name);
        uint32_t rec = (19 + nl + 1 + 7) & ~7u;
        if (pos + rec > count) { if (!pos) return -EINVAL; break; }
        uint8_t *d = UPTR(uint8_t, ubuf + pos);
        memset(d, 0, rec);
        *(uint64_t *)d = ino;
        *(int64_t *)(d + 8) = idx + 1;
        *(uint16_t *)(d + 16) = (uint16_t)rec;
        d[18] = type;
        memcpy(d + 19, name, nl);
        pos += rec;
        f->off++;
    }
    return (int)pos;
}

static int sys_ioctl(int fd, uint32_t req, uint32_t arg) {
    file *f = fd_get(fd);
    if (!f) return -EBADF;
    if (f->type != F_TTY) return -ENOTTY;
    switch (req) {
    case 0x5401:                                /* TCGETS */
        if (!uok(arg, 36)) return -EFAULT;
        memcpy(UPTR(void, arg), &tty, 36);
        return 0;
    case 0x5402: case 0x5403: case 0x5404:      /* TCSETS* */
        if (!uok(arg, 36)) return -EFAULT;
        memcpy(&tty, UPTR(void, arg), 36);
        return 0;
    case 0x5413:                                /* TIOCGWINSZ */
        if (!uok(arg, 8)) return -EFAULT;
        UPTR(uint16_t, arg)[0] = (uint16_t)con_h;
        UPTR(uint16_t, arg)[1] = (uint16_t)con_w;
        UPTR(uint16_t, arg)[2] = (uint16_t)(con_w * 8);
        UPTR(uint16_t, arg)[3] = (uint16_t)(con_h * 16);
        return 0;
    case 0x5414: return 0;                      /* TIOCSWINSZ */
    case 0x540F: case 0x5429:                   /* TIOCGPGRP, TIOCGSID */
        if (uok(arg, 4)) *UPTR(int, arg) = tty_pgrp ? tty_pgrp : cur->pgid;
        return 0;
    case 0x5410:                                /* TIOCSPGRP: who gets Ctrl-C */
        if (uok(arg, 4)) tty_pgrp = *UPTR(int, arg);
        return 0;
    case 0x540E: case 0x5422: return 0;         /* TIOCSCTTY, TIOCNOTTY */
    case 0x541B:                                /* FIONREAD */
        tty_pump();
        if (uok(arg, 4)) *UPTR(int, arg) = tty_qn;
        return 0;
    case 0x540B: return 0;                      /* TCFLSH */
    case 0x5409: case 0x540A: return 0;         /* TCSBRK, TCXONC */
    }
    return -EINVAL;
}

static int poll_ready(int fd, int events) {
    file *f = fd_get(fd);
    if (!f) return 0x20;                        /* POLLNVAL */
    int re = 0;
    if (f->type == F_TTY) { if ((events & 1) && tty_readable()) re |= 1; if (events & 4) re |= 4; }
    else if (f->type == F_PIPE && !f->wr_end) { re |= events & 1; if (f->pipe->writers <= 0) re |= 0x10; }
    else re |= events & 5;
    return re;
}
static int sys_poll(uint32_t ufds, uint32_t n, int timeout_ms) {
    if (n && !uok(ufds, n * 8)) return -EFAULT;
    uint32_t start = timer_ms();
    for (;;) {
        int ready = 0;
        for (uint32_t i = 0; i < n; i++) {
            uint8_t *p = UPTR(uint8_t, ufds + i * 8);
            int fd = *(int *)p, ev = *(int16_t *)(p + 4);
            int re = fd < 0 ? 0 : poll_ready(fd, ev);
            *(int16_t *)(p + 6) = (int16_t)re;
            if (re) ready++;
        }
        if (ready || !timeout_ms) return ready;
        if (timeout_ms > 0 && timer_ms() - start >= (uint32_t)timeout_ms) return 0;
        if (block(B_TTY, 0, timeout_ms > 0 ? start + (uint32_t)timeout_ms : 0)) return -EINTR;
    }
}
static int sys_select(int nfds, uint32_t rd, uint32_t wr, uint32_t ex, int timeout_ms) {
    if (nfds > NFD) nfds = NFD;
    uint32_t want_r = rd && uok(rd, 4) ? *UPTR(uint32_t, rd) : 0, want_w = wr && uok(wr, 4) ? *UPTR(uint32_t, wr) : 0;
    uint32_t start = timer_ms();
    for (;;) {
        uint32_t gr = 0, gw = 0;
        int ready = 0;
        for (int i = 0; i < nfds; i++) {
            if ((want_r >> i) & 1) { if (poll_ready(i, 1) & 0x11) { gr |= 1u << i; ready++; } }
            if ((want_w >> i) & 1) { gw |= 1u << i; ready++; }
        }
        if (ready || !timeout_ms || (timeout_ms > 0 && timer_ms() - start >= (uint32_t)timeout_ms)) {
            if (rd && uok(rd, 4)) *UPTR(uint32_t, rd) = gr;
            if (wr && uok(wr, 4)) *UPTR(uint32_t, wr) = gw;
            if (ex && uok(ex, 4)) *UPTR(uint32_t, ex) = 0;
            return ready;
        }
        if (block(B_TTY, 0, timeout_ms > 0 ? start + (uint32_t)timeout_ms : 0)) return -EINTR;
    }
}
static int sleep_ms(uint32_t ms) {
    uint32_t until = timer_ms() + ms;
    while ((int32_t)(timer_ms() - until) < 0) if (block(B_SLEEP, 0, until)) return -EINTR;
    return 0;
}

static int sys_unlink_at(int dirfd, uint32_t up, int dir) {
    char abs[FS_PATH];
    int e = upath_at(dirfd, up, abs);
    if (e) return e;
    fs_node *n = fs_lookup(abs);
    if (!n) return -ENOENT;
    if (dir && !n->dir) return -ENOTDIR;
    if (!dir && n->dir) return -EISDIR;
    int r = fs_remove(abs);
    return r == -2 ? -ENOTEMPTY : r == -3 ? -EBUSY : r ? -ENOENT : 0;
}
static int sys_rename_at(int ofd, uint32_t op, int nfd, uint32_t np) {
    char a[FS_PATH], b[FS_PATH];
    int e = upath_at(ofd, op, a);
    if (!e) e = upath_at(nfd, np, b);
    if (e) return e;
    int r = fs_rename(a, b);
    return r == -1 ? -ENOENT : r == -2 ? -EISDIR : r == -3 ? -ENOTEMPTY : r == -4 ? -EINVAL : r ? -EIO : 0;
}

static int64_t sys_lseek(file *f, int64_t off, int whence) {
    if (!f) return -EBADF;
    if (f->type == F_TTY || f->type == F_PIPE) return -ESPIPE;
    int64_t size = 0;
    if (f->type == F_FILE) { fs_node *n = fs_lookup(f->path); size = n ? (int64_t)n->size : 0; }
    else if (f->type == F_MEM) size = f->memlen;
    int64_t base = whence == 0 ? 0 : whence == 1 ? (int64_t)f->off : whence == 2 ? size : -1;
    if (base < 0 || base + off < 0) return -EINVAL;
    if (f->type == F_DIR && whence == 0) { f->off = (uint32_t)off; return off; }
    f->off = (uint32_t)(base + off);
    return f->off;
}

static uint32_t syscall_inner(regs *r) {
    uint32_t a = r->ebx, b = r->ecx, c = r->edx, d = r->esi, e = r->edi;
    char abs[FS_PATH];
    int err;
    kstat st;
    switch (r->eax) {
    case 1: case 252:                           /* exit, exit_group */
        proc_exit((int)((a & 0xff) << 8));
    case 2: return (uint32_t)sys_fork(r, 17, 0, 0);
    case 190: return (uint32_t)sys_fork(r, 17, 0, 0);       /* vfork: a copy is fine */
    case 120: return (uint32_t)sys_fork(r, a, b, e);         /* clone */
    case 11: return (uint32_t)sys_execve(r);
    case 7: return (uint32_t)sys_wait4((int)a, b, (int)c);
    case 114: if (d && uok(d, 72)) memset(UPTR(void, d), 0, 72); return (uint32_t)sys_wait4((int)a, b, (int)c);
    case 3: {                                   /* read */
        file *f = fd_get((int)a);
        if (!f) return (uint32_t)-EBADF;
        if (!uok(b, c)) return (uint32_t)-EFAULT;
        return (uint32_t)file_read(f, UPTR(char, b), c);
    }
    case 4: {                                   /* write */
        file *f = fd_get((int)a);
        if (!f) return (uint32_t)-EBADF;
        if (!uok(b, c)) return (uint32_t)-EFAULT;
        int n = file_write(f, UPTR(char, b), c);
        if (n == -EPIPE) send_signal(cur, 13);
        return (uint32_t)n;
    }
    case 145: case 146: {                       /* readv, writev */
        file *f = fd_get((int)a);
        if (!f) return (uint32_t)-EBADF;
        if (!uok(b, c * 8)) return (uint32_t)-EFAULT;
        int total = 0;
        for (uint32_t i = 0; i < c; i++) {
            uint32_t base = UPTR(uint32_t, b)[i * 2], len = UPTR(uint32_t, b)[i * 2 + 1];
            if (!len) continue;
            if (!uok(base, len)) return (uint32_t)-EFAULT;
            int n = r->eax == 146 ? file_write(f, UPTR(char, base), len) : file_read(f, UPTR(char, base), len);
            if (n == -EPIPE) send_signal(cur, 13);
            if (n < 0) return total ? (uint32_t)total : (uint32_t)n;
            total += n;
            if ((uint32_t)n < len) break;
        }
        return (uint32_t)total;
    }
    case 187: case 239: {                       /* sendfile, sendfile64 */
        file *out = fd_get((int)a), *in = fd_get((int)b);
        if (!out || !in) return (uint32_t)-EBADF;
        if (in->type == F_TTY) return (uint32_t)-EINVAL;
        static char bounce[4096];
        uint32_t done = 0;
        uint32_t saved = in->off;
        if (c && uok(c, 4)) in->off = *UPTR(uint32_t, c);
        while (done < d) {
            int n = file_read(in, bounce, d - done < sizeof bounce ? d - done : sizeof bounce);
            if (n <= 0) break;
            int w = file_write(out, bounce, (uint32_t)n);
            if (w < 0) return done ? done : (uint32_t)w;
            done += (uint32_t)n;
        }
        if (c && uok(c, 4)) { *UPTR(uint32_t, c) = in->off; in->off = saved; }
        return done;
    }
    case 5:                                     /* open */
        if ((err = upath_at(AT_FDCWD, a, abs))) return (uint32_t)err;
        return (uint32_t)do_open(abs, b);
    case 295:                                   /* openat */
        if ((err = upath_at((int)a, b, abs))) return (uint32_t)err;
        return (uint32_t)do_open(abs, c);
    case 8:                                     /* creat */
        if ((err = upath_at(AT_FDCWD, a, abs))) return (uint32_t)err;
        return (uint32_t)do_open(abs, 0x241);
    case 6: {                                   /* close */
        file *f = fd_get((int)a);
        if (!f) return (uint32_t)-EBADF;
        cur->fd[a] = 0;
        file_put(f);
        return 0;
    }
    case 19: { int64_t r64 = sys_lseek(fd_get((int)a), (int32_t)b, (int)c); return (uint32_t)r64; }
    case 140: {                                 /* _llseek(fd, hi, lo, *result, whence) */
        int64_t r64 = sys_lseek(fd_get((int)a), (int64_t)(((uint64_t)b << 32) | c), (int)e);
        if (r64 < 0) return (uint32_t)r64;
        if (!uok(d, 8)) return (uint32_t)-EFAULT;
        *UPTR(int64_t, d) = r64;
        return 0;
    }
    case 41: case 63: case 330: {               /* dup, dup2, dup3 */
        file *f = fd_get((int)a);
        if (!f) return (uint32_t)-EBADF;
        int nfd;
        if (r->eax == 41) { nfd = fd_alloc(cur, 0); if (nfd < 0) return (uint32_t)nfd; }
        else {
            nfd = (int)b;
            if (nfd < 0 || nfd >= NFD) return (uint32_t)-EBADF;
            if (nfd == (int)a) return r->eax == 330 ? (uint32_t)-EINVAL : b;
            file_put(cur->fd[nfd]);
        }
        cur->fd[nfd] = f;
        file_get(f);
        if (r->eax == 330 && (c & 0x80000)) cur->cloexec |= 1u << nfd; else cur->cloexec &= ~(1u << nfd);
        return (uint32_t)nfd;
    }
    case 55: case 221: {                        /* fcntl, fcntl64 */
        file *f = fd_get((int)a);
        if (!f) return (uint32_t)-EBADF;
        switch (b) {
        case 0: case 1030: {
            int nfd = fd_alloc(cur, (int)c);
            if (nfd < 0) return (uint32_t)nfd;
            cur->fd[nfd] = f; file_get(f);
            if (b == 1030) cur->cloexec |= 1u << nfd; else cur->cloexec &= ~(1u << nfd);
            return (uint32_t)nfd;
        }
        case 1: return (cur->cloexec >> a) & 1;
        case 2: if (c & 1) cur->cloexec |= 1u << a; else cur->cloexec &= ~(1u << a); return 0;
        case 3: return (uint32_t)(f->flags & ~0x80000);
        case 4: if (f != &tty_file) f->flags = (f->flags & ~0x400) | (int)(c & 0x400); return 0;
        default: return 0;
        }
    }
    case 42: case 331: {                        /* pipe, pipe2 */
        if (!uok(a, 8)) return (uint32_t)-EFAULT;
        pipe_s *p = kcalloc(sizeof *p);
        file *fr = file_new(F_PIPE), *fw = file_new(F_PIPE);
        int rfd = fd_alloc(cur, 0);
        if (rfd >= 0) cur->fd[rfd] = fr;
        int wfd = fd_alloc(cur, 0);
        if (!p || !fr || !fw || rfd < 0 || wfd < 0) {
            if (rfd >= 0) cur->fd[rfd] = 0;
            kfree(p); kfree(fr); kfree(fw);
            return (uint32_t)-EMFILE;
        }
        cur->fd[wfd] = fw;
        fr->pipe = fw->pipe = p; fw->wr_end = 1; fw->flags = 1;
        p->readers = p->writers = 1;
        if (r->eax == 331 && (b & 0x80000)) cur->cloexec |= (1u << rfd) | (1u << wfd);
        UPTR(int, a)[0] = rfd;
        UPTR(int, a)[1] = wfd;
        return 0;
    }
    case 45: return sys_brk(a);
    case 192: return sys_mmap(a, b, c, d, (int)e, r->ebp * 4096);
    case 90: {                                  /* old mmap: args in a struct */
        if (!uok(a, 24)) return (uint32_t)-EFAULT;
        uint32_t *m = UPTR(uint32_t, a);
        return sys_mmap(m[0], m[1], m[2], m[3], (int)m[4], m[5]);
    }
    case 91: if ((a & 4095) || !uok(a, b)) return (uint32_t)-EINVAL; vm_unmap_range(a, a + ((b + 4095) & ~4095u)); return 0;
    case 125: case 219: case 150: case 151: case 152: case 153: return 0;    /* mprotect, madvise, mlock... */
    case 163: return (uint32_t)-ENOMEM;         /* mremap: glibc falls back to copying */
    case 243: {                                 /* set_thread_area */
        if (!uok(a, 16)) return (uint32_t)-EFAULT;
        uint32_t *u = UPTR(uint32_t, a);
        int entry = (int)u[0];
        if (entry == -1) {
            for (int i = 0; i < TLS_COUNT; i++) if (!cur->tls[i]) { entry = TLS_FIRST + i; break; }
            if (entry == -1) return (uint32_t)-ESRCH;
            u[0] = (uint32_t)entry;
        }
        if (entry < TLS_FIRST || entry >= TLS_FIRST + TLS_COUNT) return (uint32_t)-EINVAL;
        cur->tls[entry - TLS_FIRST] = tls_make(u[1], u[2], u[3]);
        tls_install(cur);
        return 0;
    }
    case 258: case 20: case 224: return (uint32_t)cur->pid;  /* set_tid_address, getpid, gettid */
    case 64: return (uint32_t)cur->ppid;
    case 311: case 312: return 0;               /* set/get_robust_list */
    case 386: return (uint32_t)-ENOSYS;         /* rseq */
    case 24: case 47: case 49: case 50: case 199: case 200: case 201: case 202: return 0;   /* uid/gid: root */
    case 23: case 46: case 213: case 214: case 203: case 204: case 208: case 210: case 164: case 170: return 0;
    case 205: case 80: return 0;                /* getgroups */
    case 81: case 206: return 0;
    case 122: {                                 /* uname */
        if (!uok(a, 390)) return (uint32_t)-EFAULT;
        char *u = UPTR(char, a);
        memset(u, 0, 390);
        kstrlcpy(u, "Linux", 65);
        fs_node *hn = fs_lookup("/etc/hostname");
        char host[65] = "slopbox";
        if (hn && hn->size) { kstrlcpy(host, hn->data, sizeof host); for (char *q = host; *q; q++) if (*q == '\n') *q = 0; }
        kstrlcpy(u + 65, host, 65);
        kstrlcpy(u + 130, "6.6.6-slop", 65);
        kstrlcpy(u + 195, "#1 SMP PREEMPT_SLOP SlopOS " SLOPOS_VERSION, 65);
        kstrlcpy(u + 260, "i686", 65);
        kstrlcpy(u + 325, "(none)", 65);
        return 0;
    }
    case 13: { uint32_t t = now_epoch(); if (a && uok(a, 4)) *UPTR(uint32_t, a) = t; return t; }
    case 78: {                                  /* gettimeofday */
        if (a && uok(a, 8)) { UPTR(uint32_t, a)[0] = now_epoch(); UPTR(uint32_t, a)[1] = timer_ms() % 1000 * 1000; }
        if (b && uok(b, 8)) { UPTR(uint32_t, b)[0] = 0; UPTR(uint32_t, b)[1] = 0; }
        return 0;
    }
    case 265: case 403: {                       /* clock_gettime(32/64) */
        uint32_t ms = timer_ms();
        uint32_t sec = (a == 0 || a == 5 || a == 8) ? now_epoch() : ms / 1000;
        uint32_t ns = ms % 1000 * 1000000;
        if (r->eax == 265) { if (!uok(b, 8)) return (uint32_t)-EFAULT; UPTR(uint32_t, b)[0] = sec; UPTR(uint32_t, b)[1] = ns; }
        else { if (!uok(b, 16)) return (uint32_t)-EFAULT; UPTR(int64_t, b)[0] = sec; UPTR(int64_t, b)[1] = ns; }
        return 0;
    }
    case 266: case 406:                         /* clock_getres */
        if (b && uok(b, r->eax == 266 ? 8 : 16)) { if (r->eax == 266) { UPTR(uint32_t, b)[0] = 0; UPTR(uint32_t, b)[1] = 1000000; } else { UPTR(int64_t, b)[0] = 0; UPTR(int64_t, b)[1] = 1000000; } }
        return 0;
    case 162: case 267: case 407: {             /* nanosleep, clock_nanosleep(_time64) */
        uint32_t req = r->eax == 162 ? a : c;
        uint32_t ms;
        if (r->eax == 407) { if (!uok(req, 16)) return (uint32_t)-EFAULT; ms = (uint32_t)UPTR(int64_t, req)[0] * 1000 + (uint32_t)((uint32_t)UPTR(int64_t, req)[1] / 1000000); }
        else { if (!uok(req, 8)) return (uint32_t)-EFAULT; ms = UPTR(uint32_t, req)[0] * 1000 + UPTR(uint32_t, req)[1] / 1000000; }
        if (r->eax != 162 && (b & 1)) {         /* TIMER_ABSTIME */
            uint32_t target = ms / 1000, nowv = (a == 0) ? now_epoch() : timer_ms() / 1000;
            ms = target > nowv ? (target - nowv) * 1000 : 0;
        }
        return (uint32_t)sleep_ms(ms);
    }
    case 43:                                    /* times */
        if (a && uok(a, 16)) memset(UPTR(void, a), 0, 16);
        return timer_ms() / 10;
    case 77: if (b && uok(b, 72)) memset(UPTR(void, b), 0, 72); return 0;   /* getrusage */
    case 174: {                                 /* rt_sigaction(sig, act, oact, size) */
        if (a < 1 || a > 32) return (uint32_t)-EINVAL;
        if (c) {
            if (!uok(c, 20)) return (uint32_t)-EFAULT;
            uint32_t *o = UPTR(uint32_t, c);
            o[0] = cur->act[a].handler; o[1] = cur->act[a].flags; o[2] = cur->act[a].restorer; o[3] = cur->act[a].mask; o[4] = 0;
        }
        if (b) {
            if (a == 9 || a == 19) return (uint32_t)-EINVAL;
            if (!uok(b, 20)) return (uint32_t)-EFAULT;
            uint32_t *n = UPTR(uint32_t, b);
            cur->act[a].handler = n[0]; cur->act[a].flags = n[1]; cur->act[a].restorer = n[2]; cur->act[a].mask = n[3];
            if (n[0] == 1 || (n[0] == 0 && sig_default_ignored((int)a))) cur->sigpend &= ~(1u << (a - 1));
        }
        return 0;
    }
    case 175: case 126: {                       /* rt_sigprocmask(how, set, oset), sigprocmask */
        if (c) { if (!uok(c, 4)) return (uint32_t)-EFAULT; UPTR(uint32_t, c)[0] = cur->sigmask; if (r->eax == 175 && uok(c, 8)) UPTR(uint32_t, c)[1] = 0; }
        if (b) {
            if (!uok(b, 4)) return (uint32_t)-EFAULT;
            uint32_t m = *UPTR(uint32_t, b);
            if (a == 0) cur->sigmask |= m; else if (a == 1) cur->sigmask &= ~m; else if (a == 2) cur->sigmask = m; else return (uint32_t)-EINVAL;
            cur->sigmask &= ~((1u << 8) | (1u << 18));
        }
        return 0;
    }
    case 176:                                   /* rt_sigpending */
        if (!uok(a, 4)) return (uint32_t)-EFAULT;
        *UPTR(uint32_t, a) = cur->sigpend & cur->sigmask;
        return 0;
    case 119: return sys_sigreturn(r, 0);
    case 173: return sys_sigreturn(r, 1);
    case 67: case 186: case 72: return 0;
    case 179: {                                 /* rt_sigsuspend(mask) */
        if (!uok(a, 4)) return (uint32_t)-EFAULT;
        cur->oldmask = cur->sigmask;
        cur->restore_oldmask = 1;
        cur->sigmask = *UPTR(uint32_t, a) & ~((1u << 8) | (1u << 18));
        while (!block(B_SIG, 0, 0)) {}
        return (uint32_t)-EINTR;
    }
    case 29: while (!block(B_SIG, 0, 0)) {} return (uint32_t)-EINTR;   /* pause */
    case 27: return 0;                          /* alarm */
    case 37: case 238: case 270: {              /* kill, tkill, tgkill */
        int pid = (int)a, sig = (int)(r->eax == 270 ? c : b);
        if (r->eax == 270) pid = (int)b;
        if (sig < 0 || sig > 32) return (uint32_t)-EINVAL;
        int found = 0;
        for (int i = 0; i < NPROC; i++) {
            proc *q = &procs[i];
            if (q->state != P_RUN && q->state != P_BLOCK) continue;
            int match = r->eax != 37 ? q->pid == pid : pid > 0 ? q->pid == pid : pid == 0 ? q->pgid == cur->pgid : pid == -1 ? 1 : q->pgid == -pid;
            if (!match) continue;
            found = 1;
            if (sig) send_signal(q, sig);
        }
        return found ? 0 : (uint32_t)-ESRCH;
    }
    case 54: return (uint32_t)sys_ioctl((int)a, b, c);
    case 168: return (uint32_t)sys_poll(a, b, (int)c);
    case 414: {                                 /* ppoll_time64 */
        int ms = -1;
        if (c && uok(c, 16)) ms = (int)(UPTR(int64_t, c)[0] * 1000 + (uint32_t)UPTR(int64_t, c)[1] / 1000000);
        return (uint32_t)sys_poll(a, b, ms);
    }
    case 142: {                                 /* _newselect */
        int ms = -1;
        if (e && uok(e, 8)) ms = (int)(UPTR(uint32_t, e)[0] * 1000 + UPTR(uint32_t, e)[1] / 1000);
        return (uint32_t)sys_select((int)a, b, c, d, ms);
    }
    case 413: {                                 /* pselect6_time64 */
        int ms = -1;
        if (e && uok(e, 16)) ms = (int)(UPTR(int64_t, e)[0] * 1000 + (uint32_t)UPTR(int64_t, e)[1] / 1000000);
        return (uint32_t)sys_select((int)a, b, c, d, ms);
    }
    case 195: case 196:                         /* stat64, lstat64 */
        if ((err = upath_at(AT_FDCWD, a, abs))) return (uint32_t)err;
        if ((err = stat_path(abs, &st))) return (uint32_t)err;
        if (!uok(b, 96)) return (uint32_t)-EFAULT;
        put_stat64(b, &st);
        return 0;
    case 197: {                                 /* fstat64 */
        file *f = fd_get((int)a);
        if (!f) return (uint32_t)-EBADF;
        if ((err = stat_file(f, &st))) return (uint32_t)err;
        if (!uok(b, 96)) return (uint32_t)-EFAULT;
        put_stat64(b, &st);
        return 0;
    }
    case 300: case 383: {                       /* fstatat64, statx */
        char raw[4] = "";
        uint32_t flags = r->eax == 300 ? d : c, out = r->eax == 300 ? c : e;
        if (b && uok(b, 1)) raw[0] = *UPTR(char, b);
        if ((flags & 0x1000) && !raw[0]) {      /* AT_EMPTY_PATH: stat the fd itself */
            file *f = (int)a == AT_FDCWD ? 0 : fd_get((int)a);
            if (!f) { if ((err = stat_path(fs_cwd, &st))) return (uint32_t)err; }
            else if ((err = stat_file(f, &st))) return (uint32_t)err;
        } else {
            if ((err = upath_at((int)a, b, abs))) return (uint32_t)err;
            if ((err = stat_path(abs, &st))) return (uint32_t)err;
        }
        if (!uok(out, r->eax == 300 ? 96 : 256)) return (uint32_t)-EFAULT;
        if (r->eax == 300) put_stat64(out, &st); else put_statx(out, &st);
        return 0;
    }
    case 268: case 269: case 99: case 100: {    /* statfs64, fstatfs64, statfs, fstatfs */
        uint32_t out = (r->eax == 268 || r->eax == 269) ? c : b;
        if (!uok(out, 84)) return (uint32_t)-EFAULT;
        size_t total, used;
        heap_stats(&total, &used);
        uint8_t *p = UPTR(uint8_t, out);
        memset(p, 0, 84);
        *(uint32_t *)p = 0x5105F5;              /* "SLOPFS" magic, roughly */
        *(uint32_t *)(p + 4) = 4096;
        *(uint64_t *)(p + 8) = total / 4096;
        *(uint64_t *)(p + 16) = (total - used) / 4096;
        *(uint64_t *)(p + 24) = (total - used) / 4096;
        *(uint64_t *)(p + 32) = FS_MAX;
        int nn; size_t bytes; fs_stats(&nn, &bytes);
        *(uint64_t *)(p + 40) = (uint64_t)(FS_MAX - nn);
        *(uint32_t *)(p + 56) = 255;
        *(uint32_t *)(p + 60) = 4096;
        return 0;
    }
    case 220: return (uint32_t)sys_getdents64(fd_get((int)a), b, c);
    case 183: {                                 /* getcwd */
        size_t l = strlen(fs_cwd) + 1;
        if (l > b) return (uint32_t)-ERANGE;
        if (!uok(a, (uint32_t)l)) return (uint32_t)-EFAULT;
        memcpy(UPTR(void, a), fs_cwd, l);
        return (uint32_t)l;
    }
    case 12: case 133: {                        /* chdir, fchdir */
        if (r->eax == 12) { if ((err = upath_at(AT_FDCWD, a, abs))) return (uint32_t)err; }
        else { file *f = fd_get((int)a); if (!f) return (uint32_t)-EBADF; kstrlcpy(abs, f->path, FS_PATH); }
        fs_node *n = fs_lookup(abs);
        if (!n) return (uint32_t)-ENOENT;
        if (!n->dir) return (uint32_t)-ENOTDIR;
        kstrlcpy(fs_cwd, abs, FS_PATH);
        kstrlcpy(cur->cwd, abs, FS_PATH);
        return 0;
    }
    case 33: case 307: case 439:                /* access, faccessat, faccessat2 */
        if ((err = upath_at(r->eax == 33 ? AT_FDCWD : (int)a, r->eax == 33 ? a : b, abs))) return (uint32_t)err;
        return fs_lookup(abs) ? 0 : (uint32_t)-ENOENT;
    case 85: case 305: {                        /* readlink, readlinkat */
        uint32_t up = r->eax == 85 ? a : b, ub = r->eax == 85 ? b : c, n = r->eax == 85 ? c : d;
        char raw[FS_PATH];
        if ((err = ustr(up, raw, sizeof raw))) return (uint32_t)err;
        if (!strcmp(raw, "/proc/self/exe")) {
            uint32_t l = (uint32_t)strlen(cur->exe);
            if (l > n) l = n;
            if (!uok(ub, l)) return (uint32_t)-EFAULT;
            memcpy(UPTR(void, ub), cur->exe, l);
            return l;
        }
        if ((err = upath_at(r->eax == 85 ? AT_FDCWD : (int)a, up, abs))) return (uint32_t)err;
        return fs_lookup(abs) ? (uint32_t)-EINVAL : (uint32_t)-ENOENT;
    }
    case 39: case 296:                          /* mkdir, mkdirat */
        if ((err = upath_at(r->eax == 39 ? AT_FDCWD : (int)a, r->eax == 39 ? a : b, abs))) return (uint32_t)err;
        if (fs_lookup(abs)) return (uint32_t)-EEXIST;
        return fs_mkdir(abs) ? (uint32_t)-ENOENT : 0;
    case 40: return (uint32_t)sys_unlink_at(AT_FDCWD, a, 1);
    case 10: return (uint32_t)sys_unlink_at(AT_FDCWD, a, 0);
    case 301: return (uint32_t)sys_unlink_at((int)a, b, (c & 0x200) != 0);
    case 38: return (uint32_t)sys_rename_at(AT_FDCWD, a, AT_FDCWD, b);
    case 302: case 353: return (uint32_t)sys_rename_at((int)a, b, (int)c, d);
    case 9: case 303: case 83: case 304: case 14: case 297: return (uint32_t)-EPERM;   /* links, mknod */
    case 15: case 94: case 306: case 16: case 95: case 182: case 198: case 207: case 212: case 298: return 0;  /* chmod/chown: sure */
    case 30: case 271: case 320: case 412: {    /* utime, utimes, utimensat(_time64) */
        if ((r->eax == 320 || r->eax == 412) && !b) return fd_get((int)a) ? 0 : (uint32_t)-EBADF;
        if ((err = upath_at((r->eax == 320 || r->eax == 412) ? (int)a : AT_FDCWD, (r->eax == 320 || r->eax == 412) ? b : a, abs))) return (uint32_t)err;
        return fs_lookup(abs) ? 0 : (uint32_t)-ENOENT;
    }
    case 92: case 193: case 93: case 194: {     /* truncate(64), ftruncate(64) */
        uint32_t len = b;
        if (r->eax == 92 || r->eax == 193) { if ((err = upath_at(AT_FDCWD, a, abs))) return (uint32_t)err; }
        else { file *f = fd_get((int)a); if (!f || f->type != F_FILE) return (uint32_t)-EINVAL; kstrlcpy(abs, f->path, FS_PATH); }
        fs_node *n = fs_lookup(abs);
        if (!n || n->dir) return (uint32_t)-ENOENT;
        if (len <= n->size) { char *tmp = kmalloc(len + 1); if (!tmp) return (uint32_t)-ENOMEM; memcpy(tmp, n->data, len); fs_write(abs, tmp, len); kfree(tmp); }
        else { char *z = kcalloc(len - n->size + 1); if (!z) return (uint32_t)-ENOMEM; fs_append(abs, z, len - n->size); kfree(z); }
        return 0;
    }
    case 60: { uint32_t o = cur->umask; cur->umask = a & 0777; return o; }
    case 57: {                                  /* setpgid(pid, pgid) */
        proc *q = a ? find_pid((int)a) : cur;
        if (!q) return (uint32_t)-ESRCH;
        q->pgid = b ? (int)b : q->pid;
        return 0;
    }
    case 132: { proc *q = a ? find_pid((int)a) : cur; return q ? (uint32_t)q->pgid : (uint32_t)-ESRCH; }
    case 65: return (uint32_t)cur->pgid;
    case 66: cur->pgid = cur->pid; return (uint32_t)cur->pid;   /* setsid */
    case 147: return (uint32_t)cur->pid;
    case 191: case 76: {                        /* ugetrlimit, getrlimit */
        if (!uok(b, 8)) return (uint32_t)-EFAULT;
        uint32_t v = a == 3 ? USER_STACK_MAX : a == 7 ? NFD : 0xFFFFFFFFu;
        UPTR(uint32_t, b)[0] = v; UPTR(uint32_t, b)[1] = v;
        return 0;
    }
    case 75: return 0;                          /* setrlimit */
    case 340: {                                 /* prlimit64 */
        if (d && uok(d, 16)) {
            uint64_t v = b == 3 ? USER_STACK_MAX : b == 7 ? NFD : ~0ull;
            UPTR(uint64_t, d)[0] = v; UPTR(uint64_t, d)[1] = v;
        }
        return 0;
    }
    case 116: {                                 /* sysinfo */
        if (!uok(a, 64)) return (uint32_t)-EFAULT;
        size_t total, used;
        heap_stats(&total, &used);
        uint32_t *s = UPTR(uint32_t, a);
        memset(s, 0, 64);
        s[0] = timer_ms() / 1000;
        s[1] = 45219; s[2] = 27525; s[3] = 8519;    /* load: 0.69 0.42 0.13 */
        s[4] = (uint32_t)total; s[5] = (uint32_t)(total - used);
        *(uint16_t *)&s[10] = 1;
        s[13] = 1;                              /* mem_unit */
        return 0;
    }
    case 355: {                                 /* getrandom */
        if (!uok(a, b)) return (uint32_t)-EFAULT;
        for (uint32_t i = 0; i < b; i++) UPTR(uint8_t, a)[i] = (uint8_t)rng();
        return b;
    }
    case 240: case 422: return (b & 127) == 1 ? 0 : (uint32_t)-EAGAIN;   /* futex: wake=0, wait=EAGAIN */
    case 158: case 36: case 118: case 148: case 143: case 136: case 172: case 96: case 97: return 0;
    case 102: case 359: case 361: case 362: case 363: case 364: case 365: case 366: case 367: case 368: case 369: case 370:
        return (uint32_t)-EAFNOSUPPORT;         /* no networking in SlopOS. the slop stays local. */
    case 226: case 227: case 228: case 229: case 230: case 231: case 232: case 233: case 234: case 235: case 236: case 237:
        return (uint32_t)-ENOTSUP;              /* xattrs */
    }
    {
        char m[64];
        ksnprintf(m, sizeof m, "slop-linux: unimplemented syscall %u\r\n", r->eax);
        serial_write(m);
    }
    return (uint32_t)-ENOSYS;
}

void linux_syscall(regs *r) {
    if ((r->cs & 3) != 3 || !cur) { r->eax = (uint32_t)-ENOSYS; return; }
    if (have_fx) __asm__ volatile("fxsave (%0)" :: "r"(cur->fx) : "memory");
    static uint32_t calls;
    if ((++calls & 63) == 0) tty_pump();       /* notice Ctrl-C even in programs that never read */
    if (sigint_pending) deliver_sigint();
    uint32_t nr = r->eax;
    uint32_t ret = syscall_inner(r);
    if (nr == 11 && ret == 0) memcpy(cur->fx, default_fx, sizeof default_fx);   /* execve: fresh FPU */
    else r->eax = ret;
    if (nr == 11 && ret == 0) r->eax = 0;
    if (sigint_pending) deliver_sigint();
    if (cur->state == P_DEAD) to_scheduler();   /* killed while we were in the kernel */
    deliver_signals(r, nr, ret);
    console_poll();
    if (have_fx) __asm__ volatile("fxrstor (%0)" :: "r"(cur->fx) : "memory");
}

/* 100 Hz, only while a Linux program is in user mode */
void linux_tick(regs *r) {
    if ((r->cs & 3) != 3 || !cur) return;
    if (have_fx) __asm__ volatile("fxsave (%0)" :: "r"(cur->fx) : "memory");
    static uint32_t ticks, slice;
    ticks++;
    tty_pump();                                 /* Ctrl-C, and keeps SlopDE drawing */
    if (sigint_pending) deliver_sigint();
    if (cur->state == P_DEAD) to_scheduler();
    if (ticks - slice >= 5) {                   /* 50 ms slices: let the others run */
        slice = ticks;
        for (int i = 0; i < NPROC; i++)
            if (&procs[i] != cur && procs[i].state != P_FREE && procs[i].state != P_DEAD && can_run(&procs[i])) { to_scheduler(); break; }
    }
    deliver_signals(r, 0, 0);
    if (have_fx) __asm__ volatile("fxrstor (%0)" :: "r"(cur->fx) : "memory");
}

void linux_trap(regs *r) {
    uint32_t cr2;
    __asm__ volatile("mov %%cr2,%0" : "=r"(cr2));
    if (!cur) {
        kprintf("\n *** SLOP PANIC: user-mode trap %u with no process ***\n", r->int_no);
        for (;;) __asm__ volatile("cli; hlt");
    }
    if (r->int_no == 14 && cr2 >= USER_STACK_TOP - USER_STACK_MAX && cr2 < USER_STACK_TOP && !vm_mapped(cr2)) {
        if (!vm_map(cr2 & ~4095u)) return;      /* grow the stack */
        if (cur->top) kputs("slop-linux: out of memory\n");
        kill_self(9);
    }
    int sig = 11;
    switch (r->int_no) {
    case 0: case 16: case 19: sig = 8; break;
    case 6: sig = 4; break;
    case 1: case 3: sig = 5; break;
    }
    if (r->int_no == 14) {
        char m[96];
        ksnprintf(m, sizeof m, "slop-linux: pid %d: page fault at %x (eip %x)\r\n", cur->pid, cr2, r->eip);
        serial_write(m);
    }
    kill_self(sig);
}

void linux_init(void) {
    make_virtual_nodes();
    rtc_time t;
    rtc_read(&t);
    boot_epoch = days_from_civil(t.year, t.month, t.day) * 86400u + (uint32_t)(t.hour * 3600 + t.min * 60 + t.sec) - timer_ms() / 1000;
    tty_reset();
    uint32_t a = 1, b, c, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if ((d & (1u << 24)) && (d & (1u << 25))) {   /* FXSR + SSE: let programs use them */
        uint32_t cr0, cr4;
        __asm__ volatile("mov %%cr0,%0" : "=r"(cr0));
        __asm__ volatile("mov %0,%%cr0" :: "r"((cr0 & ~4u) | 2u));
        __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
        __asm__ volatile("mov %0,%%cr4" :: "r"(cr4 | (1u << 9) | (1u << 10)));
        have_fx = 1;
        uint32_t mx = 0x1f80;
        __asm__ volatile("fninit; ldmxcsr %0; fxsave (%1)" :: "m"(mx), "r"(default_fx) : "memory");
    }
}
