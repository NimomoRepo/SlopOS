#pragma once
#include <stdint.h>

/* the trap frame pushed by isr.asm (and consumed by user_run) */
typedef struct regs {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_unused, ebx, edx, ecx, eax;
    uint32_t int_no, err;
    uint32_t eip, cs, eflags, useresp, ss;
} regs;

#define SEL_UCODE 0x1B
#define SEL_UDATA 0x23
#define TLS_FIRST 6                     /* GDT entries 6..8, like Linux/i386 */
#define TLS_COUNT 3

/* the user window: what Linux programs may touch */
#define USER_LO     0x08000000u
#define USER_HI     0x40000000u
#define USER_STACK_TOP  USER_HI
#define USER_STACK_MAX  (8u << 20)
#define USER_MMAP_LO    0x30000000u

void cpu_init(void);
int paging_ok(void);
extern struct tss_s { uint32_t prev, esp0, ss0, rest[23]; } __attribute__((packed)) tss;

void tls_set(int idx, uint64_t desc);
uint64_t tls_make(uint32_t base, uint32_t limit, uint32_t flags);   /* Linux user_desc flags */

/* page directories and frames */
uint32_t *pd_new(void);                         /* kernel half filled in, user half empty */
void pd_free(uint32_t *pd);                     /* frees every user page and the directory */
uint32_t *pd_clone(uint32_t *pd);               /* copies every user page (fork) */
void pd_switch(uint32_t *pd);
uint32_t *pd_current(void);
int vm_map(uint32_t va);                        /* map one zeroed user page at va if missing; 0 ok */
int vm_map_range(uint32_t lo, uint32_t hi);
void vm_unmap_range(uint32_t lo, uint32_t hi);
int vm_mapped(uint32_t va);
uint32_t frames_free(void), frames_total(void);

void kswitch(uint32_t *save_esp, uint32_t new_esp);
void proc_entry(void);

/* set by linux.c: called for traps from ring 3 and int 0x80 */
void linux_trap(regs *r);
void linux_syscall(regs *r);
void linux_tick(regs *r);
