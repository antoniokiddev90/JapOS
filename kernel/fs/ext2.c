#include "kernel.h"

struct ext2_fs {
    struct blkdev *dev;
    uint64_t offset;
    uint64_t size;
    uint32_t block_size;
    uint32_t blocks_count;
    uint32_t inodes_count;
    uint32_t blocks_per_group;
    uint32_t inodes_per_group;
    uint32_t first_data_block;
    uint32_t groups;
    uint32_t inode_size;
    int refcount;
};
struct ext2_private {
    struct ext2_fs *fs;
    uint32_t ino;
};
struct ext2_inode_raw {
    uint16_t mode;
    uint16_t uid;
    uint32_t size;
    uint32_t atime;
    uint32_t ctime;
    uint32_t mtime;
    uint32_t dtime;
    uint16_t gid;
    uint16_t links;
    uint32_t blocks;
    uint32_t flags;
    uint32_t osd1;
    uint32_t block[15];
    uint32_t generation;
    uint32_t file_acl;
    uint32_t size_high;
    uint32_t faddr;
    uint8_t osd2[12];
};
static const struct inode_ops ext2_ops;

static int ext2_read_block(struct ext2_fs *fs, uint32_t block, void *buf) {
    return blkdev_read(fs->dev, fs->offset + (uint64_t)block * fs->block_size, buf, fs->block_size);
}
static int ext2_write_block(struct ext2_fs *fs, uint32_t block, const void *buf) {
    return blkdev_write(fs->dev, fs->offset + (uint64_t)block * fs->block_size, buf, fs->block_size);
}
static int ext2_read_group_desc(struct ext2_fs *fs, uint32_t group, uint8_t *desc) {
    uint64_t table = fs->block_size == 1024 ? 2048 : fs->block_size;
    return blkdev_read(fs->dev, fs->offset + table + (uint64_t)group * 32, desc, 32);
}
static int ext2_write_group_desc(struct ext2_fs *fs, uint32_t group, const uint8_t *desc) {
    uint64_t table = fs->block_size == 1024 ? 2048 : fs->block_size;
    return blkdev_write(fs->dev, fs->offset + table + (uint64_t)group * 32, desc, 32);
}
static void ext2_adjust_super(struct ext2_fs *fs, int free_blocks_delta, int free_inodes_delta) {
    uint8_t super[1024];
    if (blkdev_read(fs->dev, fs->offset + 1024, super, sizeof(super)) != 0) return;
    uint32_t free_blocks = *(uint32_t *)(super + 12);
    uint32_t free_inodes = *(uint32_t *)(super + 16);
    *(uint32_t *)(super + 12) = free_blocks + free_blocks_delta;
    *(uint32_t *)(super + 16) = free_inodes + free_inodes_delta;
    blkdev_write(fs->dev, fs->offset + 1024, super, sizeof(super));
}
static int ext2_read_raw(struct ext2_fs *fs, uint32_t ino, struct ext2_inode_raw *raw) {
    if (ino == 0 || ino > fs->inodes_count) return -EINVAL;
    uint32_t group = (ino - 1) / fs->inodes_per_group;
    uint32_t index = (ino - 1) % fs->inodes_per_group;
    uint8_t desc[32];
    if (ext2_read_group_desc(fs, group, desc) != 0) return -EIO;
    uint32_t table_block = *(uint32_t *)(desc + 8);
    uint64_t offset = fs->offset + (uint64_t)table_block * fs->block_size + (uint64_t)index * fs->inode_size;
    memset(raw, 0, sizeof(*raw));
    return blkdev_read(fs->dev, offset, raw, sizeof(*raw) < fs->inode_size ? sizeof(*raw) : fs->inode_size);
}
static int ext2_write_raw(struct ext2_fs *fs, uint32_t ino, const struct ext2_inode_raw *raw) {
    uint32_t group = (ino - 1) / fs->inodes_per_group;
    uint32_t index = (ino - 1) % fs->inodes_per_group;
    uint8_t desc[32];
    if (ext2_read_group_desc(fs, group, desc) != 0) return -EIO;
    uint32_t table_block = *(uint32_t *)(desc + 8);
    uint64_t offset = fs->offset + (uint64_t)table_block * fs->block_size + (uint64_t)index * fs->inode_size;
    return blkdev_write(fs->dev, offset, raw, sizeof(*raw) < fs->inode_size ? sizeof(*raw) : fs->inode_size);
}
static struct inode *ext2_make_inode(struct ext2_fs *fs, uint32_t ino) {
    struct ext2_inode_raw raw;
    if (ext2_read_raw(fs, ino, &raw) != 0) return NULL;
    if (raw.mode == 0) return NULL;
    struct inode *inode = inode_alloc(raw.mode, &ext2_ops);
    struct ext2_private *priv = kmalloc(sizeof(*priv));
    priv->fs = fs;
    priv->ino = ino;
    fs->refcount++;
    inode->private = priv;
    inode->ino = ino;
    inode->nlink = raw.links;
    inode->uid = raw.uid;
    inode->gid = raw.gid;
    inode->size = raw.size;
    if (S_ISREG(raw.mode)) inode->size |= (uint64_t)raw.size_high << 32;
    inode->atime = raw.atime;
    inode->mtime = raw.mtime;
    inode->ctime = raw.ctime;
    inode->dev_id = 4;
    return inode;
}
static uint32_t ext2_alloc_block(struct ext2_fs *fs) {
    uint8_t *bitmap = kmalloc(fs->block_size);
    for (uint32_t group = 0; group < fs->groups; group++) {
        uint8_t desc[32];
        if (ext2_read_group_desc(fs, group, desc) != 0) continue;
        uint32_t bitmap_block = *(uint32_t *)desc;
        if (ext2_read_block(fs, bitmap_block, bitmap) != 0) continue;
        for (uint32_t i = 0; i < fs->blocks_per_group; i++) {
            uint32_t block = fs->first_data_block + group * fs->blocks_per_group + i;
            if (block >= fs->blocks_count) break;
            if (!(bitmap[i / 8] & (1 << (i % 8)))) {
                bitmap[i / 8] |= 1 << (i % 8);
                ext2_write_block(fs, bitmap_block, bitmap);
                uint16_t free_count = *(uint16_t *)(desc + 12);
                if (free_count > 0) *(uint16_t *)(desc + 12) = free_count - 1;
                ext2_write_group_desc(fs, group, desc);
                ext2_adjust_super(fs, -1, 0);
                memset(bitmap, 0, fs->block_size);
                ext2_write_block(fs, block, bitmap);
                kfree(bitmap);
                return block;
            }
        }
    }
    kfree(bitmap);
    return 0;
}
static void ext2_free_block(struct ext2_fs *fs, uint32_t block) {
    if (block < fs->first_data_block || block >= fs->blocks_count) return;
    uint32_t relative = block - fs->first_data_block;
    uint32_t group = relative / fs->blocks_per_group;
    uint32_t index = relative % fs->blocks_per_group;
    uint8_t desc[32];
    if (ext2_read_group_desc(fs, group, desc) != 0) return;
    uint32_t bitmap_block = *(uint32_t *)desc;
    uint8_t *bitmap = kmalloc(fs->block_size);
    if (ext2_read_block(fs, bitmap_block, bitmap) == 0) {
        if (bitmap[index / 8] & (1 << (index % 8))) {
            bitmap[index / 8] &= ~(1 << (index % 8));
            ext2_write_block(fs, bitmap_block, bitmap);
            *(uint16_t *)(desc + 12) = *(uint16_t *)(desc + 12) + 1;
            ext2_write_group_desc(fs, group, desc);
            ext2_adjust_super(fs, 1, 0);
        }
    }
    kfree(bitmap);
}
static uint32_t ext2_alloc_inode(struct ext2_fs *fs, int is_dir) {
    uint8_t *bitmap = kmalloc(fs->block_size);
    for (uint32_t group = 0; group < fs->groups; group++) {
        uint8_t desc[32];
        if (ext2_read_group_desc(fs, group, desc) != 0) continue;
        uint32_t bitmap_block = *(uint32_t *)(desc + 4);
        if (ext2_read_block(fs, bitmap_block, bitmap) != 0) continue;
        for (uint32_t i = 0; i < fs->inodes_per_group; i++) {
            uint32_t ino = group * fs->inodes_per_group + i + 1;
            if (ino > fs->inodes_count) break;
            if (!(bitmap[i / 8] & (1 << (i % 8)))) {
                bitmap[i / 8] |= 1 << (i % 8);
                ext2_write_block(fs, bitmap_block, bitmap);
                uint16_t free_count = *(uint16_t *)(desc + 14);
                if (free_count > 0) *(uint16_t *)(desc + 14) = free_count - 1;
                if (is_dir) *(uint16_t *)(desc + 16) = *(uint16_t *)(desc + 16) + 1;
                ext2_write_group_desc(fs, group, desc);
                ext2_adjust_super(fs, 0, -1);
                kfree(bitmap);
                return ino;
            }
        }
    }
    kfree(bitmap);
    return 0;
}
static void ext2_free_inode_bitmap(struct ext2_fs *fs, uint32_t ino, int is_dir) {
    uint32_t group = (ino - 1) / fs->inodes_per_group;
    uint32_t index = (ino - 1) % fs->inodes_per_group;
    uint8_t desc[32];
    if (ext2_read_group_desc(fs, group, desc) != 0) return;
    uint32_t bitmap_block = *(uint32_t *)(desc + 4);
    uint8_t *bitmap = kmalloc(fs->block_size);
    if (ext2_read_block(fs, bitmap_block, bitmap) == 0) {
        bitmap[index / 8] &= ~(1 << (index % 8));
        ext2_write_block(fs, bitmap_block, bitmap);
        *(uint16_t *)(desc + 14) = *(uint16_t *)(desc + 14) + 1;
        if (is_dir && *(uint16_t *)(desc + 16) > 0) *(uint16_t *)(desc + 16) = *(uint16_t *)(desc + 16) - 1;
        ext2_write_group_desc(fs, group, desc);
        ext2_adjust_super(fs, 0, 1);
    }
    kfree(bitmap);
}
static uint32_t ext2_indirect_entry(struct ext2_fs *fs, uint32_t table_block, uint32_t index, int alloc, int *changed) {
    if (!table_block) return 0;
    uint32_t *entries = kmalloc(fs->block_size);
    if (ext2_read_block(fs, table_block, entries) != 0) {
        kfree(entries);
        return 0;
    }
    uint32_t result = entries[index];
    if (!result && alloc) {
        result = ext2_alloc_block(fs);
        if (result) {
            entries[index] = result;
            ext2_write_block(fs, table_block, entries);
            if (changed) *changed = 1;
        }
    }
    kfree(entries);
    return result;
}
static uint32_t ext2_bmap(struct ext2_fs *fs, struct ext2_inode_raw *raw, uint32_t index, int alloc) {
    uint32_t epb = fs->block_size / 4;
    if (index < 12) {
        if (!raw->block[index] && alloc) raw->block[index] = ext2_alloc_block(fs);
        return raw->block[index];
    }
    index -= 12;
    if (index < epb) {
        if (!raw->block[12] && alloc) raw->block[12] = ext2_alloc_block(fs);
        return ext2_indirect_entry(fs, raw->block[12], index, alloc, NULL);
    }
    index -= epb;
    if (index < epb * epb) {
        if (!raw->block[13] && alloc) raw->block[13] = ext2_alloc_block(fs);
        uint32_t second = ext2_indirect_entry(fs, raw->block[13], index / epb, alloc, NULL);
        return ext2_indirect_entry(fs, second, index % epb, alloc, NULL);
    }
    index -= epb * epb;
    if (!raw->block[14] && alloc) raw->block[14] = ext2_alloc_block(fs);
    uint32_t second = ext2_indirect_entry(fs, raw->block[14], index / (epb * epb), alloc, NULL);
    uint32_t third = ext2_indirect_entry(fs, second, (index / epb) % epb, alloc, NULL);
    return ext2_indirect_entry(fs, third, index % epb, alloc, NULL);
}
static uint32_t ext2_count_indirect(struct ext2_fs *fs, uint32_t table_block, int level) {
    if (!table_block) return 0;
    uint32_t *entries = kmalloc(fs->block_size);
    if (!entries) return 1;
    if (ext2_read_block(fs, table_block, entries) != 0) {
        kfree(entries);
        return 1;
    }
    uint32_t count = 1;
    uint32_t epb = fs->block_size / 4;
    for (uint32_t i = 0; i < epb; i++) {
        if (!entries[i]) continue;
        if (level == 1) count++;
        else count += ext2_count_indirect(fs, entries[i], level - 1);
    }
    kfree(entries);
    return count;
}
static void ext2_update_blocks(struct ext2_fs *fs, struct ext2_inode_raw *raw) {
    uint32_t count = 0;
    for (int i = 0; i < 12; i++) {
        if (raw->block[i]) count++;
    }
    count += ext2_count_indirect(fs, raw->block[12], 1);
    count += ext2_count_indirect(fs, raw->block[13], 2);
    count += ext2_count_indirect(fs, raw->block[14], 3);
    raw->blocks = count * (fs->block_size / 512);
}
static void ext2_free_indirect(struct ext2_fs *fs, uint32_t table_block, int level, uint32_t keep_blocks, uint32_t *seen) {
    if (!table_block) return;
    uint32_t epb = fs->block_size / 4;
    uint32_t *entries = kmalloc(fs->block_size);
    if (ext2_read_block(fs, table_block, entries) != 0) {
        kfree(entries);
        return;
    }
    int changed = 0;
    for (uint32_t i = 0; i < epb; i++) {
        if (!entries[i]) {
            if (level == 1) (*seen)++;
            else {
                uint32_t span = level == 2 ? epb : epb * epb;
                *seen += span;
            }
            continue;
        }
        if (level == 1) {
            if (*seen >= keep_blocks) {
                ext2_free_block(fs, entries[i]);
                entries[i] = 0;
                changed = 1;
            }
            (*seen)++;
        } else {
            ext2_free_indirect(fs, entries[i], level - 1, keep_blocks, seen);
            if (*seen <= keep_blocks && keep_blocks == 0) {
            }
            uint32_t span = level == 2 ? epb : epb * epb;
            if (*seen - span >= keep_blocks) {
                ext2_free_block(fs, entries[i]);
                entries[i] = 0;
                changed = 1;
            }
        }
    }
    if (changed) ext2_write_block(fs, table_block, entries);
    kfree(entries);
}
static void ext2_truncate_raw(struct ext2_fs *fs, struct ext2_inode_raw *raw, uint64_t new_size) {
    uint32_t keep = (uint32_t)((new_size + fs->block_size - 1) / fs->block_size);
    uint32_t seen = 0;
    for (int i = 0; i < 12; i++) {
        if (seen >= keep && raw->block[i]) {
            ext2_free_block(fs, raw->block[i]);
            raw->block[i] = 0;
        }
        seen++;
    }
    if (raw->block[12]) {
        ext2_free_indirect(fs, raw->block[12], 1, keep, &seen);
        if (keep <= 12) {
            ext2_free_block(fs, raw->block[12]);
            raw->block[12] = 0;
        }
    } else {
        seen += fs->block_size / 4;
    }
    if (raw->block[13]) {
        ext2_free_indirect(fs, raw->block[13], 2, keep, &seen);
        if (keep <= 12 + fs->block_size / 4) {
            ext2_free_block(fs, raw->block[13]);
            raw->block[13] = 0;
        }
    } else {
        seen += (fs->block_size / 4) * (fs->block_size / 4);
    }
    if (raw->block[14]) {
        ext2_free_indirect(fs, raw->block[14], 3, keep, &seen);
        if (keep == 0) {
            ext2_free_block(fs, raw->block[14]);
            raw->block[14] = 0;
        }
    }
    raw->size = (uint32_t)new_size;
    raw->size_high = (uint32_t)(new_size >> 32);
    ext2_update_blocks(fs, raw);
    raw->mtime = (uint32_t)wall_time_seconds();
}
static int ext2_read(struct file *f, void *buf, size_t len) {
    struct ext2_private *priv = f->inode->private;
    struct ext2_fs *fs = priv->fs;
    struct ext2_inode_raw raw;
    if (ext2_read_raw(fs, priv->ino, &raw) != 0) return -EIO;
    if (f->offset >= f->inode->size) return 0;
    if (len > f->inode->size - f->offset) len = (size_t)(f->inode->size - f->offset);
    uint8_t *out = buf;
    size_t done = 0;
    uint8_t *block_buf = kmalloc(fs->block_size);
    while (done < len) {
        uint64_t pos = f->offset + done;
        uint32_t block_index = (uint32_t)(pos / fs->block_size);
        uint32_t block_offset = (uint32_t)(pos % fs->block_size);
        uint32_t chunk = fs->block_size - block_offset;
        if (chunk > len - done) chunk = (uint32_t)(len - done);
        uint32_t block = ext2_bmap(fs, &raw, block_index, 0);
        if (!block) memset(out + done, 0, chunk);
        else {
            if (ext2_read_block(fs, block, block_buf) != 0) {
                kfree(block_buf);
                return -EIO;
            }
            memcpy(out + done, block_buf + block_offset, chunk);
        }
        done += chunk;
    }
    kfree(block_buf);
    f->offset += len;
    return (int)len;
}
static int ext2_write(struct file *f, const void *buf, size_t len) {
    struct ext2_private *priv = f->inode->private;
    struct ext2_fs *fs = priv->fs;
    struct ext2_inode_raw raw;
    if (ext2_read_raw(fs, priv->ino, &raw) != 0) return -EIO;
    if (f->flags & O_APPEND) f->offset = f->inode->size;
    const uint8_t *in = buf;
    size_t done = 0;
    uint8_t *block_buf = kmalloc(fs->block_size);
    while (done < len) {
        uint64_t pos = f->offset + done;
        uint32_t block_index = (uint32_t)(pos / fs->block_size);
        uint32_t block_offset = (uint32_t)(pos % fs->block_size);
        uint32_t chunk = fs->block_size - block_offset;
        if (chunk > len - done) chunk = (uint32_t)(len - done);
        uint32_t block = ext2_bmap(fs, &raw, block_index, 1);
        if (!block) {
            kfree(block_buf);
            return -ENOSPC;
        }
        if (chunk < fs->block_size) {
            if (ext2_read_block(fs, block, block_buf) != 0) memset(block_buf, 0, fs->block_size);
        }
        memcpy(block_buf + block_offset, in + done, chunk);
        if (ext2_write_block(fs, block, block_buf) != 0) {
            kfree(block_buf);
            return -EIO;
        }
        done += chunk;
    }
    kfree(block_buf);
    f->offset += len;
    if (f->offset > f->inode->size) f->inode->size = f->offset;
    raw.size = (uint32_t)f->inode->size;
    raw.size_high = (uint32_t)(f->inode->size >> 32);
    ext2_update_blocks(fs, &raw);
    raw.mtime = (uint32_t)wall_time_seconds();
    ext2_write_raw(fs, priv->ino, &raw);
    f->inode->mtime = raw.mtime;
    return (int)len;
}
struct dir_search {
    uint32_t ino;
    uint32_t block;
    uint32_t offset;
    uint32_t prev_offset;
    uint16_t rec_len;
    uint8_t type;
};
static int ext2_find_entry(struct ext2_fs *fs, struct ext2_inode_raw *dir_raw, const char *name,
                           struct dir_search *result) {
    size_t name_len = strlen(name);
    uint8_t *block_buf = kmalloc(fs->block_size);
    uint32_t blocks = (uint32_t)((dir_raw->size + fs->block_size - 1) / fs->block_size);
    for (uint32_t b = 0; b < blocks; b++) {
        uint32_t block = ext2_bmap(fs, dir_raw, b, 0);
        if (!block) continue;
        if (ext2_read_block(fs, block, block_buf) != 0) continue;
        uint32_t offset = 0;
        uint32_t prev = 0xffffffffU;
        while (offset + 8 <= fs->block_size) {
            uint32_t ino = *(uint32_t *)(block_buf + offset);
            uint16_t rec_len = *(uint16_t *)(block_buf + offset + 4);
            uint8_t entry_name_len = block_buf[offset + 6];
            if (rec_len < 8 || offset + rec_len > fs->block_size) break;
            if (ino && entry_name_len == name_len && memcmp(block_buf + offset + 8, name, name_len) == 0) {
                result->ino = ino;
                result->block = block;
                result->offset = offset;
                result->prev_offset = prev;
                result->rec_len = rec_len;
                result->type = block_buf[offset + 7];
                kfree(block_buf);
                return 0;
            }
            prev = offset;
            offset += rec_len;
        }
    }
    kfree(block_buf);
    return -ENOENT;
}
static uint8_t ext2_file_type(uint32_t mode) {
    if (S_ISDIR(mode)) return 2;
    if (S_ISREG(mode)) return 1;
    if (S_ISLNK(mode)) return 7;
    if (S_ISCHR(mode)) return 3;
    if (S_ISBLK(mode)) return 4;
    if (S_ISFIFO(mode)) return 5;
    return 0;
}
static int ext2_add_entry(struct ext2_fs *fs, uint32_t dir_ino, struct ext2_inode_raw *dir_raw,
                          const char *name, uint32_t child_ino, uint32_t child_mode) {
    size_t name_len = strlen(name);
    uint16_t needed = (uint16_t)((8 + name_len + 3) & ~3ULL);
    uint8_t *block_buf = kmalloc(fs->block_size);
    uint32_t blocks = (uint32_t)((dir_raw->size + fs->block_size - 1) / fs->block_size);
    for (uint32_t b = 0; b < blocks; b++) {
        uint32_t block = ext2_bmap(fs, dir_raw, b, 0);
        if (!block) continue;
        if (ext2_read_block(fs, block, block_buf) != 0) continue;
        uint32_t offset = 0;
        while (offset + 8 <= fs->block_size) {
            uint32_t ino = *(uint32_t *)(block_buf + offset);
            uint16_t rec_len = *(uint16_t *)(block_buf + offset + 4);
            uint8_t entry_name_len = block_buf[offset + 6];
            if (rec_len < 8 || offset + rec_len > fs->block_size) break;
            uint16_t actual = ino ? (uint16_t)((8 + entry_name_len + 3) & ~3ULL) : 0;
            if (rec_len - actual >= needed) {
                uint32_t new_offset = offset + actual;
                if (ino) *(uint16_t *)(block_buf + offset + 4) = actual;
                *(uint32_t *)(block_buf + new_offset) = child_ino;
                *(uint16_t *)(block_buf + new_offset + 4) = ino ? rec_len - actual : rec_len;
                block_buf[new_offset + 6] = (uint8_t)name_len;
                block_buf[new_offset + 7] = ext2_file_type(child_mode);
                memcpy(block_buf + new_offset + 8, name, name_len);
                ext2_write_block(fs, block, block_buf);
                kfree(block_buf);
                return 0;
            }
            offset += rec_len;
        }
    }
    uint32_t block = ext2_bmap(fs, dir_raw, blocks, 1);
    if (!block) {
        kfree(block_buf);
        return -ENOSPC;
    }
    memset(block_buf, 0, fs->block_size);
    *(uint32_t *)block_buf = child_ino;
    *(uint16_t *)(block_buf + 4) = (uint16_t)fs->block_size;
    block_buf[6] = (uint8_t)name_len;
    block_buf[7] = ext2_file_type(child_mode);
    memcpy(block_buf + 8, name, name_len);
    ext2_write_block(fs, block, block_buf);
    dir_raw->size += fs->block_size;
    ext2_update_blocks(fs, dir_raw);
    dir_raw->mtime = (uint32_t)wall_time_seconds();
    ext2_write_raw(fs, dir_ino, dir_raw);
    kfree(block_buf);
    return 0;
}
static int ext2_remove_entry(struct ext2_fs *fs, struct ext2_inode_raw *dir_raw, const char *name) {
    struct dir_search found;
    if (ext2_find_entry(fs, dir_raw, name, &found) != 0) return -ENOENT;
    uint8_t *block_buf = kmalloc(fs->block_size);
    if (ext2_read_block(fs, found.block, block_buf) != 0) {
        kfree(block_buf);
        return -EIO;
    }
    if (found.prev_offset != 0xffffffffU) {
        uint16_t prev_len = *(uint16_t *)(block_buf + found.prev_offset + 4);
        *(uint16_t *)(block_buf + found.prev_offset + 4) = prev_len + found.rec_len;
    } else {
        *(uint32_t *)(block_buf + found.offset) = 0;
    }
    ext2_write_block(fs, found.block, block_buf);
    kfree(block_buf);
    return 0;
}
static int ext2_readdir(struct file *f, uint64_t index, char *name, uint64_t *ino, uint8_t *type) {
    struct ext2_private *priv = f->inode->private;
    struct ext2_fs *fs = priv->fs;
    struct ext2_inode_raw raw;
    if (ext2_read_raw(fs, priv->ino, &raw) != 0) return -EIO;
    uint8_t *block_buf = kmalloc(fs->block_size);
    uint32_t blocks = (uint32_t)((raw.size + fs->block_size - 1) / fs->block_size);
    uint64_t current = 0;
    for (uint32_t b = 0; b < blocks; b++) {
        uint32_t block = ext2_bmap(fs, &raw, b, 0);
        if (!block) continue;
        if (ext2_read_block(fs, block, block_buf) != 0) continue;
        uint32_t offset = 0;
        while (offset + 8 <= fs->block_size) {
            uint32_t entry_ino = *(uint32_t *)(block_buf + offset);
            uint16_t rec_len = *(uint16_t *)(block_buf + offset + 4);
            uint8_t name_len = block_buf[offset + 6];
            if (rec_len < 8 || offset + rec_len > fs->block_size) break;
            if (entry_ino) {
                if (current == index) {
                    memcpy(name, block_buf + offset + 8, name_len);
                    name[name_len] = 0;
                    *ino = entry_ino;
                    uint8_t entry_type = block_buf[offset + 7];
                    *type = entry_type == 2 ? 4 : entry_type == 7 ? 10 : entry_type == 3 ? 2 :
                            entry_type == 4 ? 6 : entry_type == 5 ? 1 : 8;
                    kfree(block_buf);
                    return 0;
                }
                current++;
            }
            offset += rec_len;
        }
    }
    kfree(block_buf);
    return -1;
}
static struct inode *ext2_lookup(struct inode *dir, const char *name) {
    struct ext2_private *priv = dir->private;
    struct ext2_inode_raw raw;
    if (ext2_read_raw(priv->fs, priv->ino, &raw) != 0) return NULL;
    struct dir_search found;
    if (ext2_find_entry(priv->fs, &raw, name, &found) != 0) return NULL;
    return ext2_make_inode(priv->fs, found.ino);
}
static struct inode *ext2_create_common(struct inode *dir, const char *name, uint32_t mode, uint32_t *ino_out) {
    struct ext2_private *priv = dir->private;
    struct ext2_fs *fs = priv->fs;
    struct ext2_inode_raw dir_raw;
    if (ext2_read_raw(fs, priv->ino, &dir_raw) != 0) return NULL;
    struct dir_search found;
    if (ext2_find_entry(fs, &dir_raw, name, &found) == 0) return NULL;
    uint32_t ino = ext2_alloc_inode(fs, S_ISDIR(mode));
    if (!ino) return NULL;
    struct ext2_inode_raw raw;
    memset(&raw, 0, sizeof(raw));
    raw.mode = (uint16_t)mode;
    raw.uid = current_task ? (uint16_t)current_task->euid : 0;
    raw.gid = current_task ? (uint16_t)current_task->egid : 0;
    raw.links = S_ISDIR(mode) ? 2 : 1;
    raw.atime = raw.ctime = raw.mtime = (uint32_t)wall_time_seconds();
    ext2_write_raw(fs, ino, &raw);
    if (ext2_add_entry(fs, priv->ino, &dir_raw, name, ino, mode) != 0) {
        ext2_free_inode_bitmap(fs, ino, S_ISDIR(mode));
        return NULL;
    }
    if (ino_out) *ino_out = ino;
    return ext2_make_inode(fs, ino);
}
static struct inode *ext2_create(struct inode *dir, const char *name, uint32_t mode) {
    return ext2_create_common(dir, name, mode, NULL);
}
static int ext2_mkdir(struct inode *dir, const char *name, uint32_t mode) {
    uint32_t ino = 0;
    struct inode *child = ext2_create_common(dir, name, mode, &ino);
    if (!child) return -EEXIST;
    struct ext2_private *priv = dir->private;
    struct ext2_fs *fs = priv->fs;
    struct ext2_inode_raw raw;
    ext2_read_raw(fs, ino, &raw);
    uint32_t block = ext2_alloc_block(fs);
    raw.block[0] = block;
    raw.size = fs->block_size;
    raw.blocks = fs->block_size / 512;
    ext2_write_raw(fs, ino, &raw);
    uint8_t *block_buf = kmalloc(fs->block_size);
    memset(block_buf, 0, fs->block_size);
    *(uint32_t *)block_buf = ino;
    *(uint16_t *)(block_buf + 4) = 12;
    block_buf[6] = 1;
    block_buf[7] = 2;
    block_buf[8] = '.';
    *(uint32_t *)(block_buf + 12) = priv->ino;
    *(uint16_t *)(block_buf + 16) = (uint16_t)(fs->block_size - 12);
    block_buf[18] = 2;
    block_buf[19] = 2;
    block_buf[20] = '.';
    block_buf[21] = '.';
    ext2_write_block(fs, block, block_buf);
    kfree(block_buf);
    struct ext2_inode_raw dir_raw;
    ext2_read_raw(fs, priv->ino, &dir_raw);
    dir_raw.links++;
    ext2_write_raw(fs, priv->ino, &dir_raw);
    dir->nlink++;
    inode_put(child);
    return 0;
}
static int ext2_delete_inode(struct ext2_fs *fs, uint32_t ino) {
    struct ext2_inode_raw raw;
    if (ext2_read_raw(fs, ino, &raw) != 0) return -EIO;
    int is_dir = S_ISDIR(raw.mode);
    if (!(S_ISLNK(raw.mode) && raw.size < 60)) {
        ext2_truncate_raw(fs, &raw, 0);
    }
    memset(&raw, 0, sizeof(raw));
    raw.dtime = (uint32_t)wall_time_seconds();
    ext2_write_raw(fs, ino, &raw);
    ext2_free_inode_bitmap(fs, ino, is_dir);
    return 0;
}
static int ext2_unlink(struct inode *dir, const char *name) {
    struct ext2_private *priv = dir->private;
    struct ext2_fs *fs = priv->fs;
    struct ext2_inode_raw dir_raw;
    ext2_read_raw(fs, priv->ino, &dir_raw);
    struct dir_search found;
    if (ext2_find_entry(fs, &dir_raw, name, &found) != 0) return -ENOENT;
    struct ext2_inode_raw raw;
    ext2_read_raw(fs, found.ino, &raw);
    if (S_ISDIR(raw.mode)) return -EISDIR;
    ext2_remove_entry(fs, &dir_raw, name);
    if (raw.links > 0) raw.links--;
    ext2_write_raw(fs, found.ino, &raw);
    if (raw.links == 0) ext2_delete_inode(fs, found.ino);
    return 0;
}
static int ext2_rmdir(struct inode *dir, const char *name) {
    struct ext2_private *priv = dir->private;
    struct ext2_fs *fs = priv->fs;
    struct ext2_inode_raw dir_raw;
    ext2_read_raw(fs, priv->ino, &dir_raw);
    struct dir_search found;
    if (ext2_find_entry(fs, &dir_raw, name, &found) != 0) return -ENOENT;
    struct ext2_inode_raw raw;
    ext2_read_raw(fs, found.ino, &raw);
    if (!S_ISDIR(raw.mode)) return -ENOTDIR;
    uint8_t *block_buf = kmalloc(fs->block_size);
    uint32_t blocks = (raw.size + fs->block_size - 1) / fs->block_size;
    for (uint32_t b = 0; b < blocks; b++) {
        uint32_t block = ext2_bmap(fs, &raw, b, 0);
        if (!block) continue;
        ext2_read_block(fs, block, block_buf);
        uint32_t offset = 0;
        while (offset + 8 <= fs->block_size) {
            uint32_t entry_ino = *(uint32_t *)(block_buf + offset);
            uint16_t rec_len = *(uint16_t *)(block_buf + offset + 4);
            uint8_t name_len = block_buf[offset + 6];
            if (rec_len < 8) break;
            if (entry_ino && !(name_len == 1 && block_buf[offset + 8] == '.') &&
                !(name_len == 2 && block_buf[offset + 8] == '.' && block_buf[offset + 9] == '.')) {
                kfree(block_buf);
                return -ENOTEMPTY;
            }
            offset += rec_len;
        }
    }
    kfree(block_buf);
    ext2_remove_entry(fs, &dir_raw, name);
    ext2_read_raw(fs, priv->ino, &dir_raw);
    if (dir_raw.links > 2) dir_raw.links--;
    ext2_write_raw(fs, priv->ino, &dir_raw);
    if (dir->nlink > 2) dir->nlink--;
    ext2_delete_inode(fs, found.ino);
    return 0;
}
static int ext2_rename(struct inode *olddir, const char *oldname, struct inode *newdir, const char *newname) {
    struct ext2_private *old_priv = olddir->private;
    struct ext2_private *new_priv = newdir->private;
    struct ext2_fs *fs = old_priv->fs;
    struct ext2_inode_raw old_raw, new_raw;
    ext2_read_raw(fs, old_priv->ino, &old_raw);
    ext2_read_raw(fs, new_priv->ino, &new_raw);
    struct dir_search found;
    if (ext2_find_entry(fs, &old_raw, oldname, &found) != 0) return -ENOENT;
    struct ext2_inode_raw child_raw;
    ext2_read_raw(fs, found.ino, &child_raw);
    struct dir_search existing;
    if (ext2_find_entry(fs, &new_raw, newname, &existing) == 0) {
        if (S_ISDIR(child_raw.mode)) {
            int result = ext2_rmdir(newdir, newname);
            if (result != 0) return result;
        } else {
            int result = ext2_unlink(newdir, newname);
            if (result != 0) return result;
        }
        ext2_read_raw(fs, new_priv->ino, &new_raw);
        ext2_read_raw(fs, old_priv->ino, &old_raw);
    }
    int result = ext2_add_entry(fs, new_priv->ino, &new_raw, newname, found.ino, child_raw.mode);
    if (result != 0) return result;
    ext2_read_raw(fs, old_priv->ino, &old_raw);
    ext2_remove_entry(fs, &old_raw, oldname);
    if (S_ISDIR(child_raw.mode) && old_priv->ino != new_priv->ino) {
        uint8_t *block_buf = kmalloc(fs->block_size);
        uint32_t block = ext2_bmap(fs, &child_raw, 0, 0);
        if (block && ext2_read_block(fs, block, block_buf) == 0) {
            *(uint32_t *)(block_buf + 12) = new_priv->ino;
            ext2_write_block(fs, block, block_buf);
        }
        kfree(block_buf);
        ext2_read_raw(fs, old_priv->ino, &old_raw);
        if (old_raw.links > 2) old_raw.links--;
        ext2_write_raw(fs, old_priv->ino, &old_raw);
        ext2_read_raw(fs, new_priv->ino, &new_raw);
        new_raw.links++;
        ext2_write_raw(fs, new_priv->ino, &new_raw);
    }
    return 0;
}
static int ext2_link(struct inode *dir, const char *name, struct inode *target) {
    struct ext2_private *priv = dir->private;
    struct ext2_private *target_priv = target->private;
    if (!target_priv || target_priv->fs != priv->fs) return -EXDEV;
    if (S_ISDIR(target->mode)) return -EPERM;
    struct ext2_inode_raw dir_raw;
    ext2_read_raw(priv->fs, priv->ino, &dir_raw);
    struct dir_search found;
    if (ext2_find_entry(priv->fs, &dir_raw, name, &found) == 0) return -EEXIST;
    int result = ext2_add_entry(priv->fs, priv->ino, &dir_raw, name, target_priv->ino, target->mode);
    if (result != 0) return result;
    struct ext2_inode_raw raw;
    ext2_read_raw(priv->fs, target_priv->ino, &raw);
    raw.links++;
    ext2_write_raw(priv->fs, target_priv->ino, &raw);
    target->nlink = raw.links;
    return 0;
}
static int ext2_symlink(struct inode *dir, const char *name, const char *target) {
    uint32_t ino = 0;
    struct inode *child = ext2_create_common(dir, name, S_IFLNK | 0777, &ino);
    if (!child) return -EEXIST;
    struct ext2_private *priv = dir->private;
    struct ext2_fs *fs = priv->fs;
    struct ext2_inode_raw raw;
    ext2_read_raw(fs, ino, &raw);
    size_t len = strlen(target);
    raw.size = (uint32_t)len;
    if (len < 60) {
        memcpy(raw.block, target, len);
        raw.blocks = 0;
    } else {
        uint32_t block = ext2_alloc_block(fs);
        raw.block[0] = block;
        raw.blocks = fs->block_size / 512;
        uint8_t *block_buf = kmalloc(fs->block_size);
        memset(block_buf, 0, fs->block_size);
        memcpy(block_buf, target, len < fs->block_size ? len : fs->block_size);
        ext2_write_block(fs, block, block_buf);
        kfree(block_buf);
    }
    ext2_write_raw(fs, ino, &raw);
    inode_put(child);
    return 0;
}
static int ext2_readlink(struct inode *inode, char *buf, size_t size) {
    struct ext2_private *priv = inode->private;
    struct ext2_inode_raw raw;
    ext2_read_raw(priv->fs, priv->ino, &raw);
    size_t len = raw.size;
    if (len >= size) len = size - 1;
    if (raw.size < 60) {
        memcpy(buf, raw.block, len);
    } else {
        uint8_t *block_buf = kmalloc(priv->fs->block_size);
        ext2_read_block(priv->fs, raw.block[0], block_buf);
        memcpy(buf, block_buf, len);
        kfree(block_buf);
    }
    buf[len] = 0;
    return (int)len;
}
static int ext2_truncate(struct inode *inode, uint64_t len) {
    struct ext2_private *priv = inode->private;
    struct ext2_inode_raw raw;
    ext2_read_raw(priv->fs, priv->ino, &raw);
    if (len < inode->size) ext2_truncate_raw(priv->fs, &raw, len);
    else {
        raw.size = (uint32_t)len;
        raw.size_high = (uint32_t)(len >> 32);
        raw.mtime = (uint32_t)wall_time_seconds();
    }
    ext2_write_raw(priv->fs, priv->ino, &raw);
    inode->size = len;
    inode->mtime = raw.mtime;
    return 0;
}
static int ext2_chmod(struct inode *inode, uint32_t mode) {
    struct ext2_private *priv = inode->private;
    struct ext2_inode_raw raw;
    ext2_read_raw(priv->fs, priv->ino, &raw);
    raw.mode = (raw.mode & S_IFMT) | (mode & 07777);
    raw.ctime = (uint32_t)wall_time_seconds();
    ext2_write_raw(priv->fs, priv->ino, &raw);
    inode->mode = raw.mode;
    return 0;
}
static int ext2_chown(struct inode *inode, uint32_t uid, uint32_t gid) {
    struct ext2_private *priv = inode->private;
    struct ext2_inode_raw raw;
    ext2_read_raw(priv->fs, priv->ino, &raw);
    if (uid != 0xffffffffU) raw.uid = (uint16_t)uid;
    if (gid != 0xffffffffU) raw.gid = (uint16_t)gid;
    raw.ctime = (uint32_t)wall_time_seconds();
    ext2_write_raw(priv->fs, priv->ino, &raw);
    inode->uid = raw.uid;
    inode->gid = raw.gid;
    return 0;
}
static void ext2_release(struct inode *inode) {
    struct ext2_private *priv = inode->private;
    if (priv) {
        if (--priv->fs->refcount <= 0) kfree(priv->fs);
        kfree(priv);
    }
    kfree(inode);
}
static const struct inode_ops ext2_ops = {
    .read = ext2_read,
    .write = ext2_write,
    .readdir = ext2_readdir,
    .lookup = ext2_lookup,
    .create = ext2_create,
    .mkdir = ext2_mkdir,
    .unlink = ext2_unlink,
    .rmdir = ext2_rmdir,
    .rename = ext2_rename,
    .link = ext2_link,
    .symlink = ext2_symlink,
    .readlink = ext2_readlink,
    .truncate = ext2_truncate,
    .chmod = ext2_chmod,
    .chown = ext2_chown,
    .release = ext2_release
};
struct inode *ext2_mount(struct blkdev *dev) {
    return ext2_mount_at(dev, 0, dev ? dev->sectors * dev->sector_size : 0);
}
struct inode *ext2_mount_at(struct blkdev *dev, uint64_t offset, uint64_t size) {
    uint8_t super[1024];
    if (!dev || size < 2048 || blkdev_read(dev, offset + 1024, super, sizeof(super)) != 0) return NULL;
    if (*(uint16_t *)(super + 56) != 0xef53) return NULL;
    uint32_t blocks_count = *(uint32_t *)(super + 4);
    uint32_t first_data_block = *(uint32_t *)(super + 20);
    uint32_t log_block_size = *(uint32_t *)(super + 24);
    uint32_t blocks_per_group = *(uint32_t *)(super + 32);
    uint32_t inodes_per_group = *(uint32_t *)(super + 40);
    if (log_block_size > 2 || !blocks_per_group || !inodes_per_group ||
        blocks_count <= first_data_block) return NULL;
    struct ext2_fs *fs = kmalloc(sizeof(*fs));
    memset(fs, 0, sizeof(*fs));
    fs->dev = dev;
    fs->offset = offset;
    fs->size = size;
    fs->inodes_count = *(uint32_t *)(super + 0);
    fs->blocks_count = blocks_count;
    fs->first_data_block = first_data_block;
    fs->block_size = 1024U << log_block_size;
    fs->blocks_per_group = blocks_per_group;
    fs->inodes_per_group = inodes_per_group;
    uint32_t rev = *(uint32_t *)(super + 76);
    fs->inode_size = rev >= 1 ? *(uint16_t *)(super + 88) : 128;
    if (fs->inode_size < 128) fs->inode_size = 128;
    if ((uint64_t)fs->blocks_count * fs->block_size > size + fs->block_size) {
        kfree(fs);
        return NULL;
    }
    fs->groups = (fs->blocks_count - fs->first_data_block + fs->blocks_per_group - 1) / fs->blocks_per_group;
    fs->refcount = 0;
    struct inode *root = ext2_make_inode(fs, 2);
    if (!root) {
        kfree(fs);
        return NULL;
    }
    kprintf("ext2: mounted %s block_size=%u blocks=%u inodes=%u groups=%u\n",
            dev->name, fs->block_size, fs->blocks_count, fs->inodes_count, fs->groups);
    return root;
}
int ext2_umount(struct inode *root) {
    (void)root;
    return 0;
}
