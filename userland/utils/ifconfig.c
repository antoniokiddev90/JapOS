#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int get_ip(int fd, const char *interface_name, unsigned long request,
                  struct in_addr *address) {
    struct ifreq data;
    memset(&data, 0, sizeof(data));
    strncpy(data.ifr_name, interface_name, sizeof(data.ifr_name) - 1);
    if (ioctl(fd, request, &data) != 0) return -1;
    struct sockaddr_in *in = (struct sockaddr_in *)&data.ifr_addr;
    *address = in->sin_addr;
    return 0;
}
static int set_ip(int fd, const char *interface_name, unsigned long request,
                  struct in_addr address) {
    struct ifreq data;
    memset(&data, 0, sizeof(data));
    strncpy(data.ifr_name, interface_name, sizeof(data.ifr_name) - 1);
    struct sockaddr_in *in = (struct sockaddr_in *)&data.ifr_addr;
    in->sin_family = AF_INET;
    in->sin_addr = address;
    return ioctl(fd, request, &data);
}
static void print_stats(const char *interface_name) {
    FILE *file = fopen("/proc/net/dev", "r");
    if (!file) return;
    char line[512];
    while (fgets(line, sizeof(line), file)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *name = line;
        while (*name == ' ') name++;
        if (strcmp(name, interface_name) != 0) continue;
        unsigned long long values[16];
        char *p = colon + 1;
        for (int i = 0; i < 16; i++) {
            char *end = NULL;
            values[i] = strtoull(p, &end, 10);
            p = end;
        }
        printf("        RX packets %llu bytes %llu errors %llu dropped %llu\n",
               values[1], values[0], values[2], values[3]);
        printf("        TX packets %llu bytes %llu errors %llu dropped %llu\n",
               values[9], values[8], values[10], values[11]);
        break;
    }
    fclose(file);
}
static int show_interface(int fd, const char *interface_name) {
    struct ifreq data;
    memset(&data, 0, sizeof(data));
    strncpy(data.ifr_name, interface_name, sizeof(data.ifr_name) - 1);
    if (ioctl(fd, SIOCGIFFLAGS, &data) != 0) {
        fprintf(stderr, "ifconfig: %s: %s\n", interface_name, strerror(errno));
        return 1;
    }
    short flags = data.ifr_flags;
    memset(&data, 0, sizeof(data));
    strncpy(data.ifr_name, interface_name, sizeof(data.ifr_name) - 1);
    unsigned char mac[6] = { 0, 0, 0, 0, 0, 0 };
    if (ioctl(fd, SIOCGIFHWADDR, &data) == 0) memcpy(mac, data.ifr_hwaddr.sa_data, 6);
    struct in_addr address, netmask, broadcast, gateway, dns;
    get_ip(fd, interface_name, SIOCGIFADDR, &address);
    get_ip(fd, interface_name, SIOCGIFNETMASK, &netmask);
    get_ip(fd, interface_name, SIOCGIFBRDADDR, &broadcast);
    get_ip(fd, interface_name, SIOCGIFGW, &gateway);
    get_ip(fd, interface_name, SIOCGIFDNS, &dns);
    printf("%s: flags=%d<%s%s%s%s> mtu 1500\n", interface_name, flags,
           flags & IFF_UP ? "UP," : "", flags & IFF_BROADCAST ? "BROADCAST," : "",
           flags & IFF_RUNNING ? "RUNNING," : "", flags & IFF_MULTICAST ? "MULTICAST" : "");
    char address_text[16];
    char netmask_text[16];
    char broadcast_text[16];
    char gateway_text[16];
    char dns_text[16];
    inet_ntop(AF_INET, &address, address_text, sizeof(address_text));
    inet_ntop(AF_INET, &netmask, netmask_text, sizeof(netmask_text));
    inet_ntop(AF_INET, &broadcast, broadcast_text, sizeof(broadcast_text));
    inet_ntop(AF_INET, &gateway, gateway_text, sizeof(gateway_text));
    inet_ntop(AF_INET, &dns, dns_text, sizeof(dns_text));
    printf("        inet %s netmask %s broadcast %s\n", address_text,
           netmask_text, broadcast_text);
    printf("        gateway %s dns %s\n", gateway_text, dns_text);
    printf("        ether %02x:%02x:%02x:%02x:%02x:%02x\n",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    print_stats(interface_name);
    return 0;
}
int main(int argc, char **argv) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        fprintf(stderr, "ifconfig: socket: %s\n", strerror(errno));
        return 1;
    }
    if (argc == 1) {
        int result = show_interface(fd, "lo");
        result |= show_interface(fd, "eth0");
        close(fd);
        return result;
    }
    const char *interface_name = argv[1];
    if (argc == 2) {
        int result = show_interface(fd, interface_name);
        close(fd);
        return result;
    }
    int result = 0;
    for (int i = 2; i < argc; i++) {
        struct in_addr address;
        if (inet_aton(argv[i], &address)) {
            if (set_ip(fd, interface_name, SIOCSIFADDR, address) != 0) result = 1;
        } else if (strcmp(argv[i], "netmask") == 0 && i + 1 < argc &&
                   inet_aton(argv[++i], &address)) {
            if (set_ip(fd, interface_name, SIOCSIFNETMASK, address) != 0) result = 1;
        } else if (strcmp(argv[i], "gateway") == 0 && i + 1 < argc &&
                   inet_aton(argv[++i], &address)) {
            if (set_ip(fd, interface_name, SIOCSIFGW, address) != 0) result = 1;
        } else if (strcmp(argv[i], "dns") == 0 && i + 1 < argc &&
                   inet_aton(argv[++i], &address)) {
            if (set_ip(fd, interface_name, SIOCSIFDNS, address) != 0) result = 1;
        } else if (strcmp(argv[i], "up") == 0 || strcmp(argv[i], "down") == 0) {
        } else {
            fprintf(stderr, "usage: ifconfig [interface] [address] [netmask mask] [gateway ip] [dns ip] [up]\n");
            close(fd);
            return 1;
        }
    }
    if (result) fprintf(stderr, "ifconfig: %s: %s\n", interface_name, strerror(errno));
    else result = show_interface(fd, interface_name);
    close(fd);
    return result;
}
