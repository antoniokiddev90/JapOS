#include "kernel.h"

#define VIRTIO_PCI_VENDOR 0x1af4
#define VIRTIO_GPU_DEVICE_ID 16
#define VIRTIO_PCI_CAP_VENDOR 0x09
#define VIRTIO_PCI_CAP_MSIX 0x11
#define VIRTIO_PCI_CAP_COMMON 1
#define VIRTIO_PCI_CAP_NOTIFY 2
#define VIRTIO_PCI_CAP_ISR 3
#define VIRTIO_PCI_CAP_DEVICE 4
#define VIRTIO_STATUS_ACKNOWLEDGE 1
#define VIRTIO_STATUS_DRIVER 2
#define VIRTIO_STATUS_DRIVER_OK 4
#define VIRTIO_STATUS_FEATURES_OK 8
#define VIRTIO_STATUS_FAILED 128
#define VIRTIO_F_VERSION_1 32
#define VIRTIO_GPU_F_VIRGL 0
#define VIRTIO_GPU_EVENT_DISPLAY 1
#define VIRTIO_GPU_CMD_GET_DISPLAY_INFO 0x0100
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_2D 0x0101
#define VIRTIO_GPU_CMD_RESOURCE_UNREF 0x0102
#define VIRTIO_GPU_CMD_SET_SCANOUT 0x0103
#define VIRTIO_GPU_CMD_RESOURCE_FLUSH 0x0104
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D 0x0105
#define VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106
#define VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING 0x0107
#define VIRTIO_GPU_CMD_UPDATE_CURSOR 0x0300
#define VIRTIO_GPU_CMD_MOVE_CURSOR 0x0301
#define VIRTIO_GPU_RESP_OK_NODATA 0x1100
#define VIRTIO_GPU_RESP_OK_DISPLAY_INFO 0x1101
#define VIRTIO_GPU_RESP_ERR_UNSPEC 0x1200
#define VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY 0x1201
#define VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID 0x1202
#define VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID 0x1203
#define VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID 0x1204
#define VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER 0x1205
#define VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM 1
#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM 2
#define VIRTIO_GPU_FLAG_FENCE 1
#define VQ_DESC_NEXT 1
#define VQ_DESC_WRITE 2
#define GPU_MAX_SCANOUTS 16
#define GPU_MAX_BUFFERS_PER_SESSION 64
#define GPU_MAX_BUFFER_BYTES (64ULL * 1024ULL * 1024ULL)
#define GPU_MAX_SESSION_BYTES (128ULL * 1024ULL * 1024ULL)
#define GPU_MAX_DIMENSION 8192
#define GPU_COMMAND_TIMEOUT_MS 2000

struct vq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));
struct vq_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
} __attribute__((packed));
struct vq_used_elem {
    uint32_t id;
    uint32_t len;
} __attribute__((packed));
struct vq_used {
    uint16_t flags;
    uint16_t idx;
    struct vq_used_elem ring[];
} __attribute__((packed));
struct virtqueue {
    uint16_t index;
    uint16_t size;
    uint16_t notify_off;
    uint16_t last_used;
    struct vq_desc *desc;
    struct vq_avail *avail;
    struct vq_used *used;
    uint64_t desc_phys;
    uint64_t avail_phys;
    uint64_t used_phys;
    uint64_t alloc_phys;
    uint64_t alloc_pages;
};
struct gpu_rect {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} __attribute__((packed));
struct gpu_ctrl_hdr {
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t ctx_id;
    uint32_t padding;
} __attribute__((packed));
struct gpu_display_mode {
    struct gpu_rect rect;
    uint32_t enabled;
    uint32_t flags;
} __attribute__((packed));
struct gpu_display_info_resp {
    struct gpu_ctrl_hdr hdr;
    struct gpu_display_mode modes[GPU_MAX_SCANOUTS];
} __attribute__((packed));
struct gpu_resource_create_2d {
    struct gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t format;
    uint32_t width;
    uint32_t height;
} __attribute__((packed));
struct gpu_resource_unref {
    struct gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));
struct gpu_set_scanout_cmd {
    struct gpu_ctrl_hdr hdr;
    struct gpu_rect rect;
    uint32_t scanout_id;
    uint32_t resource_id;
} __attribute__((packed));
struct gpu_resource_flush {
    struct gpu_ctrl_hdr hdr;
    struct gpu_rect rect;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));
struct gpu_transfer_to_host_2d {
    struct gpu_ctrl_hdr hdr;
    struct gpu_rect rect;
    uint64_t offset;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));
struct gpu_mem_entry {
    uint64_t addr;
    uint32_t length;
    uint32_t padding;
} __attribute__((packed));
struct gpu_resource_attach_backing {
    struct gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t nr_entries;
    struct gpu_mem_entry entries[];
} __attribute__((packed));
struct gpu_cursor_pos {
    uint32_t scanout_id;
    uint32_t x;
    uint32_t y;
    uint32_t padding;
} __attribute__((packed));
struct gpu_update_cursor {
    struct gpu_ctrl_hdr hdr;
    struct gpu_cursor_pos pos;
    uint32_t resource_id;
    uint32_t hot_x;
    uint32_t hot_y;
    uint32_t padding;
} __attribute__((packed));

struct gpu_buffer {
    uint32_t handle;
    uint32_t resource_id;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t flags;
    uint32_t pitch;
    uint64_t size;
    uint64_t page_count;
    uint64_t *pages;
    int refs;
    int destroying;
    struct gpu_buffer *next;
};
struct gpu_session {
    int pid;
    int master;
    int closing;
    uint32_t next_handle;
    uint32_t buffer_count;
    uint64_t total_bytes;
    struct gpu_buffer *buffers;
    struct gpu_session *next;
};
struct gpu_scanout_state {
    struct gpu_session *session;
    uint32_t handle;
    uint32_t resource_id;
};
struct virtio_gpu_device {
    int present;
    int broken;
    int modern;
    uint8_t bus;
    uint8_t slot;
    uint8_t func;
    uint8_t irq;
    uint16_t device_id;
    uint64_t features_offered;
    uint64_t features_negotiated;
    volatile uint8_t *common_cfg;
    volatile uint8_t *notify_cfg;
    volatile uint8_t *isr_cfg;
    volatile uint8_t *device_cfg;
    uint32_t notify_multiplier;
    uint16_t io_base;
    uint32_t legacy_config_offset;
    struct virtqueue controlq;
    struct virtqueue cursorq;
    uint32_t scanout_count;
    struct gpu_display_mode modes[GPU_MAX_SCANOUTS];
    uint32_t preferred_width;
    uint32_t preferred_height;
    uint32_t next_resource_id;
    uint64_t next_fence;
    uint64_t completed_fence;
    uint64_t irq_count;
    struct gpu_session *sessions;
    struct gpu_session *master_session;
    struct gpu_scanout_state scanouts[GPU_MAX_SCANOUTS];
    struct gpu_session *cursor_session;
    uint32_t cursor_handle;
    uint32_t cursor_resource_id;
    uint32_t cursor_scanout_id;
};
static struct virtio_gpu_device gpu;
static volatile int gpu_lock_held;

static uint64_t gpu_lock(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(flags) :: "memory");
    while (gpu_lock_held) {
        __asm__ volatile("pause" ::: "memory");
    }
    gpu_lock_held = 1;
    return flags;
}
static void gpu_unlock(uint64_t flags) {
    gpu_lock_held = 0;
    __asm__ volatile("mfence" ::: "memory");
    if (flags & 0x200) sti();
}
static void memory_barrier(void) {
    __asm__ volatile("mfence" ::: "memory");
}
static uint8_t pci_read8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return (uint8_t)(pci_read32(bus, slot, func, offset & 0xfc) >> ((offset & 3) * 8));
}
static uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return (uint16_t)(pci_read32(bus, slot, func, offset & 0xfc) >> ((offset & 2) * 8));
}
static uint32_t mmio_read32(volatile uint8_t *base, uint32_t offset) {
    return *(volatile uint32_t *)(base + offset);
}
static void mmio_write32(volatile uint8_t *base, uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(base + offset) = value;
    memory_barrier();
}
static uint16_t mmio_read16(volatile uint8_t *base, uint32_t offset) {
    return *(volatile uint16_t *)(base + offset);
}
static void mmio_write16(volatile uint8_t *base, uint32_t offset, uint16_t value) {
    *(volatile uint16_t *)(base + offset) = value;
    memory_barrier();
}
static uint8_t mmio_read8(volatile uint8_t *base, uint32_t offset) {
    return *(volatile uint8_t *)(base + offset);
}
static void mmio_write8(volatile uint8_t *base, uint32_t offset, uint8_t value) {
    *(volatile uint8_t *)(base + offset) = value;
    memory_barrier();
}
static uint64_t pci_bar_address(uint8_t bus, uint8_t slot, uint8_t func, int bar,
                                int *is_io) {
    uint8_t offset = (uint8_t)(0x10 + bar * 4);
    uint32_t low = pci_read32(bus, slot, func, offset);
    if (low & 1U) {
        *is_io = 1;
        return low & ~0x3U;
    }
    *is_io = 0;
    uint64_t address = low & ~0xfU;
    if (((low >> 1) & 3U) == 2 && bar < 5) {
        uint32_t high = pci_read32(bus, slot, func, (uint8_t)(offset + 4));
        address |= (uint64_t)high << 32;
    }
    return address;
}
static void gpu_set_status(uint8_t status) {
    if (gpu.modern) {
        mmio_write8(gpu.common_cfg, 20, status);
    } else {
        outb((uint16_t)(gpu.io_base + 0x12), status);
    }
}
static uint8_t gpu_get_status(void) {
    if (gpu.modern) return mmio_read8(gpu.common_cfg, 20);
    return inb((uint16_t)(gpu.io_base + 0x12));
}
static int gpu_reset(void) {
    gpu_set_status(0);
    for (int i = 0; i < 1000000; i++) {
        if (gpu_get_status() == 0) return 0;
        __asm__ volatile("pause" ::: "memory");
    }
    return -ETIMEDOUT;
}
static uint32_t gpu_device_config_read32(uint32_t offset) {
    if (gpu.modern) return mmio_read32(gpu.device_cfg, offset);
    return inl((uint16_t)(gpu.io_base + gpu.legacy_config_offset + offset));
}
static void gpu_device_config_write32(uint32_t offset, uint32_t value) {
    if (gpu.modern) {
        mmio_write32(gpu.device_cfg, offset, value);
    } else {
        outl((uint16_t)(gpu.io_base + gpu.legacy_config_offset + offset), value);
    }
}
static void gpu_notify_queue(struct virtqueue *queue) {
    if (gpu.modern) {
        uint32_t offset = (uint32_t)queue->notify_off * gpu.notify_multiplier;
        mmio_write16(gpu.notify_cfg, offset, queue->index);
    } else {
        outw((uint16_t)(gpu.io_base + 0x10), queue->index);
    }
}
void virtio_gpu_irq(void) {
    if (!gpu.present && !gpu.common_cfg && !gpu.io_base) return;
    uint8_t cause = 0;
    if (gpu.modern && gpu.isr_cfg) {
        cause = mmio_read8(gpu.isr_cfg, 0);
    } else if (!gpu.modern && gpu.io_base) {
        cause = inb((uint16_t)(gpu.io_base + 0x13));
    }
    if (cause) gpu.irq_count++;
}
static uint16_t queue_size_choice(uint16_t maximum, uint16_t wanted) {
    uint16_t size = 1;
    if (maximum == 0) return 0;
    while (size * 2 <= maximum && size < wanted) size = (uint16_t)(size * 2);
    return size;
}
static void queue_free(struct virtqueue *queue) {
    if (queue->alloc_phys) {
        for (uint64_t i = 0; i < queue->alloc_pages; i++)
            pmm_free_page(queue->alloc_phys + i * PAGE_SIZE);
    }
    memset(queue, 0, sizeof(*queue));
}
static int queue_alloc_modern(struct virtqueue *queue, uint16_t index, uint16_t size) {
    memset(queue, 0, sizeof(*queue));
    queue->index = index;
    queue->size = size;
    queue->alloc_phys = pmm_alloc_contiguous(3);
    if (!queue->alloc_phys) return -ENOMEM;
    queue->alloc_pages = 3;
    queue->desc_phys = queue->alloc_phys;
    queue->avail_phys = queue->alloc_phys + PAGE_SIZE;
    queue->used_phys = queue->alloc_phys + PAGE_SIZE * 2;
    queue->desc = (struct vq_desc *)queue->desc_phys;
    queue->avail = (struct vq_avail *)queue->avail_phys;
    queue->used = (struct vq_used *)queue->used_phys;
    memset((void *)queue->alloc_phys, 0, PAGE_SIZE * 3);
    return 0;
}
static int queue_alloc_legacy(struct virtqueue *queue, uint16_t index, uint16_t size) {
    memset(queue, 0, sizeof(*queue));
    queue->index = index;
    queue->size = size;
    uint64_t desc_bytes = sizeof(struct vq_desc) * size;
    uint64_t avail_offset = desc_bytes;
    uint64_t avail_bytes = sizeof(uint16_t) * (3 + size);
    uint64_t used_offset = (avail_offset + avail_bytes + PAGE_SIZE - 1) & PAGE_MASK;
    uint64_t total = used_offset + sizeof(uint16_t) * 2 +
                     sizeof(struct vq_used_elem) * size + sizeof(uint16_t);
    uint64_t pages = (total + PAGE_SIZE - 1) / PAGE_SIZE;
    queue->alloc_phys = pmm_alloc_contiguous((size_t)pages);
    if (!queue->alloc_phys) return -ENOMEM;
    queue->alloc_pages = pages;
    queue->desc_phys = queue->alloc_phys;
    queue->avail_phys = queue->alloc_phys + avail_offset;
    queue->used_phys = queue->alloc_phys + used_offset;
    queue->desc = (struct vq_desc *)queue->desc_phys;
    queue->avail = (struct vq_avail *)queue->avail_phys;
    queue->used = (struct vq_used *)queue->used_phys;
    memset((void *)queue->alloc_phys, 0, pages * PAGE_SIZE);
    return 0;
}
static int queue_setup_modern(struct virtqueue *queue, uint16_t index, uint16_t wanted) {
    mmio_write16(gpu.common_cfg, 22, index);
    uint16_t maximum = mmio_read16(gpu.common_cfg, 24);
    uint16_t size = queue_size_choice(maximum, wanted);
    if (size < 4) return -ENODEV;
    int result = queue_alloc_modern(queue, index, size);
    if (result != 0) return result;
    mmio_write16(gpu.common_cfg, 22, index);
    mmio_write16(gpu.common_cfg, 24, size);
    mmio_write16(gpu.common_cfg, 26, 0xffff);
    queue->notify_off = mmio_read16(gpu.common_cfg, 30);
    mmio_write32(gpu.common_cfg, 32, (uint32_t)queue->desc_phys);
    mmio_write32(gpu.common_cfg, 36, (uint32_t)(queue->desc_phys >> 32));
    mmio_write32(gpu.common_cfg, 40, (uint32_t)queue->avail_phys);
    mmio_write32(gpu.common_cfg, 44, (uint32_t)(queue->avail_phys >> 32));
    mmio_write32(gpu.common_cfg, 48, (uint32_t)queue->used_phys);
    mmio_write32(gpu.common_cfg, 52, (uint32_t)(queue->used_phys >> 32));
    mmio_write16(gpu.common_cfg, 28, 1);
    return 0;
}
static int queue_setup_legacy(struct virtqueue *queue, uint16_t index, uint16_t wanted) {
    outw((uint16_t)(gpu.io_base + 0x0e), index);
    uint16_t maximum = inw((uint16_t)(gpu.io_base + 0x0c));
    uint16_t size = maximum;
    if (size < 4) return -ENODEV;
    if (size > 256) size = 256;
    (void)wanted;
    int result = queue_alloc_legacy(queue, index, size);
    if (result != 0) return result;
    outw((uint16_t)(gpu.io_base + 0x0e), index);
    if (size != maximum) outw((uint16_t)(gpu.io_base + 0x0c), size);
    outl((uint16_t)(gpu.io_base + 0x08), (uint32_t)(queue->desc_phys >> 12));
    return 0;
}
static int queue_setup(struct virtqueue *queue, uint16_t index, uint16_t wanted) {
    if (gpu.modern) return queue_setup_modern(queue, index, wanted);
    return queue_setup_legacy(queue, index, wanted);
}
static int gpu_submit_locked(struct virtqueue *queue, const void *request,
                             uint32_t request_len, void *response,
                             uint32_t response_len) {
    if (!gpu.present && gpu.broken) return -EIO;
    if (!queue->desc || queue->size < 2) return -ENODEV;
    memset(&queue->desc[0], 0, sizeof(queue->desc[0]));
    memset(&queue->desc[1], 0, sizeof(queue->desc[1]));
    queue->desc[0].addr = (uint64_t)request;
    queue->desc[0].len = request_len;
    if (response && response_len) {
        queue->desc[0].flags = VQ_DESC_NEXT;
        queue->desc[0].next = 1;
        queue->desc[1].addr = (uint64_t)response;
        queue->desc[1].len = response_len;
        queue->desc[1].flags = VQ_DESC_WRITE;
    }
    uint16_t avail_index = queue->avail->idx;
    queue->avail->ring[avail_index % queue->size] = 0;
    memory_barrier();
    queue->avail->idx = (uint16_t)(avail_index + 1);
    memory_barrier();
    gpu_notify_queue(queue);
    uint64_t deadline = tick_count + GPU_COMMAND_TIMEOUT_MS;
    for (uint64_t spin = 0; spin < 200000000ULL; spin++) {
        if (queue->used->idx != queue->last_used) {
            memory_barrier();
            struct vq_used_elem elem = queue->used->ring[queue->last_used % queue->size];
            queue->last_used = (uint16_t)(queue->last_used + 1);
            if (elem.id != 0) {
                gpu.broken = 1;
                kprintf("virtio-gpu: invalid completion id %u on queue %u\n",
                        elem.id, queue->index);
                return -EIO;
            }
            return 0;
        }
        if ((spin & 0x3fff) == 0 && tick_count > deadline) break;
        __asm__ volatile("pause" ::: "memory");
    }
    gpu.broken = 1;
    kprintf("virtio-gpu: command timeout on queue %u\n", queue->index);
    return -ETIMEDOUT;
}
static int gpu_response_error(uint32_t type) {
    if (type == VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY) return -ENOMEM;
    if (type == VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID) return -EINVAL;
    if (type == VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID) return -EINVAL;
    if (type == VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID) return -EINVAL;
    if (type == VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER) return -EINVAL;
    return -EIO;
}
static int gpu_command_locked(const void *request, uint32_t request_len,
                              void *response, uint32_t response_len,
                              uint32_t expected_type) {
    int result = gpu_submit_locked(&gpu.controlq, request, request_len, response,
                                   response_len);
    if (result != 0) return result;
    struct gpu_ctrl_hdr *hdr = response;
    if (!hdr || hdr->type != expected_type) {
        uint32_t type = hdr ? hdr->type : 0;
        kprintf("virtio-gpu: command failed with response 0x%x\n", type);
        return gpu_response_error(type);
    }
    return 0;
}
static int gpu_simple_command_locked(void *request, uint32_t request_len) {
    struct gpu_ctrl_hdr response;
    memset(&response, 0, sizeof(response));
    return gpu_command_locked(request, request_len, &response, sizeof(response),
                              VIRTIO_GPU_RESP_OK_NODATA);
}
static int gpu_refresh_display_locked(void) {
    struct gpu_ctrl_hdr request;
    struct gpu_display_info_resp response;
    memset(&request, 0, sizeof(request));
    memset(&response, 0, sizeof(response));
    request.type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;
    int result = gpu_command_locked(&request, sizeof(request), &response,
                                    sizeof(response),
                                    VIRTIO_GPU_RESP_OK_DISPLAY_INFO);
    if (result != 0) return result;
    memcpy(gpu.modes, response.modes, sizeof(gpu.modes));
    gpu.preferred_width = 0;
    gpu.preferred_height = 0;
    for (uint32_t i = 0; i < gpu.scanout_count && i < GPU_MAX_SCANOUTS; i++) {
        if (gpu.modes[i].enabled && gpu.modes[i].rect.width &&
            gpu.modes[i].rect.height) {
            gpu.preferred_width = gpu.modes[i].rect.width;
            gpu.preferred_height = gpu.modes[i].rect.height;
            break;
        }
    }
    if (!gpu.preferred_width) {
        for (uint32_t i = 0; i < gpu.scanout_count && i < GPU_MAX_SCANOUTS; i++) {
            if (gpu.modes[i].rect.width && gpu.modes[i].rect.height) {
                gpu.preferred_width = gpu.modes[i].rect.width;
                gpu.preferred_height = gpu.modes[i].rect.height;
                break;
            }
        }
    }
    uint32_t events = gpu_device_config_read32(0);
    if (events & VIRTIO_GPU_EVENT_DISPLAY)
        gpu_device_config_write32(4, VIRTIO_GPU_EVENT_DISPLAY);
    return 0;
}
static void gpu_maybe_refresh_display_locked(void) {
    if (!gpu.present || gpu.broken) return;
    uint32_t events = gpu_device_config_read32(0);
    if (events & VIRTIO_GPU_EVENT_DISPLAY) gpu_refresh_display_locked();
}
static struct gpu_session *gpu_session_for_file(struct file *f, int create) {
    if (f->private) return f->private;
    if (!create) return NULL;
    struct gpu_session *session = kmalloc(sizeof(*session));
    if (!session) return NULL;
    memset(session, 0, sizeof(*session));
    session->pid = current_task ? current_task->pid : 0;
    session->next_handle = 1;
    uint64_t flags = gpu_lock();
    session->next = gpu.sessions;
    gpu.sessions = session;
    gpu_unlock(flags);
    f->private = session;
    return session;
}
static struct gpu_buffer *gpu_find_buffer_locked(struct gpu_session *session,
                                                 uint32_t handle) {
    for (struct gpu_buffer *buffer = session->buffers; buffer; buffer = buffer->next) {
        if (buffer->handle == handle && !buffer->destroying) return buffer;
    }
    return NULL;
}
static int gpu_disable_scanout_locked(uint32_t scanout_id) {
    if (scanout_id >= GPU_MAX_SCANOUTS) return -EINVAL;
    if (!gpu.scanouts[scanout_id].resource_id) return 0;
    struct gpu_set_scanout_cmd request;
    memset(&request, 0, sizeof(request));
    request.hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
    request.scanout_id = scanout_id;
    request.resource_id = 0;
    int result = gpu_simple_command_locked(&request, sizeof(request));
    if (result == 0) {
        gpu.scanouts[scanout_id].session = NULL;
        gpu.scanouts[scanout_id].handle = 0;
        gpu.scanouts[scanout_id].resource_id = 0;
    }
    return result;
}
static int gpu_disable_cursor_locked(void) {
    if (!gpu.cursor_resource_id) return 0;
    struct gpu_update_cursor request;
    memset(&request, 0, sizeof(request));
    request.hdr.type = VIRTIO_GPU_CMD_UPDATE_CURSOR;
    request.pos.scanout_id = gpu.cursor_scanout_id;
    request.resource_id = 0;
    int result = gpu_submit_locked(&gpu.cursorq, &request, sizeof(request), NULL, 0);
    if (result == 0) {
        gpu.cursor_session = NULL;
        gpu.cursor_handle = 0;
        gpu.cursor_resource_id = 0;
    }
    return result;
}
static void gpu_free_buffer_pages(struct gpu_buffer *buffer) {
    if (buffer->pages) {
        for (uint64_t i = 0; i < buffer->page_count; i++) {
            if (buffer->pages[i]) pmm_free_page(buffer->pages[i]);
        }
        kfree(buffer->pages);
    }
    kfree(buffer);
}
static int gpu_destroy_buffer_hardware_locked(struct gpu_buffer *buffer) {
    int result = 0;
    for (uint32_t i = 0; i < GPU_MAX_SCANOUTS; i++) {
        if (gpu.scanouts[i].resource_id == buffer->resource_id)
            gpu_disable_scanout_locked(i);
    }
    if (gpu.cursor_resource_id == buffer->resource_id) gpu_disable_cursor_locked();
    if (gpu.present && !gpu.broken && buffer->resource_id) {
        struct gpu_resource_unref detach;
        memset(&detach, 0, sizeof(detach));
        detach.hdr.type = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
        detach.resource_id = buffer->resource_id;
        gpu_simple_command_locked(&detach, sizeof(detach));
        struct gpu_resource_unref unref;
        memset(&unref, 0, sizeof(unref));
        unref.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
        unref.resource_id = buffer->resource_id;
        result = gpu_simple_command_locked(&unref, sizeof(unref));
    }
    return result;
}
static void gpu_buffer_release_ref_locked(struct gpu_buffer *buffer) {
    if (buffer->refs > 0) buffer->refs--;
    if (buffer->destroying && buffer->refs == 0) {
        gpu_destroy_buffer_hardware_locked(buffer);
        gpu_free_buffer_pages(buffer);
    }
}
static int gpu_remove_buffer_locked(struct gpu_session *session,
                                    struct gpu_buffer *buffer) {
    struct gpu_buffer **link = &session->buffers;
    while (*link && *link != buffer) link = &(*link)->next;
    if (!*link) return -EINVAL;
    *link = buffer->next;
    buffer->next = NULL;
    buffer->destroying = 1;
    if (session->buffer_count) session->buffer_count--;
    if (session->total_bytes >= buffer->size) session->total_bytes -= buffer->size;
    else session->total_bytes = 0;
    if (buffer->refs == 0) {
        int result = gpu_destroy_buffer_hardware_locked(buffer);
        gpu_free_buffer_pages(buffer);
        return result;
    }
    return 0;
}
static void gpu_session_release(struct file *f) {
    struct gpu_session *session = f->private;
    if (!session) return;
    f->private = NULL;
    uint64_t flags = gpu_lock();
    session->closing = 1;
    if (gpu.master_session == session) {
        gpu.master_session = NULL;
        session->master = 0;
    }
    for (uint32_t i = 0; i < GPU_MAX_SCANOUTS; i++) {
        if (gpu.scanouts[i].session == session) gpu_disable_scanout_locked(i);
    }
    if (gpu.cursor_session == session) gpu_disable_cursor_locked();
    while (session->buffers) {
        struct gpu_buffer *buffer = session->buffers;
        gpu_remove_buffer_locked(session, buffer);
    }
    struct gpu_session **link = &gpu.sessions;
    while (*link && *link != session) link = &(*link)->next;
    if (*link) *link = session->next;
    gpu_unlock(flags);
    kfree(session);
}
static uint32_t gpu_virtio_format(uint32_t format) {
    if (format == GPU_FORMAT_ARGB8888) return VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM;
    return VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
}
static int gpu_create_buffer(struct gpu_session *session,
                             struct gpu_create_buffer *create) {
    if (!gpu.present) return -ENODEV;
    if (gpu.broken) return -EIO;
    if (create->width == 0 || create->height == 0 ||
        create->width > GPU_MAX_DIMENSION || create->height > GPU_MAX_DIMENSION)
        return -EINVAL;
    if (create->format != GPU_FORMAT_XRGB8888 &&
        create->format != GPU_FORMAT_ARGB8888)
        return -EINVAL;
    if (create->flags & ~(GPU_BUFFER_SCANOUT | GPU_BUFFER_CURSOR)) return -EINVAL;
    if ((create->flags & GPU_BUFFER_CURSOR) &&
        (create->width != 64 || create->height != 64))
        return -EINVAL;
    uint64_t pitch = (uint64_t)create->width * 4ULL;
    uint64_t size = pitch * create->height;
    if (size == 0 || size > GPU_MAX_BUFFER_BYTES) return -EINVAL;
    uint64_t page_count = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    struct gpu_buffer *buffer = kmalloc(sizeof(*buffer));
    if (!buffer) return -ENOMEM;
    memset(buffer, 0, sizeof(*buffer));
    buffer->pages = kmalloc(page_count * sizeof(uint64_t));
    if (!buffer->pages) {
        kfree(buffer);
        return -ENOMEM;
    }
    memset(buffer->pages, 0, page_count * sizeof(uint64_t));
    buffer->width = create->width;
    buffer->height = create->height;
    buffer->format = create->format;
    buffer->flags = create->flags;
    buffer->pitch = (uint32_t)pitch;
    buffer->size = size;
    buffer->page_count = page_count;
    for (uint64_t i = 0; i < page_count; i++) {
        buffer->pages[i] = pmm_alloc_page();
        if (!buffer->pages[i]) {
            gpu_free_buffer_pages(buffer);
            return -ENOMEM;
        }
    }
    uint64_t flags = gpu_lock();
    if (session->closing || session->buffer_count >= GPU_MAX_BUFFERS_PER_SESSION ||
        session->total_bytes + size > GPU_MAX_SESSION_BYTES) {
        gpu_unlock(flags);
        gpu_free_buffer_pages(buffer);
        return session->closing ? -EINVAL : -ENOMEM;
    }
    buffer->handle = session->next_handle++;
    if (session->next_handle == 0) session->next_handle = 1;
    buffer->resource_id = gpu.next_resource_id++;
    if (gpu.next_resource_id == 0) gpu.next_resource_id = 1;
    struct gpu_resource_create_2d request;
    memset(&request, 0, sizeof(request));
    request.hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    request.resource_id = buffer->resource_id;
    request.format = gpu_virtio_format(create->format);
    request.width = create->width;
    request.height = create->height;
    int result = gpu_simple_command_locked(&request, sizeof(request));
    if (result != 0) {
        gpu_unlock(flags);
        gpu_free_buffer_pages(buffer);
        return result;
    }
    uint32_t entries = 0;
    for (uint64_t i = 0; i < page_count; i++) {
        if (i == 0 || buffer->pages[i] != buffer->pages[i - 1] + PAGE_SIZE) entries++;
    }
    size_t attach_len = sizeof(struct gpu_resource_attach_backing) +
                        sizeof(struct gpu_mem_entry) * entries;
    struct gpu_resource_attach_backing *attach = kmalloc(attach_len);
    if (!attach) {
        struct gpu_resource_unref unref;
        memset(&unref, 0, sizeof(unref));
        unref.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
        unref.resource_id = buffer->resource_id;
        gpu_simple_command_locked(&unref, sizeof(unref));
        gpu_unlock(flags);
        gpu_free_buffer_pages(buffer);
        return -ENOMEM;
    }
    memset(attach, 0, attach_len);
    attach->hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    attach->resource_id = buffer->resource_id;
    attach->nr_entries = entries;
    uint32_t entry = 0;
    for (uint64_t i = 0; i < page_count;) {
        uint64_t start = buffer->pages[i];
        uint64_t length = PAGE_SIZE;
        i++;
        while (i < page_count && buffer->pages[i] == start + length) {
            length += PAGE_SIZE;
            i++;
        }
        attach->entries[entry].addr = start;
        attach->entries[entry].length = (uint32_t)length;
        entry++;
    }
    result = gpu_simple_command_locked(attach, (uint32_t)attach_len);
    kfree(attach);
    if (result != 0) {
        struct gpu_resource_unref unref;
        memset(&unref, 0, sizeof(unref));
        unref.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
        unref.resource_id = buffer->resource_id;
        gpu_simple_command_locked(&unref, sizeof(unref));
        gpu_unlock(flags);
        gpu_free_buffer_pages(buffer);
        return result;
    }
    buffer->next = session->buffers;
    session->buffers = buffer;
    session->buffer_count++;
    session->total_bytes += size;
    create->handle = buffer->handle;
    create->pitch = buffer->pitch;
    create->size = buffer->size;
    gpu_unlock(flags);
    return 0;
}
static int gpu_buffer_copy(struct gpu_session *session, struct gpu_buffer_io *io,
                           int write_to_buffer) {
    if (!gpu.present) return -ENODEV;
    if (io->width == 0 || io->height == 0) return 0;
    if (io->pitch < io->width * 4U || io->pitch > 16U * 1024U * 1024U)
        return -EINVAL;
    if (!io->pixels) return -EFAULT;
    for (uint32_t row = 0; row < io->height; row++) {
        const uint8_t *user_row = (const uint8_t *)io->pixels + (uint64_t)row * io->pitch;
        if (!user_ptr_valid(user_row, (size_t)io->width * 4, !write_to_buffer))
            return -EFAULT;
    }
    uint64_t flags = gpu_lock();
    struct gpu_buffer *buffer = gpu_find_buffer_locked(session, io->handle);
    if (!buffer) {
        gpu_unlock(flags);
        return -EINVAL;
    }
    if ((uint64_t)io->x + io->width > buffer->width ||
        (uint64_t)io->y + io->height > buffer->height) {
        gpu_unlock(flags);
        return -EINVAL;
    }
    buffer->refs++;
    gpu_unlock(flags);
    int result = 0;
    size_t row_bytes = (size_t)io->width * 4;
    for (uint32_t row = 0; row < io->height && result == 0; row++) {
        uint64_t offset = (uint64_t)(io->y + row) * buffer->pitch + (uint64_t)io->x * 4;
        uint8_t *user_row = (uint8_t *)io->pixels + (uint64_t)row * io->pitch;
        size_t done = 0;
        while (done < row_bytes) {
            uint64_t page_index = (offset + done) / PAGE_SIZE;
            uint64_t page_offset = (offset + done) % PAGE_SIZE;
            size_t chunk = (size_t)(PAGE_SIZE - page_offset);
            if (chunk > row_bytes - done) chunk = row_bytes - done;
            void *kernel_ptr = (void *)(buffer->pages[page_index] + page_offset);
            if (write_to_buffer) {
                if (copy_from_user(kernel_ptr, user_row + done, chunk) != 0)
                    result = -EFAULT;
            } else {
                if (copy_to_user(user_row + done, kernel_ptr, chunk) != 0)
                    result = -EFAULT;
            }
            if (result != 0) break;
            done += chunk;
        }
    }
    flags = gpu_lock();
    gpu_buffer_release_ref_locked(buffer);
    gpu_unlock(flags);
    return result;
}
static int gpu_require_master_locked(struct gpu_session *session) {
    if (!gpu.present) return -ENODEV;
    if (gpu.broken) return -EIO;
    if (!session->master || gpu.master_session != session) return -EPERM;
    return 0;
}
static int gpu_validate_scanout_rect_locked(uint32_t scanout_id,
                                            struct gpu_buffer *buffer,
                                            uint32_t x, uint32_t y,
                                            uint32_t width, uint32_t height) {
    if (scanout_id >= gpu.scanout_count || scanout_id >= GPU_MAX_SCANOUTS)
        return -EINVAL;
    if (!gpu.modes[scanout_id].enabled || !gpu.modes[scanout_id].rect.width ||
        !gpu.modes[scanout_id].rect.height)
        return -ENODEV;
    if (width == 0 || height == 0) return -EINVAL;
    if ((uint64_t)x + width > buffer->width ||
        (uint64_t)y + height > buffer->height)
        return -EINVAL;
    if (width > gpu.modes[scanout_id].rect.width ||
        height > gpu.modes[scanout_id].rect.height)
        return -EINVAL;
    return 0;
}
static int gpu_transfer_locked(struct gpu_buffer *buffer, uint32_t x, uint32_t y,
                               uint32_t width, uint32_t height,
                               uint64_t fence_id) {
    struct gpu_transfer_to_host_2d request;
    memset(&request, 0, sizeof(request));
    request.hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    if (fence_id) {
        request.hdr.flags = VIRTIO_GPU_FLAG_FENCE;
        request.hdr.fence_id = fence_id;
    }
    request.rect.x = x;
    request.rect.y = y;
    request.rect.width = width;
    request.rect.height = height;
    request.offset = (uint64_t)y * buffer->pitch + (uint64_t)x * 4;
    request.resource_id = buffer->resource_id;
    return gpu_simple_command_locked(&request, sizeof(request));
}
static int gpu_flush_locked(struct gpu_buffer *buffer, uint32_t x, uint32_t y,
                            uint32_t width, uint32_t height) {
    struct gpu_resource_flush request;
    memset(&request, 0, sizeof(request));
    request.hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    request.rect.x = x;
    request.rect.y = y;
    request.rect.width = width;
    request.rect.height = height;
    request.resource_id = buffer->resource_id;
    return gpu_simple_command_locked(&request, sizeof(request));
}
static int gpu_set_scanout_locked(struct gpu_session *session,
                                  struct gpu_set_scanout *set) {
    int result = gpu_require_master_locked(session);
    if (result != 0) return result;
    if (set->scanout_id >= gpu.scanout_count || set->scanout_id >= GPU_MAX_SCANOUTS)
        return -EINVAL;
    if (set->handle == 0) return gpu_disable_scanout_locked(set->scanout_id);
    struct gpu_buffer *buffer = gpu_find_buffer_locked(session, set->handle);
    if (!buffer) return -EINVAL;
    uint32_t width = set->width ? set->width : buffer->width;
    uint32_t height = set->height ? set->height : buffer->height;
    result = gpu_validate_scanout_rect_locked(set->scanout_id, buffer, set->x, set->y,
                                              width, height);
    if (result != 0) return result;
    result = gpu_transfer_locked(buffer, set->x, set->y, width, height, 0);
    if (result != 0) return result;
    struct gpu_set_scanout_cmd request;
    memset(&request, 0, sizeof(request));
    request.hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
    request.rect.x = set->x;
    request.rect.y = set->y;
    request.rect.width = width;
    request.rect.height = height;
    request.scanout_id = set->scanout_id;
    request.resource_id = buffer->resource_id;
    result = gpu_simple_command_locked(&request, sizeof(request));
    if (result != 0) return result;
    result = gpu_flush_locked(buffer, set->x, set->y, width, height);
    if (result != 0) return result;
    gpu.scanouts[set->scanout_id].session = session;
    gpu.scanouts[set->scanout_id].handle = buffer->handle;
    gpu.scanouts[set->scanout_id].resource_id = buffer->resource_id;
    return 0;
}
static int gpu_page_flip_locked(struct gpu_session *session,
                                struct gpu_page_flip *flip) {
    int result = gpu_require_master_locked(session);
    if (result != 0) return result;
    if (flip->flags & ~GPU_PAGE_FLIP_WAIT) return -EINVAL;
    struct gpu_buffer *buffer = gpu_find_buffer_locked(session, flip->handle);
    if (!buffer) return -EINVAL;
    uint32_t width = flip->width ? flip->width : buffer->width;
    uint32_t height = flip->height ? flip->height : buffer->height;
    result = gpu_validate_scanout_rect_locked(flip->scanout_id, buffer, flip->x,
                                              flip->y, width, height);
    if (result != 0) return result;
    uint64_t fence = gpu.next_fence++;
    if (gpu.next_fence == 0) gpu.next_fence = 1;
    result = gpu_transfer_locked(buffer, flip->x, flip->y, width, height, fence);
    if (result != 0) return result;
    if (gpu.scanouts[flip->scanout_id].resource_id != buffer->resource_id) {
        struct gpu_set_scanout_cmd request;
        memset(&request, 0, sizeof(request));
        request.hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
        request.rect.x = 0;
        request.rect.y = 0;
        request.rect.width = buffer->width;
        request.rect.height = buffer->height;
        request.scanout_id = flip->scanout_id;
        request.resource_id = buffer->resource_id;
        result = gpu_simple_command_locked(&request, sizeof(request));
        if (result != 0) return result;
        gpu.scanouts[flip->scanout_id].session = session;
        gpu.scanouts[flip->scanout_id].handle = buffer->handle;
        gpu.scanouts[flip->scanout_id].resource_id = buffer->resource_id;
    }
    result = gpu_flush_locked(buffer, flip->x, flip->y, width, height);
    if (result != 0) return result;
    gpu.completed_fence = fence;
    flip->fence = fence;
    return 0;
}
static int gpu_set_cursor_locked(struct gpu_session *session,
                                 struct gpu_set_cursor *cursor) {
    int result = gpu_require_master_locked(session);
    if (result != 0) return result;
    if (cursor->scanout_id >= gpu.scanout_count ||
        cursor->scanout_id >= GPU_MAX_SCANOUTS)
        return -EINVAL;
    if (!cursor->enabled || cursor->handle == 0) return gpu_disable_cursor_locked();
    if (cursor->hot_x >= 64 || cursor->hot_y >= 64) return -EINVAL;
    struct gpu_buffer *buffer = gpu_find_buffer_locked(session, cursor->handle);
    if (!buffer) return -EINVAL;
    if (buffer->width != 64 || buffer->height != 64) return -EINVAL;
    result = gpu_transfer_locked(buffer, 0, 0, 64, 64, 0);
    if (result != 0) return result;
    struct gpu_update_cursor request;
    memset(&request, 0, sizeof(request));
    request.hdr.type = VIRTIO_GPU_CMD_UPDATE_CURSOR;
    request.pos.scanout_id = cursor->scanout_id;
    request.pos.x = cursor->x < 0 ? 0 : (uint32_t)cursor->x;
    request.pos.y = cursor->y < 0 ? 0 : (uint32_t)cursor->y;
    request.resource_id = buffer->resource_id;
    request.hot_x = cursor->hot_x;
    request.hot_y = cursor->hot_y;
    result = gpu_submit_locked(&gpu.cursorq, &request, sizeof(request), NULL, 0);
    if (result != 0) return result;
    gpu.cursor_session = session;
    gpu.cursor_handle = buffer->handle;
    gpu.cursor_resource_id = buffer->resource_id;
    gpu.cursor_scanout_id = cursor->scanout_id;
    return 0;
}
static int gpu_move_cursor_locked(struct gpu_session *session,
                                  struct gpu_move_cursor *move) {
    int result = gpu_require_master_locked(session);
    if (result != 0) return result;
    if (!gpu.cursor_resource_id || gpu.cursor_session != session) return -EINVAL;
    if (move->scanout_id >= gpu.scanout_count ||
        move->scanout_id >= GPU_MAX_SCANOUTS)
        return -EINVAL;
    struct gpu_update_cursor request;
    memset(&request, 0, sizeof(request));
    request.hdr.type = VIRTIO_GPU_CMD_MOVE_CURSOR;
    request.pos.scanout_id = move->scanout_id;
    request.pos.x = move->x < 0 ? 0 : (uint32_t)move->x;
    request.pos.y = move->y < 0 ? 0 : (uint32_t)move->y;
    request.resource_id = gpu.cursor_resource_id;
    int submit_result = gpu_submit_locked(&gpu.cursorq, &request, sizeof(request),
                                          NULL, 0);
    if (submit_result == 0) gpu.cursor_scanout_id = move->scanout_id;
    return submit_result;
}
int virtio_gpu_present(void) {
    return gpu.present && !gpu.broken;
}
int gpu_ioctl(struct file *f, uint64_t request, void *arg) {
    if (!f) return -EBADF;
    if (request < GPU_IOC_GET_INFO || request > GPU_IOC_MOVE_CURSOR) return -EINVAL;
    if (request == GPU_IOC_GET_INFO) {
        struct gpu_info info;
        memset(&info, 0, sizeof(info));
        info.version_major = 1;
        info.version_minor = 0;
        info.cursor_width = 64;
        info.cursor_height = 64;
        info.max_width = GPU_MAX_DIMENSION;
        info.max_height = GPU_MAX_DIMENSION;
        strcpy(info.name, gpu.present ? "virtio-gpu" : "none");
        if (gpu.present) {
            uint64_t flags = gpu_lock();
            gpu_maybe_refresh_display_locked();
            info.present = gpu.broken ? 0 : 1;
            info.scanout_count = gpu.scanout_count;
            info.preferred_width = gpu.preferred_width;
            info.preferred_height = gpu.preferred_height;
            info.features = GPU_FEATURE_SCANOUT | GPU_FEATURE_PAGE_FLIP |
                            GPU_FEATURE_HARDWARE_CURSOR | GPU_FEATURE_DUMB_BUFFER |
                            GPU_FEATURE_BUFFER_WRITE | GPU_FEATURE_BUFFER_READ |
                            GPU_FEATURE_FENCE;
            gpu_unlock(flags);
        }
        return copy_to_user(arg, &info, sizeof(info)) == 0 ? 0 : -EFAULT;
    }
    struct gpu_session *session = gpu_session_for_file(f, 1);
    if (!session) return -ENOMEM;
    f->release = gpu_session_release;
    if (request == GPU_IOC_GET_SCANOUT) {
        struct gpu_scanout scanout;
        if (copy_from_user(&scanout, arg, sizeof(scanout)) != 0) return -EFAULT;
        if (!gpu.present) return -ENODEV;
        uint64_t flags = gpu_lock();
        gpu_maybe_refresh_display_locked();
        if (scanout.scanout_id >= gpu.scanout_count ||
            scanout.scanout_id >= GPU_MAX_SCANOUTS) {
            gpu_unlock(flags);
            return -EINVAL;
        }
        struct gpu_display_mode mode = gpu.modes[scanout.scanout_id];
        scanout.enabled = mode.enabled;
        scanout.x = mode.rect.x;
        scanout.y = mode.rect.y;
        scanout.width = mode.rect.width;
        scanout.height = mode.rect.height;
        scanout.current_handle =
            gpu.scanouts[scanout.scanout_id].session == session
                ? gpu.scanouts[scanout.scanout_id].handle
                : 0;
        scanout.reserved = 0;
        gpu_unlock(flags);
        return copy_to_user(arg, &scanout, sizeof(scanout)) == 0 ? 0 : -EFAULT;
    }
    if (request == GPU_IOC_SET_MASTER) {
        if (!gpu.present) return -ENODEV;
        if (gpu.broken) return -EIO;
        uint64_t flags = gpu_lock();
        int result = 0;
        if (gpu.master_session && gpu.master_session != session) result = -EBUSY;
        else {
            gpu.master_session = session;
            session->master = 1;
            session->pid = current_task ? current_task->pid : session->pid;
        }
        gpu_unlock(flags);
        return result;
    }
    if (request == GPU_IOC_DROP_MASTER) {
        uint64_t flags = gpu_lock();
        int result = 0;
        if (gpu.master_session != session) result = -EPERM;
        else {
            gpu.master_session = NULL;
            session->master = 0;
        }
        gpu_unlock(flags);
        return result;
    }
    if (request == GPU_IOC_CREATE_BUFFER) {
        struct gpu_create_buffer create;
        if (copy_from_user(&create, arg, sizeof(create)) != 0) return -EFAULT;
        int result = gpu_create_buffer(session, &create);
        if (result != 0) return result;
        return copy_to_user(arg, &create, sizeof(create)) == 0 ? 0 : -EFAULT;
    }
    if (request == GPU_IOC_DESTROY_BUFFER) {
        struct gpu_destroy_buffer destroy;
        if (copy_from_user(&destroy, arg, sizeof(destroy)) != 0) return -EFAULT;
        uint64_t flags = gpu_lock();
        struct gpu_buffer *buffer = gpu_find_buffer_locked(session, destroy.handle);
        int result = buffer ? gpu_remove_buffer_locked(session, buffer) : -EINVAL;
        gpu_unlock(flags);
        return result;
    }
    if (request == GPU_IOC_WRITE_BUFFER || request == GPU_IOC_READ_BUFFER) {
        struct gpu_buffer_io io;
        if (copy_from_user(&io, arg, sizeof(io)) != 0) return -EFAULT;
        return gpu_buffer_copy(session, &io, request == GPU_IOC_WRITE_BUFFER);
    }
    if (request == GPU_IOC_SET_SCANOUT) {
        struct gpu_set_scanout set;
        if (copy_from_user(&set, arg, sizeof(set)) != 0) return -EFAULT;
        uint64_t flags = gpu_lock();
        gpu_maybe_refresh_display_locked();
        int result = gpu_set_scanout_locked(session, &set);
        gpu_unlock(flags);
        return result;
    }
    if (request == GPU_IOC_PAGE_FLIP) {
        struct gpu_page_flip flip;
        if (copy_from_user(&flip, arg, sizeof(flip)) != 0) return -EFAULT;
        uint64_t flags = gpu_lock();
        gpu_maybe_refresh_display_locked();
        int result = gpu_page_flip_locked(session, &flip);
        gpu_unlock(flags);
        if (result != 0) return result;
        return copy_to_user(arg, &flip, sizeof(flip)) == 0 ? 0 : -EFAULT;
    }
    if (request == GPU_IOC_WAIT_FENCE) {
        struct gpu_wait_fence wait;
        if (copy_from_user(&wait, arg, sizeof(wait)) != 0) return -EFAULT;
        if (wait.fence == 0) return 0;
        uint32_t timeout = wait.timeout_ms > 10000 ? 10000 : wait.timeout_ms;
        uint64_t deadline = tick_count + timeout;
        for (;;) {
            uint64_t flags = gpu_lock();
            uint64_t completed = gpu.completed_fence;
            uint64_t next = gpu.next_fence;
            gpu_unlock(flags);
            if (wait.fence <= completed) return 0;
            if (wait.fence >= next) return -EINVAL;
            if (tick_count >= deadline) return -ETIMEDOUT;
            schedule();
        }
    }
    if (request == GPU_IOC_SET_CURSOR) {
        struct gpu_set_cursor cursor;
        if (copy_from_user(&cursor, arg, sizeof(cursor)) != 0) return -EFAULT;
        uint64_t flags = gpu_lock();
        int result = gpu_set_cursor_locked(session, &cursor);
        gpu_unlock(flags);
        return result;
    }
    if (request == GPU_IOC_MOVE_CURSOR) {
        struct gpu_move_cursor move;
        if (copy_from_user(&move, arg, sizeof(move)) != 0) return -EFAULT;
        uint64_t flags = gpu_lock();
        int result = gpu_move_cursor_locked(session, &move);
        gpu_unlock(flags);
        return result;
    }
    return -EINVAL;
}
void gpu_format_proc(char *buf, size_t size) {
    if (!gpu.present) {
        ksnprintf(buf, size,
                  "present: 0\nname: none\nfallback: framebuffer\n");
        return;
    }
    uint64_t flags = gpu_lock();
    int sessions = 0;
    int buffers = 0;
    for (struct gpu_session *session = gpu.sessions; session; session = session->next) {
        sessions++;
        buffers += (int)session->buffer_count;
    }
    ksnprintf(buf, size,
              "present: %d\nname: virtio-gpu\ntransport: %s\npci: %02x:%02x.%u\n"
              "device_id: %04x\nirq: %u\nirq_count: %lu\nscanouts: %u\n"
              "preferred: %ux%u\nfeatures_offered: %lx\n"
              "features_negotiated: %lx\nvirgl: off\nmaster_pid: %d\n"
              "sessions: %d\nbuffers: %d\ncompleted_fence: %lu\nbroken: %d\n",
              gpu.broken ? 0 : 1, gpu.modern ? "modern" : "legacy", gpu.bus,
              gpu.slot, gpu.func, gpu.device_id, gpu.irq, gpu.irq_count,
              gpu.scanout_count, gpu.preferred_width, gpu.preferred_height,
              gpu.features_offered, gpu.features_negotiated,
              gpu.master_session ? gpu.master_session->pid : 0, sessions, buffers,
              gpu.completed_fence, gpu.broken);
    gpu_unlock(flags);
}
static int gpu_parse_modern_caps(void) {
    uint16_t status = pci_read16(gpu.bus, gpu.slot, gpu.func, 0x06);
    if (!(status & 0x10)) return -ENODEV;
    uint8_t cap = pci_read8(gpu.bus, gpu.slot, gpu.func, 0x34) & 0xfc;
    int guard = 0;
    while (cap && guard++ < 64) {
        uint8_t id = pci_read8(gpu.bus, gpu.slot, gpu.func, cap);
        uint8_t next = pci_read8(gpu.bus, gpu.slot, gpu.func, (uint8_t)(cap + 1)) & 0xfc;
        if (id == VIRTIO_PCI_CAP_VENDOR) {
            uint8_t length = pci_read8(gpu.bus, gpu.slot, gpu.func, (uint8_t)(cap + 2));
            uint8_t type = pci_read8(gpu.bus, gpu.slot, gpu.func, (uint8_t)(cap + 3));
            uint8_t bar = pci_read8(gpu.bus, gpu.slot, gpu.func, (uint8_t)(cap + 4));
            uint32_t offset = pci_read32(gpu.bus, gpu.slot, gpu.func, (uint8_t)(cap + 8));
            uint32_t cap_length =
                pci_read32(gpu.bus, gpu.slot, gpu.func, (uint8_t)(cap + 12));
            if (length >= 16 && bar < 6 && cap_length > 0) {
                int is_io = 0;
                uint64_t address = pci_bar_address(gpu.bus, gpu.slot, gpu.func, bar,
                                                   &is_io);
                if (!is_io && address && address + offset + cap_length < 0x100000000ULL) {
                    volatile uint8_t *base =
                        (volatile uint8_t *)(address + offset);
                    if (type == VIRTIO_PCI_CAP_COMMON) gpu.common_cfg = base;
                    else if (type == VIRTIO_PCI_CAP_NOTIFY) {
                        gpu.notify_cfg = base;
                        if (length >= 20)
                            gpu.notify_multiplier =
                                pci_read32(gpu.bus, gpu.slot, gpu.func,
                                           (uint8_t)(cap + 16));
                    } else if (type == VIRTIO_PCI_CAP_ISR) gpu.isr_cfg = base;
                    else if (type == VIRTIO_PCI_CAP_DEVICE) gpu.device_cfg = base;
                }
            }
        }
        cap = next;
    }
    if (!gpu.common_cfg || !gpu.notify_cfg || !gpu.isr_cfg || !gpu.device_cfg)
        return -ENODEV;
    return 0;
}
static int gpu_has_msix_cap(void) {
    uint16_t status = pci_read16(gpu.bus, gpu.slot, gpu.func, 0x06);
    if (!(status & 0x10)) return 0;
    uint8_t cap = pci_read8(gpu.bus, gpu.slot, gpu.func, 0x34) & 0xfc;
    int guard = 0;
    while (cap && guard++ < 64) {
        uint8_t id = pci_read8(gpu.bus, gpu.slot, gpu.func, cap);
        if (id == VIRTIO_PCI_CAP_MSIX) return 1;
        cap = pci_read8(gpu.bus, gpu.slot, gpu.func, (uint8_t)(cap + 1)) & 0xfc;
    }
    return 0;
}
static int gpu_negotiate_features(void) {
    if (gpu.modern) {
        mmio_write32(gpu.common_cfg, 0, 0);
        uint64_t low = mmio_read32(gpu.common_cfg, 4);
        mmio_write32(gpu.common_cfg, 0, 1);
        uint64_t high = mmio_read32(gpu.common_cfg, 4);
        gpu.features_offered = low | (high << 32);
        if (!(gpu.features_offered & (1ULL << VIRTIO_F_VERSION_1))) return -ENODEV;
        gpu.features_negotiated = 1ULL << VIRTIO_F_VERSION_1;
        mmio_write32(gpu.common_cfg, 8, 0);
        mmio_write32(gpu.common_cfg, 12, 0);
        mmio_write32(gpu.common_cfg, 8, 1);
        mmio_write32(gpu.common_cfg, 12, 1U << (VIRTIO_F_VERSION_1 - 32));
        gpu_set_status(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                       VIRTIO_STATUS_FEATURES_OK);
        if (!(gpu_get_status() & VIRTIO_STATUS_FEATURES_OK)) return -ENODEV;
        return 0;
    }
    gpu.features_offered = inl((uint16_t)(gpu.io_base + 0x00));
    gpu.features_negotiated = 0;
    outl((uint16_t)(gpu.io_base + 0x04), 0);
    return 0;
}
static void gpu_fail_init(const char *reason, int result) {
    kprintf("virtio-gpu: %s (%d), using framebuffer fallback\n", reason, result);
    if (gpu.common_cfg || gpu.io_base) gpu_set_status(VIRTIO_STATUS_FAILED);
    queue_free(&gpu.controlq);
    queue_free(&gpu.cursorq);
    gpu.present = 0;
    gpu.broken = 0;
}
void virtio_gpu_init(void) {
    memset(&gpu, 0, sizeof(gpu));
    gpu.next_resource_id = 1;
    gpu.next_fence = 1;
    int found = 0;
    for (int bus = 0; bus < 256 && !found; bus++) {
        for (int slot = 0; slot < 32 && !found; slot++) {
            for (int func = 0; func < 8; func++) {
                uint32_t id = pci_read32((uint8_t)bus, (uint8_t)slot, (uint8_t)func, 0);
                uint16_t vendor = (uint16_t)id;
                uint16_t device = (uint16_t)(id >> 16);
                if (vendor != VIRTIO_PCI_VENDOR) continue;
                uint16_t subsystem =
                    pci_read16((uint8_t)bus, (uint8_t)slot, (uint8_t)func, 0x2e);
                int modern = device == 0x1040 + VIRTIO_GPU_DEVICE_ID;
                int transitional = device >= 0x1000 && device <= 0x103f &&
                                   subsystem == VIRTIO_GPU_DEVICE_ID;
                if (!modern && !transitional) continue;
                gpu.bus = (uint8_t)bus;
                gpu.slot = (uint8_t)slot;
                gpu.func = (uint8_t)func;
                gpu.device_id = device;
                gpu.modern = modern;
                gpu.irq = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)func, 0x3c);
                found = 1;
                break;
            }
        }
    }
    if (!found) {
        kprintf("virtio-gpu: no device found, using framebuffer fallback\n");
        return;
    }
    uint32_t command = pci_read32(gpu.bus, gpu.slot, gpu.func, 4);
    pci_write32(gpu.bus, gpu.slot, gpu.func, 4, (command | 0x07U) & ~0x400U);
    if (gpu.modern) {
        int result = gpu_parse_modern_caps();
        if (result != 0) {
            gpu_fail_init("modern capabilities unavailable", result);
            return;
        }
    } else {
        int is_io = 0;
        uint64_t address = pci_bar_address(gpu.bus, gpu.slot, gpu.func, 0, &is_io);
        if (!is_io || !address || address > 0xffff) {
            gpu_fail_init("legacy I/O BAR unavailable", -ENODEV);
            return;
        }
        gpu.io_base = (uint16_t)address;
        gpu.legacy_config_offset = gpu_has_msix_cap() ? 0x18 : 0x14;
    }
    int result = gpu_reset();
    if (result != 0) {
        gpu_fail_init("reset timed out", result);
        return;
    }
    gpu_set_status(VIRTIO_STATUS_ACKNOWLEDGE);
    gpu_set_status(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);
    result = gpu_negotiate_features();
    if (result != 0) {
        gpu_fail_init("feature negotiation failed", result);
        return;
    }
    result = queue_setup(&gpu.controlq, 0, 64);
    if (result == 0) result = queue_setup(&gpu.cursorq, 1, 32);
    if (result != 0) {
        gpu_fail_init("virtqueue setup failed", result);
        return;
    }
    uint8_t status = gpu_get_status();
    gpu_set_status((uint8_t)(status | VIRTIO_STATUS_DRIVER_OK));
    gpu.scanout_count = gpu_device_config_read32(8);
    if (gpu.scanout_count == 0 || gpu.scanout_count > GPU_MAX_SCANOUTS)
        gpu.scanout_count = 1;
    gpu.present = 1;
    uint64_t flags = gpu_lock();
    result = gpu_refresh_display_locked();
    gpu_unlock(flags);
    if (result != 0) {
        gpu_fail_init("display info failed", result);
        return;
    }
    if (gpu.irq < 16) pic_unmask(gpu.irq);
    kprintf("virtio-gpu: %s device %04x at %02x:%02x.%u irq=%u scanouts=%u "
            "preferred=%ux%u controlq=%u cursorq=%u virgl=off\n",
            gpu.modern ? "modern" : "legacy", gpu.device_id, gpu.bus, gpu.slot,
            gpu.func, gpu.irq, gpu.scanout_count, gpu.preferred_width,
            gpu.preferred_height, gpu.controlq.size, gpu.cursorq.size);
}
