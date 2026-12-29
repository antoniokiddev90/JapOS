#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static unsigned short checksum(const void *data, size_t length) {
    const unsigned char *p = data;
    unsigned int sum = 0;
    while (length >= 2) {
        sum += (unsigned int)((p[0] << 8) | p[1]);
        p += 2;
        length -= 2;
    }
    if (length) sum += (unsigned int)(p[0] << 8);
    while (sum >> 16) sum = (sum & 0xffffU) + (sum >> 16);
    return (unsigned short)~sum;
}
static long long monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
int main(int argc, char **argv) {
    int count = 4;
    int timeout_seconds = 1;
    int payload_size = 56;
    const char *host = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) count = atoi(argv[++i]);
        else if (strcmp(argv[i], "-W") == 0 && i + 1 < argc) timeout_seconds = atoi(argv[++i]);
        else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) payload_size = atoi(argv[++i]);
        else if (argv[i][0] != '-') host = argv[i];
        else {
            fprintf(stderr, "usage: ping [-c count] [-W seconds] [-s bytes] host\n");
            return 1;
        }
    }
    if (!host || count < 1 || timeout_seconds < 1 || payload_size < 0 || payload_size > 1400) {
        fprintf(stderr, "usage: ping [-c count] [-W seconds] [-s bytes] host\n");
        return 1;
    }
    struct hostent *entry = gethostbyname(host);
    if (!entry) {
        fprintf(stderr, "ping: %s: %s\n", host, gai_strerror(h_errno));
        return 1;
    }
    struct sockaddr_in destination;
    memset(&destination, 0, sizeof(destination));
    destination.sin_family = AF_INET;
    memcpy(&destination.sin_addr, entry->h_addr, sizeof(destination.sin_addr));
    char address_text[16];
    inet_ntop(AF_INET, &destination.sin_addr, address_text, sizeof(address_text));
    int fd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (fd < 0) {
        fprintf(stderr, "ping: socket: %s\n", strerror(errno));
        return 1;
    }
    struct timeval timeout = { timeout_seconds, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    printf("PING %s (%s) %d data bytes\n", host, address_text, payload_size);
    unsigned short identifier = (unsigned short)getpid();
    int transmitted = 0;
    int received = 0;
    long long total_ms = 0;
    long long minimum_ms = -1;
    long long maximum_ms = 0;
    for (int sequence = 1; sequence <= count; sequence++) {
        unsigned char packet[8 + 1400];
        memset(packet, 0, 8 + (size_t)payload_size);
        packet[0] = 8;
        packet[1] = 0;
        packet[4] = (unsigned char)(identifier >> 8);
        packet[5] = (unsigned char)identifier;
        packet[6] = (unsigned char)(sequence >> 8);
        packet[7] = (unsigned char)sequence;
        for (int i = 0; i < payload_size; i++) packet[8 + i] = (unsigned char)(i & 0xff);
        unsigned short value = checksum(packet, 8 + (size_t)payload_size);
        packet[2] = (unsigned char)(value >> 8);
        packet[3] = (unsigned char)value;
        long long started = monotonic_ms();
        ssize_t sent = sendto(fd, packet, 8 + (size_t)payload_size, 0,
                              (struct sockaddr *)&destination, sizeof(destination));
        if (sent < 0) {
            fprintf(stderr, "ping: sendto: %s\n", strerror(errno));
            continue;
        }
        transmitted++;
        int answered = 0;
        while (!answered) {
            unsigned char response[2048];
            struct sockaddr_in source;
            socklen_t source_length = sizeof(source);
            ssize_t length = recvfrom(fd, response, sizeof(response), 0,
                                      (struct sockaddr *)&source, &source_length);
            if (length < 0) break;
            if (length < 28) continue;
            size_t ip_header_length = (response[0] & 0x0f) * 4;
            if (ip_header_length < 20 || length < (ssize_t)(ip_header_length + 8)) continue;
            unsigned char *icmp = response + ip_header_length;
            if (icmp[0] != 0) continue;
            unsigned short reply_id = (unsigned short)((icmp[4] << 8) | icmp[5]);
            unsigned short reply_sequence = (unsigned short)((icmp[6] << 8) | icmp[7]);
            if (reply_id != identifier || reply_sequence != sequence) continue;
            long long elapsed = monotonic_ms() - started;
            if (elapsed < 0) elapsed = 0;
            char source_text[16];
            inet_ntop(AF_INET, &source.sin_addr, source_text, sizeof(source_text));
            printf("%zd bytes from %s: icmp_seq=%d ttl=%u time=%lld ms\n",
                   length - (ssize_t)ip_header_length, source_text, sequence,
                   response[8], elapsed);
            received++;
            total_ms += elapsed;
            if (minimum_ms < 0 || elapsed < minimum_ms) minimum_ms = elapsed;
            if (elapsed > maximum_ms) maximum_ms = elapsed;
            answered = 1;
        }
        if (!answered) printf("Request timeout for icmp_seq %d\n", sequence);
        if (sequence < count) usleep(200000);
    }
    printf("--- %s ping statistics ---\n", host);
    int loss = transmitted ? (transmitted - received) * 100 / transmitted : 100;
    printf("%d packets transmitted, %d received, %d%% packet loss\n",
           transmitted, received, loss);
    if (received) {
        printf("round-trip min/avg/max = %lld/%lld/%lld ms\n", minimum_ms,
               total_ms / received, maximum_ms);
    }
    close(fd);
    return received ? 0 : 1;
}
