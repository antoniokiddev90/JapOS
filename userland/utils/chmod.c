#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: chmod <octal-mode> <file>...\n");
        return 1;
    }
    int result = 0;
    for (int i = 2; i < argc; i++) {
        struct stat st;
        if (stat(argv[i], &st) != 0) {
            fprintf(stderr, "chmod: %s: %s\n", argv[i], strerror(errno));
            result = 1;
            continue;
        }
        unsigned int mode;
        if (argv[1][0] == '+' || argv[1][0] == '-') {
            unsigned int bits = 0;
            for (const char *p = argv[1] + 1; *p; p++) {
                if (*p == 'r') bits |= 0444;
                else if (*p == 'w') bits |= 0222;
                else if (*p == 'x') bits |= 0111;
            }
            mode = argv[1][0] == '+' ? (st.st_mode & 07777) | bits : (st.st_mode & 07777) & ~bits;
        } else {
            mode = (unsigned int)strtol(argv[1], NULL, 8);
        }
        if (chmod(argv[i], mode) != 0) {
            fprintf(stderr, "chmod: %s: %s\n", argv[i], strerror(errno));
            result = 1;
        }
    }
    return result;
}
