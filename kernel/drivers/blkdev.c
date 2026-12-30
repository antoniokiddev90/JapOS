#include "kernel.h"

static struct blkdev *blkdev_list;
int disk_name_index;
void blkdev_register(struct blkdev *dev) {
    dev->next = blkdev_list;
    blkdev_list = dev;
    kprintf("blkdev: %s %lu MB\n", dev->name, dev->sectors * dev->sector_size / (1024 * 1024));
}
void blkdev_unregister(struct blkdev *dev) {
    struct blkdev **link = &blkdev_list;
    while (*link && *link != dev) link = &(*link)->next;
    if (*link) *link = dev->next;
    dev->next = NULL;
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
void pci_init(void) {
    int found = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            uint32_t id = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 0);
            if ((id & 0xffff) == 0xffff) continue;
            uint32_t class_code = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 8);
            kprintf("pci: %02x:%02x.0 vendor=%04x device=%04x class=%06x\n", bus, slot,
                    id & 0xffff, id >> 16, class_code >> 8);
            found++;
        }
    }
    kprintf("pci: %d devices found\n", found);
}

static uint32_t blk_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static uint64_t blk_rd64(const uint8_t *p) {
    return (uint64_t)blk_rd32(p) | ((uint64_t)blk_rd32(p + 4) << 32);
}
int blkdev_partition(struct blkdev *dev, int number, uint64_t *offset, uint64_t *size) {
    if (!dev || number < 1 || number > 16 || !offset || !size) return -EINVAL;
    uint8_t sector[512];
    if (blkdev_read(dev, 0, sector, sizeof(sector)) != 0) return -EIO;
    if (sector[510] != 0x55 || sector[511] != 0xaa) return -ENOENT;
    int protective = 0;
    for (int i = 0; i < 4; i++) {
        if (sector[446 + i * 16 + 4] == 0xee) protective = 1;
    }
    uint64_t disk_size = dev->sectors * dev->sector_size;
    if (!protective) {
        if (number > 4) return -ENOENT;
        const uint8_t *entry = sector + 446 + (number - 1) * 16;
        uint32_t lba = blk_rd32(entry + 8);
        uint32_t sectors = blk_rd32(entry + 12);
        if (entry[4] == 0 || lba == 0 || sectors == 0) return -ENOENT;
        *offset = (uint64_t)lba * 512;
        *size = (uint64_t)sectors * 512;
    } else {
        uint8_t header[512];
        if (blkdev_read(dev, 512, header, sizeof(header)) != 0) return -EIO;
        if (memcmp(header, "EFI PART", 8) != 0) return -EINVAL;
        uint64_t entries_lba = blk_rd64(header + 72);
        uint32_t entry_count = blk_rd32(header + 80);
        uint32_t entry_size = blk_rd32(header + 84);
        if (entries_lba == 0 || entry_count == 0 || entry_count > 1024 ||
            entry_size < 128 || entry_size > 4096 || (uint32_t)number > entry_count)
            return -EINVAL;
        uint8_t entry[128];
        uint64_t at = entries_lba * 512 + (uint64_t)(number - 1) * entry_size;
        if (blkdev_read(dev, at, entry, sizeof(entry)) != 0) return -EIO;
        int empty = 1;
        for (int i = 0; i < 16; i++) if (entry[i] != 0) empty = 0;
        uint64_t first = blk_rd64(entry + 32);
        uint64_t last = blk_rd64(entry + 40);
        if (empty || first == 0 || last < first) return -ENOENT;
        *offset = first * 512;
        *size = (last - first + 1) * 512;
    }
    if (*offset >= disk_size || *size > disk_size - *offset) return -EINVAL;
    return 0;
}
int blkdev_resolve(const char *name, struct blkdev **dev, uint64_t *offset, uint64_t *size) {
    if (!name || !dev || !offset || !size) return -EINVAL;
    struct blkdev *found = blkdev_find(name);
    if (found) {
        *dev = found;
        *offset = 0;
        *size = found->sectors * found->sector_size;
        return 0;
    }
    size_t len = strlen(name);
    for (size_t split = len > 0 ? len - 1 : 0; split > 0; split--) {
        int digits = 1;
        for (size_t i = split; i < len; i++) {
            if (name[i] < '0' || name[i] > '9') digits = 0;
        }
        if (!digits) continue;
        char base[16];
        if (split >= sizeof(base)) continue;
        memcpy(base, name, split);
        base[split] = 0;
        found = blkdev_find(base);
        if (!found) continue;
        int number = 0;
        for (size_t i = split; i < len; i++) number = number * 10 + name[i] - '0';
        if (number < 1 || number > 16) continue;
        if (blkdev_partition(found, number, offset, size) != 0) return -ENOENT;
        *dev = found;
        return 0;
    }
    return -ENODEV;
}
void blkdev_sync_all(void) {
    for (struct blkdev *dev = blkdev_list; dev; dev = dev->next) {
        if (dev->flush && dev->flush(dev) != 0)
            kprintf("sync: flush failed for %s\n", dev->name);
    }
}
