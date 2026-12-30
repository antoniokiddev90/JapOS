#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define LSI_SCNTL0 0x00
#define LSI_SCNTL1 0x01
#define LSI_SCNTL2 0x02
#define LSI_SCNTL3 0x03
#define LSI_SCID 0x04
#define LSI_SXFER 0x05
#define LSI_SDID 0x06
#define LSI_GPREG 0x07
#define LSI_SFBR 0x08
#define LSI_SOCL 0x09
#define LSI_SSID 0x0a
#define LSI_DSTAT 0x0c
#define LSI_SSTAT0 0x0d
#define LSI_SSTAT1 0x0e
#define LSI_SSTAT2 0x0f
#define LSI_DSA 0x10
#define LSI_ISTAT 0x14
#define LSI_CTEST7 0x21
#define LSI_DSP 0x2c
#define LSI_DSPS 0x30
#define LSI_DMODE 0x38
#define LSI_DIEN 0x39
#define LSI_DCNTL 0x3b
#define LSI_SIEN0 0x40
#define LSI_SIEN1 0x41
#define LSI_SIST0 0x42
#define LSI_SIST1 0x43
#define LSI_STIME0 0x47
#define LSI_STIME1 0x48
#define LSI_ISTAT_DIP 0x01
#define LSI_ISTAT_SIP 0x02
#define LSI_ISTAT_SRST 0x40
#define LSI_ISTAT_ABRT 0x80
#define PHASE_DATA_OUT 0
#define PHASE_DATA_IN 1
#define PHASE_CMD 2
#define PHASE_STATUS 3
#define PHASE_MSG_OUT 6
#define PHASE_MSG_IN 7
#define SCRIPT_DONE 0xd0
#define SCRIPT_PHASE_ERROR 0xe1
#define SCRIPT_SELECT_ERROR 0xe2

static volatile uint8_t *mmio_regs;
static uint32_t io_base;
static uint8_t *script_buffer;
static uint64_t script_phys;
static uint8_t *cdb_buffer;
static uint64_t cdb_phys;
static uint8_t *data_buffer;
static uint64_t data_phys;
static uint8_t *msgout_buffer;
static uint64_t msgout_phys;
static uint8_t *status_buffer;
static uint64_t status_phys;
static uint8_t *msgin_buffer;
static uint64_t msgin_phys;
static int target_id;
static uint64_t disk_sectors;
static uint32_t sector_size;
static int device_broken;
static int quiet_probe;

static void barrier(void) {
    __asm__ volatile("" ::: "memory");
}
static uint32_t pci_read(uint32_t offset, uint32_t size) {
    uint32_t value = 0;
    jmod_pci_config(0, offset, size, &value);
    return value;
}
static uint8_t reg_read8(uint32_t offset) {
    if (mmio_regs) return *(volatile uint8_t *)(mmio_regs + offset);
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 1, &value);
    return (uint8_t)value;
}
static void reg_write8(uint32_t offset, uint8_t value) {
    if (mmio_regs) *(volatile uint8_t *)(mmio_regs + offset) = value;
    else jmod_port_out(io_base + offset, 1, value);
}
static uint32_t reg_read32(uint32_t offset) {
    if (mmio_regs) return *(volatile uint32_t *)(mmio_regs + offset);
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 4, &value);
    return value;
}
static void reg_write32(uint32_t offset, uint32_t value) {
    if (mmio_regs) *(volatile uint32_t *)(mmio_regs + offset) = value;
    else jmod_port_out(io_base + offset, 4, value);
}
static void chip_init(void) {
    reg_write8(LSI_ISTAT, LSI_ISTAT_SRST);
    for (int i = 0; i < 1000; i++) usleep(100);
    reg_write8(LSI_ISTAT, 0);
    reg_write8(LSI_SCNTL0, 0x06);
    reg_write8(LSI_SCNTL1, 0x00);
    reg_write8(LSI_SCNTL2, 0x00);
    reg_write8(LSI_SCNTL3, 0x00);
    reg_write8(LSI_SCID, 7);
    reg_write8(LSI_SXFER, 0x00);
    reg_write8(LSI_GPREG, 0x00);
    reg_write8(LSI_DMODE, 0x00);
    reg_write8(LSI_DCNTL, 0x00);
    reg_write8(LSI_DIEN, 0x00);
    reg_write8(LSI_SIEN0, 0x00);
    reg_write8(LSI_SIEN1, 0x00);
    reg_write8(LSI_STIME0, 0x0c);
    reg_write8(LSI_STIME1, 0x00);
    reg_write8(LSI_CTEST7, (uint8_t)(reg_read8(LSI_CTEST7) & ~0x10U));
    (void)reg_read8(LSI_DSTAT);
    (void)reg_read8(LSI_SIST0);
    (void)reg_read8(LSI_SIST1);
    reg_write32(LSI_DSA, (uint32_t)script_phys);
}
static void chip_abort(void) {
    reg_write8(LSI_ISTAT, LSI_ISTAT_ABRT);
    for (int i = 0; i < 100; i++) {
        if (reg_read8(LSI_ISTAT) & LSI_ISTAT_DIP) break;
        usleep(1000);
    }
    (void)reg_read8(LSI_DSTAT);
    (void)reg_read8(LSI_SIST0);
    (void)reg_read8(LSI_SIST1);
    chip_init();
}
static uint32_t script_move(uint32_t phase, uint32_t count) {
    return 0x08000000U | (phase << 24) | count;
}
static uint32_t script_jump_when(uint32_t phase) {
    return 0x80000000U | (phase << 24) | 0x000b0000U;
}
static int run_script(const uint8_t *cdb, uint32_t cdb_len, uint8_t *data,
                      uint32_t data_len, int write, uint8_t *sense_key) {
    if (device_broken) return -EIO;
    memcpy(cdb_buffer, cdb, cdb_len);
    if (data && write) memcpy(data_buffer, data, data_len);
    msgout_buffer[0] = 0x80;
    status_buffer[0] = 0xff;
    msgin_buffer[0] = 0xff;
    uint32_t *script = (uint32_t *)script_buffer;
    memset(script_buffer, 0, 4096);
    int pc = 0;
    int select_pc = pc;
    script[pc++] = 0x41000008U | ((uint32_t)target_id << 16);
    script[pc++] = 0;
    script[pc++] = script_move(PHASE_MSG_OUT, 1);
    script[pc++] = (uint32_t)msgout_phys;
    script[pc++] = 0x60000008U;
    script[pc++] = 0;
    script[pc++] = script_move(PHASE_CMD, cdb_len);
    script[pc++] = (uint32_t)cdb_phys;
    int dispatch_pc = pc;
    int dispatch_data_in = pc;
    script[pc++] = script_jump_when(PHASE_DATA_IN);
    script[pc++] = 0;
    int dispatch_data_out = pc;
    script[pc++] = script_jump_when(PHASE_DATA_OUT);
    script[pc++] = 0;
    int dispatch_status = pc;
    script[pc++] = script_jump_when(PHASE_STATUS);
    script[pc++] = 0;
    int dispatch_msg_in = pc;
    script[pc++] = script_jump_when(PHASE_MSG_IN);
    script[pc++] = 0;
    script[pc++] = 0x98080000U;
    script[pc++] = SCRIPT_PHASE_ERROR;
    int data_in_pc = pc;
    script[pc++] = script_move(PHASE_DATA_IN, data_len ? data_len : 1);
    script[pc++] = (uint32_t)data_phys;
    int jump_dispatch_1 = pc;
    script[pc++] = 0x80080000U;
    script[pc++] = 0;
    int data_out_pc = pc;
    script[pc++] = script_move(PHASE_DATA_OUT, data_len ? data_len : 1);
    script[pc++] = (uint32_t)data_phys;
    int jump_dispatch_2 = pc;
    script[pc++] = 0x80080000U;
    script[pc++] = 0;
    int status_pc = pc;
    script[pc++] = script_move(PHASE_STATUS, 1);
    script[pc++] = (uint32_t)status_phys;
    int jump_dispatch_3 = pc;
    script[pc++] = 0x80080000U;
    script[pc++] = 0;
    int msgin_pc = pc;
    script[pc++] = script_move(PHASE_MSG_IN, 1);
    script[pc++] = (uint32_t)msgin_phys;
    int jump_complete = pc;
    script[pc++] = 0x800c0000U;
    script[pc++] = 0;
    int jump_disconnect = pc;
    script[pc++] = 0x800c0004U;
    script[pc++] = 0;
    int jump_dispatch_4 = pc;
    script[pc++] = 0x80080000U;
    script[pc++] = 0;
    int complete_pc = pc;
    script[pc++] = 0x48000000U;
    script[pc++] = 0;
    script[pc++] = 0x98080000U;
    script[pc++] = SCRIPT_DONE;
    int disconnect_pc = pc;
    script[pc++] = 0x48000000U;
    script[pc++] = 0;
    int wait_reselect_pc = pc;
    script[pc++] = 0x50000000U;
    script[pc++] = 0;
    int jump_dispatch_5 = pc;
    script[pc++] = 0x80080000U;
    script[pc++] = 0;
    int select_error_pc = pc;
    script[pc++] = 0x98080000U;
    script[pc++] = SCRIPT_SELECT_ERROR;
    script[select_pc + 1] = (uint32_t)(script_phys + select_error_pc * 4);
    script[dispatch_data_in + 1] = (uint32_t)(script_phys + data_in_pc * 4);
    script[dispatch_data_out + 1] = (uint32_t)(script_phys + data_out_pc * 4);
    script[dispatch_status + 1] = (uint32_t)(script_phys + status_pc * 4);
    script[dispatch_msg_in + 1] = (uint32_t)(script_phys + msgin_pc * 4);
    script[jump_dispatch_1 + 1] = (uint32_t)(script_phys + dispatch_pc * 4);
    script[jump_dispatch_2 + 1] = (uint32_t)(script_phys + dispatch_pc * 4);
    script[jump_dispatch_3 + 1] = (uint32_t)(script_phys + dispatch_pc * 4);
    script[jump_dispatch_4 + 1] = (uint32_t)(script_phys + dispatch_pc * 4);
    script[jump_dispatch_5 + 1] = (uint32_t)(script_phys + dispatch_pc * 4);
    script[jump_complete + 1] = (uint32_t)(script_phys + complete_pc * 4);
    script[jump_disconnect + 1] = (uint32_t)(script_phys + disconnect_pc * 4);
    script[wait_reselect_pc + 1] = (uint32_t)(script_phys + select_error_pc * 4);
    (void)reg_read8(LSI_DSTAT);
    (void)reg_read8(LSI_SIST0);
    (void)reg_read8(LSI_SIST1);
    barrier();
    reg_write32(LSI_DSP, (uint32_t)script_phys);
    int result = -ETIMEDOUT;
    uint32_t dsps = 0;
    uint8_t dstat = 0;
    uint8_t sist0 = 0;
    uint8_t sist1 = 0;
    for (int spin = 0; spin < 200000; spin++) {
        uint8_t istat = reg_read8(LSI_ISTAT);
        if (istat & (LSI_ISTAT_DIP | LSI_ISTAT_SIP)) goto interrupted;
    }
    for (int waited = 0; waited < 3000; waited++) {
        uint8_t istat = reg_read8(LSI_ISTAT);
        if (istat & (LSI_ISTAT_DIP | LSI_ISTAT_SIP)) goto interrupted;
        usleep(1000);
    }
    {
        char message[160];
        snprintf(message, sizeof(message),
                 "scsi %02x timed out istat=%02x dstat=%02x sist0=%02x sist1=%02x dsp=%08x",
                 cdb[0], reg_read8(LSI_ISTAT), reg_read8(LSI_DSTAT),
                 reg_read8(LSI_SIST0), reg_read8(LSI_SIST1), reg_read32(LSI_DSP));
        jmod_log(message);
    }
    chip_abort();
    return result;
interrupted:
    dsps = reg_read32(LSI_DSPS);
    dstat = reg_read8(LSI_DSTAT);
    sist0 = reg_read8(LSI_SIST0);
    sist1 = reg_read8(LSI_SIST1);
    barrier();
    if (dsps == SCRIPT_DONE && status_buffer[0] == 0 && msgin_buffer[0] == 0) {
        if (data && !write) memcpy(data, data_buffer, data_len);
        return 0;
    }
    if (status_buffer[0] == 0x02 && msgin_buffer[0] == 0) {
        uint8_t sense_cdb[6] = {0x03, 0, 0, 0, 18, 0};
        uint8_t sense[18];
        int saved_target = target_id;
        if (cdb[0] != 0x03 && run_script(sense_cdb, 6, sense, sizeof(sense), 0, NULL) == 0) {
            if (sense_key) *sense_key = sense[2] & 0x0f;
            char message[128];
            snprintf(message, sizeof(message),
                     "scsi %02x check condition sense=%02x asc=%02x ascq=%02x",
                     cdb[0], sense[2] & 0x0f, sense[12], sense[13]);
            jmod_log(message);
        }
        target_id = saved_target;
        return -EIO;
    }
    {
        char message[192];
        snprintf(message, sizeof(message),
                 "scsi %02x failed dsps=%08x dstat=%02x sist0=%02x sist1=%02x status=%02x msgin=%02x dsp=%08x",
                 cdb[0], dsps, dstat, sist0, sist1, status_buffer[0],
                 msgin_buffer[0], reg_read32(LSI_DSP));
        if (!quiet_probe) jmod_log(message);
    }
    chip_abort();
    return -EIO;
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
        cdb[8] = 1;
        cdb_len = 10;
    } else {
        cdb[0] = write ? 0x8a : 0x88;
        put_be32(cdb + 2, (uint32_t)(lba >> 32));
        put_be32(cdb + 6, (uint32_t)lba);
        cdb[13] = 1;
        cdb_len = 16;
    }
    int result = run_script(cdb, cdb_len, data, sector_size, write, NULL);
    if (result != 0 || !write) return result;
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x35;
    return run_script(cdb, 10, NULL, 0, 1, NULL);
}
static int probe_target(int target) {
    target_id = target;
    uint8_t cdb[16];
    uint8_t inquiry[36];
    memset(cdb, 0, sizeof(cdb));
    memset(inquiry, 0, sizeof(inquiry));
    cdb[0] = 0x12;
    cdb[4] = sizeof(inquiry);
    quiet_probe = 1;
    int inquiry_result = run_script(cdb, 6, inquiry, sizeof(inquiry), 0, NULL);
    quiet_probe = 0;
    if (inquiry_result != 0) return -ENODEV;
    if ((inquiry[0] & 0x1f) != 0) return -ENODEV;
    char message[128];
    snprintf(message, sizeof(message), "target %d inquiry vendor=%.8s product=%.16s",
             target, inquiry + 8, inquiry + 16);
    jmod_log(message);
    for (int attempt = 0; attempt < 10; attempt++) {
        memset(cdb, 0, sizeof(cdb));
        uint8_t sense_key = 0;
        if (run_script(cdb, 6, NULL, 0, 0, &sense_key) == 0) break;
        if (sense_key != 6 && sense_key != 2) return -EIO;
        usleep(100000);
        if (attempt == 9) return -EIO;
    }
    uint8_t capacity[32];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x25;
    if (run_script(cdb, 10, capacity, 8, 0, NULL) != 0) return -EIO;
    uint32_t last_lba = get_be32(capacity);
    sector_size = get_be32(capacity + 4);
    if (last_lba == 0xffffffffU) {
        memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x9e;
        cdb[1] = 0x10;
        put_be32(cdb + 10, 32);
        if (run_script(cdb, 16, capacity, 32, 0, NULL) != 0) return -EIO;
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
static uint8_t *alloc_buffer(uint64_t *phys) {
    uint8_t *buffer = jmod_dma_alloc(4096, phys);
    if (buffer) memset(buffer, 0, 4096);
    return buffer;
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = pci_read(0x04, 2);
    command |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    uint32_t bar0 = pci_read(0x10, 4);
    uint32_t bar1 = pci_read(0x14, 4);
    if ((bar1 & 1U) == 0 && (bar1 & ~0xfU)) {
        mmio_regs = jmod_mmio_map(1, 0, 0x400);
        if (!mmio_regs) mmio_regs = jmod_mmio_map(1, 0, 0x100);
    }
    if (!mmio_regs) {
        if (!(bar0 & 1U) || !(bar0 & ~3U)) {
            jmod_log("no register BAR found");
            return 1;
        }
        io_base = bar0 & ~3U;
    }
    script_buffer = alloc_buffer(&script_phys);
    cdb_buffer = alloc_buffer(&cdb_phys);
    data_buffer = alloc_buffer(&data_phys);
    msgout_buffer = alloc_buffer(&msgout_phys);
    status_buffer = alloc_buffer(&status_phys);
    msgin_buffer = alloc_buffer(&msgin_phys);
    if (!script_buffer || !cdb_buffer || !data_buffer || !msgout_buffer ||
        !status_buffer || !msgin_buffer)
        return 1;
    if (script_phys >= 0x100000000ULL || data_phys >= 0x100000000ULL) {
        jmod_log("DMA buffers above 4 GiB are not supported");
        return 1;
    }
    chip_init();
    int found = 0;
    for (int target = 0; target < 8 && !found; target++) {
        if (target == 7) continue;
        if (probe_target(target) == 0) found = 1;
    }
    if (!found) {
        jmod_log("no SCSI hard disk found on targets 0-6");
        return 1;
    }
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_DISK;
    strncpy(reg.name, "lsiscsi0", sizeof(reg.name) - 1);
    reg.sectors = disk_sectors;
    reg.sector_size = sector_size;
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("failed to register disk interface");
        return 1;
    }
    jmod_ready();
    char message[160];
    snprintf(message, sizeof(message),
             "lsi-scsi ready target=%d sectors=%llu sector_size=%u transport=%s",
             target_id, (unsigned long long)disk_sectors, sector_size,
             mmio_regs ? "mmio" : "portio");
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
    chip_abort();
    jmod_log("lsi-scsi stopping");
    return 0;
}
