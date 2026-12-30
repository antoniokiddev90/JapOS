#include "kernel.h"

extern int disk_name_index;
struct ata_device {
    uint16_t base;
    uint16_t control;
    int slave;
};
static void ata_delay(struct ata_device *dev) {
    for (int i = 0; i < 4; i++) inb(dev->control);
}
static int ata_wait_bsy(struct ata_device *dev) {
    for (int i = 0; i < 1000000; i++) {
        uint8_t status = inb(dev->base + 7);
        if (status == 0xff) return -ENODEV;
        if (!(status & 0x80)) return 0;
    }
    return -EIO;
}
static int ata_wait_drq(struct ata_device *dev) {
    for (int i = 0; i < 1000000; i++) {
        uint8_t status = inb(dev->base + 7);
        if (status & 0x01) return -EIO;
        if (!(status & 0x80) && (status & 0x08)) return 0;
    }
    return -EIO;
}
static int ata_transfer(struct blkdev *blk, uint64_t lba, uint32_t count, void *buf, int write) {
    struct ata_device *dev = blk->private;
    uint16_t *words = buf;
    while (count > 0) {
        uint32_t chunk = count > 256 ? 256 : count;
        if (ata_wait_bsy(dev) != 0) return -EIO;
        outb(dev->base + 6, 0x40 | (dev->slave << 4));
        ata_delay(dev);
        outb(dev->base + 2, (chunk >> 8) & 0xff);
        outb(dev->base + 3, (lba >> 24) & 0xff);
        outb(dev->base + 4, (lba >> 32) & 0xff);
        outb(dev->base + 5, (lba >> 40) & 0xff);
        outb(dev->base + 2, chunk & 0xff);
        outb(dev->base + 3, lba & 0xff);
        outb(dev->base + 4, (lba >> 8) & 0xff);
        outb(dev->base + 5, (lba >> 16) & 0xff);
        outb(dev->base + 7, write ? 0x34 : 0x24);
        for (uint32_t sector = 0; sector < chunk; sector++) {
            if (ata_wait_drq(dev) != 0) return -EIO;
            if (write) {
                __asm__ volatile("rep outsw" : "+S"(words) : "d"(dev->base), "c"(256) : "memory");
            } else {
                __asm__ volatile("rep insw" : "+D"(words) : "d"(dev->base), "c"(256) : "memory");
            }
            ata_delay(dev);
        }
        if (write) {
            outb(dev->base + 7, 0xe7);
            ata_wait_bsy(dev);
        }
        lba += chunk;
        count -= chunk;
    }
    return 0;
}
static int ata_read_sectors(struct blkdev *dev, uint64_t lba, uint32_t count, void *buf) {
    return ata_transfer(dev, lba, count, buf, 0);
}
static int ata_write_sectors(struct blkdev *dev, uint64_t lba, uint32_t count, const void *buf) {
    return ata_transfer(dev, lba, count, (void *)buf, 1);
}
static int ata_flush(struct blkdev *blk) {
    struct ata_device *dev = blk->private;
    if (ata_wait_bsy(dev) != 0) return -EIO;
    outb(dev->base + 6, 0x40 | (dev->slave << 4));
    ata_delay(dev);
    outb(dev->base + 7, 0xea);
    if (ata_wait_bsy(dev) != 0) {
        outb(dev->base + 7, 0xe7);
        return ata_wait_bsy(dev);
    }
    return 0;
}
static void ata_probe(uint16_t base, uint16_t control, int slave) {
    struct ata_device *dev = kmalloc(sizeof(*dev));
    dev->base = base;
    dev->control = control;
    dev->slave = slave;
    outb(base + 6, 0xa0 | (slave << 4));
    ata_delay(dev);
    uint8_t status = inb(base + 7);
    if (status == 0xff || status == 0x00) {
        kfree(dev);
        return;
    }
    outb(base + 2, 0);
    outb(base + 3, 0);
    outb(base + 4, 0);
    outb(base + 5, 0);
    outb(base + 7, 0xec);
    status = inb(base + 7);
    if (status == 0) {
        kfree(dev);
        return;
    }
    if (ata_wait_bsy(dev) != 0) {
        kfree(dev);
        return;
    }
    if (inb(base + 4) != 0 || inb(base + 5) != 0) {
        kfree(dev);
        return;
    }
    if (ata_wait_drq(dev) != 0) {
        kfree(dev);
        return;
    }
    uint16_t identify[256];
    uint16_t *words = identify;
    __asm__ volatile("rep insw" : "+D"(words) : "d"(base), "c"(256) : "memory");
    uint64_t sectors = ((uint64_t)identify[103] << 48) | ((uint64_t)identify[102] << 32) |
                       ((uint64_t)identify[101] << 16) | identify[100];
    if (sectors == 0) sectors = ((uint64_t)identify[61] << 16) | identify[60];
    if (sectors == 0) {
        kfree(dev);
        return;
    }
    struct blkdev *blk = kmalloc(sizeof(*blk));
    memset(blk, 0, sizeof(*blk));
    blk->name[0] = 's';
    blk->name[1] = 'd';
    blk->name[2] = 'a' + disk_name_index++;
    blk->name[3] = 0;
    blk->sectors = sectors;
    blk->sector_size = 512;
    blk->read_sectors = ata_read_sectors;
    blk->write_sectors = ata_write_sectors;
    blk->flush = ata_flush;
    blk->private = dev;
    blkdev_register(blk);
}
void ata_init(void) {
    ata_probe(0x1f0, 0x3f6, 0);
    ata_probe(0x1f0, 0x3f6, 1);
    ata_probe(0x170, 0x376, 0);
    ata_probe(0x170, 0x376, 1);
}
