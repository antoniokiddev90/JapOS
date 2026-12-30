#include "fs-common.h"

#define FAT_ATTR_DIRECTORY 0x10
#define FAT_ATTR_VOLUME_ID 0x08
#define FAT_ATTR_LONG_NAME 0x0f
#define FAT_EOC_MIN 0x0ffffff8U
#define FAT_CHAIN_CACHE_MAX 4194304U

struct fat_node {
    uint32_t first_cluster;
    uint32_t size;
    int is_dir;
};

static int vol_fd = -1;
static uint64_t vol_offset;
static uint32_t bytes_per_sector;
static uint32_t sectors_per_cluster;
static uint32_t cluster_bytes;
static uint32_t fat_start_sector;
static uint32_t data_start_sector;
static uint32_t cluster_count;
static uint32_t root_cluster;
static uint8_t *fat_cache;
static uint32_t fat_cache_sector;
static int fat_cache_valid;
static char cache_path[JMOD_PATH_MAX];
static struct fat_node cache_node;
static int cache_valid;
static uint32_t *chain_cache;
static uint32_t chain_cache_first;
static uint32_t chain_cache_count;
static uint32_t chain_cache_capacity;

static uint64_t cluster_offset(uint32_t cluster) {
    uint64_t sector = (uint64_t)data_start_sector +
                      (uint64_t)(cluster - 2) * sectors_per_cluster;
    return vol_offset + sector * bytes_per_sector;
}
static int cluster_valid(uint32_t cluster) {
    return cluster >= 2 && cluster < cluster_count + 2;
}
static int fat_next(uint32_t cluster, uint32_t *next) {
    uint64_t at = (uint64_t)fat_start_sector * bytes_per_sector + (uint64_t)cluster * 4;
    uint32_t sector = (uint32_t)(at / bytes_per_sector);
    uint32_t within = (uint32_t)(at % bytes_per_sector);
    if (!fat_cache_valid || fat_cache_sector != sector) {
        int result = fs_dev_read(vol_fd, vol_offset + (uint64_t)sector * bytes_per_sector,
                                 fat_cache, bytes_per_sector);
        if (result != 0) return result;
        fat_cache_sector = sector;
        fat_cache_valid = 1;
    }
    *next = fs_rd32le(fat_cache + within) & 0x0fffffffU;
    return 0;
}
static int read_cluster(uint32_t cluster, uint8_t *buf) {
    if (!cluster_valid(cluster)) return -EIO;
    return fs_dev_read(vol_fd, cluster_offset(cluster), buf, cluster_bytes);
}

static uint8_t lfn_checksum(const uint8_t *short_name) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++)
        sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + short_name[i]);
    return sum;
}
static void short_name_format(const uint8_t *entry, char *out) {
    char base[9];
    char ext[4];
    memcpy(base, entry, 8);
    base[8] = 0;
    memcpy(ext, entry + 8, 3);
    ext[3] = 0;
    if ((uint8_t)base[0] == 0x05) base[0] = (char)0xe5;
    for (int i = 7; i >= 0 && base[i] == ' '; i--) base[i] = 0;
    for (int i = 2; i >= 0 && ext[i] == ' '; i--) ext[i] = 0;
    if (entry[12] & 0x08)
        for (int i = 0; base[i]; i++)
            if (base[i] >= 'A' && base[i] <= 'Z') base[i] = (char)(base[i] + 32);
    if (entry[12] & 0x10)
        for (int i = 0; ext[i]; i++)
            if (ext[i] >= 'A' && ext[i] <= 'Z') ext[i] = (char)(ext[i] + 32);
    if (ext[0])
        snprintf(out, FS_NAME_MAX, "%s.%s", base, ext);
    else
        snprintf(out, FS_NAME_MAX, "%s", base);
}

struct dir_scan {
    const char *want;
    uint64_t want_index;
    uint64_t seen;
    struct fat_node node;
    char name[FS_NAME_MAX];
    int found;
};
static int scan_directory(uint32_t first_cluster, struct dir_scan *scan) {
    uint8_t *cluster = malloc(cluster_bytes);
    if (!cluster) return -ENOMEM;
    uint16_t lfn_units[256];
    memset(lfn_units, 0, sizeof(lfn_units));
    int lfn_expected = 0;
    int lfn_complete = 0;
    uint8_t lfn_sum = 0;
    int lfn_bad = 0;
    uint32_t current = first_cluster;
    uint32_t steps = 0;
    int result = -ENOENT;
    while (cluster_valid(current)) {
        if (++steps > cluster_count + 2) {
            result = -EIO;
            break;
        }
        result = read_cluster(current, cluster);
        if (result != 0) break;
        result = -ENOENT;
        int ended = 0;
        for (uint32_t at = 0; at + 32 <= cluster_bytes; at += 32) {
            const uint8_t *entry = cluster + at;
            if (entry[0] == 0x00) {
                ended = 1;
                break;
            }
            if (entry[0] == 0xe5) {
                memset(lfn_units, 0, sizeof(lfn_units));
                lfn_expected = 0;
                lfn_complete = 0;
                lfn_bad = 0;
                continue;
            }
            if (entry[11] == FAT_ATTR_LONG_NAME) {
                int sequence = entry[0] & 0x1f;
                int last = (entry[0] & 0x40) != 0;
                if (sequence < 1 || sequence > 20) {
                    lfn_bad = 1;
                    continue;
                }
                if (last) {
                    memset(lfn_units, 0, sizeof(lfn_units));
                    lfn_expected = sequence;
                    lfn_complete = 0;
                    lfn_sum = entry[13];
                    lfn_bad = 0;
                }
                if (sequence != lfn_expected) lfn_bad = 1;
                else lfn_expected = sequence - 1;
                if (entry[13] != lfn_sum) lfn_bad = 1;
                static const int slots[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                int base = (sequence - 1) * 13;
                for (int i = 0; i < 13 && base + i < 255; i++)
                    lfn_units[base + i] = fs_rd16le(entry + slots[i]);
                if (sequence == 1 && !lfn_bad) lfn_complete = 1;
                continue;
            }
            if (entry[11] & FAT_ATTR_VOLUME_ID) {
                memset(lfn_units, 0, sizeof(lfn_units));
                lfn_expected = 0;
                lfn_complete = 0;
                lfn_bad = 0;
                continue;
            }
            char short_name[FS_NAME_MAX];
            short_name_format(entry, short_name);
            char long_name[FS_NAME_MAX];
            long_name[0] = 0;
            int have_long = 0;
            if (lfn_complete && !lfn_bad && lfn_sum == lfn_checksum(entry) && lfn_units[0] != 0) {
                if (fs_utf16_to_utf8(lfn_units, 255, long_name, sizeof(long_name)) > 0)
                    have_long = 1;
            }
            memset(lfn_units, 0, sizeof(lfn_units));
            lfn_expected = 0;
            lfn_complete = 0;
            lfn_bad = 0;
            lfn_sum = 0;
            const char *display = have_long ? long_name : short_name;
            if (strcmp(display, ".") == 0 || strcmp(display, "..") == 0) continue;
            struct fat_node node;
            node.first_cluster =
                ((uint32_t)fs_rd16le(entry + 20) << 16) | fs_rd16le(entry + 26);
            node.size = fs_rd32le(entry + 28);
            node.is_dir = (entry[11] & FAT_ATTR_DIRECTORY) != 0;
            if (scan->want) {
                if (strcasecmp(scan->want, display) == 0 ||
                    strcasecmp(scan->want, short_name) == 0) {
                    scan->node = node;
                    strncpy(scan->name, display, sizeof(scan->name) - 1);
                    scan->found = 1;
                    free(cluster);
                    return 0;
                }
            } else {
                if (scan->seen == scan->want_index) {
                    scan->node = node;
                    strncpy(scan->name, display, sizeof(scan->name) - 1);
                    scan->found = 1;
                    free(cluster);
                    return 0;
                }
                scan->seen++;
            }
        }
        if (ended) break;
        uint32_t next = 0;
        result = fat_next(current, &next);
        if (result != 0) break;
        if (next >= FAT_EOC_MIN) {
            result = -ENOENT;
            break;
        }
        if (!cluster_valid(next)) {
            result = -EIO;
            break;
        }
        current = next;
        result = -ENOENT;
    }
    free(cluster);
    return result;
}

static int resolve_path(const char *path, struct fat_node *out) {
    if (vol_fd < 0) return -ENODEV;
    if (cache_valid && strcmp(cache_path, path) == 0) {
        *out = cache_node;
        return 0;
    }
    struct fat_node node;
    node.first_cluster = root_cluster;
    node.size = 0;
    node.is_dir = 1;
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
        int result = scan_directory(node.first_cluster, &scan);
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
    if (boot[510] != 0x55 || boot[511] != 0xaa) return -EINVAL;
    uint32_t bps = fs_rd16le(boot + 11);
    uint32_t spc = boot[13];
    uint32_t reserved = fs_rd16le(boot + 14);
    uint32_t nfats = boot[16];
    uint32_t root_entries = fs_rd16le(boot + 17);
    uint32_t total16 = fs_rd16le(boot + 19);
    uint32_t fat16_size = fs_rd16le(boot + 22);
    uint32_t total32 = fs_rd32le(boot + 32);
    uint32_t fat32_size = fs_rd32le(boot + 36);
    uint32_t root = fs_rd32le(boot + 44);
    if (!fs_is_power2(bps) || bps < 512 || bps > 4096) return -EINVAL;
    if (!fs_is_power2(spc) || spc > 128) return -EINVAL;
    if (reserved == 0 || nfats == 0 || nfats > 4) return -EINVAL;
    if (root_entries != 0 || fat16_size != 0 || fat32_size == 0) return -EINVAL;
    uint32_t total = total16 ? total16 : total32;
    if (total == 0) return -EINVAL;
    uint64_t fat_start = reserved;
    uint64_t data_start = (uint64_t)reserved + (uint64_t)nfats * fat32_size;
    if (data_start >= total) return -EINVAL;
    uint64_t clusters = (total - data_start) / spc;
    if (clusters < 16 || clusters > 0x0ffffff5U) return -EINVAL;
    if (root < 2 || root >= clusters + 2) return -EINVAL;
    uint64_t device_size = fs_dev_size(fd);
    if (device_size != 0 && offset + (uint64_t)total * bps > device_size + bps)
        return -EINVAL;
    uint8_t *probe = malloc(bps * spc);
    if (!probe) return -ENOMEM;
    uint64_t root_at = offset +
                       (data_start + (uint64_t)(root - 2) * spc) * bps;
    int result = fs_dev_read(fd, root_at, probe, bps * spc);
    free(probe);
    if (result != 0) return result;
    uint8_t *new_cache = malloc(bps);
    if (!new_cache) return -ENOMEM;
    free(fat_cache);
    fat_cache = new_cache;
    vol_fd = fd;
    vol_offset = offset;
    bytes_per_sector = bps;
    sectors_per_cluster = spc;
    cluster_bytes = bps * spc;
    fat_start_sector = (uint32_t)fat_start;
    data_start_sector = (uint32_t)data_start;
    cluster_count = (uint32_t)clusters;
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
static int fat_mount(const char *source) {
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
    jmod_log("no FAT32 volume found (FAT12/16 and invalid images are refused)");
    return -EINVAL;
}
static int fat_lookup(const char *path, uint32_t *mode, uint64_t *size) {
    struct fat_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    *mode = node.is_dir ? (S_IFDIR | 0555) : (S_IFREG | 0444);
    *size = node.is_dir ? 0 : node.size;
    return 0;
}
static int fat_readdir(const char *path, uint64_t index, char *name, uint32_t *type,
                       uint64_t *ino) {
    struct fat_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    if (!node.is_dir) return -ENOTDIR;
    struct dir_scan scan;
    memset(&scan, 0, sizeof(scan));
    scan.want_index = index;
    result = scan_directory(node.first_cluster, &scan);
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
        if (chain_cache_count >= FAT_CHAIN_CACHE_MAX) return -EIO;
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
        if (next >= FAT_EOC_MIN) break;
        if (!cluster_valid(next)) return -EIO;
        current = next;
        if (chain_cache_count > cluster_count + 2) return -EIO;
    }
    chain_cache_first = first;
    return 0;
}
static int fat_read(const char *path, uint64_t offset, uint8_t *data, uint32_t len) {
    struct fat_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    if (node.is_dir) return -EISDIR;
    if (offset >= node.size) return 0;
    if (len > node.size - offset) len = (uint32_t)(node.size - offset);
    if (len == 0) return 0;
    if (node.first_cluster == 0) return -EIO;
    result = build_chain(node.first_cluster);
    if (result != 0) return result;
    uint32_t done = 0;
    while (done < len) {
        uint64_t at = offset + done;
        uint32_t index = (uint32_t)(at / cluster_bytes);
        uint32_t within = (uint32_t)(at % cluster_bytes);
        if (index >= chain_cache_count) return done ? (int)done : -EIO;
        uint32_t chunk = cluster_bytes - within;
        if (chunk > len - done) chunk = len - done;
        result = fs_dev_read(vol_fd, cluster_offset(chain_cache[index]) + within,
                             data + done, chunk);
        if (result != 0) return done ? (int)done : result;
        done += chunk;
    }
    return (int)done;
}

static const struct fs_ops fat_ops = {
    .type_name = "fat32",
    .mount = fat_mount,
    .lookup = fat_lookup,
    .readdir = fat_readdir,
    .read = fat_read,
};
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return fs_serve(&fat_ops);
}
