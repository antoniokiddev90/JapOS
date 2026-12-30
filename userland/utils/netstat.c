#include <stdio.h>
#include <string.h>

static void show(const char *path, const char *title) {
    FILE *f = fopen(path, "r");
    char line[512];
    if (!f) { printf("%s: not available\n", title); return; }
    printf("%s:\n", title);
    while (fgets(line, sizeof(line), f)) fputs(line, stdout);
    fclose(f);
}

static void usage(void) {
    printf("JapOS netstat - show TCP/UDP sockets, routes and ARP\n");
    printf("Usage: netstat [-a]   or   netstat /help\n");
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "/help") == 0) { usage(); return 0; }
    int all = 0;
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "-a") == 0) all = 1;
    (void)all;
    show("/proc/net/tcp", "TCP");
    show("/proc/net/udp", "UDP");
    show("/proc/net/route", "Routes");
    show("/proc/net/arp", "ARP");
    return 0;
}
