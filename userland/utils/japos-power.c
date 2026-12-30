/* Minimal setuid-root helper for Restart / Power off from the desktop.
 * Accepts only exact arguments; no shell, no paths, no config files. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static long power_syscall(int action) {
    long ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(169L), "D"((long)action)
                     : "memory", "cc");
    return ret;
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--confirm") != 0 ||
        (strcmp(argv[2], "reboot") != 0 && strcmp(argv[2], "poweroff") != 0)) {
        fprintf(stderr, "Usage: japos-power --confirm reboot|poweroff\n");
        return 1;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "japos-power: requires setuid-root helper\n");
        return 1;
    }
    int action = strcmp(argv[2], "poweroff") == 0 ? 1 : 0;
    power_syscall(action);
    /* If ACPI poweroff did not stop the machine, fall back to reboot. */
    if (action == 1) power_syscall(0);
    return 0;
}
