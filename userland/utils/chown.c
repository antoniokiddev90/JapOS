#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
static int lookup_id(const char *path, const char *name, int fallback) {
    if (name[0] >= '0' && name[0] <= '9') return atoi(name);
    FILE *file = fopen(path, "r");
    if (!file) return fallback;
    char line[512];
    int result = fallback;
    while (fgets(line, sizeof(line), file)) {
        char *colon1 = strchr(line, ':');
        if (!colon1) continue;
        *colon1 = 0;
        if (strcmp(line, name) != 0) continue;
        char *colon2 = strchr(colon1 + 1, ':');
        if (colon2) result = atoi(colon2 + 1);
        break;
    }
    fclose(file);
    return result;
}
int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: chown <owner>[:<group>] <file>...\n");
        return 1;
    }
    char spec[128];
    strncpy(spec, argv[1], sizeof(spec) - 1);
    spec[sizeof(spec) - 1] = 0;
    char *colon = strchr(spec, ':');
    int uid = -1;
    int gid = -1;
    if (colon) {
        *colon = 0;
        if (spec[0]) uid = lookup_id("/etc/passwd", spec, -1);
        if (colon[1]) gid = lookup_id("/etc/group", colon + 1, -1);
    } else {
        uid = lookup_id("/etc/passwd", spec, -1);
    }
    int result = 0;
    for (int i = 2; i < argc; i++) {
        if (chown(argv[i], (unsigned int)uid, (unsigned int)gid) != 0) {
            fprintf(stderr, "chown: %s: %s\n", argv[i], strerror(errno));
            result = 1;
        }
    }
    return result;
}
