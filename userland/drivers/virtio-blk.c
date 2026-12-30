#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define VIRTIO_STATUS_ACKNOWLEDGE 1
#define VIRTIO_STATUS_DRIVER 2
#define VIRTIO_STATUS_DRIVER_OK 4
#define VIRTIO_STATUS_FEATURES_OK 8
#define VIRTIO_STATUS_FAILED 128
#define VIRTIO_BLK_F_RO 5
#define VIRTIO_BLK_F_FLUSH 9
#define VIRTIO_F_VERSION_1 32
#define VIRTIO_BLK_T_IN 0
#define VIRTIO_BLK_T_OUT 1
#define VIRTIO_BLK_T_FLUSH 4
#define VRING_DESC_F_NEXT 1
#define VRING_DESC_F_WRITE 2
#define VQ_MAX_SIZE 1024

struct vring_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

static int modern;
static volatile uint8_t *common_cfg;
static volatile uint8_t *notify_cfg;
static volatile uint8_t *isr_cfg;
static volatile uint8_t *device_cfg;
static uint32_t notify_mult;
static uint32_t io_base;
static uint16_t queue_size;
static uint32_t queue_notify_off;
static struct vring_desc *desc_table;
static volatile uint16_t *avail_ring;
static volatile uint16_t *used_ring;
static uint64_t queue_phys;
static uint16_t avail_idx;
static uint16_t last_used_idx;
static uint8_t *request_buffer;
static uint64_t request_phys;
static uint64_t capacity_sectors;
static int read_only;
static int flush_supported;
static int device_broken;

static void barrier(void) {
    __asm__ volatile("" ::: "memory");
}
static uint32_t pci_read(uint32_t offset, uint32_t size) {
    uint32_t value = 0;
    jmod_pci_config(0, offset, size, &value);
    return value;
}
static uint8_t port_read8(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 1, &value);
    return (uint8_t)value;
}
static uint16_t port_read16(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 2, &value);
    return (uint16_t)value;
}
static uint32_t port_read32(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 4, &value);
    return value;
}
static void port_write8(uint32_t offset, uint8_t value) {
    jmod_port_out(io_base + offset, 1, value);
}
static void port_write16(uint32_t offset, uint16_t value) {
    jmod_port_out(io_base + offset, 2, value);
}
static void port_write32(uint32_t offset, uint32_t value) {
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
}
static void mmio_write16(volatile uint8_t *base, uint32_t offset, uint16_t value) {
    *(volatile uint16_t *)(base + offset) = value;
}
static void mmio_write32(volatile uint8_t *base, uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(base + offset) = value;
}
static uint8_t status_read(void) {
    if (modern) return mmio_read8(common_cfg, 20);
    return port_read8(0x12);
}
static void status_write(uint8_t value) {
    if (modern) mmio_write8(common_cfg, 20, value);
    else port_write8(0x12, value);
}
static uint32_t config_read32(uint32_t offset) {
    if (modern) return mmio_read32(device_cfg, offset);
    return port_read32(0x14 + offset);
}
static void ack_interrupt(void) {
    if (modern) {
        if (isr_cfg) (void)mmio_read8(isr_cfg, 0);
    } else {
        (void)port_read8(0x13);
    }
}
static int find_modern_caps(void) {
    uint32_t cap = pci_read(0x34, 1) & 0xfcU;
    for (int i = 0; i < 48 && cap >= 0x40 && cap < 256; i++) {
        uint32_t id = pci_read(cap, 1);
        uint32_t next = pci_read(cap + 1, 1) & 0xfcU;
        if (id == 0x09) {
            uint32_t type = pci_read(cap + 3, 1);
            uint32_t bar = pci_read(cap + 4, 1);
            uint32_t offset = pci_read(cap + 8, 4);
            uint32_t length = pci_read(cap + 12, 4);
            if (length > 0 && bar < 6) {
                void *mapped = jmod_mmio_map(bar, offset, length);
                if (mapped) {
                    if (type == 1) common_cfg = mapped;
                    else if (type == 2) {
                        notify_cfg = mapped;
                        notify_mult = pci_read(cap + 16, 4);
                    } else if (type == 3) isr_cfg = mapped;
                    else if (type == 4) device_cfg = mapped;
                }
            }
        }
        if (next == cap) break;
        cap = next;
    }
    return common_cfg && notify_cfg && device_cfg;
}
static int negotiate_features(void) {
    uint64_t wanted = (1ULL << VIRTIO_BLK_F_RO) | (1ULL << VIRTIO_BLK_F_FLUSH);
    uint64_t offered;
    uint64_t accepted;
    if (modern) {
        mmio_write32(common_cfg, 0, 0);
        uint32_t low = mmio_read32(common_cfg, 4);
        mmio_write32(common_cfg, 0, 1);
        uint32_t high = mmio_read32(common_cfg, 4);
        offered = low | ((uint64_t)high << 32);
        if (!(offered & (1ULL << VIRTIO_F_VERSION_1))) return -ENODEV;
        accepted = offered & (wanted | (1ULL << VIRTIO_F_VERSION_1));
        mmio_write32(common_cfg, 8, 0);
        mmio_write32(common_cfg, 12, (uint32_t)accepted);
        mmio_write32(common_cfg, 8, 1);
        mmio_write32(common_cfg, 12, (uint32_t)(accepted >> 32));
    } else {
        offered = port_read32(0x00);
        accepted = offered & wanted;
        port_write32(0x04, (uint32_t)accepted);
    }
    read_only = (accepted & (1ULL << VIRTIO_BLK_F_RO)) != 0;
    flush_supported = (accepted & (1ULL << VIRTIO_BLK_F_FLUSH)) != 0;
    return 0;
}
static int setup_queue(void) {
    uint32_t device_size;
    if (modern) {
        if (mmio_read16(common_cfg, 18) < 1) return -ENODEV;
        mmio_write16(common_cfg, 22, 0);
        device_size = mmio_read16(common_cfg, 24);
    } else {
        port_write16(0x0e, 0);
        device_size = port_read16(0x0c);
    }
    if (device_size == 0 || device_size > VQ_MAX_SIZE) return -ENODEV;
    queue_size = (uint16_t)(device_size > 128 ? 128 : device_size);
    if (!modern) queue_size = (uint16_t)device_size;
    uint32_t desc_bytes = 16U * queue_size;
    uint32_t avail_offset = desc_bytes;
    uint32_t avail_bytes = 6U + 2U * queue_size;
    uint32_t used_offset = (avail_offset + avail_bytes + 4095U) & ~4095U;
    uint32_t used_bytes = 6U + 8U * queue_size;
    uint8_t *queue_memory = jmod_dma_alloc(used_offset + used_bytes, &queue_phys);
    if (!queue_memory) return -ENOMEM;
    memset(queue_memory, 0, used_offset + used_bytes);
    desc_table = (struct vring_desc *)queue_memory;
    avail_ring = (volatile uint16_t *)(queue_memory + avail_offset);
    used_ring = (volatile uint16_t *)(queue_memory + used_offset);
    avail_ring[0] = 1;
    avail_idx = 0;
    last_used_idx = 0;
    if (modern) {
        mmio_write16(common_cfg, 22, 0);
        mmio_write16(common_cfg, 24, queue_size);
        if (mmio_read16(common_cfg, 24) != queue_size) return -EIO;
        mmio_write16(common_cfg, 26, 0xffff);
        queue_notify_off = mmio_read16(common_cfg, 30);
        mmio_write32(common_cfg, 32, (uint32_t)queue_phys);
        mmio_write32(common_cfg, 36, (uint32_t)(queue_phys >> 32));
        mmio_write32(common_cfg, 40, (uint32_t)(queue_phys + avail_offset));
        mmio_write32(common_cfg, 44, (uint32_t)((queue_phys + avail_offset) >> 32));
        mmio_write32(common_cfg, 48, (uint32_t)(queue_phys + used_offset));
        mmio_write32(common_cfg, 52, (uint32_t)((queue_phys + used_offset) >> 32));
        mmio_write16(common_cfg, 28, 1);
    } else {
        port_write16(0x0e, 0);
        port_write32(0x08, (uint32_t)(queue_phys >> 12));
    }
    return 0;
}
static void queue_notify(void) {
    barrier();
    if (modern) {
        volatile uint16_t *notify =
            (volatile uint16_t *)(notify_cfg + queue_notify_off * notify_mult);
        *notify = 0;
    } else {
        port_write16(0x10, 0);
    }
}
static int submit_chain(uint16_t head) {
    avail_ring[2 + (avail_idx % queue_size)] = head;
    barrier();
    avail_idx++;
    avail_ring[1] = avail_idx;
    queue_notify();
    for (int spin = 0; spin < 200000; spin++) {
        if (used_ring[1] != last_used_idx) goto done;
    }
    for (int waited = 0; waited < 3000; waited++) {
        if (used_ring[1] != last_used_idx) goto done;
        usleep(1000);
    }
    device_broken = 1;
    return -ETIMEDOUT;
done:
    barrier();
    last_used_idx = used_ring[1];
    ack_interrupt();
    return 0;
}
static int blk_command(uint32_t type, uint64_t sector, uint8_t *data, int write) {
    if (device_broken) return -EIO;
    uint32_t *header = (uint32_t *)request_buffer;
    header[0] = type;
    header[1] = 0;
    *(uint64_t *)(request_buffer + 8) = sector;
    if (data && write) memcpy(request_buffer + 512, data, 512);
    request_buffer[1024] = 0xff;
    desc_table[0].addr = request_phys;
    desc_table[0].len = 16;
    desc_table[0].flags = VRING_DESC_F_NEXT;
    desc_table[0].next = 1;
    if (data) {
        desc_table[1].addr = request_phys + 512;
        desc_table[1].len = 512;
        desc_table[1].flags = VRING_DESC_F_NEXT | (write ? 0 : VRING_DESC_F_WRITE);
        desc_table[1].next = 2;
        desc_table[2].addr = request_phys + 1024;
        desc_table[2].len = 1;
        desc_table[2].flags = VRING_DESC_F_WRITE;
        desc_table[2].next = 0;
    } else {
        desc_table[1].addr = request_phys + 1024;
        desc_table[1].len = 1;
        desc_table[1].flags = VRING_DESC_F_WRITE;
        desc_table[1].next = 0;
    }
    int result = submit_chain(0);
    if (result != 0) return result;
    if (request_buffer[1024] != 0) return -EIO;
    if (data && !write) memcpy(data, request_buffer + 512, 512);
    return 0;
}
static int disk_read(uint64_t lba, uint8_t *data) {
    return blk_command(VIRTIO_BLK_T_IN, lba, data, 0);
}
static int disk_write(uint64_t lba, uint8_t *data) {
    if (read_only) return -EROFS;
    int result = blk_command(VIRTIO_BLK_T_OUT, lba, data, 1);
    if (result != 0) return result;
    if (flush_supported) return blk_command(VIRTIO_BLK_T_FLUSH, 0, NULL, 1);
    return 0;
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = pci_read(0x04, 2);
    command |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    modern = find_modern_caps();
    if (!modern) {
        uint32_t bar0 = pci_read(0x10, 4);
        if (!(bar0 & 1U) || !(bar0 & ~3U)) {
            jmod_log("no virtio transport found");
            return 1;
        }
        io_base = bar0 & ~3U;
    }
    status_write(0);
    for (int i = 0; i < 1000 && status_read() != 0; i++) usleep(1000);
    if (status_read() != 0) {
        jmod_log("device reset timed out");
        return 1;
    }
    status_write(VIRTIO_STATUS_ACKNOWLEDGE);
    status_write(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);
    if (negotiate_features() != 0) {
        status_write(VIRTIO_STATUS_FAILED);
        jmod_log("feature negotiation failed");
        return 1;
    }
    if (modern) {
        status_write(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                     VIRTIO_STATUS_FEATURES_OK);
        if (!(status_read() & VIRTIO_STATUS_FEATURES_OK)) {
            status_write(VIRTIO_STATUS_FAILED);
            jmod_log("device rejected features");
            return 1;
        }
    }
    request_buffer = jmod_dma_alloc(4096, &request_phys);
    if (!request_buffer) return 1;
    memset(request_buffer, 0, 4096);
    if (setup_queue() != 0) {
        status_write(VIRTIO_STATUS_FAILED);
        jmod_log("queue setup failed");
        return 1;
    }
    capacity_sectors = config_read32(0) | ((uint64_t)config_read32(4) << 32);
    if (capacity_sectors == 0) {
        status_write(VIRTIO_STATUS_FAILED);
        jmod_log("device reports zero capacity");
        return 1;
    }
    status_write(status_read() | VIRTIO_STATUS_DRIVER_OK);
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_DISK;
    strncpy(reg.name, "vblk0", sizeof(reg.name) - 1);
    reg.sectors = capacity_sectors;
    reg.sector_size = 512;
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("failed to register disk interface");
        status_write(0);
        return 1;
    }
    jmod_ready();
    char message[160];
    snprintf(message, sizeof(message), "virtio-blk ready sectors=%llu transport=%s flush=%d readonly=%d",
             (unsigned long long)capacity_sectors, modern ? "modern" : "legacy",
             flush_supported, read_only);
    jmod_log(message);
    while (!jmod_should_stop()) {
        struct jmod_request request;
        int got = jmod_request_get(&request, 1000);
        if (got != 0) continue;
        if (request.arg1 != 512 || request.arg0 >= capacity_sectors) {
            request.result = -EINVAL;
        } else if (request.op == JMOD_REQ_DISK_READ) {
            request.result = disk_read(request.arg0, request.data);
            if (request.result == 0) request.length = 512;
        } else if (request.op == JMOD_REQ_DISK_WRITE) {
            request.result = disk_write(request.arg0, request.data);
        } else {
            request.result = -EINVAL;
        }
        jmod_request_complete(&request);
    }
    status_write(0);
    jmod_log("virtio-blk stopping");
    return 0;
}
