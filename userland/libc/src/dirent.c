#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
long __syscall(long, long, long, long, long, long, long);

DIR *opendir(const char *name) {
    int fd = open(name, O_RDONLY | O_DIRECTORY);
    if (fd < 0) return NULL;
    DIR *dir = malloc(sizeof(DIR));
    if (!dir) {
        close(fd);
        return NULL;
    }
    memset(dir, 0, sizeof(*dir));
    dir->fd = fd;
    return dir;
}
struct dirent *readdir(DIR *dir) {
    if (dir->index >= dir->count) {
        long result = __syscall(78, dir->fd, (long)dir->entries, (long)sizeof(dir->entries), 0, 0, 0);
        if (result <= 0) return NULL;
        dir->count = (size_t)result / sizeof(struct dirent);
        dir->index = 0;
        if (dir->count == 0) return NULL;
    }
    dir->current = dir->entries[dir->index++];
    return &dir->current;
}
int closedir(DIR *dir) {
    int result = close(dir->fd);
    free(dir);
    return result;
}
void rewinddir(DIR *dir) {
    lseek(dir->fd, 0, 0);
    dir->count = 0;
    dir->index = 0;
}
