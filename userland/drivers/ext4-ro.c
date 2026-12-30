#include "fs-common.h"

#define EXT4_SUPER_OFFSET 1024
#define EXT4_MAGIC 0xef53
#define EXT4_FEATURE_INCOMPAT_FILETYPE 0x0002
#define EXT4_FEATURE_INCOMPAT_RECOVER 0x0004
#define EXT4_FEATURE_INCOMPAT_EXTENTS 0x0040
#define EXT4_FEATURE_INCOMPAT_64BIT 0x0080
#define EXT4_FEATURE_INCOMPAT_FLEX_BG 0x0200
#define EXT4_FEATURE_INCOMPAT_CSUM_SEED 0x2000
#define EXT4_FEATURE_INCOMPAT_LARGEDIR 0x4000
#define EXT4_INODE_EXTENTS 0x00080000U
#define EXT4_INODE_INDEX 0x00001000U
#define EXT4_INODE_INLINE_DATA 0x10000000U
#define EXT4_INODE_ENCRYPTED 0x00000800U
#define EXT4_EXTENT_MAGIC 0xf30a

struct ext4_node {
    uint32_t ino;
    uint32_t mode;
    uint32_t flags;
    uint64_t size;
    uint8_t block[60];
};

static int vol_fd = -1;
static uint64_t vol_offset;
static uint32_t block_size;
static uint32_t inode_size;
static uint32_t inodes_per_group;
static uint32_t desc_size;
static uint64_t blocks_count;
static uint32_t feature_incompat;
static uint64_t gdt_offset;
static char cache_path[JMOD_PATH_MAX];
static struct ext4_node cache_node;
static int cache_valid;

static int read_block(uint64_t block, uint8_t *buf) {
    if (block >= blocks_count) return -EIO;
    return fs_dev_read(vol_fd, vol_offset + block * block_size, buf, block_size);
}
static int read_inode(uint32_t ino, struct ext4_node *node) {
    if (ino == 0) return -EINVAL;
    uint32_t group = (ino - 1) / inodes_per_group;
    uint32_t index = (ino - 1) % inodes_per_group;
    uint8_t *desc = malloc(desc_size);
    if (!desc) return -ENOMEM;
    int result = fs_dev_read(vol_fd, vol_offset + gdt_offset + (uint64_t)group * desc_size,
                             desc, desc_size);
    if (result != 0) {
        free(desc);
        return result;
    }
    uint64_t table = fs_rd32le(desc + 8);
    if (desc_size >= 64) table |= (uint64_t)fs_rd32le(desc + 40) << 32;
    free(desc);
    uint8_t *raw = malloc(inode_size);
    if (!raw) return -ENOMEM;
    result = fs_dev_read(vol_fd,
                         vol_offset + table * block_size + (uint64_t)index * inode_size,
                         raw, inode_size);
    if (result != 0) {
        free(raw);
        return result;
    }
    memset(node, 0, sizeof(*node));
    node->ino = ino;
    node->mode = fs_rd16le(raw);
    node->flags = fs_rd32le(raw + 32);
    node->size = fs_rd32le(raw + 4);
    if (S_ISREG(node->mode) && inode_size >= 128)
        node->size |= (uint64_t)fs_rd32le(raw + 108) << 32;
    memcpy(node->block, raw + 40, sizeof(node->block));
    free(raw);
    if (node->mode == 0) return -ENOENT;
    return 0;
}

static int extent_map(const uint8_t *tree, uint32_t logical, uint64_t *physical,
                      int *uninitialized, int depth_left, uint32_t capacity) {
    if (fs_rd16le(tree) != EXT4_EXTENT_MAGIC) return -EIO;
    uint32_t entries = fs_rd16le(tree + 2);
    uint32_t max_entries = fs_rd16le(tree + 4);
    uint32_t depth = fs_rd16le(tree + 6);
    if (entries > max_entries || max_entries > capacity) return -EIO;
    if (depth == 0) {
        for (uint32_t i = 0; i < entries; i++) {
            const uint8_t *extent = tree + 12 + i * 12;
            uint32_t first = fs_rd32le(extent);
            uint32_t length = fs_rd16le(extent + 4);
            int uninit = 0;
            if (length > 32768) {
                length -= 32768;
                uninit = 1;
            }
            if (logical >= first && logical < first + length) {
                *physical = ((uint64_t)fs_rd16le(extent + 6) << 32) |
                            fs_rd32le(extent + 8);
                *physical += logical - first;
                *uninitialized = uninit;
                return 0;
            }
        }
        *physical = 0;
        *uninitialized = 0;
        return 0;
    }
    if (depth_left <= 0 || entries == 0) return -EIO;
    const uint8_t *chosen = NULL;
    for (uint32_t i = 0; i < entries; i++) {
        const uint8_t *index_entry = tree + 12 + i * 12;
        if (fs_rd32le(index_entry) <= logical) chosen = index_entry;
        else break;
    }
    if (!chosen) {
        *physical = 0;
        *uninitialized = 0;
        return 0;
    }
    uint64_t leaf = ((uint64_t)fs_rd16le(chosen + 8) << 32) | fs_rd32le(chosen + 4);
    uint8_t *block = malloc(block_size);
    if (!block) return -ENOMEM;
    int result = read_block(leaf, block);
    if (result == 0)
        result = extent_map(block, logical, physical, uninitialized, depth_left - 1,
                            (block_size - 12) / 12);
    free(block);
    return result;
}
static int indirect_map(const struct ext4_node *node, uint32_t logical, uint64_t *physical) {
    *physical = 0;
    uint32_t per_block = block_size / 4;
    if (logical < 12) {
        *physical = fs_rd32le(node->block + logical * 4);
        return 0;
    }
    logical -= 12;
    uint32_t levels;
    uint32_t index_path[3];
    if (logical < per_block) {
        levels = 1;
        index_path[0] = logical;
    } else if ((uint64_t)logical - per_block < (uint64_t)per_block * per_block) {
        levels = 2;
        logical -= per_block;
        index_path[0] = logical / per_block;
        index_path[1] = logical % per_block;
    } else {
        uint64_t rest = (uint64_t)logical - per_block - (uint64_t)per_block * per_block;
        if (rest >= (uint64_t)per_block * per_block * per_block) return -EIO;
        levels = 3;
        index_path[0] = (uint32_t)(rest / ((uint64_t)per_block * per_block));
        index_path[1] = (uint32_t)((rest / per_block) % per_block);
        index_path[2] = (uint32_t)(rest % per_block);
    }
    uint64_t block = fs_rd32le(node->block + (11 + levels) * 4);
    uint8_t *buffer = malloc(block_size);
    if (!buffer) return -ENOMEM;
    int result = 0;
    for (uint32_t level = 0; level < levels; level++) {
        if (block == 0) {
            *physical = 0;
            break;
        }
        result = read_block(block, buffer);
        if (result != 0) break;
        block = fs_rd32le(buffer + index_path[level] * 4);
        if (level == levels - 1) *physical = block;
    }
    free(buffer);
    return result;
}
static int block_map(const struct ext4_node *node, uint32_t logical, uint64_t *physical,
                     int *uninitialized) {
    *uninitialized = 0;
    if (node->flags & EXT4_INODE_EXTENTS)
        return extent_map(node->block, logical, physical, uninitialized, 5, 4);
    return indirect_map(node, logical, physical);
}
static int read_node_block(const struct ext4_node *node, uint32_t logical, uint8_t *buf) {
    uint64_t physical = 0;
    int uninitialized = 0;
    int result = block_map(node, logical, &physical, &uninitialized);
    if (result != 0) return result;
    if (physical == 0 || uninitialized) {
        memset(buf, 0, block_size);
        return 0;
    }
    return read_block(physical, buf);
}

struct dir_scan {
    const char *want;
    uint64_t want_index;
    uint64_t seen;
    uint32_t ino;
    uint8_t file_type;
    char name[FS_NAME_MAX];
    int found;
};
static int scan_directory(const struct ext4_node *dir, struct dir_scan *scan) {
    uint8_t *block = malloc(block_size);
    if (!block) return -ENOMEM;
    uint64_t dir_blocks = (dir->size + block_size - 1) / block_size;
    if (dir_blocks > 1048576) dir_blocks = 1048576;
    int indexed = (dir->flags & EXT4_INODE_INDEX) != 0;
    int result = -ENOENT;
    for (uint64_t logical = 0; logical < dir_blocks; logical++) {
        result = read_node_block(dir, (uint32_t)logical, block);
        if (result != 0) break;
        result = -ENOENT;
        uint32_t at = 0;
        int entries_here = 0;
        while (at + 8 <= block_size) {
            uint32_t ino = fs_rd32le(block + at);
            uint32_t rec_len = fs_rd16le(block + at + 4);
            uint32_t name_len;
            uint8_t file_type = 0;
            if (feature_incompat & EXT4_FEATURE_INCOMPAT_FILETYPE) {
                name_len = block[at + 6];
                file_type = block[at + 7];
            } else {
                name_len = fs_rd16le(block + at + 6);
            }
            if (rec_len < 8 || rec_len % 4 != 0 || at + rec_len > block_size) break;
            if (ino == 0 && rec_len == block_size && name_len == 0) break;
            if (indexed && logical == 0 && entries_here >= 2) break;
            entries_here++;
            if (ino != 0 && name_len > 0 && 8 + name_len <= rec_len) {
                char name[FS_NAME_MAX];
                uint32_t count = name_len;
                if (count >= FS_NAME_MAX) count = FS_NAME_MAX - 1;
                memcpy(name, block + at + 8, count);
                name[count] = 0;
                if (strcmp(name, ".") != 0 && strcmp(name, "..") != 0) {
                    if (scan->want) {
                        if (strcmp(scan->want, name) == 0) {
                            scan->ino = ino;
                            scan->file_type = file_type;
                            strncpy(scan->name, name, sizeof(scan->name) - 1);
                            scan->found = 1;
                            free(block);
                            return 0;
                        }
                    } else {
                        if (scan->seen == scan->want_index) {
                            scan->ino = ino;
                            scan->file_type = file_type;
                            strncpy(scan->name, name, sizeof(scan->name) - 1);
                            scan->found = 1;
                            free(block);
                            return 0;
                        }
                        scan->seen++;
                    }
                }
            }
            at += rec_len;
        }
    }
    free(block);
    return result;
}

static int resolve_path(const char *path, struct ext4_node *out) {
    if (vol_fd < 0) return -ENODEV;
    if (cache_valid && strcmp(cache_path, path) == 0) {
        *out = cache_node;
        return 0;
    }
    struct ext4_node node;
    int result = read_inode(2, &node);
    if (result != 0) return result;
    size_t pos = 0;
    char component[FS_NAME_MAX];
    for (;;) {
        int step = fs_path_component(path, &pos, component, sizeof(component));
        if (step < 0) return step;
        if (step == 0) break;
        if (strcmp(component, ".") == 0) continue;
        if (strcmp(component, "..") == 0) return -EINVAL;
        if (S_ISLNK(node.mode)) return -ELOOP;
        if (!S_ISDIR(node.mode)) return -ENOTDIR;
        struct dir_scan scan;
        memset(&scan, 0, sizeof(scan));
        scan.want = component;
        result = scan_directory(&node, &scan);
        if (result != 0) return result;
        result = read_inode(scan.ino, &node);
        if (result != 0) return result;
    }
    strncpy(cache_path, path, sizeof(cache_path) - 1);
    cache_path[sizeof(cache_path) - 1] = 0;
    cache_node = node;
    cache_valid = 1;
    *out = node;
    return 0;
}

static int try_mount_at(int fd, uint64_t offset) {
    uint8_t super[1024];
    if (fs_dev_read(fd, offset + EXT4_SUPER_OFFSET, super, sizeof(super)) != 0)
        return -EIO;
    if (fs_rd16le(super + 56) != EXT4_MAGIC) return -EINVAL;
    uint32_t log_block_size = fs_rd32le(super + 24);
    if (log_block_size > 6) return -EINVAL;
    uint32_t bsize = 1024U << log_block_size;
    uint32_t blocks_per_group = fs_rd32le(super + 32);
    uint32_t ipg = fs_rd32le(super + 40);
    uint32_t rev_level = fs_rd32le(super + 76);
    uint32_t isize = rev_level >= 1 ? fs_rd16le(super + 88) : 128;
    uint32_t incompat = fs_rd32le(super + 96);
    uint64_t blocks = fs_rd32le(super + 4);
    if (incompat & EXT4_FEATURE_INCOMPAT_64BIT)
        blocks |= (uint64_t)fs_rd32le(super + 336) << 32;
    uint32_t supported = EXT4_FEATURE_INCOMPAT_FILETYPE | EXT4_FEATURE_INCOMPAT_EXTENTS |
                         EXT4_FEATURE_INCOMPAT_64BIT | EXT4_FEATURE_INCOMPAT_FLEX_BG |
                         EXT4_FEATURE_INCOMPAT_CSUM_SEED | EXT4_FEATURE_INCOMPAT_LARGEDIR;
    if (incompat & EXT4_FEATURE_INCOMPAT_RECOVER) {
        jmod_log("filesystem needs journal recovery, refusing read-only mount");
        return -EINVAL;
    }
    if (incompat & ~supported) {
        char message[128];
        snprintf(message, sizeof(message),
                 "unsupported incompat features 0x%x, refusing mount",
                 incompat & ~supported);
        jmod_log(message);
        return -EINVAL;
    }
    if (blocks_per_group == 0 || ipg == 0 || blocks == 0) return -EINVAL;
    if (!fs_is_power2(isize) || isize < 128 || isize > bsize) return -EINVAL;
    uint32_t dsize = 32;
    if (incompat & EXT4_FEATURE_INCOMPAT_64BIT) {
        dsize = fs_rd16le(super + 254);
        if (dsize < 32 || dsize > 4096 || !fs_is_power2(dsize)) return -EINVAL;
    }
    uint64_t device_size = fs_dev_size(fd);
    if (device_size != 0 && offset + blocks * bsize > device_size + bsize)
        return -EINVAL;
    int saved_fd = vol_fd;
    uint64_t saved_offset = vol_offset;
    uint32_t saved_block_size = block_size;
    uint32_t saved_inode_size = inode_size;
    uint32_t saved_ipg = inodes_per_group;
    uint32_t saved_desc_size = desc_size;
    uint64_t saved_blocks = blocks_count;
    uint32_t saved_incompat = feature_incompat;
    uint64_t saved_gdt = gdt_offset;
    vol_fd = fd;
    vol_offset = offset;
    block_size = bsize;
    inode_size = isize;
    inodes_per_group = ipg;
    desc_size = dsize;
    blocks_count = blocks;
    feature_incompat = incompat;
    gdt_offset = bsize == 1024 ? 2048 : bsize;
    struct ext4_node root;
    int result = read_inode(2, &root);
    if (result != 0 || !S_ISDIR(root.mode)) {
        vol_fd = saved_fd;
        vol_offset = saved_offset;
        block_size = saved_block_size;
        inode_size = saved_inode_size;
        inodes_per_group = saved_ipg;
        desc_size = saved_desc_size;
        blocks_count = saved_blocks;
        feature_incompat = saved_incompat;
        gdt_offset = saved_gdt;
        return result != 0 ? result : -EINVAL;
    }
    cache_valid = 0;
    char message[224];
    snprintf(message, sizeof(message),
             "mounted read-only offset=%llu block=%u inode=%u blocks=%llu extents=%d",
             (unsigned long long)offset, block_size, inode_size,
             (unsigned long long)blocks_count,
             (feature_incompat & EXT4_FEATURE_INCOMPAT_EXTENTS) != 0);
    jmod_log(message);
    return 0;
}
static int ext4_mount(const char *source) {
    int fd = open(source, O_RDONLY);
    if (fd < 0) return -errno;
    uint64_t candidates[16];
    int count = fs_partition_candidates(fd, candidates, 16);
    int saved_fd = vol_fd;
    for (int i = 0; i < count; i++) {
        if (try_mount_at(fd, candidates[i]) == 0) {
            if (saved_fd >= 0 && saved_fd != fd) close(saved_fd);
            return 0;
        }
    }
    close(fd);
    jmod_log("no ext2/ext3/ext4 volume found (invalid images are refused)");
    return -EINVAL;
}
static int ext4_lookup(const char *path, uint32_t *mode, uint64_t *size) {
    struct ext4_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    if (S_ISLNK(node.mode)) return -ELOOP;
    if (!S_ISREG(node.mode) && !S_ISDIR(node.mode)) return -EOPNOTSUPP;
    if (node.flags & (EXT4_INODE_INLINE_DATA | EXT4_INODE_ENCRYPTED))
        return -EOPNOTSUPP;
    *mode = (node.mode & S_IFMT) | (node.mode & 0555);
    *size = S_ISDIR(node.mode) ? 0 : node.size;
    return 0;
}
static int ext4_readdir(const char *path, uint64_t index, char *name, uint32_t *type,
                        uint64_t *ino) {
    struct ext4_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    if (!S_ISDIR(node.mode)) return -ENOTDIR;
    struct dir_scan scan;
    memset(&scan, 0, sizeof(scan));
    scan.want_index = index;
    result = scan_directory(&node, &scan);
    if (result != 0) return result;
    strncpy(name, scan.name, FS_NAME_MAX - 1);
    name[FS_NAME_MAX - 1] = 0;
    if (scan.file_type != 0) {
        *type = scan.file_type;
    } else {
        struct ext4_node child;
        if (read_inode(scan.ino, &child) == 0)
            *type = S_ISDIR(child.mode) ? FS_DT_DIR
                    : S_ISLNK(child.mode) ? FS_DT_LNK
                                          : FS_DT_REG;
        else
            *type = FS_DT_REG;
    }
    *ino = scan.ino;
    return 0;
}
static int ext4_read(const char *path, uint64_t offset, uint8_t *data, uint32_t len) {
    struct ext4_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    if (S_ISLNK(node.mode)) return -ELOOP;
    if (S_ISDIR(node.mode)) return -EISDIR;
    if (!S_ISREG(node.mode)) return -EOPNOTSUPP;
    if (node.flags & (EXT4_INODE_INLINE_DATA | EXT4_INODE_ENCRYPTED))
        return -EOPNOTSUPP;
    if (offset >= node.size) return 0;
    if (len > node.size - offset) len = (uint32_t)(node.size - offset);
    uint8_t *block = malloc(block_size);
    if (!block) return -ENOMEM;
    uint32_t done = 0;
    while (done < len) {
        uint64_t at = offset + done;
        uint32_t logical = (uint32_t)(at / block_size);
        uint32_t within = (uint32_t)(at % block_size);
        result = read_node_block(&node, logical, block);
        if (result != 0) break;
        uint32_t chunk = block_size - within;
        if (chunk > len - done) chunk = len - done;
        memcpy(data + done, block + within, chunk);
        done += chunk;
    }
    free(block);
    if (done == 0 && result != 0) return result;
    return (int)done;
}

static const struct fs_ops ext4_ops = {
    .type_name = "ext4-ro",
    .mount = ext4_mount,
    .lookup = ext4_lookup,
    .readdir = ext4_readdir,
    .read = ext4_read,
};
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return fs_serve(&ext4_ops);
}
