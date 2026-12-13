#pragma once
#include <stdint.h>
#include <stddef.h>

#define FS_MAX  512
#define FS_PATH 128

typedef struct {
    char path[FS_PATH];
    int used, dir;
    char *data;        /* always NUL-terminated, size bytes of content */
    size_t size;
} fs_node;

extern char fs_cwd[FS_PATH];

void fs_init(void);
int fs_resolve(const char *in, char *out);      /* relative to fs_cwd; 0 ok, -1 too long */
fs_node *fs_lookup(const char *abs);
int fs_mkdir(const char *abs);                  /* 0 ok, -1 error */
int fs_mkdir_p(const char *abs);
fs_node *fs_write(const char *abs, const void *data, size_t n);
int fs_append(const char *abs, const void *data, size_t n);
int fs_remove(const char *abs);                 /* 0 ok, -1 missing, -2 not empty, -3 root */
const char *fs_basename(const char *abs);
void fs_parent(const char *abs, char *out);
int fs_list(const char *dir, fs_node **out, int max);  /* sorted children */
int fs_load_tar(const uint8_t *p, size_t n);
void fs_stats(int *nodes, size_t *bytes);
