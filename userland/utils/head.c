#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int head_stream(FILE *file, int lines) {
    char buffer[4096];
    int count = 0;
    while (count < lines && fgets(buffer, sizeof(buffer), file)) {
        fputs(buffer, stdout);
        count++;
    }
    return 0;
}
int main(int argc, char **argv) {
    int lines = 10;
    const char *paths[64];
    int path_count = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) lines = atoi(argv[++i]);
        else if (strncmp(argv[i], "-n", 2) == 0) lines = atoi(argv[i] + 2);
        else if (argv[i][0] == '-' && argv[i][1] >= '0' && argv[i][1] <= '9') lines = atoi(argv[i] + 1);
        else if (path_count < 64) paths[path_count++] = argv[i];
    }
    if (path_count == 0) return head_stream(stdin, lines);
    int result = 0;
    for (int i = 0; i < path_count; i++) {
        FILE *file = fopen(paths[i], "r");
        if (!file) {
            fprintf(stderr, "head: %s: %s\n", paths[i], strerror(errno));
            result = 1;
            continue;
        }
        if (path_count > 1) printf("==> %s <==\n", paths[i]);
        head_stream(file, lines);
        fclose(file);
    }
    return result;
}
