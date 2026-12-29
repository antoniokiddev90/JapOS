#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
int main(int argc, char **argv) {
    if (argc == 1) {
        FILE *file = fopen("/proc/mounts", "r");
        if (!file) return 1;
        char buffer[1024];
        size_t count;
        while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0) {
            fwrite(buffer, 1, count, stdout);
        }
        fclose(file);
        return 0;
    }
    const char *type = "ext2";
    const char *paths[8];
    int path_count = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) type = argv[++i];
        else if (path_count < 8) paths[path_count++] = argv[i];
    }
    if (path_count < 2) {
        fprintf(stderr, "usage: mount [-t type] <source> <target>\n");
        return 1;
    }
    if (mount(paths[0], paths[1], type, 0, NULL) != 0) {
        fprintf(stderr, "mount: %s on %s: %s\n", paths[0], paths[1], strerror(errno));
        return 1;
    }
    return 0;
}
