#ifndef STDLIB_H
#define STDLIB_H
#include <stddef.h>
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 2147483647
extern char **environ;
void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);
_Noreturn void exit(int status);
_Noreturn void _exit(int status);
_Noreturn void abort(void);
int atexit(void (*func)(void));
int atoi(const char *s);
long atol(const char *s);
long strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
long long strtoll(const char *s, char **end, int base);
unsigned long long strtoull(const char *s, char **end, int base);
double strtod(const char *s, char **end);
float strtof(const char *s, char **end);
long double strtold(const char *s, char **end);
char *getenv(const char *name);
int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);
int putenv(char *string);
void qsort(void *base, size_t count, size_t size, int (*cmp)(const void *, const void *));
void *bsearch(const void *key, const void *base, size_t count, size_t size, int (*cmp)(const void *, const void *));
int abs(int x);
long labs(long x);
long long llabs(long long x);
typedef struct { int quot; int rem; } div_t;
typedef struct { long quot; long rem; } ldiv_t;
typedef struct { long long quot; long long rem; } lldiv_t;
div_t div(int numer, int denom);
ldiv_t ldiv(long numer, long denom);
lldiv_t lldiv(long long numer, long long denom);
double atof(const char *s);
long random(void);
void srandom(unsigned int seed);
char *mktemp(char *tmpl);
int rand(void);
void srand(unsigned int seed);
int system(const char *command);
int mkstemp(char *tmpl);
char *mkdtemp(char *tmpl);
char *realpath(const char *path, char *resolved);
int posix_memalign(void **memptr, size_t alignment, size_t size);
void *aligned_alloc(size_t alignment, size_t size);
void *reallocarray(void *ptr, size_t count, size_t size);
int getentropy(void *buffer, size_t length);
unsigned int arc4random(void);
void arc4random_buf(void *buffer, size_t length);
unsigned int arc4random_uniform(unsigned int upper);
int grantpt(int fd);
int unlockpt(int fd);
char *ptsname(int fd);
int posix_openpt(int flags);
int getloadavg(double loadavg[], int nelem);
#ifndef alloca
#define alloca(size) __builtin_alloca(size)
#endif
#endif
