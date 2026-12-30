#include "fs-common.h"

#define EXFAT_ATTR_DIRECTORY 0x0010
#define EXFAT_CHAIN_CACHE_MAX 4194304U

struct exfat_node {
    uint32_t first_cluster;
    uint64_t size;
    uint64_t valid_size;
    int is_dir;
    int contiguous;
};

static int vol_fd = -1;
static uint64_t vol_offset;
static uint32_t bytes_per_sector;
static uint32_t cluster_bytes;
static uint32_t fat_offset_sector;
static uint32_t heap_offset_sector;
static uint32_t cluster_count;
static uint32_t root_cluster;
static uint8_t *fat_cache;
static uint32_t fat_cache_sector;
static int fat_cache_valid;
static char cache_path[JMOD_PATH_MAX];
static struct exfat_node cache_node;
static int cache_valid;
static uint32_t *chain_cache;
static uint32_t chain_cache_first;
static uint32_t chain_cache_count;
static uint32_t chain_cache_capacity;

static uint64_t cluster_offset(uint32_t cluster) {
    uint64_t sector = (uint64_t)heap_offset_sector +
                      (uint64_t)(cluster - 2) * (cluster_bytes / bytes_per_sector);
    return vol_offset + sector * bytes_per_sector;
}
static int cluster_valid(uint32_t cluster) {
    return cluster >= 2 && cluster < cluster_count + 2;
}
static int fat_next(uint32_t cluster, uint32_t *next) {
    uint64_t at = (uint64_t)fat_offset_sector * bytes_per_sector + (uint64_t)cluster * 4;
    uint32_t sector = (uint32_t)(at / bytes_per_sector);
    uint32_t within = (uint32_t)(at % bytes_per_sector);
    if (!fat_cache_valid || fat_cache_sector != sector) {
        int result = fs_dev_read(vol_fd, vol_offset + (uint64_t)sector * bytes_per_sector,
                                 fat_cache, bytes_per_sector);
        if (result != 0) return result;
        fat_cache_sector = sector;
        fat_cache_valid = 1;
    }
    *next = fs_rd32le(fat_cache + within);
    return 0;
}

struct dir_reader {
    struct exfat_node dir;
    uint32_t cluster;
    uint32_t cluster_index;
    uint32_t within;
    uint8_t *buffer;
    int ended;
};
static int dir_reader_next(struct dir_reader *reader, uint8_t entry[32]) {
    if (reader->ended) return 0;
    if (reader->dir.first_cluster == 0) {
        reader->ended = 1;
        return 0;
    }
    if (reader->cluster == 0) {
        reader->cluster = reader->dir.first_cluster;
        reader->cluster_index = 0;
        reader->within = 0;
        if (!cluster_valid(reader->cluster)) return -EIO;
        int result = fs_dev_read(vol_fd, cluster_offset(reader->cluster),
                                 reader->buffer, cluster_bytes);
        if (result != 0) return result;
    }
    if (reader->within + 32 > cluster_bytes) {
        uint32_t next;
        uint64_t dir_clusters = (reader->dir.size + cluster_bytes - 1) / cluster_bytes;
        if (reader->dir.contiguous) {
            if (reader->cluster_index + 1 >= dir_clusters) {
                reader->ended = 1;
                return 0;
            }
            next = reader->cluster + 1;
        } else {
            int result = fat_next(reader->cluster, &next);
            if (result != 0) return result;
            if (next >= 0xfffffff8U) {
                reader->ended = 1;
                return 0;
            }
        }
        if (!cluster_valid(next)) return -EIO;
        if (reader->cluster_index > cluster_count + 2) return -EIO;
        reader->cluster = next;
        reader->cluster_index++;
        reader->within = 0;
        int result = fs_dev_read(vol_fd, cluster_offset(reader->cluster),
                                 reader->buffer, cluster_bytes);
        if (result != 0) return result;
    }
    memcpy(entry, reader->buffer + reader->within, 32);
    reader->within += 32;
    return 1;
}

struct dir_scan {
    const char *want;
    uint64_t want_index;
    uint64_t seen;
    struct exfat_node node;
    char name[FS_NAME_MAX];
    int found;
};
static int scan_directory(const struct exfat_node *dir, struct dir_scan *scan) {
    struct dir_reader reader;
    memset(&reader, 0, sizeof(reader));
    reader.dir = *dir;
    reader.buffer = malloc(cluster_bytes);
    if (!reader.buffer) return -ENOMEM;
    int result = -ENOENT;
    for (;;) {
        uint8_t entry[32];
        int step = dir_reader_next(&reader, entry);
        if (step < 0) {
            result = step;
            break;
        }
        if (step == 0 || entry[0] == 0x00) break;
        int secondary_count = entry[1];
        if (entry[0] != 0x85) {
            int is_primary = (entry[0] & 0xc0) == 0x80;
            int skip = is_primary && entry[0] != 0x81 && entry[0] != 0x82 &&
                               entry[0] != 0x83
                           ? secondary_count
                           : 0;
            int failed = 0;
            for (int i = 0; i < skip; i++) {
                uint8_t extra[32];
                int got = dir_reader_next(&reader, extra);
                if (got < 0) {
                    result = got;
                    failed = 1;
                    break;
                }
                if (got == 0) break;
            }
            if (failed) break;
            continue;
        }
        if (secondary_count < 2 || secondary_count > 18) {
            result = -EIO;
            break;
        }
        uint16_t attributes = fs_rd16le(entry + 4);
        uint8_t stream[32];
        step = dir_reader_next(&reader, stream);
        if (step < 0) {
            result = step;
            break;
        }
        if (step == 0 || stream[0] != 0xc0) {
            result = -EIO;
            break;
        }
        int name_length = stream[3];
        uint16_t units[256];
        memset(units, 0, sizeof(units));
        int units_read = 0;
        int failed = 0;
        for (int i = 1; i < secondary_count; i++) {
            uint8_t name_entry[32];
            step = dir_reader_next(&reader, name_entry);
            if (step < 0) {
                result = step;
                failed = 1;
                break;
            }
            if (step == 0) {
                failed = 1;
                result = -EIO;
                break;
            }
            if (name_entry[0] != 0xc1) continue;
            for (int j = 0; j < 15 && units_read < 255; j++)
                units[units_read++] = fs_rd16le(name_entry + 2 + j * 2);
        }
        if (failed) break;
        if (name_length > 255) name_length = 255;
        if (units_read > name_length) units_read = name_length;
        char name[FS_NAME_MAX];
        if (fs_utf16_to_utf8(units, units_read, name, sizeof(name)) <= 0) continue;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        struct exfat_node node;
        node.is_dir = (attributes & EXFAT_ATTR_DIRECTORY) != 0;
        node.contiguous = (stream[1] & 0x02) != 0;
        node.first_cluster = fs_rd32le(stream + 20);
        node.valid_size = fs_rd64le(stream + 8);
        node.size = fs_rd64le(stream + 24);
        if (node.valid_size > node.size) node.valid_size = node.size;
        if (scan->want) {
            if (strcasecmp(scan->want, name) == 0) {
                scan->node = node;
                strncpy(scan->name, name, sizeof(scan->name) - 1);
                scan->found = 1;
                result = 0;
                break;
            }
        } else {
            if (scan->seen == scan->want_index) {
                scan->node = node;
                strncpy(scan->name, name, sizeof(scan->name) - 1);
                scan->found = 1;
                result = 0;
                break;
            }
            scan->seen++;
        }
    }
    free(reader.buffer);
    return result;
}

static int resolve_path(const char *path, struct exfat_node *out) {
    if (vol_fd < 0) return -ENODEV;
    if (cache_valid && strcmp(cache_path, path) == 0) {
        *out = cache_node;
        return 0;
    }
    struct exfat_node node;
    node.first_cluster = root_cluster;
    node.size = (uint64_t)cluster_count * cluster_bytes;
    node.valid_size = node.size;
    node.is_dir = 1;
    node.contiguous = 0;
    size_t pos = 0;
    char component[FS_NAME_MAX];
    for (;;) {
        int step = fs_path_component(path, &pos, component, sizeof(component));
        if (step < 0) return step;
        if (step == 0) break;
        if (strcmp(component, ".") == 0) continue;
        if (strcmp(component, "..") == 0) return -EINVAL;
        if (!node.is_dir) return -ENOTDIR;
        struct dir_scan scan;
        memset(&scan, 0, sizeof(scan));
        scan.want = component;
        int result = scan_directory(&node, &scan);
        if (result != 0) return result;
        node = scan.node;
    }
    strncpy(cache_path, path, sizeof(cache_path) - 1);
    cache_path[sizeof(cache_path) - 1] = 0;
    cache_node = node;
    cache_valid = 1;
    *out = node;
    return 0;
}

static int try_mount_at(int fd, uint64_t offset) {
    uint8_t boot[512];
    if (fs_dev_read(fd, offset, boot, sizeof(boot)) != 0) return -EIO;
    if (memcmp(boot + 3, "EXFAT   ", 8) != 0) return -EINVAL;
    for (int i = 53; i < 64; i++)
        if (boot[i] != 0) return -EINVAL;
    if (boot[510] != 0x55 || boot[511] != 0xaa) return -EINVAL;
    uint64_t volume_length = fs_rd64le(boot + 72);
    uint32_t fat_offset = fs_rd32le(boot + 80);
    uint32_t fat_length = fs_rd32le(boot + 84);
    uint32_t heap_offset = fs_rd32le(boot + 88);
    uint32_t clusters = fs_rd32le(boot + 92);
    uint32_t root = fs_rd32le(boot + 96);
    uint32_t sector_shift = boot[108];
    uint32_t cluster_shift = boot[109];
    uint32_t nfats = boot[110];
    if (sector_shift < 9 || sector_shift > 12) return -EINVAL;
    if (cluster_shift > 25 - sector_shift) return -EINVAL;
    uint32_t bps = 1U << sector_shift;
    uint32_t cbytes = bps << cluster_shift;
    if (nfats == 0 || nfats > 2) return -EINVAL;
    if (volume_length == 0 || fat_offset == 0 || fat_length == 0) return -EINVAL;
    if (heap_offset < fat_offset + (uint64_t)nfats * fat_length) return -EINVAL;
    if (clusters < 8 || root < 2 || root >= clusters + 2) return -EINVAL;
    uint64_t heap_end = (uint64_t)heap_offset +
                        ((uint64_t)clusters << cluster_shift);
    if (heap_end > volume_length) return -EINVAL;
    uint64_t device_size = fs_dev_size(fd);
    if (device_size != 0 && offset + volume_length * bps > device_size + bps)
        return -EINVAL;
    uint8_t *probe = malloc(cbytes);
    if (!probe) return -ENOMEM;
    uint64_t root_at = offset + ((uint64_t)heap_offset +
                                 (uint64_t)(root - 2) * (1U << cluster_shift)) * bps;
    int result = fs_dev_read(fd, root_at, probe, cbytes);
    free(probe);
    if (result != 0) return result;
    uint8_t *new_cache = malloc(bps);
    if (!new_cache) return -ENOMEM;
    free(fat_cache);
    fat_cache = new_cache;
    vol_fd = fd;
    vol_offset = offset;
    bytes_per_sector = bps;
    cluster_bytes = cbytes;
    fat_offset_sector = fat_offset;
    heap_offset_sector = heap_offset;
    cluster_count = clusters;
    root_cluster = root;
    fat_cache_valid = 0;
    cache_valid = 0;
    chain_cache_first = 0;
    chain_cache_count = 0;
    char message[192];
    snprintf(message, sizeof(message),
             "mounted read-only offset=%llu sector=%u cluster=%u clusters=%u root=%u",
             (unsigned long long)offset, bps, cluster_bytes, cluster_count, root_cluster);
    jmod_log(message);
    return 0;
}
static int exfat_mount(const char *source) {
    int fd = open(source, O_RDONLY);
    if (fd < 0) return -errno;
    uint64_t candidates[16];
    int count = fs_partition_candidates(fd, candidates, 16);
    int saved_fd = vol_fd;
    vol_fd = -1;
    for (int i = 0; i < count; i++) {
        if (try_mount_at(fd, candidates[i]) == 0) {
            if (saved_fd >= 0 && saved_fd != fd) close(saved_fd);
            return 0;
        }
        vol_fd = -1;
    }
    close(fd);
    vol_fd = saved_fd;
    jmod_log("no exFAT volume found (invalid images are refused)");
    return -EINVAL;
}
static int exfat_lookup(const char *path, uint32_t *mode, uint64_t *size) {
    struct exfat_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    *mode = node.is_dir ? (S_IFDIR | 0555) : (S_IFREG | 0444);
    *size = node.is_dir ? 0 : node.size;
    return 0;
}
static int exfat_readdir(const char *path, uint64_t index, char *name, uint32_t *type,
                         uint64_t *ino) {
    struct exfat_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    if (!node.is_dir) return -ENOTDIR;
    struct dir_scan scan;
    memset(&scan, 0, sizeof(scan));
    scan.want_index = index;
    result = scan_directory(&node, &scan);
    if (result != 0) return result;
    strncpy(name, scan.name, FS_NAME_MAX - 1);
    name[FS_NAME_MAX - 1] = 0;
    *type = scan.node.is_dir ? FS_DT_DIR : FS_DT_REG;
    *ino = scan.node.first_cluster ? (uint64_t)scan.node.first_cluster + 2 : 0;
    return 0;
}
static int build_chain(uint32_t first) {
    if (chain_cache_first == first && chain_cache_count > 0) return 0;
    chain_cache_first = 0;
    chain_cache_count = 0;
    uint32_t current = first;
    while (cluster_valid(current)) {
        if (chain_cache_count >= EXFAT_CHAIN_CACHE_MAX) return -EIO;
        if (chain_cache_count == chain_cache_capacity) {
            uint32_t capacity = chain_cache_capacity ? chain_cache_capacity * 2 : 1024;
            uint32_t *grown = realloc(chain_cache, (size_t)capacity * sizeof(uint32_t));
            if (!grown) return -ENOMEM;
            chain_cache = grown;
            chain_cache_capacity = capacity;
        }
        chain_cache[chain_cache_count++] = current;
        uint32_t next = 0;
        int result = fat_next(current, &next);
        if (result != 0) return result;
        if (next >= 0xfffffff8U) break;
        if (!cluster_valid(next)) return -EIO;
        current = next;
        if (chain_cache_count > cluster_count + 2) return -EIO;
    }
    chain_cache_first = first;
    return 0;
}
static int exfat_read(const char *path, uint64_t offset, uint8_t *data, uint32_t len) {
    struct exfat_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    if (node.is_dir) return -EISDIR;
    if (offset >= node.size) return 0;
    if (len > node.size - offset) len = (uint32_t)(node.size - offset);
    if (len == 0) return 0;
    if (offset >= node.valid_size) {
        memset(data, 0, len);
        return (int)len;
    }
    if (len > node.valid_size - offset) {
        uint32_t valid_part = (uint32_t)(node.valid_size - offset);
        int result = exfat_read(path, offset, data, valid_part);
        if (result < 0) return result;
        memset(data + result, 0, len - (uint32_t)result);
        return (int)len;
    }
    if (node.first_cluster == 0) return -EIO;
    if (!node.contiguous) {
        result = build_chain(node.first_cluster);
        if (result != 0) return result;
    }
    uint32_t done = 0;
    while (done < len) {
        uint64_t at = offset + done;
        uint32_t index = (uint32_t)(at / cluster_bytes);
        uint32_t within = (uint32_t)(at % cluster_bytes);
        uint32_t cluster;
        if (node.contiguous) {
            cluster = node.first_cluster + index;
            if (!cluster_valid(cluster)) return done ? (int)done : -EIO;
        } else {
            if (index >= chain_cache_count) return done ? (int)done : -EIO;
            cluster = chain_cache[index];
        }
        uint32_t chunk = cluster_bytes - within;
        if (chunk > len - done) chunk = len - done;
        result = fs_dev_read(vol_fd, cluster_offset(cluster) + within, data + done, chunk);
        if (result != 0) return done ? (int)done : result;
        done += chunk;
    }
    return (int)done;
}

static const struct fs_ops exfat_ops = {
    .type_name = "exfat",
    .mount = exfat_mount,
    .lookup = exfat_lookup,
    .readdir = exfat_readdir,
    .read = exfat_read,
};
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return fs_serve(&exfat_ops);
}
