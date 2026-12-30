#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/japos_config.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void usage(FILE *stream) {
    fprintf(stream, "usage: japconf [--file PATH] list\n");
    fprintf(stream, "       japconf [--file PATH] get KEY\n");
    fprintf(stream, "       japconf [--file PATH] set KEY VALUE\n");
    fprintf(stream, "       japconf [--file PATH] validate\n");
    fprintf(stream, "       japconf [--file PATH] apply\n");
    fprintf(stream, "       japconf [--file PATH] reset\n");
    fprintf(stream, "       japconf defaults\n");
    fprintf(stream, "default file is %s; writing it, apply and reset need root\n",
            JAPOS_CONFIG_PATH);
}

static int is_system_path(const char *path) {
    return strcmp(path, JAPOS_CONFIG_PATH) == 0 || strncmp(path, "/etc/", 5) == 0;
}

static int require_root_for_write(const char *path) {
    if (is_system_path(path) && geteuid() != 0) {
        fprintf(stderr, "japconf: root required to write %s\n", path);
        return -1;
    }
    return 0;
}

static int command_list(const char *path) {
    for (size_t i = 0; i < japos_config_key_count(); i++) {
        struct japos_config_key_info info;
        if (japos_config_key_info(i, &info) != 0) return 1;
        char value[JAPOS_CONFIG_VALUE_MAX];
        if (japos_config_get(path, info.key, value, sizeof(value)) != 0) {
            fprintf(stderr, "japconf: cannot read %s: %s\n", path, strerror(errno));
            return 1;
        }
        printf("%s=%s\n", info.key, value);
    }
    return 0;
}

static int command_defaults(void) {
    for (size_t i = 0; i < japos_config_key_count(); i++) {
        struct japos_config_key_info info;
        if (japos_config_key_info(i, &info) != 0) return 1;
        printf("%s=%s\n", info.key, info.default_value);
    }
    return 0;
}

static int command_get(const char *path, const char *key) {
    char value[JAPOS_CONFIG_VALUE_MAX];
    if (japos_config_get(path, key, value, sizeof(value)) != 0) {
        if (errno == ENOENT) {
            fprintf(stderr, "japconf: unknown key '%s'\n", key);
        } else if (errno == EINVAL) {
            fprintf(stderr, "japconf: invalid key '%s'\n", key);
        } else {
            fprintf(stderr, "japconf: cannot read %s: %s\n", path, strerror(errno));
        }
        return 1;
    }
    printf("%s\n", value);
    return 0;
}

static int command_set(const char *path, const char *key, const char *value) {
    char error[384];
    if (japos_config_validate_value(key, value, error, sizeof(error)) != 0) {
        fprintf(stderr, "japconf: %s\n", error);
        return 1;
    }
    if (require_root_for_write(path) != 0) return 1;
    if (japos_config_set(path, key, value) != 0) {
        fprintf(stderr, "japconf: cannot write %s: %s\n", path, strerror(errno));
        return 1;
    }
    printf("%s=%s\n", key, value);
    return 0;
}

static int command_validate(const char *path) {
    if (access(path, F_OK) != 0 && errno == ENOENT) {
        printf("%s: not found; built-in defaults apply\n", path);
        return 0;
    }
    char error[512];
    if (japos_config_validate_file(path, error, sizeof(error)) != 0) {
        fprintf(stderr, "japconf: %s: %s\n", path, error);
        return 1;
    }
    printf("%s: valid\n", path);
    return 0;
}

static int command_reset(const char *path) {
    if (require_root_for_write(path) != 0) return 1;
    if (japos_config_write_defaults(path) != 0) {
        fprintf(stderr, "japconf: cannot write %s: %s\n", path, strerror(errno));
        return 1;
    }
    printf("%s: defaults restored; run 'japconf apply' or reboot to use them\n", path);
    return 0;
}

static int run_command(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "japconf: fork failed: %s\n", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        execve(argv[0], argv, environ);
        _exit(127);
    }
    int status = 0;
    pid_t done;
    do {
        done = waitpid(pid, &status, 0);
    } while (done < 0 && errno == EINTR);
    if (done < 0) {
        fprintf(stderr, "japconf: cannot wait for %s: %s\n", argv[0], strerror(errno));
        return -1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "japconf: %s failed\n", argv[0]);
        return -1;
    }
    return 0;
}

static int write_all(int fd, const char *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t wrote = write(fd, buf + done, len - done);
        if (wrote <= 0) return -1;
        done += (size_t)wrote;
    }
    return 0;
}

static int atomic_write_text(const char *path, const char *text) {
    char temp[512];
    int fd = -1;
    for (int attempt = 0; attempt < 100; attempt++) {
        int written;
        if (attempt == 0) {
            written = snprintf(temp, sizeof(temp), "%s.tmp.%d", path, (int)getpid());
        } else {
            written = snprintf(temp, sizeof(temp), "%s.tmp.%d.%d", path,
                               (int)getpid(), attempt);
        }
        if (written < 0 || (size_t)written >= sizeof(temp)) {
            errno = ENAMETOOLONG;
            return -1;
        }
        fd = open(temp, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd >= 0) break;
        if (errno != EEXIST) return -1;
    }
    if (fd < 0) {
        errno = EEXIST;
        return -1;
    }
    if (write_all(fd, text, strlen(text)) != 0 || close(fd) != 0) {
        int saved = errno;
        unlink(temp);
        errno = saved;
        return -1;
    }
    chmod(temp, 0644);
    if (rename(temp, path) != 0) {
        int saved = errno;
        unlink(temp);
        errno = saved;
        return -1;
    }
    sync();
    return 0;
}

static int ui_conf_path(const char *config_path, char *out, size_t cap) {
    if (strcmp(config_path, JAPOS_CONFIG_PATH) == 0) {
        if (cap <= strlen("/etc/ui.conf")) return -1;
        strcpy(out, "/etc/ui.conf");
        return 0;
    }
    const char *slash = strrchr(config_path, '/');
    if (!slash) {
        if (cap <= strlen("ui.conf")) return -1;
        strcpy(out, "ui.conf");
        return 0;
    }
    size_t dir_len = (size_t)(slash - config_path);
    if (dir_len == 0) dir_len = 1;
    if (dir_len + strlen("/ui.conf") >= cap) return -1;
    memcpy(out, config_path, dir_len);
    strcpy(out + dir_len, "/ui.conf");
    return 0;
}

static int line_has_key(const char *line, const char *key) {
    while (*line == ' ' || *line == '\t') line++;
    size_t len = strlen(key);
    if (strncmp(line, key, len) != 0) return 0;
    line += len;
    while (*line == ' ' || *line == '\t') line++;
    return *line == '=';
}

static int apply_desktop(const char *config_path, const struct japos_config *cfg) {
    char path[512];
    if (ui_conf_path(config_path, path, sizeof(path)) != 0) {
        fprintf(stderr, "japconf: config path is too long\n");
        return -1;
    }
    size_t cap = 8192;
    size_t len = 0;
    char *kept = malloc(cap);
    if (!kept) {
        fprintf(stderr, "japconf: out of memory\n");
        return -1;
    }
    kept[0] = 0;
    FILE *file = fopen(path, "r");
    if (file) {
        char line[1024];
        const char *managed[] = { "wallpaper", "theme", "font_scale", "icon_size" };
        while (fgets(line, sizeof(line), file)) {
            int skip = 0;
            for (size_t i = 0; i < 4; i++) {
                if (line_has_key(line, managed[i])) skip = 1;
            }
            if (skip) continue;
            size_t line_len = strlen(line);
            if (len + line_len + 1 > cap) {
                size_t next = cap * 2;
                while (len + line_len + 1 > next) next *= 2;
                char *grown = realloc(kept, next);
                if (!grown) {
                    fclose(file);
                    free(kept);
                    fprintf(stderr, "japconf: out of memory\n");
                    return -1;
                }
                kept = grown;
                cap = next;
            }
            memcpy(kept + len, line, line_len);
            len += line_len;
            kept[len] = 0;
        }
        fclose(file);
    }
    char tail[512];
    snprintf(tail, sizeof(tail),
             "wallpaper=%s\ntheme=%s\nfont_scale=%d\nicon_size=%d\n",
             cfg->desktop_wallpaper, cfg->desktop_theme,
             cfg->desktop_font_scale, cfg->desktop_icon_size);
    size_t tail_len = strlen(tail);
    if (len + tail_len + 1 > cap) {
        char *grown = realloc(kept, len + tail_len + 1);
        if (!grown) {
            free(kept);
            fprintf(stderr, "japconf: out of memory\n");
            return -1;
        }
        kept = grown;
    }
    if (len > 0 && kept[len - 1] != '\n') kept[len++] = '\n';
    memcpy(kept + len, tail, tail_len + 1);
    int rc = atomic_write_text(path, kept);
    int saved = errno;
    free(kept);
    if (rc != 0) {
        fprintf(stderr, "japconf: cannot write %s: %s\n", path, strerror(saved));
        return -1;
    }
    printf("desktop.theme=%s desktop.wallpaper=%s desktop.font_scale=%d "
           "desktop.icon_size=%d: written to %s; restart the window manager "
           "or reboot to see the change\n",
           cfg->desktop_theme, cfg->desktop_wallpaper, cfg->desktop_font_scale,
           cfg->desktop_icon_size, path);
    return 0;
}

static int apply_modules(const struct japos_config *cfg) {
    int failures = 0;
    if (strcmp(cfg->boot_modules, "auto") == 0) {
        printf("boot.modules=auto: driver autoload runs in init at boot; "
               "requires reboot to re-run autoload\n");
    } else if (strcmp(cfg->boot_modules, "none") == 0) {
        printf("boot.modules=none: no optional driver modules to load\n");
    } else {
        char list[JAPOS_CONFIG_VALUE_MAX];
        strncpy(list, cfg->boot_modules, sizeof(list) - 1);
        list[sizeof(list) - 1] = 0;
        char *save = NULL;
        char *token = strtok_r(list, ",", &save);
        while (token) {
            while (*token == ' ' || *token == '\t') token++;
            size_t token_len = strlen(token);
            while (token_len && (token[token_len - 1] == ' ' ||
                                 token[token_len - 1] == '\t')) {
                token[--token_len] = 0;
            }
            if (token_len > 5 && strcmp(token + token_len - 5, ".jmod") == 0)
                token[token_len - 5] = 0;
            printf("boot.modules: loading %s with modctl\n", token);
            char *argv[] = { "/bin/modctl", "load", token, NULL };
            if (run_command(argv) != 0) failures++;
            token = strtok_r(NULL, ",", &save);
        }
    }
    if (cfg->boot_module_blacklist[0] &&
        strcmp(cfg->boot_module_blacklist, "none") != 0) {
        printf("boot.module_blacklist=%s: blacklisted modules are not "
               "unloaded live; requires reboot\n", cfg->boot_module_blacklist);
    }
    return failures;
}

static int apply_network(const struct japos_config *cfg) {
    if (!cfg->services_network || strcmp(cfg->network_mode, "off") == 0) {
        printf("services.network=%s network.mode=%s: networking is disabled "
               "at boot; the live interface was left unchanged, "
               "requires reboot\n",
               cfg->services_network ? "yes" : "no", cfg->network_mode);
        return 0;
    }
    if (strcmp(cfg->network_mode, "dhcp") == 0) {
        if (!cfg->services_dhcp) {
            printf("services.dhcp=no: DHCP client not run "
                   "(network.mode=dhcp needs services.dhcp=yes)\n");
            return 0;
        }
        printf("network: running DHCP client on %s\n", cfg->network_interface);
        char iface[16];
        strncpy(iface, cfg->network_interface, sizeof(iface) - 1);
        iface[sizeof(iface) - 1] = 0;
        char *argv[] = { "/bin/udhcp", iface, NULL };
        return run_command(argv) != 0;
    }
    char iface[16];
    char address[16];
    char netmask[16];
    char gateway[16];
    char dns[16];
    strncpy(iface, cfg->network_interface, sizeof(iface) - 1);
    iface[sizeof(iface) - 1] = 0;
    strncpy(address, cfg->network_address, sizeof(address) - 1);
    address[sizeof(address) - 1] = 0;
    strncpy(netmask, cfg->network_netmask, sizeof(netmask) - 1);
    netmask[sizeof(netmask) - 1] = 0;
    strncpy(gateway, cfg->network_gateway, sizeof(gateway) - 1);
    gateway[sizeof(gateway) - 1] = 0;
    strncpy(dns, cfg->network_dns, sizeof(dns) - 1);
    dns[sizeof(dns) - 1] = 0;
    char *argv[12];
    int count = 0;
    argv[count++] = "/bin/ifconfig";
    argv[count++] = iface;
    argv[count++] = address;
    argv[count++] = "netmask";
    argv[count++] = netmask;
    if (gateway[0]) {
        argv[count++] = "gateway";
        argv[count++] = gateway;
    }
    if (dns[0]) {
        argv[count++] = "dns";
        argv[count++] = dns;
    }
    argv[count] = NULL;
    printf("network: applying static address %s on %s\n", address, iface);
    return run_command(argv) != 0;
}

static int command_apply(const char *path) {
    if (geteuid() != 0) {
        fprintf(stderr, "japconf: root required for apply\n");
        return 1;
    }
    char error[512];
    if (japos_config_validate_file(path, error, sizeof(error)) != 0) {
        fprintf(stderr, "japconf: %s: %s\n", path, error);
        fprintf(stderr, "japconf: nothing applied; fix the file first\n");
        return 1;
    }
    struct japos_config cfg;
    if (japos_config_load(path, &cfg) != 0) {
        fprintf(stderr, "japconf: cannot load %s: %s\n", path, strerror(errno));
        return 1;
    }
    int failures = 0;
    failures += apply_modules(&cfg);
    failures += apply_network(&cfg);
    printf("services.ssh=%s: managed by init; requires reboot\n",
           cfg.services_ssh ? "yes" : "no");
    printf("services.server=%s: managed by init; requires reboot\n",
           cfg.services_server ? "yes" : "no");
    if (apply_desktop(path, &cfg) != 0) failures++;
    printf("requires reboot: system.hostname, system.language, "
           "system.keyboard, system.shell, system.default_user, "
           "system.gui_boot, system.live, system.first_boot, system.profile\n");
    printf("requires reboot: users.allow_new, users.autologin, "
           "power.idle_minutes, power.power_button\n");
    if (failures) {
        fprintf(stderr, "japconf: apply finished with %d failure(s)\n", failures);
        return 1;
    }
    printf("japconf: apply complete\n");
    return 0;
}

int main(int argc, char **argv) {
    const char *path = JAPOS_CONFIG_PATH;
    const char *args[8];
    int arg_count = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--file") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "japconf: --file needs a path\n");
                usage(stderr);
                return 1;
            }
            path = argv[++i];
        } else if (strncmp(argv[i], "--file=", 7) == 0 && argv[i][7]) {
            path = argv[i] + 7;
        } else if (arg_count < 8) {
            args[arg_count++] = argv[i];
        } else {
            fprintf(stderr, "japconf: too many arguments\n");
            usage(stderr);
            return 1;
        }
    }
    if (arg_count == 0) {
        usage(stderr);
        return 1;
    }
    const char *command = args[0];
    if (strcmp(command, "help") == 0 || strcmp(command, "--help") == 0 ||
        strcmp(command, "-h") == 0) {
        usage(stdout);
        return 0;
    }
    if (strcmp(command, "list") == 0 && arg_count == 1) return command_list(path);
    if (strcmp(command, "defaults") == 0 && arg_count == 1) return command_defaults();
    if (strcmp(command, "get") == 0 && arg_count == 2) return command_get(path, args[1]);
    if (strcmp(command, "set") == 0 && arg_count == 3)
        return command_set(path, args[1], args[2]);
    if (strcmp(command, "validate") == 0 && arg_count == 1)
        return command_validate(path);
    if (strcmp(command, "apply") == 0 && arg_count == 1) return command_apply(path);
    if (strcmp(command, "reset") == 0 && arg_count == 1) return command_reset(path);
    fprintf(stderr, "japconf: unknown command or wrong arguments: %s\n", command);
    usage(stderr);
    return 1;
}
