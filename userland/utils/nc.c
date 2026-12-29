#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "japos_tls.h"

static int nc_verbose;
static int copy_between(int socket_fd, int udp, struct sockaddr_in *peer, int timeout_ms,
                        struct japos_tls *tls) {
    int stdin_open = 1;
    for (;;) {
        struct pollfd fds[2];
        fds[0].fd = socket_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = 0;
        fds[1].events = stdin_open ? POLLIN : 0;
        fds[1].revents = 0;
        int tls_ready = tls && japos_tls_pending(tls);
        int ready = tls_ready ? 1 : poll(fds, stdin_open ? 2 : 1, timeout_ms > 0 ? timeout_ms : -1);
        if (tls_ready) fds[0].revents = POLLIN;
        if (ready < 0) {
            if (errno == EINTR) continue;
            return 1;
        }
        if (ready == 0) return 0;
        if (nc_verbose) fprintf(stderr, "nc: poll ready=%d socket=%x stdin=%x pending=%d\n",
                                ready, fds[0].revents, stdin_open ? fds[1].revents : 0,
                                tls ? japos_tls_pending(tls) : 0);
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            unsigned char buffer[8192];
            ssize_t count;
            if (udp) {
                struct sockaddr_in source;
                socklen_t source_length = sizeof(source);
                count = recvfrom(socket_fd, buffer, sizeof(buffer), 0,
                                 (struct sockaddr *)&source, &source_length);
                if (count > 0 && peer) *peer = source;
            } else if (tls) {
                count = japos_tls_read(tls, buffer, sizeof(buffer));
            } else {
                count = recv(socket_fd, buffer, sizeof(buffer), 0);
            }
            if (count < 0 && tls && errno == EAGAIN) count = 0;
            else if (count <= 0) return count == 0 ? 0 : 1;
            size_t done = 0;
            while (done < (size_t)count) {
                ssize_t written = write(1, buffer + done, (size_t)count - done);
                if (written <= 0) return 1;
                done += (size_t)written;
            }
        }
        if (stdin_open && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            unsigned char buffer[8192];
            ssize_t count = read(0, buffer, sizeof(buffer));
            if (count <= 0) {
                stdin_open = 0;
                if (tls) japos_tls_close_notify(tls);
                else if (!udp) shutdown(socket_fd, SHUT_WR);
                continue;
            }
            ssize_t sent;
            if (udp) {
                if (!peer || !peer->sin_port) continue;
                sent = sendto(socket_fd, buffer, (size_t)count, 0,
                              (struct sockaddr *)peer, sizeof(*peer));
            } else if (tls) {
                sent = japos_tls_write(tls, buffer, (size_t)count);
            } else {
                sent = send(socket_fd, buffer, (size_t)count, MSG_NOSIGNAL);
            }
            if (sent <= 0) return 1;
        }
    }
}
int main(int argc, char **argv) {
    int udp = 0;
    int listen_mode = 0;
    int timeout_ms = 0;
    int use_tls = 0;
    int verbose = 0;
    int insecure = 0;
    const char *ca_file = NULL;
    const char *cert_file = NULL;
    const char *key_file = NULL;
    const char *server_name = NULL;
    const char *host = NULL;
    int port = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-u") == 0) udp = 1;
        else if (strcmp(argv[i], "-l") == 0) listen_mode = 1;
        else if (strcmp(argv[i], "-w") == 0 && i + 1 < argc) timeout_ms = atoi(argv[++i]) * 1000;
        else if (strcmp(argv[i], "-v") == 0) { verbose = 1; nc_verbose = 1; }
        else if (strcmp(argv[i], "--tls") == 0 || strcmp(argv[i], "--ssl") == 0) use_tls = 1;
        else if (strcmp(argv[i], "--insecure") == 0 || strcmp(argv[i], "-k") == 0) insecure = 1;
        else if (strcmp(argv[i], "--cafile") == 0 && i + 1 < argc) ca_file = argv[++i];
        else if (strncmp(argv[i], "--cafile=", 9) == 0) ca_file = argv[i] + 9;
        else if (strcmp(argv[i], "--cert") == 0 && i + 1 < argc) cert_file = argv[++i];
        else if (strncmp(argv[i], "--cert=", 7) == 0) cert_file = argv[i] + 7;
        else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) key_file = argv[++i];
        else if (strncmp(argv[i], "--key=", 6) == 0) key_file = argv[i] + 6;
        else if (strcmp(argv[i], "--servername") == 0 && i + 1 < argc) server_name = argv[++i];
        else if (strncmp(argv[i], "--servername=", 13) == 0) server_name = argv[i] + 13;
        else if (!host && !listen_mode) host = argv[i];
        else if (!port) port = atoi(argv[i]);
        else {
            fprintf(stderr, "usage: nc [-u] [--tls] [--cafile file] [--insecure] [-w seconds] host port\n       nc [-u] [--tls --cert file --key file] [-w seconds] -l port\n");
            return 1;
        }
    }
    if (listen_mode && host && !port) {
        port = atoi(host);
        host = NULL;
    }
    if (use_tls && udp) {
        fprintf(stderr, "nc: --tls cannot be combined with -u\n");
        return 1;
    }
    if (port < 1 || port > 65535 || (!listen_mode && !host)) {
        fprintf(stderr, "usage: nc [-u] [--tls] [--cafile file] [--insecure] [-w seconds] host port\n       nc [-u] [--tls --cert file --key file] [-w seconds] -l port\n");
        return 1;
    }
    int fd = socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM,
                    udp ? IPPROTO_UDP : IPPROTO_TCP);
    if (fd < 0) {
        fprintf(stderr, "nc: socket: %s\n", strerror(errno));
        return 1;
    }
    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)port);
    if (listen_mode) {
        address.sin_addr.s_addr = INADDR_ANY;
        if (bind(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
            fprintf(stderr, "nc: bind: %s\n", strerror(errno));
            close(fd);
            return 1;
        }
        if (udp) {
            struct sockaddr_in peer;
            memset(&peer, 0, sizeof(peer));
            int result = copy_between(fd, 1, &peer, timeout_ms, NULL);
            close(fd);
            return result;
        }
        if (listen(fd, 8) != 0) {
            fprintf(stderr, "nc: listen: %s\n", strerror(errno));
            close(fd);
            return 1;
        }
        struct sockaddr_in peer;
        socklen_t peer_length = sizeof(peer);
        int accepted = accept(fd, (struct sockaddr *)&peer, &peer_length);
        if (accepted < 0) {
            fprintf(stderr, "nc: accept: %s\n", strerror(errno));
            close(fd);
            return 1;
        }
        struct japos_tls tls;
        struct japos_tls *tls_ptr = NULL;
        if (use_tls) {
            struct japos_tls_options options;
            memset(&options, 0, sizeof(options));
            options.cert_file = cert_file;
            options.key_file = key_file;
            options.timeout_seconds = timeout_ms > 0 ? timeout_ms / 1000 : 15;
            if (japos_tls_server_accept(&tls, accepted, &options) != 0) {
                fprintf(stderr, "nc: %s\n", japos_tls_error(&tls));
                japos_tls_close(&tls);
                close(accepted);
                close(fd);
                return 1;
            }
            tls_ptr = &tls;
            if (verbose) fprintf(stderr, "nc: TLS server handshake succeeded: %s, cipher %s\n",
                                 japos_tls_version(&tls), japos_tls_cipher(&tls));
        }
        int result = copy_between(accepted, 0, NULL, timeout_ms, tls_ptr);
        if (tls_ptr) japos_tls_close(tls_ptr);
        close(accepted);
        close(fd);
        return result;
    }
    struct hostent *entry = gethostbyname(host);
    if (!entry) {
        fprintf(stderr, "nc: %s: %s\n", host, gai_strerror(h_errno));
        close(fd);
        return 1;
    }
    memcpy(&address.sin_addr, entry->h_addr, sizeof(address.sin_addr));
    if (udp) {
        int result = copy_between(fd, 1, &address, timeout_ms, NULL);
        close(fd);
        return result;
    }
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        fprintf(stderr, "nc: connect: %s\n", strerror(errno));
        close(fd);
        return 1;
    }
    struct japos_tls tls;
    struct japos_tls *tls_ptr = NULL;
    if (use_tls) {
        struct japos_tls_options options;
        memset(&options, 0, sizeof(options));
        options.ca_file = ca_file;
        options.cert_file = cert_file;
        options.key_file = key_file;
        options.server_name = server_name ? server_name : host;
        options.insecure = insecure;
        options.timeout_seconds = timeout_ms > 0 ? timeout_ms / 1000 : 15;
        if (japos_tls_client_connect(&tls, fd, &options) != 0) {
            fprintf(stderr, "nc: %s\n", japos_tls_error(&tls));
            japos_tls_close(&tls);
            close(fd);
            return 1;
        }
        tls_ptr = &tls;
        if (verbose) fprintf(stderr, "nc: TLS handshake succeeded: %s, cipher %s\n",
                             japos_tls_version(&tls), japos_tls_cipher(&tls));
    }
    int result = copy_between(fd, 0, NULL, timeout_ms, tls_ptr);
    if (tls_ptr) japos_tls_close(tls_ptr);
    close(fd);
    return result;
}
