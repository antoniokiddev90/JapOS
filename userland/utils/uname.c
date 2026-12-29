#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
int main(int argc, char **argv) {
    struct utsname uts;
    if (uname(&uts) != 0) return 1;
    int all = 0, sysname = 0, nodename = 0, release = 0, version = 0, machine = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-a") == 0) all = 1;
        else if (strchr(argv[i], 's')) sysname = 1;
        else if (strchr(argv[i], 'n')) nodename = 1;
        else if (strchr(argv[i], 'r')) release = 1;
        else if (strchr(argv[i], 'v')) version = 1;
        else if (strchr(argv[i], 'm')) machine = 1;
    }
    if (all) {
        printf("%s %s %s %s %s\n", uts.sysname, uts.nodename, uts.release, uts.version, uts.machine);
        return 0;
    }
    if (!sysname && !nodename && !release && !version && !machine) sysname = 1;
    int printed = 0;
    if (sysname) { printf("%s", uts.sysname); printed = 1; }
    if (nodename) { printf("%s%s", printed ? " " : "", uts.nodename); printed = 1; }
    if (release) { printf("%s%s", printed ? " " : "", uts.release); printed = 1; }
    if (version) { printf("%s%s", printed ? " " : "", uts.version); printed = 1; }
    if (machine) { printf("%s%s", printed ? " " : "", uts.machine); printed = 1; }
    printf("\n");
    return 0;
}
