#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(void) {
    FILE *file = fopen("/proc/meminfo", "r");
    if (!file) return 1;
    long total = 0, free_mem = 0, available = 0;
    char line[256];
    while (fgets(line, sizeof(line), file)) {
        if (strncmp(line, "MemTotal:", 9) == 0) total = atol(line + 9);
        else if (strncmp(line, "MemFree:", 8) == 0) free_mem = atol(line + 8);
        else if (strncmp(line, "MemAvailable:", 13) == 0) available = atol(line + 13);
    }
    fclose(file);
    long used = total - free_mem;
    printf("%15s %10s %10s %10s\n", "", "total", "used", "free");
    printf("%-15s %10ld %10ld %10ld\n", "Mem:", total, used, free_mem);
    printf("%-15s %10ld\n", "available:", available);
    return 0;
}
