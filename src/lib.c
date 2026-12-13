/* SlopOS libk: strings, memory, a first-fit heap, formatting. */
#include "lib.h"

void *memset(void *d, int c, size_t n) {
    void *r = d;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return r;
}
void *memcpy(void *d, const void *s, size_t n) {
    void *r = d;
    size_t w = n >> 2, b = n & 3;
    __asm__ volatile("rep movsl" : "+D"(d), "+S"(s), "+c"(w) :: "memory");
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(b) :: "memory");
    return r;
}
void memset32(uint32_t *d, uint32_t v, size_t n) {
    __asm__ volatile("rep stosl" : "+D"(d), "+c"(n) : "a"(v) : "memory");
}
void *memmove(void *d, const void *s, size_t n) {
    uint8_t *a = d; const uint8_t *b = s;
    if (a < b) memcpy(a, b, n);
    else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
int memcmp(const void *x, const void *y, size_t n) {
    const uint8_t *a = x, *b = y;
    for (; n; n--, a++, b++) if (*a != *b) return *a - *b;
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (uint8_t)*a - (uint8_t)*b; }
int strncmp(const char *a, const char *b, size_t n) {
    while (n && *a && *a == *b) { a++; b++; n--; }
    return n ? (uint8_t)*a - (uint8_t)*b : 0;
}
char *strchr(const char *s, int c) { for (; *s; s++) if (*s == (char)c) return (char *)s; return c ? 0 : (char *)s; }
char *strstr(const char *h, const char *n) {
    size_t l = strlen(n);
    if (!l) return (char *)h;
    for (; *h; h++) if (!strncmp(h, n, l)) return (char *)h;
    return 0;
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

/* ---------- heap: address-ordered first fit with coalescing ---------- */
typedef struct blk { size_t size; uint32_t free; struct blk *next; uint32_t pad; } blk;
static blk *heap_head;
static size_t heap_total;

void heap_init(uintptr_t start, uintptr_t end) {
    start = (start + 15) & ~(uintptr_t)15;
    heap_head = (blk *)start;
    heap_head->size = end - start - sizeof(blk);
    heap_head->free = 1;
    heap_head->next = 0;
    heap_total = heap_head->size;
}
void *kmalloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!n) n = 16;
    for (blk *b = heap_head; b; b = b->next) {
        if (!b->free || b->size < n) continue;
        if (b->size >= n + sizeof(blk) + 16) {
            blk *nb = (blk *)((uint8_t *)(b + 1) + n);
            nb->size = b->size - n - sizeof(blk);
            nb->free = 1;
            nb->next = b->next;
            b->next = nb;
            b->size = n;
        }
        b->free = 0;
        return b + 1;
    }
    return 0;
}
void *kcalloc(size_t n) { void *p = kmalloc(n); if (p) memset(p, 0, n); return p; }
void kfree(void *p) {
    if (!p) return;
    ((blk *)p - 1)->free = 1;
    for (blk *b = heap_head; b;) {
        if (b->free && b->next && b->next->free) {
            b->size += sizeof(blk) + b->next->size;
            b->next = b->next->next;
        } else b = b->next;
    }
}
void *krealloc(void *p, size_t n) {
    if (!p) return kmalloc(n);
    blk *b = (blk *)p - 1;
    if (b->size >= n) return p;
    void *q = kmalloc(n);
    if (!q) return 0;
    memcpy(q, p, b->size);
    kfree(p);
    return q;
}
void heap_stats(size_t *total, size_t *used) {
    size_t u = 0;
    for (blk *b = heap_head; b; b = b->next) if (!b->free) u += b->size + sizeof(blk);
    *total = heap_total;
    *used = u;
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

extern char stack_bottom[];
uintptr_t kstack_base;                          /* bottom of the kernel stack in use (0 = the boot stack) */
int stack_low(void) {
    char probe;
    uintptr_t base = kstack_base ? kstack_base : (uintptr_t)stack_bottom;
    return (uintptr_t)&probe < base + 64 * 1024;
}

/* ---------- a little float maths (x87) for the desktop ---------- */
float fsqrt(float x) { if (x <= 0) return 0; __asm__("fsqrt" : "+t"(x)); return x; }
float fsin(float x) { __asm__("fsin" : "+t"(x)); return x; }
