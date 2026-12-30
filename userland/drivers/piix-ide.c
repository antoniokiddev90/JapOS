#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

struct ide_channel {
    uint32_t base;
    uint32_t control;
};

static struct ide_channel channels[2];
static int disk_channel;
static int disk_slave;
static uint64_t disk_sectors;
static uint32_t sector_size;
static int lba48_supported;
static int flush_supported;
static int flush_ext_supported;
static char disk_model[41];

static int port_in(uint32_t port, uint32_t size, uint32_t *value) {
    return jmod_port_in(port, size, value);
}
static int port_out(uint32_t port, uint32_t size, uint32_t value) {
    return jmod_port_out(port, size, value);
}
static uint8_t reg_read(int channel, uint32_t offset) {
    uint32_t value = 0;
    port_in(channels[channel].base + offset, 1, &value);
    return (uint8_t)value;
}
static void reg_write(int channel, uint32_t offset, uint8_t value) {
    port_out(channels[channel].base + offset, 1, value);
}
static uint8_t alt_status(int channel) {
    uint32_t value = 0;
    port_in(channels[channel].control, 1, &value);
    return (uint8_t)value;
}
static void delay_400ns(int channel) {
    for (int i = 0; i < 4; i++) (void)alt_status(channel);
}
static int wait_not_busy(int channel, int timeout_ms) {
    for (int waited = 0; waited <= timeout_ms; waited++) {
        uint8_t status = reg_read(channel, 7);
        if (status == 0xff) return -ENODEV;
        if (!(status & 0x80)) return 0;
        if (waited < timeout_ms) usleep(1000);
    }
    return -ETIMEDOUT;
}
static int wait_drq(int channel, int timeout_ms) {
    for (int spin = 0; spin < 100000; spin++) {
        uint8_t status = reg_read(channel, 7);
        if (status & 0x21) return -EIO;
        if (!(status & 0x80) && (status & 0x08)) return 0;
    }
    for (int waited = 0; waited < timeout_ms; waited++) {
        uint8_t status = reg_read(channel, 7);
        if (status & 0x21) return -EIO;
        if (!(status & 0x80) && (status & 0x08)) return 0;
        usleep(1000);
    }
    return -ETIMEDOUT;
}
static int wait_ready(int channel, int timeout_ms) {
    int result = wait_not_busy(channel, timeout_ms);
    if (result != 0) return result;
    for (int waited = 0; waited <= timeout_ms; waited++) {
        uint8_t status = reg_read(channel, 7);
        if (status & 0x21) return -EIO;
        if (status & 0x40) return 0;
        if (waited < timeout_ms) usleep(1000);
    }
    return -ETIMEDOUT;
}
static void select_drive(int channel, int slave, uint8_t mode) {
    reg_write(channel, 6, mode | (uint8_t)(slave << 4));
    delay_400ns(channel);
}
static int probe_drive(int channel, int slave, uint16_t *identify) {
    select_drive(channel, slave, 0xa0);
    uint8_t status = reg_read(channel, 7);
    if (status == 0xff || status == 0x00) return -ENODEV;
    reg_write(channel, 2, 0);
    reg_write(channel, 3, 0);
    reg_write(channel, 4, 0);
    reg_write(channel, 5, 0);
    reg_write(channel, 7, 0xec);
    status = reg_read(channel, 7);
    if (status == 0x00 || status == 0xff) return -ENODEV;
    if (wait_not_busy(channel, 2000) != 0) return -ENODEV;
    uint8_t mid = reg_read(channel, 4);
    uint8_t high = reg_read(channel, 5);
    if (mid != 0 || high != 0) return -ENODEV;
    if (wait_drq(channel, 2000) != 0) return -EIO;
    for (int i = 0; i < 256; i++) {
        uint32_t value = 0;
        if (port_in(channels[channel].base, 2, &value) != 0) return -EIO;
        identify[i] = (uint16_t)value;
    }
    return 0;
}
static int ide_flush(void) {
    if (!flush_supported && !flush_ext_supported) return 0;
    int channel = disk_channel;
    select_drive(channel, disk_slave, 0xe0);
    if (wait_not_busy(channel, 3000) != 0) return -EIO;
    reg_write(channel, 7, flush_ext_supported ? 0xea : 0xe7);
    if (wait_not_busy(channel, 3000) != 0) return -EIO;
    if (reg_read(channel, 7) & 0x21) return -EIO;
    return 0;
}
static int ide_transfer(uint64_t lba, uint8_t *data, int write) {
    int channel = disk_channel;
    if (wait_not_busy(channel, 3000) != 0) return -EIO;
    if (lba48_supported) {
        select_drive(channel, disk_slave, 0x40);
        if (wait_ready(channel, 3000) != 0) return -EIO;
        reg_write(channel, 2, 0);
        reg_write(channel, 3, (uint8_t)(lba >> 24));
        reg_write(channel, 4, (uint8_t)(lba >> 32));
        reg_write(channel, 5, (uint8_t)(lba >> 40));
        reg_write(channel, 2, 1);
        reg_write(channel, 3, (uint8_t)lba);
        reg_write(channel, 4, (uint8_t)(lba >> 8));
        reg_write(channel, 5, (uint8_t)(lba >> 16));
        reg_write(channel, 7, write ? 0x34 : 0x24);
    } else {
        if (lba >= 0x10000000ULL) return -EINVAL;
        select_drive(channel, disk_slave,
                     (uint8_t)(0xe0 | ((lba >> 24) & 0x0f)));
        if (wait_ready(channel, 3000) != 0) return -EIO;
        reg_write(channel, 2, 1);
        reg_write(channel, 3, (uint8_t)lba);
        reg_write(channel, 4, (uint8_t)(lba >> 8));
        reg_write(channel, 5, (uint8_t)(lba >> 16));
        reg_write(channel, 7, write ? 0x30 : 0x20);
    }
    if (wait_drq(channel, 3000) != 0) return -EIO;
    uint32_t words = sector_size / 2;
    for (uint32_t i = 0; i < words; i++) {
        if (write) {
            uint16_t value = data[i * 2] | ((uint16_t)data[i * 2 + 1] << 8);
            if (port_out(channels[channel].base, 2, value) != 0) return -EIO;
        } else {
            uint32_t value = 0;
            if (port_in(channels[channel].base, 2, &value) != 0) return -EIO;
            data[i * 2] = (uint8_t)value;
            data[i * 2 + 1] = (uint8_t)(value >> 8);
        }
    }
    delay_400ns(channel);
    if (wait_not_busy(channel, 3000) != 0) return -EIO;
    if (reg_read(channel, 7) & 0x21) return -EIO;
    if (write) return ide_flush();
    return 0;
}
static uint32_t pci_read(uint32_t offset, uint32_t size) {
    uint32_t value = 0;
    jmod_pci_config(0, offset, size, &value);
    return value;
}
static void setup_channels(void) {
    channels[0].base = 0x1f0;
    channels[0].control = 0x3f6;
    channels[1].base = 0x170;
    channels[1].control = 0x376;
    uint32_t prog_if = pci_read(0x09, 1);
    uint32_t bar0 = pci_read(0x10, 4);
    uint32_t bar1 = pci_read(0x14, 4);
    uint32_t bar2 = pci_read(0x18, 4);
    uint32_t bar3 = pci_read(0x1c, 4);
    if ((prog_if & 0x01) && (bar0 & 1U) && (bar0 & ~3U) && (bar1 & 1U)) {
        channels[0].base = bar0 & ~3U;
        channels[0].control = (bar1 & ~3U) + 2;
    }
    if ((prog_if & 0x04) && (bar2 & 1U) && (bar2 & ~3U) && (bar3 & 1U)) {
        channels[1].base = bar2 & ~3U;
        channels[1].control = (bar3 & ~3U) + 2;
    }
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = pci_read(0x04, 2);
    command |= 0x0001U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    setup_channels();
    uint16_t identify[256];
    int found = 0;
    for (int channel = 0; channel < 2 && !found; channel++) {
        for (int slave = 0; slave < 2 && !found; slave++) {
            if (probe_drive(channel, slave, identify) != 0) continue;
            uint64_t sectors48 = ((uint64_t)identify[103] << 48) |
                                 ((uint64_t)identify[102] << 32) |
                                 ((uint64_t)identify[101] << 16) | identify[100];
            uint64_t sectors28 = ((uint64_t)identify[61] << 16) | identify[60];
            disk_sectors = sectors48 ? sectors48 : sectors28;
            if (disk_sectors == 0) continue;
            disk_channel = channel;
            disk_slave = slave;
            found = 1;
        }
    }
    if (!found) {
        jmod_log("no ATA hard disk found on IDE channels (ATAPI devices are not supported)");
        return 1;
    }
    lba48_supported = (identify[83] & 0x0400) != 0;
    flush_supported = (identify[83] & 0x1000) != 0;
    flush_ext_supported = (identify[83] & 0x2000) != 0;
    sector_size = 512;
    if ((identify[106] & 0xc000) == 0x4000 && (identify[106] & 0x1000)) {
        uint32_t words = identify[117] | ((uint32_t)identify[118] << 16);
        if (words == 1024 || words == 2048) sector_size = words * 2;
    }
    for (int i = 0; i < 20; i++) {
        disk_model[i * 2] = (char)(identify[27 + i] >> 8);
        disk_model[i * 2 + 1] = (char)(identify[27 + i] & 0xff);
    }
    disk_model[40] = 0;
    for (int i = 39; i > 0 && disk_model[i] == ' '; i--) disk_model[i] = 0;
    port_out(channels[disk_channel].control, 1, 0x02);
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_DISK;
    strncpy(reg.name, "ide0", sizeof(reg.name) - 1);
    reg.sectors = disk_sectors;
    reg.sector_size = sector_size;
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("failed to register disk interface");
        return 1;
    }
    jmod_ready();
    char message[192];
    snprintf(message, sizeof(message),
             "piix-ide ready channel=%d slave=%d sectors=%llu sector_size=%u lba48=%d model=%s",
             disk_channel, disk_slave, (unsigned long long)disk_sectors,
             sector_size, lba48_supported, disk_model);
    jmod_log(message);
    while (!jmod_should_stop()) {
        struct jmod_request request;
        if (jmod_request_get(&request, 1000) != 0) continue;
        if (request.arg1 != sector_size || request.arg0 >= disk_sectors) {
            request.result = -EINVAL;
        } else if (request.op == JMOD_REQ_DISK_READ) {
            request.result = ide_transfer(request.arg0, request.data, 0);
            if (request.result == 0) request.length = sector_size;
        } else if (request.op == JMOD_REQ_DISK_WRITE) {
            request.result = ide_transfer(request.arg0, request.data, 1);
        } else {
            request.result = -EINVAL;
        }
        jmod_request_complete(&request);
    }
    (void)ide_flush();
    port_out(channels[disk_channel].control, 1, 0x00);
    jmod_log("piix-ide stopping");
    return 0;
}
