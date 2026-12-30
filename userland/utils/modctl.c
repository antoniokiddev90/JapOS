#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sha256.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/jmod.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern long __syscall(long number, long a1, long a2, long a3, long a4, long a5, long a6);

#define JMOD_HEADER_SIZE 56
#define MAX_KNOWN_MODULES 128

struct jmod_file {
    struct jmod_manifest manifest;
    unsigned char *elf;
    size_t elf_len;
    char path[512];
};

static int require_root(void) {
    if (geteuid() != 0) {
        fprintf(stderr, "modctl: root required\n");
        return -1;
    }
    return 0;
}
static uint32_t read_u32(const unsigned char *data) {
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}
static void write_u32(unsigned char *data, uint32_t value) {
    data[0] = value & 0xff;
    data[1] = (value >> 8) & 0xff;
    data[2] = (value >> 16) & 0xff;
    data[3] = (value >> 24) & 0xff;
}
static unsigned char *read_entire_file(const char *path, size_t *length) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    if (size < 0 || size > 16 * 1024 * 1024) {
        fclose(file);
        errno = EINVAL;
        return NULL;
    }
    unsigned char *data = malloc(size ? (size_t)size : 1);
    if (!data) {
        fclose(file);
        return NULL;
    }
    if (size && fread(data, 1, (size_t)size, file) != (size_t)size) {
        free(data);
        fclose(file);
        errno = EIO;
        return NULL;
    }
    fclose(file);
    *length = (size_t)size;
    return data;
}
static int parse_csv_names(char *text, char names[][JMOD_NAME_MAX], uint32_t *count,
                           uint32_t capacity) {
    *count = 0;
    if (!text || !*text || strcmp(text, "-") == 0) return 0;
    char *save = NULL;
    char *token = strtok_r(text, ",", &save);
    while (token) {
        if (*count >= capacity) return -1;
        strncpy(names[*count], token, JMOD_NAME_MAX - 1);
        (*count)++;
        token = strtok_r(NULL, ",", &save);
    }
    return 0;
}
static int parse_manifest_text(char *text, struct jmod_manifest *manifest) {
    memset(manifest, 0, sizeof(*manifest));
    manifest->abi_version = JMOD_ABI_VERSION;
    char *save = NULL;
    char *line = strtok_r(text, "\n", &save);
    while (line) {
        char *equals = strchr(line, '=');
        if (equals) {
            *equals = 0;
            char *key = line;
            char *value = equals + 1;
            size_t value_len = strlen(value);
            while (value_len && (value[value_len - 1] == '\r' || value[value_len - 1] == ' '))
                value[--value_len] = 0;
            if (strcmp(key, "name") == 0) {
                strncpy(manifest->name, value, sizeof(manifest->name) - 1);
            } else if (strcmp(key, "version") == 0) {
                strncpy(manifest->version, value, sizeof(manifest->version) - 1);
            } else if (strcmp(key, "type") == 0) {
                manifest->type = jmod_type_from_name(value);
                if (manifest->type == JMOD_TYPE_INVALID) return -1;
            } else if (strcmp(key, "description") == 0) {
                strncpy(manifest->description, value, sizeof(manifest->description) - 1);
            } else if (strcmp(key, "depends") == 0) {
                if (parse_csv_names(value, manifest->depends, &manifest->dep_count,
                                    JMOD_MAX_DEPS) != 0) return -1;
            } else if (strcmp(key, "depends-any") == 0) {
                if (parse_csv_names(value, manifest->depends_any,
                                    &manifest->dep_any_count, JMOD_MAX_DEPS) != 0)
                    return -1;
            } else if (strcmp(key, "caps") == 0) {
                char *cap_save = NULL;
                char *token = strtok_r(value, ",", &cap_save);
                while (token) {
                    uint32_t cap = jmod_cap_from_name(token);
                    if (!cap) return -1;
                    manifest->caps |= cap;
                    token = strtok_r(NULL, ",", &cap_save);
                }
            } else if (strcmp(key, "pci") == 0) {
                if (strcmp(value, "-") != 0 && *value) {
                    char *pci_save = NULL;
                    char *token = strtok_r(value, ",", &pci_save);
                    while (token) {
                        unsigned int vendor = 0, device = 0;
                        if (sscanf(token, "%x:%x", &vendor, &device) != 2) return -1;
                        if (manifest->pci_id_count >= JMOD_MAX_PCI_IDS) return -1;
                        manifest->pci_ids[manifest->pci_id_count].vendor = (uint16_t)vendor;
                        manifest->pci_ids[manifest->pci_id_count].device = (uint16_t)device;
                        manifest->pci_id_count++;
                        token = strtok_r(NULL, ",", &pci_save);
                    }
                }
            } else if (strcmp(key, "io-ports") == 0) {
                unsigned int base = 0, count = 0;
                if (sscanf(value, "%u:%u", &base, &count) == 2) {
                    manifest->io_port_base = base;
                    manifest->io_port_count = count;
                }
            }
        }
        line = strtok_r(NULL, "\n", &save);
    }
    if (!manifest->name[0] || !manifest->version[0] ||
        manifest->type == JMOD_TYPE_INVALID) return -1;
    return 0;
}
static int load_jmod_file(const char *path, struct jmod_file *out) {
    memset(out, 0, sizeof(*out));
    strncpy(out->path, path, sizeof(out->path) - 1);
    size_t length = 0;
    unsigned char *data = read_entire_file(path, &length);
    if (!data) return -1;
    if (length < JMOD_HEADER_SIZE || memcmp(data, JMOD_MAGIC, 7) != 0 || data[7] != 0) {
        fprintf(stderr, "modctl: %s: invalid jmod magic\n", path);
        free(data);
        return -1;
    }
    uint32_t version = read_u32(data + 8);
    uint32_t manifest_len = read_u32(data + 12);
    uint32_t elf_offset = read_u32(data + 16);
    uint32_t elf_len = read_u32(data + 20);
    if (version != JMOD_ABI_VERSION || elf_offset != JMOD_HEADER_SIZE + manifest_len ||
        elf_offset + elf_len != length || manifest_len == 0 || manifest_len > 8192 ||
        elf_len < 64) {
        fprintf(stderr, "modctl: %s: invalid jmod layout\n", path);
        free(data);
        return -1;
    }
    unsigned char digest[SHA256_DIGEST_SIZE];
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, data + JMOD_HEADER_SIZE, manifest_len);
    sha256_update(&ctx, data + elf_offset, elf_len);
    sha256_final(&ctx, digest);
    if (memcmp(digest, data + 24, SHA256_DIGEST_SIZE) != 0) {
        fprintf(stderr, "modctl: %s: SHA-256 checksum mismatch\n", path);
        free(data);
        return -1;
    }
    memcpy(out->manifest.sha256, digest, sizeof(digest));
    char *manifest_text = malloc(manifest_len + 1);
    memcpy(manifest_text, data + JMOD_HEADER_SIZE, manifest_len);
    manifest_text[manifest_len] = 0;
    unsigned char saved_sha[32];
    memcpy(saved_sha, out->manifest.sha256, sizeof(saved_sha));
    if (parse_manifest_text(manifest_text, &out->manifest) != 0) {
        fprintf(stderr, "modctl: %s: invalid manifest or driver type\n", path);
        free(manifest_text);
        free(data);
        return -1;
    }
    memcpy(out->manifest.sha256, saved_sha, sizeof(saved_sha));
    free(manifest_text);
    if (memcmp(data + elf_offset, "\177ELF", 4) != 0) {
        fprintf(stderr, "modctl: %s: payload is not an ELF driver\n", path);
        free(data);
        return -1;
    }
    out->elf = malloc(elf_len);
    memcpy(out->elf, data + elf_offset, elf_len);
    out->elf_len = elf_len;
    free(data);
    return 0;
}
static void free_jmod_file(struct jmod_file *file) {
    free(file->elf);
    file->elf = NULL;
}
static int loaded_info(const char *name, struct jmod_info *info) {
    return (int)__syscall(JMOD_SYS_INFO, (long)name, (long)info, 0, 0, 0, 0);
}
static int is_loaded(const char *name) {
    struct jmod_info info;
    return loaded_info(name, &info) == 0 && info.state == JMOD_STATE_RUNNING;
}
static int find_module_path(const char *name, char *path, size_t size) {
    if (strchr(name, '/')) {
        strncpy(path, name, size - 1);
        path[size - 1] = 0;
        return access(path, R_OK) == 0 ? 0 : -1;
    }
    const char *dirs[] = { "/usr/lib/modules", "/lib/modules" };
    for (size_t i = 0; i < 2; i++) {
        snprintf(path, size, "%s/%s.jmod", dirs[i], name);
        if (access(path, R_OK) == 0) return 0;
        DIR *dir = opendir(dirs[i]);
        if (!dir) continue;
        struct dirent *entry;
        int found = -1;
        while ((entry = readdir(dir)) != NULL) {
            size_t len = strlen(entry->d_name);
            if (len < 6 || strcmp(entry->d_name + len - 5, ".jmod") != 0) continue;
            char candidate[512];
            snprintf(candidate, sizeof(candidate), "%s/%s", dirs[i], entry->d_name);
            struct jmod_file file;
            if (load_jmod_file(candidate, &file) == 0) {
                if (strcmp(file.manifest.name, name) == 0) {
                    strncpy(path, candidate, size - 1);
                    path[size - 1] = 0;
                    found = 0;
                }
                free_jmod_file(&file);
                if (found == 0) break;
            }
        }
        closedir(dir);
        if (found == 0) return 0;
    }
    return -1;
}
static char visiting[MAX_KNOWN_MODULES][JMOD_NAME_MAX];
static int visiting_count;
static int load_module_recursive(const char *name_or_path);
static int start_driver(struct jmod_file *file) {
    struct jmod_load_result result;
    memset(&result, 0, sizeof(result));
    if (__syscall(JMOD_SYS_LOAD, (long)&file->manifest, (long)&result, 0, 0, 0, 0) != 0) {
        fprintf(stderr, "modctl: kernel refused %s: %s\n", file->manifest.name,
                strerror(errno));
        return -1;
    }
    char elf_path[256];
    snprintf(elf_path, sizeof(elf_path), "/tmp/.jmod-%s-%d", file->manifest.name, getpid());
    int fd = open(elf_path, O_WRONLY | O_CREAT | O_TRUNC, 0700);
    if (fd < 0 || write(fd, file->elf, file->elf_len) != (ssize_t)file->elf_len) {
        fprintf(stderr, "modctl: cannot stage driver %s: %s\n", file->manifest.name,
                strerror(errno));
        if (fd >= 0) close(fd);
        __syscall(JMOD_SYS_UNLOAD, (long)file->manifest.name, 0, 0, 0, 0, 0);
        return -1;
    }
    close(fd);
    chmod(elf_path, 0700);
    pid_t pid = fork();
    if (pid == 0) {
        char log_path[256];
        snprintf(log_path, sizeof(log_path), "/tmp/%s.log", file->manifest.name);
        int log_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
        int null_fd = open("/dev/null", O_RDONLY);
        if (null_fd >= 0) dup2(null_fd, 0);
        if (log_fd >= 0) {
            dup2(log_fd, 1);
            dup2(log_fd, 2);
        }
        if (__syscall(JMOD_SYS_ATTACH, result.module_id, (long)result.token, 0, 0, 0, 0) != 0)
            _exit(126);
        execl(elf_path, file->manifest.name, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        fprintf(stderr, "modctl: fork failed: %s\n", strerror(errno));
        __syscall(JMOD_SYS_UNLOAD, (long)file->manifest.name, 0, 0, 0, 0, 0);
        unlink(elf_path);
        return -1;
    }
    for (int i = 0; i < 100; i++) {
        struct jmod_info info;
        if (loaded_info(file->manifest.name, &info) == 0 &&
            info.state == JMOD_STATE_RUNNING && info.interface_ready) {
            printf("modctl: loaded %s %s (%s) pid=%d interface=%s\n",
                   info.name, info.version, jmod_type_name(info.type), info.pid,
                   info.interface_name);
            unlink(elf_path);
            return 0;
        }
        int status = 0;
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) break;
        usleep(50000);
    }
    fprintf(stderr, "modctl: driver %s failed to start, see /tmp/%s.log\n",
            file->manifest.name, file->manifest.name);
    __syscall(JMOD_SYS_UNLOAD, (long)file->manifest.name, 0, 0, 0, 0, 0);
    kill(pid, SIGKILL);
    unlink(elf_path);
    return -1;
}
static int load_module_recursive(const char *name_or_path) {
    char path[512];
    if (find_module_path(name_or_path, path, sizeof(path)) != 0) {
        fprintf(stderr, "modctl: module not found: %s\n", name_or_path);
        return -1;
    }
    struct jmod_file file;
    if (load_jmod_file(path, &file) != 0) return -1;
    if (is_loaded(file.manifest.name)) {
        printf("modctl: %s already loaded\n", file.manifest.name);
        free_jmod_file(&file);
        return 0;
    }
    for (int i = 0; i < visiting_count; i++) {
        if (strcmp(visiting[i], file.manifest.name) == 0) {
            fprintf(stderr, "modctl: dependency cycle at %s\n", file.manifest.name);
            free_jmod_file(&file);
            return -1;
        }
    }
    if (visiting_count >= MAX_KNOWN_MODULES) {
        free_jmod_file(&file);
        return -1;
    }
    strncpy(visiting[visiting_count++], file.manifest.name, JMOD_NAME_MAX - 1);
    int result = 0;
    for (uint32_t i = 0; i < file.manifest.dep_count; i++) {
        if (!is_loaded(file.manifest.depends[i]) &&
            load_module_recursive(file.manifest.depends[i]) != 0) {
            fprintf(stderr, "modctl: dependency %s of %s unavailable\n",
                    file.manifest.depends[i], file.manifest.name);
            result = -1;
            break;
        }
    }
    if (result == 0 && file.manifest.dep_any_count == 0) {
        visiting_count--;
        result = start_driver(&file);
    } else if (result == 0) {
        result = -1;
        for (uint32_t attempt = 0; attempt <= file.manifest.dep_any_count;
             attempt++) {
            int satisfied = 0;
            for (uint32_t i = 0; i < file.manifest.dep_any_count; i++) {
                if (is_loaded(file.manifest.depends_any[i])) satisfied = 1;
            }
            for (uint32_t i = 0; !satisfied && i < file.manifest.dep_any_count;
                 i++) {
                printf("modctl: %s needs one of its depends-any modules, trying %s\n",
                       file.manifest.name, file.manifest.depends_any[i]);
                if (load_module_recursive(file.manifest.depends_any[i]) == 0)
                    satisfied = 1;
            }
            if (!satisfied) {
                fprintf(stderr,
                        "modctl: no depends-any module of %s could be loaded\n",
                        file.manifest.name);
                break;
            }
            visiting_count--;
            result = start_driver(&file);
            visiting_count++;
            if (result == 0) break;
            int progressed = 0;
            for (uint32_t i = 0; i < file.manifest.dep_any_count; i++) {
                if (is_loaded(file.manifest.depends_any[i])) continue;
                printf("modctl: %s did not start, trying next depends-any module %s\n",
                       file.manifest.name, file.manifest.depends_any[i]);
                if (load_module_recursive(file.manifest.depends_any[i]) == 0) {
                    progressed = 1;
                    break;
                }
            }
            if (!progressed) break;
        }
        visiting_count--;
    } else {
        visiting_count--;
    }
    free_jmod_file(&file);
    return result;
}
static int command_load(const char *name) {
    if (require_root() != 0) return 1;
    visiting_count = 0;
    return load_module_recursive(name) == 0 ? 0 : 1;
}
static int command_unload(const char *name) {
    if (require_root() != 0) return 1;
    struct jmod_info info;
    if (loaded_info(name, &info) != 0) {
        fprintf(stderr, "modctl: module not loaded: %s\n", name);
        return 1;
    }
    int pid = info.pid;
    if (__syscall(JMOD_SYS_UNLOAD, (long)name, 0, 0, 0, 0, 0) != 0) {
        fprintf(stderr, "modctl: cannot unload %s: %s\n", name, strerror(errno));
        return 1;
    }
    for (int i = 0; i < 100; i++) {
        if (loaded_info(name, &info) != 0) {
            printf("modctl: unloaded %s\n", name);
            return 0;
        }
        usleep(50000);
    }
    if (pid > 0) kill(pid, SIGKILL);
    for (int i = 0; i < 40; i++) {
        if (loaded_info(name, &info) != 0) {
            printf("modctl: unloaded %s (forced)\n", name);
            return 0;
        }
        usleep(50000);
    }
    fprintf(stderr, "modctl: module %s did not unload\n", name);
    return 1;
}
static void print_info(const struct jmod_info *info) {
    printf("name: %s\nversion: %s\ntype: %s\nstate: %s\npid: %d\n",
           info->name, info->version, jmod_type_name(info->type),
           info->state == JMOD_STATE_RUNNING ? "running" :
           info->state == JMOD_STATE_LOADING ? "loading" : "unloading", info->pid);
    printf("description: %s\ninterface: %s\n", info->description,
           info->interface_ready ? info->interface_name : "-");
    if (info->has_pci)
        printf("pci: %02x:%02x.%u %04x:%04x irq=%u\n", info->pci_bus, info->pci_slot,
               info->pci_func, info->pci_vendor, info->pci_device, info->irq);
    printf("depends:");
    if (info->dep_count == 0) printf(" -");
    for (uint32_t i = 0; i < info->dep_count; i++) printf(" %s", info->depends[i]);
    printf("\ndepends-any:");
    if (info->dep_any_count == 0) printf(" -");
    for (uint32_t i = 0; i < info->dep_any_count; i++)
        printf(" %s", info->depends_any[i]);
    printf("\ncaps:");
    for (uint32_t bit = 1; bit <= JMOD_CAP_CHARDEV; bit <<= 1) {
        if (info->caps & bit) printf(" %s", jmod_cap_name(bit));
    }
    printf("\n");
}
static int command_list(void) {
    struct jmod_info infos[JMOD_MAX_MODULES];
    int count = (int)__syscall(JMOD_SYS_LIST, (long)infos, JMOD_MAX_MODULES, 0, 0, 0, 0);
    if (count < 0) {
        fprintf(stderr, "modctl: list failed: %s\n", strerror(errno));
        return 1;
    }
    printf("%-20s %-10s %-12s %-8s %-16s %s\n", "NAME", "VERSION", "TYPE", "PID",
           "INTERFACE", "DEPENDS");
    for (int i = 0; i < count; i++) {
        char deps[128] = "-";
        if (infos[i].dep_count) {
            deps[0] = 0;
            for (uint32_t d = 0; d < infos[i].dep_count; d++) {
                if (d) strncat(deps, ",", sizeof(deps) - strlen(deps) - 1);
                strncat(deps, infos[i].depends[d], sizeof(deps) - strlen(deps) - 1);
            }
        }
        if (infos[i].dep_any_count) {
            if (infos[i].dep_count) strncat(deps, ",", sizeof(deps) - strlen(deps) - 1);
            else deps[0] = 0;
            strncat(deps, "any(", sizeof(deps) - strlen(deps) - 1);
            for (uint32_t d = 0; d < infos[i].dep_any_count; d++) {
                if (d) strncat(deps, "|", sizeof(deps) - strlen(deps) - 1);
                strncat(deps, infos[i].depends_any[d], sizeof(deps) - strlen(deps) - 1);
            }
            strncat(deps, ")", sizeof(deps) - strlen(deps) - 1);
        }
        printf("%-20s %-10s %-12s %-8d %-16s %s\n", infos[i].name, infos[i].version,
               jmod_type_name(infos[i].type), infos[i].pid,
               infos[i].interface_ready ? infos[i].interface_name : "-", deps);
    }
    return 0;
}

static int command_available(void) {
    const char *dirs[] = { "/usr/lib/modules", "/lib/modules" };
    static char seen[MAX_KNOWN_MODULES][JMOD_NAME_MAX];
    int seen_count = 0;
    printf("%-20s %-10s %-12s %s\n", "NAME", "VERSION", "TYPE", "PATH");
    for (size_t d = 0; d < 2; d++) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            size_t len = strlen(entry->d_name);
            if (len < 6 || strcmp(entry->d_name + len - 5, ".jmod") != 0) continue;
            char candidate[512];
            snprintf(candidate, sizeof(candidate), "%s/%s", dirs[d], entry->d_name);
            struct jmod_file file;
            if (load_jmod_file(candidate, &file) != 0) continue;
            int duplicate = 0;
            for (int i = 0; i < seen_count; i++)
                if (strcmp(seen[i], file.manifest.name) == 0) duplicate = 1;
            if (!duplicate && seen_count < MAX_KNOWN_MODULES) {
                strncpy(seen[seen_count++], file.manifest.name, JMOD_NAME_MAX - 1);
                printf("%-20s %-10s %-12s %s\n", file.manifest.name,
                       file.manifest.version, jmod_type_name(file.manifest.type),
                       candidate);
            }
            free_jmod_file(&file);
        }
        closedir(dir);
    }
    printf("modctl: %d modules available\n", seen_count);
    return 0;
}
static int command_info(const char *name) {
    struct jmod_info info;
    if (loaded_info(name, &info) == 0) {
        print_info(&info);
        return 0;
    }
    char path[512];
    if (find_module_path(name, path, sizeof(path)) != 0) {
        fprintf(stderr, "modctl: module not found: %s\n", name);
        return 1;
    }
    struct jmod_file file;
    if (load_jmod_file(path, &file) != 0) return 1;
    memset(&info, 0, sizeof(info));
    info.type = file.manifest.type;
    info.state = 0;
    info.caps = file.manifest.caps;
    info.dep_count = file.manifest.dep_count;
    info.dep_any_count = file.manifest.dep_any_count;
    strncpy(info.name, file.manifest.name, sizeof(info.name) - 1);
    strncpy(info.version, file.manifest.version, sizeof(info.version) - 1);
    strncpy(info.description, file.manifest.description, sizeof(info.description) - 1);
    for (uint32_t i = 0; i < file.manifest.dep_count; i++)
        strncpy(info.depends[i], file.manifest.depends[i], JMOD_NAME_MAX - 1);
    for (uint32_t i = 0; i < file.manifest.dep_any_count; i++)
        strncpy(info.depends_any[i], file.manifest.depends_any[i], JMOD_NAME_MAX - 1);
    printf("path: %s\n", path);
    print_info(&info);
    printf("pci-ids:");
    if (file.manifest.pci_id_count == 0) printf(" -");
    for (uint32_t i = 0; i < file.manifest.pci_id_count; i++)
        printf(" %04x:%04x", file.manifest.pci_ids[i].vendor,
               file.manifest.pci_ids[i].device);
    printf("\n");
    free_jmod_file(&file);
    return 0;
}
static int command_verify(const char *path) {
    struct jmod_file file;
    if (load_jmod_file(path, &file) != 0) return 1;
    printf("modctl: %s %s (%s) checksum ok\n", file.manifest.name,
           file.manifest.version, jmod_type_name(file.manifest.type));
    free_jmod_file(&file);
    return 0;
}
static int command_pack(int argc, char **argv) {
    const char *name = NULL, *version = "1.0.0", *type = NULL, *description = "";
    const char *depends = "-", *depends_any = NULL, *pci = "-", *caps = "";
    const char *io_ports = NULL;
    const char *output = NULL, *input = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) name = argv[++i];
        else if (strcmp(argv[i], "--version") == 0 && i + 1 < argc) version = argv[++i];
        else if (strcmp(argv[i], "--type") == 0 && i + 1 < argc) type = argv[++i];
        else if (strcmp(argv[i], "--description") == 0 && i + 1 < argc) description = argv[++i];
        else if (strcmp(argv[i], "--depends") == 0 && i + 1 < argc) depends = argv[++i];
        else if (strcmp(argv[i], "--depends-any") == 0 && i + 1 < argc)
            depends_any = argv[++i];
        else if (strcmp(argv[i], "--pci") == 0 && i + 1 < argc) pci = argv[++i];
        else if (strcmp(argv[i], "--caps") == 0 && i + 1 < argc) caps = argv[++i];
        else if (strcmp(argv[i], "--io-ports") == 0 && i + 1 < argc) io_ports = argv[++i];
        else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) output = argv[++i];
        else if (argv[i][0] != '-') input = argv[i];
        else {
            fprintf(stderr, "modctl: unknown pack option %s\n", argv[i]);
            return 1;
        }
    }
    if (!name || !type || !output || !input) {
        fprintf(stderr, "usage: modctl pack --name NAME --type TYPE --caps CAPS -o OUT.jmod DRIVER.elf\n");
        return 1;
    }
    if (jmod_type_from_name(type) == JMOD_TYPE_INVALID) {
        fprintf(stderr, "modctl: invalid driver type %s\n", type);
        return 1;
    }
    char manifest[4096];
    int manifest_len = snprintf(manifest, sizeof(manifest),
                                "name=%s\nversion=%s\ntype=%s\ndescription=%s\ndepends=%s\npci=%s\ncaps=%s\n",
                                name, version, type, description, depends, pci, caps);
    if (depends_any) {
        manifest_len += snprintf(manifest + manifest_len, sizeof(manifest) - manifest_len,
                                 "depends-any=%s\n", depends_any);
    }
    if (io_ports) {
        manifest_len += snprintf(manifest + manifest_len, sizeof(manifest) - manifest_len,
                                 "io-ports=%s\n", io_ports);
    }
    struct jmod_manifest parsed;
    char manifest_copy[4096];
    strncpy(manifest_copy, manifest, sizeof(manifest_copy) - 1);
    manifest_copy[sizeof(manifest_copy) - 1] = 0;
    if (parse_manifest_text(manifest_copy, &parsed) != 0) {
        fprintf(stderr, "modctl: invalid manifest fields\n");
        return 1;
    }
    size_t elf_len = 0;
    unsigned char *elf = read_entire_file(input, &elf_len);
    if (!elf || elf_len < 64 || memcmp(elf, "\177ELF", 4) != 0) {
        fprintf(stderr, "modctl: %s is not an ELF driver\n", input);
        free(elf);
        return 1;
    }
    unsigned char digest[SHA256_DIGEST_SIZE];
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, manifest, (size_t)manifest_len);
    sha256_update(&ctx, elf, elf_len);
    sha256_final(&ctx, digest);
    unsigned char header[JMOD_HEADER_SIZE];
    memset(header, 0, sizeof(header));
    memcpy(header, JMOD_MAGIC, 7);
    write_u32(header + 8, JMOD_ABI_VERSION);
    write_u32(header + 12, (uint32_t)manifest_len);
    write_u32(header + 16, (uint32_t)(JMOD_HEADER_SIZE + manifest_len));
    write_u32(header + 20, (uint32_t)elf_len);
    memcpy(header + 24, digest, sizeof(digest));
    FILE *out = fopen(output, "wb");
    if (!out) {
        fprintf(stderr, "modctl: cannot create %s: %s\n", output, strerror(errno));
        free(elf);
        return 1;
    }
    fwrite(header, 1, sizeof(header), out);
    fwrite(manifest, 1, (size_t)manifest_len, out);
    fwrite(elf, 1, elf_len, out);
    fclose(out);
    free(elf);
    printf("modctl: packed %s\n", output);
    return 0;
}
static void usage(void) {
    printf("usage: modctl load|insmod MODULE\n");
    printf("       modctl unload|rmmod NAME\n");
    printf("       modctl list|lsmod\n");
    printf("       modctl available\n");
    printf("       modctl info NAME\n");
    printf("       modctl verify FILE.jmod\n");
    printf("       modctl pack --name NAME --type TYPE --caps CAPS -o OUT.jmod DRIVER.elf\n");
}
int main(int argc, char **argv) {
    if (argc < 2) {
        usage();
        return 1;
    }
    if (strcmp(argv[1], "load") == 0 || strcmp(argv[1], "insmod") == 0) {
        if (argc != 3) { usage(); return 1; }
        return command_load(argv[2]);
    }
    if (strcmp(argv[1], "unload") == 0 || strcmp(argv[1], "rmmod") == 0) {
        if (argc != 3) { usage(); return 1; }
        return command_unload(argv[2]);
    }
    if (strcmp(argv[1], "list") == 0 || strcmp(argv[1], "lsmod") == 0)
        return command_list();
    if (strcmp(argv[1], "available") == 0) return command_available();
    if (strcmp(argv[1], "info") == 0) {
        if (argc != 3) { usage(); return 1; }
        return command_info(argv[2]);
    }
    if (strcmp(argv[1], "verify") == 0) {
        if (argc != 3) { usage(); return 1; }
        return command_verify(argv[2]);
    }
    if (strcmp(argv[1], "pack") == 0) return command_pack(argc, argv);
    usage();
    return 1;
}
