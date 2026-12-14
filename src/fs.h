#pragma once
#include <stdint.h>
#include <stddef.h>

#define FS_MAX  2048     /* most entries fs_list returns */
#define FS_PATH 256

typedef struct {
    char path[FS_PATH];
    int used, dir;
    char *data;        /* always NUL-terminated, size bytes of content */
    size_t size;
    size_t cap;        /* bytes allocated at data */
    int loaded;        /* data holds the file (fs_lookup); fs_list only fills metadata */
    unsigned mode;     /* st_mode */
    int64_t mtime;
    uint32_t ino;
} fs_node;

extern char fs_cwd[FS_PATH];

void fs_init(void);
int fs_chdir(const char *abs);                  /* 0 ok, -1 error */
int fs_resolve(const char *in, char *out);      /* relative to fs_cwd; 0 ok, -1 too long */
fs_node *fs_lookup(const char *abs);
int fs_mkdir(const char *abs);                  /* 0 ok, -1 error */
int fs_mkdir_p(const char *abs);
fs_node *fs_write(const char *abs, const void *data, size_t n);
int fs_append(const char *abs, const void *data, size_t n);
int fs_write_at(const char *abs, size_t off, const void *data, size_t n);
int fs_rename(const char *from, const char *to);   /* 0 ok, -1 missing, -2 dir onto file, -3 target dir not empty, -4 into itself */
int fs_remove(const char *abs);                 /* 0 ok, -1 missing, -2 not empty, -3 root */
const char *fs_basename(const char *abs);
void fs_parent(const char *abs, char *out);
int fs_list(const char *dir, fs_node **out, int max);  /* sorted children */
void fs_stats(int *nodes, size_t *bytes);         /* inodes and bytes used on / */
