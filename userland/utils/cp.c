#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static int copy_file(const char *source, const char *dest) {
    struct stat st;
    if (stat(source, &st) != 0) {
        fprintf(stderr, "cp: %s: %s\n", source, strerror(errno));
        return 1;
    }
    char target[1024];
    struct stat dest_stat;
    if (stat(dest, &dest_stat) == 0 && S_ISDIR(dest_stat.st_mode)) {
        const char *base = strrchr(source, '/');
        snprintf(target, sizeof(target), "%s/%s", dest, base ? base + 1 : source);
        dest = target;
    }
    int in = open(source, O_RDONLY);
    if (in < 0) {
        fprintf(stderr, "cp: %s: %s\n", source, strerror(errno));
        return 1;
    }
    int out = open(dest, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
    if (out < 0) {
        fprintf(stderr, "cp: %s: %s\n", dest, strerror(errno));
        close(in);
        return 1;
    }
    char buffer[8192];
    ssize_t count;
    int result = 0;
    while ((count = read(in, buffer, sizeof(buffer))) > 0) {
        ssize_t done = 0;
        while (done < count) {
            ssize_t written = write(out, buffer + done, (size_t)(count - done));
            if (written < 0) { result = 1; break; }
            done += written;
        }
        if (result) break;
    }
    if (count < 0) result = 1;
    close(in);
    close(out);
    chmod(dest, st.st_mode & 0777);
    return result;
}
static int copy_recursive(const char *source, const char *dest) {
    struct stat st;
    if (lstat(source, &st) != 0) {
        fprintf(stderr, "cp: %s: %s\n", source, strerror(errno));
        return 1;
    }
    if (!S_ISDIR(st.st_mode)) return copy_file(source, dest);
    char target[1024];
    struct stat dest_stat;
    if (stat(dest, &dest_stat) == 0 && S_ISDIR(dest_stat.st_mode)) {
        const char *base = strrchr(source, '/');
        snprintf(target, sizeof(target), "%s/%s", dest, base ? base + 1 : source);
        dest = target;
    }
    mkdir(dest, st.st_mode & 0777);
    DIR *dir = opendir(source);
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
        char child_source[1024], child_dest[1024];
        snprintf(child_source, sizeof(child_source), "%s/%s", source, names[i]);
        snprintf(child_dest, sizeof(child_dest), "%s/%s", dest, names[i]);
        if (copy_recursive(child_source, child_dest) != 0) result = 1;
    }
    return result;
}
int main(int argc, char **argv) {
    int recursive = 0;
    const char *paths[64];
    int path_count = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) {
            if (strchr(argv[i], 'r') || strchr(argv[i], 'R')) recursive = 1;
        } else if (path_count < 64) paths[path_count++] = argv[i];
    }
    if (path_count < 2) {
        fprintf(stderr, "usage: cp [-r] <source>... <dest>\n");
        return 1;
    }
    int result = 0;
    for (int i = 0; i + 1 < path_count; i++) {
        int status = recursive ? copy_recursive(paths[i], paths[path_count - 1]) :
                                 copy_file(paths[i], paths[path_count - 1]);
        if (status != 0) result = 1;
    }
    return result;
}
