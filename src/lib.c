/* SlopOS libslop: the little runtime the slop userland shares (formatting,
 * strings, rng). Memory and the C basics come from the C library. */
#include "lib.h"
#include <stdlib.h>
#include <malloc.h>

void memset32(uint32_t *d, uint32_t v, size_t n) {
    __asm__ volatile("rep stosl" : "+D"(d), "+c"(n) : "a"(v) : "memory");
}
void kstrlcpy(char *d, const char *s, size_t n) {
    if (!n) return;
    size_t i = 0;
    for (; i + 1 < n && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}
char *kstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = kmalloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
int kisdigit(int c) { return c >= '0' && c <= '9'; }
int kisalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
int kisspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

uint64_t udiv64(uint64_t n, uint32_t d) {
    uint32_t hi = (uint32_t)(n >> 32), lo = (uint32_t)n;
    uint32_t qhi = hi / d, r = hi % d, qlo;
    __asm__("divl %4" : "=a"(qlo), "=d"(r) : "a"(lo), "d"(r), "rm"(d));
    return ((uint64_t)qhi << 32) | qlo;
}

/* ---------- memory: glibc's malloc, with our names ---------- */
void *kmalloc(size_t n) { return malloc(n ? n : 1); }
void *kcalloc(size_t n) { return calloc(1, n ? n : 1); }
void kfree(void *p) { free(p); }
void *krealloc(void *p, size_t n) { return realloc(p, n ? n : 1); }
void heap_stats(size_t *total, size_t *used) {
    struct mallinfo2 mi = mallinfo2();
    *used = mi.uordblks + mi.hblkhd;
    *total = mi.arena + mi.hblkhd;
}

/* ---------- stack depth guard (SlopScript recursion) ---------- */
uintptr_t stack_top;
int stack_low(void) {
    char here;
    if (!stack_top) return 0;
    return stack_top - (uintptr_t)&here > 6u * 1024 * 1024;   /* the default stack is 8 MiB */
}

static uint32_t rng_state = 0x5107u;
void rng_seed(uint32_t s) { rng_state = s ? s : 0x5107u; }
uint32_t rng(void) {
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
    return rng_state;
}

/* ---------- printf-ish: %s %d %u %x %c %%, width, '-', '0', '.*' ---------- */
void kvformat(kout_fn out, void *ctx, const char *f, va_list ap) {
    for (; *f; f++) {
        if (*f != '%') { out(*f, ctx); continue; }
        f++;
        int left = 0, zero = 0, width = 0, prec = -1;
        if (*f == '-') { left = 1; f++; }
        if (*f == '0') { zero = 1; f++; }
        while (kisdigit(*f)) width = width * 10 + (*f++ - '0');
        if (*f == '.') {
            f++;
            if (*f == '*') { prec = va_arg(ap, int); f++; }
            else { prec = 0; while (kisdigit(*f)) prec = prec * 10 + (*f++ - '0'); }
        }
        char buf[16];
        const char *s = buf;
        int len = 0, neg = 0;
        switch (*f) {
        case 's': s = va_arg(ap, const char *); if (!s) s = "(null)";
                  while (s[len] && (prec < 0 || len < prec)) len++;
                  break;
        case 'c': buf[0] = (char)va_arg(ap, int); len = 1; break;
        case 'd': case 'u': case 'x': {
            uint32_t v;
            if (*f == 'd') { int32_t x = va_arg(ap, int32_t); neg = x < 0; v = neg ? 0u - (uint32_t)x : (uint32_t)x; }
            else v = va_arg(ap, uint32_t);
            uint32_t base = *f == 'x' ? 16 : 10;
            char tmp[12]; int i = 0;
            do { tmp[i++] = "0123456789abcdef"[v % base]; v /= base; } while (v);
            if (neg) buf[len++] = '-';
            while (i) buf[len++] = tmp[--i];
            break;
        }
        case '%': buf[0] = '%'; len = 1; break;
        case 0: return;
        default: buf[0] = '%'; buf[1] = *f; len = 2; break;
        }
        int pad = width > len ? width - len : 0;
        if (!left) {
            if (zero && neg) { out('-', ctx); s++; len--; }
            while (pad--) out(zero ? '0' : ' ', ctx);
        }
        for (int i = 0; i < len; i++) out(s[i], ctx);
        if (left) while (pad--) out(' ', ctx);
    }
}
struct sbuf { char *b; size_t n, i; };
static void sbuf_out(char c, void *ctx) {
    struct sbuf *s = ctx;
    if (s->i + 1 < s->n) s->b[s->i] = c;
    s->i++;
}
int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap) {
    struct sbuf s = { buf, n, 0 };
    kvformat(sbuf_out, &s, fmt, ap);
    if (n) buf[s.i < n ? s.i : n - 1] = 0;
    return (int)s.i;
}
int ksnprintf(char *buf, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = kvsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

float fsqrt(float x) { if (x <= 0) return 0; __asm__("fsqrt" : "+t"(x)); return x; }
float fsin(float x) { __asm__("fsin" : "+t"(x)); return x; }
