#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sha256.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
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
    int passwordless;
};

struct boot_config {
    char hostname[64];
    char shell[128];
    char default_user[64];
    int gui_boot;
    int gui_boot_set;
    int live;
    int first_boot;
    char boot_modules[512];
    char boot_blacklist[512];
    int services_network;
    int services_dhcp;
    int services_ssh;
    int services_server;
    int services_audio;
    int audio_volume;
    int audio_muted;
    char network_mode[16];
    char network_interface[16];
    char network_address[16];
    char network_netmask[16];
    char network_gateway[16];
    char network_dns[16];
    int users_allow_new;
    char users_autologin[64];
};

static struct boot_config config;
static char boot_mode[16] = "auto";
static int boot_gui = -1;
static int gui_broken;
static int session_started_once;

static void copy_text(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    strncpy(dst, src ? src : "", cap - 1);
    dst[cap - 1] = 0;
}

static void trim_text(char *text) {
    char *start = text;
    while (*start == ' ' || *start == '\t') start++;
    if (start != text) memmove(text, start, strlen(start) + 1);
    size_t len = strlen(text);
    while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t' ||
                       text[len - 1] == '\r' || text[len - 1] == '\n')) {
        text[--len] = 0;
    }
}

static int parse_bool(const char *value, int fallback) {
    if (!value || !value[0]) return fallback;
    if (strcmp(value, "yes") == 0 || strcmp(value, "true") == 0 ||
        strcmp(value, "on") == 0 || strcmp(value, "1") == 0) return 1;
    if (strcmp(value, "no") == 0 || strcmp(value, "false") == 0 ||
        strcmp(value, "off") == 0 || strcmp(value, "0") == 0 ||
        strcmp(value, "none") == 0) return 0;
    return fallback;
}

static void config_defaults(void) {
    memset(&config, 0, sizeof(config));
    copy_text(config.hostname, sizeof(config.hostname), "japos");
    copy_text(config.shell, sizeof(config.shell), "/bin/shell");
    copy_text(config.default_user, sizeof(config.default_user), "user");
    config.gui_boot = 0;
    config.gui_boot_set = 0;
    config.live = 0;
    config.first_boot = 0;
    copy_text(config.boot_modules, sizeof(config.boot_modules), "auto");
    config.services_network = 1;
    config.services_dhcp = 1;
    config.services_ssh = 0;
    config.services_server = 0;
    config.services_audio = 1;
    config.audio_volume = 80;
    config.audio_muted = 0;
    copy_text(config.network_mode, sizeof(config.network_mode), "dhcp");
    copy_text(config.network_interface, sizeof(config.network_interface), "eth0");
    config.users_allow_new = 1;
    copy_text(config.users_autologin, sizeof(config.users_autologin), "none");
}

static void load_config(void) {
    config_defaults();
    FILE *file = fopen("/etc/japos.conf", "r");
    if (!file) {
        printf("init: /etc/japos.conf not found, using safe defaults\n");
        return;
    }
    char line[1024];
    while (fgets(line, sizeof(line), file)) {
        trim_text(line);
        if (!line[0] || line[0] == '#') continue;
        char *equals = strchr(line, '=');
        if (!equals) continue;
        *equals = 0;
        char *key = line;
        char *value = equals + 1;
        trim_text(key);
        trim_text(value);
        if (strcmp(key, "system.hostname") == 0 && value[0]) {
            copy_text(config.hostname, sizeof(config.hostname), value);
        } else if (strcmp(key, "system.shell") == 0 && value[0]) {
            copy_text(config.shell, sizeof(config.shell), value);
        } else if (strcmp(key, "system.default_user") == 0) {
            copy_text(config.default_user, sizeof(config.default_user), value);
        } else if (strcmp(key, "system.gui_boot") == 0) {
            config.gui_boot = parse_bool(value, config.gui_boot);
            config.gui_boot_set = 1;
        } else if (strcmp(key, "system.live") == 0) {
            config.live = parse_bool(value, 0);
        } else if (strcmp(key, "system.first_boot") == 0) {
            config.first_boot = parse_bool(value, 0);
        } else if (strcmp(key, "boot.modules") == 0 && value[0]) {
            copy_text(config.boot_modules, sizeof(config.boot_modules), value);
        } else if (strcmp(key, "boot.module_blacklist") == 0) {
            copy_text(config.boot_blacklist, sizeof(config.boot_blacklist), value);
        } else if (strcmp(key, "services.network") == 0) {
            config.services_network = parse_bool(value, 1);
        } else if (strcmp(key, "services.dhcp") == 0) {
            config.services_dhcp = parse_bool(value, 1);
        } else if (strcmp(key, "services.ssh") == 0) {
            config.services_ssh = parse_bool(value, 0);
        } else if (strcmp(key, "services.server") == 0) {
            config.services_server = parse_bool(value, 0);
        } else if (strcmp(key, "services.audio") == 0) {
            config.services_audio = parse_bool(value, 1);
        } else if (strcmp(key, "audio.volume") == 0) {
            int volume = atoi(value);
            if (volume >= 0 && volume <= 100) config.audio_volume = volume;
        } else if (strcmp(key, "audio.muted") == 0) {
            config.audio_muted = parse_bool(value, 0);
        } else if (strcmp(key, "network.mode") == 0 && value[0]) {
            copy_text(config.network_mode, sizeof(config.network_mode), value);
        } else if (strcmp(key, "network.interface") == 0 && value[0]) {
            copy_text(config.network_interface, sizeof(config.network_interface), value);
        } else if (strcmp(key, "network.address") == 0) {
            copy_text(config.network_address, sizeof(config.network_address), value);
        } else if (strcmp(key, "network.netmask") == 0) {
            copy_text(config.network_netmask, sizeof(config.network_netmask), value);
        } else if (strcmp(key, "network.gateway") == 0) {
            copy_text(config.network_gateway, sizeof(config.network_gateway), value);
        } else if (strcmp(key, "network.dns") == 0) {
            copy_text(config.network_dns, sizeof(config.network_dns), value);
        } else if (strcmp(key, "users.allow_new") == 0) {
            config.users_allow_new = parse_bool(value, 1);
        } else if (strcmp(key, "users.autologin") == 0 && value[0]) {
            copy_text(config.users_autologin, sizeof(config.users_autologin), value);
        }
    }
    fclose(file);
}

static void parse_cmdline_text(const char *text) {
    if (!text) return;
    char copy[512];
    copy_text(copy, sizeof(copy), text);
    char *save = NULL;
    char *token = strtok_r(copy, " \t\r\n", &save);
    while (token) {
        if (strncmp(token, "jap.mode=", 9) == 0) {
            const char *mode = token + 9;
            if (strcmp(mode, "auto") == 0 || strcmp(mode, "live") == 0 ||
                strcmp(mode, "text") == 0 || strcmp(mode, "installer") == 0) {
                copy_text(boot_mode, sizeof(boot_mode), mode);
            } else {
                printf("init: ignoring unknown jap.mode=%s\n", mode);
            }
        } else if (strncmp(token, "jap.gui=", 8) == 0) {
            boot_gui = parse_bool(token + 8, -1);
        }
        token = strtok_r(NULL, " \t\r\n", &save);
    }
}

static void load_cmdline(int argc, char **argv) {
    char text[512] = "";
    FILE *file = fopen("/proc/cmdline", "r");
    if (file) {
        size_t count = fread(text, 1, sizeof(text) - 1, file);
        text[count] = 0;
        fclose(file);
    }
    if (!text[0]) {
        const char *env = getenv("JAPOS_BOOT_CMDLINE");
        if (env) copy_text(text, sizeof(text), env);
    }
    if (text[0]) {
        parse_cmdline_text(text);
        setenv("JAPOS_BOOT_CMDLINE", text, 1);
    }
    for (int i = 1; i < argc; i++) parse_cmdline_text(argv[i]);
    setenv("JAPOS_BOOT_MODE", boot_mode, 1);
    printf("init: boot mode=%s gui=%s\n", boot_mode,
           boot_gui < 0 ? "auto" : boot_gui ? "yes" : "no");
}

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

static int probe_one_installed(const char *candidate) {
    struct stat st;
    if (stat(candidate, &st) != 0) return 0;
    int mounted_here = 0;
    if (!mount_exists("/mnt")) {
        if (mount(candidate, "/mnt", "ext2", 0, NULL) != 0) return 0;
        mounted_here = 1;
    }
    int installed = stat("/mnt/etc/japos-installed", &st) == 0 &&
                    stat("/mnt/bin/init", &st) == 0 &&
                    file_contains("/mnt/etc/rc", "switch-root");
    if (installed) {
        printf("init: installed JapOS found on %s\n", candidate);
        if (try_switch_root(NULL, "/mnt") == 0) return 1;
    }
    if (mounted_here) umount("/mnt");
    return mount_exists("/mnt") ? -1 : 0;
}
static int probe_installed_root(void) {
    if (root_already_switched()) return 1;
    const char *bases[] = { "/dev/sda", "/dev/hda", "/dev/sdb", "/dev/hdb",
                            "/dev/sdc", "/dev/hdc", "/dev/sdd", "/dev/hdd",
                            "/dev/usb0", "/dev/nvme0", "/dev/vda", "/dev/vblk0" };
    for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
        int result = probe_one_installed(bases[i]);
        if (result != 0) return result > 0;
        for (int part = 1; part <= 16; part++) {
            char candidate[64];
            snprintf(candidate, sizeof(candidate), "%s%d", bases[i], part);
            result = probe_one_installed(candidate);
            if (result != 0) return result > 0;
        }
    }
    return 0;
}

struct module_candidate {
    char name[32];
    char type[16];
    char pci_ids[256];
    int has_pci;
};

static int name_in_list(const char *list, const char *name) {
    if (!list || !list[0]) return 0;
    char copy[512];
    copy_text(copy, sizeof(copy), list);
    char *save = NULL;
    char *token = strtok_r(copy, ",", &save);
    while (token) {
        trim_text(token);
        size_t len = strlen(token);
        if (len > 5 && strcmp(token + len - 5, ".jmod") == 0) token[len - 5] = 0;
        if (strcmp(token, name) == 0) return 1;
        token = strtok_r(NULL, ",", &save);
    }
    return 0;
}

static int module_loaded(const char *name) {
    FILE *file = fopen("/proc/modules", "r");
    if (!file) return 0;
    char line[512];
    int found = 0;
    size_t name_len = strlen(name);
    while (fgets(line, sizeof(line), file)) {
        if (strncmp(line, name, name_len) == 0 &&
            (line[name_len] == ' ' || line[name_len] == '\t' ||
             line[name_len] == '\n' || line[name_len] == 0)) {
            found = 1;
            break;
        }
    }
    fclose(file);
    return found;
}

static void note_module_tried(const char *name) {
    const char *old = getenv("JAPOS_AUTODETECT_TRIED");
    char joined[1024];
    if (old && old[0]) {
        if (name_in_list(old, name)) return;
        snprintf(joined, sizeof(joined), "%s,%s", old, name);
    } else {
        copy_text(joined, sizeof(joined), name);
    }
    setenv("JAPOS_AUTODETECT_TRIED", joined, 1);
}

static int run_capture(char *const argv[], char *output, size_t cap) {
    if (cap > 0) output[0] = 0;
    int pipe_fds[2];
    if (pipe(pipe_fds) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pipe_fds[1], 1);
        dup2(pipe_fds[1], 2);
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        execve(argv[0], argv, environ);
        _exit(127);
    }
    close(pipe_fds[1]);
    if (pid < 0) {
        close(pipe_fds[0]);
        return -1;
    }
    size_t used = 0;
    char chunk[256];
    ssize_t count;
    while ((count = read(pipe_fds[0], chunk, sizeof(chunk))) > 0) {
        if (cap > 1 && used + 1 < cap) {
            size_t room = cap - 1 - used;
            size_t take = (size_t)count < room ? (size_t)count : room;
            memcpy(output + used, chunk, take);
            used += take;
            output[used] = 0;
        }
    }
    close(pipe_fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

static int load_module(const char *name, int *absent) {
    *absent = 0;
    if (module_loaded(name)) return 0;
    char output[1024];
    char *argv[] = { "/bin/modctl", "load", (char *)name, NULL };
    int result = run_capture(argv, output, sizeof(output));
    FILE *log = fopen("/tmp/japos-autodetect.log", "a");
    if (log) {
        fprintf(log, "modctl load %s -> %d\n%s", name, result, output);
        fclose(log);
    }
    note_module_tried(name);
    if (result == 0) return 0;
    if (strstr(output, "No such device") || strstr(output, "not found") ||
        strstr(output, "Device or resource busy") ||
        strstr(output, "no USB mass storage")) {
        *absent = 1;
    }
    return -1;
}

static int read_module_manifest(const char *path, struct module_candidate *candidate) {
    memset(candidate, 0, sizeof(*candidate));
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    unsigned char header[56];
    if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
        memcmp(header, "JAPMOD1", 7) != 0) {
        fclose(file);
        return -1;
    }
    unsigned int manifest_len = (unsigned int)header[12] |
                                ((unsigned int)header[13] << 8) |
                                ((unsigned int)header[14] << 16) |
                                ((unsigned int)header[15] << 24);
    if (manifest_len == 0 || manifest_len > 8192) {
        fclose(file);
        return -1;
    }
    char *manifest = malloc(manifest_len + 1);
    if (!manifest) {
        fclose(file);
        return -1;
    }
    size_t count = fread(manifest, 1, manifest_len, file);
    fclose(file);
    manifest[count] = 0;
    char *save = NULL;
    char *line = strtok_r(manifest, "\n", &save);
    while (line) {
        char *equals = strchr(line, '=');
        if (equals) {
            *equals = 0;
            char *value = equals + 1;
            trim_text(line);
            trim_text(value);
            if (strcmp(line, "name") == 0) {
                copy_text(candidate->name, sizeof(candidate->name), value);
            } else if (strcmp(line, "type") == 0) {
                copy_text(candidate->type, sizeof(candidate->type), value);
            } else if (strcmp(line, "pci") == 0 && value[0] &&
                       strcmp(value, "-") != 0) {
                copy_text(candidate->pci_ids, sizeof(candidate->pci_ids), value);
                candidate->has_pci = 1;
            }
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(manifest);
    return candidate->name[0] && candidate->type[0] ? 0 : -1;
}

static int collect_candidates(struct module_candidate *candidates, int capacity) {
    const char *dirs[] = { "/usr/lib/modules", "/lib/modules" };
    int count = 0;
    for (size_t d = 0; d < 2; d++) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL && count < capacity) {
            size_t len = strlen(entry->d_name);
            if (len < 6 || strcmp(entry->d_name + len - 5, ".jmod") != 0) continue;
            char path[512];
            snprintf(path, sizeof(path), "%s/%s", dirs[d], entry->d_name);
            struct module_candidate candidate;
            if (read_module_manifest(path, &candidate) != 0) continue;
            int duplicate = 0;
            for (int i = 0; i < count; i++) {
                if (strcmp(candidates[i].name, candidate.name) == 0) duplicate = 1;
            }
            if (!duplicate) candidates[count++] = candidate;
        }
        closedir(dir);
    }
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (strcmp(candidates[j].name, candidates[i].name) < 0) {
                struct module_candidate swap = candidates[i];
                candidates[i] = candidates[j];
                candidates[j] = swap;
            }
        }
    }
    return count;
}

static int pci_list_from_proc(char *ids, size_t cap) {
    const char *paths[] = { "/proc/bus/pci/devices", "/proc/pci" };
    if (cap > 0) ids[0] = 0;
    for (size_t p = 0; p < 2; p++) {
        FILE *file = fopen(paths[p], "r");
        if (!file) continue;
        char text[8192];
        size_t count = fread(text, 1, sizeof(text) - 1, file);
        text[count] = 0;
        fclose(file);
        int found = 0;
        for (size_t i = 0; i + 9 <= count; i++) {
            int ok = 1;
            for (int k = 0; k < 9; k++) {
                if (k == 4) {
                    if (text[i + k] != ':') ok = 0;
                } else if (!isxdigit((unsigned char)text[i + k])) {
                    ok = 0;
                }
            }
            if (!ok) continue;
            char pair[10];
            memcpy(pair, text + i, 9);
            pair[9] = 0;
            for (int k = 0; k < 9; k++) pair[k] = (char)tolower((unsigned char)pair[k]);
            if (!name_in_list(ids, pair)) {
                size_t used = strlen(ids);
                snprintf(ids + used, cap - used, "%s%s", used ? "," : "", pair);
            }
            found++;
            i += 8;
        }
        if (found > 0) return found;
    }
    return 0;
}

static int auto_candidate_allowed(const struct module_candidate *candidate) {
    if (!candidate->has_pci) return 0;
    if (strcmp(candidate->name, "pci-core") == 0) return 0;
    if (strcmp(candidate->name, "piix-ide") == 0) return 0;
    if (strcmp(candidate->name, "i6300esb-watchdog") == 0) return 0;
    return strcmp(candidate->type, "network") == 0 ||
           strcmp(candidate->type, "disk") == 0 ||
           strcmp(candidate->type, "pci") == 0 ||
           strcmp(candidate->type, "custom") == 0;
}

static int candidate_priority(const struct module_candidate *candidate) {
    if (strcmp(candidate->type, "disk") == 0) return 0;
    if (strcmp(candidate->type, "network") == 0) return 1;
    if (strcmp(candidate->type, "custom") == 0) return 2;
    return 3;
}

static void autodetect_modules(void) {
    const char *setting = config.boot_modules;
    if (strcmp(setting, "none") == 0 || strcmp(setting, "off") == 0 ||
        strcmp(setting, "no") == 0) {
        printf("init: driver autodetect disabled by boot.modules=%s\n", setting);
        return;
    }
    struct stat st;
    if (stat("/bin/modctl", &st) != 0) {
        printf("init: modctl not found, skipping driver autodetect\n");
        return;
    }
    char loaded[512] = "";
    int loaded_count = 0;
    int absent_count = 0;
    int failed_count = 0;
    if (strcmp(setting, "auto") != 0) {
        char copy[512];
        copy_text(copy, sizeof(copy), setting);
        char *save = NULL;
        char *token = strtok_r(copy, ",", &save);
        while (token) {
            trim_text(token);
            size_t len = strlen(token);
            if (len > 5 && strcmp(token + len - 5, ".jmod") == 0) token[len - 5] = 0;
            if (token[0]) {
                if (name_in_list(config.boot_blacklist, token)) {
                    printf("init: module %s skipped, it is blacklisted\n", token);
                } else {
                    int absent = 0;
                    if (load_module(token, &absent) == 0) {
                        loaded_count++;
                        size_t used = strlen(loaded);
                        snprintf(loaded + used, sizeof(loaded) - used, "%s%s",
                                 used ? "," : "", token);
                    } else if (absent) {
                        absent_count++;
                        printf("init: module %s not present or unavailable\n", token);
                    } else {
                        failed_count++;
                        printf("init: module %s failed to load, see /tmp/japos-autodetect.log\n",
                               token);
                    }
                }
            }
            token = strtok_r(NULL, ",", &save);
        }
        printf("init: boot.modules list: loaded %s (%d), absent %d, failed %d\n",
               loaded[0] ? loaded : "none", loaded_count, absent_count, failed_count);
        return;
    }
    struct module_candidate candidates[64];
    int count = collect_candidates(candidates, 64);
    char pci_ids[1024];
    int pci_known = pci_list_from_proc(pci_ids, sizeof(pci_ids));
    const char *tried = getenv("JAPOS_AUTODETECT_TRIED");
    int usb_host_ready = module_loaded("uhci") || module_loaded("ehci") ||
                         module_loaded("xhci");
    printf("init: driver autodetect: %d modules installed, %s\n", count,
           pci_known ? "matching against the PCI device list from /proc"
                     : "probing PCI devices through the kernel module claim check");
    for (int priority = 0; priority < 4; priority++) {
        for (int i = 0; i < count; i++) {
            struct module_candidate *candidate = &candidates[i];
            if (candidate_priority(candidate) != priority) continue;
            if (!auto_candidate_allowed(candidate)) continue;
            if (name_in_list(config.boot_blacklist, candidate->name)) continue;
            if (module_loaded(candidate->name)) continue;
            if (tried && name_in_list(tried, candidate->name)) continue;
            if (pci_known) {
                char copy[256];
                copy_text(copy, sizeof(copy), candidate->pci_ids);
                int match = 0;
                char *save = NULL;
                char *token = strtok_r(copy, ",", &save);
                while (token) {
                    trim_text(token);
                    if (name_in_list(pci_ids, token)) match = 1;
                    token = strtok_r(NULL, ",", &save);
                }
                if (!match) {
                    absent_count++;
                    continue;
                }
            }
            int absent = 0;
            if (load_module(candidate->name, &absent) == 0) {
                loaded_count++;
                size_t used = strlen(loaded);
                snprintf(loaded + used, sizeof(loaded) - used, "%s%s",
                         used ? "," : "", candidate->name);
                if (strcmp(candidate->name, "uhci") == 0 ||
                    strcmp(candidate->name, "ehci") == 0 ||
                    strcmp(candidate->name, "xhci") == 0) {
                    usb_host_ready = 1;
                }
            } else if (absent) {
                absent_count++;
            } else {
                failed_count++;
                printf("init: module %s failed to load, continuing boot\n",
                       candidate->name);
            }
        }
    }
    const char *usb_clients[2] = { "usb-storage", "usb-hid-keyboard" };
    for (int client = 0; client < 2; client++) {
        const char *name = usb_clients[client];
        if (!usb_host_ready || name_in_list(config.boot_blacklist, name) ||
            module_loaded(name) || (tried && name_in_list(tried, name)))
            continue;
        int absent = 0;
        if (load_module(name, &absent) == 0) {
            loaded_count++;
            size_t used = strlen(loaded);
            snprintf(loaded + used, sizeof(loaded) - used, "%s%s",
                     used ? "," : "", name);
        } else if (absent) {
            absent_count++;
        } else {
            failed_count++;
        }
    }
    printf("init: driver autodetect: loaded %s (%d), absent %d, failed %d, details in /tmp/japos-autodetect.log\n",
           loaded[0] ? loaded : "none", loaded_count, absent_count, failed_count);
}

static int interface_present(const char *name) {
    FILE *file = fopen("/proc/net/dev", "r");
    if (!file) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), file)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        trim_text(line);
        if (strcmp(line, name) == 0) found = 1;
    }
    fclose(file);
    return found;
}

static int set_interface_address(int fd, const char *name, unsigned long request,
                                 const char *text) {
    struct in_addr address;
    if (!text[0] || !inet_aton(text, &address)) return -1;
    struct ifreq data;
    memset(&data, 0, sizeof(data));
    copy_text(data.ifr_name, sizeof(data.ifr_name), name);
    struct sockaddr_in *in = (struct sockaddr_in *)&data.ifr_addr;
    in->sin_family = AF_INET;
    in->sin_addr = address;
    return ioctl(fd, request, &data);
}

static void configure_network(void) {
    if (!config.services_network || strcmp(config.network_mode, "off") == 0) {
        printf("init: networking disabled by configuration\n");
        return;
    }
    const char *interface_name = config.network_interface;
    if (!interface_present(interface_name)) {
        if (interface_present("eth0")) {
            printf("init: interface %s not present, using eth0\n", interface_name);
            interface_name = "eth0";
        } else {
            printf("init: no network interface present, skipping network setup\n");
            return;
        }
    }
    if (strcmp(config.network_mode, "static") == 0) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) {
            printf("init: cannot open a socket for static network setup: %s\n",
                   strerror(errno));
            return;
        }
        int result = 0;
        result |= set_interface_address(fd, interface_name, SIOCSIFADDR,
                                        config.network_address);
        result |= set_interface_address(fd, interface_name, SIOCSIFNETMASK,
                                        config.network_netmask);
        if (config.network_gateway[0]) {
            result |= set_interface_address(fd, interface_name, SIOCSIFGW,
                                            config.network_gateway);
        }
        if (config.network_dns[0]) {
            result |= set_interface_address(fd, interface_name, SIOCSIFDNS,
                                            config.network_dns);
        }
        close(fd);
        if (result == 0) {
            printf("init: static network %s address %s netmask %s\n",
                   interface_name, config.network_address, config.network_netmask);
        } else {
            printf("init: static network setup failed, check network.address and network.netmask\n");
        }
        return;
    }
    if (strcmp(config.network_mode, "dhcp") != 0) {
        printf("init: unknown network.mode=%s, skipping network setup\n",
               config.network_mode);
        return;
    }
    if (!config.services_dhcp) {
        printf("init: DHCP disabled by configuration\n");
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = { "/bin/udhcp", (char *)interface_name, NULL };
        execve("/bin/udhcp", argv, environ);
        _exit(127);
    }
    if (pid < 0) {
        printf("init: cannot start udhcp: %s\n", strerror(errno));
        return;
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("init: DHCP did not configure %s, continuing without it\n",
               interface_name);
    }
}

static void start_service(const char *label, const char *const *paths, int count) {
    for (int i = 0; i < count; i++) {
        if (access(paths[i], X_OK) != 0) continue;
        pid_t pid = fork();
        if (pid == 0) {
            char *argv[] = { (char *)paths[i], NULL };
            execve(paths[i], argv, environ);
            _exit(127);
        }
        if (pid > 0) {
            printf("init: started %s service %s (pid %d)\n", label, paths[i], pid);
        } else {
            printf("init: cannot start %s service: %s\n", label, strerror(errno));
        }
        return;
    }
    printf("init: %s service is enabled but no %s program is installed\n",
           label, label);
}

static void start_services(void) {
    if (config.services_ssh) {
        const char *paths[] = { "/bin/sshd", "/usr/bin/sshd", "/bin/ssh-server",
                                "/usr/apps/ssh" };
        start_service("ssh", paths, 4);
    }
    if (config.services_audio && access("/bin/audiod", X_OK) == 0) {
        char volume[16];
        snprintf(volume, sizeof(volume), "%d", config.audio_volume);
        pid_t pid = fork();
        if (pid == 0) {
            char *argv[] = { "/bin/audiod", "--daemonize", "--volume", volume,
                             config.audio_muted ? "--muted" : "--unmuted", NULL };
            execve("/bin/audiod", argv, environ);
            _exit(127);
        }
        if (pid > 0) printf("init: started audio service audiod (pid %d)\n", pid);
        else printf("init: cannot start audio service: %s\n", strerror(errno));
    }
    if (config.services_server) {
        const char *paths[] = { "/bin/server", "/usr/bin/server",
                                "/usr/apps/server" };
        start_service("server", paths, 3);
    }
}

static int run_rc_switch_root_line(const char *line) {
    char copy[512];
    copy_text(copy, sizeof(copy), line);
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
        if (strncmp(line, "udhcp ", 6) == 0 || strcmp(line, "udhcp") == 0 ||
            strncmp(line, "udhcpc ", 7) == 0 || strcmp(line, "udhcpc") == 0) {
            continue;
        }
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
            memset(account, 0, sizeof(*account));
            copy_text(account->name, sizeof(account->name), fields[0]);
            copy_text(account->password, sizeof(account->password), fields[1]);
            account->uid = atoi(fields[2]);
            account->gid = atoi(fields[3]);
            copy_text(account->home, sizeof(account->home), fields[5]);
            copy_text(account->shell, sizeof(account->shell), fields[6]);
            account->passwordless = fields[1][0] == 0;
            found = 1;
            break;
        }
    }
    fclose(file);
    return found;
}

static void make_live_account(struct account *account) {
    memset(account, 0, sizeof(*account));
    copy_text(account->name, sizeof(account->name), "live");
    account->uid = 0;
    account->gid = 0;
    copy_text(account->home, sizeof(account->home), "/tmp/live-home");
    copy_text(account->shell, sizeof(account->shell),
              config.shell[0] ? config.shell : "/bin/shell");
    account->passwordless = 1;
    mkdir("/tmp/live-home", 0755);
    mkdir("/tmp/live-home/Desktop", 0755);
    mkdir("/tmp/live-home/.config", 0755);
    struct stat st;
    if (stat(account->home, &st) != 0) {
        copy_text(account->home, sizeof(account->home), "/home/live");
        mkdir("/home/live", 0755);
        mkdir("/home/live/Desktop", 0755);
    }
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

static void child_session_setup(const struct account *account, int live_session) {
    signal(SIGINT, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    load_supplementary_groups(account->name);
    setgid(account->gid);
    setuid(account->uid);
    setenv("HOME", account->home, 1);
    setenv("USER", account->name, 1);
    setenv("LOGNAME", account->name, 1);
    setenv("SHELL", account->shell[0] ? account->shell : config.shell, 1);
    setenv("PATH", "/bin:/usr/bin", 1);
    setenv("HOSTNAME", config.hostname, 1);
    setenv("JAPOS_LIVE", live_session ? "1" : "0", 1);
    setenv("JAPOS_BOOT_MODE", boot_mode, 1);
    if (chdir(account->home) != 0) chdir("/");
}

static int first_boot_pending(int installed) {
    struct stat st;
    if (!installed) return 0;
    return config.first_boot || stat("/etc/japos-first-boot", &st) == 0;
}

static void complete_first_boot(void) {
    unlink("/etc/japos-first-boot");
    FILE *in = fopen("/etc/japos.conf", "r");
    FILE *out = fopen("/etc/.japos.conf.tmp", "w");
    if (!out) {
        if (in) fclose(in);
        printf("init: cannot update /etc/japos.conf after first boot: %s\n",
               strerror(errno));
        return;
    }
    int written = 0;
    if (in) {
        char line[1024];
        while (fgets(line, sizeof(line), in)) {
            char probe[1024];
            copy_text(probe, sizeof(probe), line);
            trim_text(probe);
            if (strncmp(probe, "system.first_boot", 17) == 0) {
                char *p = probe + 17;
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '=') {
                    if (!written) fprintf(out, "system.first_boot=no\n");
                    written = 1;
                    continue;
                }
            }
            fputs(line, out);
        }
        fclose(in);
    }
    if (!written) fprintf(out, "system.first_boot=no\n");
    fclose(out);
    chmod("/etc/.japos.conf.tmp", 0644);
    if (rename("/etc/.japos.conf.tmp", "/etc/japos.conf") != 0) {
        printf("init: cannot save first-boot completion: %s\n", strerror(errno));
        unlink("/etc/.japos.conf.tmp");
        return;
    }
    config.first_boot = 0;
    printf("init: first-boot setup complete\n");
}

static int gui_available(void) {
    struct stat st;
    if (stat("/dev/fb0", &st) != 0) return 0;
    if (stat("/dev/mouse", &st) != 0) return 0;
    if (access("/bin/ui", X_OK) != 0) return 0;
    return 1;
}

static int run_gui_session(const struct account *account, int live_session,
                           const char *welcome_mode) {
    if (!gui_available()) {
        printf("init: graphical desktop unavailable, falling back to text login\n");
        gui_broken = 1;
        return -1;
    }
    printf("init: starting graphical desktop for %s%s\n", account->name,
           welcome_mode ? " with welcome" : "");
    fflush(stdout);
    signal(SIGCHLD, SIG_DFL);
    pid_t wm_pid = fork();
    if (wm_pid == 0) {
        child_session_setup(account, live_session);
        char *argv[] = { "/bin/ui", NULL };
        execve("/bin/ui", argv, environ);
        perror("exec ui");
        _exit(127);
    }
    if (wm_pid < 0) {
        signal(SIGCHLD, SIG_IGN);
        printf("init: cannot start graphical desktop: %s\n", strerror(errno));
        gui_broken = 1;
        return -1;
    }
    pid_t welcome_pid = -1;
    if (welcome_mode && access("/usr/apps/welcome", X_OK) == 0) {
        welcome_pid = fork();
        if (welcome_pid == 0) {
            child_session_setup(account, live_session);
            setenv("JAPOS_WELCOME_MODE", welcome_mode, 1);
            char mode_arg[32];
            snprintf(mode_arg, sizeof(mode_arg), "--%s", welcome_mode);
            char *argv[] = { "/usr/apps/welcome", mode_arg, NULL };
            execve("/usr/apps/welcome", argv, environ);
            _exit(127);
        }
        if (welcome_pid < 0) {
            printf("init: cannot start welcome app: %s\n", strerror(errno));
        }
    } else if (welcome_mode) {
        printf("init: welcome app not installed, desktop only\n");
    }
    int wm_status = 0;
    int welcome_status = -1;
    int wm_done = 0;
    int welcome_done = welcome_pid <= 0;
    while (!wm_done) {
        int status = 0;
        pid_t done = waitpid(-1, &status, 0);
        if (done < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (done == wm_pid) {
            wm_status = status;
            wm_done = 1;
        } else if (done == welcome_pid) {
            welcome_status = status;
            welcome_done = 1;
        }
    }
    if (!welcome_done) {
        for (int i = 0; i < 20 && !welcome_done; i++) {
            int status = 0;
            pid_t done = waitpid(welcome_pid, &status, WNOHANG);
            if (done == welcome_pid) {
                welcome_status = status;
                welcome_done = 1;
                break;
            }
            usleep(100000);
        }
        if (!welcome_done) {
            kill(welcome_pid, SIGTERM);
            int status = 0;
            while (waitpid(welcome_pid, &status, 0) < 0 && errno == EINTR) {
            }
            welcome_status = status;
        }
    }
    signal(SIGCHLD, SIG_IGN);
    reap_zombies();
    int wm_result = WIFEXITED(wm_status) ? WEXITSTATUS(wm_status) : -1;
    if (welcome_mode && strcmp(welcome_mode, "first-boot") == 0 &&
        welcome_status >= 0 && WIFEXITED(welcome_status) &&
        WEXITSTATUS(welcome_status) == 0) {
        complete_first_boot();
    }
    if (wm_result != 0) {
        printf("init: graphical desktop exited with status %d, falling back to text login\n",
               wm_result);
        gui_broken = 1;
        return -1;
    }
    printf("init: graphical desktop closed, returning to login\n");
    return 0;
}

static void run_shell_session(const struct account *account, int live_session) {
    print_file("/etc/motd");
    pid_t pid = fork();
    if (pid == 0) {
        child_session_setup(account, live_session);
        const char *shell = account->shell[0] ? account->shell : config.shell;
        char *shell_argv[] = { (char *)shell, NULL };
        execve(shell, shell_argv, environ);
        if (strcmp(shell, "/bin/shell") != 0) {
            char *fallback_argv[] = { "/bin/shell", NULL };
            execve("/bin/shell", fallback_argv, environ);
        }
        perror("exec shell");
        _exit(127);
    }
    if (pid < 0) {
        perror("fork");
        return;
    }
    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) break;
    }
    reap_zombies();
    printf("logout\n");
}

static int gui_wanted(int live_session) {
    if (gui_broken) return 0;
    if (strcmp(boot_mode, "text") == 0 || boot_gui == 0) return 0;
    if (live_session &&
        (strcmp(boot_mode, "live") == 0 ||
         strcmp(boot_mode, "installer") == 0)) {
        return 1;
    }
    if (config.gui_boot_set) return config.gui_boot;
    return boot_gui == 1;
}

static const char *welcome_mode_for(int live_session, int installed) {
    if (strcmp(boot_mode, "installer") == 0 && live_session) return "installer";
    if (live_session) return "live";
    if (first_boot_pending(installed)) return "first-boot";
    return NULL;
}

static void run_account_session(const struct account *account, int live_session,
                                int installed) {
    if (gui_wanted(live_session)) {
        if (run_gui_session(account, live_session,
                            welcome_mode_for(live_session, installed)) == 0) {
            return;
        }
    }
    run_shell_session(account, live_session);
}


static int run_command(char *const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        execve(argv[0], argv, environ);
        _exit(127);
    }
    if (pid < 0) return -1;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
static void install_first_boot_packages(int installed) {
    if (!installed || !first_boot_pending(installed)) return;
    FILE *file = fopen("/etc/japos-packages.txt", "r");
    if (!file) return;
    char names[32][64];
    char states[32][16];
    int count = 0;
    char line[256];
    while (count < 32 && fgets(line, sizeof(line), file)) {
        char name[64];
        char state[16];
        if (sscanf(line, "%63s %15s", name, state) != 2) continue;
        copy_text(names[count], sizeof(names[count]), name);
        copy_text(states[count], sizeof(states[count]), state);
        count++;
    }
    fclose(file);
    int wanted = 0;
    for (int i = 0; i < count; i++) {
        if (strcmp(states[i], "pending") == 0 ||
            strcmp(states[i], "cached") == 0) wanted++;
    }
    if (!wanted) return;
    printf("init: installing %d selected package(s) on first boot\n", wanted);
    char *update_argv[] = { "/bin/pkg", "update", NULL };
    if (run_command(update_argv) != 0) {
        printf("init: package index update failed, selected packages stay pending\n");
        return;
    }
    for (int i = 0; i < count; i++) {
        if (strcmp(states[i], "pending") != 0 &&
            strcmp(states[i], "cached") != 0) continue;
        char *install_argv[] = { "/bin/pkg", "install", names[i], NULL };
        if (run_command(install_argv) == 0) {
            copy_text(states[i], sizeof(states[i]), "installed");
            printf("init: package %s installed\n", names[i]);
        } else {
            printf("init: package %s could not be installed yet\n", names[i]);
        }
    }
    file = fopen("/etc/japos-packages.txt", "w");
    if (!file) return;
    for (int i = 0; i < count; i++) fprintf(file, "%s %s\n", names[i], states[i]);
    fclose(file);
    chmod("/etc/japos-packages.txt", 0644);
}
static void apply_hostname(void) {
    setenv("HOSTNAME", config.hostname, 1);
    FILE *file = fopen("/etc/hostname", "w");
    if (file) {
        fprintf(file, "%s\n", config.hostname);
        fclose(file);
        chmod("/etc/hostname", 0644);
    }
    printf("init: hostname %s\n", config.hostname);
}

int main(int argc, char **argv) {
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
    load_cmdline(argc, argv);
    load_config();
    int already_installed = root_already_switched();
    int force_live = strcmp(boot_mode, "live") == 0 ||
                     strcmp(boot_mode, "installer") == 0 ||
                     (config.live && !already_installed);
    if (!already_installed) autodetect_modules();
    int installed = already_installed;
    if (!force_live && !already_installed) {
        installed = probe_installed_root();
        if (installed && !root_already_switched()) {
            printf("init: installed root found but switch-root did not complete, continuing live\n");
            installed = 0;
        }
    }
    if (already_installed) {
        autodetect_modules();
        installed = 1;
    }
    int live_session = !installed;
    if (live_session) {
        printf("init: live session, nothing is saved to disk\n");
        printf("init: live account is 'live' with an empty password\n");
    } else {
        printf("init: installed system session\n");
    }
    apply_hostname();
    configure_network();
    install_first_boot_packages(installed);
    start_services();
    run_rc();
    if (!session_started_once && live_session && gui_wanted(1)) {
        struct account live;
        make_live_account(&live);
        session_started_once = 1;
        run_account_session(&live, 1, 0);
    } else if (!session_started_once && installed &&
               config.users_autologin[0] &&
               strcmp(config.users_autologin, "none") != 0 &&
               strcmp(config.users_autologin, "no") != 0) {
        session_started_once = 1;
        if (strcmp(config.users_autologin, "root") == 0) {
            printf("init: autologin for root is not allowed, asking for login\n");
        } else {
            struct account account;
            if (find_account(config.users_autologin, &account)) {
                printf("init: autologin as %s\n", account.name);
                run_account_session(&account, 0, 1);
            } else {
                printf("init: autologin account %s not found, asking for login\n",
                       config.users_autologin);
            }
        }
    }
    for (;;) {
        reap_zombies();
        print_file("/etc/issue");
        if (live_session) {
            printf("Live session: log in as 'live' with an empty password.\n");
            printf("Run jap-install as root to install JapOS to disk.\n");
        }
        char username[128];
        char password[128];
        if (config.users_allow_new) {
            printf("login (or 'new' to create an account) [%s]: ",
                   live_session ? "live" : config.default_user);
        } else {
            printf("login [%s]: ", live_session ? "live" : config.default_user);
        }
        fflush(stdout);
        if (!fgets(username, sizeof(username), stdin)) {
            clearerr(stdin);
            continue;
        }
        username[strcspn(username, "\r\n")] = 0;
        trim_text(username);
        if (!username[0]) {
            copy_text(username, sizeof(username),
                      live_session ? "live" : config.default_user);
            if (!username[0]) continue;
        }
        if (strcmp(username, "new") == 0 || strcmp(username, "adduser") == 0) {
            if (!config.users_allow_new) {
                printf("adduser: creating accounts is disabled by configuration\n");
                continue;
            }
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
        if (!found && live_session && strcmp(username, "live") == 0) {
            make_live_account(&account);
            found = 1;
        }
        const char *stored = found ? account.password :
            "sha256$10000$4a61704f532d64756d6d792d73616c7431$0000000000000000000000000000000000000000000000000000000000000000";
        int password_ok;
        if (found && account.passwordless) {
            password_ok = password[0] == 0;
        } else {
            password_ok = found && password_verify(stored, password);
        }
        if (!password_ok) {
            printf("login incorrect\n");
            continue;
        }
        run_account_session(&account, live_session, installed);
    }
    return 0;
}
