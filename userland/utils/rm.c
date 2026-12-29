#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static int remove_path(const char *path, int recursive, int force) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (!force) fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
        return force ? 0 : 1;
    }
    if (S_ISDIR(st.st_mode)) {
        if (!recursive) {
            fprintf(stderr, "rm: %s: is a directory\n", path);
            return 1;
        }
        DIR *dir = opendir(path);
        if (!dir) return 1;
        int result = 0;
        struct dirent *entry;
        char names[256][256];
        int count = 0;
        while ((entry = readdir(dir)) != NULL && count < 256) {
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
            strncpy(names[count++], entry->d_name, 255);
        }
        closedir(dir);
        for (int i = 0; i < count; i++) {
            char child[1024];
            snprintf(child, sizeof(child), "%s/%s", path, names[i]);
            if (remove_path(child, recursive, force) != 0) result = 1;
        }
        if (rmdir(path) != 0) {
            fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
            result = 1;
        }
        return result;
    }
    if (unlink(path) != 0) {
        fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
        return 1;
    }
    return 0;
}
int main(int argc, char **argv) {
    int recursive = 0, force = 0;
    int result = 0;
    int count = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) {
            if (strchr(argv[i], 'r') || strchr(argv[i], 'R')) recursive = 1;
            if (strchr(argv[i], 'f')) force = 1;
            continue;
        }
        count++;
        if (remove_path(argv[i], recursive, force) != 0) result = 1;
    }
    if (!count) {
        fprintf(stderr, "usage: rm [-rf] <path>...\n");
        return 1;
    }
    return result;
}
