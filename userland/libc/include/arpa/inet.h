#ifndef ARPA_INET_H
#define ARPA_INET_H
#include <netinet/in.h>
#include <stddef.h>
#define INET_ADDRSTRLEN 16
in_addr_t inet_addr(const char *text);
int inet_aton(const char *text, struct in_addr *addr);
char *inet_ntoa(struct in_addr addr);
const char *inet_ntop(int family, const void *src, char *dst, size_t size);
int inet_pton(int family, const char *src, void *dst);
#endif
