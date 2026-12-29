#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <unistd.h>

static int target_is_mounted(const char *target) {
    FILE *file = fopen("/proc/mounts", "r");
    if (!file) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), file)) {
        char source[128];
        char mountpoint[256];
        char type[64];
        if (sscanf(line, "%127s on %255s type %63s", source, mountpoint, type) == 3 &&
            strcmp(mountpoint, target) == 0) {
            found = 1;
            break;
        }
    }
    fclose(file);
    return found;
}
int main(int argc, char **argv) {
    const char *device = NULL;
    const char *target = NULL;
    const char *init_path = "/bin/init";
    if (argc == 2) {
        target = argv[1];
    } else if (argc == 3 && strncmp(argv[1], "/dev/", 5) == 0) {
        device = argv[1];
        target = argv[2];
    } else if (argc == 3) {
        target = argv[1];
        init_path = argv[2];
    } else if (argc == 4) {
        device = argv[1];
        target = argv[2];
        init_path = argv[3];
    } else {
        fprintf(stderr, "usage: switch-root [/dev/sda] /mnt [/bin/init]\n");
        return 1;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "switch-root: must be run as root\n");
        return 1;
    }
    if (device && !target_is_mounted(target)) {
        if (mount(device, target, "ext2", 0, NULL) != 0) {
            fprintf(stderr, "switch-root: mount %s on %s: %s\n",
                    device, target, strerror(errno));
            return 1;
        }
    }
    printf("switch-root: switching root to %s\n", target);
    fflush(stdout);
    if (pivot_root(target, target) != 0) {
        fprintf(stderr, "switch-root: pivot_root %s: %s\n", target, strerror(errno));
        return 1;
    }
    chdir("/");
    setenv("JAPOS_ROOT_SWITCHED", "1", 1);
    char *init_argv[] = { (char *)init_path, NULL };
    execve(init_path, init_argv, environ);
    fprintf(stderr, "switch-root: exec %s: %s\n", init_path, strerror(errno));
    return 1;
}
