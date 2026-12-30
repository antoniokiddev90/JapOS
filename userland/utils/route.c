#include <stdio.h>
#include <string.h>
int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "/help") == 0) {
        printf("JapOS route - show the routing table\n");
        printf("Usage: route /help\n");
        return 0;
    }
    FILE *f = fopen("/proc/net/route", "r");
    char line[512];
    if (!f) { perror("route: /proc/net/route"); return 1; }
    while (fgets(line, sizeof(line), f)) fputs(line, stdout);
    fclose(f);
    return 0;
}
