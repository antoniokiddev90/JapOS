#ifndef GLOB_H
#define GLOB_H
#include <stddef.h>
#include <dirent.h>
#include <sys/stat.h>
#define GLOB_ERR 1
#define GLOB_MARK 2
#define GLOB_NOSORT 4
#define GLOB_DOOFFS 8
#define GLOB_NOCHECK 16
#define GLOB_APPEND 32
#define GLOB_NOESCAPE 64
#define GLOB_PERIOD 128
#define GLOB_ALTDIRFUNC 256
#define GLOB_BRACE 1024
#define GLOB_NOMAGIC 2048
#define GLOB_TILDE 4096
#define GLOB_ONLYDIR 8192
#define GLOB_TILDE_CHECK 16384
#define GLOB_NOSPACE 1
#define GLOB_ABORTED 2
#define GLOB_NOMATCH 3
typedef struct {
    size_t gl_pathc;
    char **gl_pathv;
    size_t gl_offs;
    int gl_flags;
    void *(*gl_opendir)(const char *name);
    struct dirent *(*gl_readdir)(void *handle);
    void (*gl_closedir)(void *handle);
    int (*gl_stat)(const char *path, struct stat *buf);
    int (*gl_lstat)(const char *path, struct stat *buf);
} glob_t;
int glob(const char *pattern, int flags, int (*errfunc)(const char *path, int error), glob_t *result);
void globfree(glob_t *result);
#endif
