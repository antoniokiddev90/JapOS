#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) {
    int sig = SIGTERM;
    int index = 1;
    if (argc > 2 && argv[1][0] == '-') {
        const char *name = argv[1] + 1;
        if (strcmp(name, "KILL") == 0 || strcmp(name, "9") == 0) sig = SIGKILL;
        else if (strcmp(name, "TERM") == 0 || strcmp(name, "15") == 0) sig = SIGTERM;
        else if (strcmp(name, "INT") == 0 || strcmp(name, "2") == 0) sig = SIGINT;
        else if (strcmp(name, "STOP") == 0 || strcmp(name, "19") == 0) sig = SIGSTOP;
        else if (strcmp(name, "CONT") == 0 || strcmp(name, "18") == 0) sig = SIGCONT;
        else sig = atoi(name);
        index = 2;
    }
    if (index >= argc) {
        fprintf(stderr, "usage: kill [-signal] <pid>...\n");
        return 1;
    }
    int result = 0;
    for (int i = index; i < argc; i++) {
        if (kill(atoi(argv[i]), sig) != 0) {
            fprintf(stderr, "kill: %s: %s\n", argv[i], strerror(errno));
            result = 1;
        }
    }
    return result;
}
