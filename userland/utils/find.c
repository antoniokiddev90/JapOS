#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
static const char *name_pattern;
static int type_filter;
static int wildcard_match(const char *pattern, const char *text) {
    if (!*pattern) return !*text;
    if (*pattern == '*') {
        for (const char *p = text; ; p++) {
            if (wildcard_match(pattern + 1, p)) return 1;
            if (!*p) return 0;
        }
    }
    if (*pattern == '?' || *pattern == *text) {
        return *text && wildcard_match(pattern + 1, text + 1);
    }
    return 0;
}
static void walk(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    int type_ok = type_filter == 0 ||
                  (type_filter == 'f' && S_ISREG(st.st_mode)) ||
                  (type_filter == 'd' && S_ISDIR(st.st_mode)) ||
                  (type_filter == 'l' && S_ISLNK(st.st_mode));
    if (type_ok && (!name_pattern || wildcard_match(name_pattern, base))) {
        printf("%s\n", path);
    }
    if (!S_ISDIR(st.st_mode)) return;
    DIR *dir = opendir(path);
    if (!dir) return;
    struct dirent *entry;
    char names[512][256];
    int count = 0;
    while ((entry = readdir(dir)) != NULL && count < 512) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        strncpy(names[count++], entry->d_name, 255);
    }
    closedir(dir);
    for (int i = 0; i < count; i++) {
        char child[1024];
        if (strcmp(path, "/") == 0) snprintf(child, sizeof(child), "/%s", names[i]);
        else snprintf(child, sizeof(child), "%s/%s", path, names[i]);
        walk(child);
    }
}
int main(int argc, char **argv) {
    const char *roots[32];
    int root_count = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-name") == 0 && i + 1 < argc) name_pattern = argv[++i];
        else if (strcmp(argv[i], "-type") == 0 && i + 1 < argc) type_filter = argv[++i][0];
        else if (root_count < 32) roots[root_count++] = argv[i];
    }
    if (root_count == 0) roots[root_count++] = ".";
    for (int i = 0; i < root_count; i++) walk(roots[i]);
    return 0;
}
