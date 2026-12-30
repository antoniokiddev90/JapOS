#ifndef FS_COMMON_H
#define FS_COMMON_H
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/jmod.h>
#include <sys/stat.h>
#include <unistd.h>

#define FS_NAME_MAX 256
#define FS_DT_DIR 4
#define FS_DT_REG 8
#define FS_DT_LNK 10

static inline uint16_t fs_rd16le(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static inline uint32_t fs_rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static inline uint64_t fs_rd64le(const uint8_t *p) {
    return (uint64_t)fs_rd32le(p) | ((uint64_t)fs_rd32le(p + 4) << 32);
}
static inline uint16_t fs_rd16be(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static inline uint32_t fs_rd32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static inline int fs_is_power2(uint32_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

static inline int fs_dev_read(int fd, uint64_t offset, void *buf, uint32_t len) {
    uint8_t *out = (uint8_t *)buf;
    uint32_t done = 0;
    if (lseek(fd, (off_t)offset, SEEK_SET) < 0) return -EIO;
    while (done < len) {
        ssize_t count = read(fd, out + done, len - done);
        if (count < 0) {
            if (errno == EINTR) continue;
            return -EIO;
        }
        if (count == 0) return -EIO;
        done += (uint32_t)count;
    }
    return 0;
}
static inline uint64_t fs_dev_size(int fd) {
    off_t end = lseek(fd, 0, SEEK_END);
    return end < 0 ? 0 : (uint64_t)end;
}

static inline int fs_partition_candidates(int fd, uint64_t *offsets, int capacity) {
    int count = 0;
    if (capacity <= 0) return 0;
    offsets[count++] = 0;
    uint8_t sector[512];
    if (fs_dev_read(fd, 0, sector, sizeof(sector)) != 0) return count;
    if (sector[510] != 0x55 || sector[511] != 0xaa) return count;
    int protective = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *entry = sector + 446 + i * 16;
        if (entry[4] == 0xee) protective = 1;
    }
    if (!protective) {
        for (int i = 0; i < 4 && count < capacity; i++) {
            const uint8_t *entry = sector + 446 + i * 16;
            uint32_t lba = fs_rd32le(entry + 8);
            uint32_t sectors = fs_rd32le(entry + 12);
            if (entry[4] == 0 || lba == 0 || sectors == 0) continue;
            offsets[count++] = (uint64_t)lba * 512U;
        }
        return count;
    }
    uint8_t header[512];
    if (fs_dev_read(fd, 512, header, sizeof(header)) != 0) return count;
    if (memcmp(header, "EFI PART", 8) != 0) return count;
    uint64_t entries_lba = fs_rd64le(header + 72);
    uint32_t entry_count = fs_rd32le(header + 80);
    uint32_t entry_size = fs_rd32le(header + 84);
    if (entries_lba == 0 || entry_count == 0 || entry_count > 1024 ||
        entry_size < 128 || entry_size > 4096)
        return count;
    for (uint32_t i = 0; i < entry_count && count < capacity; i++) {
        uint8_t entry[128];
        uint64_t at = entries_lba * 512U + (uint64_t)i * entry_size;
        if (fs_dev_read(fd, at, entry, sizeof(entry)) != 0) break;
        int empty = 1;
        for (int j = 0; j < 16; j++)
            if (entry[j] != 0) empty = 0;
        if (empty) continue;
        uint64_t first_lba = fs_rd64le(entry + 32);
        uint64_t last_lba = fs_rd64le(entry + 40);
        if (first_lba == 0 || last_lba < first_lba) continue;
        offsets[count++] = first_lba * 512U;
    }
    return count;
}

static inline int fs_utf16_to_utf8(const uint16_t *units, int count, char *out, size_t capacity) {
    size_t used = 0;
    if (capacity == 0) return -ENAMETOOLONG;
    for (int i = 0; i < count; i++) {
        uint32_t cp = units[i];
        if (cp == 0) break;
        if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < count &&
            units[i + 1] >= 0xdc00 && units[i + 1] <= 0xdfff) {
            cp = 0x10000U + (((uint32_t)cp - 0xd800U) << 10) +
                 ((uint32_t)units[i + 1] - 0xdc00U);
            i++;
        } else if (cp >= 0xd800 && cp <= 0xdfff) {
            cp = 0xfffd;
        }
        if (cp == '/') cp = '_';
        char encoded[4];
        int length;
        if (cp < 0x80) {
            encoded[0] = (char)cp;
            length = 1;
        } else if (cp < 0x800) {
            encoded[0] = (char)(0xc0 | (cp >> 6));
            encoded[1] = (char)(0x80 | (cp & 0x3f));
            length = 2;
        } else if (cp < 0x10000) {
            encoded[0] = (char)(0xe0 | (cp >> 12));
            encoded[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
            encoded[2] = (char)(0x80 | (cp & 0x3f));
            length = 3;
        } else {
            encoded[0] = (char)(0xf0 | (cp >> 18));
            encoded[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
            encoded[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
            encoded[3] = (char)(0x80 | (cp & 0x3f));
            length = 4;
        }
        if (used + (size_t)length + 1 > capacity) return -ENAMETOOLONG;
        memcpy(out + used, encoded, (size_t)length);
        used += (size_t)length;
    }
    out[used] = 0;
    return (int)used;
}

static inline int fs_path_component(const char *path, size_t *pos, char *component, size_t capacity) {
    size_t i = *pos;
    while (path[i] == '/') i++;
    if (path[i] == 0) {
        *pos = i;
        return 0;
    }
    size_t start = i;
    while (path[i] != 0 && path[i] != '/') i++;
    size_t length = i - start;
    if (length + 1 > capacity) return -ENAMETOOLONG;
    memcpy(component, path + start, length);
    component[length] = 0;
    *pos = i;
    return 1;
}
static inline int fs_path_is_root(const char *path) {
    while (*path == '/') path++;
    return *path == 0;
}

struct fs_ops {
    const char *type_name;
    int (*mount)(const char *source);
    int (*lookup)(const char *path, uint32_t *mode, uint64_t *size);
    int (*readdir)(const char *path, uint64_t index, char *name, uint32_t *type,
                   uint64_t *ino);
    int (*read)(const char *path, uint64_t offset, uint8_t *data, uint32_t len);
};

static inline int fs_serve(const struct fs_ops *ops) {
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_FILESYSTEM;
    strncpy(reg.name, ops->type_name, sizeof(reg.name) - 1);
    if (jmod_register_interface(&reg) != 0) {
        char message[96];
        snprintf(message, sizeof(message), "failed to register filesystem type %s",
                 ops->type_name);
        jmod_log(message);
        return 1;
    }
    jmod_ready();
    char message[128];
    snprintf(message, sizeof(message), "read-only %s filesystem driver ready",
             ops->type_name);
    jmod_log(message);
    while (!jmod_should_stop()) {
        struct jmod_request request;
        if (jmod_request_get(&request, 1000) != 0) continue;
        request.path[JMOD_PATH_MAX - 1] = 0;
        switch (request.op) {
        case JMOD_REQ_FS_MOUNT:
            request.result = ops->mount(request.path);
            break;
        case JMOD_REQ_FS_LOOKUP: {
            uint32_t mode = 0;
            uint64_t size = 0;
            request.result = ops->lookup(request.path, &mode, &size);
            if (request.result == 0) {
                request.arg0 = mode;
                request.arg1 = size;
            }
            break;
        }
        case JMOD_REQ_FS_READDIR: {
            char name[FS_NAME_MAX];
            uint32_t type = 0;
            uint64_t ino = 0;
            name[0] = 0;
            request.result = ops->readdir(request.path, request.arg0, name, &type, &ino);
            if (request.result == 0) {
                size_t length = strlen(name);
                if (length >= FS_NAME_MAX) length = FS_NAME_MAX - 1;
                memcpy(request.data, name, length);
                request.data[length] = 0;
                request.length = (uint32_t)length;
                request.arg0 = type;
                request.arg1 = ino;
            }
            break;
        }
        case JMOD_REQ_FS_READ: {
            uint32_t len = request.arg1 > JMOD_REQUEST_DATA_MAX
                               ? JMOD_REQUEST_DATA_MAX
                               : (uint32_t)request.arg1;
            request.result = ops->read(request.path, request.arg0, request.data, len);
            if (request.result > 0) request.length = (uint32_t)request.result;
            break;
        }
        default:
            request.result = -EINVAL;
            break;
        }
        jmod_request_complete(&request);
    }
    snprintf(message, sizeof(message), "stopping");
    jmod_log(message);
    return 0;
}
#endif
