#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
int main(int argc, char **argv) {
    int result = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_WRONLY | O_CREAT, 0666);
        if (fd < 0) {
            fprintf(stderr, "touch: %s: %s\n", argv[i], strerror(errno));
            result = 1;
        } else {
            close(fd);
        }
    }
    if (argc < 2) {
        fprintf(stderr, "usage: touch <file>...\n");
        return 1;
    }
    return result;
}
