#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
static int compare_names(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
static void mode_string(unsigned int mode, char *out) {
    out[0] = S_ISDIR(mode) ? 'd' : S_ISLNK(mode) ? 'l' : S_ISCHR(mode) ? 'c' :
             S_ISBLK(mode) ? 'b' : S_ISFIFO(mode) ? 'p' : '-';
    const char *letters = "rwxrwxrwx";
    for (int i = 0; i < 9; i++) out[1 + i] = mode & (0400 >> i) ? letters[i] : '-';
    if (mode & 04000) out[3] = mode & 0100 ? 's' : 'S';
    if (mode & 02000) out[6] = mode & 0010 ? 's' : 'S';
    if (mode & 01000) out[9] = mode & 0001 ? 't' : 'T';
    out[10] = 0;
}
static int list_path(const char *path, int long_format, int all) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        fprintf(stderr, "ls: %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (!S_ISDIR(st.st_mode)) {
        if (long_format) {
            char mode[11];
            mode_string(st.st_mode, mode);
            printf("%s %u %u %u %lu %s\n", mode, st.st_nlink, st.st_uid, st.st_gid, st.st_size, path);
        } else {
            printf("%s\n", path);
        }
        return 0;
    }
    DIR *dir = opendir(path);
    if (!dir) {
        fprintf(stderr, "ls: %s: %s\n", path, strerror(errno));
        return 1;
    }
    char **names = NULL;
    int count = 0;
    int capacity = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (!all && entry->d_name[0] == '.') continue;
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 64;
            names = realloc(names, sizeof(char *) * (size_t)capacity);
        }
        names[count++] = strdup(entry->d_name);
    }
    closedir(dir);
    qsort(names, (size_t)count, sizeof(char *), compare_names);
    for (int i = 0; i < count; i++) {
        char full[1024];
        if (strcmp(path, "/") == 0) snprintf(full, sizeof(full), "/%s", names[i]);
        else snprintf(full, sizeof(full), "%s/%s", path, names[i]);
        struct stat entry_stat;
        if (lstat(full, &entry_stat) != 0) {
            printf("%s\n", names[i]);
            free(names[i]);
            continue;
        }
        if (long_format) {
            char mode[11];
            mode_string(entry_stat.st_mode, mode);
            char time_buffer[64];
            time_t mtime = entry_stat.st_mtime;
            strftime(time_buffer, sizeof(time_buffer), "%Y-%m-%d %H:%M", gmtime(&mtime));
            printf("%s %u %u %u %8lu %s %s", mode, entry_stat.st_nlink, entry_stat.st_uid,
                   entry_stat.st_gid, entry_stat.st_size, time_buffer, names[i]);
            if (S_ISLNK(entry_stat.st_mode)) {
                char target[512];
                long len = readlink(full, target, sizeof(target) - 1);
                if (len > 0) {
                    target[len] = 0;
                    printf(" -> %s", target);
                }
            }
            printf("\n");
        } else {
            printf("%s%s\n", names[i], S_ISDIR(entry_stat.st_mode) ? "/" : "");
        }
        free(names[i]);
    }
    free(names);
    return 0;
}
int main(int argc, char **argv) {
    int long_format = 0;
    int all = 0;
    const char *paths[64];
    int path_count = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) {
            if (strchr(argv[i], 'l')) long_format = 1;
            if (strchr(argv[i], 'a')) all = 1;
        } else if (path_count < 64) {
            paths[path_count++] = argv[i];
        }
    }
    if (path_count == 0) return list_path(".", long_format, all);
    int result = 0;
    for (int i = 0; i < path_count; i++) {
        if (path_count > 1) printf("%s:\n", paths[i]);
        if (list_path(paths[i], long_format, all) != 0) result = 1;
        if (i + 1 < path_count) printf("\n");
    }
    return result;
}
