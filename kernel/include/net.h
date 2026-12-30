#ifndef JAPOS_NET_H
#define JAPOS_NET_H
#include "kernel.h"

#define AF_UNSPEC 0
#define AF_UNIX 1
#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3
#define SOCK_NONBLOCK 0x800
#define SOCK_CLOEXEC 0x80000
#define IPPROTO_ICMP 1
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#define SOL_SOCKET 1
#define SO_REUSEADDR 2
#define SO_TYPE 3
#define SO_ERROR 4
#define SO_BROADCAST 6
#define SO_SNDBUF 7
#define SO_RCVBUF 8
#define SO_KEEPALIVE 9
#define SO_RCVTIMEO 20
#define SO_SNDTIMEO 21
#define TCP_NODELAY 1
#define IP_TTL 2
#define MSG_OOB 1
#define MSG_PEEK 2
#define MSG_DONTWAIT 0x40
#define MSG_WAITALL 0x100
#define MSG_NOSIGNAL 0x4000
#define MSG_TRUNC 0x20
#define SHUT_RD 0
#define SHUT_WR 1
#define SHUT_RDWR 2
#define POLLIN 0x001
#define POLLPRI 0x002
#define POLLOUT 0x004
#define POLLERR 0x008
#define POLLHUP 0x010
#define POLLNVAL 0x020
#define SIOCGIFFLAGS 0x8913
#define SIOCSIFFLAGS 0x8914
#define SIOCGIFADDR 0x8915
#define SIOCSIFADDR 0x8916
#define SIOCGIFBRDADDR 0x8919
#define SIOCSIFBRDADDR 0x891a
#define SIOCGIFNETMASK 0x891b
#define SIOCSIFNETMASK 0x891c
#define SIOCGIFMTU 0x8921
#define SIOCGIFHWADDR 0x8927
#define SIOCGIFGW 0x89f0
#define SIOCSIFGW 0x89f1
#define SIOCGIFDNS 0x89f2
#define SIOCSIFDNS 0x89f3
#define IFF_UP 0x1
#define IFF_BROADCAST 0x2
#define IFF_LOOPBACK 0x8
#define IFF_RUNNING 0x40
#define IFF_MULTICAST 0x1000

struct sockaddr {
    uint16_t sa_family;
    char sa_data[14];
};
struct in_addr {
    uint32_t s_addr;
};
struct sockaddr_in {
    uint16_t sin_family;
    uint16_t sin_port;
    struct in_addr sin_addr;
    uint8_t sin_zero[8];
};
struct pollfd {
    int fd;
    short events;
    short revents;
};
struct timeval {
    int64_t tv_sec;
    int64_t tv_usec;
};
struct ifreq {
    char ifr_name[16];
    union {
        struct sockaddr ifr_addr;
        struct sockaddr ifr_dstaddr;
        struct sockaddr ifr_broadaddr;
        struct sockaddr ifr_netmask;
        struct sockaddr ifr_hwaddr;
        short ifr_flags;
        int ifr_mtu;
    };
};
struct net_config {
    int present;
    int link_up;
    uint8_t mac[6];
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns;
    uint64_t rx_packets;
    uint64_t tx_packets;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    uint64_t rx_errors;
    uint64_t tx_errors;
    uint64_t rx_dropped;
};

void net_init(void);
void net_start_thread(void);
void e1000_init(void);
void e1000_irq(void);
int e1000_poll_rx(void);
void net_device_register(const uint8_t mac[6], int (*transmit)(const uint8_t *frame, size_t len));
int net_device_present(void);
void net_device_unregister(int (*transmit)(const uint8_t *frame, size_t len));
void net_device_set_link(int link_up);
void net_device_irq(void);
void net_input_frame(const uint8_t *frame, size_t len);
int net_transmit_frame(const uint8_t *frame, size_t len);
void net_get_config(struct net_config *config);
int net_configure(uint32_t ip, uint32_t netmask, uint32_t gateway, uint32_t dns);
int net_ioctl(uint64_t request, struct ifreq *request_data);
void net_format_proc(int kind, char *buf, size_t size);

int net_socket_create(int domain, int type, int protocol, struct file **out);
int net_socket_bind(struct file *f, const struct sockaddr *addr, uint32_t addr_len);
int net_socket_connect(struct file *f, const struct sockaddr *addr, uint32_t addr_len);
int net_socket_listen(struct file *f, int backlog);
int net_socket_accept(struct file *f, struct sockaddr *addr, uint32_t *addr_len, int flags, struct file **out);
int net_socket_sendto(struct file *f, const void *buf, size_t len, int flags,
                      const struct sockaddr *addr, uint32_t addr_len);
int net_socket_recvfrom(struct file *f, void *buf, size_t len, int flags,
                        struct sockaddr *addr, uint32_t *addr_len);
int net_socket_shutdown(struct file *f, int how);
int net_socket_setsockopt(struct file *f, int level, int name, const void *value, uint32_t value_len);
int net_socket_getsockopt(struct file *f, int level, int name, void *value, uint32_t *value_len);
int net_socket_getsockname(struct file *f, struct sockaddr *addr, uint32_t *addr_len);
int net_socket_getpeername(struct file *f, struct sockaddr *addr, uint32_t *addr_len);
int net_socket_poll(struct file *f, int events);
int net_socket_available(struct file *f);
int net_is_socket(struct file *f);

#endif
