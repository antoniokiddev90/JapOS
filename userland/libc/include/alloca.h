#ifndef ALLOCA_H
#define ALLOCA_H
#include <stddef.h>
#define alloca(size) __builtin_alloca(size)
#endif
