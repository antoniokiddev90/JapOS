#ifndef SYS_SELECT_H
#define SYS_SELECT_H
#include <stddef.h>
struct timeval {
    long tv_sec;
    long tv_usec;
};
typedef struct fd_set {
    unsigned char bits[128];
} fd_set;
#define FD_ZERO(set) do { for (int i = 0; i < 128; i++) (set)->bits[i] = 0; } while (0)
#define FD_SET(fd, set) do { (set)->bits[(fd) / 8] |= (unsigned char)(1U << ((fd) % 8)); } while (0)
#define FD_CLR(fd, set) do { (set)->bits[(fd) / 8] &= (unsigned char)~(1U << ((fd) % 8)); } while (0)
#define FD_ISSET(fd, set) (((set)->bits[(fd) / 8] & (1U << ((fd) % 8))) != 0)
int select(int nfds, fd_set *read_fds, fd_set *write_fds, fd_set *except_fds,
           struct timeval *timeout);
#endif
