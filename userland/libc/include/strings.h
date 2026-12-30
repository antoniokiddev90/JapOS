#ifndef STRINGS_H
#define STRINGS_H
#include <stddef.h>
int strcasecmp(const char *a, const char *b);
int strncasecmp(const char *a, const char *b, size_t n);
int ffs(int value);
int ffsl(long value);
int ffsll(long long value);
char *index(const char *s, int c);
char *rindex(const char *s, int c);
void bzero(void *s, size_t n);
void bcopy(const void *src, void *dst, size_t n);
int bcmp(const void *a, const void *b, size_t n);
#endif
