#include <errno.h>
#include <fcntl.h>
#include <sha256.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

struct account {
    char name[64];
    char password[256];
    int uid;
    int gid;
    char home[128];
    char shell[128];
};
static void print_file(const char *path) {
    FILE *file = fopen(path, "r");
    if (!file) return;
    char buffer[512];
    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0) {
        fwrite(buffer, 1, count, stdout);
    }
    fclose(file);
}
static int mount_exists(const char *target) {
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
static int root_already_switched(void) {
    struct stat st;
    if (getenv("JAPOS_ROOT_SWITCHED")) return 1;
    return stat("/etc/japos-installed", &st) == 0;
}
static int try_switch_root(const char *device, const char *target) {
    if (root_already_switched()) return 0;
    if (device && !mount_exists(target)) {
        if (mount(device, target, "ext2", 0, NULL) != 0) {
            printf("init: cannot mount %s on %s: %s\n", device, target, strerror(errno));
            return -1;
        }
    }
    printf("init: switching root to %s\n", target);
    fflush(stdout);
    if (pivot_root(target, target) != 0) {
        printf("init: pivot_root %s failed: %s\n", target, strerror(errno));
        return -1;
    }
    chdir("/");
    setenv("JAPOS_ROOT_SWITCHED", "1", 1);
    char *init_argv[] = { "/bin/init", NULL };
    execve("/bin/init", init_argv, environ);
    printf("init: exec /bin/init after switch-root failed: %s\n", strerror(errno));
    return -1;
}
static int file_contains(const char *path, const char *needle) {
    FILE *file = fopen(path, "r");
    if (!file) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), file)) {
        if (strstr(line, needle)) {
            found = 1;
            break;
        }
    }
    fclose(file);
    return found;
}
static void probe_installed_root(void) {
    if (root_already_switched()) return;
    const char *candidates[] = { "/dev/sda", "/dev/hda", "/dev/sdb", "/dev/hdb" };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        struct stat st;
        if (stat(candidates[i], &st) != 0) continue;
        int mounted_here = 0;
        if (!mount_exists("/mnt")) {
            if (mount(candidates[i], "/mnt", "ext2", 0, NULL) != 0) continue;
            mounted_here = 1;
        }
        int installed = stat("/mnt/etc/japos-installed", &st) == 0 &&
                        stat("/mnt/bin/init", &st) == 0 &&
                        file_contains("/mnt/etc/rc", "switch-root");
        if (installed) {
            printf("init: installed JapOS found on %s\n", candidates[i]);
            if (try_switch_root(NULL, "/mnt") == 0) return;
        }
        if (mounted_here) umount("/mnt");
        if (mount_exists("/mnt")) return;
    }
}
static int run_rc_switch_root_line(const char *line) {
    char copy[512];
    strncpy(copy, line, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = 0;
    char *save = NULL;
    char *command = strtok_r(copy, " \t", &save);
    if (!command || strcmp(command, "switch-root") != 0) return 0;
    char *first = strtok_r(NULL, " \t", &save);
    char *second = strtok_r(NULL, " \t", &save);
    if (!first) return 1;
    if (root_already_switched()) return 1;
    if (second) try_switch_root(first, second);
    else try_switch_root(NULL, first);
    return 1;
}
static void run_rc(void) {
    FILE *file = fopen("/etc/rc", "r");
    if (!file) return;
    char line[512];
    while (fgets(line, sizeof(line), file)) {
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (!len || line[0] == '#') continue;
        if (run_rc_switch_root_line(line)) continue;
        pid_t pid = fork();
        if (pid == 0) {
            char *argv[] = { "sh", "-c", line, NULL };
            execve("/bin/sh", argv, environ);
            _exit(127);
        }
        if (pid > 0) {
            int status;
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
        }
    }
    fclose(file);
}
static int find_account(const char *name, struct account *account) {
    FILE *file = fopen("/etc/passwd", "r");
    if (!file) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), file)) {
        char *fields[7];
        int count = 0;
        char *save = line;
        for (char *p = line; ; p++) {
            if (*p == ':' || *p == '\n' || *p == 0) {
                int last = *p == '\n' || *p == 0;
                *p = 0;
                if (count < 7) fields[count++] = save;
                if (last) break;
                save = p + 1;
            }
        }
        if (count >= 7 && strcmp(fields[0], name) == 0) {
            strncpy(account->name, fields[0], sizeof(account->name) - 1);
            strncpy(account->password, fields[1], sizeof(account->password) - 1);
            account->uid = atoi(fields[2]);
            account->gid = atoi(fields[3]);
            strncpy(account->home, fields[5], sizeof(account->home) - 1);
            strncpy(account->shell, fields[6], sizeof(account->shell) - 1);
            found = 1;
            break;
        }
    }
    fclose(file);
    return found;
}

static int member_list_contains(const char *members, const char *name) {
    size_t name_len = strlen(name);
    const char *p = members;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == name_len && strncmp(p, name, len) == 0) return 1;
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}
static void load_supplementary_groups(const char *username) {
    gid_t groups[16];
    int count = 0;
    FILE *file = fopen("/etc/group", "r");
    if (!file) return;
    char line[512];
    while (count < 16 && fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = 0;
        char *fields[4];
        int field_count = 0;
        char *save = line;
        for (char *p = line; ; p++) {
            if (*p == ':' || *p == 0) {
                int last = *p == 0;
                *p = 0;
                if (field_count < 4) fields[field_count++] = save;
                if (last) break;
                save = p + 1;
            }
        }
        if (field_count >= 4 && member_list_contains(fields[3], username)) {
            groups[count++] = (gid_t)atoi(fields[2]);
        }
    }
    fclose(file);
    setgroups((size_t)count, groups);
}
static void reap_zombies(void) {
    int status;
    while (waitpid(-1, &status, WNOHANG) > 0) {
    }
}
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    for (int fd = 0; fd < 3; fd++) {
        struct stat st;
        if (fstat(fd, &st) != 0) open("/dev/tty", fd == 0 ? O_RDONLY : O_WRONLY);
    }
    struct stat st;
    if (stat("/proc/stat", &st) != 0) mount("proc", "/proc", "procfs", 0, NULL);
    if (stat("/dev/tty", &st) != 0) mount("devfs", "/dev", "devfs", 0, NULL);
    if (!mount_exists("/tmp")) mount("tmpfs", "/tmp", "tmpfs", 0, NULL);
    setenv("PATH", "/bin:/usr/bin", 1);
    setenv("TERM", "ansi", 1);
    signal(SIGCHLD, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    printf("init: JapOS init started (pid %d)\n", getpid());
    probe_installed_root();
    run_rc();
    for (;;) {
        reap_zombies();
        printf("\033[36m");
        printf("      _             ___  ____  \n");
        printf("     | | __ _ _ __ / _ \\/ ___| \n");
        printf("  _  | |/ _` | '_ \\| | | \\___ \\ \n");
        printf(" | |_| | (_| | |_) | |_| |___) |\n");
        printf("  \\___/ \\__,_| .__/ \\___/|____/ \n");
        printf("             |_|                \n");
        printf("\033[0m");
        print_file("/etc/issue");
        char username[128];
        char password[128];
        printf("login (or 'new' to create an account): ");
        fflush(stdout);
        if (!fgets(username, sizeof(username), stdin)) {
            clearerr(stdin);
            continue;
        }
        username[strcspn(username, "\r\n")] = 0;
        if (!username[0]) continue;
        if (strcmp(username, "new") == 0 || strcmp(username, "adduser") == 0) {
            char newname[64];
            char newpass[64];
            printf("New username: ");
            fflush(stdout);
            if (!fgets(newname, sizeof(newname), stdin)) { clearerr(stdin); continue; }
            newname[strcspn(newname, "\r\n")] = 0;
            printf("New password: ");
            fflush(stdout);
            struct termios saved_termios;
            struct termios quiet_termios;
            int have_saved = tcgetattr(0, &saved_termios) == 0;
            if (have_saved) {
                quiet_termios = saved_termios;
                quiet_termios.c_lflag &= ~ECHO;
                tcsetattr(0, TCSANOW, &quiet_termios);
            }
            char *newpass_result = fgets(newpass, sizeof(newpass), stdin);
            if (have_saved) tcsetattr(0, TCSANOW, &saved_termios);
            printf("\n");
            if (!newpass_result) { clearerr(stdin); continue; }
            newpass[strcspn(newpass, "\r\n")] = 0;
            if (newname[0] && newpass[0]) {
                pid_t cpid = fork();
                if (cpid == 0) {
                    char *av[] = { "/bin/adduser", newname, newpass, NULL };
                    execve("/bin/adduser", av, environ);
                    _exit(127);
                }
                if (cpid > 0) {
                    int status2;
                    while (waitpid(cpid, &status2, 0) < 0 && errno == EINTR) {}
                }
            } else {
                printf("adduser: empty name/password\n");
            }
            continue;
        }
        printf("password: ");
        fflush(stdout);
        struct termios original;
        struct termios noecho;
        int have_termios = tcgetattr(0, &original) == 0;
        if (have_termios) {
            noecho = original;
            noecho.c_lflag &= ~ECHO;
            tcsetattr(0, TCSANOW, &noecho);
        }
        char *password_result = fgets(password, sizeof(password), stdin);
        if (have_termios) tcsetattr(0, TCSANOW, &original);
        printf("\n");
        if (!password_result) {
            clearerr(stdin);
            continue;
        }
        password[strcspn(password, "\r\n")] = 0;
        struct account account;
        memset(&account, 0, sizeof(account));
        int found = find_account(username, &account);
        const char *stored = found ? account.password :
            "sha256$10000$4a61704f532d64756d6d792d73616c7431$0000000000000000000000000000000000000000000000000000000000000000";
        if (!found || !password_verify(stored, password)) {
            printf("login incorrect\n");
            continue;
        }
        print_file("/etc/motd");
        pid_t pid = fork();
        if (pid == 0) {
            signal(SIGINT, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);
            load_supplementary_groups(account.name);
            setgid(account.gid);
            setuid(account.uid);
            setenv("HOME", account.home, 1);
            setenv("USER", account.name, 1);
            setenv("LOGNAME", account.name, 1);
            setenv("SHELL", account.shell, 1);
            setenv("PATH", "/bin:/usr/bin", 1);
            if (chdir(account.home) != 0) chdir("/");
            char *shell_argv[] = { account.shell, NULL };
            execve(account.shell, shell_argv, environ);
            perror("exec shell");
            _exit(127);
        }
        if (pid < 0) {
            perror("fork");
            continue;
        }
        int status;
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) break;
        }
        reap_zombies();
        printf("logout\n");
    }
    return 0;
}
