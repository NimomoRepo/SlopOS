#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

#include <string.h>

void memset32(uint32_t *d, uint32_t v, size_t n);
float fsqrt(float x);
float fsin(float x);
void kstrlcpy(char *d, const char *s, size_t n);
char *kstrdup(const char *s);
int kisdigit(int c);
int kisalpha(int c);
int kisspace(int c);

uint64_t udiv64(uint64_t n, uint32_t d);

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

/* 1 when the stack is nearly used up; stack_top is set by main() */
int stack_low(void);
extern uintptr_t stack_top;
