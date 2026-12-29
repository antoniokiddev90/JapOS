#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct record {
    char name[256];
    struct in_addr address;
};
static struct record records[128];
static int record_count;

static int add_record(const char *name, const char *address_text) {
    if (record_count >= 128) return -1;
    struct in_addr address;
    if (!inet_aton(address_text, &address)) return -1;
    strncpy(records[record_count].name, name, sizeof(records[record_count].name) - 1);
    records[record_count].name[sizeof(records[record_count].name) - 1] = 0;
    records[record_count].address = address;
    record_count++;
    return 0;
}
static void load_records(const char *path) {
    FILE *file = fopen(path, "r");
    if (!file) return;
    char line[512];
    while (fgets(line, sizeof(line), file)) {
        char *comment = strchr(line, '#');
        if (comment) *comment = 0;
        char *save = NULL;
        char *address_text = strtok_r(line, " \t\r\n", &save);
        if (!address_text) continue;
        char *name;
        while ((name = strtok_r(NULL, " \t\r\n", &save)) != NULL) {
            add_record(name, address_text);
        }
    }
    fclose(file);
}
static int parse_question(const unsigned char *packet, size_t length,
                          char *name, size_t name_size, int *qtype,
                          size_t *question_end) {
    if (length < 17) return -1;
    int questions = (packet[4] << 8) | packet[5];
    if (questions != 1) return -1;
    size_t offset = 12;
    size_t used = 0;
    while (offset < length) {
        unsigned char label_length = packet[offset++];
        if (label_length == 0) break;
        if (label_length > 63 || offset + label_length > length) return -1;
        if (used && used + 1 < name_size) name[used++] = '.';
        if (used + label_length >= name_size) return -1;
        memcpy(name + used, packet + offset, label_length);
        used += label_length;
        offset += label_length;
    }
    name[used] = 0;
    if (offset + 4 > length) return -1;
    *qtype = (packet[offset] << 8) | packet[offset + 1];
    *question_end = offset + 4;
    return 0;
}
static const struct record *find_record(const char *name) {
    for (int i = 0; i < record_count; i++) {
        if (strcasecmp(records[i].name, name) == 0) return &records[i];
    }
    return NULL;
}
int main(int argc, char **argv) {
    int port = 53;
    int index = 1;
    if (index < argc && argv[index][0] >= '0' && argv[index][0] <= '9') {
        port = atoi(argv[index++]);
    }
    load_records("/etc/dnsd.hosts");
    for (; index < argc; index++) {
        char *equals = strchr(argv[index], '=');
        if (!equals) {
            fprintf(stderr, "usage: dnsd [port] [name=ipv4 ...]\n");
            return 1;
        }
        *equals = 0;
        if (add_record(argv[index], equals + 1) != 0) {
            fprintf(stderr, "dnsd: invalid record %s=%s\n", argv[index], equals + 1);
            return 1;
        }
    }
    if (port < 1 || port > 65535) {
        fprintf(stderr, "dnsd: invalid port %d\n", port);
        return 1;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        fprintf(stderr, "dnsd: socket: %s\n", strerror(errno));
        return 1;
    }
    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    local.sin_port = htons((unsigned short)port);
    local.sin_addr.s_addr = INADDR_ANY;
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) != 0) {
        fprintf(stderr, "dnsd: bind: %s\n", strerror(errno));
        close(fd);
        return 1;
    }
    printf("dnsd: listening on udp/%d with %d records\n", port, record_count);
    fflush(stdout);
    for (;;) {
        unsigned char query[2048];
        struct sockaddr_in peer;
        socklen_t peer_length = sizeof(peer);
        ssize_t length = recvfrom(fd, query, sizeof(query), 0,
                                  (struct sockaddr *)&peer, &peer_length);
        if (length < 0) {
            if (errno == EINTR) continue;
            fprintf(stderr, "dnsd: recvfrom: %s\n", strerror(errno));
            close(fd);
            return 1;
        }
        char name[256];
        int qtype = 0;
        size_t question_end = 0;
        if (parse_question(query, (size_t)length, name, sizeof(name),
                           &qtype, &question_end) != 0) continue;
        const struct record *record = qtype == 1 ? find_record(name) : NULL;
        unsigned char response[2048];
        memcpy(response, query, question_end);
        response[2] = 0x81;
        response[3] = record || qtype != 1 ? 0x80 : 0x83;
        response[4] = 0;
        response[5] = 1;
        response[6] = 0;
        response[7] = record ? 1 : 0;
        response[8] = 0;
        response[9] = 0;
        response[10] = 0;
        response[11] = 0;
        size_t response_length = question_end;
        if (record) {
            response[response_length++] = 0xc0;
            response[response_length++] = 0x0c;
            response[response_length++] = 0;
            response[response_length++] = 1;
            response[response_length++] = 0;
            response[response_length++] = 1;
            response[response_length++] = 0;
            response[response_length++] = 0;
            response[response_length++] = 0;
            response[response_length++] = 60;
            response[response_length++] = 0;
            response[response_length++] = 4;
            memcpy(response + response_length, &record->address, 4);
            response_length += 4;
            printf("dnsd: %s -> %s\n", name, inet_ntoa(record->address));
        } else {
            printf("dnsd: %s -> NXDOMAIN\n", name);
        }
        fflush(stdout);
        sendto(fd, response, response_length, 0,
               (struct sockaddr *)&peer, peer_length);
    }
}
