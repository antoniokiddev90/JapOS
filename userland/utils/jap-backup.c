#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <sha256.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#define JAP_BACKUP_VERSION "1.0"
#define FORMAT_LINE "format=japos-backup-1"
#define MAX_ENTRIES 32768
#define MAX_FILE_SIZE (256LL * 1024 * 1024)
#define MAX_MANIFEST_SIZE (16LL * 1024 * 1024)
#define MAX_PATH_LENGTH 240
#define ENTRY_FILE 0
#define ENTRY_DIR 1
#define ENTRY_LINK 2

struct entry {
    char *path;
    char *source;
    char *link;
    int type;
    int mode;
    long long size;
    long mtime;
    long long offset;
    char sha256[65];
};

struct archive {
    struct entry *entries;
    size_t count;
    size_t capacity;
    long created;
    long long bytes;
    char user[64];
    char home[1024];
};

static char root_prefix[1024];
static int test_root;
static char home_path[1024];
static char user_name[64];
static char exclude_dir[1024];
static char exclude_file[1024];
static size_t skipped_count;
static int strict_mode;

static void *xmalloc(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) {
        fprintf(stderr, "jap-backup: out of memory\n");
        exit(1);
    }
    return p;
}

static void *xrealloc(void *ptr, size_t size) {
    void *p = realloc(ptr, size ? size : 1);
    if (!p) {
        fprintf(stderr, "jap-backup: out of memory\n");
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
    size_t used = 0;
    if (cap < 2) return -1;
    out[0] = '/';
    out[1] = 0;
    used = 1;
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

static int parents_have_symlink(const char *path) {
    char buffer[1024];
    if (strlen(path) >= sizeof(buffer)) return 1;
    strcpy(buffer, path);
    for (char *p = buffer + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            struct stat st;
            if (lstat(buffer, &st) == 0 && S_ISLNK(st.st_mode)) return 1;
            *p = '/';
        }
    }
    return 0;
}

static int safe_relative_path(const char *path) {
    if (!path[0] || path[0] == '/') return 0;
    if (strchr(path, '\n') || strchr(path, '\r') || strchr(path, '\t'))
        return 0;
    const char *p = path;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t length = slash ? (size_t)(slash - p) : strlen(p);
        if (length == 0) return 0;
        if ((length == 1 && p[0] == '.') ||
            (length == 2 && p[0] == '.' && p[1] == '.'))
            return 0;
        if (!slash) break;
        p = slash + 1;
        if (!*p) return 0;
    }
    return 1;
}

static void archive_init(struct archive *arc) {
    memset(arc, 0, sizeof(*arc));
}

static void archive_free(struct archive *arc) {
    for (size_t i = 0; i < arc->count; i++) {
        free(arc->entries[i].path);
        free(arc->entries[i].source);
        free(arc->entries[i].link);
    }
    free(arc->entries);
    archive_init(arc);
}

static struct entry *archive_add(struct archive *arc) {
    if (arc->count >= MAX_ENTRIES) return NULL;
    if (arc->count == arc->capacity) {
        arc->capacity = arc->capacity ? arc->capacity * 2 : 64;
        arc->entries = xrealloc(arc->entries,
                                arc->capacity * sizeof(*arc->entries));
    }
    struct entry *entry = &arc->entries[arc->count++];
    memset(entry, 0, sizeof(*entry));
    entry->offset = -1;
    strcpy(entry->sha256, "-");
    return entry;
}

static int entry_compare(const void *a, const void *b) {
    const struct entry *ea = a;
    const struct entry *eb = b;
    return strcmp(ea->path, eb->path);
}

static const char *type_name(int type) {
    if (type == ENTRY_DIR) return "dir";
    if (type == ENTRY_LINK) return "link";
    return "file";
}

static void resolve_identity(void) {
    const char *env_root = getenv("JAPOS_ROOT");
    root_prefix[0] = 0;
    test_root = 0;
    if (env_root && env_root[0] && strcmp(env_root, "/") != 0) {
        if (normalize_absolute(env_root, root_prefix,
                               sizeof(root_prefix)) == 0)
            test_root = 1;
    }
    struct passwd *pw = getpwuid(getuid());
    const char *env_home = getenv("JAP_BACKUP_HOME");
    const char *home = NULL;
    if (env_home && env_home[0]) home = env_home;
    else if (getenv("HOME") && getenv("HOME")[0]) home = getenv("HOME");
    else if (pw && pw->pw_dir) home = pw->pw_dir;
    if (home) normalize_absolute(home, home_path, sizeof(home_path));
    else home_path[0] = 0;
    if (pw && pw->pw_name) snprintf(user_name, sizeof(user_name), "%s", pw->pw_name);
    else if (getenv("USER") && getenv("USER")[0])
        snprintf(user_name, sizeof(user_name), "%s", getenv("USER"));
    else snprintf(user_name, sizeof(user_name), "user");
}

static int backup_dir_path(char *out, size_t cap) {
    const char *env = getenv("JAP_BACKUP_DIR");
    if (env && env[0]) return normalize_absolute(env, out, cap);
    if (!home_path[0]) return -1;
    return path_join(out, cap, home_path, "backups");
}

static void warn_skip(const char *path, const char *reason) {
    fprintf(stderr, "jap-backup: skipping %s: %s\n", path, reason);
    skipped_count++;
}

static int collect_path(struct archive *arc, const char *source,
                        const char *arc_path);

static int collect_dir(struct archive *arc, const char *source,
                       const char *arc_path) {
    DIR *dir = opendir(source);
    if (!dir) {
        warn_skip(source, strerror(errno));
        return strict_mode ? -1 : 0;
    }
    char **names = NULL;
    size_t count = 0;
    size_t capacity = 0;
    struct dirent *item;
    while ((item = readdir(dir)) != NULL) {
        if (strcmp(item->d_name, ".") == 0 ||
            strcmp(item->d_name, "..") == 0)
            continue;
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 32;
            names = xrealloc(names, capacity * sizeof(*names));
        }
        names[count++] = xstrdup(item->d_name);
    }
    closedir(dir);
    for (size_t i = 0; i < count; i++) {
        for (size_t j = i + 1; j < count; j++) {
            if (strcmp(names[i], names[j]) > 0) {
                char *temp = names[i];
                names[i] = names[j];
                names[j] = temp;
            }
        }
    }
    int result = 0;
    for (size_t i = 0; i < count; i++) {
        char child_source[1024];
        char child_arc[1024];
        if (path_join(child_source, sizeof(child_source), source, names[i]) != 0 ||
            path_join(child_arc, sizeof(child_arc), arc_path, names[i]) != 0) {
            warn_skip(names[i], "path too long");
            if (strict_mode) result = -1;
            free(names[i]);
            continue;
        }
        if (collect_path(arc, child_source, child_arc) != 0) result = -1;
        free(names[i]);
    }
    free(names);
    return result;
}

static int collect_path(struct archive *arc, const char *source,
                        const char *arc_path) {
    if (exclude_dir[0] &&
        (strcmp(source, exclude_dir) == 0 ||
         (strncmp(source, exclude_dir, strlen(exclude_dir)) == 0 &&
          source[strlen(exclude_dir)] == '/')))
        return 0;
    if (exclude_file[0] && strcmp(source, exclude_file) == 0) return 0;
    if (strlen(arc_path) > MAX_PATH_LENGTH) {
        warn_skip(source, "path too long for backup format");
        return strict_mode ? -1 : 0;
    }
    if (!safe_relative_path(arc_path)) {
        warn_skip(source, "name contains characters the backup format rejects");
        return strict_mode ? -1 : 0;
    }
    struct stat st;
    if (lstat(source, &st) != 0) {
        warn_skip(source, strerror(errno));
        return strict_mode ? -1 : 0;
    }
    struct entry *entry = archive_add(arc);
    if (!entry) {
        fprintf(stderr, "jap-backup: too many files (limit %d)\n", MAX_ENTRIES);
        return -1;
    }
    entry->path = xstrdup(arc_path);
    entry->source = xstrdup(source);
    entry->mode = (int)(st.st_mode & 07777);
    entry->mtime = (long)st.st_mtime;
    if (S_ISDIR(st.st_mode)) {
        entry->type = ENTRY_DIR;
        return collect_dir(arc, source, arc_path);
    }
    if (S_ISLNK(st.st_mode)) {
        char target[1024];
        ssize_t length = readlink(source, target, sizeof(target) - 1);
        if (length < 0) {
            warn_skip(source, strerror(errno));
            return strict_mode ? -1 : 0;
        }
        target[length] = 0;
        if (strchr(target, ' ') || strchr(target, '\t') ||
            strchr(target, '\n') || strlen(target) > 100) {
            warn_skip(source, "symlink target cannot be stored in backup format");
            arc->count--;
            free(entry->path);
            free(entry->source);
            return strict_mode ? -1 : 0;
        }
        entry->type = ENTRY_LINK;
        entry->link = xstrdup(target);
        return 0;
    }
    if (!S_ISREG(st.st_mode)) {
        warn_skip(source, "not a regular file, directory or symlink");
        arc->count--;
        free(entry->path);
        free(entry->source);
        return strict_mode ? -1 : 0;
    }
    if ((long long)st.st_size > MAX_FILE_SIZE) {
        warn_skip(source, "file larger than backup limit");
        arc->count--;
        free(entry->path);
        free(entry->source);
        return strict_mode ? -1 : 0;
    }
    entry->type = ENTRY_FILE;
    entry->size = (long long)st.st_size;
    long long hashed_size = 0;
    if (sha256_file(source, entry->sha256, &hashed_size) != 0 ||
        hashed_size != entry->size) {
        fprintf(stderr, "jap-backup: cannot read %s: %s\n", source,
                strerror(errno));
        return -1;
    }
    arc->bytes += entry->size;
    return 0;
}

static const char *config_files[] = {
    "japos.conf", "ui.conf", "pkg.conf", "hostname", NULL
};

static int collect_config(struct archive *arc) {
    for (int i = 0; config_files[i]; i++) {
        char source[1024];
        char arc_path[1024];
        char etc_path[1024];
        snprintf(etc_path, sizeof(etc_path), "%s/etc/%s", root_prefix,
                 config_files[i]);
        if (normalize_absolute(etc_path, source, sizeof(source)) != 0)
            continue;
        struct stat st;
        if (lstat(source, &st) != 0) continue;
        if (!S_ISREG(st.st_mode)) continue;
        snprintf(arc_path, sizeof(arc_path), "config/%s", config_files[i]);
        if (collect_path(arc, source, arc_path) != 0) return -1;
    }
    return 0;
}

struct buffer {
    char *data;
    size_t length;
    size_t capacity;
};

static void buffer_add(struct buffer *buf, const char *text) {
    size_t length = strlen(text);
    if (buf->length + length + 1 > buf->capacity) {
        buf->capacity = (buf->length + length + 1) * 2;
        buf->data = xrealloc(buf->data, buf->capacity);
    }
    memcpy(buf->data + buf->length, text, length + 1);
    buf->length += length;
}

static char *build_manifest(struct archive *arc, size_t *length_out) {
    struct buffer buf;
    memset(&buf, 0, sizeof(buf));
    char line[2048];
    snprintf(line, sizeof(line), "%s\ncreated=%ld\nuser=%s\nhome=%s\n"
                                 "entries=%zu\nbytes=%lld\n",
             FORMAT_LINE, arc->created, arc->user, arc->home, arc->count,
             arc->bytes);
    buffer_add(&buf, line);
    for (size_t i = 0; i < arc->count; i++) {
        struct entry *entry = &arc->entries[i];
        if (entry->type == ENTRY_LINK) {
            snprintf(line, sizeof(line),
                     "entry=link mode=%04o size=0 mtime=%ld sha256=- "
                     "target=%s path=%s\n",
                     entry->mode, entry->mtime, entry->link, entry->path);
        } else {
            snprintf(line, sizeof(line),
                     "entry=%s mode=%04o size=%lld mtime=%ld sha256=%s "
                     "path=%s\n",
                     type_name(entry->type), entry->mode, entry->size,
                     entry->mtime, entry->sha256, entry->path);
        }
        buffer_add(&buf, line);
    }
    *length_out = buf.length;
    return buf.data;
}

static int write_all(FILE *file, const void *data, size_t length) {
    return fwrite(data, 1, length, file) == length ? 0 : -1;
}

static int tar_write_header(FILE *file, const char *path, int mode,
                            long long size, long mtime, int typeflag,
                            const char *link) {
    unsigned char header[512];
    memset(header, 0, sizeof(header));
    const char *name = path;
    const char *prefix = NULL;
    size_t prefix_length = 0;
    if (strlen(path) > 100) {
        const char *slash = NULL;
        for (const char *p = path; *p; p++) {
            if (*p == '/' && (size_t)(p - path) <= 155 &&
                strlen(p + 1) <= 100 && strlen(p + 1) > 0)
                slash = p;
        }
        if (!slash) return -1;
        prefix = path;
        prefix_length = (size_t)(slash - path);
        name = slash + 1;
    }
    memcpy(header, name, strlen(name));
    snprintf((char *)header + 100, 8, "%07o", mode & 07777);
    snprintf((char *)header + 108, 8, "%07o", 0);
    snprintf((char *)header + 116, 8, "%07o", 0);
    snprintf((char *)header + 124, 12, "%011llo", size);
    snprintf((char *)header + 136, 12, "%011lo", (unsigned long)mtime);
    memset(header + 148, ' ', 8);
    header[156] = (unsigned char)typeflag;
    if (link) memcpy(header + 157, link, strlen(link));
    memcpy(header + 257, "ustar", 6);
    memcpy(header + 263, "00", 2);
    memcpy(header + 265, "japos", 6);
    memcpy(header + 297, "japos", 6);
    if (prefix) memcpy(header + 345, prefix, prefix_length);
    unsigned int sum = 0;
    for (int i = 0; i < 512; i++) sum += header[i];
    snprintf((char *)header + 148, 8, "%06o", sum);
    header[154] = 0;
    header[155] = ' ';
    return write_all(file, header, sizeof(header));
}

static int tar_write_data(FILE *file, const void *data, size_t length) {
    if (write_all(file, data, length) != 0) return -1;
    size_t padding = (512 - (length % 512)) % 512;
    static const unsigned char zeros[512];
    if (padding && write_all(file, zeros, padding) != 0) return -1;
    return 0;
}

static int tar_write_file(FILE *file, struct entry *entry) {
    FILE *in = fopen(entry->source, "rb");
    if (!in) return -1;
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    unsigned char buffer[8192];
    long long remaining = entry->size;
    while (remaining > 0) {
        size_t wanted = remaining > (long long)sizeof(buffer)
                            ? sizeof(buffer)
                            : (size_t)remaining;
        size_t count = fread(buffer, 1, wanted, in);
        if (count == 0 || write_all(file, buffer, count) != 0) {
            fclose(in);
            return -1;
        }
        sha256_update(&ctx, buffer, count);
        remaining -= (long long)count;
    }
    int extra = fgetc(in);
    fclose(in);
    if (extra != EOF) return -1;
    unsigned char digest[32];
    char hex[65];
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex);
    if (strcmp(hex, entry->sha256) != 0) return -1;
    size_t padding = (size_t)((512 - (entry->size % 512)) % 512);
    static const unsigned char zeros[512];
    if (padding && write_all(file, zeros, padding) != 0) return -1;
    return 0;
}

static long long tar_number(const char *field, size_t length) {
    char buffer[32];
    if (length >= sizeof(buffer)) return -1;
    memcpy(buffer, field, length);
    buffer[length] = 0;
    char *end = NULL;
    long long value = strtoll(buffer, &end, 8);
    if (end == buffer) return -1;
    while (*end == ' ' || *end == 0) {
        if (!*end) break;
        end++;
    }
    if (*end) return -1;
    return value;
}

static int tar_header_valid(const unsigned char *header) {
    if (memcmp(header + 257, "ustar", 5) != 0) return 0;
    long long stored = tar_number((const char *)header + 148, 8);
    if (stored < 0) return 0;
    unsigned int sum = 0;
    for (int i = 0; i < 512; i++)
        sum += (i >= 148 && i < 156) ? ' ' : header[i];
    return (long long)sum == stored;
}

static int header_is_zero(const unsigned char *header) {
    for (int i = 0; i < 512; i++)
        if (header[i]) return 0;
    return 1;
}

static void header_path(const unsigned char *header, char *out, size_t cap) {
    char name[101];
    char prefix[156];
    memcpy(name, header, 100);
    name[100] = 0;
    memcpy(prefix, header + 345, 155);
    prefix[155] = 0;
    if (prefix[0]) snprintf(out, cap, "%s/%s", prefix, name);
    else snprintf(out, cap, "%s", name);
}

static int parse_manifest(char *text, struct archive *arc, char *reason,
                          size_t reason_cap) {
    int have_format = 0;
    long declared_entries = -1;
    long long declared_bytes = -1;
    char *save = NULL;
    char *line = strtok_r(text, "\n", &save);
    while (line) {
        size_t length = strlen(line);
        if (length && line[length - 1] == '\r') line[--length] = 0;
        if (strcmp(line, FORMAT_LINE) == 0) {
            have_format = 1;
        } else if (strncmp(line, "created=", 8) == 0) {
            arc->created = strtol(line + 8, NULL, 10);
        } else if (strncmp(line, "user=", 5) == 0) {
            snprintf(arc->user, sizeof(arc->user), "%s", line + 5);
        } else if (strncmp(line, "home=", 5) == 0) {
            snprintf(arc->home, sizeof(arc->home), "%s", line + 5);
        } else if (strncmp(line, "entries=", 8) == 0) {
            declared_entries = strtol(line + 8, NULL, 10);
        } else if (strncmp(line, "bytes=", 6) == 0) {
            declared_bytes = strtoll(line + 6, NULL, 10);
        } else if (strncmp(line, "entry=", 6) == 0) {
            char kind[8];
            unsigned int mode = 0;
            long long size = 0;
            long mtime = 0;
            char sha[65];
            int consumed = 0;
            if (sscanf(line, "entry=%7s mode=%o size=%lld mtime=%ld "
                             "sha256=%64s %n",
                       kind, &mode, &size, &mtime, sha, &consumed) != 5 ||
                consumed <= 0) {
                snprintf(reason, reason_cap, "bad-manifest-entry");
                return -1;
            }
            const char *rest = line + consumed;
            char target[128] = "";
            if (strcmp(kind, "link") == 0) {
                int used = 0;
                if (sscanf(rest, "target=%127s %n", target, &used) != 1 ||
                    used <= 0) {
                    snprintf(reason, reason_cap, "bad-manifest-entry");
                    return -1;
                }
                rest += used;
            }
            if (strncmp(rest, "path=", 5) != 0 || !rest[5]) {
                snprintf(reason, reason_cap, "bad-manifest-entry");
                return -1;
            }
            const char *path = rest + 5;
            struct entry *entry = archive_add(arc);
            if (!entry) {
                snprintf(reason, reason_cap, "too-many-entries");
                return -1;
            }
            entry->path = xstrdup(path);
            entry->mode = (int)(mode & 07777);
            entry->size = size;
            entry->mtime = mtime;
            snprintf(entry->sha256, sizeof(entry->sha256), "%s", sha);
            if (strcmp(kind, "file") == 0) entry->type = ENTRY_FILE;
            else if (strcmp(kind, "dir") == 0) entry->type = ENTRY_DIR;
            else if (strcmp(kind, "link") == 0) {
                entry->type = ENTRY_LINK;
                entry->link = xstrdup(target);
            } else {
                snprintf(reason, reason_cap, "bad-manifest-entry");
                return -1;
            }
            if (!safe_relative_path(entry->path) ||
                (strcmp(entry->path, "home") != 0 &&
                 strncmp(entry->path, "home/", 5) != 0 &&
                 strncmp(entry->path, "config/", 7) != 0)) {
                snprintf(reason, reason_cap, "unsafe-path");
                return -1;
            }
            if (entry->type == ENTRY_FILE) {
                if (size < 0 || size > MAX_FILE_SIZE ||
                    strlen(entry->sha256) != 64) {
                    snprintf(reason, reason_cap, "bad-manifest-entry");
                    return -1;
                }
                for (int i = 0; i < 64; i++) {
                    if (!isxdigit((unsigned char)entry->sha256[i])) {
                        snprintf(reason, reason_cap, "bad-manifest-entry");
                        return -1;
                    }
                }
                arc->bytes += size;
            } else if (size != 0 || strcmp(entry->sha256, "-") != 0) {
                snprintf(reason, reason_cap, "bad-manifest-entry");
                return -1;
            }
            if (arc->count > 1 &&
                strcmp(arc->entries[arc->count - 2].path, entry->path) >= 0) {
                snprintf(reason, reason_cap, "manifest-not-sorted");
                return -1;
            }
        } else if (line[0]) {
            snprintf(reason, reason_cap, "bad-manifest-line");
            return -1;
        }
        line = strtok_r(NULL, "\n", &save);
    }
    if (!have_format) {
        snprintf(reason, reason_cap, "bad-format");
        return -1;
    }
    if (declared_entries < 0 ||
        (size_t)declared_entries != arc->count ||
        declared_bytes != arc->bytes) {
        snprintf(reason, reason_cap, "manifest-count-mismatch");
        return -1;
    }
    return 0;
}

static int read_manifest_only(const char *path, struct archive *arc,
                              char *reason, size_t reason_cap) {
    archive_init(arc);
    FILE *file = fopen(path, "rb");
    if (!file) {
        snprintf(reason, reason_cap, "cannot-open");
        return -1;
    }
    unsigned char header[512];
    if (fread(header, 1, 512, file) != 512 ||
        !tar_header_valid(header)) {
        fclose(file);
        snprintf(reason, reason_cap, "bad-header");
        return -1;
    }
    char entry_path[512];
    header_path(header, entry_path, sizeof(entry_path));
    long long size = tar_number((const char *)header + 124, 12);
    if (strcmp(entry_path, "manifest.txt") != 0 || size < 0 ||
        size > MAX_MANIFEST_SIZE ||
        (header[156] != '0' && header[156] != 0)) {
        fclose(file);
        snprintf(reason, reason_cap, "missing-manifest");
        return -1;
    }
    char *text = xmalloc((size_t)size + 1);
    if (size > 0 && fread(text, 1, (size_t)size, file) != (size_t)size) {
        free(text);
        fclose(file);
        snprintf(reason, reason_cap, "truncated");
        return -1;
    }
    text[size] = 0;
    fclose(file);
    if (memchr(text, 0, (size_t)size)) {
        free(text);
        snprintf(reason, reason_cap, "bad-manifest");
        return -1;
    }
    int result = parse_manifest(text, arc, reason, reason_cap);
    free(text);
    if (result != 0) archive_free(arc);
    return result;
}

static int verify_archive(const char *path, struct archive *arc, char *reason,
                          size_t reason_cap) {
    if (read_manifest_only(path, arc, reason, reason_cap) != 0) return -1;
    FILE *file = fopen(path, "rb");
    if (!file) {
        snprintf(reason, reason_cap, "cannot-open");
        archive_free(arc);
        return -1;
    }
    unsigned char header[512];
    if (fread(header, 1, 512, file) != 512) goto truncated;
    long long manifest_size = tar_number((const char *)header + 124, 12);
    long long manifest_padding = (512 - (manifest_size % 512)) % 512;
    if (fseek(file, (long)manifest_size, SEEK_CUR) != 0) goto truncated;
    if (manifest_padding > 0) {
        unsigned char padding[512];
        if (fread(padding, 1, (size_t)manifest_padding, file) !=
            (size_t)manifest_padding)
            goto truncated;
        for (long long i = 0; i < manifest_padding; i++) {
            if (padding[i]) {
                snprintf(reason, reason_cap, "bad-padding");
                goto fail;
            }
        }
    }
    for (size_t i = 0; i < arc->count; i++) {
        struct entry *entry = &arc->entries[i];
        if (fread(header, 1, 512, file) != 512) goto truncated;
        if (header_is_zero(header) || !tar_header_valid(header)) {
            snprintf(reason, reason_cap, "bad-header");
            goto fail;
        }
        char entry_path[512];
        header_path(header, entry_path, sizeof(entry_path));
        long long size = tar_number((const char *)header + 124, 12);
        long long mode = tar_number((const char *)header + 100, 8);
        long long mtime = tar_number((const char *)header + 136, 12);
        int typeflag = header[156];
        int type = typeflag == '5' ? ENTRY_DIR
                   : typeflag == '2' ? ENTRY_LINK
                   : (typeflag == '0' || typeflag == 0) ? ENTRY_FILE
                                                        : -1;
        if (type < 0 || strcmp(entry_path, entry->path) != 0 ||
            size != entry->size || mode != (entry->mode & 07777) ||
            mtime != entry->mtime || type != entry->type) {
            snprintf(reason, reason_cap, "manifest-mismatch");
            goto fail;
        }
        if (type == ENTRY_LINK) {
            char link[101];
            memcpy(link, header + 157, 100);
            link[100] = 0;
            if (!entry->link || strcmp(link, entry->link) != 0) {
                snprintf(reason, reason_cap, "manifest-mismatch");
                goto fail;
            }
        }
        entry->offset = ftell(file);
        if (entry->offset < 0) goto truncated;
        if (type == ENTRY_FILE) {
            struct sha256_ctx ctx;
            sha256_init(&ctx);
            unsigned char buffer[8192];
            long long remaining = size;
            while (remaining > 0) {
                size_t wanted = remaining > (long long)sizeof(buffer)
                                    ? sizeof(buffer)
                                    : (size_t)remaining;
                size_t count = fread(buffer, 1, wanted, file);
                if (count == 0) goto truncated;
                sha256_update(&ctx, buffer, count);
                remaining -= (long long)count;
            }
            unsigned char digest[32];
            char hex[65];
            sha256_final(&ctx, digest);
            sha256_hex(digest, hex);
            if (strcmp(hex, entry->sha256) != 0) {
                snprintf(reason, reason_cap, "hash-mismatch");
                goto fail;
            }
        }
        long long padding = (512 - (size % 512)) % 512;
        if (padding > 0) {
            unsigned char pad[512];
            if (fread(pad, 1, (size_t)padding, file) != (size_t)padding)
                goto truncated;
            for (long long i = 0; i < padding; i++) {
                if (pad[i]) {
                    snprintf(reason, reason_cap, "bad-padding");
                    goto fail;
                }
            }
        }
    }
    for (;;) {
        size_t count = fread(header, 1, 512, file);
        if (count == 0) break;
        if (count != 512 || !header_is_zero(header)) {
            snprintf(reason, reason_cap, "trailing-data");
            goto fail;
        }
    }
    fclose(file);
    return 0;
truncated:
    snprintf(reason, reason_cap, "truncated");
fail:
    fclose(file);
    archive_free(arc);
    return -1;
}

static int extract_entry_data(const char *archive_path, struct entry *entry,
                              const char *dest) {
    if (mkdir_parent(dest) != 0) return -1;
    if (parents_have_symlink(dest)) {
        errno = ELOOP;
        return -1;
    }
    FILE *in = fopen(archive_path, "rb");
    if (!in) return -1;
    if (fseek(in, (long)entry->offset, SEEK_SET) != 0) {
        fclose(in);
        return -1;
    }
    char temp[1024];
    if (snprintf(temp, sizeof(temp), "%s.jap-restore-tmp-%ld", dest,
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
    unsigned char buffer[8192];
    long long remaining = entry->size;
    int ok = 1;
    while (remaining > 0) {
        size_t wanted = remaining > (long long)sizeof(buffer)
                            ? sizeof(buffer)
                            : (size_t)remaining;
        size_t count = fread(buffer, 1, wanted, in);
        if (count == 0 || fwrite(buffer, 1, count, out) != count) {
            ok = 0;
            break;
        }
        sha256_update(&ctx, buffer, count);
        remaining -= (long long)count;
    }
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    unsigned char digest[32];
    char hex[65];
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex);
    if (!ok || strcmp(hex, entry->sha256) != 0 ||
        chmod(temp, entry->mode) != 0 || rename(temp, dest) != 0) {
        unlink(temp);
        return -1;
    }
    struct utimbuf times;
    times.actime = entry->mtime;
    times.modtime = entry->mtime;
    utime(dest, &times);
    return 0;
}

static int copy_file_plain(const char *source, const char *dest) {
    FILE *in = fopen(source, "rb");
    if (!in) return -1;
    unlink(dest);
    int fd = open(dest, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        fclose(in);
        return -1;
    }
    FILE *out = fdopen(fd, "wb");
    if (!out) {
        close(fd);
        unlink(dest);
        fclose(in);
        return -1;
    }
    unsigned char buffer[8192];
    size_t count;
    int ok = 1;
    while ((count = fread(buffer, 1, sizeof(buffer), in)) > 0) {
        if (fwrite(buffer, 1, count, out) != count) {
            ok = 0;
            break;
        }
    }
    if (ferror(in)) ok = 0;
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    if (!ok) unlink(dest);
    return ok ? 0 : -1;
}

static int confirm_word(const char *word, const char *prompt) {
    printf("%s", prompt);
    fflush(stdout);
    char line[64];
    if (!fgets(line, sizeof(line), stdin)) return -1;
    line[strcspn(line, "\r\n")] = 0;
    return strcmp(line, word) == 0 ? 0 : -1;
}

static void usage(FILE *out) {
    fprintf(out,
        "JapOS jap-backup %s - back up and restore user files\n"
        "Usage:\n"
        "  jap-backup create [--output FILE] [--name NAME] [--no-config]\n"
        "                    [--force] [--strict]\n"
        "  jap-backup list [--dir DIR] [--verify]\n"
        "  jap-backup verify FILE\n"
        "  jap-backup show FILE\n"
        "  jap-backup restore FILE [--yes] [--with-config] [--discard-old]\n"
        "                          [--force]\n"
        "  jap-backup restore-file FILE PATH [--yes] [--with-config]\n"
        "  jap-backup --help | --version\n"
        "\n"
        "create stores the home directory plus /etc/japos.conf, /etc/ui.conf,\n"
        "/etc/pkg.conf and /etc/hostname (unless --no-config) in one\n"
        "uncompressed ustar archive (.jbak) whose first entry, manifest.txt,\n"
        "lists every entry with mode, size, mtime and SHA-256. Password\n"
        "hashes are never backed up. Default output is\n"
        "~/backups/japos-backup-<user>-<timestamp>.jbak with mode 0600; the\n"
        "backup directory itself is excluded from the backup.\n"
        "\n"
        "restore verifies the whole archive (manifest, tar checksums and\n"
        "every SHA-256) before touching anything and refuses a corrupt\n"
        "backup without deleting data. It then asks you to type RESTORE\n"
        "(unless --yes), extracts to a staging directory next to home,\n"
        "renames the current home to <home>.pre-restore-<timestamp> as a\n"
        "safety copy, and moves the restored home into place.\n"
        "--discard-old deletes the safety copy after a successful restore.\n"
        "--with-config also restores the saved /etc config files and needs\n"
        "root. restore-file restores one path such as Documents/notes.txt\n"
        "(or config/japos.conf with --with-config), asking for confirmation\n"
        "only when it would overwrite a different existing file.\n"
        "\n"
        "Environment:\n"
        "  JAP_BACKUP_HOME  home directory to back up or restore into\n"
        "                   (default: $HOME, else the passwd entry)\n"
        "  JAP_BACKUP_DIR   default backup directory (default: ~/backups)\n"
        "  JAPOS_ROOT       prefix for /etc config paths and waives the root\n"
        "                   check; for tests and alternate roots only\n",
        JAP_BACKUP_VERSION);
}

static int command_create(int argc, char **argv) {
    const char *output_arg = NULL;
    const char *name_arg = NULL;
    int with_config = 1;
    int force = 0;
    strict_mode = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--output") == 0 && i + 1 < argc)
            output_arg = argv[++i];
        else if (strcmp(argv[i], "--name") == 0 && i + 1 < argc)
            name_arg = argv[++i];
        else if (strcmp(argv[i], "--no-config") == 0) with_config = 0;
        else if (strcmp(argv[i], "--force") == 0) force = 1;
        else if (strcmp(argv[i], "--strict") == 0) strict_mode = 1;
        else {
            fprintf(stderr, "jap-backup: unknown create option %s\n", argv[i]);
            return 1;
        }
    }
    if (!home_path[0]) {
        fprintf(stderr, "jap-backup: cannot determine home directory\n");
        return 1;
    }
    struct stat home_stat;
    if (stat(home_path, &home_stat) != 0 || !S_ISDIR(home_stat.st_mode)) {
        fprintf(stderr, "jap-backup: home %s is not a directory\n", home_path);
        return 1;
    }
    char dir[1024];
    if (backup_dir_path(dir, sizeof(dir)) != 0) {
        fprintf(stderr, "jap-backup: cannot determine backup directory\n");
        return 1;
    }
    char output[1024];
    if (output_arg) {
        if (normalize_absolute(output_arg, output, sizeof(output)) != 0) {
            fprintf(stderr, "jap-backup: output path too long\n");
            return 1;
        }
    } else {
        char file_name[256];
        if (name_arg) {
            if (!name_arg[0] || strchr(name_arg, '/') ||
                strstr(name_arg, "..")) {
                fprintf(stderr, "jap-backup: invalid backup name %s\n",
                        name_arg);
                return 1;
            }
            snprintf(file_name, sizeof(file_name), "%s.jbak", name_arg);
        } else {
            time_t now = time(NULL);
            struct tm tm_value;
            struct tm *tm_ptr = localtime_r(&now, &tm_value);
            char stamp[32] = "unknown-time";
            if (tm_ptr)
                strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", tm_ptr);
            snprintf(file_name, sizeof(file_name),
                     "japos-backup-%s-%s.jbak", user_name, stamp);
        }
        if (path_join(output, sizeof(output), dir, file_name) != 0) {
            fprintf(stderr, "jap-backup: output path too long\n");
            return 1;
        }
    }
    struct stat output_stat;
    if (!force && lstat(output, &output_stat) == 0) {
        fprintf(stderr, "jap-backup: %s already exists, use --force to "
                        "overwrite\n", output);
        return 1;
    }
    char output_parent[1024];
    snprintf(output_parent, sizeof(output_parent), "%s", output);
    char *slash = strrchr(output_parent, '/');
    if (slash && slash != output_parent) *slash = 0;
    else strcpy(output_parent, "/");
    if (mkdir_p(output_parent, 0700) != 0) {
        fprintf(stderr, "jap-backup: cannot create %s: %s\n", output_parent,
                strerror(errno));
        return 1;
    }
    snprintf(exclude_dir, sizeof(exclude_dir), "%s", dir);
    snprintf(exclude_file, sizeof(exclude_file), "%s", output);
    skipped_count = 0;
    struct archive arc;
    archive_init(&arc);
    arc.created = (long)time(NULL);
    snprintf(arc.user, sizeof(arc.user), "%s", user_name);
    snprintf(arc.home, sizeof(arc.home), "%s", home_path);
    if (collect_path(&arc, home_path, "home") != 0 ||
        (with_config && collect_config(&arc) != 0)) {
        fprintf(stderr, "jap-backup: backup aborted, nothing was written\n");
        archive_free(&arc);
        return 1;
    }
    qsort(arc.entries, arc.count, sizeof(*arc.entries), entry_compare);
    size_t manifest_length = 0;
    char *manifest = build_manifest(&arc, &manifest_length);
    char temp[1024];
    snprintf(temp, sizeof(temp), "%s.tmp-%ld", output, (long)getpid());
    unlink(temp);
    int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        fprintf(stderr, "jap-backup: cannot create %s: %s\n", temp,
                strerror(errno));
        free(manifest);
        archive_free(&arc);
        return 1;
    }
    FILE *file = fdopen(fd, "wb");
    if (!file) {
        close(fd);
        unlink(temp);
        free(manifest);
        archive_free(&arc);
        return 1;
    }
    int ok = tar_write_header(file, "manifest.txt", 0600,
                              (long long)manifest_length, arc.created,
                              '0', NULL) == 0 &&
             tar_write_data(file, manifest, manifest_length) == 0;
    for (size_t i = 0; ok && i < arc.count; i++) {
        struct entry *entry = &arc.entries[i];
        int typeflag = entry->type == ENTRY_DIR ? '5'
                       : entry->type == ENTRY_LINK ? '2' : '0';
        ok = tar_write_header(file, entry->path, entry->mode, entry->size,
                              entry->mtime, typeflag, entry->link) == 0;
        if (ok && entry->type == ENTRY_FILE)
            ok = tar_write_file(file, entry) == 0;
    }
    static const unsigned char zeros[1024];
    if (ok) ok = write_all(file, zeros, sizeof(zeros)) == 0;
    if (ok && fflush(file) != 0) ok = 0;
    if (ok && fsync(fileno(file)) != 0 && errno != EINVAL) ok = 0;
    if (fclose(file) != 0) ok = 0;
    free(manifest);
    if (!ok || rename(temp, output) != 0) {
        fprintf(stderr, "jap-backup: failed writing %s: %s\n", output,
                strerror(errno));
        unlink(temp);
        archive_free(&arc);
        return 1;
    }
    sync();
    struct stat final_stat;
    long long archive_size = 0;
    if (stat(output, &final_stat) == 0)
        archive_size = (long long)final_stat.st_size;
    printf("Backup created: %s\n", output);
    printf("result=ok file=%s entries=%zu bytes=%lld size=%lld skipped=%zu\n",
           output, arc.count, arc.bytes, archive_size, skipped_count);
    archive_free(&arc);
    return 0;
}

static int command_list(int argc, char **argv) {
    const char *dir_arg = NULL;
    int verify = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) dir_arg = argv[++i];
        else if (strcmp(argv[i], "--verify") == 0) verify = 1;
        else {
            fprintf(stderr, "jap-backup: unknown list option %s\n", argv[i]);
            return 1;
        }
    }
    char dir[1024];
    if (dir_arg) {
        if (normalize_absolute(dir_arg, dir, sizeof(dir)) != 0) return 1;
    } else if (backup_dir_path(dir, sizeof(dir)) != 0) {
        fprintf(stderr, "jap-backup: cannot determine backup directory\n");
        return 1;
    }
    DIR *handle = opendir(dir);
    if (!handle) {
        printf("backups=0 dir=%s\n", dir);
        return 0;
    }
    char **names = NULL;
    size_t count = 0;
    size_t capacity = 0;
    struct dirent *item;
    while ((item = readdir(handle)) != NULL) {
        size_t length = strlen(item->d_name);
        if (length > 5 && strcmp(item->d_name + length - 5, ".jbak") == 0) {
            if (count == capacity) {
                capacity = capacity ? capacity * 2 : 16;
                names = xrealloc(names, capacity * sizeof(*names));
            }
            names[count++] = xstrdup(item->d_name);
        }
    }
    closedir(handle);
    for (size_t i = 0; i < count; i++) {
        for (size_t j = i + 1; j < count; j++) {
            if (strcmp(names[i], names[j]) > 0) {
                char *temp = names[i];
                names[i] = names[j];
                names[j] = temp;
            }
        }
    }
    for (size_t i = 0; i < count; i++) {
        char path[1024];
        path_join(path, sizeof(path), dir, names[i]);
        struct stat st;
        long long size = stat(path, &st) == 0 ? (long long)st.st_size : 0;
        struct archive arc;
        char reason[64] = "";
        int result = verify ? verify_archive(path, &arc, reason, sizeof(reason))
                            : read_manifest_only(path, &arc, reason,
                                                 sizeof(reason));
        if (result != 0) {
            printf("backup file=%s size=%lld valid=no reason=%s\n", path, size,
                   reason);
        } else {
            printf("backup file=%s created=%ld user=%s entries=%zu "
                   "bytes=%lld size=%lld%s\n",
                   path, arc.created, arc.user, arc.count, arc.bytes, size,
                   verify ? " valid=yes" : "");
            archive_free(&arc);
        }
        free(names[i]);
    }
    free(names);
    printf("backups=%zu dir=%s\n", count, dir);
    return 0;
}

static int command_verify(const char *path) {
    struct archive arc;
    char reason[64] = "";
    if (verify_archive(path, &arc, reason, sizeof(reason)) != 0) {
        fprintf(stderr, "jap-backup: %s is corrupt or not a JapOS backup "
                        "(%s)\n", path, reason);
        printf("result=corrupt file=%s reason=%s\n", path, reason);
        return 1;
    }
    printf("Backup OK: %s (%zu entries, %lld bytes of file data)\n", path,
           arc.count, arc.bytes);
    printf("result=ok file=%s entries=%zu bytes=%lld created=%ld user=%s\n",
           path, arc.count, arc.bytes, arc.created, arc.user);
    archive_free(&arc);
    return 0;
}

static int command_show(const char *path) {
    struct archive arc;
    char reason[64] = "";
    if (verify_archive(path, &arc, reason, sizeof(reason)) != 0) {
        fprintf(stderr, "jap-backup: %s is corrupt or not a JapOS backup "
                        "(%s)\n", path, reason);
        printf("result=corrupt file=%s reason=%s\n", path, reason);
        return 1;
    }
    printf("created=%ld user=%s home=%s entries=%zu bytes=%lld\n", arc.created,
           arc.user, arc.home, arc.count, arc.bytes);
    for (size_t i = 0; i < arc.count; i++) {
        struct entry *entry = &arc.entries[i];
        printf("entry type=%s mode=%04o size=%lld mtime=%ld sha256=%s "
               "path=%s\n",
               type_name(entry->type), entry->mode, entry->size,
               entry->mtime, entry->sha256, entry->path);
    }
    archive_free(&arc);
    return 0;
}

static int home_is_safe_target(const char *path) {
    static const char *refused[] = {
        "/", "/etc", "/usr", "/bin", "/var", "/home", "/root", NULL
    };
    if (test_root) return strcmp(path, "/") != 0;
    for (int i = 0; refused[i]; i++)
        if (strcmp(path, refused[i]) == 0) return 0;
    return 1;
}

static int restore_config_entries(const char *archive_path,
                                  struct archive *arc) {
    size_t restored = 0;
    for (size_t i = 0; i < arc->count; i++) {
        struct entry *entry = &arc->entries[i];
        if (strncmp(entry->path, "config/", 7) != 0) continue;
        if (entry->type != ENTRY_FILE) continue;
        const char *name = entry->path + 7;
        int known = 0;
        for (int j = 0; config_files[j]; j++)
            if (strcmp(name, config_files[j]) == 0) known = 1;
        if (!known) {
            fprintf(stderr, "jap-backup: refusing unknown config file %s\n",
                    entry->path);
            return -1;
        }
        char dest[1024];
        snprintf(dest, sizeof(dest), "%s/etc/%s", root_prefix, name);
        char normalized[1024];
        if (normalize_absolute(dest, normalized, sizeof(normalized)) != 0 ||
            extract_entry_data(archive_path, entry, normalized) != 0) {
            fprintf(stderr, "jap-backup: cannot restore %s: %s\n", normalized,
                    strerror(errno));
            return -1;
        }
        printf("Restored config %s\n", normalized);
        restored++;
    }
    printf("config_restored=%zu\n", restored);
    return 0;
}

static int command_restore(const char *path, int argc, char **argv) {
    int yes = 0;
    int with_config = 0;
    int discard_old = 0;
    int force = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--yes") == 0) yes = 1;
        else if (strcmp(argv[i], "--with-config") == 0) with_config = 1;
        else if (strcmp(argv[i], "--discard-old") == 0) discard_old = 1;
        else if (strcmp(argv[i], "--force") == 0) force = 1;
        else {
            fprintf(stderr, "jap-backup: unknown restore option %s\n",
                    argv[i]);
            return 1;
        }
    }
    if (!home_path[0] || !home_is_safe_target(home_path)) {
        fprintf(stderr, "jap-backup: refusing to restore over %s\n",
                home_path[0] ? home_path : "(unknown home)");
        return 1;
    }
    if (with_config && !test_root && geteuid() != 0) {
        fprintf(stderr, "jap-backup: --with-config must run as root\n");
        return 1;
    }
    struct archive arc;
    char reason[64] = "";
    if (verify_archive(path, &arc, reason, sizeof(reason)) != 0) {
        fprintf(stderr, "jap-backup: %s is corrupt (%s); nothing was "
                        "changed\n", path, reason);
        printf("result=corrupt file=%s reason=%s\n", path, reason);
        return 1;
    }
    char staging[1024];
    char safety[1024];
    snprintf(staging, sizeof(staging), "%s.jap-restore-staging", home_path);
    snprintf(safety, sizeof(safety), "%s.pre-restore-%ld", home_path,
             (long)time(NULL));
    for (int suffix = 2;; suffix++) {
        struct stat st;
        if (lstat(safety, &st) != 0) break;
        snprintf(safety, sizeof(safety), "%s.pre-restore-%ld-%d", home_path,
                 (long)time(NULL), suffix);
    }
    printf("Restore plan:\n");
    printf("  backup: %s (created %ld, user %s, %zu entries, %lld bytes)\n",
           path, arc.created, arc.user, arc.count, arc.bytes);
    printf("  target home: %s\n", home_path);
    printf("  current home will be kept as: %s%s\n", safety,
           discard_old ? " (deleted after success, --discard-old)" : "");
    printf("  system config: %s\n",
           with_config ? "restored from backup" : "left unchanged");
    fflush(stdout);
    if (!yes && confirm_word("RESTORE",
                             "Type RESTORE to continue, anything else "
                             "aborts: ") != 0) {
        fprintf(stderr, "jap-backup: aborted, nothing was changed\n");
        archive_free(&arc);
        return 1;
    }
    char archive_normalized[1024];
    char temp_archive[1024] = "";
    const char *effective_path = path;
    if (normalize_absolute(path, archive_normalized,
                           sizeof(archive_normalized)) == 0 &&
        strncmp(archive_normalized, home_path, strlen(home_path)) == 0 &&
        archive_normalized[strlen(home_path)] == '/') {
        snprintf(temp_archive, sizeof(temp_archive),
                 "%s.jap-restore-archive-%ld.jbak", home_path,
                 (long)getpid());
        if (copy_file_plain(archive_normalized, temp_archive) != 0) {
            fprintf(stderr, "jap-backup: cannot stage a copy of the "
                            "backup outside home: %s\n", strerror(errno));
            archive_free(&arc);
            return 1;
        }
        effective_path = temp_archive;
    }
    struct stat staging_stat;
    if (lstat(staging, &staging_stat) == 0) {
        if (!force) {
            fprintf(stderr, "jap-backup: staging directory %s already "
                            "exists (interrupted restore?); inspect it or "
                            "re-run with --force\n", staging);
            if (temp_archive[0]) unlink(temp_archive);
            archive_free(&arc);
            return 1;
        }
        remove_tree(staging);
    }
    if (mkdir_p(staging, 0700) != 0) {
        fprintf(stderr, "jap-backup: cannot create %s: %s\n", staging,
                strerror(errno));
        if (temp_archive[0]) unlink(temp_archive);
        archive_free(&arc);
        return 1;
    }
    int ok = 1;
    size_t restored = 0;
    for (size_t i = 0; ok && i < arc.count; i++) {
        struct entry *entry = &arc.entries[i];
        if (strncmp(entry->path, "config/", 7) == 0) continue;
        const char *relative = strcmp(entry->path, "home") == 0
                                   ? ""
                                   : entry->path + 5;
        char dest[1024];
        if (relative[0]) {
            if (path_join(dest, sizeof(dest), staging, relative) != 0)
                ok = 0;
        } else {
            snprintf(dest, sizeof(dest), "%s", staging);
        }
        if (!ok) break;
        if (entry->type == ENTRY_DIR) {
            if (mkdir_p(dest, entry->mode) != 0 ||
                chmod(dest, entry->mode) != 0)
                ok = 0;
            else restored++;
        } else if (entry->type == ENTRY_LINK) {
            if (mkdir_parent(dest) != 0 || parents_have_symlink(dest) ||
                symlink(entry->link, dest) != 0)
                ok = 0;
            else restored++;
        } else {
            if (extract_entry_data(effective_path, entry, dest) != 0)
                ok = 0;
            else restored++;
        }
        if (!ok)
            fprintf(stderr, "jap-backup: cannot extract %s: %s\n",
                    entry->path, strerror(errno));
    }
    if (!ok) {
        remove_tree(staging);
        if (temp_archive[0]) unlink(temp_archive);
        fprintf(stderr, "jap-backup: restore aborted before swapping; "
                        "current home untouched\n");
        archive_free(&arc);
        return 1;
    }
    struct stat home_stat;
    int home_exists = lstat(home_path, &home_stat) == 0;
    if (home_exists && rename(home_path, safety) != 0) {
        fprintf(stderr, "jap-backup: cannot move current home aside: %s\n",
                strerror(errno));
        remove_tree(staging);
        if (temp_archive[0]) unlink(temp_archive);
        archive_free(&arc);
        return 1;
    }
    if (rename(staging, home_path) != 0) {
        fprintf(stderr, "jap-backup: cannot move restored home into "
                        "place: %s\n", strerror(errno));
        if (home_exists) rename(safety, home_path);
        remove_tree(staging);
        if (temp_archive[0]) unlink(temp_archive);
        archive_free(&arc);
        return 1;
    }
    if (!test_root && geteuid() == 0) {
        struct passwd *pw = getpwnam(arc.user);
        if (pw) {
            for (size_t i = 0; i < arc.count; i++) {
                struct entry *entry = &arc.entries[i];
                if (strncmp(entry->path, "home", 4) != 0) continue;
                const char *relative = strcmp(entry->path, "home") == 0
                                           ? ""
                                           : entry->path + 5;
                char dest[1024];
                if (relative[0])
                    path_join(dest, sizeof(dest), home_path, relative);
                else
                    snprintf(dest, sizeof(dest), "%s", home_path);
                if (entry->type != ENTRY_LINK &&
                    chown(dest, pw->pw_uid, pw->pw_gid) != 0)
                    fprintf(stderr, "jap-backup: warning: cannot chown "
                                    "%s: %s\n", dest, strerror(errno));
            }
        }
    }
    int config_result = 0;
    if (with_config)
        config_result = restore_config_entries(effective_path, &arc);
    if (temp_archive[0]) unlink(temp_archive);
    if (discard_old && home_exists) remove_tree(safety);
    sync();
    printf("Restored %zu entries into %s\n", restored, home_path);
    if (home_exists && !discard_old)
        printf("Previous home kept at %s\n", safety);
    printf("result=%s file=%s restored=%zu home=%s safety_copy=%s\n",
           config_result == 0 ? "ok" : "partial", path, restored, home_path,
           home_exists && !discard_old ? safety : "-");
    archive_free(&arc);
    return config_result == 0 ? 0 : 1;
}

static int command_restore_file(const char *path, const char *wanted,
                                int argc, char **argv) {
    int yes = 0;
    int with_config = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--yes") == 0) yes = 1;
        else if (strcmp(argv[i], "--with-config") == 0) with_config = 1;
        else {
            fprintf(stderr, "jap-backup: unknown restore-file option %s\n",
                    argv[i]);
            return 1;
        }
    }
    char arc_path[1024];
    if (strncmp(wanted, "home/", 5) == 0 || strncmp(wanted, "config/", 7) == 0)
        snprintf(arc_path, sizeof(arc_path), "%s", wanted);
    else if (strncmp(wanted, "./", 2) == 0)
        snprintf(arc_path, sizeof(arc_path), "home/%s", wanted + 2);
    else
        snprintf(arc_path, sizeof(arc_path), "home/%s", wanted);
    if (!safe_relative_path(arc_path)) {
        fprintf(stderr, "jap-backup: invalid path %s (use a path relative "
                        "to home, such as Documents/notes.txt)\n", wanted);
        return 1;
    }
    int is_config = strncmp(arc_path, "config/", 7) == 0;
    if (is_config && !with_config) {
        fprintf(stderr, "jap-backup: restoring %s needs --with-config\n",
                arc_path);
        return 1;
    }
    if (is_config && !test_root && geteuid() != 0) {
        fprintf(stderr, "jap-backup: restoring config must run as root\n");
        return 1;
    }
    struct archive arc;
    char reason[64] = "";
    if (verify_archive(path, &arc, reason, sizeof(reason)) != 0) {
        fprintf(stderr, "jap-backup: %s is corrupt (%s); nothing was "
                        "changed\n", path, reason);
        printf("result=corrupt file=%s reason=%s\n", path, reason);
        return 1;
    }
    struct entry *found = NULL;
    for (size_t i = 0; i < arc.count; i++) {
        if (strcmp(arc.entries[i].path, arc_path) == 0) found = &arc.entries[i];
    }
    if (!found || found->type == ENTRY_DIR) {
        fprintf(stderr, "jap-backup: %s is not a file in this backup\n",
                arc_path);
        archive_free(&arc);
        return 1;
    }
    char dest[1024];
    if (is_config) {
        const char *name = arc_path + 7;
        int known = 0;
        for (int i = 0; config_files[i]; i++)
            if (strcmp(name, config_files[i]) == 0) known = 1;
        if (!known) {
            fprintf(stderr, "jap-backup: refusing unknown config file %s\n",
                    arc_path);
            archive_free(&arc);
            return 1;
        }
        char raw[1024];
        snprintf(raw, sizeof(raw), "%s/etc/%s", root_prefix, name);
        normalize_absolute(raw, dest, sizeof(dest));
    } else {
        if (!home_path[0] ||
            path_join(dest, sizeof(dest), home_path, arc_path + 5) != 0) {
            fprintf(stderr, "jap-backup: cannot determine destination\n");
            archive_free(&arc);
            return 1;
        }
    }
    struct stat dest_stat;
    int exists = lstat(dest, &dest_stat) == 0;
    if (exists && found->type == ENTRY_FILE && S_ISREG(dest_stat.st_mode)) {
        char current[65];
        if (sha256_file(dest, current, NULL) == 0 &&
            strcmp(current, found->sha256) == 0) {
            printf("%s already matches the backup, nothing to do\n", dest);
            printf("result=ok file=%s path=%s dest=%s changed=no\n", path,
                   arc_path, dest);
            archive_free(&arc);
            return 0;
        }
    }
    if (exists && S_ISDIR(dest_stat.st_mode)) {
        fprintf(stderr, "jap-backup: %s is a directory, refusing\n", dest);
        archive_free(&arc);
        return 1;
    }
    if (exists && !yes) {
        char prompt[1200];
        snprintf(prompt, sizeof(prompt),
                 "%s exists and differs from the backup.\n"
                 "Type RESTORE to overwrite it, anything else aborts: ",
                 dest);
        if (confirm_word("RESTORE", prompt) != 0) {
            fprintf(stderr, "jap-backup: aborted, nothing was changed\n");
            archive_free(&arc);
            return 1;
        }
    }
    int result;
    if (found->type == ENTRY_LINK) {
        result = mkdir_parent(dest);
        if (result == 0 && parents_have_symlink(dest)) result = -1;
        if (result == 0 && exists && unlink(dest) != 0) result = -1;
        if (result == 0 && symlink(found->link, dest) != 0) result = -1;
    } else {
        result = extract_entry_data(path, found, dest);
    }
    if (result != 0) {
        fprintf(stderr, "jap-backup: cannot restore %s: %s\n", dest,
                strerror(errno));
        archive_free(&arc);
        return 1;
    }
    sync();
    printf("Restored %s\n", dest);
    printf("result=ok file=%s path=%s dest=%s changed=yes\n", path, arc_path,
           dest);
    archive_free(&arc);
    return 0;
}

int main(int argc, char **argv) {
    resolve_identity();
    if (argc < 2 || strcmp(argv[1], "--help") == 0 ||
        strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "help") == 0) {
        usage(argc < 2 ? stderr : stdout);
        return argc < 2 ? 1 : 0;
    }
    if (strcmp(argv[1], "--version") == 0 ||
        strcmp(argv[1], "version") == 0) {
        printf("JapOS jap-backup %s\n", JAP_BACKUP_VERSION);
        return 0;
    }
    if (strcmp(argv[1], "create") == 0)
        return command_create(argc - 2, argv + 2);
    if (strcmp(argv[1], "list") == 0)
        return command_list(argc - 2, argv + 2);
    if (strcmp(argv[1], "verify") == 0 && argc == 3)
        return command_verify(argv[2]);
    if (strcmp(argv[1], "show") == 0 && argc == 3)
        return command_show(argv[2]);
    if (strcmp(argv[1], "restore") == 0 && argc >= 3)
        return command_restore(argv[2], argc - 3, argv + 3);
    if (strcmp(argv[1], "restore-file") == 0 && argc >= 4)
        return command_restore_file(argv[2], argv[3], argc - 4, argv + 4);
    usage(stderr);
    return 1;
}
