#include "kernel.h"

extern int disk_name_index;
struct ahci_port {
    volatile uint8_t *regs;
    uint64_t cmd_list;
    uint64_t fis;
    uint64_t cmd_table;
    uint64_t bounce;
    int port_number;
};
static volatile uint32_t *hba;
static uint32_t hba_read(uint32_t offset) {
    return *(volatile uint32_t *)((uint8_t *)hba + offset);
}
static void hba_write(uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)((uint8_t *)hba + offset) = value;
}
static uint32_t port_read(struct ahci_port *port, uint32_t offset) {
    return *(volatile uint32_t *)(port->regs + offset);
}
static void port_write(struct ahci_port *port, uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(port->regs + offset) = value;
}
static int port_stop(struct ahci_port *port) {
    uint32_t cmd = port_read(port, 0x18);
    cmd &= ~1U;
    port_write(port, 0x18, cmd);
    for (int i = 0; i < 1000000; i++) {
        if (!(port_read(port, 0x18) & 0x8000U)) break;
    }
    cmd = port_read(port, 0x18);
    cmd &= ~0x10U;
    port_write(port, 0x18, cmd);
    for (int i = 0; i < 1000000; i++) {
        if (!(port_read(port, 0x18) & 0x4000U)) return 0;
    }
    return -EIO;
}
static void port_start(struct ahci_port *port) {
    while (port_read(port, 0x18) & 0x8000U) {
    }
    uint32_t cmd = port_read(port, 0x18);
    cmd |= 0x10U;
    port_write(port, 0x18, cmd);
    cmd = port_read(port, 0x18);
    cmd |= 0x01U;
    port_write(port, 0x18, cmd);
}
static int ahci_command(struct ahci_port *port, uint8_t command, uint64_t lba, uint16_t count, int write) {
    uint32_t slots = port_read(port, 0x38) | port_read(port, 0x34);
    int slot = -1;
    for (int i = 0; i < 32; i++) {
        if (!(slots & (1U << i))) { slot = i; break; }
    }
    if (slot < 0) return -EBUSY;
    uint8_t *table = (uint8_t *)port->cmd_table;
    memset(table, 0, 4096);
    uint8_t *fis = table;
    fis[0] = 0x27;
    fis[1] = 0x80;
    fis[2] = command;
    fis[3] = 0;
    fis[4] = lba & 0xff;
    fis[5] = (lba >> 8) & 0xff;
    fis[6] = (lba >> 16) & 0xff;
    fis[7] = 0x40;
    fis[8] = (lba >> 24) & 0xff;
    fis[9] = (lba >> 32) & 0xff;
    fis[10] = (lba >> 40) & 0xff;
    fis[11] = 0;
    fis[12] = count & 0xff;
    fis[13] = (count >> 8) & 0xff;
    uint32_t *prdt = (uint32_t *)(table + 0x80);
    prdt[0] = (uint32_t)port->bounce;
    prdt[1] = (uint32_t)(port->bounce >> 32);
    prdt[2] = 0;
    prdt[3] = count ? (((uint32_t)count * 512 - 1) | 0x80000000U) : 0;
    uint32_t *header = (uint32_t *)(port->cmd_list + (uint64_t)slot * 32);
    header[0] = 5 | (write ? (1U << 6) : 0) | ((count ? 1U : 0U) << 16);
    header[1] = 0;
    header[2] = (uint32_t)port->cmd_table;
    header[3] = (uint32_t)(port->cmd_table >> 32);
    for (int i = 0; i < 1000000; i++) {
        uint32_t tfd = port_read(port, 0x20);
        if (!(tfd & 0x88U)) break;
        if (i == 999999) return -EIO;
    }
    port_write(port, 0x10, 0xffffffffU);
    port_write(port, 0x38, 1U << slot);
    for (int i = 0; i < 5000000; i++) {
        if (!(port_read(port, 0x38) & (1U << slot))) {
            if (port_read(port, 0x10) & (1U << 30)) return -EIO;
            return 0;
        }
        if (port_read(port, 0x10) & (1U << 30)) return -EIO;
    }
    return -EIO;
}
static int ahci_read_sectors(struct blkdev *dev, uint64_t lba, uint32_t count, void *buf) {
    struct ahci_port *port = dev->private;
    uint8_t *out = buf;
    while (count > 0) {
        uint32_t chunk = count > 128 ? 128 : count;
        int result = ahci_command(port, 0x25, lba, (uint16_t)chunk, 0);
        if (result != 0) return result;
        memcpy(out, (void *)port->bounce, chunk * 512);
        out += chunk * 512;
        lba += chunk;
        count -= chunk;
    }
    return 0;
}
static int ahci_write_sectors(struct blkdev *dev, uint64_t lba, uint32_t count, const void *buf) {
    struct ahci_port *port = dev->private;
    const uint8_t *in = buf;
    while (count > 0) {
        uint32_t chunk = count > 128 ? 128 : count;
        memcpy((void *)port->bounce, in, chunk * 512);
        int result = ahci_command(port, 0x35, lba, (uint16_t)chunk, 1);
        if (result != 0) return result;
        in += chunk * 512;
        lba += chunk;
        count -= chunk;
    }
    return 0;
}
static int ahci_flush(struct blkdev *dev) {
    struct ahci_port *port = dev->private;
    int result = ahci_command(port, 0xea, 0, 0, 0);
    if (result != 0) result = ahci_command(port, 0xe7, 0, 0, 0);
    return result;
}
void ahci_init(void) {
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            uint32_t id = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 0);
            if ((id & 0xffff) == 0xffff) continue;
            uint32_t class_code = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 8) >> 8;
            if (class_code != 0x010601) continue;
            uint32_t bar5 = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 0x24) & ~0xfU;
            if (!bar5) continue;
            uint32_t command = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 4);
            pci_write32((uint8_t)bus, (uint8_t)slot, 0, 4, command | 0x06U);
            hba = (volatile uint32_t *)(uint64_t)bar5;
            hba_write(0x04, hba_read(0x04) | 0x80000000U);
            uint32_t ports = hba_read(0x0c);
            kprintf("ahci: controller at %02x:%02x bar=%p ports=%08x\n", bus, slot, (void *)(uint64_t)bar5, ports);
            for (int i = 0; i < 32; i++) {
                if (!(ports & (1U << i))) continue;
                volatile uint8_t *regs = (volatile uint8_t *)hba + 0x100 + i * 0x80;
                uint32_t ssts = *(volatile uint32_t *)(regs + 0x28);
                uint32_t sig = *(volatile uint32_t *)(regs + 0x24);
                if ((ssts & 0x0f) != 3 || sig != 0x00000101U) continue;
                struct ahci_port *port = kmalloc(sizeof(*port));
                memset(port, 0, sizeof(*port));
                port->regs = regs;
                port->port_number = i;
                port->cmd_list = pmm_alloc_page();
                port->fis = pmm_alloc_page();
                port->cmd_table = pmm_alloc_page();
                port->bounce = pmm_alloc_contiguous(16);
                if (!port->cmd_list || !port->fis || !port->cmd_table || !port->bounce) continue;
                port_stop(port);
                port_write(port, 0x00, (uint32_t)port->cmd_list);
                port_write(port, 0x04, (uint32_t)(port->cmd_list >> 32));
                port_write(port, 0x08, (uint32_t)port->fis);
                port_write(port, 0x0c, (uint32_t)(port->fis >> 32));
                port_write(port, 0x30, 0xffffffffU);
                port_write(port, 0x10, 0xffffffffU);
                port_start(port);
                if (ahci_command(port, 0xec, 0, 1, 0) != 0) {
                    kprintf("ahci: identify failed on port %d\n", i);
                    continue;
                }
                uint16_t *identify = (uint16_t *)port->bounce;
                uint64_t sectors = ((uint64_t)identify[103] << 48) | ((uint64_t)identify[102] << 32) |
                                   ((uint64_t)identify[101] << 16) | identify[100];
                if (sectors == 0) sectors = ((uint64_t)identify[61] << 16) | identify[60];
                struct blkdev *dev = kmalloc(sizeof(*dev));
                memset(dev, 0, sizeof(*dev));
                dev->name[0] = 's';
                dev->name[1] = 'd';
                dev->name[2] = 'a' + disk_name_index++;
                dev->name[3] = 0;
                dev->sectors = sectors;
                dev->sector_size = 512;
                dev->read_sectors = ahci_read_sectors;
                dev->write_sectors = ahci_write_sectors;
                dev->flush = ahci_flush;
                dev->private = port;
                blkdev_register(dev);
            }
            return;
        }
    }
}
