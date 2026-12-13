#pragma once
#include <stddef.h>

/* Run a (linked) SlopScript program. Returns 0 on success. */
int slop_run(const char *src, const char *name, int argc, char **argv);
/* Syntax-check a program without running it. Returns 0 if OK, else fills err. */
int slop_check(const char *src, const char *name, char *err, size_t errlen);
/* Resolve `use <lib>` lines against /lib/<lib>.slop. Returns kmalloc'd source,
 * or NULL with err filled in. */
char *slop_link(const char *src, char *err, size_t errlen);
