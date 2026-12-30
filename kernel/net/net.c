#include "kernel.h"
#include "net.h"

#define ETH_HEADER_SIZE 14
#define ETH_MTU 1500
#define IP_HEADER_SIZE 20
#define ARP_CACHE_SIZE 32
#define SOCKET_RECV_QUEUE_LIMIT 128
#define SOCKET_RECV_BYTES_LIMIT 262144
#define TCP_BUFFER_SIZE 65536
#define TCP_MSS 1460
#define TCP_INITIAL_RTO_MS 1000
#define TCP_MAX_RTO_MS 8000
#define TCP_TIME_WAIT_MS 2000

enum tcp_state {
    TCP_CLOSED,
    TCP_LISTEN,
    TCP_SYN_SENT,
    TCP_SYN_RCVD,
    TCP_ESTABLISHED,
    TCP_FIN_WAIT_1,
    TCP_FIN_WAIT_2,
    TCP_CLOSE_WAIT,
    TCP_CLOSING,
    TCP_LAST_ACK,
    TCP_TIME_WAIT
};
struct net_packet {
    struct net_packet *next;
    uint32_t src_ip;
    uint16_t src_port;
    uint16_t length;
    uint8_t data[];
};
struct tcp_segment {
    struct tcp_segment *next;
    uint32_t sequence;
    uint16_t length;
    uint8_t flags;
    uint8_t data[];
};
struct socket {
    struct socket *next;
    struct socket *accept_next;
    struct socket *listener;
    int refs;
    int orphan;
    int type;
    int protocol;
    enum tcp_state state;
    int error;
    int bound;
    int connected;
    int listening;
    int backlog;
    int accept_ready;
    uint32_t local_ip;
    uint32_t remote_ip;
    uint16_t local_port;
    uint16_t remote_port;
    struct socket *accept_head;
    struct socket *accept_tail;
    struct net_packet *recv_head;
    struct net_packet *recv_tail;
    size_t recv_queue_bytes;
    int recv_shutdown;
    int send_shutdown;
    int reuse_address;
    int broadcast;
    int keepalive;
    int nodelay;
    int ttl;
    uint64_t recv_timeout_ms;
    uint64_t send_timeout_ms;
    uint8_t *send_buffer;
    size_t send_capacity;
    size_t send_length;
    uint8_t *recv_buffer;
    size_t recv_capacity;
    size_t recv_length;
    uint32_t snd_una;
    uint32_t snd_nxt;
    uint32_t rcv_nxt;
    uint32_t initial_sequence;
    uint32_t peer_window;
    uint16_t peer_mss;
    struct tcp_segment *out_of_order;
    int fin_sent;
    int fin_acked;
    int fin_received;
    uint32_t fin_sequence;
    uint64_t connect_deadline;
    uint64_t retransmit_at;
    uint64_t last_send_at;
    uint64_t time_wait_until;
    int retransmit_count;
    int rto_ms;
    struct task *waiters[8];
};
struct arp_entry {
    uint32_t ip;
    uint8_t mac[6];
    uint64_t expires_at;
    int valid;
};
struct pending_ip {
    struct pending_ip *next;
    uint32_t next_hop;
    uint16_t length;
    uint64_t deadline;
    int retries;
    uint8_t data[];
};
struct ip_fragment {
    struct ip_fragment *next;
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t identification;
    uint8_t protocol;
    uint16_t total_length;
    size_t received_bytes;
    uint64_t deadline;
    uint8_t *data;
    uint8_t *present;
};
static struct net_config config;
static int (*device_transmit)(const uint8_t *frame, size_t len);
static struct socket *socket_list;
static struct arp_entry arp_cache[ARP_CACHE_SIZE];
static struct pending_ip *pending_head;
static struct pending_ip *pending_tail;
static struct net_packet *loopback_head;
static struct net_packet *loopback_tail;
static struct ip_fragment *fragment_list;
static struct task *net_thread_task;
static uint16_t next_ephemeral_port = 49152;
static uint16_t next_ip_id = 1;
static const struct inode_ops socket_ops;

static uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}
static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}
static void write_be16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}
static void write_be32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}
static uint16_t checksum(const void *data, size_t length) {
    const uint8_t *p = data;
    uint32_t sum = 0;
    while (length >= 2) {
        sum += (uint32_t)((p[0] << 8) | p[1]);
        p += 2;
        length -= 2;
    }
    if (length) sum += (uint32_t)(p[0] << 8);
    while (sum >> 16) sum = (sum & 0xffffU) + (sum >> 16);
    return (uint16_t)~sum;
}
static uint16_t transport_checksum(uint32_t src_ip, uint32_t dst_ip, uint8_t protocol,
                                   const uint8_t *data, size_t length) {
    uint8_t pseudo[12];
    write_be32(pseudo, src_ip);
    write_be32(pseudo + 4, dst_ip);
    pseudo[8] = 0;
    pseudo[9] = protocol;
    write_be16(pseudo + 10, (uint16_t)length);
    uint32_t sum = 0;
    const uint8_t *p = pseudo;
    for (int i = 0; i < 6; i++) sum += (uint32_t)((p[i * 2] << 8) | p[i * 2 + 1]);
    p = data;
    size_t remaining = length;
    while (remaining >= 2) {
        sum += (uint32_t)((p[0] << 8) | p[1]);
        p += 2;
        remaining -= 2;
    }
    if (remaining) sum += (uint32_t)(p[0] << 8);
    while (sum >> 16) sum = (sum & 0xffffU) + (sum >> 16);
    return (uint16_t)~sum;
}
static int sequence_before(uint32_t a, uint32_t b) {
    return (int32_t)(a - b) < 0;
}
static int sequence_after(uint32_t a, uint32_t b) {
    return (int32_t)(a - b) > 0;
}
static int sequence_before_equal(uint32_t a, uint32_t b) {
    return (int32_t)(a - b) <= 0;
}
static int ip_is_broadcast(uint32_t ip) {
    if (ip == 0xffffffffU) return 1;
    if (config.ip && config.netmask) {
        uint32_t broadcast = config.ip | ~config.netmask;
        if (ip == broadcast) return 1;
    }
    return 0;
}
static int ip_is_local(uint32_t ip) {
    return ip == 0x7f000001U || (config.ip && ip == config.ip);
}
static int ip_is_multicast(uint32_t ip) {
    return (ip >> 28) == 0xeU;
}
static void format_ip(uint32_t ip, char *buf, size_t size) {
    ksnprintf(buf, size, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 0xff,
              (ip >> 8) & 0xff, ip & 0xff);
}
static void net_wake_thread(void) {
    if (net_thread_task && net_thread_task->state == TASK_BLOCKED) {
        net_thread_task->state = TASK_READY;
        need_resched = 1;
    }
}
void net_device_irq(void) {
    net_wake_thread();
}
void net_device_register(const uint8_t mac[6], int (*transmit)(const uint8_t *frame, size_t len)) {
    memcpy(config.mac, mac, 6);
    config.present = 1;
    device_transmit = transmit;
}
int net_device_present(void) {
    return config.present;
}
void net_device_unregister(int (*transmit)(const uint8_t *frame, size_t len)) {
    if (device_transmit != transmit) return;
    device_transmit = NULL;
    config.present = 0;
    config.link_up = 0;
    config.ip = 0;
    config.netmask = 0;
    config.gateway = 0;
    config.dns = 0;
    memset(config.mac, 0, sizeof(config.mac));
    memset(arp_cache, 0, sizeof(arp_cache));
}
void net_device_set_link(int link_up) {
    config.link_up = link_up;
}
void net_get_config(struct net_config *out) {
    *out = config;
}
int net_configure(uint32_t ip, uint32_t netmask, uint32_t gateway, uint32_t dns) {
    if (!config.present) return -ENODEV;
    config.ip = ip;
    config.netmask = netmask ? netmask : 0xffffff00U;
    config.gateway = gateway;
    config.dns = dns;
    char ip_text[16];
    char mask_text[16];
    char gateway_text[16];
    char dns_text[16];
    format_ip(ip, ip_text, sizeof(ip_text));
    format_ip(config.netmask, mask_text, sizeof(mask_text));
    format_ip(gateway, gateway_text, sizeof(gateway_text));
    format_ip(dns, dns_text, sizeof(dns_text));
    kprintf("net: eth0 %s/%s gateway %s dns %s\n", ip_text, mask_text, gateway_text, dns_text);
    return 0;
}
int net_transmit_frame(const uint8_t *frame, size_t len) {
    if (!config.present || !device_transmit) return -ENODEV;
    int result = device_transmit(frame, len);
    if (result == 0) {
        config.tx_packets++;
        config.tx_bytes += len;
    } else {
        config.tx_errors++;
    }
    return result;
}
static void socket_wake(struct socket *sock) {
    for (int i = 0; i < 8; i++) {
        struct task *task = sock->waiters[i];
        if (task && task->state == TASK_BLOCKED) task->state = TASK_READY;
    }
}
static int socket_wait(struct socket *sock, uint64_t deadline) {
    if (current_task && (current_task->pending & ~current_task->blocked)) return -EINTR;
    if (deadline && tick_count >= deadline) return -EAGAIN;
    int slot = -1;
    for (int i = 0; i < 8; i++) {
        if (!sock->waiters[i]) {
            slot = i;
            break;
        }
    }
    if (slot >= 0) sock->waiters[slot] = current_task;
    current_task->sleep_until = deadline;
    current_task->state = TASK_BLOCKED;
    schedule();
    current_task->sleep_until = 0;
    if (slot >= 0 && sock->waiters[slot] == current_task) sock->waiters[slot] = NULL;
    if (current_task->pending & ~current_task->blocked) return -EINTR;
    return 0;
}
static uint64_t deadline_from_timeout(uint64_t timeout_ms) {
    return timeout_ms ? tick_count + timeout_ms : 0;
}
static struct socket *socket_from_file(struct file *f) {
    if (!f || !f->inode || !S_ISSOCK(f->inode->mode)) return NULL;
    return f->inode->private;
}
int net_is_socket(struct file *f) {
    return socket_from_file(f) != NULL;
}
static void socket_add(struct socket *sock) {
    sock->next = socket_list;
    socket_list = sock;
}
static void socket_remove(struct socket *sock) {
    struct socket **link = &socket_list;
    while (*link) {
        if (*link == sock) {
            *link = sock->next;
            sock->next = NULL;
            return;
        }
        link = &(*link)->next;
    }
}
static struct socket *socket_alloc(int type, int protocol) {
    struct socket *sock = kmalloc(sizeof(*sock));
    if (!sock) return NULL;
    memset(sock, 0, sizeof(*sock));
    sock->refs = 1;
    sock->type = type;
    sock->protocol = protocol;
    sock->state = TCP_CLOSED;
    sock->ttl = 64;
    sock->peer_window = TCP_BUFFER_SIZE;
    sock->peer_mss = TCP_MSS;
    sock->rto_ms = TCP_INITIAL_RTO_MS;
    if (type == SOCK_STREAM) {
        sock->send_capacity = TCP_BUFFER_SIZE;
        sock->recv_capacity = TCP_BUFFER_SIZE;
        sock->send_buffer = kmalloc(sock->send_capacity);
        sock->recv_buffer = kmalloc(sock->recv_capacity);
        if (!sock->send_buffer || !sock->recv_buffer) {
            kfree(sock->send_buffer);
            kfree(sock->recv_buffer);
            kfree(sock);
            return NULL;
        }
    }
    socket_add(sock);
    return sock;
}
static void socket_free_packets(struct socket *sock) {
    struct net_packet *packet = sock->recv_head;
    while (packet) {
        struct net_packet *next = packet->next;
        kfree(packet);
        packet = next;
    }
    sock->recv_head = NULL;
    sock->recv_tail = NULL;
    sock->recv_queue_bytes = 0;
    struct tcp_segment *segment = sock->out_of_order;
    while (segment) {
        struct tcp_segment *next = segment->next;
        kfree(segment);
        segment = next;
    }
    sock->out_of_order = NULL;
}
static void socket_destroy(struct socket *sock) {
    socket_remove(sock);
    socket_free_packets(sock);
    struct socket *child = sock->accept_head;
    while (child) {
        struct socket *next = child->accept_next;
        child->accept_next = NULL;
        child->listener = NULL;
        if (child->refs <= 0) socket_destroy(child);
        else {
            child->state = TCP_CLOSED;
            child->error = ECONNABORTED;
            socket_wake(child);
        }
        child = next;
    }
    kfree(sock->send_buffer);
    kfree(sock->recv_buffer);
    kfree(sock);
}
static uint16_t allocate_ephemeral_port(int type, int protocol) {
    for (int i = 0; i < 16384; i++) {
        uint16_t port = next_ephemeral_port++;
        if (next_ephemeral_port == 0 || next_ephemeral_port < 49152) next_ephemeral_port = 49152;
        int used = 0;
        for (struct socket *sock = socket_list; sock; sock = sock->next) {
            if (sock->type == type && sock->protocol == protocol && sock->local_port == port) {
                used = 1;
                break;
            }
        }
        if (!used) return port;
    }
    return 0;
}
static int parse_sockaddr(const struct sockaddr *addr, uint32_t addr_len,
                          uint32_t *ip, uint16_t *port) {
    if (!addr || addr_len < sizeof(struct sockaddr_in)) return -EINVAL;
    const struct sockaddr_in *in = (const struct sockaddr_in *)addr;
    if (in->sin_family != AF_INET) return -EAFNOSUPPORT;
    const uint8_t *address_bytes = (const uint8_t *)&in->sin_addr.s_addr;
    *ip = read_be32(address_bytes);
    *port = read_be16((const uint8_t *)&in->sin_port);
    return 0;
}
static void fill_sockaddr(struct sockaddr *addr, uint32_t *addr_len, uint32_t ip, uint16_t port) {
    if (!addr || !addr_len) return;
    struct sockaddr_in in;
    memset(&in, 0, sizeof(in));
    in.sin_family = AF_INET;
    write_be16((uint8_t *)&in.sin_port, port);
    write_be32((uint8_t *)&in.sin_addr.s_addr, ip);
    uint32_t copy_len = *addr_len < sizeof(in) ? *addr_len : sizeof(in);
    memcpy(addr, &in, copy_len);
    *addr_len = sizeof(in);
}
static int socket_assign_local(struct socket *sock, uint32_t ip, uint16_t port) {
    if (ip && !ip_is_local(ip) && ip != 0x7f000001U) return -EADDRNOTAVAIL;
    if (!port) {
        port = allocate_ephemeral_port(sock->type, sock->protocol);
        if (!port) return -EADDRINUSE;
    }
    for (struct socket *other = socket_list; other; other = other->next) {
        if (other == sock || other->type != sock->type || other->protocol != sock->protocol) continue;
        if (!other->bound || other->local_port != port) continue;
        if (other->local_ip && ip && other->local_ip != ip) continue;
        if (sock->reuse_address && other->state == TCP_TIME_WAIT) continue;
        if (sock->type == SOCK_DGRAM && sock->reuse_address && other->reuse_address) continue;
        return -EADDRINUSE;
    }
    sock->local_ip = ip;
    sock->local_port = port;
    sock->bound = 1;
    return 0;
}
static int socket_ensure_bound(struct socket *sock, uint32_t destination_ip) {
    if (sock->bound && sock->local_port) {
        if (!sock->local_ip && destination_ip == 0x7f000001U) sock->local_ip = 0x7f000001U;
        return 0;
    }
    uint32_t local_ip = destination_ip == 0x7f000001U ? 0x7f000001U : config.ip;
    return socket_assign_local(sock, local_ip, 0);
}
static void tcp_input(uint32_t src_ip, uint32_t dst_ip, const uint8_t *segment, size_t length);
static int ip_output(uint32_t src_ip, uint32_t dst_ip, uint8_t protocol,
                     const uint8_t *payload, size_t length, int ttl);
static int socket_queue_packet(struct socket *sock, uint32_t src_ip, uint16_t src_port,
                               const uint8_t *data, size_t length) {
    if (sock->recv_shutdown) return -1;
    size_t count = 0;
    for (struct net_packet *packet = sock->recv_head; packet; packet = packet->next) count++;
    if (count >= SOCKET_RECV_QUEUE_LIMIT || sock->recv_queue_bytes + length > SOCKET_RECV_BYTES_LIMIT) {
        config.rx_dropped++;
        return -1;
    }
    struct net_packet *packet = kmalloc(sizeof(*packet) + length);
    if (!packet) return -1;
    memset(packet, 0, sizeof(*packet));
    packet->src_ip = src_ip;
    packet->src_port = src_port;
    packet->length = (uint16_t)length;
    memcpy(packet->data, data, length);
    if (sock->recv_tail) sock->recv_tail->next = packet;
    else sock->recv_head = packet;
    sock->recv_tail = packet;
    sock->recv_queue_bytes += length;
    socket_wake(sock);
    return 0;
}
static void arp_cache_update(uint32_t ip, const uint8_t mac[6]) {
    if (!ip) return;
    int slot = -1;
    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip) {
            slot = i;
            break;
        }
        if (!arp_cache[i].valid && slot < 0) slot = i;
    }
    if (slot < 0) slot = (int)(tick_count % ARP_CACHE_SIZE);
    arp_cache[slot].ip = ip;
    memcpy(arp_cache[slot].mac, mac, 6);
    arp_cache[slot].expires_at = tick_count + 120000;
    arp_cache[slot].valid = 1;
}
static int arp_cache_lookup(uint32_t ip, uint8_t mac[6]) {
    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip && arp_cache[i].expires_at > tick_count) {
            memcpy(mac, arp_cache[i].mac, 6);
            return 1;
        }
    }
    return 0;
}
static int ethernet_send(const uint8_t dst_mac[6], uint16_t ethertype,
                         const uint8_t *payload, size_t length) {
    if (length > ETH_MTU) return -EMSGSIZE;
    uint8_t frame[ETH_HEADER_SIZE + ETH_MTU];
    memcpy(frame, dst_mac, 6);
    memcpy(frame + 6, config.mac, 6);
    write_be16(frame + 12, ethertype);
    memcpy(frame + ETH_HEADER_SIZE, payload, length);
    return net_transmit_frame(frame, ETH_HEADER_SIZE + length);
}
static void arp_send(uint16_t operation, const uint8_t target_mac[6], uint32_t target_ip) {
    uint8_t packet[28];
    memset(packet, 0, sizeof(packet));
    write_be16(packet, 1);
    write_be16(packet + 2, 0x0800);
    packet[4] = 6;
    packet[5] = 4;
    write_be16(packet + 6, operation);
    memcpy(packet + 8, config.mac, 6);
    write_be32(packet + 14, config.ip);
    memcpy(packet + 18, target_mac, 6);
    write_be32(packet + 24, target_ip);
    ethernet_send(target_mac, 0x0806, packet, sizeof(packet));
}
static void pending_flush(uint32_t next_hop, const uint8_t mac[6]) {
    struct pending_ip **link = &pending_head;
    while (*link) {
        struct pending_ip *pending = *link;
        if (pending->next_hop != next_hop) {
            link = &pending->next;
            continue;
        }
        *link = pending->next;
        ethernet_send(mac, 0x0800, pending->data, pending->length);
        kfree(pending);
    }
    pending_tail = NULL;
    for (struct pending_ip *pending = pending_head; pending; pending = pending->next) {
        pending_tail = pending;
    }
}
static int send_ip_packet(uint32_t dst_ip, const uint8_t *packet, size_t length) {
    if (ip_is_local(dst_ip)) {
        struct net_packet *queued = kmalloc(sizeof(*queued) + length);
        if (!queued) return -ENOMEM;
        memset(queued, 0, sizeof(*queued));
        queued->length = (uint16_t)length;
        memcpy(queued->data, packet, length);
        if (loopback_tail) loopback_tail->next = queued;
        else loopback_head = queued;
        loopback_tail = queued;
        net_wake_thread();
        return 0;
    }
    if (!config.present) return -ENODEV;
    if (!config.link_up) return -ENETDOWN;
    uint8_t mac[6];
    if (ip_is_broadcast(dst_ip)) {
        memset(mac, 0xff, 6);
        return ethernet_send(mac, 0x0800, packet, length);
    }
    if (ip_is_multicast(dst_ip)) {
        mac[0] = 0x01;
        mac[1] = 0x00;
        mac[2] = 0x5e;
        mac[3] = (uint8_t)((dst_ip >> 16) & 0x7f);
        mac[4] = (uint8_t)(dst_ip >> 8);
        mac[5] = (uint8_t)dst_ip;
        return ethernet_send(mac, 0x0800, packet, length);
    }
    uint32_t next_hop;
    if (config.ip && config.netmask && (dst_ip & config.netmask) == (config.ip & config.netmask)) {
        next_hop = dst_ip;
    } else if (config.gateway) {
        next_hop = config.gateway;
    } else if (!config.ip) {
        return -ENETUNREACH;
    } else {
        return -ENETUNREACH;
    }
    if (arp_cache_lookup(next_hop, mac)) return ethernet_send(mac, 0x0800, packet, length);
    size_t pending_count = 0;
    for (struct pending_ip *pending = pending_head; pending; pending = pending->next) pending_count++;
    if (pending_count >= 64) return -ENOBUFS;
    struct pending_ip *pending = kmalloc(sizeof(*pending) + length);
    if (!pending) return -ENOMEM;
    memset(pending, 0, sizeof(*pending));
    pending->next_hop = next_hop;
    pending->length = (uint16_t)length;
    pending->deadline = tick_count + 1000;
    pending->retries = 0;
    memcpy(pending->data, packet, length);
    if (pending_tail) pending_tail->next = pending;
    else pending_head = pending;
    pending_tail = pending;
    uint8_t broadcast[6];
    memset(broadcast, 0xff, 6);
    arp_send(1, broadcast, next_hop);
    return 0;
}
static int ip_output(uint32_t src_ip, uint32_t dst_ip, uint8_t protocol,
                     const uint8_t *payload, size_t length, int ttl) {
    if (length > 65515) return -EMSGSIZE;
    if (!src_ip && !ip_is_broadcast(dst_ip)) {
        src_ip = ip_is_local(dst_ip) ? 0x7f000001U : config.ip;
    }
    if (!src_ip && !ip_is_broadcast(dst_ip)) return -ENETUNREACH;
    uint16_t identification = next_ip_id++;
    size_t offset = 0;
    int result = 0;
    do {
        size_t chunk = length - offset;
        size_t max_chunk = ETH_MTU - IP_HEADER_SIZE;
        int more_fragments = 0;
        if (chunk > max_chunk) {
            chunk = max_chunk & ~7U;
            more_fragments = 1;
        }
        uint8_t packet[ETH_MTU];
        memset(packet, 0, IP_HEADER_SIZE);
        packet[0] = 0x45;
        write_be16(packet + 2, (uint16_t)(IP_HEADER_SIZE + chunk));
        write_be16(packet + 4, identification);
        uint16_t fragment = (uint16_t)(offset / 8);
        if (more_fragments) fragment |= 0x2000U;
        write_be16(packet + 6, fragment);
        packet[8] = ttl > 0 && ttl < 256 ? (uint8_t)ttl : 64;
        packet[9] = protocol;
        write_be32(packet + 12, src_ip);
        write_be32(packet + 16, dst_ip);
        write_be16(packet + 10, checksum(packet, IP_HEADER_SIZE));
        memcpy(packet + IP_HEADER_SIZE, payload + offset, chunk);
        result = send_ip_packet(dst_ip, packet, IP_HEADER_SIZE + chunk);
        if (result != 0) return result;
        offset += chunk;
    } while (offset < length);
    return result;
}
static void icmp_send_error(uint32_t dst_ip, uint8_t type, uint8_t code,
                            const uint8_t *original, size_t original_length) {
    if (dst_ip == 0 || ip_is_broadcast(dst_ip) || ip_is_multicast(dst_ip)) return;
    if (original_length < IP_HEADER_SIZE) return;
    if (original[9] == IPPROTO_ICMP && original_length >= IP_HEADER_SIZE + 1 &&
        (original[IP_HEADER_SIZE] == 3 || original[IP_HEADER_SIZE] == 11)) return;
    size_t quote_length = original_length < IP_HEADER_SIZE + 8 ?
                          original_length : IP_HEADER_SIZE + 8;
    uint8_t message[8 + IP_HEADER_SIZE + 8];
    memset(message, 0, sizeof(message));
    message[0] = type;
    message[1] = code;
    memcpy(message + 8, original, quote_length);
    write_be16(message + 2, checksum(message, 8 + quote_length));
    ip_output(config.ip, dst_ip, IPPROTO_ICMP, message, 8 + quote_length, 64);
}
static void deliver_raw(uint32_t src_ip, uint32_t dst_ip, uint8_t protocol,
                        const uint8_t *payload, size_t length) {
    for (struct socket *sock = socket_list; sock; sock = sock->next) {
        if (sock->type != SOCK_RAW) continue;
        if (sock->protocol && sock->protocol != protocol) continue;
        if (sock->connected && sock->remote_ip != src_ip) continue;
        if (sock->bound && sock->local_ip && sock->local_ip != dst_ip) continue;
        if (length > 65535) continue;
        uint8_t *packet = kmalloc(IP_HEADER_SIZE + length);
        if (!packet) continue;
        memset(packet, 0, IP_HEADER_SIZE);
        packet[0] = 0x45;
        write_be16(packet + 2, (uint16_t)(IP_HEADER_SIZE + length));
        packet[8] = 64;
        packet[9] = protocol;
        write_be32(packet + 12, src_ip);
        write_be32(packet + 16, dst_ip);
        write_be16(packet + 10, checksum(packet, IP_HEADER_SIZE));
        memcpy(packet + IP_HEADER_SIZE, payload, length);
        socket_queue_packet(sock, src_ip, 0, packet, IP_HEADER_SIZE + length);
        kfree(packet);
    }
}
static void icmp_input(uint32_t src_ip, uint32_t dst_ip, const uint8_t *message, size_t length,
                       const uint8_t *ip_packet, size_t ip_length) {
    if (length < 8) return;
    if (checksum(message, length) != 0) return;
    uint8_t type = message[0];
    uint8_t code = message[1];
    if (type == 8) {
        uint8_t *reply = kmalloc(length);
        if (!reply) return;
        memcpy(reply, message, length);
        reply[0] = 0;
        reply[1] = 0;
        reply[2] = 0;
        reply[3] = 0;
        write_be16(reply + 2, checksum(reply, length));
        uint32_t reply_src = ip_is_local(dst_ip) ? dst_ip : config.ip;
        ip_output(reply_src, src_ip, IPPROTO_ICMP, reply, length, 64);
        kfree(reply);
    } else if (type == 3 || type == 11) {
        if (length >= 8 + IP_HEADER_SIZE + 8) {
            const uint8_t *quoted = message + 8;
            uint8_t quoted_protocol = quoted[9];
            uint32_t quoted_dst = read_be32(quoted + 16);
            const uint8_t *quoted_transport = quoted + IP_HEADER_SIZE;
            uint16_t quoted_src_port = read_be16(quoted_transport);
            uint16_t quoted_dst_port = read_be16(quoted_transport + 2);
            int error = type == 11 ? EHOSTUNREACH :
                        code == 3 ? ECONNREFUSED : EHOSTUNREACH;
            for (struct socket *sock = socket_list; sock; sock = sock->next) {
                if (sock->protocol != quoted_protocol) continue;
                if (sock->local_port != quoted_src_port) continue;
                if (sock->connected && (sock->remote_ip != quoted_dst ||
                                        sock->remote_port != quoted_dst_port)) continue;
                sock->error = error;
                if (sock->type == SOCK_STREAM && sock->state == TCP_SYN_SENT) {
                    sock->state = TCP_CLOSED;
                }
                socket_wake(sock);
            }
        }
    }
    deliver_raw(src_ip, dst_ip, IPPROTO_ICMP, message, length);
    (void)ip_packet;
    (void)ip_length;
}
static void udp_input(uint32_t src_ip, uint32_t dst_ip, const uint8_t *segment, size_t length,
                      const uint8_t *ip_packet, size_t ip_length) {
    if (length < 8) return;
    uint16_t src_port = read_be16(segment);
    uint16_t dst_port = read_be16(segment + 2);
    uint16_t udp_length = read_be16(segment + 4);
    uint16_t udp_checksum = read_be16(segment + 6);
    if (udp_length < 8 || udp_length > length) return;
    if (udp_checksum && transport_checksum(src_ip, dst_ip, IPPROTO_UDP, segment, udp_length) != 0) return;
    struct socket *best = NULL;
    int best_score = -1;
    for (struct socket *sock = socket_list; sock; sock = sock->next) {
        if (sock->type != SOCK_DGRAM || sock->protocol != IPPROTO_UDP) continue;
        if (!sock->bound || sock->local_port != dst_port) continue;
        if (sock->local_ip && sock->local_ip != dst_ip && !ip_is_broadcast(dst_ip)) continue;
        if (sock->connected && (sock->remote_ip != src_ip || sock->remote_port != src_port)) continue;
        int score = 0;
        if (sock->local_ip == dst_ip) score += 2;
        if (sock->connected) score += 4;
        if (score > best_score) {
            best = sock;
            best_score = score;
        }
    }
    if (!best) {
        if (!ip_is_broadcast(dst_ip) && !ip_is_multicast(dst_ip)) {
            icmp_send_error(src_ip, 3, 3, ip_packet, ip_length);
        }
        deliver_raw(src_ip, dst_ip, IPPROTO_UDP, segment, udp_length);
        return;
    }
    socket_queue_packet(best, src_ip, src_port, segment + 8, udp_length - 8);
    deliver_raw(src_ip, dst_ip, IPPROTO_UDP, segment, udp_length);
}
static void ip_dispatch(uint32_t src_ip, uint32_t dst_ip, uint8_t protocol,
                        const uint8_t *payload, size_t length,
                        const uint8_t *ip_packet, size_t ip_length) {
    if (protocol == IPPROTO_ICMP) icmp_input(src_ip, dst_ip, payload, length, ip_packet, ip_length);
    else if (protocol == IPPROTO_UDP) udp_input(src_ip, dst_ip, payload, length, ip_packet, ip_length);
    else if (protocol == IPPROTO_TCP) {
        tcp_input(src_ip, dst_ip, payload, length);
        deliver_raw(src_ip, dst_ip, protocol, payload, length);
    } else {
        deliver_raw(src_ip, dst_ip, protocol, payload, length);
    }
}
static void ip_fragment_input(uint32_t src_ip, uint32_t dst_ip, uint8_t protocol,
                              uint16_t identification, uint16_t fragment_offset,
                              int more_fragments, const uint8_t *payload, size_t length,
                              const uint8_t *ip_packet, size_t ip_length) {
    size_t offset = (size_t)fragment_offset * 8;
    if (offset + length > 65535) return;
    struct ip_fragment *fragment = NULL;
    for (struct ip_fragment *entry = fragment_list; entry; entry = entry->next) {
        if (entry->src_ip == src_ip && entry->dst_ip == dst_ip &&
            entry->identification == identification && entry->protocol == protocol) {
            fragment = entry;
            break;
        }
    }
    if (!fragment) {
        fragment = kmalloc(sizeof(*fragment));
        if (!fragment) return;
        memset(fragment, 0, sizeof(*fragment));
        fragment->data = kmalloc(65536);
        fragment->present = kmalloc(65536);
        if (!fragment->data || !fragment->present) {
            kfree(fragment->data);
            kfree(fragment->present);
            kfree(fragment);
            return;
        }
        memset(fragment->present, 0, 65536);
        fragment->src_ip = src_ip;
        fragment->dst_ip = dst_ip;
        fragment->identification = identification;
        fragment->protocol = protocol;
        fragment->deadline = tick_count + 15000;
        fragment->next = fragment_list;
        fragment_list = fragment;
    }
    for (size_t i = 0; i < length; i++) {
        if (!fragment->present[offset + i]) {
            fragment->present[offset + i] = 1;
            fragment->received_bytes++;
        }
        fragment->data[offset + i] = payload[i];
    }
    if (!more_fragments) fragment->total_length = (uint16_t)(offset + length);
    if (fragment->total_length && fragment->received_bytes >= fragment->total_length) {
        int complete = 1;
        for (size_t i = 0; i < fragment->total_length; i++) {
            if (!fragment->present[i]) complete = 0;
        }
        if (complete) {
            uint8_t *assembled = kmalloc(fragment->total_length);
            if (assembled) {
                memcpy(assembled, fragment->data, fragment->total_length);
                struct ip_fragment **link = &fragment_list;
                while (*link && *link != fragment) link = &(*link)->next;
                if (*link) *link = fragment->next;
                uint16_t total = fragment->total_length;
                kfree(fragment->data);
                kfree(fragment->present);
                kfree(fragment);
                ip_dispatch(src_ip, dst_ip, protocol, assembled, total, ip_packet, ip_length);
                kfree(assembled);
            }
        }
    }
}
static void ip_input(const uint8_t *packet, size_t length) {
    if (length < IP_HEADER_SIZE) return;
    uint8_t version = packet[0] >> 4;
    size_t header_length = (packet[0] & 0x0fU) * 4;
    if (version != 4 || header_length < IP_HEADER_SIZE || header_length > length) return;
    uint16_t total_length = read_be16(packet + 2);
    if (total_length < header_length || total_length > length) return;
    if (checksum(packet, header_length) != 0) return;
    uint32_t src_ip = read_be32(packet + 12);
    uint32_t dst_ip = read_be32(packet + 16);
    if (config.ip && !ip_is_local(dst_ip) && !ip_is_broadcast(dst_ip) &&
        !ip_is_multicast(dst_ip)) return;
    uint16_t fragment_field = read_be16(packet + 6);
    uint16_t fragment_offset = fragment_field & 0x1fffU;
    int more_fragments = (fragment_field & 0x2000U) != 0;
    uint8_t protocol = packet[9];
    const uint8_t *payload = packet + header_length;
    size_t payload_length = total_length - header_length;
    if (more_fragments || fragment_offset) {
        ip_fragment_input(src_ip, dst_ip, protocol, read_be16(packet + 4),
                          fragment_offset, more_fragments, payload, payload_length,
                          packet, total_length);
        return;
    }
    ip_dispatch(src_ip, dst_ip, protocol, payload, payload_length, packet, total_length);
}
static void arp_input(const uint8_t *packet, size_t length) {
    if (length < 28) return;
    if (read_be16(packet) != 1 || read_be16(packet + 2) != 0x0800) return;
    if (packet[4] != 6 || packet[5] != 4) return;
    uint16_t operation = read_be16(packet + 6);
    const uint8_t *sender_mac = packet + 8;
    uint32_t sender_ip = read_be32(packet + 14);
    uint32_t target_ip = read_be32(packet + 24);
    arp_cache_update(sender_ip, sender_mac);
    pending_flush(sender_ip, sender_mac);
    if (operation == 1 && config.ip && target_ip == config.ip) {
        arp_send(2, sender_mac, sender_ip);
    }
}
void net_input_frame(const uint8_t *frame, size_t len) {
    if (len < ETH_HEADER_SIZE) return;
    const uint8_t *dst_mac = frame;
    int broadcast = 1;
    for (int i = 0; i < 6; i++) {
        if (dst_mac[i] != 0xff) broadcast = 0;
    }
    int multicast = (dst_mac[0] & 1) && !broadcast;
    if (!broadcast && !multicast && memcmp(dst_mac, config.mac, 6) != 0) return;
    config.rx_packets++;
    config.rx_bytes += len;
    uint16_t ethertype = read_be16(frame + 12);
    if (ethertype == 0x0806) arp_input(frame + ETH_HEADER_SIZE, len - ETH_HEADER_SIZE);
    else if (ethertype == 0x0800) ip_input(frame + ETH_HEADER_SIZE, len - ETH_HEADER_SIZE);
}
#define TCP_FIN 0x01
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_PSH 0x08
#define TCP_ACK 0x10
#define TCP_URG 0x20
static uint32_t tcp_local_ip(struct socket *sock) {
    if (sock->local_ip) return sock->local_ip;
    if (sock->remote_ip == 0x7f000001U) return 0x7f000001U;
    return config.ip;
}
static int tcp_send_segment(struct socket *sock, uint32_t sequence, uint8_t flags,
                            const uint8_t *payload, size_t length) {
    size_t header_length = flags & TCP_SYN ? 24 : 20;
    uint8_t segment[24 + TCP_MSS];
    if (length > TCP_MSS) return -EMSGSIZE;
    memset(segment, 0, header_length);
    write_be16(segment, sock->local_port);
    write_be16(segment + 2, sock->remote_port);
    write_be32(segment + 4, sequence);
    uint32_t ack = flags & TCP_ACK ? sock->rcv_nxt : 0;
    write_be32(segment + 8, ack);
    segment[12] = (uint8_t)((header_length / 4) << 4);
    segment[13] = flags;
    size_t window = sock->recv_capacity > sock->recv_length ?
                    sock->recv_capacity - sock->recv_length : 0;
    if (window > 65535) window = 65535;
    write_be16(segment + 14, (uint16_t)window);
    if (flags & TCP_SYN) {
        segment[20] = 2;
        segment[21] = 4;
        write_be16(segment + 22, TCP_MSS);
    }
    if (length) memcpy(segment + header_length, payload, length);
    uint32_t src_ip = tcp_local_ip(sock);
    write_be16(segment + 16, transport_checksum(src_ip, sock->remote_ip, IPPROTO_TCP,
                                                segment, header_length + length));
    int result = ip_output(src_ip, sock->remote_ip, IPPROTO_TCP, segment,
                           header_length + length, sock->ttl);
    if (result == 0) {
        sock->last_send_at = tick_count;
        if ((flags & (TCP_SYN | TCP_FIN)) || length) {
            if (!sock->retransmit_at) sock->retransmit_at = tick_count + (uint64_t)sock->rto_ms;
        }
    }
    return result;
}
static void tcp_send_ack(struct socket *sock) {
    tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
}
static void tcp_send_reset(uint32_t src_ip, uint32_t dst_ip, uint16_t src_port, uint16_t dst_port,
                           uint32_t sequence, uint32_t ack, uint8_t flags, size_t payload_length) {
    uint8_t segment[20];
    memset(segment, 0, sizeof(segment));
    write_be16(segment, dst_port);
    write_be16(segment + 2, src_port);
    uint32_t reset_sequence = flags & TCP_ACK ? ack : 0;
    uint32_t reset_ack = sequence + (uint32_t)payload_length +
                         ((flags & TCP_SYN) ? 1 : 0) + ((flags & TCP_FIN) ? 1 : 0);
    write_be32(segment + 4, reset_sequence);
    write_be32(segment + 8, flags & TCP_ACK ? 0 : reset_ack);
    segment[12] = 5 << 4;
    segment[13] = flags & TCP_ACK ? TCP_RST : TCP_RST | TCP_ACK;
    write_be16(segment + 16, transport_checksum(dst_ip, src_ip, IPPROTO_TCP,
                                                segment, sizeof(segment)));
    ip_output(dst_ip, src_ip, IPPROTO_TCP, segment, sizeof(segment), 64);
}
static void tcp_send_pending(struct socket *sock) {
    if (sock->state != TCP_ESTABLISHED && sock->state != TCP_CLOSE_WAIT &&
        sock->state != TCP_FIN_WAIT_1 && sock->state != TCP_FIN_WAIT_2 &&
        sock->state != TCP_CLOSING && sock->state != TCP_LAST_ACK) return;
    uint32_t unacked = sock->snd_nxt - sock->snd_una;
    if (sock->fin_sent && sock->snd_nxt == sock->fin_sequence + 1) unacked--;
    if (unacked > sock->send_length) unacked = (uint32_t)sock->send_length;
    size_t sent_offset = unacked;
    while (sent_offset < sock->send_length) {
        uint32_t in_flight = sock->snd_nxt - sock->snd_una;
        if (sock->fin_sent && sock->snd_nxt == sock->fin_sequence + 1) in_flight--;
        if (in_flight >= sock->peer_window) break;
        size_t window_left = sock->peer_window - in_flight;
        size_t chunk = sock->send_length - sent_offset;
        if (chunk > sock->peer_mss) chunk = sock->peer_mss;
        if (chunk > window_left) chunk = window_left;
        if (!chunk) break;
        uint8_t flags = TCP_ACK;
        if (sent_offset + chunk == sock->send_length) flags |= TCP_PSH;
        if (tcp_send_segment(sock, sock->snd_nxt, flags,
                             sock->send_buffer + sent_offset, chunk) != 0) break;
        sock->snd_nxt += (uint32_t)chunk;
        sent_offset += chunk;
    }
    if (sock->fin_sent && !sock->fin_acked && sock->snd_nxt == sock->fin_sequence &&
        sent_offset >= sock->send_length) {
        if (tcp_send_segment(sock, sock->fin_sequence, TCP_FIN | TCP_ACK, NULL, 0) == 0) {
            sock->snd_nxt = sock->fin_sequence + 1;
        }
    }
}
static void tcp_maybe_destroy_orphan(struct socket *sock) {
    if (sock->orphan && sock->refs <= 0 &&
        (sock->state == TCP_CLOSED ||
         (sock->state == TCP_TIME_WAIT && tick_count >= sock->time_wait_until))) {
        socket_destroy(sock);
    }
}
static void tcp_close_socket(struct socket *sock) {
    if (sock->listening || sock->state == TCP_LISTEN) {
        sock->listening = 0;
        sock->state = TCP_CLOSED;
        struct socket *child = sock->accept_head;
        sock->accept_head = NULL;
        sock->accept_tail = NULL;
        while (child) {
            struct socket *next = child->accept_next;
            child->accept_next = NULL;
            child->listener = NULL;
            if (child->state == TCP_SYN_RCVD || child->state == TCP_ESTABLISHED) {
                tcp_send_segment(child, child->snd_nxt, TCP_RST | TCP_ACK, NULL, 0);
            }
            child->state = TCP_CLOSED;
            if (child->refs <= 0) socket_destroy(child);
            child = next;
        }
        socket_wake(sock);
        return;
    }
    if (sock->state == TCP_SYN_SENT || sock->state == TCP_SYN_RCVD) {
        sock->state = TCP_CLOSED;
        sock->error = ECONNABORTED;
        socket_wake(sock);
        return;
    }
    if (sock->state == TCP_ESTABLISHED || sock->state == TCP_CLOSE_WAIT) {
        if (!sock->fin_sent) {
            sock->fin_sent = 1;
            sock->fin_sequence = sock->snd_una + (uint32_t)sock->send_length;
        }
        sock->send_shutdown = 1;
        sock->state = sock->state == TCP_ESTABLISHED ? TCP_FIN_WAIT_1 : TCP_LAST_ACK;
        tcp_send_pending(sock);
        socket_wake(sock);
    }
}
static struct socket *tcp_lookup(uint32_t src_ip, uint16_t src_port,
                                 uint32_t dst_ip, uint16_t dst_port) {
    struct socket *listener = NULL;
    for (struct socket *sock = socket_list; sock; sock = sock->next) {
        if (sock->type != SOCK_STREAM || sock->protocol != IPPROTO_TCP) continue;
        if (sock->local_port != dst_port) continue;
        if (sock->local_ip && sock->local_ip != dst_ip) continue;
        if (sock->listening) {
            listener = sock;
            continue;
        }
        if (sock->remote_ip == src_ip && sock->remote_port == src_port) return sock;
    }
    return listener;
}
static void tcp_append_received(struct socket *sock, const uint8_t *data, size_t length) {
    if (!length) return;
    size_t space = sock->recv_capacity > sock->recv_length ?
                   sock->recv_capacity - sock->recv_length : 0;
    if (length > space) length = space;
    memcpy(sock->recv_buffer + sock->recv_length, data, length);
    sock->recv_length += length;
    sock->rcv_nxt += (uint32_t)length;
}
static void tcp_drain_out_of_order(struct socket *sock) {
    int progress = 1;
    while (progress) {
        progress = 0;
        struct tcp_segment **link = &sock->out_of_order;
        while (*link) {
            struct tcp_segment *segment = *link;
            uint32_t segment_end = segment->sequence + segment->length;
            if (sequence_before_equal(segment_end, sock->rcv_nxt) && !(segment->flags & TCP_FIN)) {
                *link = segment->next;
                kfree(segment);
                progress = 1;
                continue;
            }
            if (sequence_before_equal(segment->sequence, sock->rcv_nxt)) {
                size_t skip = sequence_before(segment->sequence, sock->rcv_nxt) ?
                              (size_t)(sock->rcv_nxt - segment->sequence) : 0;
                if (skip < segment->length) {
                    tcp_append_received(sock, segment->data + skip, segment->length - skip);
                }
                if ((segment->flags & TCP_FIN) &&
                    segment_end == sock->rcv_nxt && !sock->fin_received) {
                    sock->fin_received = 1;
                    sock->rcv_nxt++;
                }
                *link = segment->next;
                kfree(segment);
                progress = 1;
                continue;
            }
            link = &segment->next;
        }
    }
}
static void tcp_queue_out_of_order(struct socket *sock, uint32_t sequence, uint8_t flags,
                                   const uint8_t *data, size_t length) {
    size_t total = 0;
    for (struct tcp_segment *segment = sock->out_of_order; segment; segment = segment->next) {
        if (segment->sequence == sequence && segment->length == length) return;
        total += segment->length;
    }
    if (total + length > TCP_BUFFER_SIZE) return;
    struct tcp_segment *segment = kmalloc(sizeof(*segment) + length);
    if (!segment) return;
    memset(segment, 0, sizeof(*segment));
    segment->sequence = sequence;
    segment->length = (uint16_t)length;
    segment->flags = flags;
    memcpy(segment->data, data, length);
    struct tcp_segment **link = &sock->out_of_order;
    while (*link && sequence_before((*link)->sequence, sequence)) link = &(*link)->next;
    segment->next = *link;
    *link = segment;
}
static void tcp_parse_options(struct socket *sock, const uint8_t *options, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        uint8_t kind = options[offset];
        if (kind == 0) break;
        if (kind == 1) {
            offset++;
            continue;
        }
        if (offset + 1 >= length) break;
        uint8_t option_length = options[offset + 1];
        if (option_length < 2 || offset + option_length > length) break;
        if (kind == 2 && option_length == 4) {
            uint16_t mss = read_be16(options + offset + 2);
            if (mss >= 128 && mss <= TCP_MSS) sock->peer_mss = mss;
        }
        offset += option_length;
    }
}
static void tcp_input(uint32_t src_ip, uint32_t dst_ip, const uint8_t *segment, size_t length) {
    if (length < 20) return;
    uint16_t src_port = read_be16(segment);
    uint16_t dst_port = read_be16(segment + 2);
    uint32_t sequence = read_be32(segment + 4);
    uint32_t ack = read_be32(segment + 8);
    size_t header_length = (segment[12] >> 4) * 4;
    uint8_t flags = segment[13];
    uint16_t window = read_be16(segment + 14);
    if (header_length < 20 || header_length > length) return;
    if (transport_checksum(src_ip, dst_ip, IPPROTO_TCP, segment, length) != 0) return;
    const uint8_t *payload = segment + header_length;
    size_t payload_length = length - header_length;
    struct socket *sock = tcp_lookup(src_ip, src_port, dst_ip, dst_port);
    if (!sock) {
        if (!(flags & TCP_RST)) {
            tcp_send_reset(src_ip, dst_ip, src_port, dst_port, sequence, ack, flags, payload_length);
        }
        return;
    }
    if (sock->listening) {
        if ((flags & TCP_RST) || !(flags & TCP_SYN) || (flags & TCP_ACK)) return;
        size_t pending = 0;
        for (struct socket *child = sock->accept_head; child; child = child->accept_next) pending++;
        if ((int)pending >= sock->backlog) return;
        struct socket *child = socket_alloc(SOCK_STREAM, IPPROTO_TCP);
        if (!child) return;
        child->refs = 0;
        child->orphan = 1;
        child->listener = sock;
        child->bound = 1;
        child->connected = 1;
        child->local_ip = dst_ip;
        child->local_port = dst_port;
        child->remote_ip = src_ip;
        child->remote_port = src_port;
        child->state = TCP_SYN_RCVD;
        child->initial_sequence = (uint32_t)rdtsc() ^ (uint32_t)tick_count ^ ((uint32_t)dst_port << 16);
        child->snd_una = child->initial_sequence;
        child->snd_nxt = child->initial_sequence + 1;
        child->rcv_nxt = sequence + 1;
        child->peer_window = window;
        child->rto_ms = TCP_INITIAL_RTO_MS;
        child->retransmit_at = tick_count + TCP_INITIAL_RTO_MS;
        tcp_parse_options(child, segment + 20, header_length - 20);
        if (sock->accept_tail) sock->accept_tail->accept_next = child;
        else sock->accept_head = child;
        sock->accept_tail = child;
        tcp_send_segment(child, child->initial_sequence, TCP_SYN | TCP_ACK, NULL, 0);
        return;
    }
    sock->peer_window = window;
    if (flags & TCP_RST) {
        if (sock->state == TCP_SYN_SENT) sock->error = ECONNREFUSED;
        else if (sock->state != TCP_TIME_WAIT) sock->error = ECONNRESET;
        sock->state = TCP_CLOSED;
        sock->connected = 0;
        socket_wake(sock);
        tcp_maybe_destroy_orphan(sock);
        return;
    }
    if (sock->state == TCP_SYN_SENT) {
        if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK) &&
            ack == sock->initial_sequence + 1) {
            sock->snd_una = ack;
            sock->snd_nxt = ack;
            sock->rcv_nxt = sequence + 1;
            sock->state = TCP_ESTABLISHED;
            sock->connected = 1;
            sock->error = 0;
            sock->retransmit_at = 0;
            sock->retransmit_count = 0;
            sock->rto_ms = TCP_INITIAL_RTO_MS;
            tcp_parse_options(sock, segment + 20, header_length - 20);
            tcp_send_ack(sock);
            tcp_send_pending(sock);
            socket_wake(sock);
        } else if ((flags & TCP_SYN) && !(flags & TCP_ACK)) {
            sock->rcv_nxt = sequence + 1;
            sock->state = TCP_SYN_RCVD;
            tcp_send_segment(sock, sock->initial_sequence, TCP_SYN | TCP_ACK, NULL, 0);
        }
        return;
    }
    if (sock->state == TCP_SYN_RCVD) {
        if ((flags & TCP_ACK) && ack == sock->initial_sequence + 1) {
            sock->snd_una = ack;
            sock->snd_nxt = ack;
            sock->state = TCP_ESTABLISHED;
            sock->connected = 1;
            sock->retransmit_at = 0;
            sock->retransmit_count = 0;
            if (sock->listener) {
                sock->accept_ready = 1;
                socket_wake(sock->listener);
            }
            socket_wake(sock);
        } else if (flags & TCP_SYN) {
            tcp_send_segment(sock, sock->initial_sequence, TCP_SYN | TCP_ACK, NULL, 0);
        }
        return;
    }
    if (sock->state == TCP_CLOSED) {
        tcp_send_reset(src_ip, dst_ip, src_port, dst_port, sequence, ack, flags, payload_length);
        return;
    }
    int ack_advanced = 0;
    if (flags & TCP_ACK) {
        uint32_t ack_limit = sock->snd_nxt;
        if (sequence_after(ack, sock->snd_una) && sequence_before_equal(ack, ack_limit)) {
            uint32_t acked = ack - sock->snd_una;
            if (sock->fin_sent && sequence_after(ack, sock->fin_sequence)) {
                sock->fin_acked = 1;
                if (acked > 0) acked--;
            }
            if (acked > sock->send_length) acked = (uint32_t)sock->send_length;
            if (acked) {
                memmove(sock->send_buffer, sock->send_buffer + acked,
                        sock->send_length - acked);
                sock->send_length -= acked;
            }
            sock->snd_una = ack;
            ack_advanced = 1;
            sock->retransmit_count = 0;
            sock->rto_ms = TCP_INITIAL_RTO_MS;
            if (sock->snd_una == sock->snd_nxt) sock->retransmit_at = 0;
            else sock->retransmit_at = tick_count + (uint64_t)sock->rto_ms;
            if (sock->state == TCP_FIN_WAIT_1 && sock->fin_acked) sock->state = TCP_FIN_WAIT_2;
            else if (sock->state == TCP_CLOSING && sock->fin_acked) {
                sock->state = TCP_TIME_WAIT;
                sock->time_wait_until = tick_count + TCP_TIME_WAIT_MS;
            } else if (sock->state == TCP_LAST_ACK && sock->fin_acked) {
                sock->state = TCP_CLOSED;
                sock->connected = 0;
            }
        }
    }
    int need_ack = 0;
    if (payload_length || (flags & TCP_FIN)) {
        uint32_t data_sequence = sequence;
        const uint8_t *data = payload;
        size_t data_length = payload_length;
        if (sequence_before(data_sequence, sock->rcv_nxt)) {
            size_t skip = (size_t)(sock->rcv_nxt - data_sequence);
            if (skip >= data_length) {
                data_length = 0;
                data_sequence = sock->rcv_nxt;
            } else {
                data += skip;
                data_length -= skip;
                data_sequence = sock->rcv_nxt;
            }
        }
        uint32_t receive_limit = sock->rcv_nxt +
            (uint32_t)(sock->recv_capacity - sock->recv_length);
        if (sequence_before(data_sequence, receive_limit) || data_length == 0) {
            if (data_sequence == sock->rcv_nxt) {
                size_t accepted = data_length;
                size_t space = sock->recv_capacity - sock->recv_length;
                if (accepted > space) accepted = space;
                tcp_append_received(sock, data, accepted);
                if ((flags & TCP_FIN) && accepted == data_length && !sock->fin_received) {
                    sock->fin_received = 1;
                    sock->rcv_nxt++;
                }
                tcp_drain_out_of_order(sock);
            } else if (sequence_after(data_sequence, sock->rcv_nxt)) {
                tcp_queue_out_of_order(sock, data_sequence, flags, data, data_length);
            }
        }
        need_ack = 1;
    }
    if (sock->fin_received) {
        if (sock->state == TCP_ESTABLISHED) sock->state = TCP_CLOSE_WAIT;
        else if (sock->state == TCP_FIN_WAIT_1) {
            sock->state = sock->fin_acked ? TCP_TIME_WAIT : TCP_CLOSING;
            if (sock->state == TCP_TIME_WAIT) sock->time_wait_until = tick_count + TCP_TIME_WAIT_MS;
        } else if (sock->state == TCP_FIN_WAIT_2) {
            sock->state = TCP_TIME_WAIT;
            sock->time_wait_until = tick_count + TCP_TIME_WAIT_MS;
        }
    }
    if (need_ack || ack_advanced) tcp_send_ack(sock);
    if (ack_advanced) tcp_send_pending(sock);
    socket_wake(sock);
    tcp_maybe_destroy_orphan(sock);
}
static int tcp_retransmit(struct socket *sock) {
    if (sock->state == TCP_SYN_SENT) {
        tcp_send_segment(sock, sock->initial_sequence, TCP_SYN, NULL, 0);
    } else if (sock->state == TCP_SYN_RCVD) {
        tcp_send_segment(sock, sock->initial_sequence, TCP_SYN | TCP_ACK, NULL, 0);
    } else if (sock->send_length > 0) {
        size_t chunk = sock->send_length;
        if (chunk > sock->peer_mss) chunk = sock->peer_mss;
        tcp_send_segment(sock, sock->snd_una, TCP_ACK | TCP_PSH, sock->send_buffer, chunk);
    } else if (sock->fin_sent && !sock->fin_acked && sock->snd_nxt == sock->fin_sequence + 1) {
        tcp_send_segment(sock, sock->fin_sequence, TCP_FIN | TCP_ACK, NULL, 0);
    } else {
        sock->retransmit_at = 0;
        return 0;
    }
    sock->retransmit_count++;
    if (sock->rto_ms < TCP_MAX_RTO_MS) sock->rto_ms *= 2;
    sock->retransmit_at = tick_count + (uint64_t)sock->rto_ms;
    if (sock->retransmit_count > 8) {
        sock->error = ETIMEDOUT;
        sock->state = TCP_CLOSED;
        sock->connected = 0;
        socket_wake(sock);
        if (sock->orphan && sock->refs <= 0) {
            socket_destroy(sock);
            return 1;
        }
    }
    return 0;
}
static int socket_read(struct file *f, void *buf, size_t len) {
    return net_socket_recvfrom(f, buf, len, 0, NULL, NULL);
}
static int socket_write(struct file *f, const void *buf, size_t len) {
    return net_socket_sendto(f, buf, len, 0, NULL, 0);
}
static int socket_poll(struct file *f, int events) {
    return net_socket_poll(f, events);
}
static void socket_release(struct inode *inode) {
    struct socket *sock = inode->private;
    if (sock) {
        sock->refs--;
        sock->orphan = 1;
        if (sock->type == SOCK_STREAM) tcp_close_socket(sock);
        else sock->state = TCP_CLOSED;
        if (sock->refs <= 0 && sock->state == TCP_CLOSED) socket_destroy(sock);
        else tcp_maybe_destroy_orphan(sock);
    }
    kfree(inode);
}
static const struct inode_ops socket_ops = {
    .read = socket_read,
    .write = socket_write,
    .poll = socket_poll,
    .release = socket_release
};
int net_socket_create(int domain, int type, int protocol, struct file **out) {
    if (domain != AF_INET) return -EAFNOSUPPORT;
    int base_type = type & 0x0f;
    if (base_type == SOCK_STREAM) {
        if (protocol && protocol != IPPROTO_TCP) return -EPROTONOSUPPORT;
        protocol = IPPROTO_TCP;
    } else if (base_type == SOCK_DGRAM) {
        if (protocol && protocol != IPPROTO_UDP) return -EPROTONOSUPPORT;
        protocol = IPPROTO_UDP;
    } else if (base_type == SOCK_RAW) {
        if (current_task && current_task->euid != 0) return -EPERM;
    } else return -EPROTOTYPE;
    struct socket *sock = socket_alloc(base_type, protocol);
    if (!sock) return -ENOMEM;
    struct inode *inode = inode_alloc(S_IFSOCK | 0600, &socket_ops);
    if (!inode) {
        socket_destroy(sock);
        return -ENOMEM;
    }
    inode->private = sock;
    inode->dev_id = 4;
    int flags = O_RDWR;
    if (type & SOCK_NONBLOCK) flags |= O_NONBLOCK;
    if (type & SOCK_CLOEXEC) flags |= O_CLOEXEC;
    struct file *f = file_alloc(inode, flags);
    if (!f) {
        inode_put(inode);
        return -ENOMEM;
    }
    f->private = sock;
    *out = f;
    return 0;
}
int net_socket_bind(struct file *f, const struct sockaddr *addr, uint32_t addr_len) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    if (sock->bound) return -EINVAL;
    uint32_t ip;
    uint16_t port;
    int result = parse_sockaddr(addr, addr_len, &ip, &port);
    if (result != 0) return result;
    if (sock->type == SOCK_RAW) {
        sock->local_ip = ip;
        sock->bound = 1;
        return 0;
    }
    if (port && port < 1024 && current_task && current_task->euid != 0) return -EACCES;
    return socket_assign_local(sock, ip, port);
}
int net_socket_connect(struct file *f, const struct sockaddr *addr, uint32_t addr_len) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    uint32_t ip;
    uint16_t port;
    int result = parse_sockaddr(addr, addr_len, &ip, &port);
    if (result != 0) return result;
    if (sock->type != SOCK_STREAM) {
        result = socket_ensure_bound(sock, ip);
        if (result != 0) return result;
        sock->remote_ip = ip;
        sock->remote_port = port;
        sock->connected = 1;
        sock->error = 0;
        return 0;
    }
    if (sock->state == TCP_ESTABLISHED || sock->state == TCP_CLOSE_WAIT) return -EISCONN;
    if (sock->state == TCP_SYN_SENT || sock->state == TCP_SYN_RCVD) {
        if (f->flags & O_NONBLOCK) return -EALREADY;
    } else {
        if (!port) return -EINVAL;
        result = socket_ensure_bound(sock, ip);
        if (result != 0) return result;
        if (!sock->local_ip) sock->local_ip = ip == 0x7f000001U ? ip : config.ip;
        if (!sock->local_ip) return -ENETUNREACH;
        sock->remote_ip = ip;
        sock->remote_port = port;
        sock->initial_sequence = (uint32_t)rdtsc() ^ (uint32_t)tick_count ^
                                 ((uint32_t)sock->local_port << 16);
        sock->snd_una = sock->initial_sequence;
        sock->snd_nxt = sock->initial_sequence + 1;
        sock->rcv_nxt = 0;
        sock->state = TCP_SYN_SENT;
        sock->error = 0;
        sock->retransmit_count = 0;
        sock->rto_ms = TCP_INITIAL_RTO_MS;
        sock->connect_deadline = tick_count + (sock->send_timeout_ms ? sock->send_timeout_ms : 10000);
        result = tcp_send_segment(sock, sock->initial_sequence, TCP_SYN, NULL, 0);
        if (result != 0 && result != -EAGAIN) {
            sock->state = TCP_CLOSED;
            return result;
        }
    }
    if (f->flags & O_NONBLOCK) return -EINPROGRESS;
    while (sock->state == TCP_SYN_SENT || sock->state == TCP_SYN_RCVD) {
        if (sock->error) return -sock->error;
        if (tick_count >= sock->connect_deadline) {
            sock->state = TCP_CLOSED;
            sock->error = ETIMEDOUT;
            return -ETIMEDOUT;
        }
        result = socket_wait(sock, sock->connect_deadline);
        if (result == -EINTR) return result;
    }
    if (sock->state == TCP_ESTABLISHED || sock->state == TCP_CLOSE_WAIT) return 0;
    return sock->error ? -sock->error : -ECONNREFUSED;
}
int net_socket_listen(struct file *f, int backlog) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    if (sock->type != SOCK_STREAM) return -EOPNOTSUPP;
    if (!sock->bound) {
        int result = socket_assign_local(sock, config.ip, 0);
        if (result != 0) return result;
    }
    if (backlog < 1) backlog = 1;
    if (backlog > 128) backlog = 128;
    sock->backlog = backlog;
    sock->listening = 1;
    sock->state = TCP_LISTEN;
    return 0;
}
int net_socket_accept(struct file *f, struct sockaddr *addr, uint32_t *addr_len,
                      int flags, struct file **out) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    if (!sock->listening) return -EINVAL;
    uint64_t deadline = deadline_from_timeout(sock->recv_timeout_ms);
    for (;;) {
        struct socket *child = sock->accept_head;
        while (child && !child->accept_ready) child = child->accept_next;
        if (child) {
            struct socket **link = &sock->accept_head;
            while (*link && *link != child) link = &(*link)->accept_next;
            if (*link) *link = child->accept_next;
            sock->accept_tail = NULL;
            for (struct socket *entry = sock->accept_head; entry; entry = entry->accept_next) {
                sock->accept_tail = entry;
            }
            child->accept_next = NULL;
            child->listener = NULL;
            child->orphan = 0;
            child->refs = 1;
            struct inode *inode = inode_alloc(S_IFSOCK | 0600, &socket_ops);
            if (!inode) {
                child->refs = 0;
                child->orphan = 1;
                tcp_close_socket(child);
                return -ENOMEM;
            }
            inode->private = child;
            inode->dev_id = 4;
            int file_flags = O_RDWR;
            if (flags & SOCK_NONBLOCK) file_flags |= O_NONBLOCK;
            if (flags & SOCK_CLOEXEC) file_flags |= O_CLOEXEC;
            struct file *accepted = file_alloc(inode, file_flags);
            if (!accepted) {
                inode_put(inode);
                return -ENOMEM;
            }
            accepted->private = child;
            fill_sockaddr(addr, addr_len, child->remote_ip, child->remote_port);
            *out = accepted;
            return 0;
        }
        if (sock->error) return -sock->error;
        if ((f->flags & O_NONBLOCK) || (flags & SOCK_NONBLOCK)) return -EAGAIN;
        if (deadline && tick_count >= deadline) return -EAGAIN;
        int result = socket_wait(sock, deadline);
        if (result == -EINTR) return result;
    }
}
static int socket_send_stream(struct socket *sock, struct file *f, const uint8_t *buf,
                              size_t length, int flags) {
    if (sock->listening || sock->state == TCP_CLOSED || sock->state == TCP_LISTEN) return -ENOTCONN;
    if (sock->send_shutdown || sock->state == TCP_FIN_WAIT_1 || sock->state == TCP_FIN_WAIT_2 ||
        sock->state == TCP_CLOSING || sock->state == TCP_LAST_ACK || sock->state == TCP_TIME_WAIT) {
        if (!(flags & MSG_NOSIGNAL) && current_task) signal_send(current_task, SIGPIPE);
        return -EPIPE;
    }
    if (sock->error) return -sock->error;
    size_t done = 0;
    uint64_t deadline = deadline_from_timeout(sock->send_timeout_ms);
    while (done < length) {
        size_t space = sock->send_capacity > sock->send_length ?
                       sock->send_capacity - sock->send_length : 0;
        if (space) {
            size_t chunk = length - done;
            if (chunk > space) chunk = space;
            memcpy(sock->send_buffer + sock->send_length, buf + done, chunk);
            sock->send_length += chunk;
            done += chunk;
            tcp_send_pending(sock);
            continue;
        }
        if (done) return (int)done;
        if ((f->flags & O_NONBLOCK) || (flags & MSG_DONTWAIT)) return -EAGAIN;
        if (deadline && tick_count >= deadline) return -EAGAIN;
        int result = socket_wait(sock, deadline);
        if (result == -EINTR) return done ? (int)done : result;
        if (sock->error) return done ? (int)done : -sock->error;
        if (sock->state == TCP_CLOSED) return done ? (int)done : -ECONNRESET;
    }
    return (int)done;
}
static int socket_send_datagram(struct socket *sock, const uint8_t *buf, size_t length,
                                uint32_t dst_ip, uint16_t dst_port) {
    if (ip_is_broadcast(dst_ip) && !sock->broadcast && dst_port != 67) return -EACCES;
    int result = socket_ensure_bound(sock, dst_ip);
    if (result != 0) return result;
    if (sock->type == SOCK_DGRAM) {
        if (length > 65507) return -EMSGSIZE;
        uint8_t *segment = kmalloc(8 + length);
        if (!segment) return -ENOMEM;
        write_be16(segment, sock->local_port);
        write_be16(segment + 2, dst_port);
        write_be16(segment + 4, (uint16_t)(8 + length));
        write_be16(segment + 6, 0);
        memcpy(segment + 8, buf, length);
        uint32_t src_ip = sock->local_ip;
        if (!src_ip && !ip_is_broadcast(dst_ip)) {
            src_ip = dst_ip == 0x7f000001U ? dst_ip : config.ip;
        }
        if (src_ip) {
            uint16_t value = transport_checksum(src_ip, dst_ip, IPPROTO_UDP, segment, 8 + length);
            write_be16(segment + 6, value ? value : 0xffffU);
        }
        result = ip_output(src_ip, dst_ip, IPPROTO_UDP, segment, 8 + length, sock->ttl);
        kfree(segment);
        return result == 0 ? (int)length : result;
    }
    if (length > 65515) return -EMSGSIZE;
    uint32_t src_ip = sock->local_ip;
    if (!src_ip && !ip_is_broadcast(dst_ip)) src_ip = dst_ip == 0x7f000001U ? dst_ip : config.ip;
    result = ip_output(src_ip, dst_ip, (uint8_t)sock->protocol, buf, length, sock->ttl);
    return result == 0 ? (int)length : result;
}
int net_socket_sendto(struct file *f, const void *buf, size_t len, int flags,
                      const struct sockaddr *addr, uint32_t addr_len) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    if (sock->type == SOCK_STREAM) return socket_send_stream(sock, f, buf, len, flags);
    uint32_t dst_ip;
    uint16_t dst_port;
    if (addr) {
        int result = parse_sockaddr(addr, addr_len, &dst_ip, &dst_port);
        if (result != 0) return result;
    } else if (sock->connected) {
        dst_ip = sock->remote_ip;
        dst_port = sock->remote_port;
    } else return -EDESTADDRREQ;
    return socket_send_datagram(sock, buf, len, dst_ip, dst_port);
}
static int socket_recv_stream(struct socket *sock, struct file *f, uint8_t *buf,
                              size_t length, int flags) {
    size_t done = 0;
    uint64_t deadline = deadline_from_timeout(sock->recv_timeout_ms);
    for (;;) {
        if (sock->recv_length) {
            size_t chunk = length - done;
            if (chunk > sock->recv_length) chunk = sock->recv_length;
            memcpy(buf + done, sock->recv_buffer, chunk);
            if (!(flags & MSG_PEEK)) {
                memmove(sock->recv_buffer, sock->recv_buffer + chunk,
                        sock->recv_length - chunk);
                sock->recv_length -= chunk;
                if (chunk >= TCP_MSS && sock->state == TCP_ESTABLISHED) tcp_send_ack(sock);
            }
            done += chunk;
            if (!(flags & MSG_WAITALL) || done >= length || (flags & MSG_PEEK)) return (int)done;
            continue;
        }
        if (done) return (int)done;
        if (sock->fin_received || sock->recv_shutdown || sock->state == TCP_CLOSED ||
            sock->state == TCP_TIME_WAIT) {
            if (sock->error && sock->state == TCP_CLOSED) return -sock->error;
            return 0;
        }
        if (sock->error) return -sock->error;
        if ((f->flags & O_NONBLOCK) || (flags & MSG_DONTWAIT)) return -EAGAIN;
        if (deadline && tick_count >= deadline) return -EAGAIN;
        int result = socket_wait(sock, deadline);
        if (result == -EINTR) return result;
    }
}
static int socket_recv_datagram(struct socket *sock, struct file *f, uint8_t *buf,
                                size_t length, int flags, struct sockaddr *addr,
                                uint32_t *addr_len) {
    uint64_t deadline = deadline_from_timeout(sock->recv_timeout_ms);
    for (;;) {
        struct net_packet *packet = sock->recv_head;
        if (packet) {
            size_t copy_length = packet->length;
            size_t original_length = packet->length;
            int truncated = 0;
            if (copy_length > length) {
                copy_length = length;
                truncated = 1;
            }
            memcpy(buf, packet->data, copy_length);
            fill_sockaddr(addr, addr_len, packet->src_ip, packet->src_port);
            if (!(flags & MSG_PEEK)) {
                sock->recv_head = packet->next;
                if (!sock->recv_head) sock->recv_tail = NULL;
                sock->recv_queue_bytes -= packet->length;
                kfree(packet);
            }
            if (truncated && (flags & MSG_TRUNC)) return (int)original_length;
            return (int)copy_length;
        }
        if (sock->error) {
            int error = sock->error;
            sock->error = 0;
            return -error;
        }
        if (sock->recv_shutdown) return 0;
        if ((f->flags & O_NONBLOCK) || (flags & MSG_DONTWAIT)) return -EAGAIN;
        if (deadline && tick_count >= deadline) return -EAGAIN;
        int result = socket_wait(sock, deadline);
        if (result == -EINTR) return result;
    }
}
int net_socket_recvfrom(struct file *f, void *buf, size_t len, int flags,
                        struct sockaddr *addr, uint32_t *addr_len) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    if (sock->type == SOCK_STREAM) {
        int result = socket_recv_stream(sock, f, buf, len, flags);
        if (result >= 0) fill_sockaddr(addr, addr_len, sock->remote_ip, sock->remote_port);
        return result;
    }
    return socket_recv_datagram(sock, f, buf, len, flags, addr, addr_len);
}
int net_socket_shutdown(struct file *f, int how) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    if (how == SHUT_RD || how == SHUT_RDWR) {
        sock->recv_shutdown = 1;
        socket_free_packets(sock);
        if (sock->type == SOCK_STREAM) {
            sock->recv_length = 0;
            if (sock->state == TCP_ESTABLISHED) tcp_send_ack(sock);
        }
    }
    if (how == SHUT_WR || how == SHUT_RDWR) {
        if (sock->type == SOCK_STREAM) tcp_close_socket(sock);
        else sock->send_shutdown = 1;
    }
    socket_wake(sock);
    return 0;
}
int net_socket_setsockopt(struct file *f, int level, int name,
                          const void *value, uint32_t value_len) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    if (!value || value_len < 4) return -EINVAL;
    int int_value = *(const int *)value;
    if (level == SOL_SOCKET) {
        switch (name) {
        case SO_REUSEADDR: sock->reuse_address = int_value != 0; return 0;
        case SO_BROADCAST: sock->broadcast = int_value != 0; return 0;
        case SO_KEEPALIVE: sock->keepalive = int_value != 0; return 0;
        case SO_RCVTIMEO:
        case SO_SNDTIMEO: {
            if (value_len < sizeof(struct timeval)) return -EINVAL;
            const struct timeval *timeout = value;
            uint64_t ms = (uint64_t)timeout->tv_sec * 1000 + (uint64_t)timeout->tv_usec / 1000;
            if (name == SO_RCVTIMEO) sock->recv_timeout_ms = ms;
            else sock->send_timeout_ms = ms;
            return 0;
        }
        case SO_RCVBUF:
        case SO_SNDBUF: {
            if (sock->type != SOCK_STREAM) return 0;
            if (int_value < 4096) int_value = 4096;
            if (int_value > 262144) int_value = 262144;
            uint8_t *buffer = kmalloc((size_t)int_value);
            if (!buffer) return -ENOMEM;
            if (name == SO_RCVBUF) {
                size_t copy = sock->recv_length < (size_t)int_value ?
                              sock->recv_length : (size_t)int_value;
                memcpy(buffer, sock->recv_buffer, copy);
                kfree(sock->recv_buffer);
                sock->recv_buffer = buffer;
                sock->recv_capacity = (size_t)int_value;
                sock->recv_length = copy;
            } else {
                size_t copy = sock->send_length < (size_t)int_value ?
                              sock->send_length : (size_t)int_value;
                memcpy(buffer, sock->send_buffer, copy);
                kfree(sock->send_buffer);
                sock->send_buffer = buffer;
                sock->send_capacity = (size_t)int_value;
                sock->send_length = copy;
            }
            return 0;
        }
        default: return -ENOPROTOOPT;
        }
    }
    if (level == IPPROTO_TCP && name == TCP_NODELAY) {
        sock->nodelay = int_value != 0;
        return 0;
    }
    if (level == 0 && name == IP_TTL) {
        if (int_value < 1 || int_value > 255) return -EINVAL;
        sock->ttl = int_value;
        return 0;
    }
    return -ENOPROTOOPT;
}
int net_socket_getsockopt(struct file *f, int level, int name,
                          void *value, uint32_t *value_len) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    if (!value || !value_len || *value_len < 4) return -EINVAL;
    int result = 0;
    if (level == SOL_SOCKET) {
        switch (name) {
        case SO_REUSEADDR: result = sock->reuse_address; break;
        case SO_BROADCAST: result = sock->broadcast; break;
        case SO_KEEPALIVE: result = sock->keepalive; break;
        case SO_TYPE: result = sock->type; break;
        case SO_ERROR: result = sock->error; sock->error = 0; break;
        case SO_RCVBUF: result = sock->type == SOCK_STREAM ? (int)sock->recv_capacity : SOCKET_RECV_BYTES_LIMIT; break;
        case SO_SNDBUF: result = sock->type == SOCK_STREAM ? (int)sock->send_capacity : 65536; break;
        case SO_RCVTIMEO:
        case SO_SNDTIMEO: {
            if (*value_len < sizeof(struct timeval)) return -EINVAL;
            uint64_t ms = name == SO_RCVTIMEO ? sock->recv_timeout_ms : sock->send_timeout_ms;
            struct timeval timeout = { (int64_t)(ms / 1000), (int64_t)(ms % 1000) * 1000 };
            memcpy(value, &timeout, sizeof(timeout));
            *value_len = sizeof(timeout);
            return 0;
        }
        default: return -ENOPROTOOPT;
        }
    } else if (level == IPPROTO_TCP && name == TCP_NODELAY) result = sock->nodelay;
    else if (level == 0 && name == IP_TTL) result = sock->ttl;
    else return -ENOPROTOOPT;
    memcpy(value, &result, sizeof(result));
    *value_len = sizeof(result);
    return 0;
}
int net_socket_getsockname(struct file *f, struct sockaddr *addr, uint32_t *addr_len) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    uint32_t ip = sock->local_ip ? sock->local_ip : config.ip;
    fill_sockaddr(addr, addr_len, ip, sock->local_port);
    return 0;
}
int net_socket_getpeername(struct file *f, struct sockaddr *addr, uint32_t *addr_len) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    if (!sock->connected && sock->state != TCP_ESTABLISHED && sock->state != TCP_CLOSE_WAIT)
        return -ENOTCONN;
    fill_sockaddr(addr, addr_len, sock->remote_ip, sock->remote_port);
    return 0;
}
int net_socket_poll(struct file *f, int events) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return POLLNVAL;
    int result = 0;
    if (events & POLLIN) {
        if (sock->listening) {
            for (struct socket *child = sock->accept_head; child; child = child->accept_next) {
                if (child->accept_ready) result |= POLLIN;
            }
        } else if (sock->type == SOCK_STREAM) {
            if (sock->recv_length || sock->fin_received || sock->recv_shutdown ||
                sock->state == TCP_CLOSED) result |= POLLIN;
        } else if (sock->recv_head || sock->recv_shutdown) result |= POLLIN;
    }
    if (events & POLLOUT) {
        if (sock->type == SOCK_STREAM) {
            if ((sock->state == TCP_ESTABLISHED || sock->state == TCP_CLOSE_WAIT) &&
                sock->send_length < sock->send_capacity) result |= POLLOUT;
            if (sock->error) result |= POLLOUT;
        } else result |= POLLOUT;
    }
    if (sock->error) result |= POLLERR;
    if (sock->type == SOCK_STREAM && sock->fin_received && !sock->recv_length) result |= POLLHUP;
    return result;
}
int net_socket_available(struct file *f) {
    struct socket *sock = socket_from_file(f);
    if (!sock) return -ENOTSOCK;
    if (sock->type == SOCK_STREAM) return (int)sock->recv_length;
    return sock->recv_head ? sock->recv_head->length : 0;
}
static int net_ifreq_is_eth0(const struct ifreq *request) {
    return request->ifr_name[0] == 0 || strcmp(request->ifr_name, "eth0") == 0;
}
static void net_ifreq_set_ip(struct ifreq *request, uint32_t ip) {
    struct sockaddr_in *in = (struct sockaddr_in *)&request->ifr_addr;
    memset(in, 0, sizeof(*in));
    in->sin_family = AF_INET;
    write_be32((uint8_t *)&in->sin_addr.s_addr, ip);
}
static uint32_t net_ifreq_get_ip(const struct ifreq *request) {
    const struct sockaddr_in *in = (const struct sockaddr_in *)&request->ifr_addr;
    return read_be32((const uint8_t *)&in->sin_addr.s_addr);
}
int net_ioctl(uint64_t request, struct ifreq *data) {
    if (!data) return -EFAULT;
    if (!net_ifreq_is_eth0(data) && strcmp(data->ifr_name, "lo") != 0) return -ENODEV;
    int loopback = strcmp(data->ifr_name, "lo") == 0;
    if (!loopback && !config.present) return -ENODEV;
    switch (request) {
    case SIOCGIFFLAGS:
        data->ifr_flags = IFF_UP | IFF_BROADCAST | IFF_MULTICAST |
                          (loopback ? IFF_LOOPBACK | IFF_RUNNING :
                           config.link_up ? IFF_RUNNING : 0);
        return 0;
    case SIOCSIFFLAGS:
        if (current_task && current_task->euid != 0) return -EPERM;
        return 0;
    case SIOCGIFADDR:
        net_ifreq_set_ip(data, loopback ? 0x7f000001U : config.ip);
        return 0;
    case SIOCSIFADDR:
        if (current_task && current_task->euid != 0) return -EPERM;
        config.ip = net_ifreq_get_ip(data);
        return 0;
    case SIOCGIFNETMASK:
        net_ifreq_set_ip(data, loopback ? 0xff000000U : config.netmask);
        return 0;
    case SIOCSIFNETMASK:
        if (current_task && current_task->euid != 0) return -EPERM;
        config.netmask = net_ifreq_get_ip(data);
        return 0;
    case SIOCGIFBRDADDR:
        net_ifreq_set_ip(data, loopback ? 0x7fffffffU : config.ip | ~config.netmask);
        return 0;
    case SIOCSIFBRDADDR:
        if (current_task && current_task->euid != 0) return -EPERM;
        return 0;
    case SIOCGIFHWADDR:
        memset(&data->ifr_hwaddr, 0, sizeof(data->ifr_hwaddr));
        data->ifr_hwaddr.sa_family = 1;
        if (loopback) memset(data->ifr_hwaddr.sa_data, 0, 6);
        else memcpy(data->ifr_hwaddr.sa_data, config.mac, 6);
        return 0;
    case SIOCGIFMTU:
        data->ifr_mtu = ETH_MTU;
        return 0;
    case SIOCGIFGW:
        net_ifreq_set_ip(data, config.gateway);
        return 0;
    case SIOCSIFGW:
        if (current_task && current_task->euid != 0) return -EPERM;
        config.gateway = net_ifreq_get_ip(data);
        return 0;
    case SIOCGIFDNS:
        net_ifreq_set_ip(data, config.dns);
        return 0;
    case SIOCSIFDNS:
        if (current_task && current_task->euid != 0) return -EPERM;
        config.dns = net_ifreq_get_ip(data);
        return 0;
    default:
        return -EINVAL;
    }
}
void net_format_proc(int kind, char *buf, size_t size) {
#define NET_PROC_PRINT(...) do {                                       \
    if (pos < size) {                                                  \
        int written = ksnprintf(buf + pos, size - pos, __VA_ARGS__);   \
        if (written > 0) {                                             \
            pos += (size_t)written;                                    \
            if (pos > size) pos = size;                                \
        }                                                              \
    }                                                                  \
} while (0)
    size_t pos = 0;
    if (size) buf[0] = 0;
    if (kind == 1) {
        NET_PROC_PRINT("Inter-|   Receive                                                |  Transmit\n");
        NET_PROC_PRINT(" face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n");
        NET_PROC_PRINT("    lo: 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
        if (config.present) {
            NET_PROC_PRINT("  eth0: %lu %lu %lu %lu 0 0 0 0 %lu %lu %lu 0 0 0 0 0\n",
                           config.rx_bytes, config.rx_packets, config.rx_errors,
                           config.rx_dropped, config.tx_bytes, config.tx_packets,
                           config.tx_errors);
        }
    } else if (kind == 2) {
        char ip[16], gateway[16], mask[16], network[16];
        format_ip(config.ip, ip, sizeof(ip));
        format_ip(config.gateway, gateway, sizeof(gateway));
        format_ip(config.netmask, mask, sizeof(mask));
        format_ip(config.ip & config.netmask, network, sizeof(network));
        NET_PROC_PRINT("Iface Destination Gateway Flags Metric Mask\n");
        if (config.ip) {
            NET_PROC_PRINT("eth0 %s 0.0.0.0 U 0 %s\n", network, mask);
            if (config.gateway) {
                NET_PROC_PRINT("eth0 0.0.0.0 %s UG 0 0.0.0.0\n", gateway);
            }
        }
        NET_PROC_PRINT("lo 127.0.0.0 0.0.0.0 U 0 255.0.0.0\n");
        (void)ip;
    } else if (kind == 3) {
        NET_PROC_PRINT("IP address       HW type     Flags       HW address            Mask     Device\n");
        for (int i = 0; i < ARP_CACHE_SIZE && pos + 96 < size; i++) {
            if (!arp_cache[i].valid || arp_cache[i].expires_at <= tick_count) continue;
            char ip[16];
            format_ip(arp_cache[i].ip, ip, sizeof(ip));
            NET_PROC_PRINT("%s 0x1 0x2 %02x:%02x:%02x:%02x:%02x:%02x * eth0\n",
                           ip, arp_cache[i].mac[0], arp_cache[i].mac[1],
                           arp_cache[i].mac[2], arp_cache[i].mac[3],
                           arp_cache[i].mac[4], arp_cache[i].mac[5]);
        }
    } else if (kind == 4 || kind == 5) {
        NET_PROC_PRINT("  sl  local_address rem_address   st tx_queue rx_queue\n");
        int index = 0;
        for (struct socket *sock = socket_list; sock && pos + 128 < size; sock = sock->next) {
            if (kind == 4 && sock->type != SOCK_STREAM) continue;
            if (kind == 5 && sock->type != SOCK_DGRAM) continue;
            char local[16], remote[16];
            format_ip(sock->local_ip, local, sizeof(local));
            format_ip(sock->remote_ip, remote, sizeof(remote));
            NET_PROC_PRINT("%4d: %s:%u %s:%u %02x %08lu:%08lu\n", index++,
                           local, sock->local_port, remote, sock->remote_port,
                           sock->state, sock->send_length,
                           sock->type == SOCK_STREAM ? sock->recv_length :
                                                       sock->recv_queue_bytes);
        }
    }
#undef NET_PROC_PRINT
}
static void net_process_loopback(void) {
    while (loopback_head) {
        struct net_packet *packet = loopback_head;
        loopback_head = packet->next;
        if (!loopback_head) loopback_tail = NULL;
        ip_input(packet->data, packet->length);
        kfree(packet);
    }
}
static void net_timers(void) {
    struct pending_ip **pending_link = &pending_head;
    while (*pending_link) {
        struct pending_ip *pending = *pending_link;
        if (tick_count < pending->deadline) {
            pending_link = &pending->next;
            continue;
        }
        pending->retries++;
        if (pending->retries > 5) {
            *pending_link = pending->next;
            config.tx_errors++;
            kfree(pending);
            continue;
        }
        uint8_t broadcast[6];
        memset(broadcast, 0xff, 6);
        arp_send(1, broadcast, pending->next_hop);
        pending->deadline = tick_count + 1000;
        pending_link = &pending->next;
    }
    pending_tail = NULL;
    for (struct pending_ip *pending = pending_head; pending; pending = pending->next) {
        pending_tail = pending;
    }
    struct ip_fragment **fragment_link = &fragment_list;
    while (*fragment_link) {
        struct ip_fragment *fragment = *fragment_link;
        if (tick_count >= fragment->deadline) {
            *fragment_link = fragment->next;
            kfree(fragment->data);
            kfree(fragment->present);
            kfree(fragment);
        } else fragment_link = &fragment->next;
    }
    struct socket *sock = socket_list;
    while (sock) {
        struct socket *next = sock->next;
        if (sock->type == SOCK_STREAM) {
            if ((sock->state == TCP_SYN_SENT || sock->state == TCP_SYN_RCVD) &&
                sock->connect_deadline && tick_count >= sock->connect_deadline &&
                sock->refs > 0) {
                sock->error = ETIMEDOUT;
                sock->state = TCP_CLOSED;
                socket_wake(sock);
            } else if (sock->retransmit_at && tick_count >= sock->retransmit_at) {
                if (tcp_retransmit(sock)) {
                    sock = next;
                    continue;
                }
            }
            if (sock->state == TCP_TIME_WAIT && tick_count >= sock->time_wait_until) {
                if (sock->orphan && sock->refs <= 0) {
                    socket_destroy(sock);
                    sock = next;
                    continue;
                }
                sock->state = TCP_CLOSED;
                sock->connected = 0;
                socket_wake(sock);
            }
            if (sock->state == TCP_ESTABLISHED && sock->send_length &&
                sock->peer_window == 0 && tick_count - sock->last_send_at >= 1000) {
                uint32_t unacked = sock->snd_nxt - sock->snd_una;
                if (unacked < sock->send_length) {
                    tcp_send_segment(sock, sock->snd_nxt, TCP_ACK,
                                     sock->send_buffer + unacked, 1);
                } else {
                    tcp_send_segment(sock, sock->snd_una, TCP_ACK, sock->send_buffer, 1);
                }
            }
        }
        sock = next;
    }
}
static void net_thread(void *arg) {
    (void)arg;
    for (;;) {
        cli();
        int received = e1000_poll_rx();
        net_process_loopback();
        net_timers();
        if (received >= 64) {
            sti();
            continue;
        }
        current_task->sleep_until = tick_count + 10;
        current_task->state = TASK_BLOCKED;
        sti();
        schedule();
        current_task->sleep_until = 0;
    }
}
void net_init(void) {
    memset(&config, 0, sizeof(config));
    memset(arp_cache, 0, sizeof(arp_cache));
    kprintf("net: IPv4 stack ready (ARP, ICMP, UDP, TCP)\n");
}
void net_start_thread(void) {
    if (net_thread_task) return;
    net_thread_task = task_create_kernel("net", net_thread, NULL, 2);
    if (net_thread_task) net_thread_task->ppid = 0;
}
