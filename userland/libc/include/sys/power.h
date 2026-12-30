#ifndef SYS_POWER_H
#define SYS_POWER_H

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/japos_config.h>
#include <unistd.h>

#define JAP_POWER_SYS_REBOOT 169
#define JAP_POWER_SYS_POWER 541
#define JAP_POWER_QUERY 0
#define JAP_POWER_POWEROFF 1
#define JAP_POWER_HALT 2
#define JAP_POWER_REBOOT 3
#define JAP_POWER_CAP_POWEROFF 1U
#define JAP_POWER_CAP_HALT 2U
#define JAP_POWER_CAP_REBOOT 4U

enum jap_power_action {
    JAP_POWER_ACTION_POWEROFF = 1,
    JAP_POWER_ACTION_HALT = 2,
    JAP_POWER_ACTION_REBOOT = 3
};

static inline long jap_power_raw_syscall(long number, long arg) {
    long result;
    register long r10 __asm__("r10") = 0;
    register long r8 __asm__("r8") = 0;
    register long r9 __asm__("r9") = 0;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(number), "D"(arg), "S"(0L), "d"(0L),
                       "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return result;
}

static inline int jap_power_capabilities(void) {
    long result = jap_power_raw_syscall(JAP_POWER_SYS_POWER, JAP_POWER_QUERY);
    if (result < 0) {
        errno = (int)-result;
        return -1;
    }
    return (int)result;
}

static inline int jap_power_request(int action) {
    long result;
    if (action == JAP_POWER_ACTION_REBOOT) {
        result = jap_power_raw_syscall(JAP_POWER_SYS_POWER, action);
        if (result == -ENOSYS)
            result = jap_power_raw_syscall(JAP_POWER_SYS_REBOOT, 0);
    } else if (action == JAP_POWER_ACTION_POWEROFF ||
               action == JAP_POWER_ACTION_HALT) {
        result = jap_power_raw_syscall(JAP_POWER_SYS_POWER, action);
    } else {
        errno = EINVAL;
        return -1;
    }
    if (result < 0) {
        errno = (int)-result;
        return -1;
    }
    return 0;
}

static inline const char *jap_power_action_name(int action) {
    if (action == JAP_POWER_ACTION_REBOOT) return "reboot";
    if (action == JAP_POWER_ACTION_HALT) return "halt";
    return "poweroff";
}

static inline int jap_power_confirm(const char *program, int action) {
    if (!isatty(STDIN_FILENO)) {
        fprintf(stderr,
                "%s: refusing to %s without a terminal; pass --yes to "
                "confirm\n",
                program, jap_power_action_name(action));
        return -1;
    }
    fprintf(stderr, "%s: %s the system now? [y/N] ", program,
            jap_power_action_name(action));
    fflush(stderr);
    char line[64];
    if (!fgets(line, sizeof(line), stdin)) {
        fprintf(stderr, "%s: cancelled\n", program);
        return -1;
    }
    if (line[0] != 'y' && line[0] != 'Y') {
        fprintf(stderr, "%s: cancelled\n", program);
        return -1;
    }
    return 0;
}

static inline int jap_power_run(const char *program, int action, int yes,
                                int dry_run) {
    if (dry_run) {
        printf("%s: dry run: would sync filesystems and %s\n", program,
               jap_power_action_name(action));
        if (action == JAP_POWER_ACTION_REBOOT)
            printf("%s: dry run: kernel syscall %d (reboot, root only)\n",
                   program, JAP_POWER_SYS_REBOOT);
        else
            printf("%s: dry run: kernel syscall %d command %d (root only)\n",
                   program, JAP_POWER_SYS_POWER, action);
        return 0;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "%s: %s requires root (effective uid is %d)\n",
                program, jap_power_action_name(action), (int)geteuid());
        return 1;
    }
    if (!yes && jap_power_confirm(program, action) < 0) return 1;
    printf("%s: syncing filesystems\n", program);
    fflush(stdout);
    sync();
    printf("%s: requesting %s\n", program, jap_power_action_name(action));
    fflush(stdout);
    if (jap_power_request(action) < 0) {
        if (errno == ENOSYS && action != JAP_POWER_ACTION_REBOOT) {
            fprintf(stderr,
                    "%s: this kernel has no %s syscall yet (needs syscall "
                    "%d command %d); system left running\n",
                    program, jap_power_action_name(action),
                    JAP_POWER_SYS_POWER, action);
            return 3;
        }
        fprintf(stderr, "%s: %s failed: %s\n", program,
                jap_power_action_name(action), strerror(errno));
        return 1;
    }
    for (;;) sleep(3600);
}

static inline int jap_power_main(int argc, char **argv, int default_action) {
    const char *program = argc > 0 ? argv[0] : "power";
    const char *base = strrchr(program, '/');
    if (base && base[1]) program = base + 1;
    int action = default_action;
    int yes = 0;
    int dry_run = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--yes") == 0 || strcmp(argv[i], "-y") == 0) {
            yes = 1;
        } else if (strcmp(argv[i], "--dry-run") == 0 ||
                   strcmp(argv[i], "-n") == 0) {
            dry_run = 1;
        } else if (strcmp(argv[i], "-r") == 0 ||
                   strcmp(argv[i], "--reboot") == 0) {
            action = JAP_POWER_ACTION_REBOOT;
        } else if (strcmp(argv[i], "-h") == 0 ||
                   strcmp(argv[i], "--halt") == 0) {
            action = JAP_POWER_ACTION_HALT;
        } else if (strcmp(argv[i], "-P") == 0 ||
                   strcmp(argv[i], "--poweroff") == 0) {
            action = JAP_POWER_ACTION_POWEROFF;
        } else if (strcmp(argv[i], "now") == 0) {
            yes = 1;
        } else if (strcmp(argv[i], "--help") == 0) {
            printf("usage: %s [--yes] [--dry-run] [-r|-h|-P] [now]\n",
                   program);
            printf("  syncs filesystems, then requests %s from the kernel\n",
                   jap_power_action_name(default_action));
            printf("  -r reboot, -h halt, -P power off; root only\n");
            printf("  without --yes it asks on the terminal first\n");
            return 0;
        } else {
            fprintf(stderr, "%s: unknown argument %s (try --help)\n", program,
                    argv[i]);
            return 2;
        }
    }
    return jap_power_run(program, action, yes, dry_run);
}

static inline int jap_power_button_main(int argc, char **argv) {
    int yes = 0;
    int dry_run = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--yes") == 0) yes = 1;
        else if (strcmp(argv[i], "--dry-run") == 0) dry_run = 1;
        else {
            fprintf(stderr, "power: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    struct japos_config config;
    japos_config_defaults(&config);
    japos_config_load(JAPOS_CONFIG_PATH, &config);
    printf("power: power.power_button=%s\n", config.power_power_button);
    if (strcmp(config.power_power_button, "none") == 0) {
        printf("power: configured to do nothing\n");
        return 0;
    }
    if (strcmp(config.power_power_button, "shutdown") == 0)
        return jap_power_run("power", JAP_POWER_ACTION_POWEROFF, yes, dry_run);
    if (strcmp(config.power_power_button, "reboot") == 0)
        return jap_power_run("power", JAP_POWER_ACTION_REBOOT, yes, dry_run);
    if (dry_run) {
        printf("power: dry run: would ask whether to power off or reboot\n");
        return 0;
    }
    if (!isatty(STDIN_FILENO) && !yes) {
        fprintf(stderr,
                "power: power.power_button=ask needs a terminal or --yes\n");
        return 1;
    }
    if (yes) return jap_power_run("power", JAP_POWER_ACTION_POWEROFF, 1, 0);
    fprintf(stderr, "power: [s]hutdown, [r]eboot or [c]ancel? ");
    fflush(stderr);
    char line[64];
    if (!fgets(line, sizeof(line), stdin)) return 1;
    if (line[0] == 's' || line[0] == 'S')
        return jap_power_run("power", JAP_POWER_ACTION_POWEROFF, 1, 0);
    if (line[0] == 'r' || line[0] == 'R')
        return jap_power_run("power", JAP_POWER_ACTION_REBOOT, 1, 0);
    printf("power: cancelled\n");
    return 0;
}

static inline int jap_power_status_main(void) {
    struct japos_config config;
    japos_config_defaults(&config);
    int loaded = japos_config_load(JAPOS_CONFIG_PATH, &config) == 0;
    printf("config: %s (%s)\n", JAPOS_CONFIG_PATH,
           loaded ? "loaded" : "defaults, file unreadable");
    printf("power.idle_minutes=%d%s\n", config.power_idle_minutes,
           config.power_idle_minutes == 0 ? " (idle action disabled)" : "");
    printf("power.power_button=%s\n", config.power_power_button);
    printf("reboot: available (kernel syscall %d, root only)\n",
           JAP_POWER_SYS_REBOOT);
    int caps = jap_power_capabilities();
    if (caps < 0) {
        printf("poweroff: unavailable, kernel syscall %d not implemented "
               "(%s)\n",
               JAP_POWER_SYS_POWER, strerror(errno));
        printf("halt: unavailable, kernel syscall %d not implemented\n",
               JAP_POWER_SYS_POWER);
    } else {
        printf("poweroff: %s (kernel syscall %d command %d)\n",
               caps & JAP_POWER_CAP_POWEROFF ? "available" : "unsupported",
               JAP_POWER_SYS_POWER, JAP_POWER_POWEROFF);
        printf("halt: %s (kernel syscall %d command %d)\n",
               caps & JAP_POWER_CAP_HALT ? "available" : "unsupported",
               JAP_POWER_SYS_POWER, JAP_POWER_HALT);
    }
    printf("suspend: not supported (no kernel suspend path)\n");
    printf("effective uid: %d%s\n", (int)geteuid(),
           geteuid() == 0 ? " (root)" : " (power actions need root)");
    return 0;
}

#endif
