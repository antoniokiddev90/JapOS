#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "japos_tls.h"
#include <sha256.h>

#define PKG_VERSION "1.0"
#define DEFAULT_REPOSITORY "https://antoniokiddev90.github.io/JapOS-repo/"
#define CONFIG_PATH "/etc/pkg.conf"
#define DB_DIR "/var/lib/pkg"
#define INDEX_PATH "/var/lib/pkg/index.txt"
#define INSTALLED_DIR "/var/lib/pkg/installed"
#define CACHE_DIR "/var/lib/pkg/cache"
#define STAGING_DIR "/var/lib/pkg/staging"
#define MAX_INDEX_SIZE (1024 * 1024)
#define MAX_PACKAGE_SIZE (64 * 1024 * 1024)
#define MAX_FILE_SIZE (32 * 1024 * 1024)
#define MAX_ENTRIES 4096

struct config {
    char repository[512];
    char ca_file[512];
    int insecure;
};
struct index_entry {
    char name[64];
    char version[64];
    char file[256];
    long long size;
    char sha256[65];
    char depends[512];
    char description[512];
};
struct installed {
    char name[64];
    char version[64];
    char description[512];
    char depends[512];
    char **files;
    char **hashes;
    int *is_config;
    size_t count;
    size_t capacity;
};
struct plan_entry {
    char source[512];
    char dest[512];
    char staged[512];
    char sha256[65];
    long long offset;
    long long size;
    int mode;
    int is_config;
    int preserve_config;
};
struct plan {
    char name[64];
    char version[64];
    char description[512];
    char depends[512];
    struct plan_entry *entries;
    size_t count;
    size_t capacity;
    int have_license;
    int have_version;
    int have_metadata;
};

static struct config cfg;
static struct index_entry *index_entries;
static size_t index_count;
static size_t index_capacity;
static char visiting[64][64];
static size_t visiting_count;

static void *xmalloc(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) {
        fprintf(stderr, "pkg: out of memory\n");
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
static void trim(char *text) {
    size_t start = 0;
    while (text[start] == ' ' || text[start] == '\t') start++;
    if (start) memmove(text, text + start, strlen(text + start) + 1);
    size_t length = strlen(text);
    while (length && (text[length - 1] == ' ' || text[length - 1] == '\t' ||
                      text[length - 1] == '\r' || text[length - 1] == '\n'))
        text[--length] = 0;
}
static int valid_name(const char *name) {
    if (!name[0] || strlen(name) >= 64) return 0;
    for (size_t i = 0; name[i]; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!islower(c) && !isdigit(c) && c != '-' && c != '_' && c != '+' && c != '.') return 0;
    }
    return isalnum((unsigned char)name[0]);
}
static int valid_version(const char *version) {
    if (!version[0] || strlen(version) >= 64) return 0;
    for (size_t i = 0; version[i]; i++) {
        unsigned char c = (unsigned char)version[i];
        if (!isalnum(c) && c != '.' && c != '-' && c != '_' && c != '+') return 0;
    }
    return isdigit((unsigned char)version[0]);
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
    if (stat(buffer, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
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
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
            char child[1024];
            snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
            remove_tree(child);
        }
        closedir(dir);
    }
    rmdir(path);
}
static void prune_parents(const char *path) {
    char buffer[1024];
    if (strlen(path) >= sizeof(buffer)) return;
    strcpy(buffer, path);
    for (;;) {
        char *slash = strrchr(buffer, '/');
        if (!slash || slash == buffer) return;
        *slash = 0;
        if (strcmp(buffer, "/usr") == 0 || strcmp(buffer, "/etc") == 0 ||
            strcmp(buffer, "/var") == 0 || strcmp(buffer, "/") == 0) return;
        if (rmdir(buffer) != 0) return;
    }
}
static int copy_file(const char *source, const char *dest, int mode) {
    if (mkdir_parent(dest) != 0) return -1;
    FILE *in = fopen(source, "rb");
    if (!in) return -1;
    char temp[1024];
    snprintf(temp, sizeof(temp), "%s.pkg-tmp", dest);
    FILE *out = fopen(temp, "wb");
    if (!out) {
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
    if (!ok || chmod(temp, mode) != 0 || rename(temp, dest) != 0) {
        unlink(temp);
        return -1;
    }
    return 0;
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
    unsigned char digest[32];
    sha256_final(&ctx, digest);
    if (failed) return -1;
    sha256_hex(digest, out);
    if (size_out) *size_out = total;
    return 0;
}
static int sha256_tar_entry(const char *path, long long offset,
                            long long size, char out[65]) {
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    if (fseek(file, (long)offset, SEEK_SET) != 0) {
        fclose(file);
        return -1;
    }
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    unsigned char buffer[8192];
    long long remaining = size;
    while (remaining > 0) {
        size_t wanted = remaining > (long long)sizeof(buffer) ?
            sizeof(buffer) : (size_t)remaining;
        size_t count = fread(buffer, 1, wanted, file);
        if (count == 0) {
            fclose(file);
            return -1;
        }
        sha256_update(&ctx, buffer, count);
        remaining -= (long long)count;
    }
    fclose(file);
    unsigned char digest[32];
    sha256_final(&ctx, digest);
    sha256_hex(digest, out);
    return 0;
}

static void load_config(void) {
    strcpy(cfg.repository, DEFAULT_REPOSITORY);
    cfg.ca_file[0] = 0;
    cfg.insecure = 0;
    FILE *file = fopen(CONFIG_PATH, "r");
    if (file) {
        char line[1024];
        while (fgets(line, sizeof(line), file)) {
            trim(line);
            if (!line[0] || line[0] == '#') continue;
            char *equal = strchr(line, '=');
            if (!equal) continue;
            *equal = 0;
            char *key = line;
            char *value = equal + 1;
            trim(key);
            trim(value);
            if (strcmp(key, "repository") == 0)
                snprintf(cfg.repository, sizeof(cfg.repository), "%s", value);
            else if (strcmp(key, "ca_file") == 0)
                snprintf(cfg.ca_file, sizeof(cfg.ca_file), "%s", value);
            else if (strcmp(key, "insecure") == 0)
                cfg.insecure = atoi(value) != 0;
        }
        fclose(file);
    }
    const char *env = getenv("PKG_REPOSITORY");
    if (env && env[0]) snprintf(cfg.repository, sizeof(cfg.repository), "%s", env);
    env = getenv("PKG_CA_FILE");
    if (env && env[0]) snprintf(cfg.ca_file, sizeof(cfg.ca_file), "%s", env);
    size_t length = strlen(cfg.repository);
    if (length && cfg.repository[length - 1] != '/' && length + 1 < sizeof(cfg.repository)) {
        cfg.repository[length] = '/';
        cfg.repository[length + 1] = 0;
    }
}
struct url {
    char host[256];
    char path[1024];
    int port;
    int secure;
};
static int parse_url(const char *text, struct url *url) {
    const char *p = text;
    url->secure = 0;
    if (strncmp(p, "http://", 7) == 0) p += 7;
    else if (strncmp(p, "https://", 8) == 0) {
        url->secure = 1;
        p += 8;
    } else return 0;
    const char *slash = strchr(p, '/');
    const char *authority_end = slash ? slash : p + strlen(p);
    const char *colon = NULL;
    for (const char *scan = p; scan < authority_end; scan++) {
        if (*scan == ':') colon = scan;
    }
    const char *host_end = colon ? colon : authority_end;
    size_t host_length = (size_t)(host_end - p);
    if (!host_length || host_length >= sizeof(url->host)) return 0;
    memcpy(url->host, p, host_length);
    url->host[host_length] = 0;
    url->port = colon ? atoi(colon + 1) : url->secure ? 443 : 80;
    if (url->port < 1 || url->port > 65535) return 0;
    snprintf(url->path, sizeof(url->path), "%s", slash ? slash : "/");
    return 1;
}
struct reader {
    int fd;
    struct japos_tls *tls;
    unsigned char buffer[8192];
    size_t position;
    size_t length;
    int eof;
};
static int send_all(int fd, struct japos_tls *tls, const void *data, size_t length) {
    const unsigned char *p = data;
    size_t done = 0;
    while (done < length) {
        ssize_t sent = tls ? japos_tls_write(tls, p + done, length - done)
                           : send(fd, p + done, length - done, MSG_NOSIGNAL);
        if (sent < 0 && errno == EAGAIN) continue;
        if (sent <= 0) return -1;
        done += (size_t)sent;
    }
    return 0;
}
static int reader_fill(struct reader *reader) {
    if (reader->position < reader->length) return 1;
    if (reader->eof) return 0;
    ssize_t count;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        count = reader->tls ? japos_tls_read(reader->tls, reader->buffer, sizeof(reader->buffer))
                            : recv(reader->fd, reader->buffer, sizeof(reader->buffer), 0);
        if (count >= 0 || errno != EAGAIN) break;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec - start.tv_sec >= 30) break;
    }
    if (count < 0) return -1;
    if (count == 0) {
        reader->eof = 1;
        return 0;
    }
    reader->position = 0;
    reader->length = (size_t)count;
    return 1;
}
static ssize_t reader_read(struct reader *reader, void *data, size_t length) {
    int filled = reader_fill(reader);
    if (filled <= 0) return filled;
    size_t available = reader->length - reader->position;
    if (length > available) length = available;
    memcpy(data, reader->buffer + reader->position, length);
    reader->position += length;
    return (ssize_t)length;
}
static int reader_line(struct reader *reader, char *line, size_t size) {
    size_t length = 0;
    while (length + 1 < size) {
        unsigned char c;
        ssize_t count = reader_read(reader, &c, 1);
        if (count < 0) return -1;
        if (count == 0) break;
        if (c == '\n') break;
        if (c != '\r') line[length++] = (char)c;
    }
    line[length] = 0;
    return (int)length;
}
static int download_once(struct url *url, const char *dest, long long max_size,
                         char *redirect, size_t redirect_size) {
    struct hostent *host = gethostbyname(url->host);
    if (!host) {
        fprintf(stderr, "pkg: cannot resolve %s: %s\n", url->host, gai_strerror(h_errno));
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)url->port);
    memcpy(&address.sin_addr, host->h_addr, sizeof(address.sin_addr));
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        fprintf(stderr, "pkg: socket: %s\n", strerror(errno));
        return -1;
    }
    struct timeval timeout = { 30, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        fprintf(stderr, "pkg: cannot connect to %s:%d: %s\n", url->host, url->port,
                strerror(errno));
        close(fd);
        return -1;
    }
    struct japos_tls tls;
    struct japos_tls *tls_ptr = NULL;
    if (url->secure) {
        struct japos_tls_options options;
        memset(&options, 0, sizeof(options));
        options.ca_file = cfg.ca_file[0] ? cfg.ca_file : NULL;
        options.server_name = url->host;
        options.alpn = "http/1.1";
        options.insecure = cfg.insecure;
        options.timeout_seconds = 30;
        if (japos_tls_client_connect(&tls, fd, &options) != 0) {
            fprintf(stderr, "pkg: %s\n", japos_tls_error(&tls));
            japos_tls_close(&tls);
            close(fd);
            return -1;
        }
        tls_ptr = &tls;
        if (cfg.insecure)
            fprintf(stderr, "pkg: warning: certificate verification disabled\n");
    }
    char request[2048];
    int request_length;
    if (url->port == (url->secure ? 443 : 80))
        request_length = snprintf(request, sizeof(request),
            "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: JapOS pkg\r\nAccept: */*\r\nConnection: close\r\n\r\n",
            url->path, url->host);
    else
        request_length = snprintf(request, sizeof(request),
            "GET %s HTTP/1.1\r\nHost: %s:%d\r\nUser-Agent: JapOS pkg\r\nAccept: */*\r\nConnection: close\r\n\r\n",
            url->path, url->host, url->port);
    if (request_length < 0 || request_length >= (int)sizeof(request) ||
        send_all(fd, tls_ptr, request, (size_t)request_length) != 0) {
        fprintf(stderr, "pkg: cannot send HTTP request\n");
        if (tls_ptr) japos_tls_close(tls_ptr);
        close(fd);
        return -1;
    }
    struct reader reader;
    memset(&reader, 0, sizeof(reader));
    reader.fd = fd;
    reader.tls = tls_ptr;
    char line[8192];
    if (reader_line(&reader, line, sizeof(line)) <= 0) {
        fprintf(stderr, "pkg: no HTTP response from %s\n", url->host);
        if (tls_ptr) japos_tls_close(tls_ptr);
        close(fd);
        return -1;
    }
    int status = 0;
    if (sscanf(line, "HTTP/%*s %d", &status) != 1) {
        fprintf(stderr, "pkg: invalid HTTP response\n");
        if (tls_ptr) japos_tls_close(tls_ptr);
        close(fd);
        return -1;
    }
    long long content_length = -1;
    int chunked = 0;
    redirect[0] = 0;
    while (reader_line(&reader, line, sizeof(line)) > 0) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *value = colon + 1;
        trim(value);
        if (strcasecmp(line, "Content-Length") == 0) content_length = strtoll(value, NULL, 10);
        else if (strcasecmp(line, "Transfer-Encoding") == 0 && strstr(value, "chunked"))
            chunked = 1;
        else if (strcasecmp(line, "Location") == 0)
            snprintf(redirect, redirect_size, "%s", value);
    }
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
        if (tls_ptr) japos_tls_close(tls_ptr);
        close(fd);
        return redirect[0] ? 1 : -1;
    }
    if (status < 200 || status >= 300) {
        if (status != 404)
            fprintf(stderr, "pkg: HTTP error %d for %s\n", status, url->path);
        if (tls_ptr) japos_tls_close(tls_ptr);
        close(fd);
        return status == 404 ? -2 : -1;
    }
    if (content_length > max_size) {
        fprintf(stderr, "pkg: download too large (%lld bytes)\n", content_length);
        if (tls_ptr) japos_tls_close(tls_ptr);
        close(fd);
        return -1;
    }
    if (mkdir_parent(dest) != 0) {
        fprintf(stderr, "pkg: cannot create %s\n", dest);
        if (tls_ptr) japos_tls_close(tls_ptr);
        close(fd);
        return -1;
    }
    char temp[1024];
    snprintf(temp, sizeof(temp), "%s.part", dest);
    FILE *out = fopen(temp, "wb");
    if (!out) {
        fprintf(stderr, "pkg: cannot create %s: %s\n", temp, strerror(errno));
        if (tls_ptr) japos_tls_close(tls_ptr);
        close(fd);
        return -1;
    }
    long long total = 0;
    int failed = 0;
    unsigned char buffer[8192];
    if (chunked) {
        for (;;) {
            char chunk_line[128];
            if (reader_line(&reader, chunk_line, sizeof(chunk_line)) < 0) {
                failed = 1;
                break;
            }
            long chunk = strtol(chunk_line, NULL, 16);
            if (chunk < 0 || total + chunk > max_size) {
                failed = 1;
                break;
            }
            if (chunk == 0) {
                while (reader_line(&reader, chunk_line, sizeof(chunk_line)) > 0) {
                }
                break;
            }
            long remaining = chunk;
            while (remaining > 0) {
                size_t wanted = remaining > (long)sizeof(buffer) ? sizeof(buffer) : (size_t)remaining;
                ssize_t count = reader_read(&reader, buffer, wanted);
                if (count <= 0 || fwrite(buffer, 1, (size_t)count, out) != (size_t)count) {
                    failed = 1;
                    break;
                }
                total += count;
                remaining -= count;
            }
            if (failed) break;
            char ending[8];
            if (reader_line(&reader, ending, sizeof(ending)) < 0) {
                failed = 1;
                break;
            }
        }
    } else {
        long long remaining = content_length;
        while (content_length < 0 || remaining > 0) {
            size_t wanted = sizeof(buffer);
            if (content_length >= 0 && remaining < (long long)wanted) wanted = (size_t)remaining;
            ssize_t count = reader_read(&reader, buffer, wanted);
            if (count < 0) {
                failed = 1;
                break;
            }
            if (count == 0) break;
            if (total + count > max_size || fwrite(buffer, 1, (size_t)count, out) != (size_t)count) {
                failed = 1;
                break;
            }
            total += count;
            if (content_length >= 0) remaining -= count;
        }
        if (content_length >= 0 && total != content_length) failed = 1;
    }
    if (fclose(out) != 0) failed = 1;
    if (tls_ptr) japos_tls_close(tls_ptr);
    close(fd);
    if (failed) {
        unlink(temp);
        fprintf(stderr, "pkg: download failed\n");
        return -1;
    }
    if (rename(temp, dest) != 0) {
        unlink(temp);
        fprintf(stderr, "pkg: cannot save %s: %s\n", dest, strerror(errno));
        return -1;
    }
    return 0;
}
static int download(const char *url_text, const char *dest, long long max_size) {
    struct url url;
    if (!parse_url(url_text, &url)) {
        fprintf(stderr, "pkg: invalid URL: %s\n", url_text);
        return -1;
    }
    for (int i = 0; i <= 5; i++) {
        char redirect[1024];
        int result = download_once(&url, dest, max_size, redirect, sizeof(redirect));
        if (result == 0) return 0;
        if (result < 0) return result;
        if (strncmp(redirect, "http://", 7) == 0 || strncmp(redirect, "https://", 8) == 0) {
            if (!parse_url(redirect, &url)) return -1;
        } else if (redirect[0] == '/') {
            snprintf(url.path, sizeof(url.path), "%s", redirect);
        } else {
            char *slash = strrchr(url.path, '/');
            if (slash) slash[1] = 0;
            else strcpy(url.path, "/");
            strncat(url.path, redirect, sizeof(url.path) - strlen(url.path) - 1);
        }
    }
    fprintf(stderr, "pkg: too many redirects\n");
    return -1;
}
static int base64_value(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}
static int decode_base64_file(const char *source, const char *dest, long long max_size) {
    FILE *in = fopen(source, "rb");
    if (!in) return -1;
    char temp[1024];
    snprintf(temp, sizeof(temp), "%s.part", dest);
    FILE *out = fopen(temp, "wb");
    if (!out) {
        fclose(in);
        return -1;
    }
    int group[4];
    int group_count = 0;
    int padding = 0;
    int failed = 0;
    long long total = 0;
    int c;
    while ((c = fgetc(in)) != EOF) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c == '=') {
            padding++;
            group[group_count++] = 0;
        } else {
            int value = base64_value(c);
            if (value < 0 || padding > 0) {
                failed = 1;
                break;
            }
            group[group_count++] = value;
        }
        if (group_count == 4) {
            unsigned char bytes[3];
            bytes[0] = (unsigned char)((group[0] << 2) | (group[1] >> 4));
            bytes[1] = (unsigned char)(((group[1] & 15) << 4) | (group[2] >> 2));
            bytes[2] = (unsigned char)(((group[2] & 3) << 6) | group[3]);
            int count = 3 - padding;
            if (count < 1 || total + count > max_size ||
                fwrite(bytes, 1, (size_t)count, out) != (size_t)count) {
                failed = 1;
                break;
            }
            total += count;
            group_count = 0;
            if (padding > 0) break;
        }
    }
    if (group_count != 0) failed = 1;
    if (fclose(in) != 0) failed = 1;
    if (fclose(out) != 0) failed = 1;
    if (failed) {
        unlink(temp);
        return -1;
    }
    if (rename(temp, dest) != 0) {
        unlink(temp);
        return -1;
    }
    return 0;
}
static int append_file(const char *source, FILE *out) {
    FILE *in = fopen(source, "rb");
    if (!in) return -1;
    char buffer[8192];
    size_t count;
    int failed = 0;
    while ((count = fread(buffer, 1, sizeof(buffer), in)) > 0) {
        if (fwrite(buffer, 1, count, out) != count) {
            failed = 1;
            break;
        }
    }
    if (ferror(in)) failed = 1;
    if (fclose(in) != 0) failed = 1;
    return failed ? -1 : 0;
}
static int download_encoded(const char *url, const char *cache_path, long long encoded_max) {
    char encoded_url[1600];
    char encoded_path[1088];
    snprintf(encoded_url, sizeof(encoded_url), "%s.b64", url);
    snprintf(encoded_path, sizeof(encoded_path), "%s.b64", cache_path);
    if (download(encoded_url, encoded_path, encoded_max) == 0) {
        int result = decode_base64_file(encoded_path, cache_path, MAX_PACKAGE_SIZE);
        unlink(encoded_path);
        return result;
    }
    FILE *out = fopen(encoded_path, "wb");
    if (!out) return -1;
    int parts = 0;
    int failed = 0;
    for (int i = 0; i < 100; i++) {
        char part_url[1616];
        char part_path[1104];
        snprintf(part_url, sizeof(part_url), "%s.b64.%02d", url, i);
        snprintf(part_path, sizeof(part_path), "%s.b64.%02d", cache_path, i);
        int result = download(part_url, part_path, encoded_max);
        if (result == -2) break;
        if (result != 0 || append_file(part_path, out) != 0) {
            unlink(part_path);
            failed = 1;
            break;
        }
        unlink(part_path);
        parts++;
    }
    if (fclose(out) != 0) failed = 1;
    if (failed || parts == 0) {
        unlink(encoded_path);
        return -1;
    }
    int result = decode_base64_file(encoded_path, cache_path, MAX_PACKAGE_SIZE);
    unlink(encoded_path);
    return result;
}
static int ensure_dirs(void) {
    if (mkdir_p(DB_DIR, 0755) != 0 || mkdir_p(INSTALLED_DIR, 0755) != 0 ||
        mkdir_p(CACHE_DIR, 0755) != 0 || mkdir_p(STAGING_DIR, 0755) != 0) {
        fprintf(stderr, "pkg: cannot create %s: %s\n", DB_DIR, strerror(errno));
        return -1;
    }
    return 0;
}
static int require_root(void) {
    if (getuid() != 0) {
        fprintf(stderr, "pkg: this command must run as root\n");
        return -1;
    }
    return ensure_dirs();
}
static int parse_index_file(const char *path, int quiet) {
    FILE *file = fopen(path, "r");
    if (!file) {
        if (!quiet)
            fprintf(stderr, "pkg: no package index, run pkg update first\n");
        return -1;
    }
    index_count = 0;
    char line[4096];
    int line_number = 0;
    while (fgets(line, sizeof(line), file)) {
        line_number++;
        trim(line);
        if (!line[0] || line[0] == '#') continue;
        char *fields[7];
        int field_count = 0;
        char *cursor = line;
        fields[field_count++] = cursor;
        for (char *p = line; *p && field_count < 7; p++) {
            if (*p == '|') {
                *p = 0;
                fields[field_count++] = p + 1;
            }
        }
        if (field_count != 7) {
            fprintf(stderr, "pkg: invalid index line %d\n", line_number);
            fclose(file);
            return -1;
        }
        for (int i = 0; i < 7; i++) trim(fields[i]);
        struct index_entry entry;
        memset(&entry, 0, sizeof(entry));
        snprintf(entry.name, sizeof(entry.name), "%s", fields[0]);
        snprintf(entry.version, sizeof(entry.version), "%s", fields[1]);
        snprintf(entry.file, sizeof(entry.file), "%s", fields[2]);
        entry.size = strtoll(fields[3], NULL, 10);
        snprintf(entry.sha256, sizeof(entry.sha256), "%s", fields[4]);
        snprintf(entry.depends, sizeof(entry.depends), "%s", fields[5]);
        snprintf(entry.description, sizeof(entry.description), "%s", fields[6]);
        if (!valid_name(entry.name) || !valid_version(entry.version) ||
            strchr(entry.file, '/') || strstr(entry.file, "..") ||
            strlen(entry.file) < 5 || strcmp(entry.file + strlen(entry.file) - 4, ".tar") != 0 ||
            entry.size <= 0 || entry.size > MAX_PACKAGE_SIZE || strlen(entry.sha256) != 64) {
            fprintf(stderr, "pkg: invalid index entry for %s\n", entry.name);
            fclose(file);
            return -1;
        }
        for (int i = 0; i < 64; i++) {
            if (!isxdigit((unsigned char)entry.sha256[i])) {
                fprintf(stderr, "pkg: invalid SHA-256 in index for %s\n", entry.name);
                fclose(file);
                return -1;
            }
            entry.sha256[i] = (char)tolower((unsigned char)entry.sha256[i]);
        }
        if (index_count == index_capacity) {
            index_capacity = index_capacity ? index_capacity * 2 : 64;
            index_entries = realloc(index_entries, index_capacity * sizeof(*index_entries));
            if (!index_entries) {
                fprintf(stderr, "pkg: out of memory\n");
                fclose(file);
                return -1;
            }
        }
        index_entries[index_count++] = entry;
    }
    fclose(file);
    return 0;
}
static struct index_entry *find_index(const char *name) {
    struct index_entry *best = NULL;
    for (size_t i = 0; i < index_count; i++) {
        if (strcmp(index_entries[i].name, name) == 0 &&
            (!best || version_compare(index_entries[i].version, best->version) > 0))
            best = &index_entries[i];
    }
    return best;
}
static void free_installed(struct installed *pkg) {
    for (size_t i = 0; i < pkg->count; i++) {
        free(pkg->files[i]);
        free(pkg->hashes[i]);
    }
    free(pkg->files);
    free(pkg->hashes);
    free(pkg->is_config);
    memset(pkg, 0, sizeof(*pkg));
}
static int load_installed(const char *name, struct installed *pkg) {
    memset(pkg, 0, sizeof(*pkg));
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.db", INSTALLED_DIR, name);
    FILE *file = fopen(path, "r");
    if (!file) return -1;
    char line[4096];
    while (fgets(line, sizeof(line), file)) {
        trim(line);
        if (!line[0] || line[0] == '#') continue;
        if (strncmp(line, "name=", 5) == 0) snprintf(pkg->name, sizeof(pkg->name), "%s", line + 5);
        else if (strncmp(line, "version=", 8) == 0)
            snprintf(pkg->version, sizeof(pkg->version), "%s", line + 8);
        else if (strncmp(line, "description=", 12) == 0)
            snprintf(pkg->description, sizeof(pkg->description), "%s", line + 12);
        else if (strncmp(line, "depends=", 8) == 0)
            snprintf(pkg->depends, sizeof(pkg->depends), "%s", line + 8);
        else if (strncmp(line, "file=", 5) == 0 || strncmp(line, "config=", 7) == 0) {
            int is_config = line[0] == 'c';
            char *value = line + (is_config ? 7 : 5);
            char *space = strchr(value, ' ');
            char hash[65] = "";
            if (space) {
                *space = 0;
                snprintf(hash, sizeof(hash), "%s", space + 1);
                trim(hash);
            }
            if (pkg->count == pkg->capacity) {
                pkg->capacity = pkg->capacity ? pkg->capacity * 2 : 32;
                pkg->files = realloc(pkg->files, pkg->capacity * sizeof(char *));
                pkg->hashes = realloc(pkg->hashes, pkg->capacity * sizeof(char *));
                pkg->is_config = realloc(pkg->is_config, pkg->capacity * sizeof(int));
                if (!pkg->files || !pkg->hashes || !pkg->is_config) {
                    fclose(file);
                    return -1;
                }
            }
            pkg->files[pkg->count] = xstrdup(value);
            pkg->hashes[pkg->count] = xstrdup(hash);
            pkg->is_config[pkg->count] = is_config;
            pkg->count++;
        }
    }
    fclose(file);
    if (!pkg->name[0]) snprintf(pkg->name, sizeof(pkg->name), "%s", name);
    return 0;
}
static int save_installed(struct installed *pkg) {
    char path[1024];
    char temp[1024];
    snprintf(path, sizeof(path), "%s/%s.db", INSTALLED_DIR, pkg->name);
    snprintf(temp, sizeof(temp), "%s.tmp", path);
    FILE *file = fopen(temp, "w");
    if (!file) return -1;
    fprintf(file, "name=%s\nversion=%s\ndescription=%s\ndepends=%s\n",
            pkg->name, pkg->version, pkg->description, pkg->depends);
    for (size_t i = 0; i < pkg->count; i++)
        fprintf(file, "%s=%s %s\n", pkg->is_config[i] ? "config" : "file",
                pkg->files[i], pkg->hashes[i]);
    if (fclose(file) != 0 || rename(temp, path) != 0) {
        unlink(temp);
        return -1;
    }
    return 0;
}
static int list_installed_names(char names[][64], size_t max_names) {
    DIR *dir = opendir(INSTALLED_DIR);
    if (!dir) return 0;
    size_t count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && count < max_names) {
        size_t length = strlen(entry->d_name);
        if (length > 3 && strcmp(entry->d_name + length - 3, ".db") == 0) {
            size_t name_length = length - 3;
            if (name_length >= 64) continue;
            memcpy(names[count], entry->d_name, name_length);
            names[count][name_length] = 0;
            count++;
        }
    }
    closedir(dir);
    for (size_t i = 0; i < count; i++) {
        for (size_t j = i + 1; j < count; j++) {
            if (strcmp(names[i], names[j]) > 0) {
                char temp[64];
                strcpy(temp, names[i]);
                strcpy(names[i], names[j]);
                strcpy(names[j], temp);
            }
        }
    }
    return (int)count;
}
static long long tar_number(const char *field, size_t length) {
    char buffer[32];
    if (length >= sizeof(buffer)) return -1;
    memcpy(buffer, field, length);
    buffer[length] = 0;
    char *end = NULL;
    long long value = strtoll(buffer, &end, 8);
    if (end == buffer) return 0;
    return value;
}
static int tar_checksum_ok(const unsigned char *header) {
    long long stored = tar_number((const char *)header + 148, 8);
    long long sum = 0;
    long long signed_sum = 0;
    for (int i = 0; i < 512; i++) {
        unsigned char c = i >= 148 && i < 156 ? ' ' : header[i];
        sum += c;
        signed_sum += (signed char)c;
    }
    return stored == sum || stored == signed_sum;
}
static int safe_relative_path(const char *path) {
    if (!path[0] || path[0] == '/' || strlen(path) >= 512) return 0;
    const char *p = path;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t length = slash ? (size_t)(slash - p) : strlen(p);
        if (length == 0 || (length == 1 && p[0] == '.') ||
            (length == 2 && p[0] == '.' && p[1] == '.')) return 0;
        if (!slash) break;
        p = slash + 1;
        if (!*p) break;
    }
    return 1;
}
static int read_metadata_text(FILE *tar, long long offset, long long size,
                              char *buffer, size_t buffer_size) {
    if (size < 0 || size >= (long long)buffer_size) return -1;
    if (fseek(tar, (long)offset, SEEK_SET) != 0) return -1;
    if (size > 0 && fread(buffer, 1, (size_t)size, tar) != (size_t)size) return -1;
    buffer[size] = 0;
    return 0;
}
static void parse_key_values(char *text, struct plan *plan) {
    char *cursor = text;
    while (*cursor) {
        char *line_end = strchr(cursor, '\n');
        if (line_end) *line_end = 0;
        trim(cursor);
        char *equal = strchr(cursor, '=');
        if (equal) {
            *equal = 0;
            char *key = cursor;
            char *value = equal + 1;
            trim(key);
            trim(value);
            if (strcmp(key, "name") == 0) snprintf(plan->name, sizeof(plan->name), "%s", value);
            else if (strcmp(key, "version") == 0)
                snprintf(plan->version, sizeof(plan->version), "%s", value);
            else if (strcmp(key, "description") == 0)
                snprintf(plan->description, sizeof(plan->description), "%s", value);
            else if (strcmp(key, "depends") == 0)
                snprintf(plan->depends, sizeof(plan->depends), "%s", value);
        }
        if (!line_end) break;
        cursor = line_end + 1;
    }
}
static int dest_for_source(const char *source, const char *pkg_name,
                           char *dest, size_t dest_size, int *is_config, int *mode) {
    *is_config = 0;
    *mode = 0644;
    if (strncmp(source, "bin/", 4) == 0 && source[4]) {
        *mode = 0755;
        snprintf(dest, dest_size, "/usr/bin/%s", source + 4);
    } else if (strncmp(source, "lib/", 4) == 0 && source[4]) {
        snprintf(dest, dest_size, "/usr/lib/%s", source + 4);
    } else if (strncmp(source, "cfg/", 4) == 0 && source[4]) {
        *is_config = 1;
        snprintf(dest, dest_size, "/etc/%s/%s", pkg_name, source + 4);
    } else if (strncmp(source, "licenses/", 9) == 0 && source[9]) {
        snprintf(dest, dest_size, "/usr/share/licenses/%s/%s", pkg_name, source + 9);
    } else if (strncmp(source, "share/", 6) == 0 && source[6]) {
        snprintf(dest, dest_size, "/usr/share/%s/%s", pkg_name, source + 6);
    } else return 0;
    return safe_relative_path(dest + 1);
}
static int build_plan(const char *tar_path, const char *expected_name,
                      const char *expected_version, struct plan *plan) {
    memset(plan, 0, sizeof(*plan));
    FILE *tar = fopen(tar_path, "rb");
    if (!tar) {
        fprintf(stderr, "pkg: cannot open %s: %s\n", tar_path, strerror(errno));
        return -1;
    }
    char version_text[256] = "";
    char metadata_text[4096] = "";
    long long total_size = 0;
    int zero_blocks = 0;
    for (;;) {
        long long header_offset = ftell(tar);
        unsigned char header[512];
        size_t got = fread(header, 1, 512, tar);
        if (got == 0) break;
        if (got != 512) {
            fprintf(stderr, "pkg: truncated tar file\n");
            fclose(tar);
            return -1;
        }
        int all_zero = 1;
        for (int i = 0; i < 512; i++) if (header[i]) all_zero = 0;
        if (all_zero) {
            zero_blocks++;
            if (zero_blocks >= 2) break;
            continue;
        }
        zero_blocks = 0;
        if (!tar_checksum_ok(header)) {
            fprintf(stderr, "pkg: invalid tar header checksum\n");
            fclose(tar);
            return -1;
        }
        if (memcmp(header + 257, "ustar", 5) != 0) {
            fprintf(stderr, "pkg: package is not a ustar archive\n");
            fclose(tar);
            return -1;
        }
        char name[512];
        char prefix[156];
        memcpy(name, header, 100);
        name[100] = 0;
        memcpy(prefix, header + 345, 155);
        prefix[155] = 0;
        char full[512];
        if (prefix[0]) snprintf(full, sizeof(full), "%s/%s", prefix, name);
        else snprintf(full, sizeof(full), "%s", name);
        char *source = full;
        if (strncmp(source, "./", 2) == 0) source += 2;
        long long size = tar_number((const char *)header + 124, 12);
        long long mode = tar_number((const char *)header + 100, 8);
        char type = (char)header[156];
        long long data_offset = header_offset + 512;
        long long padded = (size + 511) / 512 * 512;
        if (size < 0 || size > MAX_FILE_SIZE || total_size + size > MAX_PACKAGE_SIZE) {
            fprintf(stderr, "pkg: package file too large: %s\n", source);
            fclose(tar);
            return -1;
        }
        total_size += size;
        int is_dir = type == '5' || (type == 0 && source[0] && source[strlen(source) - 1] == '/');
        size_t source_length = strlen(source);
        while (source_length > 1 && source[source_length - 1] == '/')
            source[--source_length] = 0;
        if (type != 0 && type != '0' && type != '5') {
            fprintf(stderr, "pkg: unsupported tar entry type %c for %s\n",
                    type ? type : '?', source);
            fclose(tar);
            return -1;
        }
        if (!safe_relative_path(source)) {
            fprintf(stderr, "pkg: unsafe path in package: %s\n", source);
            fclose(tar);
            return -1;
        }
        if (!is_dir) {
            if (strcmp(source, "version.txt") == 0) {
                if (read_metadata_text(tar, data_offset, size, version_text,
                                       sizeof(version_text)) != 0) {
                    fprintf(stderr, "pkg: invalid version.txt\n");
                    fclose(tar);
                    return -1;
                }
                trim(version_text);
                plan->have_version = 1;
            } else if (strcmp(source, "package.txt") == 0) {
                if (read_metadata_text(tar, data_offset, size, metadata_text,
                                       sizeof(metadata_text)) != 0) {
                    fprintf(stderr, "pkg: invalid package.txt\n");
                    fclose(tar);
                    return -1;
                }
                plan->have_metadata = 1;
            } else {
                if (plan->count >= MAX_ENTRIES) {
                    fprintf(stderr, "pkg: too many files in package\n");
                    fclose(tar);
                    return -1;
                }
                if (plan->count == plan->capacity) {
                    plan->capacity = plan->capacity ? plan->capacity * 2 : 32;
                    plan->entries = realloc(plan->entries,
                                            plan->capacity * sizeof(*plan->entries));
                    if (!plan->entries) {
                        fprintf(stderr, "pkg: out of memory\n");
                        fclose(tar);
                        return -1;
                    }
                }
                struct plan_entry *entry = &plan->entries[plan->count];
                memset(entry, 0, sizeof(*entry));
                snprintf(entry->source, sizeof(entry->source), "%s", source);
                entry->offset = data_offset;
                entry->size = size;
                entry->mode = mode ? (int)(mode & 0777) : 0644;
                plan->count++;
                if (strncmp(source, "licenses/", 9) == 0 && source[9])
                    plan->have_license = 1;
            }
        }
        if (fseek(tar, (long)(data_offset + padded), SEEK_SET) != 0) {
            fprintf(stderr, "pkg: truncated tar file\n");
            fclose(tar);
            return -1;
        }
    }
    fclose(tar);
    if (!plan->have_license) {
        fprintf(stderr, "pkg: package has no licenses/*.txt file\n");
        return -1;
    }
    if (!plan->have_version || !valid_version(version_text)) {
        fprintf(stderr, "pkg: package has no valid version.txt\n");
        return -1;
    }
    if (plan->have_metadata) parse_key_values(metadata_text, plan);
    if (!plan->name[0]) snprintf(plan->name, sizeof(plan->name), "%s", expected_name);
    if (!plan->version[0]) snprintf(plan->version, sizeof(plan->version), "%s", version_text);
    if (strcmp(plan->name, expected_name) != 0 ||
        strcmp(plan->version, expected_version) != 0 ||
        strcmp(version_text, expected_version) != 0) {
        fprintf(stderr, "pkg: package metadata does not match index (%s %s)\n",
                plan->name, plan->version);
        return -1;
    }
    for (size_t i = 0; i < plan->count; i++) {
        struct plan_entry *entry = &plan->entries[i];
        int default_mode = 0644;
        if (!dest_for_source(entry->source, plan->name, entry->dest,
                             sizeof(entry->dest), &entry->is_config, &default_mode)) {
            fprintf(stderr, "pkg: file outside allowed package directories: %s\n",
                    entry->source);
            return -1;
        }
        if (strncmp(entry->source, "bin/", 4) == 0) entry->mode = 0755;
        else if (entry->mode & 0111) entry->mode = 0755;
        else entry->mode = default_mode;
        for (size_t j = 0; j < i; j++) {
            if (strcmp(plan->entries[j].dest, entry->dest) == 0) {
                fprintf(stderr, "pkg: duplicate file in package: %s\n", entry->source);
                return -1;
            }
        }
    }
    return 0;
}
static void free_plan(struct plan *plan) {
    free(plan->entries);
    memset(plan, 0, sizeof(*plan));
}
static int stage_plan(const char *tar_path, struct plan *plan) {
    char stage_dir[1024];
    snprintf(stage_dir, sizeof(stage_dir), "%s/%s", STAGING_DIR, plan->name);
    remove_tree(stage_dir);
    if (mkdir_p(stage_dir, 0755) != 0) return -1;
    FILE *tar = fopen(tar_path, "rb");
    if (!tar) return -1;
    for (size_t i = 0; i < plan->count; i++) {
        struct plan_entry *entry = &plan->entries[i];
        snprintf(entry->staged, sizeof(entry->staged), "%s/%zu", stage_dir, i);
        if (fseek(tar, (long)entry->offset, SEEK_SET) != 0) {
            fclose(tar);
            return -1;
        }
        FILE *out = fopen(entry->staged, "wb");
        if (!out) {
            fclose(tar);
            return -1;
        }
        struct sha256_ctx ctx;
        sha256_init(&ctx);
        long long remaining = entry->size;
        unsigned char buffer[8192];
        int failed = 0;
        while (remaining > 0) {
            size_t wanted = remaining > (long long)sizeof(buffer) ? sizeof(buffer)
                                                                  : (size_t)remaining;
            size_t count = fread(buffer, 1, wanted, tar);
            if (count == 0 || fwrite(buffer, 1, count, out) != count) {
                failed = 1;
                break;
            }
            sha256_update(&ctx, buffer, count);
            remaining -= (long long)count;
        }
        if (fclose(out) != 0) failed = 1;
        unsigned char digest[32];
        sha256_final(&ctx, digest);
        sha256_hex(digest, entry->sha256);
        if (failed || chmod(entry->staged, entry->mode) != 0) {
            fclose(tar);
            return -1;
        }
    }
    fclose(tar);
    return 0;
}
static int file_owned_by_other(const char *dest, const char *self_name, char *owner, size_t size) {
    static char names[512][64];
    int count = list_installed_names(names, 512);
    for (int i = 0; i < count; i++) {
        if (strcmp(names[i], self_name) == 0) continue;
        struct installed other;
        if (load_installed(names[i], &other) != 0) continue;
        int found = 0;
        for (size_t j = 0; j < other.count; j++)
            if (strcmp(other.files[j], dest) == 0) found = 1;
        free_installed(&other);
        if (found) {
            snprintf(owner, size, "%s", names[i]);
            return 1;
        }
    }
    return 0;
}
static const char *installed_hash(struct installed *pkg, const char *dest, int *is_config) {
    for (size_t i = 0; i < pkg->count; i++) {
        if (strcmp(pkg->files[i], dest) == 0) {
            if (is_config) *is_config = pkg->is_config[i];
            return pkg->hashes[i];
        }
    }
    return NULL;
}
static int install_entry(struct index_entry *index, int force);
static int install_dependencies(const char *depends) {
    if (!depends[0] || strcmp(depends, "-") == 0) return 0;
    char buffer[512];
    snprintf(buffer, sizeof(buffer), "%s", depends);
    char *cursor = buffer;
    while (*cursor) {
        char *comma = strchr(cursor, ',');
        if (comma) *comma = 0;
        trim(cursor);
        if (cursor[0]) {
            if (!valid_name(cursor)) {
                fprintf(stderr, "pkg: invalid dependency: %s\n", cursor);
                return -1;
            }
            struct installed existing;
            int have = load_installed(cursor, &existing) == 0;
            if (have) free_installed(&existing);
            if (!have) {
                struct index_entry *dep = find_index(cursor);
                if (!dep) {
                    fprintf(stderr, "pkg: dependency not in index: %s\n", cursor);
                    return -1;
                }
                printf("Installing dependency %s %s\n", dep->name, dep->version);
                if (install_entry(dep, 0) != 0) return -1;
            }
        }
        if (!comma) break;
        cursor = comma + 1;
    }
    return 0;
}
static int install_entry(struct index_entry *index, int force) {
    for (size_t i = 0; i < visiting_count; i++) {
        if (strcmp(visiting[i], index->name) == 0) {
            fprintf(stderr, "pkg: dependency cycle at %s\n", index->name);
            return -1;
        }
    }
    if (visiting_count >= 64) {
        fprintf(stderr, "pkg: dependency chain too deep\n");
        return -1;
    }
    strcpy(visiting[visiting_count++], index->name);
    int result = -1;
    struct installed old;
    int have_old = load_installed(index->name, &old) == 0;
    if (have_old && !force && version_compare(old.version, index->version) >= 0) {
        printf("%s %s is already installed\n", index->name, old.version);
        result = 0;
        goto done;
    }
    if (install_dependencies(index->depends) != 0) goto done;
    char cache_path[1024];
    snprintf(cache_path, sizeof(cache_path), "%s/%s", CACHE_DIR, index->file);
    char url[1536];
    snprintf(url, sizeof(url), "%spackages/%s", cfg.repository, index->file);
    char cached_digest[65];
    long long cached_size = 0;
    int cache_valid = sha256_file(cache_path, cached_digest, &cached_size) == 0 &&
                      cached_size == index->size &&
                      strcmp(cached_digest, index->sha256) == 0;
    int download_result = 0;
    if (cache_valid) {
        printf("Using cached %s %s (SHA-256 verified)\n", index->name, index->version);
    } else {
        printf("Downloading %s %s from %s\n", index->name, index->version, cfg.repository);
        download_result = download(url, cache_path, MAX_PACKAGE_SIZE);
    }
    if (download_result == -2) {
        long long encoded_max = (index->size / 3 + 2) * 4 + index->size / 57 + 4096;
        if (download_encoded(url, cache_path, encoded_max) != 0) {
            fprintf(stderr, "pkg: HTTP error 404 for packages/%s and no usable .b64 fallback\n",
                    index->file);
            goto done;
        }
    } else if (download_result != 0) {
        goto done;
    }
    char digest[65];
    long long downloaded_size = 0;
    if (sha256_file(cache_path, digest, &downloaded_size) != 0) {
        fprintf(stderr, "pkg: cannot hash downloaded package\n");
        goto done;
    }
    if (downloaded_size != index->size || strcmp(digest, index->sha256) != 0) {
        fprintf(stderr, "pkg: SHA-256 mismatch for %s, refusing to install\n", index->file);
        fprintf(stderr, "pkg: expected %s (%lld bytes)\n", index->sha256, index->size);
        fprintf(stderr, "pkg: got      %s (%lld bytes)\n", digest, downloaded_size);
        unlink(cache_path);
        goto done;
    }
    struct plan plan;
    if (build_plan(cache_path, index->name, index->version, &plan) != 0) {
        free_plan(&plan);
        goto done;
    }
    if (!plan.description[0])
        snprintf(plan.description, sizeof(plan.description), "%s", index->description);
    if (!plan.depends[0])
        snprintf(plan.depends, sizeof(plan.depends), "%s", index->depends);
    for (size_t i = 0; i < plan.count; i++) {
        struct plan_entry *entry = &plan.entries[i];
        char owner[64];
        if (file_owned_by_other(entry->dest, plan.name, owner, sizeof(owner))) {
            fprintf(stderr, "pkg: %s is already owned by package %s\n", entry->dest, owner);
            free_plan(&plan);
            goto done;
        }
        struct stat st;
        if (lstat(entry->dest, &st) == 0) {
            int old_is_config = 0;
            const char *old_hash = have_old ? installed_hash(&old, entry->dest, &old_is_config)
                                            : NULL;
            if (!old_hash && !entry->is_config) {
                char current_hash[65];
                char entry_hash[65];
                if (sha256_file(entry->dest, current_hash, NULL) != 0 ||
                    sha256_tar_entry(cache_path, entry->offset, entry->size,
                                     entry_hash) != 0 ||
                    strcmp(current_hash, entry_hash) != 0) {
                    fprintf(stderr, "pkg: %s already exists and is not owned by %s\n",
                            entry->dest, plan.name);
                    free_plan(&plan);
                    goto done;
                }
                printf("Adopting identical existing file %s\n", entry->dest);
            }
            if (entry->is_config) {
                char current_hash[65];
                if (sha256_file(entry->dest, current_hash, NULL) == 0 &&
                    (!old_hash || strcmp(current_hash, old_hash) != 0))
                    entry->preserve_config = 1;
            }
        }
    }
    if (stage_plan(cache_path, &plan) != 0) {
        fprintf(stderr, "pkg: cannot extract package %s\n", index->name);
        char stage_dir[1024];
        snprintf(stage_dir, sizeof(stage_dir), "%s/%s", STAGING_DIR, plan.name);
        remove_tree(stage_dir);
        free_plan(&plan);
        goto done;
    }
    for (size_t i = 0; i < plan.count; i++) {
        struct plan_entry *entry = &plan.entries[i];
        if (entry->is_config && entry->preserve_config) {
            struct stat st;
            if (lstat(entry->dest, &st) == 0) {
                char current_hash[65];
                if (sha256_file(entry->dest, current_hash, NULL) == 0 &&
                    strcmp(current_hash, entry->sha256) != 0) {
                    char pkgnew[1024];
                    snprintf(pkgnew, sizeof(pkgnew), "%s.pkgnew", entry->dest);
                    if (copy_file(entry->staged, pkgnew, entry->mode) != 0) {
                        fprintf(stderr, "pkg: cannot install %s\n", pkgnew);
                        free_plan(&plan);
                        goto done;
                    }
                    printf("Preserved edited config %s, new version saved as %s\n",
                           entry->dest, pkgnew);
                    continue;
                }
            }
        }
        if (copy_file(entry->staged, entry->dest, entry->mode) != 0) {
            fprintf(stderr, "pkg: cannot install %s: %s\n", entry->dest, strerror(errno));
            free_plan(&plan);
            goto done;
        }
    }
    if (have_old) {
        for (size_t i = 0; i < old.count; i++) {
            int still_present = 0;
            for (size_t j = 0; j < plan.count; j++)
                if (strcmp(plan.entries[j].dest, old.files[i]) == 0) still_present = 1;
            if (still_present) continue;
            if (old.is_config[i]) {
                char current_hash[65];
                if (sha256_file(old.files[i], current_hash, NULL) == 0 &&
                    strcmp(current_hash, old.hashes[i]) != 0) {
                    printf("Preserved edited config %s\n", old.files[i]);
                    continue;
                }
            }
            unlink(old.files[i]);
            prune_parents(old.files[i]);
        }
    }
    struct installed record;
    memset(&record, 0, sizeof(record));
    snprintf(record.name, sizeof(record.name), "%s", plan.name);
    snprintf(record.version, sizeof(record.version), "%s", plan.version);
    snprintf(record.description, sizeof(record.description), "%s", plan.description);
    snprintf(record.depends, sizeof(record.depends), "%s", plan.depends);
    record.count = plan.count;
    record.capacity = plan.count;
    record.files = xmalloc(record.count * sizeof(char *));
    record.hashes = xmalloc(record.count * sizeof(char *));
    record.is_config = xmalloc(record.count * sizeof(int));
    for (size_t i = 0; i < plan.count; i++) {
        record.files[i] = xstrdup(plan.entries[i].dest);
        record.hashes[i] = xstrdup(plan.entries[i].sha256);
        record.is_config[i] = plan.entries[i].is_config;
    }
    if (save_installed(&record) != 0) {
        fprintf(stderr, "pkg: cannot record installed package %s\n", plan.name);
        free_installed(&record);
        free_plan(&plan);
        goto done;
    }
    free_installed(&record);
    char stage_dir[1024];
    snprintf(stage_dir, sizeof(stage_dir), "%s/%s", STAGING_DIR, plan.name);
    remove_tree(stage_dir);
    printf("Installed %s %s (%zu files)\n", plan.name, plan.version, plan.count);
    free_plan(&plan);
    result = 0;
done:
    if (have_old) free_installed(&old);
    visiting_count--;
    return result;
}
static int command_update(void) {
    if (require_root() != 0) return 1;
    char url[1536];
    snprintf(url, sizeof(url), "%sindex.txt", cfg.repository);
    char temp_path[1024];
    snprintf(temp_path, sizeof(temp_path), "%s/index.txt.new", DB_DIR);
    printf("Fetching package index from %s\n", cfg.repository);
    if (download(url, temp_path, MAX_INDEX_SIZE) != 0) {
        unlink(temp_path);
        return 1;
    }
    if (parse_index_file(temp_path, 1) != 0) {
        fprintf(stderr, "pkg: downloaded index is invalid, keeping old index\n");
        unlink(temp_path);
        return 1;
    }
    if (rename(temp_path, INDEX_PATH) != 0) {
        fprintf(stderr, "pkg: cannot save package index: %s\n", strerror(errno));
        unlink(temp_path);
        return 1;
    }
    printf("Package index updated: %zu packages available\n", index_count);
    return 0;
}
static int command_list(void) {
    int have_index = parse_index_file(INDEX_PATH, 1) == 0;
    static char names[512][64];
    int installed_count = list_installed_names(names, 512);
    printf("Installed packages:\n");
    if (!installed_count) printf("  (none)\n");
    for (int i = 0; i < installed_count; i++) {
        struct installed pkg;
        if (load_installed(names[i], &pkg) == 0) {
            printf("  %s %s\n", pkg.name, pkg.version);
            free_installed(&pkg);
        }
    }
    printf("Available packages:\n");
    if (!have_index) {
        printf("  (no index, run pkg update)\n");
        return 0;
    }
    if (!index_count) printf("  (none)\n");
    for (size_t i = 0; i < index_count; i++) {
        struct installed pkg;
        const char *mark = "";
        if (load_installed(index_entries[i].name, &pkg) == 0) {
            mark = version_compare(index_entries[i].version, pkg.version) > 0
                       ? " [upgrade available]" : " [installed]";
            free_installed(&pkg);
        }
        printf("  %s %s - %s%s\n", index_entries[i].name, index_entries[i].version,
               index_entries[i].description, mark);
    }
    return 0;
}
static int command_search(const char *term) {
    if (parse_index_file(INDEX_PATH, 0) != 0) return 1;
    int found = 0;
    for (size_t i = 0; i < index_count; i++) {
        if (strstr(index_entries[i].name, term) ||
            strstr(index_entries[i].description, term)) {
            printf("%s %s - %s\n", index_entries[i].name, index_entries[i].version,
                   index_entries[i].description);
            found++;
        }
    }
    if (!found) printf("No packages match %s\n", term);
    return found ? 0 : 1;
}
static int command_info(const char *name) {
    struct installed pkg;
    int have_installed = load_installed(name, &pkg) == 0;
    int have_index = parse_index_file(INDEX_PATH, 1) == 0;
    struct index_entry *entry = have_index ? find_index(name) : NULL;
    if (!have_installed && !entry) {
        fprintf(stderr, "pkg: package not found: %s\n", name);
        return 1;
    }
    printf("Name: %s\n", name);
    if (entry) {
        printf("Available version: %s\n", entry->version);
        printf("File: %s\n", entry->file);
        printf("Size: %lld bytes\n", entry->size);
        printf("SHA-256: %s\n", entry->sha256);
        printf("Depends: %s\n", entry->depends[0] ? entry->depends : "-");
        printf("Description: %s\n", entry->description);
    }
    if (have_installed) {
        printf("Installed version: %s\n", pkg.version);
        printf("Installed files: %zu\n", pkg.count);
        for (size_t i = 0; i < pkg.count; i++) printf("  %s\n", pkg.files[i]);
        free_installed(&pkg);
    } else {
        printf("Installed: no\n");
    }
    return 0;
}
static int command_install(const char *name) {
    if (require_root() != 0) return 1;
    if (!valid_name(name)) {
        fprintf(stderr, "pkg: invalid package name: %s\n", name);
        return 1;
    }
    if (parse_index_file(INDEX_PATH, 0) != 0) return 1;
    struct index_entry *entry = find_index(name);
    if (!entry) {
        fprintf(stderr, "pkg: package not found in index: %s\n", name);
        return 1;
    }
    return install_entry(entry, 0) == 0 ? 0 : 1;
}
static int command_remove(const char *name) {
    if (require_root() != 0) return 1;
    struct installed pkg;
    if (load_installed(name, &pkg) != 0) {
        fprintf(stderr, "pkg: package is not installed: %s\n", name);
        return 1;
    }
    size_t removed = 0;
    size_t preserved = 0;
    for (size_t i = 0; i < pkg.count; i++) {
        if (pkg.is_config[i]) {
            char current_hash[65];
            if (sha256_file(pkg.files[i], current_hash, NULL) == 0 &&
                strcmp(current_hash, pkg.hashes[i]) != 0) {
                printf("Preserved edited config %s\n", pkg.files[i]);
                preserved++;
                continue;
            }
        }
        if (unlink(pkg.files[i]) == 0) removed++;
        prune_parents(pkg.files[i]);
    }
    char db_path[1024];
    snprintf(db_path, sizeof(db_path), "%s/%s.db", INSTALLED_DIR, name);
    unlink(db_path);
    printf("Removed %s %s (%zu files removed, %zu edited configs preserved)\n",
           pkg.name, pkg.version, removed, preserved);
    free_installed(&pkg);
    return 0;
}
static int command_upgrade(void) {
    if (require_root() != 0) return 1;
    if (parse_index_file(INDEX_PATH, 0) != 0) return 1;
    static char names[512][64];
    int count = list_installed_names(names, 512);
    int upgraded = 0;
    int failed = 0;
    for (int i = 0; i < count; i++) {
        struct installed pkg;
        if (load_installed(names[i], &pkg) != 0) continue;
        struct index_entry *entry = find_index(names[i]);
        if (entry && version_compare(entry->version, pkg.version) > 0) {
            printf("Upgrading %s %s -> %s\n", pkg.name, pkg.version, entry->version);
            if (install_entry(entry, 1) == 0) upgraded++;
            else failed++;
        }
        free_installed(&pkg);
    }
    if (!upgraded && !failed) printf("All installed packages are up to date\n");
    return failed ? 1 : 0;
}
static void usage(void) {
    printf("JapOS pkg %s - package manager\n", PKG_VERSION);
    printf("Usage:\n");
    printf("  pkg update\n");
    printf("  pkg list\n");
    printf("  pkg search <term>\n");
    printf("  pkg info <package>\n");
    printf("  pkg install <package>\n");
    printf("  pkg remove <package>\n");
    printf("  pkg upgrade\n");
    printf("Repository: %s\n", cfg.repository);
    printf("Config: %s (repository=, ca_file=, insecure=)\n", CONFIG_PATH);
}
int main(int argc, char **argv) {
    load_config();
    if (argc < 2 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "help") == 0) {
        usage();
        return argc < 2 ? 1 : 0;
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "version") == 0) {
        printf("JapOS pkg %s\n", PKG_VERSION);
        return 0;
    }
    if (strcmp(argv[1], "update") == 0) return command_update();
    if (strcmp(argv[1], "list") == 0) return command_list();
    if (strcmp(argv[1], "search") == 0 && argc == 3) return command_search(argv[2]);
    if (strcmp(argv[1], "info") == 0 && argc == 3) return command_info(argv[2]);
    if (strcmp(argv[1], "install") == 0 && argc == 3) return command_install(argv[2]);
    if (strcmp(argv[1], "remove") == 0 && argc == 3) return command_remove(argv[2]);
    if (strcmp(argv[1], "upgrade") == 0) return command_upgrade();
    usage();
    return 1;
}
