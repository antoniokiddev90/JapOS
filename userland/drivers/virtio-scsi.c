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
#define VIRTIO_F_VERSION_1 32
#define VRING_DESC_F_NEXT 1
#define VRING_DESC_F_WRITE 2
#define VQ_MAX_SIZE 1024
#define VQ_COUNT 3

struct vring_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};
struct virtqueue {
    struct vring_desc *desc;
    volatile uint16_t *avail;
    volatile uint16_t *used;
    uint64_t phys;
    uint32_t avail_offset;
    uint32_t used_offset;
    uint16_t size;
    uint16_t avail_idx;
    uint16_t last_used_idx;
    uint32_t notify_off;
};

static int modern;
static volatile uint8_t *common_cfg;
static volatile uint8_t *notify_cfg;
static volatile uint8_t *isr_cfg;
static volatile uint8_t *device_cfg;
static uint32_t notify_mult;
static uint32_t io_base;
static struct virtqueue queues[VQ_COUNT];
static uint8_t *request_buffer;
static uint64_t request_phys;
static uint8_t *response_buffer;
static uint64_t response_phys;
static uint8_t *data_buffer;
static uint64_t data_phys;
static uint32_t cdb_size;
static uint32_t sense_size;
static uint64_t disk_sectors;
static uint32_t sector_size;
static int device_broken;
static uint64_t next_request_id = 1;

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
    if (modern) {
        mmio_write32(common_cfg, 0, 0);
        uint32_t low = mmio_read32(common_cfg, 4);
        mmio_write32(common_cfg, 0, 1);
        uint32_t high = mmio_read32(common_cfg, 4);
        if (!(high & 1U)) return -ENODEV;
        mmio_write32(common_cfg, 8, 0);
        mmio_write32(common_cfg, 12, low & 1U);
        mmio_write32(common_cfg, 8, 1);
        mmio_write32(common_cfg, 12, 1U << (VIRTIO_F_VERSION_1 - 32));
    } else {
        uint32_t offered = port_read32(0x00);
        port_write32(0x04, offered & 1U);
    }
    return 0;
}
static int setup_queue(int index) {
    struct virtqueue *queue = &queues[index];
    uint32_t device_size;
    if (modern) {
        mmio_write16(common_cfg, 22, (uint16_t)index);
        device_size = mmio_read16(common_cfg, 24);
    } else {
        port_write16(0x0e, (uint16_t)index);
        device_size = port_read16(0x0c);
    }
    if (device_size == 0 || device_size > VQ_MAX_SIZE) return -ENODEV;
    queue->size = (uint16_t)(device_size > 128 ? 128 : device_size);
    if (!modern) queue->size = (uint16_t)device_size;
    uint32_t desc_bytes = 16U * queue->size;
    queue->avail_offset = desc_bytes;
    uint32_t avail_bytes = 6U + 2U * queue->size;
    queue->used_offset = (queue->avail_offset + avail_bytes + 4095U) & ~4095U;
    uint32_t used_bytes = 6U + 8U * queue->size;
    uint8_t *memory = jmod_dma_alloc(queue->used_offset + used_bytes, &queue->phys);
    if (!memory) return -ENOMEM;
    memset(memory, 0, queue->used_offset + used_bytes);
    queue->desc = (struct vring_desc *)memory;
    queue->avail = (volatile uint16_t *)(memory + queue->avail_offset);
    queue->used = (volatile uint16_t *)(memory + queue->used_offset);
    queue->avail[0] = 1;
    queue->avail_idx = 0;
    queue->last_used_idx = 0;
    if (modern) {
        mmio_write16(common_cfg, 22, (uint16_t)index);
        mmio_write16(common_cfg, 24, queue->size);
        if (mmio_read16(common_cfg, 24) != queue->size) return -EIO;
        mmio_write16(common_cfg, 26, 0xffff);
        queue->notify_off = mmio_read16(common_cfg, 30);
        mmio_write32(common_cfg, 32, (uint32_t)queue->phys);
        mmio_write32(common_cfg, 36, (uint32_t)(queue->phys >> 32));
        mmio_write32(common_cfg, 40, (uint32_t)(queue->phys + queue->avail_offset));
        mmio_write32(common_cfg, 44, (uint32_t)((queue->phys + queue->avail_offset) >> 32));
        mmio_write32(common_cfg, 48, (uint32_t)(queue->phys + queue->used_offset));
        mmio_write32(common_cfg, 52, (uint32_t)((queue->phys + queue->used_offset) >> 32));
        mmio_write16(common_cfg, 28, 1);
    } else {
        port_write16(0x0e, (uint16_t)index);
        port_write32(0x08, (uint32_t)(queue->phys >> 12));
    }
    return 0;
}
static void queue_notify(int index) {
    barrier();
    if (modern) {
        volatile uint16_t *notify =
            (volatile uint16_t *)(notify_cfg + queues[index].notify_off * notify_mult);
        *notify = (uint16_t)index;
    } else {
        port_write16(0x10, (uint16_t)index);
    }
}
static void queue_post(int index, uint16_t head) {
    struct virtqueue *queue = &queues[index];
    queue->avail[2 + (queue->avail_idx % queue->size)] = head;
    barrier();
    queue->avail_idx++;
    queue->avail[1] = queue->avail_idx;
    queue_notify(index);
}
static int queue_wait(int index) {
    struct virtqueue *queue = &queues[index];
    for (int spin = 0; spin < 200000; spin++) {
        if (queue->used[1] != queue->last_used_idx) goto done;
    }
    for (int waited = 0; waited < 3000; waited++) {
        if (queue->used[1] != queue->last_used_idx) goto done;
        usleep(1000);
    }
    device_broken = 1;
    return -ETIMEDOUT;
done:
    barrier();
    queue->last_used_idx = queue->used[1];
    ack_interrupt();
    return 0;
}
static void post_event_buffers(void) {
    struct virtqueue *queue = &queues[1];
    uint64_t events_phys = 0;
    uint8_t *events = jmod_dma_alloc(4096, &events_phys);
    if (!events) return;
    memset(events, 0, 4096);
    for (int i = 0; i < 4; i++) {
        queue->desc[i].addr = events_phys + i * 64;
        queue->desc[i].len = 64;
        queue->desc[i].flags = VRING_DESC_F_WRITE;
        queue->desc[i].next = 0;
        queue_post(1, (uint16_t)i);
    }
}
static int scsi_command(const uint8_t *cdb, uint32_t cdb_len, uint8_t *data,
                        uint32_t data_len, int write, uint8_t *sense_key) {
    if (device_broken) return -EIO;
    if (cdb_len > cdb_size) return -EINVAL;
    memset(request_buffer, 0, 512);
    memset(response_buffer, 0, 512);
    request_buffer[0] = 1;
    request_buffer[1] = 0;
    request_buffer[2] = 0x40;
    request_buffer[3] = 0;
    *(uint64_t *)(request_buffer + 8) = next_request_id++;
    request_buffer[16] = 0;
    request_buffer[17] = 0;
    request_buffer[18] = 0;
    memcpy(request_buffer + 19, cdb, cdb_len);
    if (data && write) memcpy(data_buffer, data, data_len);
    struct virtqueue *queue = &queues[2];
    uint32_t request_len = 19 + cdb_size;
    uint32_t response_len = sense_size + 12;
    queue->desc[0].addr = request_phys;
    queue->desc[0].len = request_len;
    queue->desc[0].flags = VRING_DESC_F_NEXT;
    queue->desc[0].next = 1;
    int next = 1;
    if (data_len > 0 && write) {
        queue->desc[next].addr = data_phys;
        queue->desc[next].len = data_len;
        queue->desc[next].flags = VRING_DESC_F_NEXT;
        queue->desc[next].next = (uint16_t)(next + 1);
        next++;
    }
    queue->desc[next].addr = response_phys;
    queue->desc[next].len = response_len;
    queue->desc[next].flags = VRING_DESC_F_WRITE |
                              ((data_len > 0 && !write) ? VRING_DESC_F_NEXT : 0);
    queue->desc[next].next = (uint16_t)(next + 1);
    next++;
    if (data_len > 0 && !write) {
        queue->desc[next].addr = data_phys;
        queue->desc[next].len = data_len;
        queue->desc[next].flags = VRING_DESC_F_WRITE;
        queue->desc[next].next = 0;
    }
    queue_post(2, 0);
    int result = queue_wait(2);
    if (result != 0) {
        char message[128];
        snprintf(message, sizeof(message),
                 "scsi command %02x timed out avail=%u used=%u status=%u",
                 cdb[0], queue->avail_idx, queue->used[1], status_read());
        jmod_log(message);
        return result;
    }
    uint8_t response = response_buffer[11];
    uint8_t status = response_buffer[10];
    if (sense_key) *sense_key = response_buffer[14] & 0x0f;
    if (response != 0 || status != 0) {
        char message[128];
        snprintf(message, sizeof(message),
                 "scsi command %02x failed response=%u status=%u sense=%02x asc=%02x ascq=%02x",
                 cdb[0], response, status, response_buffer[14] & 0x0f,
                 response_buffer[24], response_buffer[25]);
        jmod_log(message);
        return -EIO;
    }
    if (data && !write) memcpy(data, data_buffer, data_len);
    return 0;
}
static void put_be32(uint8_t *out, uint32_t value) {
    out[0] = (uint8_t)(value >> 24);
    out[1] = (uint8_t)(value >> 16);
    out[2] = (uint8_t)(value >> 8);
    out[3] = (uint8_t)value;
}
static uint32_t get_be32(const uint8_t *in) {
    return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) |
           ((uint32_t)in[2] << 8) | in[3];
}
static int disk_transfer(uint64_t lba, uint8_t *data, int write) {
    uint8_t cdb[16];
    memset(cdb, 0, sizeof(cdb));
    uint32_t cdb_len;
    if (lba <= 0xffffffffULL) {
        cdb[0] = write ? 0x2a : 0x28;
        put_be32(cdb + 2, (uint32_t)lba);
        cdb[7] = 0;
        cdb[8] = 1;
        cdb_len = 10;
    } else {
        cdb[0] = write ? 0x8a : 0x88;
        put_be32(cdb + 2, (uint32_t)(lba >> 32));
        put_be32(cdb + 6, (uint32_t)lba);
        cdb[13] = 1;
        cdb_len = 16;
    }
    int result = scsi_command(cdb, cdb_len, data, sector_size, write, NULL);
    if (result != 0 || !write) return result;
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x35;
    return scsi_command(cdb, 10, NULL, 0, 1, NULL);
}
static int probe_disk(void) {
    uint8_t cdb[16];
    uint8_t inquiry[36];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x12;
    cdb[4] = sizeof(inquiry);
    if (scsi_command(cdb, 6, inquiry, sizeof(inquiry), 0, NULL) != 0) return -ENODEV;
    {
        char message[128];
        snprintf(message, sizeof(message), "inquiry type=%02x vendor=%.8s product=%.16s",
                 inquiry[0], inquiry + 8, inquiry + 16);
        jmod_log(message);
    }
    if ((inquiry[0] & 0x1f) != 0) {
        jmod_log("target 0 lun 0 is not a direct access disk");
        return -ENODEV;
    }
    for (int attempt = 0; attempt < 10; attempt++) {
        memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x00;
        uint8_t sense_key = 0;
        if (scsi_command(cdb, 6, NULL, 0, 0, &sense_key) == 0) break;
        if (sense_key != 6 && sense_key != 2) return -EIO;
        usleep(100000);
        if (attempt == 9) return -EIO;
    }
    uint8_t capacity[32];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x25;
    if (scsi_command(cdb, 10, capacity, 8, 0, NULL) != 0) return -EIO;
    uint32_t last_lba = get_be32(capacity);
    sector_size = get_be32(capacity + 4);
    if (last_lba == 0xffffffffU) {
        memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x9e;
        cdb[1] = 0x10;
        put_be32(cdb + 10, 32);
        if (scsi_command(cdb, 16, capacity, 32, 0, NULL) != 0) return -EIO;
        uint64_t last64 = ((uint64_t)get_be32(capacity) << 32) | get_be32(capacity + 4);
        sector_size = get_be32(capacity + 8);
        disk_sectors = last64 + 1;
    } else {
        disk_sectors = (uint64_t)last_lba + 1;
    }
    if ((sector_size != 512 && sector_size != 2048 && sector_size != 4096) ||
        disk_sectors == 0)
        return -ENODEV;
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
    if (modern && mmio_read16(common_cfg, 18) < VQ_COUNT) {
        status_write(VIRTIO_STATUS_FAILED);
        jmod_log("device has too few queues");
        return 1;
    }
    for (int i = 0; i < VQ_COUNT; i++) {
        if (setup_queue(i) != 0) {
            status_write(VIRTIO_STATUS_FAILED);
            jmod_log("queue setup failed");
            return 1;
        }
    }
    cdb_size = config_read32(24);
    sense_size = config_read32(20);
    if (cdb_size < 16 || cdb_size > 256 || sense_size < 18 || sense_size > 256) {
        status_write(VIRTIO_STATUS_FAILED);
        jmod_log("unsupported cdb or sense size");
        return 1;
    }
    request_buffer = jmod_dma_alloc(4096, &request_phys);
    response_buffer = jmod_dma_alloc(4096, &response_phys);
    data_buffer = jmod_dma_alloc(4096, &data_phys);
    if (!request_buffer || !response_buffer || !data_buffer) return 1;
    status_write(status_read() | VIRTIO_STATUS_DRIVER_OK);
    post_event_buffers();
    if (probe_disk() != 0) {
        jmod_log("no disk at target 0 lun 0");
        status_write(0);
        return 1;
    }
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_DISK;
    strncpy(reg.name, "vscsi0", sizeof(reg.name) - 1);
    reg.sectors = disk_sectors;
    reg.sector_size = sector_size;
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("failed to register disk interface");
        status_write(0);
        return 1;
    }
    jmod_ready();
    char message[160];
    snprintf(message, sizeof(message),
             "virtio-scsi ready sectors=%llu sector_size=%u transport=%s cdb_size=%u sense_size=%u",
             (unsigned long long)disk_sectors, sector_size,
             modern ? "modern" : "legacy", cdb_size, sense_size);
    jmod_log(message);
    while (!jmod_should_stop()) {
        struct jmod_request request;
        if (jmod_request_get(&request, 1000) != 0) continue;
        if (request.arg1 != sector_size || request.arg0 >= disk_sectors) {
            request.result = -EINVAL;
        } else if (request.op == JMOD_REQ_DISK_READ) {
            request.result = disk_transfer(request.arg0, request.data, 0);
            if (request.result == 0) request.length = sector_size;
        } else if (request.op == JMOD_REQ_DISK_WRITE) {
            request.result = disk_transfer(request.arg0, request.data, 1);
        } else {
            request.result = -EINVAL;
        }
        jmod_request_complete(&request);
    }
    status_write(0);
    jmod_log("virtio-scsi stopping");
    return 0;
}
