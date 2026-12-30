#include "kernel.h"

static struct blkdev *blkdev_list;
int disk_name_index;
void blkdev_register(struct blkdev *dev) {
    dev->next = blkdev_list;
    blkdev_list = dev;
    kprintf("blkdev: %s %lu MB\n", dev->name, dev->sectors * dev->sector_size / (1024 * 1024));
}
struct blkdev *blkdev_find(const char *name) {
    for (struct blkdev *dev = blkdev_list; dev; dev = dev->next) {
        if (strcmp(dev->name, name) == 0) return dev;
    }
    return NULL;
}
struct blkdev *blkdev_first(void) {
    return blkdev_list;
}
int blkdev_read(struct blkdev *dev, uint64_t offset, void *buf, size_t len) {
    uint8_t *out = buf;
    size_t done = 0;
    while (done < len) {
        uint64_t lba = (offset + done) / dev->sector_size;
        uint32_t sector_offset = (offset + done) % dev->sector_size;
        uint32_t chunk = dev->sector_size - sector_offset;
        if (chunk > len - done) chunk = (uint32_t)(len - done);
        if (sector_offset == 0 && chunk == dev->sector_size) {
            int result = dev->read_sectors(dev, lba, 1, out + done);
            if (result != 0) return result;
        } else {
            uint8_t sector[4096];
            int result = dev->read_sectors(dev, lba, 1, sector);
            if (result != 0) return result;
            memcpy(out + done, sector + sector_offset, chunk);
        }
        done += chunk;
    }
    return 0;
}
int blkdev_write(struct blkdev *dev, uint64_t offset, const void *buf, size_t len) {
    const uint8_t *in = buf;
    size_t done = 0;
    while (done < len) {
        uint64_t lba = (offset + done) / dev->sector_size;
        uint32_t sector_offset = (offset + done) % dev->sector_size;
        uint32_t chunk = dev->sector_size - sector_offset;
        if (chunk > len - done) chunk = (uint32_t)(len - done);
        if (sector_offset == 0 && chunk == dev->sector_size) {
            int result = dev->write_sectors(dev, lba, 1, in + done);
            if (result != 0) return result;
        } else {
            uint8_t sector[4096];
            int result = dev->read_sectors(dev, lba, 1, sector);
            if (result != 0) return result;
            memcpy(sector + sector_offset, in + done, chunk);
            result = dev->write_sectors(dev, lba, 1, sector);
            if (result != 0) return result;
        }
        done += chunk;
    }
    return 0;
}
uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t address = 0x80000000U | ((uint32_t)bus << 16) | ((uint32_t)slot << 11) |
                       ((uint32_t)func << 8) | (offset & 0xfc);
    outl(0xcf8, address);
    return inl(0xcfc);
}
void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value) {
    uint32_t address = 0x80000000U | ((uint32_t)bus << 16) | ((uint32_t)slot << 11) |
                       ((uint32_t)func << 8) | (offset & 0xfc);
    outl(0xcf8, address);
    outl(0xcfc, value);
}
char pci_proc_buf[4096];
void pci_init(void) {
    int found = 0;
    size_t pos = 0;
    pci_proc_buf[0] = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            uint32_t id = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 0);
            if ((id & 0xffff) == 0xffff) continue;
            uint32_t class_code = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 8);
            kprintf("pci: %02x:%02x.0 vendor=%04x device=%04x class=%06x\n", bus, slot,
                    id & 0xffff, id >> 16, class_code >> 8);
            if (pos < sizeof(pci_proc_buf) - 128) {
                pos += (size_t)ksnprintf(pci_proc_buf + pos, sizeof(pci_proc_buf) - pos,
                                         "%02x:%02x.0 vendor=%04x device=%04x class=%06x\n",
                                         bus, slot, id & 0xffff, id >> 16, class_code >> 8);
            }
            found++;
        }
    }
    kprintf("pci: %d devices found\n", found);
}
