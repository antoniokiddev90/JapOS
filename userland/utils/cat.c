#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static int copy_fd(int fd) {
    char buffer[4096];
    ssize_t count;
    while ((count = read(fd, buffer, sizeof(buffer))) > 0) {
        ssize_t done = 0;
        while (done < count) {
            ssize_t written = write(1, buffer + done, (size_t)(count - done));
            if (written < 0) return 1;
            done += written;
        }
    }
    return count < 0 ? 1 : 0;
}
int main(int argc, char **argv) {
    if (argc < 2) return copy_fd(0);
    int result = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-") == 0) {
            if (copy_fd(0) != 0) result = 1;
            continue;
        }
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "cat: %s: %s\n", argv[i], strerror(errno));
            result = 1;
            continue;
        }
        if (copy_fd(fd) != 0) result = 1;
        close(fd);
    }
    return result;
}
