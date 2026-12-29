#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
int main(int argc, char **argv) {
    int symbolic = 0;
    int force = 0;
    const char *paths[64];
    int path_count = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) {
            if (strchr(argv[i], 's')) symbolic = 1;
            if (strchr(argv[i], 'f')) force = 1;
        } else if (path_count < 64) paths[path_count++] = argv[i];
    }
    if (path_count < 2) {
        fprintf(stderr, "usage: ln [-sf] <target> <link>\n");
        return 1;
    }
    const char *target = paths[0];
    const char *link_path = paths[1];
    char final_path[1024];
    struct stat st;
    if (stat(link_path, &st) == 0 && S_ISDIR(st.st_mode)) {
        const char *base = strrchr(target, '/');
        snprintf(final_path, sizeof(final_path), "%s/%s", link_path, base ? base + 1 : target);
        link_path = final_path;
    }
    if (force) unlink(link_path);
    int result = symbolic ? symlink(target, link_path) : link(target, link_path);
    if (result != 0) {
        fprintf(stderr, "ln: %s: %s\n", link_path, strerror(errno));
        return 1;
    }
    return 0;
}
