#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define NVME_REG_CAP 0x00
#define NVME_REG_VS 0x08
#define NVME_REG_INTMS 0x0c
#define NVME_REG_CC 0x14
#define NVME_REG_CSTS 0x1c
#define NVME_REG_AQA 0x24
#define NVME_REG_ASQ 0x28
#define NVME_REG_ACQ 0x30
#define NVME_CC_EN 0x00000001U
#define NVME_QUEUE_ENTRIES 32

struct nvme_queue {
    uint8_t *sq;
    uint8_t *cq;
    uint64_t sq_phys;
    uint64_t cq_phys;
    uint32_t entries;
    uint32_t sq_tail;
    uint32_t cq_head;
    uint32_t phase;
    uint16_t next_cid;
    uint32_t sq_doorbell;
    uint32_t cq_doorbell;
};

static volatile uint8_t *regs;
static uint32_t doorbell_stride;
static uint32_t page_size;
static struct nvme_queue admin_queue;
static struct nvme_queue io_queue;
static uint8_t *data_buffer;
static uint64_t data_phys;
static uint64_t namespace_sectors;
static uint32_t sector_size;
static int volatile_write_cache;
static int device_broken;

static void barrier(void) {
    __asm__ volatile("" ::: "memory");
}
static uint32_t reg_read32(uint32_t offset) {
    return *(volatile uint32_t *)(regs + offset);
}
static void reg_write32(uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(regs + offset) = value;
}
static uint64_t reg_read64(uint32_t offset) {
    uint32_t low = reg_read32(offset);
    uint32_t high = reg_read32(offset + 4);
    return low | ((uint64_t)high << 32);
}
static void reg_write64(uint32_t offset, uint64_t value) {
    reg_write32(offset, (uint32_t)value);
    reg_write32(offset + 4, (uint32_t)(value >> 32));
}
static int wait_csts(uint32_t mask, uint32_t wanted, int timeout_ms) {
    for (int waited = 0; waited <= timeout_ms; waited++) {
        uint32_t csts = reg_read32(NVME_REG_CSTS);
        if (csts & 0x2U) return -EIO;
        if ((csts & mask) == wanted) return 0;
        if (waited < timeout_ms) usleep(1000);
    }
    return -ETIMEDOUT;
}
static int queue_alloc(struct nvme_queue *queue, uint32_t qid) {
    memset(queue, 0, sizeof(*queue));
    queue->entries = NVME_QUEUE_ENTRIES;
    queue->phase = 1;
    queue->next_cid = 1;
    queue->sq = jmod_dma_alloc(queue->entries * 64, &queue->sq_phys);
    if (!queue->sq) return -ENOMEM;
    queue->cq = jmod_dma_alloc(queue->entries * 16, &queue->cq_phys);
    if (!queue->cq) return -ENOMEM;
    memset(queue->sq, 0, queue->entries * 64);
    memset(queue->cq, 0, queue->entries * 16);
    queue->sq_doorbell = 0x1000 + (2 * qid) * doorbell_stride;
    queue->cq_doorbell = 0x1000 + (2 * qid + 1) * doorbell_stride;
    return 0;
}
static int queue_submit(struct nvme_queue *queue, uint32_t *command, uint32_t *result) {
    if (device_broken) return -EIO;
    uint16_t cid = queue->next_cid++;
    if (queue->next_cid == 0) queue->next_cid = 1;
    uint32_t *slot = (uint32_t *)(queue->sq + queue->sq_tail * 64);
    memcpy(slot, command, 64);
    slot[0] = (slot[0] & 0xffffU) | ((uint32_t)cid << 16);
    barrier();
    queue->sq_tail = (queue->sq_tail + 1) % queue->entries;
    reg_write32(queue->sq_doorbell, queue->sq_tail);
    volatile uint32_t *completion = NULL;
    for (int spin = 0; spin < 200000; spin++) {
        completion = (volatile uint32_t *)(queue->cq + queue->cq_head * 16);
        if (((completion[3] >> 16) & 1U) == queue->phase) goto completed;
    }
    for (int waited = 0; waited < 3000; waited++) {
        completion = (volatile uint32_t *)(queue->cq + queue->cq_head * 16);
        if (((completion[3] >> 16) & 1U) == queue->phase) goto completed;
        usleep(1000);
    }
    device_broken = 1;
    return -ETIMEDOUT;
completed:
    barrier();
    uint16_t completed_cid = (uint16_t)(completion[3] & 0xffffU);
    uint32_t status_field = completion[3] >> 16;
    if (result) *result = completion[0];
    queue->cq_head++;
    if (queue->cq_head == queue->entries) {
        queue->cq_head = 0;
        queue->phase ^= 1U;
    }
    reg_write32(queue->cq_doorbell, queue->cq_head);
    if (completed_cid != cid) return -EIO;
    if ((status_field >> 1) & 0x7ffU) {
        char message[96];
        snprintf(message, sizeof(message), "command failed status=0x%04x", status_field);
        jmod_log(message);
        return -EIO;
    }
    return 0;
}
static void command_init(uint32_t *command, uint32_t opcode, uint32_t nsid) {
    memset(command, 0, 64);
    command[0] = opcode;
    command[1] = nsid;
}
static int admin_identify(uint32_t cns, uint32_t nsid) {
    uint32_t command[16];
    command_init(command, 0x06, nsid);
    command[6] = (uint32_t)data_phys;
    command[7] = (uint32_t)(data_phys >> 32);
    command[10] = cns;
    memset(data_buffer, 0, page_size);
    return queue_submit(&admin_queue, command, NULL);
}
static int io_command(uint32_t opcode, uint64_t lba, uint8_t *data, int write) {
    uint32_t command[16];
    command_init(command, opcode, 1);
    if (data) {
        if (write) memcpy(data_buffer, data, sector_size);
        command[6] = (uint32_t)data_phys;
        command[7] = (uint32_t)(data_phys >> 32);
        command[10] = (uint32_t)lba;
        command[11] = (uint32_t)(lba >> 32);
        command[12] = 0;
    }
    int result = queue_submit(&io_queue, command, NULL);
    if (result == 0 && data && !write) memcpy(data, data_buffer, sector_size);
    return result;
}
static int disk_read(uint64_t lba, uint8_t *data) {
    return io_command(0x02, lba, data, 0);
}
static int disk_write(uint64_t lba, uint8_t *data) {
    int result = io_command(0x01, lba, data, 1);
    if (result != 0) return result;
    if (volatile_write_cache) return io_command(0x00, 0, NULL, 1);
    return 0;
}
static void shutdown_controller(void) {
    if (volatile_write_cache && !device_broken) (void)io_command(0x00, 0, NULL, 1);
    uint32_t command[16];
    if (!device_broken) {
        command_init(command, 0x00, 0);
        command[10] = 1;
        (void)queue_submit(&admin_queue, command, NULL);
        command_init(command, 0x04, 0);
        command[10] = 1;
        (void)queue_submit(&admin_queue, command, NULL);
    }
    uint32_t cc = reg_read32(NVME_REG_CC);
    reg_write32(NVME_REG_CC, (cc & ~0x0000c000U) | 0x00004000U);
    (void)wait_csts(0x0000000cU, 0x00000008U, 2000);
    reg_write32(NVME_REG_CC, reg_read32(NVME_REG_CC) & ~NVME_CC_EN);
    (void)wait_csts(0x1U, 0, 2000);
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command_reg = 0;
    if (jmod_pci_config(0, 0x04, 2, &command_reg) != 0) return 1;
    command_reg |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command_reg) != 0) return 1;
    uint32_t bar0 = 0;
    if (jmod_pci_config(0, 0x10, 4, &bar0) != 0 || (bar0 & 1U) || !(bar0 & ~0xfU)) {
        jmod_log("no MMIO BAR found");
        return 1;
    }
    uint32_t map_sizes[] = {0x10000, 0x4000, 0x2000};
    for (int i = 0; i < 3 && !regs; i++)
        regs = jmod_mmio_map(0, 0, map_sizes[i]);
    if (!regs) {
        jmod_log("failed to map controller registers");
        return 1;
    }
    uint64_t cap = reg_read64(NVME_REG_CAP);
    uint32_t max_queue_entries = (uint32_t)(cap & 0xffffU) + 1;
    uint32_t timeout_ms = ((uint32_t)((cap >> 24) & 0xffU) + 1) * 500;
    doorbell_stride = 4U << ((cap >> 32) & 0xfU);
    uint32_t mps_min = (uint32_t)((cap >> 48) & 0xfU);
    if (max_queue_entries < NVME_QUEUE_ENTRIES || mps_min > 4) {
        jmod_log("unsupported controller limits");
        return 1;
    }
    page_size = 4096U << mps_min;
    reg_write32(NVME_REG_INTMS, 0xffffffffU);
    uint32_t cc = reg_read32(NVME_REG_CC);
    if (cc & NVME_CC_EN) {
        reg_write32(NVME_REG_CC, cc & ~NVME_CC_EN);
        if (wait_csts(0x1U, 0, (int)timeout_ms) != 0) {
            jmod_log("controller disable timed out");
            return 1;
        }
    }
    if (queue_alloc(&admin_queue, 0) != 0) return 1;
    data_buffer = jmod_dma_alloc(page_size, &data_phys);
    if (!data_buffer) return 1;
    memset(data_buffer, 0, page_size);
    reg_write32(NVME_REG_AQA, (NVME_QUEUE_ENTRIES - 1) |
                              ((NVME_QUEUE_ENTRIES - 1) << 16));
    reg_write64(NVME_REG_ASQ, admin_queue.sq_phys);
    reg_write64(NVME_REG_ACQ, admin_queue.cq_phys);
    cc = NVME_CC_EN | (mps_min << 7) | (6U << 16) | (4U << 20);
    reg_write32(NVME_REG_CC, cc);
    if (wait_csts(0x1U, 0x1U, (int)timeout_ms) != 0) {
        jmod_log("controller ready timed out");
        return 1;
    }
    if (admin_identify(1, 0) != 0) {
        jmod_log("identify controller failed");
        return 1;
    }
    uint32_t namespaces = *(uint32_t *)(data_buffer + 516);
    volatile_write_cache = (data_buffer[525] & 1U) != 0;
    if (namespaces < 1) {
        jmod_log("controller reports no namespaces");
        return 1;
    }
    uint32_t command[16];
    uint32_t feature_result = 0;
    command_init(command, 0x09, 0);
    command[10] = 0x07;
    command[11] = 0;
    if (queue_submit(&admin_queue, command, &feature_result) != 0)
        jmod_log("set number of queues failed, continuing");
    if (queue_alloc(&io_queue, 1) != 0) return 1;
    command_init(command, 0x05, 0);
    command[6] = (uint32_t)io_queue.cq_phys;
    command[7] = (uint32_t)(io_queue.cq_phys >> 32);
    command[10] = ((NVME_QUEUE_ENTRIES - 1) << 16) | 1;
    command[11] = 1;
    if (queue_submit(&admin_queue, command, NULL) != 0) {
        jmod_log("create I/O completion queue failed");
        return 1;
    }
    command_init(command, 0x01, 0);
    command[6] = (uint32_t)io_queue.sq_phys;
    command[7] = (uint32_t)(io_queue.sq_phys >> 32);
    command[10] = ((NVME_QUEUE_ENTRIES - 1) << 16) | 1;
    command[11] = 1 | (1U << 16);
    if (queue_submit(&admin_queue, command, NULL) != 0) {
        jmod_log("create I/O submission queue failed");
        return 1;
    }
    if (admin_identify(0, 1) != 0) {
        jmod_log("identify namespace failed");
        return 1;
    }
    namespace_sectors = *(uint64_t *)data_buffer;
    uint32_t format_index = data_buffer[26] & 0x0fU;
    uint32_t lbads = data_buffer[128 + format_index * 4 + 2];
    if (lbads < 9 || lbads > 12) {
        jmod_log("unsupported logical block size");
        return 1;
    }
    sector_size = 1U << lbads;
    if (sector_size > page_size || namespace_sectors == 0) {
        jmod_log("unsupported namespace geometry");
        return 1;
    }
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_DISK;
    strncpy(reg.name, "nvme0", sizeof(reg.name) - 1);
    reg.sectors = namespace_sectors;
    reg.sector_size = sector_size;
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("failed to register disk interface");
        shutdown_controller();
        return 1;
    }
    jmod_ready();
    char message[160];
    snprintf(message, sizeof(message),
             "nvme ready sectors=%llu sector_size=%u version=%08x vwc=%d",
             (unsigned long long)namespace_sectors, sector_size,
             reg_read32(NVME_REG_VS), volatile_write_cache);
    jmod_log(message);
    while (!jmod_should_stop()) {
        struct jmod_request request;
        if (jmod_request_get(&request, 1000) != 0) continue;
        if (request.arg1 != sector_size || request.arg0 >= namespace_sectors) {
            request.result = -EINVAL;
        } else if (request.op == JMOD_REQ_DISK_READ) {
            request.result = disk_read(request.arg0, request.data);
            if (request.result == 0) request.length = sector_size;
        } else if (request.op == JMOD_REQ_DISK_WRITE) {
            request.result = disk_write(request.arg0, request.data);
        } else {
            request.result = -EINVAL;
        }
        jmod_request_complete(&request);
    }
    shutdown_controller();
    jmod_log("nvme stopping");
    return 0;
}
