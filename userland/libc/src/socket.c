#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

long __syscall(long number, long a1, long a2, long a3, long a4, long a5, long a6);
#define SYS1(n, a) __syscall(n, (long)(a), 0, 0, 0, 0, 0)
#define SYS2(n, a, b) __syscall(n, (long)(a), (long)(b), 0, 0, 0, 0)
#define SYS3(n, a, b, c) __syscall(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define SYS4(n, a, b, c, d) __syscall(n, (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)
#define SYS5(n, a, b, c, d, e) __syscall(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), 0)
#define SYS6(n, a, b, c, d, e, f) __syscall(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))

uint16_t htons(uint16_t value) {
    return (uint16_t)((value << 8) | (value >> 8));
}
uint16_t ntohs(uint16_t value) {
    return htons(value);
}
uint32_t htonl(uint32_t value) {
    return ((value & 0xffU) << 24) | ((value & 0xff00U) << 8) |
           ((value >> 8) & 0xff00U) | (value >> 24);
}
uint32_t ntohl(uint32_t value) {
    return htonl(value);
}
int inet_aton(const char *text, struct in_addr *addr) {
    if (!text || !addr) return 0;
    unsigned int parts[4];
    const char *p = text;
    for (int i = 0; i < 4; i++) {
        if (*p < '0' || *p > '9') return 0;
        unsigned int value = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            value = value * 10 + (unsigned int)(*p - '0');
            if (value > 255 || ++digits > 3) return 0;
            p++;
        }
        parts[i] = value;
        if (i < 3) {
            if (*p != '.') return 0;
            p++;
        }
    }
    if (*p) return 0;
    uint32_t host = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    addr->s_addr = htonl(host);
    return 1;
}
in_addr_t inet_addr(const char *text) {
    struct in_addr addr;
    if (!inet_aton(text, &addr)) return INADDR_NONE;
    return addr.s_addr;
}
char *inet_ntoa(struct in_addr addr) {
    static char buffer[16];
    uint32_t host = ntohl(addr.s_addr);
    snprintf(buffer, sizeof(buffer), "%u.%u.%u.%u", host >> 24,
             (host >> 16) & 0xff, (host >> 8) & 0xff, host & 0xff);
    return buffer;
}
const char *inet_ntop(int family, const void *src, char *dst, size_t size) {
    if (family != AF_INET || !src || !dst || size < 16) {
        errno = EAFNOSUPPORT;
        return NULL;
    }
    const unsigned char *bytes = src;
    snprintf(dst, size, "%u.%u.%u.%u", bytes[0], bytes[1], bytes[2], bytes[3]);
    return dst;
}
int inet_pton(int family, const char *src, void *dst) {
    if (family != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    return inet_aton(src, dst);
}
int socket(int domain, int type, int protocol) {
    return (int)SYS3(41, domain, type, protocol);
}
int connect(int fd, const struct sockaddr *addr, socklen_t addr_len) {
    return (int)SYS3(42, fd, addr, addr_len);
}
int accept(int fd, struct sockaddr *addr, socklen_t *addr_len) {
    return (int)SYS3(43, fd, addr, addr_len);
}
int accept4(int fd, struct sockaddr *addr, socklen_t *addr_len, int flags) {
    return (int)SYS4(288, fd, addr, addr_len, flags);
}
ssize_t sendto(int fd, const void *buf, size_t len, int flags,
               const struct sockaddr *addr, socklen_t addr_len) {
    return SYS6(44, fd, buf, len, flags, addr, addr_len);
}
ssize_t send(int fd, const void *buf, size_t len, int flags) {
    return sendto(fd, buf, len, flags, NULL, 0);
}
ssize_t recvfrom(int fd, void *buf, size_t len, int flags,
                 struct sockaddr *addr, socklen_t *addr_len) {
    return SYS6(45, fd, buf, len, flags, addr, addr_len);
}
ssize_t recv(int fd, void *buf, size_t len, int flags) {
    return recvfrom(fd, buf, len, flags, NULL, NULL);
}
ssize_t sendmsg(int fd, const struct msghdr *message, int flags) {
    return SYS3(46, fd, message, flags);
}
ssize_t recvmsg(int fd, struct msghdr *message, int flags) {
    return SYS3(47, fd, message, flags);
}
int shutdown(int fd, int how) {
    return (int)SYS2(48, fd, how);
}
int bind(int fd, const struct sockaddr *addr, socklen_t addr_len) {
    return (int)SYS3(49, fd, addr, addr_len);
}
int listen(int fd, int backlog) {
    return (int)SYS2(50, fd, backlog);
}
int getsockname(int fd, struct sockaddr *addr, socklen_t *addr_len) {
    return (int)SYS3(51, fd, addr, addr_len);
}
int getpeername(int fd, struct sockaddr *addr, socklen_t *addr_len) {
    return (int)SYS3(52, fd, addr, addr_len);
}
int socketpair(int domain, int type, int protocol, int fds[2]) {
    return (int)SYS4(53, domain, type, protocol, fds);
}
int setsockopt(int fd, int level, int name, const void *value, socklen_t value_len) {
    return (int)SYS5(54, fd, level, name, value, value_len);
}
int getsockopt(int fd, int level, int name, void *value, socklen_t *value_len) {
    return (int)SYS5(55, fd, level, name, value, value_len);
}
int poll(struct pollfd *fds, nfds_t count, int timeout_ms) {
    return (int)SYS3(7, fds, count, timeout_ms);
}
int select(int nfds, fd_set *read_fds, fd_set *write_fds, fd_set *except_fds,
           struct timeval *timeout) {
    return (int)SYS5(23, nfds, read_fds, write_fds, except_fds, timeout);
}
