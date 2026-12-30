#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define VIRTIO_STATUS_ACKNOWLEDGE 0x01
#define VIRTIO_STATUS_DRIVER 0x02
#define VIRTIO_STATUS_DRIVER_OK 0x04
#define VIRTIO_STATUS_FEATURES_OK 0x08
#define VIRTIO_STATUS_FAILED 0x80
#define VIRTQ_DESC_F_WRITE 0x0002
#define RNG_CHUNK 1024
#define RNG_BUFFER_SIZE 4096

struct vring_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

static int modern;
static uint32_t io_base;
static volatile uint8_t *common_cfg;
static volatile uint8_t *notify_cfg;
static volatile uint8_t *isr_cfg;
static uint32_t notify_multiplier;
static uint32_t queue_size;
static struct vring_desc *desc;
static volatile uint16_t *avail;
static volatile uint16_t *used;
static uint8_t *buffer;
static uint64_t buffer_phys;
static uint16_t avail_idx;
static uint16_t last_used;
static uint16_t notify_off;
static uint64_t bytes_generated;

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
static void queue_notify(void) {
    barrier();
    if (modern) {
        uint32_t offset = (uint32_t)notify_off * notify_multiplier;
        mmio_write16(notify_cfg, offset, 0);
    } else {
        port_out16(0x10, 0);
    }
}
static void read_isr(void) {
    if (modern) (void)mmio_read8(isr_cfg, 0);
    else (void)port_in8(0x13);
}
static int setup_queue(void) {
    uint32_t size;
    if (modern) {
        mmio_write16(common_cfg, 22, 0);
        size = mmio_read16(common_cfg, 24);
        if (size == 0) return -1;
        if (size > 64) size = 64;
        mmio_write16(common_cfg, 24, (uint16_t)size);
    } else {
        port_out16(0x0e, 0);
        size = port_in16(0x0c);
        if (size == 0 || size > 1024) return -1;
    }
    queue_size = size;
    uint32_t desc_bytes = size * 16U;
    uint32_t avail_bytes = 4U + size * 2U + 2U;
    uint32_t used_offset = (desc_bytes + avail_bytes + 4095U) & ~4095U;
    uint32_t used_bytes = 4U + size * 8U + 2U;
    uint64_t ring_phys = 0;
    uint8_t *ring = jmod_dma_alloc(used_offset + used_bytes, &ring_phys);
    if (!ring) return -1;
    memset(ring, 0, used_offset + used_bytes);
    desc = (struct vring_desc *)ring;
    avail = (volatile uint16_t *)(ring + desc_bytes);
    used = (volatile uint16_t *)(ring + used_offset);
    buffer = jmod_dma_alloc(RNG_BUFFER_SIZE, &buffer_phys);
    if (!buffer) return -1;
    memset(buffer, 0, RNG_BUFFER_SIZE);
    desc[0].addr = buffer_phys;
    desc[0].len = RNG_CHUNK;
    desc[0].flags = VIRTQ_DESC_F_WRITE;
    desc[0].next = 0;
    avail[0] = 0;
    avail[1] = 0;
    used[0] = 0;
    used[1] = 0;
    avail_idx = 0;
    last_used = 0;
    barrier();
    if (modern) {
        mmio_write64(common_cfg, 32, ring_phys);
        mmio_write64(common_cfg, 40, ring_phys + desc_bytes);
        mmio_write64(common_cfg, 48, ring_phys + used_offset);
        notify_off = mmio_read16(common_cfg, 30);
        mmio_write16(common_cfg, 28, 1);
    } else {
        port_out32(0x08, (uint32_t)(ring_phys >> 12));
    }
    return 0;
}
static int generate(uint32_t length) {
    desc[0].addr = buffer_phys;
    desc[0].len = length;
    desc[0].flags = VIRTQ_DESC_F_WRITE;
    barrier();
    avail[2 + (avail_idx % queue_size)] = 0;
    barrier();
    avail_idx++;
    avail[1] = avail_idx;
    queue_notify();
    for (int i = 0; i < 400; i++) {
        if (used[1] != last_used) {
            volatile uint32_t *entry =
                (volatile uint32_t *)((volatile uint8_t *)used + 4 +
                                      (uint32_t)(last_used % queue_size) * 8U);
            uint32_t actual = entry[1];
            last_used++;
            read_isr();
            if (actual > length) actual = length;
            bytes_generated += actual;
            return (int)actual;
        }
        if (jmod_should_stop()) return -1;
        jmod_irq_wait(5);
        read_isr();
    }
    return -1;
}
static int find_legacy_bar(void) {
    uint32_t bar0 = 0;
    if (jmod_pci_config(0, 0x10, 4, &bar0) != 0) return -1;
    if (!(bar0 & 1U)) return -1;
    io_base = bar0 & ~3U;
    return io_base ? 0 : -1;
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
        }
        if (next == 0) break;
        cap_ptr = next;
    }
    return common_cfg && notify_cfg && isr_cfg ? 0 : -1;
}
static int negotiate_features(void) {
    if (modern) {
        mmio_write32(common_cfg, 0, 0);
        (void)mmio_read32(common_cfg, 4);
        mmio_write32(common_cfg, 0, 1);
        uint32_t host_high = mmio_read32(common_cfg, 4);
        if (!(host_high & 1U)) return -1;
        mmio_write32(common_cfg, 8, 0);
        mmio_write32(common_cfg, 12, 0);
        mmio_write32(common_cfg, 8, 1);
        mmio_write32(common_cfg, 12, 1U);
    } else {
        (void)port_in32(0x00);
        port_out32(0x04, 0);
    }
    return 0;
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t id = 0;
    if (jmod_pci_config(0, 0x00, 4, &id) != 0) return 1;
    uint16_t device_id = (uint16_t)(id >> 16);
    modern = device_id == 0x1044;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    if (modern) {
        if (find_modern_caps() != 0) {
            jmod_log("virtio-rng: modern PCI capabilities not found");
            return 1;
        }
    } else if (find_legacy_bar() != 0) {
        jmod_log("virtio-rng: no I/O BAR found");
        return 1;
    }
    if (reset_device() != 0) {
        jmod_log("virtio-rng: reset timed out");
        return 1;
    }
    set_status(VIRTIO_STATUS_ACKNOWLEDGE);
    set_status(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);
    if (negotiate_features() != 0) {
        set_status(VIRTIO_STATUS_FAILED);
        jmod_log("virtio-rng: feature negotiation failed");
        return 1;
    }
    if (modern) {
        set_status(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                   VIRTIO_STATUS_FEATURES_OK);
        if (!(get_status() & VIRTIO_STATUS_FEATURES_OK)) {
            set_status(VIRTIO_STATUS_FAILED);
            jmod_log("virtio-rng: device rejected features");
            return 1;
        }
    }
    if (setup_queue() != 0) {
        set_status(VIRTIO_STATUS_FAILED);
        jmod_log("virtio-rng: queue setup failed");
        return 1;
    }
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_CUSTOM;
    strncpy(reg.name, "hwrng", sizeof(reg.name) - 1);
    if (jmod_register_interface(&reg) != 0) {
        set_status(0);
        jmod_log("virtio-rng: failed to register /dev/hwrng");
        return 1;
    }
    set_status(get_status() | VIRTIO_STATUS_DRIVER_OK);
    jmod_ready();
    char message[160];
    snprintf(message, sizeof(message),
             "virtio-rng ready /dev/hwrng transport=%s queue=%u",
             modern ? "modern" : "legacy", queue_size);
    jmod_log(message);
    static struct jmod_request request;
    while (!jmod_should_stop()) {
        int result = jmod_request_get(&request, 0);
        if (result == 0) {
            request.result = request.op == JMOD_REQ_CUSTOM_WRITE ? -EROFS
                                                                  : -EINVAL;
            jmod_request_complete(&request);
            continue;
        }
        int generated = generate(RNG_CHUNK);
        if (generated <= 0) {
            if (jmod_should_stop()) break;
            jmod_log("virtio-rng: entropy request failed, retrying");
            usleep(200000);
            continue;
        }
        int pushed = jmod_custom_push(buffer, (size_t)generated);
        if (pushed < generated) usleep(100000);
    }
    reset_device();
    snprintf(message, sizeof(message), "virtio-rng stopping bytes=%llu",
             (unsigned long long)bytes_generated);
    jmod_log(message);
    return 0;
}
