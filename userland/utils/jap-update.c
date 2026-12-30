#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sha256.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define JAP_UPDATE_VERSION "1.0"
#define MAX_PACKAGES 512
#define MAX_SNAPSHOT_FILES 8192
#define MAX_FILE_SIZE (256LL * 1024 * 1024)

struct package {
    char name[64];
    char version[64];
};

struct upgrade {
    char name[64];
    char from[64];
    char to[64];
};

struct snap_file {
    char *path;
    int absent;
    int mode;
    long long size;
    char sha256[65];
};

struct snapshot {
    char id[64];
    char dir[1024];
    long created;
    char reason[64];
    struct package packages[MAX_PACKAGES];
    size_t package_count;
    struct snap_file *files;
    size_t count;
    size_t capacity;
};

static char root_prefix[1024];
static int test_root;
static char state_dir[1024];
static char pkg_bin[1024];
static char installed_dir[1024];
static char index_path[1024];

static void *xmalloc(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) {
        fprintf(stderr, "jap-update: out of memory\n");
        exit(1);
    }
    return p;
}

static void *xrealloc(void *ptr, size_t size) {
    void *p = realloc(ptr, size ? size : 1);
    if (!p) {
        fprintf(stderr, "jap-update: out of memory\n");
        exit(1);
    }
    return p;
}

static char *xstrdup(const char *text) {
    size_t length = strlen(text) + 1;
    char *copy = xmalloc(length);
    memcpy(copy, text, length);
    return copy;
}

static int path_join(char *out, size_t cap, const char *a, const char *b) {
    size_t alen = strlen(a);
    int slash = alen > 0 && a[alen - 1] != '/' && b[0] != '/';
    int written = snprintf(out, cap, "%s%s%s", a, slash ? "/" : "", b);
    return written >= 0 && (size_t)written < cap ? 0 : -1;
}

static int normalize_absolute(const char *path, char *out, size_t cap) {
    char absolute[2048];
    if (path[0] == '/') {
        if (snprintf(absolute, sizeof(absolute), "%s", path) >=
            (int)sizeof(absolute))
            return -1;
    } else {
        char cwd[1024];
        if (!getcwd(cwd, sizeof(cwd))) return -1;
        if (path_join(absolute, sizeof(absolute), cwd, path) != 0) return -1;
    }
    char *parts[256];
    size_t count = 0;
    char work[2048];
    snprintf(work, sizeof(work), "%s", absolute);
    char *save = NULL;
    char *token = strtok_r(work, "/", &save);
    while (token) {
        if (strcmp(token, ".") == 0) {
        } else if (strcmp(token, "..") == 0) {
            if (count) count--;
        } else {
            if (count >= 256) return -1;
            parts[count++] = token;
        }
        token = strtok_r(NULL, "/", &save);
    }
    if (cap < 2) return -1;
    out[0] = '/';
    out[1] = 0;
    size_t used = 1;
    for (size_t i = 0; i < count; i++) {
        size_t length = strlen(parts[i]);
        if (used + length + 2 > cap) return -1;
        if (used > 1) out[used++] = '/';
        memcpy(out + used, parts[i], length);
        used += length;
        out[used] = 0;
    }
    return 0;
}

static void rooted(char *out, size_t cap, const char *system_path) {
    char raw[2048];
    snprintf(raw, sizeof(raw), "%s%s", root_prefix, system_path);
    normalize_absolute(raw, out, cap);
}

static int mkdir_p(const char *path, int mode) {
    char buffer[1024];
    if (strlen(path) >= sizeof(buffer)) return -1;
    strcpy(buffer, path);
    for (char *p = buffer + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(buffer, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(buffer, mode) != 0 && errno != EEXIST) return -1;
    struct stat st;
    if (lstat(buffer, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
    return 0;
}

static int mkdir_parent(const char *path) {
    char buffer[1024];
    if (strlen(path) >= sizeof(buffer)) return -1;
    strcpy(buffer, path);
    char *slash = strrchr(buffer, '/');
    if (!slash || slash == buffer) return 0;
    *slash = 0;
    return mkdir_p(buffer, 0755);
}

static void remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *dir = opendir(path);
    if (dir) {
        struct dirent *item;
        while ((item = readdir(dir)) != NULL) {
            if (strcmp(item->d_name, ".") == 0 ||
                strcmp(item->d_name, "..") == 0)
                continue;
            char child[1024];
            if (path_join(child, sizeof(child), path, item->d_name) == 0)
                remove_tree(child);
        }
        closedir(dir);
    }
    rmdir(path);
}

static int sha256_file(const char *path, char out[65], long long *size_out) {
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    unsigned char buffer[8192];
    size_t count;
    long long total = 0;
    while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0) {
        sha256_update(&ctx, buffer, count);
        total += (long long)count;
    }
    int failed = ferror(file);
    fclose(file);
    if (failed) return -1;
    unsigned char digest[32];
    sha256_final(&ctx, digest);
    sha256_hex(digest, out);
    if (size_out) *size_out = total;
    return 0;
}

static int copy_file_atomic(const char *source, const char *dest, int mode,
                            const char *expected_sha256) {
    if (mkdir_parent(dest) != 0) return -1;
    char buffer[1024];
    if (strlen(dest) >= sizeof(buffer)) return -1;
    strcpy(buffer, dest);
    int bad = 0;
    for (char *p = buffer + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            struct stat st;
            if (lstat(buffer, &st) == 0 && S_ISLNK(st.st_mode)) bad = 1;
            *p = '/';
        }
    }
    if (bad) {
        errno = ELOOP;
        return -1;
    }
    FILE *in = fopen(source, "rb");
    if (!in) return -1;
    char temp[1024];
    if (snprintf(temp, sizeof(temp), "%s.jap-update-tmp-%ld", dest,
                 (long)getpid()) >= (int)sizeof(temp)) {
        fclose(in);
        return -1;
    }
    unlink(temp);
    int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        fclose(in);
        return -1;
    }
    FILE *out = fdopen(fd, "wb");
    if (!out) {
        close(fd);
        unlink(temp);
        fclose(in);
        return -1;
    }
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    unsigned char data[8192];
    size_t count;
    int ok = 1;
    while ((count = fread(data, 1, sizeof(data), in)) > 0) {
        if (fwrite(data, 1, count, out) != count) {
            ok = 0;
            break;
        }
        sha256_update(&ctx, data, count);
    }
    if (ferror(in)) ok = 0;
    fclose(in);
    if (fflush(out) != 0) ok = 0;
    if (ok && fsync(fileno(out)) != 0 && errno != EINVAL) ok = 0;
    if (fclose(out) != 0) ok = 0;
    unsigned char digest[32];
    char hex[65];
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex);
    if (expected_sha256 && strcmp(hex, expected_sha256) != 0) ok = 0;
    if (!ok || chmod(temp, mode) != 0 || rename(temp, dest) != 0) {
        unlink(temp);
        return -1;
    }
    return 0;
}

static void trim(char *text) {
    size_t start = 0;
    while (text[start] == ' ' || text[start] == '\t') start++;
    if (start) memmove(text, text + start, strlen(text + start) + 1);
    size_t length = strlen(text);
    while (length && (text[length - 1] == ' ' || text[length - 1] == '\t' ||
                      text[length - 1] == '\r' || text[length - 1] == '\n'))
        text[--length] = 0;
}

static int version_compare(const char *a, const char *b) {
    while (*a || *b) {
        long av = 0, bv = 0;
        int a_digit = isdigit((unsigned char)*a);
        int b_digit = isdigit((unsigned char)*b);
        if (a_digit && b_digit) {
            while (isdigit((unsigned char)*a)) av = av * 10 + (*a++ - '0');
            while (isdigit((unsigned char)*b)) bv = bv * 10 + (*b++ - '0');
            if (av != bv) return av < bv ? -1 : 1;
            continue;
        }
        if (*a != *b) return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
        if (*a) a++;
        if (*b) b++;
    }
    return 0;
}

static void resolve_paths(void) {
    const char *env_root = getenv("JAPOS_ROOT");
    root_prefix[0] = 0;
    test_root = 0;
    if (env_root && env_root[0] && strcmp(env_root, "/") != 0) {
        if (normalize_absolute(env_root, root_prefix,
                               sizeof(root_prefix)) == 0)
            test_root = 1;
    }
    const char *env_state = getenv("JAP_UPDATE_STATE");
    if (env_state && env_state[0])
        normalize_absolute(env_state, state_dir, sizeof(state_dir));
    else
        rooted(state_dir, sizeof(state_dir), "/var/lib/jap-update");
    const char *env_pkg = getenv("JAP_UPDATE_PKG");
    if (env_pkg && env_pkg[0])
        normalize_absolute(env_pkg, pkg_bin, sizeof(pkg_bin));
    else
        rooted(pkg_bin, sizeof(pkg_bin), "/bin/pkg");
    rooted(installed_dir, sizeof(installed_dir), "/var/lib/pkg/installed");
    rooted(index_path, sizeof(index_path), "/var/lib/pkg/index.txt");
}

static int require_privilege(const char *action) {
    if (!test_root && geteuid() != 0) {
        fprintf(stderr, "jap-update: %s must run as root\n", action);
        return -1;
    }
    if (mkdir_p(state_dir, 0700) != 0) {
        fprintf(stderr, "jap-update: cannot create %s: %s\n", state_dir,
                strerror(errno));
        return -1;
    }
    char snapshots[1024];
    path_join(snapshots, sizeof(snapshots), state_dir, "snapshots");
    if (mkdir_p(snapshots, 0700) != 0) {
        fprintf(stderr, "jap-update: cannot create %s: %s\n", snapshots,
                strerror(errno));
        return -1;
    }
    return 0;
}

static void history_append(const char *action, const char *result,
                           const char *snapshot, const char *detail) {
    char path[1024];
    path_join(path, sizeof(path), state_dir, "history.txt");
    FILE *file = fopen(path, "a");
    if (!file) return;
    fprintf(file, "time=%ld action=%s result=%s snapshot=%s detail=%s\n",
            (long)time(NULL), action, result, snapshot ? snapshot : "-",
            detail ? detail : "-");
    fclose(file);
}

static int run_pkg(const char *command) {
    printf("Running %s %s\n", pkg_bin, command);
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "jap-update: fork: %s\n", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        char *argv[3];
        argv[0] = pkg_bin;
        argv[1] = (char *)command;
        argv[2] = NULL;
        execv(pkg_bin, argv);
        fprintf(stderr, "jap-update: cannot exec %s: %s\n", pkg_bin,
                strerror(errno));
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    fprintf(stderr, "jap-update: pkg %s was stopped by signal %d\n", command,
            WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    return -1;
}

static int list_installed(struct package *packages, size_t *count_out) {
    *count_out = 0;
    DIR *dir = opendir(installed_dir);
    if (!dir) return 0;
    struct dirent *item;
    while ((item = readdir(dir)) != NULL) {
        size_t length = strlen(item->d_name);
        if (length <= 3 || strcmp(item->d_name + length - 3, ".db") != 0)
            continue;
        if (*count_out >= MAX_PACKAGES) break;
        char path[1024];
        path_join(path, sizeof(path), installed_dir, item->d_name);
        FILE *file = fopen(path, "r");
        if (!file) continue;
        struct package *pkg = &packages[*count_out];
        memset(pkg, 0, sizeof(*pkg));
        memcpy(pkg->name, item->d_name, length - 3);
        pkg->name[length - 3] = 0;
        char line[4096];
        while (fgets(line, sizeof(line), file)) {
            trim(line);
            if (strncmp(line, "name=", 5) == 0)
                snprintf(pkg->name, sizeof(pkg->name), "%s", line + 5);
            else if (strncmp(line, "version=", 8) == 0)
                snprintf(pkg->version, sizeof(pkg->version), "%s", line + 8);
        }
        fclose(file);
        if (pkg->name[0] && pkg->version[0]) (*count_out)++;
    }
    closedir(dir);
    for (size_t i = 0; i < *count_out; i++) {
        for (size_t j = i + 1; j < *count_out; j++) {
            if (strcmp(packages[i].name, packages[j].name) > 0) {
                struct package temp = packages[i];
                packages[i] = packages[j];
                packages[j] = temp;
            }
        }
    }
    return 0;
}

static int find_upgrades(struct upgrade *upgrades, size_t *count_out,
                         int *index_missing) {
    *count_out = 0;
    *index_missing = 0;
    static struct package installed[MAX_PACKAGES];
    size_t installed_count = 0;
    list_installed(installed, &installed_count);
    FILE *file = fopen(index_path, "r");
    if (!file) {
        *index_missing = 1;
        return -1;
    }
    static struct package available[MAX_PACKAGES];
    size_t available_count = 0;
    char line[4096];
    while (fgets(line, sizeof(line), file)) {
        trim(line);
        if (!line[0] || line[0] == '#') continue;
        char *fields[7];
        int field_count = 0;
        fields[field_count++] = line;
        for (char *p = line; *p && field_count < 7; p++) {
            if (*p == '|') {
                *p = 0;
                fields[field_count++] = p + 1;
            }
        }
        if (field_count != 7) continue;
        for (int i = 0; i < 7; i++) trim(fields[i]);
        int found = -1;
        for (size_t i = 0; i < available_count; i++)
            if (strcmp(available[i].name, fields[0]) == 0) found = (int)i;
        if (found < 0) {
            if (available_count >= MAX_PACKAGES) continue;
            found = (int)available_count++;
            snprintf(available[found].name, sizeof(available[found].name),
                     "%s", fields[0]);
            snprintf(available[found].version,
                     sizeof(available[found].version), "%s", fields[1]);
        } else if (version_compare(fields[1], available[found].version) > 0) {
            snprintf(available[found].version,
                     sizeof(available[found].version), "%s", fields[1]);
        }
    }
    fclose(file);
    for (size_t i = 0; i < installed_count; i++) {
        for (size_t j = 0; j < available_count; j++) {
            if (strcmp(installed[i].name, available[j].name) != 0) continue;
            if (version_compare(available[j].version,
                                installed[i].version) > 0 &&
                *count_out < MAX_PACKAGES) {
                struct upgrade *upgrade = &upgrades[*count_out];
                snprintf(upgrade->name, sizeof(upgrade->name), "%s",
                         installed[i].name);
                snprintf(upgrade->from, sizeof(upgrade->from), "%s",
                         installed[i].version);
                snprintf(upgrade->to, sizeof(upgrade->to), "%s",
                         available[j].version);
                (*count_out)++;
            }
        }
    }
    return 0;
}

static void snapshot_init(struct snapshot *snap) {
    memset(snap, 0, sizeof(*snap));
}

static void snapshot_free(struct snapshot *snap) {
    for (size_t i = 0; i < snap->count; i++) free(snap->files[i].path);
    free(snap->files);
    snapshot_init(snap);
}

static int snapshot_add_path(struct snapshot *snap, const char *system_path) {
    for (size_t i = 0; i < snap->count; i++)
        if (strcmp(snap->files[i].path, system_path) == 0) return 0;
    if (snap->count >= MAX_SNAPSHOT_FILES) return -1;
    if (snap->count == snap->capacity) {
        snap->capacity = snap->capacity ? snap->capacity * 2 : 64;
        snap->files = xrealloc(snap->files,
                               snap->capacity * sizeof(*snap->files));
    }
    struct snap_file *file = &snap->files[snap->count++];
    memset(file, 0, sizeof(*file));
    file->path = xstrdup(system_path);
    strcpy(file->sha256, "-");
    return 0;
}

static int snap_file_compare(const void *a, const void *b) {
    const struct snap_file *fa = a;
    const struct snap_file *fb = b;
    return strcmp(fa->path, fb->path);
}

static const char *system_config_files[] = {
    "/etc/japos.conf", "/etc/ui.conf", "/etc/pkg.conf", "/etc/hostname",
    "/etc/japos-packages.txt", NULL
};

static int safe_system_path(const char *path) {
    if (path[0] != '/' || strchr(path, '\n') || strchr(path, '\t'))
        return 0;
    if (strstr(path, "/../") || strstr(path, "/./")) return 0;
    size_t length = strlen(path);
    if (length >= 3 && strcmp(path + length - 3, "/..") == 0) return 0;
    return 1;
}

static int collect_current_paths(struct snapshot *snap) {
    for (int i = 0; system_config_files[i]; i++) {
        if (snapshot_add_path(snap, system_config_files[i]) != 0) return -1;
    }
    if (snapshot_add_path(snap, "/var/lib/pkg/index.txt") != 0) return -1;
    DIR *dir = opendir(installed_dir);
    if (dir) {
        struct dirent *item;
        while ((item = readdir(dir)) != NULL) {
            size_t length = strlen(item->d_name);
            if (length <= 3 || strcmp(item->d_name + length - 3, ".db") != 0)
                continue;
            char system_path[1024];
            snprintf(system_path, sizeof(system_path),
                     "/var/lib/pkg/installed/%s", item->d_name);
            if (snapshot_add_path(snap, system_path) != 0) {
                closedir(dir);
                return -1;
            }
            char db_path[1024];
            path_join(db_path, sizeof(db_path), installed_dir, item->d_name);
            FILE *file = fopen(db_path, "r");
            if (!file) continue;
            char line[4096];
            while (fgets(line, sizeof(line), file)) {
                trim(line);
                const char *value = NULL;
                if (strncmp(line, "file=", 5) == 0) value = line + 5;
                else if (strncmp(line, "config=", 7) == 0) value = line + 7;
                if (!value) continue;
                char owned[1024];
                snprintf(owned, sizeof(owned), "%s", value);
                char *space = strrchr(owned, ' ');
                if (space && strlen(space + 1) == 64) *space = 0;
                trim(owned);
                if (!safe_system_path(owned)) {
                    fprintf(stderr, "jap-update: ignoring unsafe package "
                                    "path %s\n", owned);
                    continue;
                }
                if (snapshot_add_path(snap, owned) != 0) {
                    fclose(file);
                    closedir(dir);
                    return -1;
                }
            }
            fclose(file);
        }
        closedir(dir);
    }
    qsort(snap->files, snap->count, sizeof(*snap->files), snap_file_compare);
    return 0;
}

static void make_snapshot_id(char *out, size_t cap) {
    time_t now = time(NULL);
    struct tm tm_value;
    struct tm *tm_ptr = localtime_r(&now, &tm_value);
    char stamp[32] = "snapshot";
    if (tm_ptr) strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", tm_ptr);
    char snapshots[1024];
    path_join(snapshots, sizeof(snapshots), state_dir, "snapshots");
    snprintf(out, cap, "%s", stamp);
    for (int suffix = 2;; suffix++) {
        char dir[1024];
        path_join(dir, sizeof(dir), snapshots, out);
        struct stat st;
        if (lstat(dir, &st) != 0) break;
        snprintf(out, cap, "%s-%d", stamp, suffix);
    }
}

static int create_snapshot(const char *reason, struct snapshot *snap) {
    snapshot_init(snap);
    make_snapshot_id(snap->id, sizeof(snap->id));
    snap->created = (long)time(NULL);
    snprintf(snap->reason, sizeof(snap->reason), "%s", reason);
    list_installed(snap->packages, &snap->package_count);
    if (collect_current_paths(snap) != 0) {
        fprintf(stderr, "jap-update: too many system files to snapshot\n");
        snapshot_free(snap);
        return -1;
    }
    char snapshots[1024];
    path_join(snapshots, sizeof(snapshots), state_dir, "snapshots");
    char temp_dir[1024];
    snprintf(temp_dir, sizeof(temp_dir), "%s/.tmp-%s-%ld", snapshots,
             snap->id, (long)getpid());
    remove_tree(temp_dir);
    if (mkdir_p(temp_dir, 0700) != 0) {
        fprintf(stderr, "jap-update: cannot create %s: %s\n", temp_dir,
                strerror(errno));
        snapshot_free(snap);
        return -1;
    }
    int ok = 1;
    for (size_t i = 0; ok && i < snap->count; i++) {
        struct snap_file *file = &snap->files[i];
        char source[1024];
        rooted(source, sizeof(source), file->path);
        struct stat st;
        if (lstat(source, &st) != 0) {
            file->absent = 1;
            continue;
        }
        if (!S_ISREG(st.st_mode)) {
            fprintf(stderr, "jap-update: %s is not a regular file, cannot "
                            "snapshot it\n", source);
            ok = 0;
            break;
        }
        if ((long long)st.st_size > MAX_FILE_SIZE) {
            fprintf(stderr, "jap-update: %s is too large to snapshot\n",
                    source);
            ok = 0;
            break;
        }
        file->mode = (int)(st.st_mode & 07777);
        file->size = (long long)st.st_size;
        long long hashed = 0;
        if (sha256_file(source, file->sha256, &hashed) != 0 ||
            hashed != file->size) {
            fprintf(stderr, "jap-update: cannot read %s: %s\n", source,
                    strerror(errno));
            ok = 0;
            break;
        }
        char stored[1024];
        char stored_rel[1024];
        snprintf(stored_rel, sizeof(stored_rel), "files%s", file->path);
        path_join(stored, sizeof(stored), temp_dir, stored_rel);
        if (copy_file_atomic(source, stored, 0600, file->sha256) != 0) {
            fprintf(stderr, "jap-update: cannot copy %s into snapshot: %s\n",
                    source, strerror(errno));
            ok = 0;
            break;
        }
    }
    if (ok) {
        char manifest_temp[1024];
        char manifest_path[1024];
        path_join(manifest_temp, sizeof(manifest_temp), temp_dir,
                  "snapshot.txt.tmp");
        path_join(manifest_path, sizeof(manifest_path), temp_dir,
                  "snapshot.txt");
        FILE *out = fopen(manifest_temp, "w");
        if (!out) ok = 0;
        else {
            fprintf(out, "format=japos-snapshot-1\nid=%s\ncreated=%ld\n"
                         "reason=%s\n",
                    snap->id, snap->created, snap->reason);
            for (size_t i = 0; i < snap->package_count; i++)
                fprintf(out, "package=%s %s\n", snap->packages[i].name,
                        snap->packages[i].version);
            for (size_t i = 0; i < snap->count; i++) {
                struct snap_file *file = &snap->files[i];
                if (file->absent)
                    fprintf(out, "absent path=%s\n", file->path);
                else
                    fprintf(out, "file mode=%04o size=%lld sha256=%s "
                                 "path=%s\n",
                            file->mode, file->size, file->sha256, file->path);
            }
            if (fclose(out) != 0) ok = 0;
            else if (rename(manifest_temp, manifest_path) != 0) ok = 0;
        }
    }
    char final_dir[1024];
    path_join(final_dir, sizeof(final_dir), snapshots, snap->id);
    if (!ok || rename(temp_dir, final_dir) != 0) {
        fprintf(stderr, "jap-update: snapshot failed, nothing was changed\n");
        remove_tree(temp_dir);
        snapshot_free(snap);
        return -1;
    }
    snprintf(snap->dir, sizeof(snap->dir), "%s", final_dir);
    sync();
    printf("Snapshot %s created (%zu packages, %zu system files)\n", snap->id,
           snap->package_count, snap->count);
    printf("snapshot=%s dir=%s packages=%zu files=%zu\n", snap->id, snap->dir,
           snap->package_count, snap->count);
    return 0;
}

static int load_snapshot(const char *id, struct snapshot *snap) {
    snapshot_init(snap);
    char snapshots[1024];
    path_join(snapshots, sizeof(snapshots), state_dir, "snapshots");
    snprintf(snap->id, sizeof(snap->id), "%s", id);
    path_join(snap->dir, sizeof(snap->dir), snapshots, id);
    char manifest_path[1024];
    path_join(manifest_path, sizeof(manifest_path), snap->dir, "snapshot.txt");
    FILE *file = fopen(manifest_path, "r");
    if (!file) return -1;
    int have_format = 0;
    char line[4096];
    while (fgets(line, sizeof(line), file)) {
        trim(line);
        if (strcmp(line, "format=japos-snapshot-1") == 0) have_format = 1;
        else if (strncmp(line, "created=", 8) == 0)
            snap->created = strtol(line + 8, NULL, 10);
        else if (strncmp(line, "reason=", 7) == 0)
            snprintf(snap->reason, sizeof(snap->reason), "%s", line + 7);
        else if (strncmp(line, "package=", 8) == 0) {
            if (snap->package_count < MAX_PACKAGES) {
                struct package *pkg = &snap->packages[snap->package_count];
                if (sscanf(line + 8, "%63s %63s", pkg->name,
                           pkg->version) == 2)
                    snap->package_count++;
            }
        } else if (strncmp(line, "absent path=", 12) == 0) {
            if (!safe_system_path(line + 12) ||
                snapshot_add_path(snap, line + 12) != 0) {
                fclose(file);
                snapshot_free(snap);
                return -1;
            }
            snap->files[snap->count - 1].absent = 1;
        } else if (strncmp(line, "file ", 5) == 0) {
            unsigned int mode = 0;
            long long size = 0;
            char sha[65];
            int consumed = 0;
            if (sscanf(line, "file mode=%o size=%lld sha256=%64s %n", &mode,
                       &size, sha, &consumed) != 3 ||
                consumed <= 0 || strncmp(line + consumed, "path=", 5) != 0 ||
                !safe_system_path(line + consumed + 5) ||
                strlen(sha) != 64) {
                fclose(file);
                snapshot_free(snap);
                return -1;
            }
            if (snapshot_add_path(snap, line + consumed + 5) != 0) {
                fclose(file);
                snapshot_free(snap);
                return -1;
            }
            struct snap_file *entry = &snap->files[snap->count - 1];
            entry->mode = (int)(mode & 07777);
            entry->size = size;
            snprintf(entry->sha256, sizeof(entry->sha256), "%s", sha);
        } else if (strncmp(line, "id=", 3) == 0) {
        } else if (line[0]) {
            fclose(file);
            snapshot_free(snap);
            return -1;
        }
    }
    fclose(file);
    if (!have_format) {
        snapshot_free(snap);
        return -1;
    }
    return 0;
}

static int verify_snapshot(struct snapshot *snap, char *bad_path,
                           size_t bad_cap) {
    for (size_t i = 0; i < snap->count; i++) {
        struct snap_file *file = &snap->files[i];
        if (file->absent) continue;
        char stored_rel[1024];
        char stored[1024];
        snprintf(stored_rel, sizeof(stored_rel), "files%s", file->path);
        path_join(stored, sizeof(stored), snap->dir, stored_rel);
        char hex[65];
        long long size = 0;
        if (sha256_file(stored, hex, &size) != 0 || size != file->size ||
            strcmp(hex, file->sha256) != 0) {
            snprintf(bad_path, bad_cap, "%s", file->path);
            return -1;
        }
    }
    return 0;
}

static int list_snapshot_ids(char ids[][64], size_t max_ids) {
    char snapshots[1024];
    path_join(snapshots, sizeof(snapshots), state_dir, "snapshots");
    DIR *dir = opendir(snapshots);
    if (!dir) return 0;
    size_t count = 0;
    struct dirent *item;
    while ((item = readdir(dir)) != NULL && count < max_ids) {
        if (item->d_name[0] == '.') continue;
        char manifest[1024];
        char snap_dir[1024];
        path_join(snap_dir, sizeof(snap_dir), snapshots, item->d_name);
        path_join(manifest, sizeof(manifest), snap_dir, "snapshot.txt");
        struct stat st;
        if (stat(manifest, &st) != 0) continue;
        snprintf(ids[count], 64, "%s", item->d_name);
        count++;
    }
    closedir(dir);
    for (size_t i = 0; i < count; i++) {
        for (size_t j = i + 1; j < count; j++) {
            if (strcmp(ids[i], ids[j]) > 0) {
                char temp[64];
                strcpy(temp, ids[i]);
                strcpy(ids[i], ids[j]);
                strcpy(ids[j], temp);
            }
        }
    }
    return (int)count;
}

static int snapshot_contains(struct snapshot *snap, const char *path) {
    for (size_t i = 0; i < snap->count; i++)
        if (strcmp(snap->files[i].path, path) == 0) return 1;
    return 0;
}

static void prune_empty_parents(const char *system_path) {
    static const char *keep[] = {
        "/", "/usr", "/usr/bin", "/usr/lib", "/usr/share", "/etc", "/var",
        "/var/lib", "/var/lib/pkg", "/var/lib/pkg/installed", "/bin", NULL
    };
    char buffer[1024];
    if (strlen(system_path) >= sizeof(buffer)) return;
    strcpy(buffer, system_path);
    for (;;) {
        char *slash = strrchr(buffer, '/');
        if (!slash || slash == buffer) return;
        *slash = 0;
        int stop = 0;
        for (int i = 0; keep[i]; i++)
            if (strcmp(buffer, keep[i]) == 0) stop = 1;
        if (stop) return;
        char real[1024];
        rooted(real, sizeof(real), buffer);
        if (rmdir(real) != 0) return;
    }
}

static int is_db_or_config(const char *path) {
    if (strncmp(path, "/var/lib/pkg/", 13) == 0) return 1;
    if (strncmp(path, "/etc/", 5) == 0) return 1;
    return 0;
}

static int do_rollback(struct snapshot *snap, int yes) {
    char bad[1024] = "";
    if (verify_snapshot(snap, bad, sizeof(bad)) != 0) {
        fprintf(stderr, "jap-update: snapshot %s is corrupt (stored copy "
                        "of %s does not match its SHA-256); refusing to "
                        "roll back, nothing was changed\n",
                snap->id, bad);
        printf("result=corrupt snapshot=%s path=%s\n", snap->id, bad);
        return 1;
    }
    struct snapshot current;
    snapshot_init(&current);
    collect_current_paths(&current);
    size_t extras = 0;
    for (size_t i = 0; i < current.count; i++)
        if (!snapshot_contains(snap, current.files[i].path)) extras++;
    size_t present = 0;
    size_t absent = 0;
    for (size_t i = 0; i < snap->count; i++) {
        if (snap->files[i].absent) absent++;
        else present++;
    }
    printf("Rollback plan:\n");
    printf("  snapshot: %s (created %ld, reason %s, %zu packages)\n",
           snap->id, snap->created, snap->reason, snap->package_count);
    printf("  restore %zu system files, remove %zu files that did not "
           "exist then, remove %zu package files added since\n",
           present, absent, extras);
    fflush(stdout);
    if (!yes) {
        printf("Type ROLLBACK to continue, anything else aborts: ");
        fflush(stdout);
        char line[64];
        if (!fgets(line, sizeof(line), stdin)) {
            fprintf(stderr, "jap-update: aborted, nothing was changed\n");
            snapshot_free(&current);
            return 1;
        }
        line[strcspn(line, "\r\n")] = 0;
        if (strcmp(line, "ROLLBACK") != 0) {
            fprintf(stderr, "jap-update: aborted, nothing was changed\n");
            snapshot_free(&current);
            return 1;
        }
    }
    size_t removed = 0;
    size_t restored = 0;
    size_t failures = 0;
    for (size_t i = 0; i < current.count; i++) {
        const char *path = current.files[i].path;
        if (snapshot_contains(snap, path)) continue;
        char real[1024];
        rooted(real, sizeof(real), path);
        struct stat st;
        if (lstat(real, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            fprintf(stderr, "jap-update: %s is a directory, not removing\n",
                    real);
            failures++;
            continue;
        }
        if (unlink(real) == 0) {
            removed++;
            prune_empty_parents(path);
        } else {
            fprintf(stderr, "jap-update: cannot remove %s: %s\n", real,
                    strerror(errno));
            failures++;
        }
    }
    snapshot_free(&current);
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < snap->count; i++) {
            struct snap_file *file = &snap->files[i];
            int late = is_db_or_config(file->path);
            if ((pass == 0 && late) || (pass == 1 && !late)) continue;
            char real[1024];
            rooted(real, sizeof(real), file->path);
            if (file->absent) {
                struct stat st;
                if (lstat(real, &st) == 0 && !S_ISDIR(st.st_mode)) {
                    if (unlink(real) == 0) removed++;
                    else failures++;
                }
                continue;
            }
            char stored_rel[1024];
            char stored[1024];
            snprintf(stored_rel, sizeof(stored_rel), "files%s", file->path);
            path_join(stored, sizeof(stored), snap->dir, stored_rel);
            struct stat st;
            if (lstat(real, &st) == 0 && S_ISDIR(st.st_mode)) {
                fprintf(stderr, "jap-update: %s is a directory, cannot "
                                "restore file over it\n", real);
                failures++;
                continue;
            }
            if (copy_file_atomic(stored, real, file->mode,
                                 file->sha256) != 0) {
                fprintf(stderr, "jap-update: cannot restore %s: %s\n", real,
                        strerror(errno));
                failures++;
            } else {
                restored++;
            }
        }
    }
    for (size_t i = 0; i < snap->count; i++) {
        struct snap_file *file = &snap->files[i];
        char real[1024];
        rooted(real, sizeof(real), file->path);
        if (file->absent) {
            struct stat st;
            if (lstat(real, &st) == 0) failures++;
            continue;
        }
        char hex[65];
        if (sha256_file(real, hex, NULL) != 0 ||
            strcmp(hex, file->sha256) != 0)
            failures++;
    }
    sync();
    if (failures) {
        fprintf(stderr, "jap-update: rollback finished with %zu failures; "
                        "running rollback again is safe\n", failures);
        printf("result=failed snapshot=%s restored=%zu removed=%zu "
               "failures=%zu\n",
               snap->id, restored, removed, failures);
        history_append("rollback", "failed", snap->id, "verify-failed");
        return 1;
    }
    printf("Rolled back to snapshot %s (%zu files restored, %zu removed)\n",
           snap->id, restored, removed);
    printf("result=ok snapshot=%s restored=%zu removed=%zu\n", snap->id,
           restored, removed);
    history_append("rollback", "ok", snap->id, "-");
    return 0;
}

static void write_changes(struct snapshot *snap) {
    struct snapshot current;
    snapshot_init(&current);
    collect_current_paths(&current);
    char path[1024];
    path_join(path, sizeof(path), snap->dir, "changes.txt");
    FILE *out = fopen(path, "w");
    if (!out) {
        snapshot_free(&current);
        return;
    }
    size_t added = 0;
    size_t removed = 0;
    size_t changed = 0;
    for (size_t i = 0; i < current.count; i++) {
        const char *system_path = current.files[i].path;
        if (!snapshot_contains(snap, system_path)) {
            char real[1024];
            rooted(real, sizeof(real), system_path);
            struct stat st;
            if (lstat(real, &st) == 0) {
                fprintf(out, "added path=%s\n", system_path);
                added++;
            }
        }
    }
    for (size_t i = 0; i < snap->count; i++) {
        struct snap_file *file = &snap->files[i];
        char real[1024];
        rooted(real, sizeof(real), file->path);
        struct stat st;
        int exists = lstat(real, &st) == 0;
        if (file->absent && exists) {
            fprintf(out, "added path=%s\n", file->path);
            added++;
        } else if (!file->absent && !exists) {
            fprintf(out, "removed path=%s\n", file->path);
            removed++;
        } else if (!file->absent && exists) {
            char hex[65];
            if (sha256_file(real, hex, NULL) != 0 ||
                strcmp(hex, file->sha256) != 0) {
                fprintf(out, "changed path=%s\n", file->path);
                changed++;
            }
        }
    }
    fclose(out);
    printf("changes added=%zu removed=%zu changed=%zu file=%s\n", added,
           removed, changed, path);
    snapshot_free(&current);
}

static void usage(FILE *out) {
    fprintf(out,
        "JapOS jap-update %s - system update with snapshot and rollback\n"
        "Usage:\n"
        "  jap-update check [--no-fetch]\n"
        "  jap-update apply [--yes] [--dry-run] [--no-fetch]\n"
        "                   [--simulate-failure]\n"
        "  jap-update snapshot [--reason TEXT]\n"
        "  jap-update snapshots\n"
        "  jap-update rollback [SNAPSHOT] [--yes]\n"
        "  jap-update prune --keep N [--yes]\n"
        "  jap-update history\n"
        "  jap-update status\n"
        "  jap-update --help | --version\n"
        "\n"
        "apply runs pkg update, lists the upgrades, asks you to type\n"
        "UPDATE (unless --yes), snapshots the current system state, then\n"
        "runs pkg upgrade. A snapshot under /var/lib/jap-update/snapshots\n"
        "holds copies, with SHA-256 in snapshot.txt, of the system config\n"
        "(/etc/japos.conf, /etc/ui.conf, /etc/pkg.conf, /etc/hostname,\n"
        "/etc/japos-packages.txt), the package index, every installed\n"
        "package record and every file those packages own, plus a record\n"
        "of files that did not exist. If pkg upgrade fails, or an upgraded\n"
        "package does not reach the index version, jap-update rolls back\n"
        "to the snapshot automatically and exits 2. rollback verifies the\n"
        "snapshot hashes before touching anything, restores the saved\n"
        "files, deletes package files added since the snapshot, and\n"
        "verifies every restored file afterwards. Each file is replaced\n"
        "atomically; re-running a rollback is safe. Snapshots are kept\n"
        "until you prune them. Every action is appended to\n"
        "/var/lib/jap-update/history.txt as key=value lines.\n"
        "\n"
        "check exits 0 when up to date, 10 when upgrades are available and\n"
        "1 on error. --simulate-failure runs the real snapshot and pkg\n"
        "upgrade, then forces the post-update check to fail so the\n"
        "automatic rollback can be proven; it is refused unless\n"
        "JAPOS_ROOT points at a test root, so it can never break the\n"
        "running system.\n"
        "\n"
        "Environment:\n"
        "  JAPOS_ROOT       prefix for system paths and waives the root\n"
        "                   check; for tests and alternate roots only\n"
        "  JAP_UPDATE_PKG   pkg binary to run (default: /bin/pkg, or\n"
        "                   $JAPOS_ROOT/bin/pkg in a test root)\n"
        "  JAP_UPDATE_STATE state directory (default:\n"
        "                   /var/lib/jap-update under the root)\n",
        JAP_UPDATE_VERSION);
}

static int print_upgrades(struct upgrade *upgrades, size_t count) {
    for (size_t i = 0; i < count; i++)
        printf("upgrade name=%s from=%s to=%s\n", upgrades[i].name,
               upgrades[i].from, upgrades[i].to);
    printf("upgrades=%zu\n", count);
    return count ? 10 : 0;
}

static int command_check(int argc, char **argv) {
    int fetch = 1;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--no-fetch") == 0) fetch = 0;
        else {
            fprintf(stderr, "jap-update: unknown check option %s\n", argv[i]);
            return 1;
        }
    }
    if (fetch && (test_root || geteuid() == 0)) {
        if (require_privilege("check") != 0) return 1;
        if (run_pkg("update") != 0) {
            fprintf(stderr, "jap-update: pkg update failed\n");
            history_append("check", "failed", "-", "pkg-update-failed");
            return 1;
        }
    } else if (fetch) {
        printf("Note: not running as root, checking against the cached "
               "package index\n");
    }
    static struct upgrade upgrades[MAX_PACKAGES];
    size_t count = 0;
    int index_missing = 0;
    if (find_upgrades(upgrades, &count, &index_missing) != 0) {
        fprintf(stderr, "jap-update: no package index at %s, run pkg "
                        "update as root first\n", index_path);
        return 1;
    }
    if (count == 0) printf("All installed packages are up to date\n");
    int result = print_upgrades(upgrades, count);
    history_append("check", count ? "upgrades-available" : "up-to-date", "-",
                   "-");
    return result;
}

static int command_apply(int argc, char **argv) {
    int yes = 0;
    int dry_run = 0;
    int fetch = 1;
    int simulate_failure = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--yes") == 0) yes = 1;
        else if (strcmp(argv[i], "--dry-run") == 0) dry_run = 1;
        else if (strcmp(argv[i], "--no-fetch") == 0) fetch = 0;
        else if (strcmp(argv[i], "--simulate-failure") == 0)
            simulate_failure = 1;
        else {
            fprintf(stderr, "jap-update: unknown apply option %s\n", argv[i]);
            return 1;
        }
    }
    if (simulate_failure && !test_root) {
        fprintf(stderr, "jap-update: --simulate-failure is only allowed "
                        "with JAPOS_ROOT set to a test root\n");
        return 1;
    }
    if (!dry_run && require_privilege("apply") != 0) return 1;
    if (fetch && !dry_run) {
        if (run_pkg("update") != 0) {
            fprintf(stderr, "jap-update: pkg update failed, nothing was "
                            "changed\n");
            history_append("apply", "failed", "-", "pkg-update-failed");
            return 1;
        }
    }
    static struct upgrade upgrades[MAX_PACKAGES];
    size_t count = 0;
    int index_missing = 0;
    if (find_upgrades(upgrades, &count, &index_missing) != 0) {
        fprintf(stderr, "jap-update: no package index at %s, run pkg "
                        "update as root first\n", index_path);
        return 1;
    }
    printf("Update plan:\n");
    if (count == 0) {
        printf("  all installed packages are up to date\n");
        printf("upgrades=0\n");
        if (!dry_run)
            history_append("apply", "up-to-date", "-", "-");
        return 0;
    }
    for (size_t i = 0; i < count; i++)
        printf("  %s %s -> %s\n", upgrades[i].name, upgrades[i].from,
               upgrades[i].to);
    print_upgrades(upgrades, count);
    if (dry_run) {
        printf("Dry run: no snapshot taken, nothing was changed\n");
        return 0;
    }
    if (!yes) {
        printf("A snapshot of the current system will be taken first.\n");
        printf("Type UPDATE to continue, anything else aborts: ");
        fflush(stdout);
        char line[64];
        if (!fgets(line, sizeof(line), stdin)) {
            fprintf(stderr, "jap-update: aborted, nothing was changed\n");
            return 1;
        }
        line[strcspn(line, "\r\n")] = 0;
        if (strcmp(line, "UPDATE") != 0) {
            fprintf(stderr, "jap-update: aborted, nothing was changed\n");
            return 1;
        }
    }
    struct snapshot snap;
    if (create_snapshot("pre-update", &snap) != 0) {
        history_append("apply", "failed", "-", "snapshot-failed");
        return 1;
    }
    int pkg_result = run_pkg("upgrade");
    const char *failure = NULL;
    if (pkg_result != 0) failure = "pkg-upgrade-failed";
    if (!failure && simulate_failure) {
        fprintf(stderr, "jap-update: simulated post-update check failure\n");
        failure = "simulated-failure";
    }
    if (!failure) {
        static struct package installed[MAX_PACKAGES];
        size_t installed_count = 0;
        list_installed(installed, &installed_count);
        for (size_t i = 0; i < count && !failure; i++) {
            int reached = 0;
            for (size_t j = 0; j < installed_count; j++) {
                if (strcmp(installed[j].name, upgrades[i].name) == 0 &&
                    version_compare(installed[j].version,
                                    upgrades[i].to) >= 0)
                    reached = 1;
            }
            if (!reached) failure = "upgrade-not-applied";
        }
    }
    if (failure) {
        fprintf(stderr, "jap-update: update failed (%s), rolling back to "
                        "snapshot %s\n", failure, snap.id);
        int rollback_result = do_rollback(&snap, 1);
        history_append("apply",
                       rollback_result == 0 ? "rolled-back" : "failed",
                       snap.id, failure);
        snapshot_free(&snap);
        return rollback_result == 0 ? 2 : 3;
    }
    write_changes(&snap);
    printf("Update complete: %zu package(s) upgraded. Snapshot %s is kept "
           "for rollback.\n", count, snap.id);
    printf("result=ok snapshot=%s upgraded=%zu\n", snap.id, count);
    history_append("apply", "ok", snap.id, "-");
    snapshot_free(&snap);
    return 0;
}

static int command_snapshot(int argc, char **argv) {
    const char *reason = "manual";
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--reason") == 0 && i + 1 < argc)
            reason = argv[++i];
        else {
            fprintf(stderr, "jap-update: unknown snapshot option %s\n",
                    argv[i]);
            return 1;
        }
    }
    char clean_reason[64];
    snprintf(clean_reason, sizeof(clean_reason), "%s", reason);
    for (size_t i = 0; clean_reason[i]; i++) {
        unsigned char c = (unsigned char)clean_reason[i];
        if (!isalnum(c) && c != '-' && c != '_') clean_reason[i] = '-';
    }
    if (require_privilege("snapshot") != 0) return 1;
    struct snapshot snap;
    if (create_snapshot(clean_reason, &snap) != 0) return 1;
    history_append("snapshot", "ok", snap.id, clean_reason);
    snapshot_free(&snap);
    return 0;
}

static int command_snapshots(void) {
    static char ids[256][64];
    int count = list_snapshot_ids(ids, 256);
    for (int i = 0; i < count; i++) {
        struct snapshot snap;
        if (load_snapshot(ids[i], &snap) == 0) {
            printf("snapshot id=%s created=%ld reason=%s packages=%zu "
                   "files=%zu\n",
                   snap.id, snap.created, snap.reason, snap.package_count,
                   snap.count);
            snapshot_free(&snap);
        } else {
            printf("snapshot id=%s valid=no\n", ids[i]);
        }
    }
    printf("snapshots=%d\n", count);
    return 0;
}

static int command_rollback(int argc, char **argv) {
    const char *id = NULL;
    int yes = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--yes") == 0) yes = 1;
        else if (argv[i][0] != '-' && !id) id = argv[i];
        else {
            fprintf(stderr, "jap-update: unknown rollback option %s\n",
                    argv[i]);
            return 1;
        }
    }
    if (require_privilege("rollback") != 0) return 1;
    char chosen[64];
    if (id) {
        if (strchr(id, '/') || strstr(id, "..")) {
            fprintf(stderr, "jap-update: invalid snapshot id %s\n", id);
            return 1;
        }
        snprintf(chosen, sizeof(chosen), "%s", id);
    } else {
        static char ids[256][64];
        int count = list_snapshot_ids(ids, 256);
        if (count == 0) {
            fprintf(stderr, "jap-update: no snapshots to roll back to\n");
            return 1;
        }
        snprintf(chosen, sizeof(chosen), "%s", ids[count - 1]);
    }
    struct snapshot snap;
    if (load_snapshot(chosen, &snap) != 0) {
        fprintf(stderr, "jap-update: snapshot %s not found or invalid\n",
                chosen);
        return 1;
    }
    int result = do_rollback(&snap, yes);
    snapshot_free(&snap);
    return result;
}

static int command_prune(int argc, char **argv) {
    long keep = -1;
    int yes = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--keep") == 0 && i + 1 < argc)
            keep = strtol(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--yes") == 0) yes = 1;
        else {
            fprintf(stderr, "jap-update: unknown prune option %s\n", argv[i]);
            return 1;
        }
    }
    if (keep < 0) {
        fprintf(stderr, "jap-update: prune needs --keep N\n");
        return 1;
    }
    if (require_privilege("prune") != 0) return 1;
    static char ids[256][64];
    int count = list_snapshot_ids(ids, 256);
    long remove_count = (long)count - keep;
    if (remove_count <= 0) {
        printf("Nothing to prune: %d snapshot(s), keeping %ld\n", count,
               keep);
        printf("result=ok pruned=0 snapshots=%d\n", count);
        return 0;
    }
    printf("Prune plan: delete %ld oldest snapshot(s), keep %ld:\n",
           remove_count, keep);
    for (long i = 0; i < remove_count; i++) printf("  %s\n", ids[i]);
    if (!yes) {
        printf("Type PRUNE to continue, anything else aborts: ");
        fflush(stdout);
        char line[64];
        if (!fgets(line, sizeof(line), stdin)) return 1;
        line[strcspn(line, "\r\n")] = 0;
        if (strcmp(line, "PRUNE") != 0) {
            fprintf(stderr, "jap-update: aborted, nothing was deleted\n");
            return 1;
        }
    }
    char snapshots[1024];
    path_join(snapshots, sizeof(snapshots), state_dir, "snapshots");
    for (long i = 0; i < remove_count; i++) {
        char dir[1024];
        path_join(dir, sizeof(dir), snapshots, ids[i]);
        remove_tree(dir);
    }
    sync();
    printf("Pruned %ld snapshot(s)\n", remove_count);
    printf("result=ok pruned=%ld snapshots=%ld\n", remove_count, keep);
    history_append("prune", "ok", "-", "-");
    return 0;
}

static int command_history(void) {
    char path[1024];
    path_join(path, sizeof(path), state_dir, "history.txt");
    FILE *file = fopen(path, "r");
    if (!file) {
        printf("history=empty\n");
        return 0;
    }
    char line[1024];
    size_t count = 0;
    while (fgets(line, sizeof(line), file)) {
        fputs(line, stdout);
        count++;
    }
    fclose(file);
    if (count == 0) printf("history=empty\n");
    return 0;
}

static int command_status(void) {
    static struct package installed[MAX_PACKAGES];
    size_t installed_count = 0;
    list_installed(installed, &installed_count);
    static char ids[256][64];
    int snapshot_count = list_snapshot_ids(ids, 256);
    static struct upgrade upgrades[MAX_PACKAGES];
    size_t upgrade_count = 0;
    int index_missing = 0;
    int have_index = find_upgrades(upgrades, &upgrade_count,
                                   &index_missing) == 0;
    printf("state_dir=%s\n", state_dir);
    printf("installed=%zu\n", installed_count);
    printf("snapshots=%d latest=%s\n", snapshot_count,
           snapshot_count ? ids[snapshot_count - 1] : "-");
    if (have_index) printf("upgrades=%zu\n", upgrade_count);
    else printf("upgrades=unknown index=missing\n");
    char path[1024];
    path_join(path, sizeof(path), state_dir, "history.txt");
    FILE *file = fopen(path, "r");
    char last[1024] = "";
    if (file) {
        char line[1024];
        while (fgets(line, sizeof(line), file))
            snprintf(last, sizeof(last), "%s", line);
        fclose(file);
    }
    trim(last);
    printf("last=%s\n", last[0] ? last : "-");
    return 0;
}

int main(int argc, char **argv) {
    resolve_paths();
    if (argc < 2 || strcmp(argv[1], "--help") == 0 ||
        strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "help") == 0) {
        usage(argc < 2 ? stderr : stdout);
        return argc < 2 ? 1 : 0;
    }
    if (strcmp(argv[1], "--version") == 0 ||
        strcmp(argv[1], "version") == 0) {
        printf("JapOS jap-update %s\n", JAP_UPDATE_VERSION);
        return 0;
    }
    if (strcmp(argv[1], "check") == 0) return command_check(argc - 2, argv + 2);
    if (strcmp(argv[1], "apply") == 0) return command_apply(argc - 2, argv + 2);
    if (strcmp(argv[1], "snapshot") == 0)
        return command_snapshot(argc - 2, argv + 2);
    if (strcmp(argv[1], "snapshots") == 0) return command_snapshots();
    if (strcmp(argv[1], "rollback") == 0)
        return command_rollback(argc - 2, argv + 2);
    if (strcmp(argv[1], "prune") == 0) return command_prune(argc - 2, argv + 2);
    if (strcmp(argv[1], "history") == 0) return command_history();
    if (strcmp(argv[1], "status") == 0) return command_status();
    usage(stderr);
    return 1;
}
