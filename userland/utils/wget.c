#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

struct url {
    char host[256];
    char path[1024];
    int port;
};
struct reader {
    int fd;
    unsigned char buffer[8192];
    size_t position;
    size_t length;
    int eof;
};
static int quiet;
static int send_all(int fd, const void *data, size_t length) {
    const unsigned char *p = data;
    size_t done = 0;
    while (done < length) {
        ssize_t sent = send(fd, p + done, length - done, MSG_NOSIGNAL);
        if (sent <= 0) return -1;
        done += (size_t)sent;
    }
    return 0;
}
static int reader_fill(struct reader *reader) {
    if (reader->position < reader->length) return 1;
    if (reader->eof) return 0;
    ssize_t count = recv(reader->fd, reader->buffer, sizeof(reader->buffer), 0);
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
static int parse_url(const char *text, struct url *url) {
    const char *p = text;
    if (strncmp(p, "http://", 7) == 0) p += 7;
    else if (strncmp(p, "https://", 8) == 0) {
        fprintf(stderr, "wget: https is not supported by the basic TCP stack\n");
        return 0;
    }
    const char *slash = strchr(p, '/');
    const char *authority_end = slash ? slash : p + strlen(p);
    const char *at = NULL;
    for (const char *scan = p; scan < authority_end; scan++) {
        if (*scan == '@') at = scan;
    }
    if (at) p = at + 1;
    const char *colon = NULL;
    for (const char *scan = p; scan < authority_end; scan++) {
        if (*scan == ':') colon = scan;
    }
    const char *host_end = colon ? colon : authority_end;
    size_t host_length = (size_t)(host_end - p);
    if (!host_length || host_length >= sizeof(url->host)) return 0;
    memcpy(url->host, p, host_length);
    url->host[host_length] = 0;
    url->port = colon ? atoi(colon + 1) : 80;
    if (url->port < 1 || url->port > 65535) return 0;
    strncpy(url->path, slash ? slash : "/", sizeof(url->path) - 1);
    url->path[sizeof(url->path) - 1] = 0;
    return 1;
}
static char *trim(char *text) {
    while (*text == ' ' || *text == '\t') text++;
    size_t length = strlen(text);
    while (length && (text[length - 1] == ' ' || text[length - 1] == '\t')) text[--length] = 0;
    return text;
}
static int write_output(FILE *output, const void *data, size_t length) {
    if (output) return fwrite(data, 1, length, output) == length ? 0 : -1;
    const unsigned char *p = data;
    size_t done = 0;
    while (done < length) {
        ssize_t written = write(1, p + done, length - done);
        if (written <= 0) return -1;
        done += (size_t)written;
    }
    return 0;
}
static long long copy_body(struct reader *reader, FILE *output, long long content_length,
                           int chunked) {
    long long total = 0;
    unsigned char buffer[8192];
    if (chunked) {
        for (;;) {
            char line[128];
            if (reader_line(reader, line, sizeof(line)) < 0) return -1;
            char *end = NULL;
            long chunk_length = strtol(line, &end, 16);
            if (chunk_length < 0) return -1;
            if (chunk_length == 0) {
                while (reader_line(reader, line, sizeof(line)) > 0) {
                }
                break;
            }
            long remaining = chunk_length;
            while (remaining > 0) {
                size_t wanted = remaining > (long)sizeof(buffer) ? sizeof(buffer) : (size_t)remaining;
                ssize_t count = reader_read(reader, buffer, wanted);
                if (count <= 0) return -1;
                if (write_output(output, buffer, (size_t)count) != 0) return -1;
                total += count;
                remaining -= count;
            }
            char ending[8];
            if (reader_line(reader, ending, sizeof(ending)) < 0) return -1;
        }
        return total;
    }
    long long remaining = content_length;
    while (content_length < 0 || remaining > 0) {
        size_t wanted = sizeof(buffer);
        if (content_length >= 0 && remaining < (long long)wanted) wanted = (size_t)remaining;
        ssize_t count = reader_read(reader, buffer, wanted);
        if (count < 0) return -1;
        if (count == 0) break;
        if (write_output(output, buffer, (size_t)count) != 0) return -1;
        total += count;
        if (content_length >= 0) remaining -= count;
    }
    if (content_length >= 0 && total != content_length) return -1;
    return total;
}
static void output_name_for_url(const struct url *url, char *name, size_t size) {
    const char *path = url->path;
    const char *query = strchr(path, '?');
    size_t path_length = query ? (size_t)(query - path) : strlen(path);
    const char *base = path;
    for (size_t i = 0; i < path_length; i++) {
        if (path[i] == '/') base = path + i + 1;
    }
    size_t base_length = path_length - (size_t)(base - path);
    if (!base_length) {
        strncpy(name, "index.html", size - 1);
    } else {
        if (base_length >= size) base_length = size - 1;
        memcpy(name, base, base_length);
        name[base_length] = 0;
    }
    name[size - 1] = 0;
}
static int download_once(struct url *url, const char *output_path, int timeout_seconds,
                         char *redirect, size_t redirect_size) {
    struct hostent *host = gethostbyname(url->host);
    if (!host) {
        fprintf(stderr, "wget: %s: %s\n", url->host, gai_strerror(h_errno));
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)url->port);
    memcpy(&address.sin_addr, host->h_addr, sizeof(address.sin_addr));
    char address_text[16];
    inet_ntop(AF_INET, &address.sin_addr, address_text, sizeof(address_text));
    if (!quiet) printf("Connecting to %s (%s):%d... ", url->host, address_text, url->port);
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        fprintf(stderr, "wget: socket: %s\n", strerror(errno));
        return -1;
    }
    struct timeval timeout = { timeout_seconds, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        if (!quiet) printf("failed\n");
        fprintf(stderr, "wget: connect: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    if (!quiet) printf("connected.\n");
    char request[2048];
    int request_length;
    if (url->port == 80) {
        request_length = snprintf(request, sizeof(request),
                                  "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: JapOS wget\r\nAccept: */*\r\nConnection: close\r\n\r\n",
                                  url->path, url->host);
    } else {
        request_length = snprintf(request, sizeof(request),
                                  "GET %s HTTP/1.1\r\nHost: %s:%d\r\nUser-Agent: JapOS wget\r\nAccept: */*\r\nConnection: close\r\n\r\n",
                                  url->path, url->host, url->port);
    }
    if (request_length < 0 || request_length >= (int)sizeof(request) ||
        send_all(fd, request, (size_t)request_length) != 0) {
        fprintf(stderr, "wget: cannot send HTTP request\n");
        close(fd);
        return -1;
    }
    struct reader reader;
    memset(&reader, 0, sizeof(reader));
    reader.fd = fd;
    char line[8192];
    if (reader_line(&reader, line, sizeof(line)) <= 0) {
        fprintf(stderr, "wget: no HTTP response\n");
        close(fd);
        return -1;
    }
    int status = 0;
    if (sscanf(line, "HTTP/%*s %d", &status) != 1) {
        fprintf(stderr, "wget: invalid HTTP response: %s\n", line);
        close(fd);
        return -1;
    }
    if (!quiet) printf("HTTP request sent, awaiting response... %s\n", line);
    long long content_length = -1;
    int chunked = 0;
    redirect[0] = 0;
    while (reader_line(&reader, line, sizeof(line)) > 0) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *value = trim(colon + 1);
        if (strcasecmp(line, "Content-Length") == 0) content_length = strtoll(value, NULL, 10);
        else if (strcasecmp(line, "Transfer-Encoding") == 0 &&
                 strstr(value, "chunked")) chunked = 1;
        else if (strcasecmp(line, "Location") == 0) {
            strncpy(redirect, value, redirect_size - 1);
            redirect[redirect_size - 1] = 0;
        }
    }
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
        close(fd);
        return redirect[0] ? 1 : -1;
    }
    if (status < 200 || status >= 300) {
        fprintf(stderr, "wget: HTTP error %d\n", status);
        close(fd);
        return -1;
    }
    FILE *output = NULL;
    int output_to_stdout = output_path && strcmp(output_path, "-") == 0;
    if (!output_to_stdout) {
        output = fopen(output_path, "wb");
        if (!output) {
            fprintf(stderr, "wget: %s: %s\n", output_path, strerror(errno));
            close(fd);
            return -1;
        }
    }
    long long total = copy_body(&reader, output, content_length, chunked);
    if (output) fclose(output);
    close(fd);
    if (total < 0) {
        fprintf(stderr, "wget: download failed\n");
        return -1;
    }
    if (!quiet) {
        if (output_to_stdout) fprintf(stderr, "Downloaded %lld bytes\n", total);
        else printf("Saved %lld bytes to %s\n", total, output_path);
    }
    return 0;
}
int main(int argc, char **argv) {
    const char *output_path = NULL;
    const char *url_text = NULL;
    int timeout_seconds = 10;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-q") == 0) quiet = 1;
        else if (strcmp(argv[i], "-O") == 0 && i + 1 < argc) output_path = argv[++i];
        else if (strncmp(argv[i], "-O", 2) == 0 && argv[i][2]) output_path = argv[i] + 2;
        else if (strcmp(argv[i], "-T") == 0 && i + 1 < argc) timeout_seconds = atoi(argv[++i]);
        else if (strncmp(argv[i], "--timeout=", 10) == 0) timeout_seconds = atoi(argv[i] + 10);
        else if (argv[i][0] != '-') url_text = argv[i];
        else {
            fprintf(stderr, "usage: wget [-q] [-O file] [-T seconds] http://host[:port]/path\n");
            return 1;
        }
    }
    if (!url_text || timeout_seconds < 1) {
        fprintf(stderr, "usage: wget [-q] [-O file] [-T seconds] http://host[:port]/path\n");
        return 1;
    }
    struct url url;
    if (!parse_url(url_text, &url)) {
        fprintf(stderr, "wget: invalid URL: %s\n", url_text);
        return 1;
    }
    char default_output[256];
    if (!output_path) {
        output_name_for_url(&url, default_output, sizeof(default_output));
        output_path = default_output;
    }
    for (int redirect_count = 0; redirect_count <= 5; redirect_count++) {
        char redirect[1024];
        int result = download_once(&url, output_path, timeout_seconds,
                                   redirect, sizeof(redirect));
        if (result == 0) return 0;
        if (result < 0) return 1;
        if (!quiet) printf("Redirecting to %s\n", redirect);
        if (strncmp(redirect, "http://", 7) == 0 || strncmp(redirect, "https://", 8) == 0) {
            if (!parse_url(redirect, &url)) return 1;
        } else if (redirect[0] == '/') {
            strncpy(url.path, redirect, sizeof(url.path) - 1);
            url.path[sizeof(url.path) - 1] = 0;
        } else {
            char *slash = strrchr(url.path, '/');
            if (slash) slash[1] = 0;
            else strcpy(url.path, "/");
            strncat(url.path, redirect, sizeof(url.path) - strlen(url.path) - 1);
        }
    }
    fprintf(stderr, "wget: too many redirects\n");
    return 1;
}
