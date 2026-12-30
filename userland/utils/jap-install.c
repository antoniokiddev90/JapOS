#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *target_root = "/mnt";
static long long copied_files;
static long long copied_dirs;
static long long copied_bytes;
static long long skipped_entries;
static int copy_errors;

static int join_path(char *out, size_t size, const char *left, const char *right) {
    int length;
    if (strcmp(left, "/") == 0) length = snprintf(out, size, "/%s", right);
    else length = snprintf(out, size, "%s/%s", left, right);
    return length >= 0 && length < (int)size ? 0 : -1;
}
static int mount_source_for(const char *target, char *source, size_t size) {
    FILE *file = fopen("/proc/mounts", "r");
    if (!file) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), file)) {
        char candidate_source[128];
        char mountpoint[256];
        char type[64];
        if (sscanf(line, "%127s on %255s type %63s", candidate_source, mountpoint, type) == 3 &&
            strcmp(mountpoint, target) == 0) {
            strncpy(source, candidate_source, size - 1);
            source[size - 1] = 0;
            found = 1;
        }
    }
    fclose(file);
    return found;
}
static int path_is_target_or_inside(const char *path) {
    size_t length = strlen(target_root);
    return strncmp(path, target_root, length) == 0 &&
           (path[length] == 0 || path[length] == '/');
}
static int copy_regular_file(const char *source, const char *destination,
                             const struct stat *source_stat) {
    struct stat destination_stat;
    if (lstat(destination, &destination_stat) == 0 && S_ISLNK(destination_stat.st_mode)) {
        unlink(destination);
    }
    int input = open(source, O_RDONLY);
    if (input < 0) {
        fprintf(stderr, "jap-install: open %s: %s\n", source, strerror(errno));
        return -1;
    }
    int output = open(destination, O_WRONLY | O_CREAT | O_TRUNC,
                      source_stat->st_mode & 07777);
    if (output < 0) {
        fprintf(stderr, "jap-install: create %s: %s\n", destination, strerror(errno));
        close(input);
        return -1;
    }
    unsigned char buffer[16384];
    ssize_t count;
    int result = 0;
    while ((count = read(input, buffer, sizeof(buffer))) > 0) {
        ssize_t done = 0;
        while (done < count) {
            ssize_t written = write(output, buffer + done, (size_t)(count - done));
            if (written <= 0) {
                result = -1;
                break;
            }
            done += written;
        }
        if (result) break;
        copied_bytes += count;
    }
    if (count < 0) result = -1;
    close(input);
    close(output);
    if (result == 0) {
        chmod(destination, source_stat->st_mode & 07777);
        chown(destination, source_stat->st_uid, source_stat->st_gid);
        copied_files++;
    } else {
        fprintf(stderr, "jap-install: copy %s to %s failed\n", source, destination);
    }
    return result;
}
static int copy_entry(const char *source, const char *destination, int depth);
static int copy_directory(const char *source, const char *destination,
                          const struct stat *source_stat, int depth) {
    struct stat destination_stat;
    if (lstat(destination, &destination_stat) == 0 && !S_ISDIR(destination_stat.st_mode)) {
        unlink(destination);
    }
    if (mkdir(destination, source_stat->st_mode & 07777) != 0 && errno != EEXIST) {
        fprintf(stderr, "jap-install: mkdir %s: %s\n", destination, strerror(errno));
        return -1;
    }
    copied_dirs++;
    DIR *directory = opendir(source);
    if (!directory) {
        fprintf(stderr, "jap-install: opendir %s: %s\n", source, strerror(errno));
        return -1;
    }
    char **names = NULL;
    size_t count = 0;
    size_t capacity = 0;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        if (depth == 0 && (strcmp(entry->d_name, "mnt") == 0 ||
                           strcmp(entry->d_name, "proc") == 0 ||
                           strcmp(entry->d_name, "dev") == 0 ||
                           strcmp(entry->d_name, "tmp") == 0)) {
            skipped_entries++;
            continue;
        }
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 64;
            names = realloc(names, capacity * sizeof(char *));
            if (!names) {
                closedir(directory);
                return -1;
            }
        }
        names[count++] = strdup(entry->d_name);
    }
    closedir(directory);
    int result = 0;
    for (size_t i = 0; i < count; i++) {
        char child_source[1024];
        char child_destination[1024];
        if (join_path(child_source, sizeof(child_source), source, names[i]) != 0 ||
            join_path(child_destination, sizeof(child_destination), destination, names[i]) != 0) {
            fprintf(stderr, "jap-install: path too long under %s\n", source);
            result = -1;
            copy_errors++;
        } else if (!path_is_target_or_inside(child_source)) {
            if (copy_entry(child_source, child_destination, depth + 1) != 0) {
                result = -1;
                copy_errors++;
            }
        } else {
            skipped_entries++;
        }
        free(names[i]);
    }
    free(names);
    chmod(destination, source_stat->st_mode & 07777);
    chown(destination, source_stat->st_uid, source_stat->st_gid);
    return result;
}
static int copy_entry(const char *source, const char *destination, int depth) {
    struct stat source_stat;
    if (lstat(source, &source_stat) != 0) {
        fprintf(stderr, "jap-install: stat %s: %s\n", source, strerror(errno));
        return -1;
    }
    if (S_ISDIR(source_stat.st_mode)) {
        return copy_directory(source, destination, &source_stat, depth);
    }
    if (S_ISREG(source_stat.st_mode)) {
        return copy_regular_file(source, destination, &source_stat);
    }
    if (S_ISLNK(source_stat.st_mode)) {
        char target[512];
        ssize_t length = readlink(source, target, sizeof(target) - 1);
        if (length < 0) return -1;
        target[length] = 0;
        struct stat destination_stat;
        if (lstat(destination, &destination_stat) == 0) {
            if (S_ISDIR(destination_stat.st_mode)) rmdir(destination);
            else unlink(destination);
        }
        if (symlink(target, destination) != 0) {
            fprintf(stderr, "jap-install: symlink %s: %s\n", destination, strerror(errno));
            return -1;
        }
        copied_files++;
        return 0;
    }
    skipped_entries++;
    return 0;
}
static int ensure_directory(const char *path, mode_t mode) {
    if (mkdir(path, mode) != 0 && errno != EEXIST) return -1;
    chmod(path, mode);
    chown(path, 0, 0);
    return 0;
}
static int verify_file(const char *relative_path) {
    char source[1024];
    char destination[1024];
    join_path(source, sizeof(source), "/", relative_path);
    join_path(destination, sizeof(destination), target_root, relative_path);
    struct stat source_stat;
    struct stat destination_stat;
    if (stat(source, &source_stat) != 0 || stat(destination, &destination_stat) != 0 ||
        source_stat.st_size != destination_stat.st_size) {
        fprintf(stderr, "jap-install: verification failed for %s\n", relative_path);
        return -1;
    }
    return 0;
}
static int verify_image(const char *base_path) {
    const char *extensions[] = { "png", "jpg" };
    for (size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++) {
        char relative_path[1024];
        char source[1024];
        char destination[1024];
        snprintf(relative_path, sizeof(relative_path), "%s.%s", base_path, extensions[i]);
        join_path(source, sizeof(source), "/", relative_path);
        join_path(destination, sizeof(destination), target_root, relative_path);
        struct stat source_stat;
        struct stat destination_stat;
        if (stat(source, &source_stat) == 0 && stat(destination, &destination_stat) == 0 &&
            source_stat.st_size == destination_stat.st_size) return 0;
    }
    fprintf(stderr, "jap-install: verification failed for %s.png or %s.jpg\n", base_path, base_path);
    return -1;
}
static int write_rc_file(const char *path, const char *device) {
    char lines[128][512];
    int line_count = 0;
    FILE *file = fopen(path, "r");
    if (file) {
        char line[512];
        while (line_count < 128 && fgets(line, sizeof(line), file)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!line[0]) continue;
            if (strncmp(line, "switch-root ", 12) == 0) continue;
            if (strncmp(line, "udhcp ", 6) == 0 || strcmp(line, "udhcp") == 0) continue;
            if (strncmp(line, "udhcpc ", 7) == 0 || strcmp(line, "udhcpc") == 0) continue;
            strncpy(lines[line_count], line, sizeof(lines[line_count]) - 1);
            lines[line_count][sizeof(lines[line_count]) - 1] = 0;
            line_count++;
        }
        fclose(file);
    }
    file = fopen(path, "w");
    if (!file) {
        fprintf(stderr, "jap-install: write %s: %s\n", path, strerror(errno));
        return -1;
    }
    fprintf(file, "switch-root %s %s\n", device, target_root);
    fprintf(file, "udhcp eth0\n");
    int have_service_line = 0;
    for (int i = 0; i < line_count; i++) {
        fprintf(file, "%s\n", lines[i]);
        have_service_line = 1;
    }
    if (!have_service_line) {
        fprintf(file, "echo JapOS services started\n");
        fprintf(file, "true\n");
    }
    fclose(file);
    chmod(path, 0644);
    chown(path, 0, 0);
    return 0;
}
static int write_install_marker(const char *device) {
    char path[1024];
    join_path(path, sizeof(path), target_root, "etc/japos-installed");
    FILE *file = fopen(path, "w");
    if (!file) return -1;
    fprintf(file, "root_device=%s\n", device);
    fprintf(file, "root_target=%s\n", target_root);
    fprintf(file, "installed_from=initrd-tar\n");
    fclose(file);
    chmod(path, 0644);
    chown(path, 0, 0);
    return 0;
}
int main(int argc, char **argv) {
    const char *device = NULL;
    int switch_now = 0;
    int force = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--switch") == 0) switch_now = 1;
        else if (strcmp(argv[i], "--force") == 0) force = 1;
        else if (strcmp(argv[i], "--device") == 0 && i + 1 < argc) device = argv[++i];
        else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) target_root = argv[++i];
        else if (strncmp(argv[i], "--device=", 9) == 0) device = argv[i] + 9;
        else if (strncmp(argv[i], "--target=", 9) == 0) target_root = argv[i] + 9;
        else if (argv[i][0] != '-') device = argv[i];
        else {
            fprintf(stderr, "usage: jap-install [--device /dev/sda] [--target /mnt] [--switch] [--force]\n");
            return 1;
        }
    }
    if (geteuid() != 0) {
        fprintf(stderr, "jap-install: must be run as root\n");
        return 1;
    }
    if (strcmp(target_root, "/") == 0) {
        fprintf(stderr, "jap-install: target cannot be /\n");
        return 1;
    }
    char root_source[128] = "";
    mount_source_for("/", root_source, sizeof(root_source));
    struct stat marker_stat;
    if (!force && stat("/etc/japos-installed", &marker_stat) == 0 &&
        root_source[0] && strcmp(root_source, "initrd") != 0) {
        fprintf(stderr, "jap-install: JapOS is already running from %s; use --force to reinstall\n",
                root_source);
        return 1;
    }
    struct stat target_stat;
    if (stat(target_root, &target_stat) != 0) {
        if (mkdir(target_root, 0755) != 0) {
            fprintf(stderr, "jap-install: mkdir %s: %s\n", target_root, strerror(errno));
            return 1;
        }
    } else if (!S_ISDIR(target_stat.st_mode)) {
        fprintf(stderr, "jap-install: %s is not a directory\n", target_root);
        return 1;
    }
    char mounted_source[128] = "";
    int already_mounted = mount_source_for(target_root, mounted_source, sizeof(mounted_source));
    char selected_device[128] = "";
    if (already_mounted) {
        strncpy(selected_device, mounted_source, sizeof(selected_device) - 1);
        if (device && strcmp(device, selected_device) != 0) {
            fprintf(stderr, "jap-install: %s is already mounted from %s\n",
                    target_root, selected_device);
            return 1;
        }
    } else {
        const char *candidates[] = { "/dev/sda", "/dev/hda", "/dev/sdb", "/dev/hdb" };
        if (device) {
            if (mount(device, target_root, "ext2", 0, NULL) != 0) {
                fprintf(stderr, "jap-install: mount %s on %s: %s\n",
                        device, target_root, strerror(errno));
                return 1;
            }
            strncpy(selected_device, device, sizeof(selected_device) - 1);
        } else {
            for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
                struct stat device_stat;
                if (stat(candidates[i], &device_stat) != 0) continue;
                if (mount(candidates[i], target_root, "ext2", 0, NULL) == 0) {
                    strncpy(selected_device, candidates[i], sizeof(selected_device) - 1);
                    break;
                }
            }
            if (!selected_device[0]) {
                fprintf(stderr, "jap-install: no ext2 disk found; attach a disk or pass --device\n");
                return 1;
            }
        }
    }
    printf("jap-install: installing JapOS from initrd tar root to %s (%s)\n",
           target_root, selected_device);
    struct stat root_stat;
    if (stat("/", &root_stat) != 0) return 1;
    if (copy_directory("/", target_root, &root_stat, 0) != 0) {
        fprintf(stderr, "jap-install: installation copy failed\n");
        return 1;
    }
    char path[1024];
    join_path(path, sizeof(path), target_root, "proc");
    ensure_directory(path, 0755);
    join_path(path, sizeof(path), target_root, "dev");
    ensure_directory(path, 0755);
    join_path(path, sizeof(path), target_root, "tmp");
    ensure_directory(path, 01777);
    join_path(path, sizeof(path), target_root, "mnt");
    ensure_directory(path, 0755);
    const char *required[] = {
        "bin/init", "bin/shell", "bin/sh", "bin/jap-install", "bin/switch-root",
        "bin/udhcp", "bin/ping", "bin/wget", "bin/nc", "etc/passwd", "etc/rc",
        "etc/ssl/certs/ca-certificates.crt", "bin/cc", "bin/chibicc", "bin/as",
        "bin/ld", "usr/lib/crt0.o", "usr/lib/libc.a", "usr/include/stdio.h",
        "bin/include/stdarg.h", "bin/ui", "bin/guidemo", "usr/lib/libgui.a",
        "usr/include/gui.h", "usr/include/sys/fb.h", "etc/ui.conf",
        "usr/share/applications/files.desktop",
        "usr/apps/files", "usr/apps/notes", "usr/apps/term",
        "usr/apps/tasks", "usr/apps/image_viewer", "usr/apps/snake",
        "usr/apps/tetris", "usr/apps/pong", "bin/pkg", "etc/pkg.conf", "bin/passwd",
        "bin/gpuinfo", "bin/gputest", "bin/guibench", "usr/include/sys/gpu.h",
        "bin/gldemo", "usr/lib/libTinyGL.a", "usr/include/GL/gl.h",
        "usr/include/tgl_japos.h", "bin/modctl", "usr/lib/libjmod.a",
        "usr/include/sys/jmod.h", "lib/modules/pci-core.jmod",
        "lib/modules/rtl8139.jmod", "lib/modules/modules.index"
    };
    for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
        if (verify_file(required[i]) != 0) return 1;
    }
    if (verify_image("usr/share/icons/files") != 0) return 1;
    if (verify_image("usr/share/icons/start") != 0) return 1;
    if (verify_image("usr/share/wallpapers/default") != 0) return 1;
    if (write_install_marker(selected_device) != 0) {
        fprintf(stderr, "jap-install: cannot write install marker\n");
        return 1;
    }
    char installed_rc[1024];
    join_path(installed_rc, sizeof(installed_rc), target_root, "etc/rc");
    if (write_rc_file(installed_rc, selected_device) != 0) return 1;
    if (write_rc_file("/etc/rc", selected_device) != 0) return 1;
    sync();
    printf("jap-install: copied %lld files, %lld directories, %lld bytes to %s (%lld runtime entries skipped)\n",
           copied_files, copied_dirs, copied_bytes, target_root, skipped_entries);
    printf("jap-install: edited %s and /etc/rc for switch-root %s %s\n",
           installed_rc, selected_device, target_root);
    printf("jap-install: reboot to boot from %s; network will be configured by udhcp in rc\n",
           selected_device);
    if (switch_now) {
        printf("jap-install: switching root now\n");
        fflush(stdout);
        char *switch_argv[] = { "switch-root", selected_device, (char *)target_root,
                                "/bin/init", NULL };
        execve("/bin/switch-root", switch_argv, environ);
        fprintf(stderr, "jap-install: exec switch-root: %s\n", strerror(errno));
        return 1;
    }
    return copy_errors ? 1 : 0;
}
