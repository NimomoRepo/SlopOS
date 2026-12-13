/* SlopOS CPU setup: our own GDT (with ring 3 and Linux-style TLS slots),
 * a TSS, an IDT, and paging: 4 MiB identity pages for the kernel plus a
 * 4 KiB-paged user window per process. */
#include "cpu.h"
#include "lib.h"
#include "console.h"
#include "io.h"

/* ---------- GDT + TSS ---------- */
static uint64_t gdt[TLS_FIRST + TLS_COUNT];
struct tss_s tss;
static struct { uint16_t limit; uint32_t base; } __attribute__((packed)) gdtr;

static uint64_t desc(uint32_t base, uint32_t limit, uint8_t access, uint8_t flags) {
    uint64_t d = limit & 0xFFFF;
    d |= (uint64_t)(base & 0xFFFFFF) << 16;
    d |= (uint64_t)access << 40;
    d |= (uint64_t)((limit >> 16) & 0xF) << 48;
    d |= (uint64_t)(flags & 0xF) << 52;
    d |= (uint64_t)(base >> 24) << 56;
    return d;
}
void gdt_load(void *gdtr, uint16_t tss_sel);

/* Linux's struct user_desc flags: seg_32bit, contents:2, read_exec_only,
 * limit_in_pages, seg_not_present, useable */
uint64_t tls_make(uint32_t base, uint32_t limit, uint32_t f) {
    int seg32 = f & 1, contents = (f >> 1) & 3, roexec = (f >> 3) & 1, pages = (f >> 4) & 1, notp = (f >> 5) & 1, usable = (f >> 6) & 1;
    if (notp) return 0;
    uint8_t type = (uint8_t)((contents << 2) | (roexec ? 0 : 2) | 1);
    uint8_t access = (uint8_t)(0x80 | 0x60 | 0x10 | type);
    uint8_t flags = (uint8_t)((pages ? 8 : 0) | (seg32 ? 4 : 0) | (usable ? 1 : 0));
    return desc(base, limit, access, flags);
}
void tls_set(int idx, uint64_t d) { if (idx >= 0 && idx < TLS_COUNT) gdt[TLS_FIRST + idx] = d; }

/* ---------- IDT ---------- */
static struct { uint16_t lo, sel; uint8_t zero, attr; uint16_t hi; } __attribute__((packed)) idt[256];
static struct { uint16_t limit; uint32_t base; } __attribute__((packed)) idtr;
#define X(n) extern void isr##n(void);
X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) X(16) X(17) X(18) X(19) X(20) X(32) X(39) X(47) X(128)
#undef X
static void (*const stubs[21])(void) = { isr0, isr1, isr2, isr3, isr4, isr5, isr6, isr7, isr8, isr9, isr10,
    isr11, isr12, isr13, isr14, isr15, isr16, isr17, isr18, isr19, isr20 };
static void gate(int n, void (*fn)(void), uint8_t attr) {
    uint32_t a = (uint32_t)fn;
    idt[n].lo = a & 0xFFFF; idt[n].hi = a >> 16; idt[n].sel = 0x08; idt[n].zero = 0; idt[n].attr = attr;
}

static const char *const exc_names[21] = {
    "divide error", "debug", "NMI", "breakpoint", "overflow", "bound range", "invalid opcode", "no FPU",
    "double fault", "?", "invalid TSS", "segment not present", "stack fault", "general protection fault",
    "page fault", "?", "FPU error", "alignment check", "machine check", "SIMD error", "virtualization",
};
static inline uint32_t read_cr2(void) { uint32_t v; __asm__ volatile("mov %%cr2,%0" : "=r"(v)); return v; }

void isr_dispatch(regs *r) {
    if (r->int_no == 128) { linux_syscall(r); return; }
    if (r->int_no >= 32 && r->int_no < 48) {
        if (r->int_no == 39 || r->int_no == 47) return;   /* spurious: no EOI */
        outb(0x20, 0x20);
        linux_tick(r);
        return;
    }
    if ((r->cs & 3) == 3 || (r->int_no == 14 && read_cr2() >= USER_LO && read_cr2() < USER_HI)) { linux_trap(r); return; }
    /* a kernel bug: the slop has hit the fan */
    console_set_color(0x4F);
    kprintf("\n\n *** SLOP PANIC: %s (int %u, err %x) at eip %x", r->int_no < 21 ? exc_names[r->int_no] : "?", r->int_no, r->err, r->eip);
    if (r->int_no == 14) kprintf(", address %x", read_cr2());
    kputs(" ***\n the kernel slipped on some slop. please reboot.\n");
    console_flush();
    for (;;) __asm__ volatile("cli; hlt");
}

/* ---------- frames ---------- */
static uint8_t *pool;
static uint32_t nframes, nfree, hint;
static uint32_t *bitmap;
static void *frame_alloc(void) {
    for (uint32_t k = 0; k < nframes; k++) {
        uint32_t i = (hint + k) % nframes;
        if (!(bitmap[i >> 5] & (1u << (i & 31)))) {
            bitmap[i >> 5] |= 1u << (i & 31);
            hint = i + 1;
            nfree--;
            void *p = pool + (size_t)i * 4096;
            memset(p, 0, 4096);
            return p;
        }
    }
    return 0;
}
static void frame_free(void *p) {
    uint32_t i = (uint32_t)((uint8_t *)p - pool) / 4096;
    if (i >= nframes || !(bitmap[i >> 5] & (1u << (i & 31)))) return;
    bitmap[i >> 5] &= ~(1u << (i & 31));
    nfree++;
}
uint32_t frames_free(void) { return nfree; }
uint32_t frames_total(void) { return nframes; }

/* ---------- paging ---------- */
#define PDE_U_LO (USER_LO >> 22)
#define PDE_U_HI (USER_HI >> 22)
static uint32_t kernel_pd[1024] __attribute__((aligned(4096)));
static uint32_t *cur_pd;
static int paging_on;
int paging_ok(void) { return paging_on; }

uint32_t *pd_current(void) { return cur_pd; }
void pd_switch(uint32_t *pd) {
    if (!pd) pd = kernel_pd;
    cur_pd = pd;
    __asm__ volatile("mov %0,%%cr3" :: "r"(pd) : "memory");
}
uint32_t *pd_new(void) {
    uint32_t *pd = frame_alloc();
    if (pd) memcpy(pd, kernel_pd, 4096);
    return pd;
}
void pd_free(uint32_t *pd) {
    if (!pd || pd == kernel_pd) return;
    for (uint32_t i = PDE_U_LO; i < PDE_U_HI; i++) {
        if (!(pd[i] & 1)) continue;
        uint32_t *pt = (uint32_t *)(pd[i] & ~0xFFFu);
        for (int j = 0; j < 1024; j++) if (pt[j] & 1) frame_free((void *)(pt[j] & ~0xFFFu));
        frame_free(pt);
    }
    if (cur_pd == pd) pd_switch(0);
    frame_free(pd);
}
uint32_t *pd_clone(uint32_t *src) {
    uint32_t *pd = pd_new();
    if (!pd) return 0;
    for (uint32_t i = PDE_U_LO; i < PDE_U_HI; i++) {
        if (!(src[i] & 1)) continue;
        uint32_t *spt = (uint32_t *)(src[i] & ~0xFFFu);
        uint32_t *pt = frame_alloc();
        if (!pt) { pd_free(pd); return 0; }
        pd[i] = (uint32_t)pt | 7;
        for (int j = 0; j < 1024; j++) {
            if (!(spt[j] & 1)) continue;
            void *f = frame_alloc();
            if (!f) { pd_free(pd); return 0; }
            memcpy(f, (void *)(spt[j] & ~0xFFFu), 4096);
            pt[j] = (uint32_t)f | 7;
        }
    }
    return pd;
}
static uint32_t *pte(uint32_t va, int create) {
    uint32_t *pd = cur_pd;
    uint32_t i = va >> 22;
    if (!(pd[i] & 1)) {
        if (!create) return 0;
        uint32_t *pt = frame_alloc();
        if (!pt) return 0;
        pd[i] = (uint32_t)pt | 7;
    }
    return (uint32_t *)(pd[i] & ~0xFFFu) + ((va >> 12) & 1023);
}
int vm_mapped(uint32_t va) {
    if (va < USER_LO || va >= USER_HI) return 0;
    uint32_t *e = pte(va, 0);
    return e && (*e & 1);
}
int vm_map(uint32_t va) {
    if (va < USER_LO || va >= USER_HI) return -1;
    uint32_t *e = pte(va, 1);
    if (!e) return -1;
    if (*e & 1) return 0;
    void *f = frame_alloc();
    if (!f) return -1;
    *e = (uint32_t)f | 7;
    return 0;
}
int vm_map_range(uint32_t lo, uint32_t hi) {
    for (uint32_t va = lo & ~0xFFFu; va < hi; va += 4096) if (vm_map(va)) return -1;
    return 0;
}
void vm_unmap_range(uint32_t lo, uint32_t hi) {
    for (uint32_t va = lo & ~0xFFFu; va < hi && va >= USER_LO && va < USER_HI; va += 4096) {
        uint32_t *e = pte(va, 0);
        if (!e || !(*e & 1)) continue;
        frame_free((void *)(*e & ~0xFFFu));
        *e = 0;
        __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
    }
}

void cpu_init(void) {
    gdt[0] = 0;
    gdt[1] = desc(0, 0xFFFFF, 0x9A, 0xC);
    gdt[2] = desc(0, 0xFFFFF, 0x92, 0xC);
    gdt[3] = desc(0, 0xFFFFF, 0xFA, 0xC);
    gdt[4] = desc(0, 0xFFFFF, 0xF2, 0xC);
    memset(&tss, 0, sizeof tss);
    tss.ss0 = 0x10;
    tss.rest[23 - 1] = sizeof tss << 16;     /* iomap base past the end: no I/O bitmap */
    gdt[5] = desc((uint32_t)&tss, sizeof tss - 1, 0x89, 0);
    gdtr.limit = sizeof gdt - 1;
    gdtr.base = (uint32_t)gdt;
    gdt_load(&gdtr, 0x28);

    for (int i = 0; i < 21; i++) gate(i, stubs[i], 0x8E);
    gate(128, isr128, 0xEE);                 /* int 0x80, callable from ring 3 */
    gate(32, isr32, 0x8E);                   /* PIT tick (only ever taken in user mode) */
    gate(39, isr39, 0x8E);
    gate(47, isr47, 0x8E);
    /* PICs: IRQs to 0x20-0x2F, everything masked except the PIT. The kernel
     * itself never enables interrupts; Linux programs run with IF=1 so a
     * runaway loop can still be stopped with Ctrl-C. */
    outb(0x20, 0x11); outb(0xA0, 0x11);
    outb(0x21, 0x20); outb(0xA1, 0x28);
    outb(0x21, 0x04); outb(0xA1, 0x02);
    outb(0x21, 0x01); outb(0xA1, 0x01);
    outb(0x21, 0xFE); outb(0xA1, 0xFF);
    outb(0x43, 0x36);                        /* PIT ch0: 100 Hz square wave */
    outb(0x40, 11932 & 0xFF); outb(0x40, 11932 >> 8);
    idtr.limit = sizeof idt - 1;
    idtr.base = (uint32_t)idt;
    __asm__ volatile("lidt %0" :: "m"(idtr));

    /* frame pool for user memory: about half of what's left of the heap */
    size_t total, used;
    heap_stats(&total, &used);
    size_t want = (total - used) / 2;
    if (want > (96u << 20)) want = 96u << 20;
    nframes = (uint32_t)(want / 4096);
    if (nframes < 1024) return;              /* under 4 MiB: no Linux for you */
    uint8_t *raw = kmalloc((size_t)nframes * 4096 + 4096);
    bitmap = kcalloc((nframes + 31) / 32 * 4);
    if (!raw || !bitmap) { nframes = 0; return; }
    pool = (uint8_t *)(((uint32_t)raw + 4095) & ~4095u);
    nfree = nframes;

    /* paging: identity-map all 4 GiB with 4 MiB supervisor pages, except the user window */
    for (uint32_t i = 0; i < 1024; i++)
        kernel_pd[i] = (i >= PDE_U_LO && i < PDE_U_HI) ? 0 : (i << 22) | 0x83;
    uint32_t cr4;
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    __asm__ volatile("mov %0,%%cr4" :: "r"(cr4 | 0x10));        /* PSE */
    pd_switch(kernel_pd);
    uint32_t cr0;
    __asm__ volatile("mov %%cr0,%0" : "=r"(cr0));
    __asm__ volatile("mov %0,%%cr0" :: "r"(cr0 | 0x80000000u) : "memory");
    paging_on = 1;
}
