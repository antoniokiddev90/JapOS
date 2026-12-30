#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define VIRTIO_NET_F_MAC 0x00000020U
#define VIRTIO_NET_F_STATUS 0x00010000U
#define VIRTIO_STATUS_ACKNOWLEDGE 0x01
#define VIRTIO_STATUS_DRIVER 0x02
#define VIRTIO_STATUS_DRIVER_OK 0x04
#define VIRTIO_STATUS_FEATURES_OK 0x08
#define VIRTIO_STATUS_FAILED 0x80
#define VIRTQ_DESC_F_WRITE 0x0002
#define RX_SLOTS 64
#define TX_SLOTS 32
#define BUFFER_SIZE 2048

struct vring_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};
struct queue {
    uint32_t size;
    uint32_t slots;
    struct vring_desc *desc;
    volatile uint16_t *avail;
    volatile uint16_t *used;
    uint8_t *buffers;
    uint64_t buffers_phys;
    uint16_t avail_idx;
    uint16_t last_used;
    uint16_t notify_off;
    int busy[TX_SLOTS];
};

static int modern;
static uint32_t io_base;
static uint32_t legacy_config_offset = 0x14;
static volatile uint8_t *common_cfg;
static volatile uint8_t *notify_cfg;
static volatile uint8_t *isr_cfg;
static volatile uint8_t *device_cfg;
static uint32_t notify_multiplier;
static uint32_t host_features;
static uint32_t hdr_len;
static struct queue rx_queue;
static struct queue tx_queue;
static uint64_t rx_packets;
static uint64_t tx_packets;
static int link_state;

static void barrier(void) {
    __asm__ volatile("mfence" ::: "memory");
}
static uint8_t port_in8(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 1, &value);
    return (uint8_t)value;
}
static uint16_t port_in16(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 2, &value);
    return (uint16_t)value;
}
static uint32_t port_in32(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 4, &value);
    return value;
}
static void port_out8(uint32_t offset, uint8_t value) {
    jmod_port_out(io_base + offset, 1, value);
}
static void port_out16(uint32_t offset, uint16_t value) {
    jmod_port_out(io_base + offset, 2, value);
}
static void port_out32(uint32_t offset, uint32_t value) {
    jmod_port_out(io_base + offset, 4, value);
}
static uint8_t mmio_read8(volatile uint8_t *base, uint32_t offset) {
    return *(volatile uint8_t *)(base + offset);
}
static uint16_t mmio_read16(volatile uint8_t *base, uint32_t offset) {
    return *(volatile uint16_t *)(base + offset);
}
static uint32_t mmio_read32(volatile uint8_t *base, uint32_t offset) {
    return *(volatile uint32_t *)(base + offset);
}
static void mmio_write8(volatile uint8_t *base, uint32_t offset, uint8_t value) {
    *(volatile uint8_t *)(base + offset) = value;
    barrier();
}
static void mmio_write16(volatile uint8_t *base, uint32_t offset, uint16_t value) {
    *(volatile uint16_t *)(base + offset) = value;
    barrier();
}
static void mmio_write32(volatile uint8_t *base, uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(base + offset) = value;
    barrier();
}
static void mmio_write64(volatile uint8_t *base, uint32_t offset, uint64_t value) {
    mmio_write32(base, offset, (uint32_t)value);
    mmio_write32(base, offset + 4, (uint32_t)(value >> 32));
}
static uint8_t get_status(void) {
    if (modern) return mmio_read8(common_cfg, 20);
    return port_in8(0x12);
}
static void set_status(uint8_t value) {
    if (modern) mmio_write8(common_cfg, 20, value);
    else port_out8(0x12, value);
}
static int reset_device(void) {
    set_status(0);
    for (int i = 0; i < 10000; i++) {
        if (get_status() == 0) return 0;
        usleep(100);
    }
    return -1;
}
static uint8_t device_config8(uint32_t offset) {
    if (modern) return mmio_read8(device_cfg, offset);
    return port_in8(legacy_config_offset + offset);
}
static uint16_t device_config16(uint32_t offset) {
    if (modern) return mmio_read16(device_cfg, offset);
    return port_in16(legacy_config_offset + offset);
}
static void queue_notify(uint16_t index, struct queue *queue) {
    barrier();
    if (modern) {
        uint32_t offset = (uint32_t)queue->notify_off * notify_multiplier;
        mmio_write16(notify_cfg, offset, index);
    } else {
        port_out16(0x10, index);
    }
}
static uint8_t read_isr(void) {
    if (modern) return mmio_read8(isr_cfg, 0);
    return port_in8(0x13);
}
static int setup_queue(struct queue *queue, uint16_t index, uint32_t max_slots, int writable) {
    uint32_t size;
    if (modern) {
        mmio_write16(common_cfg, 22, index);
        size = mmio_read16(common_cfg, 24);
        if (size == 0) return -1;
        if (size > 64) size = 64;
        mmio_write16(common_cfg, 24, (uint16_t)size);
    } else {
        port_out16(0x0e, index);
        size = port_in16(0x0c);
        if (size == 0 || size > 1024) return -1;
    }
    queue->size = size;
    queue->slots = size < max_slots ? size : max_slots;
    uint32_t desc_bytes = size * 16U;
    uint32_t avail_bytes = 4U + size * 2U + 2U;
    uint32_t used_offset = (desc_bytes + avail_bytes + 4095U) & ~4095U;
    uint32_t used_bytes = 4U + size * 8U + 2U;
    uint64_t ring_phys = 0;
    uint8_t *ring = jmod_dma_alloc(used_offset + used_bytes, &ring_phys);
    if (!ring) return -1;
    memset(ring, 0, used_offset + used_bytes);
    queue->desc = (struct vring_desc *)ring;
    queue->avail = (volatile uint16_t *)(ring + desc_bytes);
    queue->used = (volatile uint16_t *)(ring + used_offset);
    queue->buffers = jmod_dma_alloc((size_t)queue->slots * BUFFER_SIZE, &queue->buffers_phys);
    if (!queue->buffers) return -1;
    memset(queue->buffers, 0, (size_t)queue->slots * BUFFER_SIZE);
    for (uint32_t i = 0; i < queue->slots; i++) {
        queue->desc[i].addr = queue->buffers_phys + (uint64_t)i * BUFFER_SIZE;
        queue->desc[i].len = BUFFER_SIZE;
        queue->desc[i].flags = writable ? VIRTQ_DESC_F_WRITE : 0;
        queue->desc[i].next = 0;
    }
    queue->avail[0] = 0;
    queue->avail[1] = 0;
    queue->used[0] = 0;
    queue->used[1] = 0;
    queue->avail_idx = 0;
    queue->last_used = 0;
    barrier();
    if (modern) {
        mmio_write64(common_cfg, 32, ring_phys);
        mmio_write64(common_cfg, 40, ring_phys + desc_bytes);
        mmio_write64(common_cfg, 48, ring_phys + used_offset);
        queue->notify_off = mmio_read16(common_cfg, 30);
        mmio_write16(common_cfg, 28, 1);
    } else {
        port_out32(0x08, (uint32_t)(ring_phys >> 12));
    }
    return 0;
}
static void post_descriptor(struct queue *queue, uint16_t index, uint32_t length) {
    queue->desc[index].len = length;
    barrier();
    queue->avail[2 + (queue->avail_idx % queue->size)] = index;
    barrier();
    queue->avail_idx++;
    queue->avail[1] = queue->avail_idx;
}
static void post_rx(uint16_t index) {
    post_descriptor(&rx_queue, index, BUFFER_SIZE);
}
static void drain_rx(void) {
    for (int budget = 0; budget < 128; budget++) {
        uint16_t used_idx = rx_queue.used[1];
        if (rx_queue.last_used == used_idx) break;
        volatile uint32_t *entry = (volatile uint32_t *)((volatile uint8_t *)rx_queue.used + 4 +
            (uint32_t)(rx_queue.last_used % rx_queue.size) * 8U);
        uint32_t id = entry[0];
        uint32_t length = entry[1];
        rx_queue.last_used++;
        if (id < rx_queue.slots && length > hdr_len && length - hdr_len <= 1518) {
            uint8_t *frame = rx_queue.buffers + (size_t)id * BUFFER_SIZE + hdr_len;
            if (jmod_net_put_rx(frame, length - hdr_len) >= 0) rx_packets++;
        }
        if (id < rx_queue.slots) post_rx((uint16_t)id);
    }
    queue_notify(0, &rx_queue);
}
static void reclaim_tx(void) {
    uint16_t used_idx = tx_queue.used[1];
    while (tx_queue.last_used != used_idx) {
        volatile uint32_t *entry = (volatile uint32_t *)((volatile uint8_t *)tx_queue.used + 4 +
            (uint32_t)(tx_queue.last_used % tx_queue.size) * 8U);
        uint32_t id = entry[0];
        tx_queue.last_used++;
        if (id < tx_queue.slots) tx_queue.busy[id] = 0;
    }
}
static void drain_tx(void) {
    reclaim_tx();
    for (;;) {
        int slot = -1;
        for (uint32_t i = 0; i < tx_queue.slots; i++) {
            if (!tx_queue.busy[i]) {
                slot = (int)i;
                break;
            }
        }
        if (slot < 0) return;
        uint8_t frame[1518];
        int length = jmod_net_get_tx(frame, sizeof(frame), 0);
        if (length <= 0) return;
        uint8_t *buffer = tx_queue.buffers + (size_t)slot * BUFFER_SIZE;
        memset(buffer, 0, hdr_len);
        memcpy(buffer + hdr_len, frame, (size_t)length);
        tx_queue.busy[slot] = 1;
        post_descriptor(&tx_queue, (uint16_t)slot, hdr_len + (uint32_t)length);
        queue_notify(1, &tx_queue);
        tx_packets++;
    }
}
static int find_legacy_bar(void) {
    uint32_t bar0 = 0;
    if (jmod_pci_config(0, 0x10, 4, &bar0) != 0) return -1;
    if (!(bar0 & 1U)) return -1;
    io_base = bar0 & ~3U;
    if (!io_base) return -1;
    uint32_t cap_ptr = 0;
    if (jmod_pci_config(0, 0x34, 1, &cap_ptr) == 0) {
        for (int hops = 0; hops < 48 && cap_ptr >= 0x40; hops++) {
            uint32_t header = 0;
            if (jmod_pci_config(0, cap_ptr, 2, &header) != 0) break;
            if ((header & 0xffU) == 0x11U) {
                uint32_t msix_control = 0;
                jmod_pci_config(0, cap_ptr + 2, 2, &msix_control);
                if (msix_control & 0x8000U) legacy_config_offset = 0x18;
            }
            uint32_t next = (header >> 8) & 0xffU;
            if (next == 0) break;
            cap_ptr = next;
        }
    }
    return 0;
}
static int find_modern_caps(void) {
    uint32_t cap_ptr = 0;
    if (jmod_pci_config(0, 0x34, 1, &cap_ptr) != 0) return -1;
    for (int hops = 0; hops < 48 && cap_ptr >= 0x40; hops++) {
        uint32_t header = 0;
        if (jmod_pci_config(0, cap_ptr, 4, &header) != 0) return -1;
        uint32_t cap_id = header & 0xffU;
        uint32_t next = (header >> 8) & 0xffU;
        uint32_t cfg_type = (header >> 24) & 0xffU;
        if (cap_id == 0x09 && cfg_type >= 1 && cfg_type <= 4) {
            uint32_t bar = 0;
            uint32_t offset = 0;
            uint32_t length = 0;
            jmod_pci_config(0, cap_ptr + 4, 1, &bar);
            jmod_pci_config(0, cap_ptr + 8, 4, &offset);
            jmod_pci_config(0, cap_ptr + 12, 4, &length);
            if (length == 0) length = 0x1000;
            void *mapped = jmod_mmio_map(bar, offset, length);
            if (!mapped) return -1;
            if (cfg_type == 1) common_cfg = (volatile uint8_t *)mapped;
            else if (cfg_type == 2) {
                notify_cfg = (volatile uint8_t *)mapped;
                jmod_pci_config(0, cap_ptr + 16, 4, &notify_multiplier);
            } else if (cfg_type == 3) isr_cfg = (volatile uint8_t *)mapped;
            else if (cfg_type == 4) device_cfg = (volatile uint8_t *)mapped;
        }
        if (next == 0) break;
        cap_ptr = next;
    }
    return common_cfg && notify_cfg && isr_cfg && device_cfg ? 0 : -1;
}
static int negotiate_features(void) {
    uint32_t wanted = VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS;
    if (modern) {
        mmio_write32(common_cfg, 0, 0);
        host_features = mmio_read32(common_cfg, 4);
        mmio_write32(common_cfg, 0, 1);
        uint32_t host_high = mmio_read32(common_cfg, 4);
        if (!(host_high & 1U)) return -1;
        mmio_write32(common_cfg, 8, 0);
        mmio_write32(common_cfg, 12, host_features & wanted);
        mmio_write32(common_cfg, 8, 1);
        mmio_write32(common_cfg, 12, 1U);
        hdr_len = 12;
    } else {
        host_features = port_in32(0x00);
        port_out32(0x04, host_features & wanted);
        hdr_len = 10;
    }
    return 0;
}
static int current_link(void) {
    if (host_features & VIRTIO_NET_F_STATUS)
        return (device_config16(6) & 0x0001U) ? 1 : 0;
    return 1;
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t id = 0;
    if (jmod_pci_config(0, 0x00, 4, &id) != 0) return 1;
    uint16_t device_id = (uint16_t)(id >> 16);
    modern = device_id == 0x1041;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    if (modern) {
        if (find_modern_caps() != 0) {
            jmod_log("virtio-net: modern PCI capabilities not found");
            return 1;
        }
    } else if (find_legacy_bar() != 0) {
        jmod_log("virtio-net: no I/O BAR found");
        return 1;
    }
    if (reset_device() != 0) {
        jmod_log("virtio-net: reset timed out");
        return 1;
    }
    set_status(VIRTIO_STATUS_ACKNOWLEDGE);
    set_status(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);
    if (negotiate_features() != 0) {
        set_status(VIRTIO_STATUS_FAILED);
        jmod_log("virtio-net: feature negotiation failed");
        return 1;
    }
    if (modern) {
        set_status(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                   VIRTIO_STATUS_FEATURES_OK);
        if (!(get_status() & VIRTIO_STATUS_FEATURES_OK)) {
            set_status(VIRTIO_STATUS_FAILED);
            jmod_log("virtio-net: device rejected features");
            return 1;
        }
    }
    if (setup_queue(&rx_queue, 0, RX_SLOTS, 1) != 0 ||
        setup_queue(&tx_queue, 1, TX_SLOTS, 0) != 0) {
        set_status(VIRTIO_STATUS_FAILED);
        jmod_log("virtio-net: queue setup failed");
        return 1;
    }
    for (uint32_t i = 0; i < rx_queue.slots; i++) post_rx((uint16_t)i);
    uint8_t mac[6];
    if (host_features & VIRTIO_NET_F_MAC) {
        for (int i = 0; i < 6; i++) mac[i] = device_config8((uint32_t)i);
    } else {
        mac[0] = 0x52; mac[1] = 0x54; mac[2] = 0x00;
        mac[3] = 0x00; mac[4] = 0x00; mac[5] = 0x01;
    }
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_NETWORK;
    strncpy(reg.name, "eth1", sizeof(reg.name) - 1);
    memcpy(reg.mac, mac, 6);
    reg.mtu = 1500;
    if (jmod_register_interface(&reg) != 0) {
        set_status(0);
        jmod_log("virtio-net: failed to register network interface");
        return 1;
    }
    set_status(get_status() | VIRTIO_STATUS_DRIVER_OK);
    queue_notify(0, &rx_queue);
    link_state = current_link();
    jmod_net_set_link(link_state);
    jmod_ready();
    char message[192];
    snprintf(message, sizeof(message),
             "virtio-net ready mac=%02x:%02x:%02x:%02x:%02x:%02x transport=%s rxq=%u txq=%u link=%s",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
             modern ? "modern" : "legacy", rx_queue.size, tx_queue.size,
             link_state ? "up" : "down");
    jmod_log(message);
    while (!jmod_should_stop()) {
        jmod_irq_wait(5);
        read_isr();
        drain_rx();
        drain_tx();
        int link = current_link();
        if (link != link_state) {
            link_state = link;
            jmod_net_set_link(link);
            snprintf(message, sizeof(message), "virtio-net link %s", link ? "up" : "down");
            jmod_log(message);
        }
    }
    reset_device();
    snprintf(message, sizeof(message), "virtio-net stopping rx=%llu tx=%llu",
             (unsigned long long)rx_packets, (unsigned long long)tx_packets);
    jmod_log(message);
    return 0;
}
