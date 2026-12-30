#include <sys/memfd.h>

long __syscall(long number, long a1, long a2, long a3, long a4, long a5, long a6);
int memfd_create(const char *name, unsigned int flags) {
    return (int)__syscall(319, (long)name, (long)flags, 0, 0, 0, 0);
}
