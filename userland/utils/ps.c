#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(void) {
    printf("%6s %6s %-8s %s\n", "PID", "PPID", "STATE", "CMD");
    DIR *dir = opendir("/proc");
    if (!dir) return 1;
    int pids[256];
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && count < 256) {
        int pid = atoi(entry->d_name);
        if (pid > 0 || strcmp(entry->d_name, "0") == 0) pids[count++] = pid;
    }
    closedir(dir);
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (pids[j] < pids[i]) {
                int temp = pids[i];
                pids[i] = pids[j];
                pids[j] = temp;
            }
        }
    }
    for (int i = 0; i < count; i++) {
        char path[128];
        snprintf(path, sizeof(path), "/proc/%d/status", pids[i]);
        FILE *file = fopen(path, "r");
        if (!file) continue;
        char name[64] = "?";
        char state[64] = "?";
        int ppid = 0;
        char line[256];
        while (fgets(line, sizeof(line), file)) {
            if (strncmp(line, "Name:", 5) == 0) sscanf(line + 5, "%63s", name);
            else if (strncmp(line, "State:", 6) == 0) sscanf(line + 6, "%63s", state);
            else if (strncmp(line, "PPid:", 5) == 0) ppid = atoi(line + 5);
        }
        fclose(file);
        printf("%6d %6d %-8s %s\n", pids[i], ppid, state, name);
    }
    return 0;
}
