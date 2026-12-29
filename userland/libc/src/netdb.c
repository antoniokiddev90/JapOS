#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

int h_errno;
static char host_name_buffer[256];
static struct in_addr host_address;
static char *host_aliases[1];
static char *host_addresses[2];
static struct hostent host_entry;

static struct hostent *make_hostent(const char *name, struct in_addr address) {
    strncpy(host_name_buffer, name, sizeof(host_name_buffer) - 1);
    host_name_buffer[sizeof(host_name_buffer) - 1] = 0;
    host_address = address;
    host_aliases[0] = NULL;
    host_addresses[0] = (char *)&host_address;
    host_addresses[1] = NULL;
    host_entry.h_name = host_name_buffer;
    host_entry.h_aliases = host_aliases;
    host_entry.h_addrtype = AF_INET;
    host_entry.h_length = 4;
    host_entry.h_addr_list = host_addresses;
    h_errno = 0;
    return &host_entry;
}
static int lookup_hosts_file(const char *name, struct in_addr *address) {
    FILE *file = fopen("/etc/hosts", "r");
    if (!file) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), file)) {
        char *comment = strchr(line, '#');
        if (comment) *comment = 0;
        char *save = NULL;
        char *token = strtok_r(line, " \t\r\n", &save);
        if (!token) continue;
        struct in_addr candidate;
        if (!inet_aton(token, &candidate)) continue;
        while ((token = strtok_r(NULL, " \t\r\n", &save)) != NULL) {
            if (strcasecmp(token, name) == 0) {
                *address = candidate;
                found = 1;
                break;
            }
        }
        if (found) break;
    }
    fclose(file);
    return found;
}
static int read_nameserver(struct in_addr *address, int *port) {
    *port = 53;
    FILE *file = fopen("/etc/resolv.conf", "r");
    if (file) {
        char line[256];
        while (fgets(line, sizeof(line), file)) {
            char keyword[64];
            char value[128];
            if (sscanf(line, "%63s %127s", keyword, value) != 2) continue;
            if (strcmp(keyword, "nameserver") != 0) continue;
            char *colon = strrchr(value, ':');
            if (colon) {
                *colon = 0;
                *port = atoi(colon + 1);
            }
            if (inet_aton(value, address)) {
                fclose(file);
                return 1;
            }
        }
        fclose(file);
    }
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 0;
    struct ifreq request;
    memset(&request, 0, sizeof(request));
    strcpy(request.ifr_name, "eth0");
    int result = ioctl(fd, SIOCGIFDNS, &request);
    close(fd);
    if (result != 0) return 0;
    struct sockaddr_in *in = (struct sockaddr_in *)&request.ifr_addr;
    if (!in->sin_addr.s_addr) return 0;
    *address = in->sin_addr;
    return 1;
}
static int skip_dns_name(const unsigned char *packet, size_t length, size_t offset) {
    int jumped = 0;
    size_t next_offset = 0;
    int guard = 0;
    while (offset < length && guard++ < 128) {
        unsigned char label_length = packet[offset];
        if (label_length == 0) {
            return (int)(jumped ? next_offset : offset + 1);
        }
        if ((label_length & 0xc0) == 0xc0) {
            if (offset + 1 >= length) return -1;
            if (!jumped) next_offset = offset + 2;
            offset = ((label_length & 0x3f) << 8) | packet[offset + 1];
            jumped = 1;
            continue;
        }
        if (label_length > 63 || offset + 1 + label_length > length) return -1;
        offset += 1 + label_length;
    }
    return -1;
}
static int dns_lookup(const char *name, struct in_addr *address) {
    struct in_addr nameserver;
    int nameserver_port;
    if (!read_nameserver(&nameserver, &nameserver_port)) return 0;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 0;
    struct timeval timeout = { 3, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    unsigned char query[512];
    memset(query, 0, sizeof(query));
    unsigned short identification = (unsigned short)(getpid() * 257 + (int)time(NULL));
    query[0] = (unsigned char)(identification >> 8);
    query[1] = (unsigned char)identification;
    query[2] = 0x01;
    query[5] = 1;
    size_t offset = 12;
    const char *label = name;
    while (*label) {
        const char *dot = strchr(label, '.');
        size_t label_length = dot ? (size_t)(dot - label) : strlen(label);
        if (!label_length || label_length > 63 || offset + label_length + 6 > sizeof(query)) {
            close(fd);
            return 0;
        }
        query[offset++] = (unsigned char)label_length;
        memcpy(query + offset, label, label_length);
        offset += label_length;
        label += label_length + (dot ? 1 : 0);
    }
    query[offset++] = 0;
    query[offset++] = 0;
    query[offset++] = 1;
    query[offset++] = 0;
    query[offset++] = 1;
    struct sockaddr_in server;
    memset(&server, 0, sizeof(server));
    server.sin_family = AF_INET;
    server.sin_port = htons((unsigned short)nameserver_port);
    server.sin_addr = nameserver;
    if (sendto(fd, query, offset, 0, (struct sockaddr *)&server, sizeof(server)) < 0) {
        close(fd);
        return 0;
    }
    unsigned char response[2048];
    ssize_t length = recvfrom(fd, response, sizeof(response), 0, NULL, NULL);
    close(fd);
    if (length < 12) return 0;
    if (response[0] != query[0] || response[1] != query[1]) return 0;
    if ((response[3] & 0x0f) != 0) return 0;
    int questions = (response[4] << 8) | response[5];
    int answers = (response[6] << 8) | response[7];
    size_t position = 12;
    for (int i = 0; i < questions; i++) {
        int next = skip_dns_name(response, (size_t)length, position);
        if (next < 0 || next + 4 > length) return 0;
        position = (size_t)next + 4;
    }
    for (int i = 0; i < answers; i++) {
        int next = skip_dns_name(response, (size_t)length, position);
        if (next < 0 || next + 10 > length) return 0;
        position = (size_t)next;
        int type = (response[position] << 8) | response[position + 1];
        int class_value = (response[position + 2] << 8) | response[position + 3];
        int data_length = (response[position + 8] << 8) | response[position + 9];
        position += 10;
        if (position + (size_t)data_length > (size_t)length) return 0;
        if (type == 1 && class_value == 1 && data_length == 4) {
            memcpy(address, response + position, 4);
            return 1;
        }
        position += (size_t)data_length;
    }
    return 0;
}
struct hostent *gethostbyname(const char *name) {
    if (!name || !*name) {
        h_errno = EAI_NONAME;
        return NULL;
    }
    struct in_addr address;
    if (inet_aton(name, &address)) return make_hostent(name, address);
    if (strcmp(name, "localhost") == 0) {
        inet_aton("127.0.0.1", &address);
        return make_hostent(name, address);
    }
    if (lookup_hosts_file(name, &address)) return make_hostent(name, address);
    if (dns_lookup(name, &address)) return make_hostent(name, address);
    h_errno = EAI_NONAME;
    return NULL;
}
static int service_port(const char *service, int *port) {
    if (!service || !*service) {
        *port = 0;
        return 1;
    }
    char *end = NULL;
    long value = strtol(service, &end, 10);
    if (end && !*end && value >= 0 && value <= 65535) {
        *port = (int)value;
        return 1;
    }
    struct service_entry { const char *name; int port; };
    static const struct service_entry services[] = {
        { "ftp", 21 }, { "ssh", 22 }, { "telnet", 23 }, { "smtp", 25 },
        { "domain", 53 }, { "http", 80 }, { "pop3", 110 }, { "imap", 143 },
        { "https", 443 }
    };
    for (size_t i = 0; i < sizeof(services) / sizeof(services[0]); i++) {
        if (strcmp(service, services[i].name) == 0) {
            *port = services[i].port;
            return 1;
        }
    }
    return 0;
}
int getaddrinfo(const char *node, const char *service,
                const struct addrinfo *hints, struct addrinfo **result) {
    if (!result) return EAI_FAIL;
    *result = NULL;
    int family = hints ? hints->ai_family : AF_UNSPEC;
    if (family != AF_UNSPEC && family != AF_INET) return EAI_FAMILY;
    int socktype = hints ? hints->ai_socktype : 0;
    int protocol = hints ? hints->ai_protocol : 0;
    if (!socktype) socktype = protocol == IPPROTO_UDP ? SOCK_DGRAM : SOCK_STREAM;
    if (!protocol) protocol = socktype == SOCK_DGRAM ? IPPROTO_UDP : IPPROTO_TCP;
    int port;
    if (!service_port(service, &port)) return EAI_SERVICE;
    struct in_addr address;
    memset(&address, 0, sizeof(address));
    if (!node || !*node) {
        if (!(hints && (hints->ai_flags & AI_PASSIVE))) inet_aton("127.0.0.1", &address);
    } else {
        struct hostent *host = gethostbyname(node);
        if (!host) return EAI_NONAME;
        memcpy(&address, host->h_addr, sizeof(address));
    }
    struct addrinfo *info = calloc(1, sizeof(*info));
    struct sockaddr_in *sockaddr = calloc(1, sizeof(*sockaddr));
    if (!info || !sockaddr) {
        free(info);
        free(sockaddr);
        return EAI_MEMORY;
    }
    sockaddr->sin_family = AF_INET;
    sockaddr->sin_port = htons((unsigned short)port);
    sockaddr->sin_addr = address;
    info->ai_family = AF_INET;
    info->ai_socktype = socktype;
    info->ai_protocol = protocol;
    info->ai_addrlen = sizeof(*sockaddr);
    info->ai_addr = (struct sockaddr *)sockaddr;
    if (hints && (hints->ai_flags & AI_CANONNAME) && node) info->ai_canonname = strdup(node);
    *result = info;
    return 0;
}
void freeaddrinfo(struct addrinfo *result) {
    while (result) {
        struct addrinfo *next = result->ai_next;
        free(result->ai_addr);
        free(result->ai_canonname);
        free(result);
        result = next;
    }
}
const char *gai_strerror(int error) {
    switch (error) {
    case 0: return "Success";
    case EAI_NONAME: return "Name or service not known";
    case EAI_AGAIN: return "Temporary failure in name resolution";
    case EAI_FAMILY: return "Address family not supported";
    case EAI_SOCKTYPE: return "Socket type not supported";
    case EAI_SERVICE: return "Service not supported";
    case EAI_MEMORY: return "Memory allocation failure";
    default: return "Name resolution failure";
    }
}
