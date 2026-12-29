#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: mv <source>... <dest>\n");
        return 1;
    }
    const char *dest = argv[argc - 1];
    struct stat dest_stat;
    int dest_is_dir = stat(dest, &dest_stat) == 0 && S_ISDIR(dest_stat.st_mode);
    int result = 0;
    for (int i = 1; i + 1 < argc; i++) {
        char target[1024];
        const char *final_dest = dest;
        if (dest_is_dir) {
            const char *base = strrchr(argv[i], '/');
            snprintf(target, sizeof(target), "%s/%s", dest, base ? base + 1 : argv[i]);
            final_dest = target;
        }
        if (rename(argv[i], final_dest) != 0) {
            if (errno == EXDEV) {
                pid_t pid = fork();
                if (pid == 0) {
                    char *args[] = { "cp", "-r", argv[i], (char *)final_dest, NULL };
                    execve("/bin/cp", args, environ);
                    _exit(127);
                }
                int status;
                waitpid(pid, &status, 0);
                if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                    pid_t rm_pid = fork();
                    if (rm_pid == 0) {
                        char *args[] = { "rm", "-rf", argv[i], NULL };
                        execve("/bin/rm", args, environ);
                        _exit(127);
                    }
                    waitpid(rm_pid, &status, 0);
                    continue;
                }
            }
            fprintf(stderr, "mv: %s: %s\n", argv[i], strerror(errno));
            result = 1;
        }
    }
    return result;
}
