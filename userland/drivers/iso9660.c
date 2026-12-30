#include "fs-common.h"

#define ISO_SECTOR 2048
#define ISO_MAX_EXTENTS 16

struct iso_extent {
    uint32_t lba;
    uint32_t length;
};
struct iso_node {
    struct iso_extent extents[ISO_MAX_EXTENTS];
    int extent_count;
    uint64_t size;
    int is_dir;
    int is_symlink;
    uint32_t mode;
};

static int vol_fd = -1;
static uint32_t volume_sectors;
static struct iso_node root_node;
static int joliet;
static int rock_ridge;
static char cache_path[JMOD_PATH_MAX];
static struct iso_node cache_node;
static int cache_valid;

static int read_sector(uint32_t lba, uint8_t *buf) {
    if (lba >= volume_sectors && volume_sectors != 0) return -EIO;
    return fs_dev_read(vol_fd, (uint64_t)lba * ISO_SECTOR, buf, ISO_SECTOR);
}

struct rr_info {
    char name[FS_NAME_MAX];
    size_t name_used;
    int have_name;
    uint32_t mode;
    int have_mode;
    int is_symlink;
    int have_susp;
};
static int parse_susp(const uint8_t *area, uint32_t length, struct rr_info *info, int depth) {
    uint32_t at = 0;
    while (at + 4 <= length) {
        const uint8_t *entry = area + at;
        uint32_t entry_length = entry[2];
        if (entry_length < 4 || at + entry_length > length) break;
        if (memcmp(entry, "SP", 2) == 0 || memcmp(entry, "ER", 2) == 0) {
            info->have_susp = 1;
        } else if (memcmp(entry, "NM", 2) == 0 && entry_length >= 5) {
            uint8_t flags = entry[4];
            info->have_susp = 1;
            if (!(flags & 0x06)) {
                uint32_t count = entry_length - 5;
                if (info->name_used + count < sizeof(info->name)) {
                    memcpy(info->name + info->name_used, entry + 5, count);
                    info->name_used += count;
                    info->name[info->name_used] = 0;
                    info->have_name = 1;
                }
            }
        } else if (memcmp(entry, "PX", 2) == 0 && entry_length >= 12) {
            info->mode = fs_rd32le(entry + 4);
            info->have_mode = 1;
            info->have_susp = 1;
        } else if (memcmp(entry, "SL", 2) == 0) {
            info->is_symlink = 1;
            info->have_susp = 1;
        } else if (memcmp(entry, "CE", 2) == 0 && entry_length >= 28 && depth < 4) {
            uint32_t block = fs_rd32le(entry + 4);
            uint32_t offset = fs_rd32le(entry + 12);
            uint32_t count = fs_rd32le(entry + 20);
            if (count > 0 && count <= 65536 && offset < ISO_SECTOR) {
                uint8_t *continuation = malloc(count);
                if (!continuation) return -ENOMEM;
                int result = fs_dev_read(vol_fd,
                                         (uint64_t)block * ISO_SECTOR + offset,
                                         continuation, count);
                if (result == 0)
                    result = parse_susp(continuation, count, info, depth + 1);
                free(continuation);
                if (result != 0) return result;
            }
        } else if (memcmp(entry, "ST", 2) == 0) {
            break;
        }
        at += entry_length;
    }
    return 0;
}
static int parse_record(const uint8_t *record, uint32_t record_length, char *name,
                        struct iso_node *node, int *multi_extent) {
    if (record_length < 34) return -EIO;
    uint32_t extent = fs_rd32le(record + 2);
    uint32_t length = fs_rd32le(record + 10);
    uint8_t flags = record[25];
    uint32_t name_length = record[32];
    if (33 + name_length > record_length) return -EIO;
    if (name_length == 1 && (record[33] == 0 || record[33] == 1)) {
        if (!joliet) {
            struct rr_info probe;
            memset(&probe, 0, sizeof(probe));
            uint32_t use = 33 + name_length + ((name_length % 2) ? 0 : 1);
            if (use < record_length &&
                parse_susp(record + use, record_length - use, &probe, 0) == 0 &&
                probe.have_susp)
                rock_ridge = 1;
        }
        return 1;
    }
    memset(node, 0, sizeof(*node));
    node->extents[0].lba = extent;
    node->extents[0].length = length;
    node->extent_count = 1;
    node->size = length;
    node->is_dir = (flags & 0x02) != 0;
    *multi_extent = (flags & 0x80) != 0;
    if (flags & 0x01) return 1;
    struct rr_info info;
    memset(&info, 0, sizeof(info));
    uint32_t system_use = 33 + name_length + ((name_length % 2) ? 0 : 1);
    if (!joliet && system_use < record_length) {
        int result = parse_susp(record + system_use, record_length - system_use, &info, 0);
        if (result != 0) return result;
    }
    if (info.have_susp) rock_ridge = 1;
    if (info.have_name && info.name[0] != 0) {
        strncpy(name, info.name, FS_NAME_MAX - 1);
        name[FS_NAME_MAX - 1] = 0;
    } else if (joliet) {
        uint16_t units[128];
        int count = (int)(name_length / 2);
        if (count > 127) count = 127;
        for (int i = 0; i < count; i++)
            units[i] = fs_rd16be(record + 33 + i * 2);
        if (fs_utf16_to_utf8(units, count, name, FS_NAME_MAX) <= 0) return -EIO;
    } else {
        uint32_t count = name_length;
        if (count >= FS_NAME_MAX) count = FS_NAME_MAX - 1;
        memcpy(name, record + 33, count);
        name[count] = 0;
        char *semicolon = strchr(name, ';');
        if (semicolon) *semicolon = 0;
        size_t used = strlen(name);
        if (used > 1 && name[used - 1] == '.') name[used - 1] = 0;
    }
    for (int i = 0; name[i] != 0; i++)
        if (name[i] == '/') name[i] = '_';
    if (info.have_mode && (info.mode & S_IFMT) != 0) {
        node->mode = info.mode;
        node->is_symlink = S_ISLNK(info.mode) || info.is_symlink;
        node->is_dir = S_ISDIR(info.mode);
        node->mode &= ~(uint32_t)0222;
    } else {
        node->is_symlink = info.is_symlink;
        node->mode = node->is_dir ? (S_IFDIR | 0555) : (S_IFREG | 0444);
        if (node->is_symlink) node->mode = S_IFLNK | 0777;
    }
    if (record[26] != 0 || record[27] != 0) node->mode = 0;
    return 0;
}

struct dir_scan {
    const char *want;
    uint64_t want_index;
    uint64_t seen;
    struct iso_node node;
    char name[FS_NAME_MAX];
    int found;
    struct iso_node fallback_node;
    char fallback_name[FS_NAME_MAX];
    int have_fallback;
};
static int scan_emit(struct dir_scan *scan, const char *name, const struct iso_node *node) {
    if (scan->want) {
        if (strcmp(scan->want, name) == 0) {
            scan->node = *node;
            strncpy(scan->name, name, sizeof(scan->name) - 1);
            scan->found = 1;
            return 1;
        }
        if (!scan->have_fallback && strcasecmp(scan->want, name) == 0) {
            scan->fallback_node = *node;
            strncpy(scan->fallback_name, name, sizeof(scan->fallback_name) - 1);
            scan->have_fallback = 1;
        }
        return 0;
    }
    if (scan->seen == scan->want_index) {
        scan->node = *node;
        strncpy(scan->name, name, sizeof(scan->name) - 1);
        scan->found = 1;
        return 1;
    }
    scan->seen++;
    return 0;
}
static int scan_directory(const struct iso_node *dir, struct dir_scan *scan) {
    uint8_t *sector = malloc(ISO_SECTOR);
    if (!sector) return -ENOMEM;
    struct iso_node pending;
    char pending_name[FS_NAME_MAX];
    int have_pending = 0;
    memset(&pending, 0, sizeof(pending));
    pending_name[0] = 0;
    int result = -ENOENT;
    for (int e = 0; e < dir->extent_count; e++) {
        uint32_t sectors = (dir->extents[e].length + ISO_SECTOR - 1) / ISO_SECTOR;
        for (uint32_t s = 0; s < sectors; s++) {
            result = read_sector(dir->extents[e].lba + s, sector);
            if (result != 0) goto out;
            result = -ENOENT;
            uint32_t at = 0;
            while (at < ISO_SECTOR) {
                uint32_t record_length = sector[at];
                if (record_length == 0) break;
                if (at + record_length > ISO_SECTOR) {
                    result = -EIO;
                    goto out;
                }
                char name[FS_NAME_MAX];
                struct iso_node node;
                int multi = 0;
                int parsed = parse_record(sector + at, record_length, name, &node, &multi);
                if (parsed < 0) {
                    result = parsed;
                    goto out;
                }
                at += record_length;
                if (parsed == 1) continue;
                if (have_pending && strcmp(pending_name, name) == 0) {
                    if (pending.extent_count < ISO_MAX_EXTENTS) {
                        pending.extents[pending.extent_count++] = node.extents[0];
                        pending.size += node.size;
                    }
                    if (multi) continue;
                    have_pending = 0;
                    if (scan_emit(scan, pending_name, &pending)) {
                        result = 0;
                        goto out;
                    }
                    continue;
                }
                have_pending = 0;
                if (multi) {
                    pending = node;
                    strncpy(pending_name, name, sizeof(pending_name) - 1);
                    pending_name[sizeof(pending_name) - 1] = 0;
                    have_pending = 1;
                    continue;
                }
                if (scan_emit(scan, name, &node)) {
                    result = 0;
                    goto out;
                }
            }
        }
    }
    if (scan->want && scan->have_fallback) {
        scan->node = scan->fallback_node;
        strncpy(scan->name, scan->fallback_name, sizeof(scan->name) - 1);
        scan->found = 1;
        result = 0;
    }
out:
    free(sector);
    return result;
}

static int resolve_path(const char *path, struct iso_node *out) {
    if (vol_fd < 0) return -ENODEV;
    if (cache_valid && strcmp(cache_path, path) == 0) {
        *out = cache_node;
        return 0;
    }
    struct iso_node node = root_node;
    size_t pos = 0;
    char component[FS_NAME_MAX];
    for (;;) {
        int step = fs_path_component(path, &pos, component, sizeof(component));
        if (step < 0) return step;
        if (step == 0) break;
        if (strcmp(component, ".") == 0) continue;
        if (strcmp(component, "..") == 0) return -EINVAL;
        if (node.is_symlink) return -ELOOP;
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

static int iso_mount(const char *source) {
    int fd = open(source, O_RDONLY);
    if (fd < 0) return -errno;
    uint8_t *sector = malloc(ISO_SECTOR);
    if (!sector) {
        close(fd);
        return -ENOMEM;
    }
    uint8_t pvd_root[256];
    uint8_t joliet_root[256];
    uint32_t pvd_root_length = 0;
    uint32_t joliet_root_length = 0;
    uint32_t pvd_volume = 0;
    uint32_t joliet_volume = 0;
    int have_pvd = 0;
    int have_joliet = 0;
    int saved_fd = vol_fd;
    uint32_t saved_volume = volume_sectors;
    int saved_joliet = joliet;
    int saved_rock = rock_ridge;
    for (uint32_t lba = 16; lba < 256; lba++) {
        if (fs_dev_read(fd, (uint64_t)lba * ISO_SECTOR, sector, ISO_SECTOR) != 0) break;
        if (memcmp(sector + 1, "CD001", 5) != 0) break;
        if (sector[0] == 255) break;
        if (sector[0] == 1 && !have_pvd) {
            if (fs_rd16le(sector + 128) != ISO_SECTOR) continue;
            uint32_t root_length = sector[156];
            if (root_length < 34 || root_length > sizeof(pvd_root)) continue;
            memcpy(pvd_root, sector + 156, root_length);
            pvd_root_length = root_length;
            pvd_volume = fs_rd32le(sector + 80);
            have_pvd = 1;
        } else if (sector[0] == 2 && !have_joliet) {
            if (sector[88] != 0x25 || sector[89] != 0x2f ||
                (sector[90] != 0x40 && sector[90] != 0x43 && sector[90] != 0x45))
                continue;
            if (fs_rd16le(sector + 128) != ISO_SECTOR) continue;
            uint32_t root_length = sector[156];
            if (root_length < 34 || root_length > sizeof(joliet_root)) continue;
            memcpy(joliet_root, sector + 156, root_length);
            joliet_root_length = root_length;
            joliet_volume = fs_rd32le(sector + 80);
            have_joliet = 1;
        }
    }
    free(sector);
    if (!have_pvd) {
        close(fd);
        jmod_log("no ISO 9660 primary volume descriptor found");
        return -EINVAL;
    }
    vol_fd = fd;
    volume_sectors = pvd_volume;
    joliet = 0;
    rock_ridge = 0;
    char name[FS_NAME_MAX];
    struct iso_node node;
    int multi = 0;
    int parsed = parse_record(pvd_root, pvd_root_length, name, &node, &multi);
    if (parsed == 1) {
        node.extents[0].lba = fs_rd32le(pvd_root + 2);
        node.extents[0].length = fs_rd32le(pvd_root + 10);
        node.extent_count = 1;
        node.size = node.extents[0].length;
        node.is_dir = 1;
        node.is_symlink = 0;
        node.mode = S_IFDIR | 0555;
        struct rr_info info;
        memset(&info, 0, sizeof(info));
        uint32_t system_use = 33 + pvd_root[32] + ((pvd_root[32] % 2) ? 0 : 1);
        if (system_use < pvd_root_length)
            parse_susp(pvd_root + system_use, pvd_root_length - system_use, &info, 0);
        if (info.have_susp) rock_ridge = 1;
        if (info.have_mode && S_ISDIR(info.mode)) node.mode = info.mode & ~(uint32_t)0222;
    } else if (parsed != 0) {
        vol_fd = saved_fd;
        volume_sectors = saved_volume;
        joliet = saved_joliet;
        rock_ridge = saved_rock;
        close(fd);
        return -EINVAL;
    }
    if (!rock_ridge) {
        uint8_t *probe_sector = malloc(ISO_SECTOR);
        if (probe_sector &&
            read_sector(node.extents[0].lba, probe_sector) == 0) {
            uint32_t at = 0;
            while (at < ISO_SECTOR && probe_sector[at] != 0 &&
                   at + probe_sector[at] <= ISO_SECTOR) {
                char probe_name[FS_NAME_MAX];
                struct iso_node probe_node;
                int probe_multi = 0;
                parse_record(probe_sector + at, probe_sector[at], probe_name,
                             &probe_node, &probe_multi);
                if (rock_ridge) break;
                at += probe_sector[at];
            }
        }
        free(probe_sector);
    }
    if (!rock_ridge && have_joliet) {
        struct iso_node jnode;
        jnode.extents[0].lba = fs_rd32le(joliet_root + 2);
        jnode.extents[0].length = fs_rd32le(joliet_root + 10);
        jnode.extent_count = 1;
        jnode.size = jnode.extents[0].length;
        jnode.is_dir = 1;
        jnode.is_symlink = 0;
        jnode.mode = S_IFDIR | 0555;
        node = jnode;
        volume_sectors = joliet_volume ? joliet_volume : pvd_volume;
        joliet = 1;
        (void)joliet_root_length;
    }
    if (node.extents[0].length == 0 ||
        (volume_sectors != 0 && node.extents[0].lba >= volume_sectors)) {
        vol_fd = saved_fd;
        volume_sectors = saved_volume;
        joliet = saved_joliet;
        rock_ridge = saved_rock;
        close(fd);
        jmod_log("invalid root directory in volume descriptor");
        return -EINVAL;
    }
    root_node = node;
    cache_valid = 0;
    if (saved_fd >= 0 && saved_fd != fd) close(saved_fd);
    char message[192];
    snprintf(message, sizeof(message),
             "mounted read-only sectors=%u rock-ridge=%d joliet=%d",
             volume_sectors, rock_ridge, joliet);
    jmod_log(message);
    return 0;
}
static int iso_lookup(const char *path, uint32_t *mode, uint64_t *size) {
    struct iso_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    if (node.is_symlink) return -ELOOP;
    if (!S_ISREG(node.mode) && !S_ISDIR(node.mode)) return -EOPNOTSUPP;
    *mode = node.mode;
    *size = node.is_dir ? 0 : node.size;
    return 0;
}
static int iso_readdir(const char *path, uint64_t index, char *name, uint32_t *type,
                       uint64_t *ino) {
    struct iso_node node;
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
    *type = scan.node.is_symlink ? FS_DT_LNK
            : scan.node.is_dir   ? FS_DT_DIR
                                 : FS_DT_REG;
    *ino = (uint64_t)scan.node.extents[0].lba + 2;
    return 0;
}
static int iso_read(const char *path, uint64_t offset, uint8_t *data, uint32_t len) {
    struct iso_node node;
    int result = resolve_path(path, &node);
    if (result != 0) return result;
    if (node.is_symlink) return -ELOOP;
    if (node.is_dir) return -EISDIR;
    if (offset >= node.size) return 0;
    if (len > node.size - offset) len = (uint32_t)(node.size - offset);
    uint32_t done = 0;
    uint64_t skip = offset;
    for (int e = 0; e < node.extent_count && done < len; e++) {
        uint32_t extent_length = node.extents[e].length;
        if (skip >= extent_length) {
            skip -= extent_length;
            continue;
        }
        uint32_t chunk = extent_length - (uint32_t)skip;
        if (chunk > len - done) chunk = len - done;
        result = fs_dev_read(vol_fd,
                             (uint64_t)node.extents[e].lba * ISO_SECTOR + skip,
                             data + done, chunk);
        if (result != 0) return done ? (int)done : result;
        done += chunk;
        skip = 0;
    }
    return (int)done;
}

static const struct fs_ops iso_ops = {
    .type_name = "iso9660",
    .mount = iso_mount,
    .lookup = iso_lookup,
    .readdir = iso_readdir,
    .read = iso_read,
};
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return fs_serve(&iso_ops);
}
