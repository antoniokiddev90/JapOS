#include <stdio.h>
#include <string.h>
int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "/help") == 0) {
        printf("JapOS arp - show the ARP table\n");
        printf("Usage: arp /help\n");
        return 0;
    }
    FILE *f = fopen("/proc/net/arp", "r");
    char line[512];
    if (!f) { perror("arp: /proc/net/arp"); return 1; }
    while (fgets(line, sizeof(line), f)) fputs(line, stdout);
    fclose(f);
    return 0;
}
