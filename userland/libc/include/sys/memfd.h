#ifndef SYS_MEMFD_H
#define SYS_MEMFD_H

#define MFD_CLOEXEC 1
#define MEMFD_MAX_SIZE (32U * 1024U * 1024U)

int memfd_create(const char *name, unsigned int flags);
#endif
