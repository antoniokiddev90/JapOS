#include <libgen.h>
#include <stddef.h>
#include <string.h>
char *basename(char *path) {
    if (!path || !*path) return ".";
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') path[--len] = 0;
    char *slash = strrchr(path, '/');
    if (!slash) return path;
    if (slash[1]) return slash + 1;
    return "/";
}
char *dirname(char *path) {
    if (!path || !*path) return ".";
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') path[--len] = 0;
    char *slash = strrchr(path, '/');
    if (!slash) return ".";
    if (slash == path) {
        path[1] = 0;
        return path;
    }
    while (slash > path && slash[-1] == '/') slash--;
    *slash = 0;
    return path;
}
