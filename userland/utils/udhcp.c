#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct dhcp_packet {
    unsigned char op;
    unsigned char htype;
    unsigned char hlen;
    unsigned char hops;
    unsigned int xid;
    unsigned short secs;
    unsigned short flags;
    unsigned int ciaddr;
    unsigned int yiaddr;
    unsigned int siaddr;
    unsigned int giaddr;
    unsigned char chaddr[16];
    unsigned char sname[64];
    unsigned char file[128];
    unsigned int magic;
    unsigned char options[312];
};
struct dhcp_lease {
    struct in_addr address;
    struct in_addr netmask;
    struct in_addr gateway;
    struct in_addr dns;
    struct in_addr server;
    unsigned int lease_seconds;
    int message_type;
};
static int quiet;
static int set_interface_ip(int fd, const char *interface_name, unsigned long request,
                            struct in_addr address) {
    struct ifreq request_data;
    memset(&request_data, 0, sizeof(request_data));
    strncpy(request_data.ifr_name, interface_name, sizeof(request_data.ifr_name) - 1);
    struct sockaddr_in *in = (struct sockaddr_in *)&request_data.ifr_addr;
    in->sin_family = AF_INET;
    in->sin_addr = address;
    return ioctl(fd, request, &request_data);
}
static unsigned char *add_option(unsigned char *options, unsigned char code,
                                 unsigned char length, const void *data) {
    *options++ = code;
    *options++ = length;
    memcpy(options, data, length);
    return options + length;
}
static void build_packet(struct dhcp_packet *packet, unsigned int xid,
                         const unsigned char mac[6], int message_type,
                         const struct dhcp_lease *offer) {
    memset(packet, 0, sizeof(*packet));
    packet->op = 1;
    packet->htype = 1;
    packet->hlen = 6;
    packet->xid = htonl(xid);
    packet->flags = htons(0x8000);
    memcpy(packet->chaddr, mac, 6);
    packet->magic = htonl(0x63825363U);
    unsigned char *options = packet->options;
    unsigned char type = (unsigned char)message_type;
    options = add_option(options, 53, 1, &type);
    unsigned char client_id[7];
    client_id[0] = 1;
    memcpy(client_id + 1, mac, 6);
    options = add_option(options, 61, 7, client_id);
    options = add_option(options, 12, 5, "japos");
    unsigned char parameters[] = { 1, 3, 6, 15, 51 };
    options = add_option(options, 55, sizeof(parameters), parameters);
    if (message_type == 3 && offer) {
        options = add_option(options, 50, 4, &offer->address);
        if (offer->server.s_addr) options = add_option(options, 54, 4, &offer->server);
    }
    *options++ = 255;
}
static int parse_packet(const struct dhcp_packet *packet, unsigned int xid,
                        const unsigned char mac[6], struct dhcp_lease *lease) {
    if (packet->op != 2 || packet->xid != htonl(xid)) return 0;
    if (packet->magic != htonl(0x63825363U)) return 0;
    if (memcmp(packet->chaddr, mac, 6) != 0) return 0;
    memset(lease, 0, sizeof(*lease));
    lease->address.s_addr = packet->yiaddr;
    lease->server.s_addr = packet->siaddr;
    inet_aton("255.255.255.0", &lease->netmask);
    const unsigned char *options = packet->options;
    size_t offset = 0;
    while (offset < sizeof(packet->options)) {
        unsigned char code = options[offset++];
        if (code == 0) continue;
        if (code == 255) break;
        if (offset >= sizeof(packet->options)) break;
        unsigned char length = options[offset++];
        if (offset + length > sizeof(packet->options)) break;
        const unsigned char *data = options + offset;
        if (code == 53 && length >= 1) lease->message_type = data[0];
        else if (code == 1 && length >= 4) memcpy(&lease->netmask, data, 4);
        else if (code == 3 && length >= 4) memcpy(&lease->gateway, data, 4);
        else if (code == 6 && length >= 4) memcpy(&lease->dns, data, 4);
        else if (code == 51 && length >= 4) {
            unsigned int raw;
            memcpy(&raw, data, 4);
            lease->lease_seconds = ntohl(raw);
        } else if (code == 54 && length >= 4) memcpy(&lease->server, data, 4);
        offset += length;
    }
    return lease->message_type != 0 && lease->address.s_addr != 0;
}
static int exchange(int fd, const unsigned char mac[6], unsigned int xid,
                    int request_type, const struct dhcp_lease *offer,
                    int expected_type, int timeout_seconds, struct dhcp_lease *lease) {
    struct dhcp_packet packet;
    build_packet(&packet, xid, mac, request_type, offer);
    struct sockaddr_in broadcast;
    memset(&broadcast, 0, sizeof(broadcast));
    broadcast.sin_family = AF_INET;
    broadcast.sin_port = htons(67);
    broadcast.sin_addr.s_addr = INADDR_BROADCAST;
    if (sendto(fd, &packet, sizeof(packet), 0,
               (struct sockaddr *)&broadcast, sizeof(broadcast)) < 0) return 0;
    struct timeval timeout = { timeout_seconds, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    for (;;) {
        struct dhcp_packet response;
        ssize_t length = recvfrom(fd, &response, sizeof(response), 0, NULL, NULL);
        if (length < 0) return 0;
        if (length < (ssize_t)(sizeof(response) - sizeof(response.options))) continue;
        if (parse_packet(&response, xid, mac, lease) &&
            lease->message_type == expected_type) return 1;
        if (lease->message_type == 6) return 0;
    }
}
static int prefix_length(struct in_addr netmask) {
    unsigned int value = ntohl(netmask.s_addr);
    int count = 0;
    while (value) {
        count += (int)(value & 1U);
        value >>= 1;
    }
    return count;
}
static void write_network_files(const char *interface_name, const struct dhcp_lease *lease) {
    FILE *file = fopen("/etc/resolv.conf", "w");
    if (file) {
        if (lease->dns.s_addr) fprintf(file, "nameserver %s\n", inet_ntoa(lease->dns));
        fclose(file);
    }
    file = fopen("/etc/network.conf", "w");
    if (file) {
        fprintf(file, "interface=%s\n", interface_name);
        fprintf(file, "address=%s\n", inet_ntoa(lease->address));
        fprintf(file, "netmask=%s\n", inet_ntoa(lease->netmask));
        fprintf(file, "gateway=%s\n", inet_ntoa(lease->gateway));
        fprintf(file, "dns=%s\n", inet_ntoa(lease->dns));
        fprintf(file, "lease=%u\n", lease->lease_seconds);
        fclose(file);
    }
}
int main(int argc, char **argv) {
    const char *interface_name = "eth0";
    int timeout_seconds = 1;
    int retries = 5;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-q") == 0) quiet = 1;
        else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) timeout_seconds = atoi(argv[++i]);
        else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) retries = atoi(argv[++i]);
        else if (argv[i][0] != '-') interface_name = argv[i];
        else {
            fprintf(stderr, "usage: udhcp [-q] [-t seconds] [-n retries] [interface]\n");
            return 1;
        }
    }
    if (timeout_seconds < 1) timeout_seconds = 1;
    if (retries < 1) retries = 1;
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        fprintf(stderr, "udhcp: socket: %s\n", strerror(errno));
        return 1;
    }
    struct ifreq request;
    memset(&request, 0, sizeof(request));
    strncpy(request.ifr_name, interface_name, sizeof(request.ifr_name) - 1);
    if (ioctl(fd, SIOCGIFHWADDR, &request) != 0) {
        if (!quiet) fprintf(stderr, "udhcp: %s: %s\n", interface_name, strerror(errno));
        close(fd);
        return 1;
    }
    unsigned char mac[6];
    memcpy(mac, request.ifr_hwaddr.sa_data, 6);
    int broadcast = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast));
    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    local.sin_port = htons(68);
    local.sin_addr.s_addr = INADDR_ANY;
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) != 0) {
        fprintf(stderr, "udhcp: bind: %s\n", strerror(errno));
        close(fd);
        return 1;
    }
    unsigned int xid = (unsigned int)(time(NULL) * 2654435761U) ^
                       (unsigned int)(getpid() << 16) ^ mac[5];
    struct dhcp_lease offer;
    struct dhcp_lease lease;
    int have_offer = 0;
    for (int attempt = 0; attempt < retries && !have_offer; attempt++) {
        have_offer = exchange(fd, mac, xid, 1, NULL, 2, timeout_seconds, &offer);
    }
    if (!have_offer) {
        if (!quiet) fprintf(stderr, "udhcp: no DHCP offer on %s\n", interface_name);
        close(fd);
        return 1;
    }
    int have_lease = 0;
    for (int attempt = 0; attempt < retries && !have_lease; attempt++) {
        have_lease = exchange(fd, mac, xid, 3, &offer, 5, timeout_seconds, &lease);
    }
    if (!have_lease) {
        if (!quiet) fprintf(stderr, "udhcp: DHCP request was not acknowledged\n");
        close(fd);
        return 1;
    }
    if (set_interface_ip(fd, interface_name, SIOCSIFADDR, lease.address) != 0 ||
        set_interface_ip(fd, interface_name, SIOCSIFNETMASK, lease.netmask) != 0 ||
        set_interface_ip(fd, interface_name, SIOCSIFGW, lease.gateway) != 0 ||
        set_interface_ip(fd, interface_name, SIOCSIFDNS, lease.dns) != 0) {
        fprintf(stderr, "udhcp: cannot configure %s: %s\n", interface_name, strerror(errno));
        close(fd);
        return 1;
    }
    write_network_files(interface_name, &lease);
    if (!quiet) {
        char address_text[16];
        char gateway_text[16];
        char dns_text[16];
        inet_ntop(AF_INET, &lease.address, address_text, sizeof(address_text));
        inet_ntop(AF_INET, &lease.gateway, gateway_text, sizeof(gateway_text));
        inet_ntop(AF_INET, &lease.dns, dns_text, sizeof(dns_text));
        printf("%s: %s/%d gateway %s dns %s lease %us\n", interface_name,
               address_text, prefix_length(lease.netmask),
               gateway_text, dns_text, lease.lease_seconds);
    }
    close(fd);
    return 0;
}
