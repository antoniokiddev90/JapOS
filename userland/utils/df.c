#include <stdio.h>
#include <string.h>
long __syscall(long, long, long, long, long, long, long);
int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "/";
    unsigned long data[16];
    memset(data, 0, sizeof(data));
    if (__syscall(137, (long)path, (long)data, 0, 0, 0, 0) != 0) return 1;
    unsigned long total_kb = data[2] * data[1] / 1024;
    unsigned long free_kb = data[3] * data[1] / 1024;
    unsigned long used_kb = total_kb > free_kb ? total_kb - free_kb : 0;
    int percent = total_kb ? (int)(used_kb * 100 / total_kb) : 0;
    printf("%-20s %10s %10s %10s %5s %s\n", "Filesystem", "1K-blocks", "Used", "Available", "Use%", "Mounted on");
    printf("%-20s %10lu %10lu %10lu %4d%% %s\n", "japos", total_kb, used_kb, free_kb, percent, path);
    FILE *file = fopen("/proc/mounts", "r");
    if (file) {
        char line[512];
        while (fgets(line, sizeof(line), file)) {
            char source[128], target[128], type[64];
            if (sscanf(line, "%127s on %127s type %63s", source, target, type) == 3) {
                printf("%-20s %10s %10s %10s %5s %s (%s)\n", source, "-", "-", "-", "-", target, type);
            }
        }
        fclose(file);
    }
    return 0;
}
