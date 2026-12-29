#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
static int make_parents(char *path) {
    for (char *p = path + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(path, 0755);
            *p = '/';
        }
    }
    return mkdir(path, 0755);
}
int main(int argc, char **argv) {
    int parents = 0;
    int result = 0;
    int count = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0) {
            parents = 1;
            continue;
        }
        count++;
        int status = parents ? make_parents(argv[i]) : mkdir(argv[i], 0755);
        if (status != 0 && errno != EEXIST) {
            fprintf(stderr, "mkdir: %s: %s\n", argv[i], strerror(errno));
            result = 1;
        }
    }
    if (!count) {
        fprintf(stderr, "usage: mkdir [-p] <dir>...\n");
        return 1;
    }
    return result;
}
