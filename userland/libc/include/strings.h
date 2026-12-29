#ifndef STRINGS_H
#define STRINGS_H
#include <stddef.h>
int strcasecmp(const char *a, const char *b);
int strncasecmp(const char *a, const char *b, size_t n);
int ffs(int value);
int ffsl(long value);
int ffsll(long long value);
#endif
