#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void memset32(uint32_t *d, uint32_t v, size_t n);
float fsqrt(float x);
float fsin(float x);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
char *strstr(const char *h, const char *n);
void kstrlcpy(char *d, const char *s, size_t n);
char *kstrdup(const char *s);
int kisdigit(int c);
int kisalpha(int c);
int kisspace(int c);

uint64_t udiv64(uint64_t n, uint32_t d);

void heap_init(uintptr_t start, uintptr_t end);
void *kmalloc(size_t n);
void *kcalloc(size_t n);
void kfree(void *p);
void *krealloc(void *p, size_t n);
void heap_stats(size_t *total, size_t *used);

void rng_seed(uint32_t s);
uint32_t rng(void);

typedef void (*kout_fn)(char c, void *ctx);
void kvformat(kout_fn out, void *ctx, const char *fmt, va_list ap);
int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t n, const char *fmt, ...);

/* lowest safe stack address; set from boot.asm symbol */
int stack_low(void);
extern uintptr_t kstack_base;
