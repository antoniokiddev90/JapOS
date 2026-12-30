#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sha256.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_PACKAGES 64
#define MAX_DISKS 16
#define MAX_PARTITIONS 16
#define SECTOR_SIZE 512ULL
#define ALIGN_SECTORS 2048ULL
#define EXT2_BLOCK_SIZE 1024U
#define EXT2_BLOCKS_PER_GROUP 8192U
#define EXT2_INODE_SIZE 128U

enum profile_kind { PROFILE_MINIMAL, PROFILE_DESKTOP, PROFILE_DEVELOPER, PROFILE_FULL };
enum table_kind { TABLE_NONE, TABLE_MBR, TABLE_GPT, TABLE_UNKNOWN };
enum action_kind {
    ACTION_MOUNTED,
    ACTION_WHOLE_DISK,
    ACTION_WHOLE_DISK_FORMAT,
    ACTION_PARTITION,
    ACTION_CREATE_PARTITION,
    ACTION_LEGACY_SEARCH
};

struct options {
    const char *device;
    const char *target;
    int switch_now;
    int force;
    int yes;
    int dry_run;
    int list_disks;
    int help;
    int new_options;
    enum profile_kind profile;
    int profile_set;
    char packages[MAX_PACKAGES][64];
    int package_count;
    int packages_set;
    char username[64];
    char password[128];
    int password_set;
    int password_from_argv;
    const char *password_file;
    char hostname[64];
    char language[32];
    char keyboard[32];
    int gui_boot;
    char theme[32];
    char wallpaper[32];
    int font_scale;
    int format_ext2;
    int partition;
    int dual_boot;
    unsigned long long partition_size_mib;
    char autologin[64];
    int allow_new_users;
};

struct partition_info {
    int number;
    unsigned long long offset;
    unsigned long long size;
    unsigned int type;
    char type_name[40];
    char fs[24];
    int bootable;
};

struct disk_info {
    char path[64];
    unsigned long long size;
    enum table_kind table;
    char fs[24];
    struct partition_info partitions[MAX_PARTITIONS];
    int partition_count;
    unsigned long long free_offset;
    unsigned long long free_size;
    int free_slot;
    int readable;
};

struct plan {
    enum action_kind action;
    struct disk_info disk;
    int have_disk;
    int partition_number;
    char node[80];
    unsigned long long node_offset;
    unsigned long long node_size;
    char node_fs[24];
    int create_mbr;
    unsigned long long create_offset;
    unsigned long long create_size;
    int format;
    int already_mounted;
};

static const char *target_root = "/mnt";
static long long copied_files;
static long long copied_dirs;
static long long copied_bytes;
static long long skipped_entries;
static long long pruned_entries;
static int copy_errors;

static const char *known_packages[] = {
    "driver-base", "hello", "japbasic", "lua-5.3", "sdl2-lib",
    "server", "ssh", "term-games", "tinygl", "zepto"
};

static int join_path(char *out, size_t size, const char *left, const char *right) {
    int length;
    if (strcmp(left, "/") == 0) length = snprintf(out, size, "/%s", right);
    else length = snprintf(out, size, "%s/%s", left, right);
    return length >= 0 && length < (int)size ? 0 : -1;
}

static void format_size(unsigned long long bytes, char *out, size_t size) {
    if (bytes >= 1024ULL * 1024 * 1024) {
        unsigned long long whole = bytes / (1024ULL * 1024 * 1024);
        unsigned long long tenth = (bytes % (1024ULL * 1024 * 1024)) * 10 /
                                   (1024ULL * 1024 * 1024);
        snprintf(out, size, "%llu.%llu GiB", whole, tenth);
    } else if (bytes >= 1024ULL * 1024) {
        unsigned long long whole = bytes / (1024ULL * 1024);
        unsigned long long tenth = (bytes % (1024ULL * 1024)) * 10 / (1024ULL * 1024);
        snprintf(out, size, "%llu.%llu MiB", whole, tenth);
    } else if (bytes >= 1024ULL) {
        snprintf(out, size, "%llu KiB", bytes / 1024ULL);
    } else {
        snprintf(out, size, "%llu B", bytes);
    }
}

static const char *profile_name(enum profile_kind profile) {
    switch (profile) {
    case PROFILE_MINIMAL: return "minimal";
    case PROFILE_DESKTOP: return "desktop";
    case PROFILE_DEVELOPER: return "developer";
    case PROFILE_FULL: return "full";
    }
    return "desktop";
}

static const char *yes_no(int value) {
    return value ? "yes" : "no";
}

static int valid_token(const char *value, size_t max_length, int allow_dot,
                       int allow_at) {
    size_t length = strlen(value);
    if (length == 0 || length > max_length) return 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)value[i];
        if (isalnum(c) || c == '_' || c == '-') continue;
        if (allow_dot && c == '.') continue;
        if (allow_at && c == '@') continue;
        return 0;
    }
    return 1;
}

static int valid_hostname(const char *value) {
    size_t length = strlen(value);
    if (length == 0 || length > 63) return 0;
    if (value[0] == '-' || value[length - 1] == '-') return 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)value[i];
        if (!isalnum(c) && c != '-') return 0;
    }
    return 1;
}

static int valid_language(const char *value) {
    size_t length = strlen(value);
    if (length < 2 || length > 8) return 0;
    size_t i = 0;
    while (i < length && value[i] >= 'a' && value[i] <= 'z') i++;
    if (i < 2 || i > 3) return 0;
    if (i == length) return 1;
    if (value[i] != '-') return 0;
    i++;
    size_t region = 0;
    while (i < length && value[i] >= 'a' && value[i] <= 'z') {
        i++;
        region++;
    }
    return i == length && region == 2;
}

static int valid_username(const char *value) {
    size_t length = strlen(value);
    if (length == 0 || length > 32) return 0;
    if (strcmp(value, "root") == 0 || strcmp(value, "new") == 0 ||
        strcmp(value, "live") == 0) return 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)value[i];
        if (!isalnum(c) && c != '_' && c != '-') return 0;
    }
    return 1;
}

static int parse_yes_no(const char *value, int *out) {
    if (strcmp(value, "yes") == 0 || strcmp(value, "true") == 0 ||
        strcmp(value, "1") == 0 || strcmp(value, "on") == 0) {
        *out = 1;
        return 0;
    }
    if (strcmp(value, "no") == 0 || strcmp(value, "false") == 0 ||
        strcmp(value, "0") == 0 || strcmp(value, "off") == 0) {
        *out = 0;
        return 0;
    }
    return -1;
}

static uint16_t read_le16(const unsigned char *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const unsigned char *p) {
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

static void write_le16(unsigned char *p, uint16_t value) {
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
}

static void write_le32(unsigned char *p, uint32_t value) {
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
    p[2] = (unsigned char)(value >> 16);
    p[3] = (unsigned char)(value >> 24);
}

static int read_at(int fd, unsigned long long offset, void *buffer, size_t length) {
    unsigned char *out = buffer;
    size_t done = 0;
    if (lseek(fd, (off_t)offset, SEEK_SET) < 0) return -1;
    while (done < length) {
        ssize_t count = read(fd, out + done, length - done);
        if (count <= 0) return -1;
        done += (size_t)count;
    }
    return 0;
}

static unsigned long long format_base_offset;

static int write_at(int fd, unsigned long long offset, const void *buffer,
                    size_t length) {
    const unsigned char *in = buffer;
    size_t done = 0;
    if (lseek(fd, (off_t)(format_base_offset + offset), SEEK_SET) < 0) {
        return -1;
    }
    while (done < length) {
        ssize_t count = write(fd, in + done, length - done);
        if (count <= 0) return -1;
        done += (size_t)count;
    }
    return 0;
}

static void detect_fs(int fd, unsigned long long offset, unsigned long long size,
                      char *out, size_t out_size) {
    unsigned char sector[512];
    unsigned char super[128];
    snprintf(out, out_size, "unknown");
    if (size < 512 || read_at(fd, offset, sector, sizeof(sector)) != 0) {
        snprintf(out, out_size, "unreadable");
        return;
    }
    int all_zero = 1;
    for (size_t i = 0; i < sizeof(sector); i++) {
        if (sector[i] != 0) {
            all_zero = 0;
            break;
        }
    }
    if (memcmp(sector + 3, "NTFS    ", 8) == 0) {
        snprintf(out, out_size, "ntfs");
        return;
    }
    if (memcmp(sector + 82, "FAT32   ", 8) == 0) {
        snprintf(out, out_size, "fat32");
        return;
    }
    if (memcmp(sector + 54, "FAT12   ", 8) == 0 ||
        memcmp(sector + 54, "FAT16   ", 8) == 0) {
        snprintf(out, out_size, "fat");
        return;
    }
    if (memcmp(sector, "LUKS\xba\xbe", 6) == 0) {
        snprintf(out, out_size, "luks");
        return;
    }
    if (size >= 2048 && read_at(fd, offset + 1024, super, sizeof(super)) == 0 &&
        read_le16(super + 56) == 0xef53) {
        uint32_t incompat = read_le32(super + 96);
        if (incompat & 0x40) snprintf(out, out_size, "ext4");
        else if (incompat & 0x4) snprintf(out, out_size, "ext3");
        else snprintf(out, out_size, "ext2");
        return;
    }
    if (size >= 34816) {
        unsigned char iso[8];
        if (read_at(fd, offset + 32769, iso, 5) == 0 &&
            memcmp(iso, "CD001", 5) == 0) {
            snprintf(out, out_size, "iso9660");
            return;
        }
    }
    if (all_zero) snprintf(out, out_size, "empty");
}

static const char *mbr_type_name(unsigned int type) {
    switch (type) {
    case 0x00: return "empty";
    case 0x01: return "FAT12";
    case 0x04: return "FAT16";
    case 0x05: return "extended";
    case 0x06: return "FAT16";
    case 0x07: return "NTFS/exFAT";
    case 0x0b: return "FAT32";
    case 0x0c: return "FAT32 LBA";
    case 0x0e: return "FAT16 LBA";
    case 0x0f: return "extended LBA";
    case 0x82: return "Linux swap";
    case 0x83: return "Linux";
    case 0x8e: return "Linux LVM";
    case 0xef: return "EFI system";
    case 0xee: return "GPT protective";
    case 0xfd: return "Linux RAID";
    default: return "other";
    }
}

static const char *gpt_type_name(const unsigned char *guid) {
    static const unsigned char linux_fs[16] = {
        0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47,
        0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4
    };
    static const unsigned char efi_system[16] = {
        0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11,
        0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b
    };
    static const unsigned char ms_basic[16] = {
        0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44,
        0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7
    };
    static const unsigned char linux_swap[16] = {
        0x6d, 0xfd, 0x57, 0x06, 0xab, 0xa4, 0xc4, 0x43,
        0x84, 0xe5, 0x09, 0x33, 0xc4, 0xe4, 0xf4, 0xf4
    };
    static const unsigned char bios_boot[16] = {
        0x48, 0x61, 0x68, 0x21, 0x49, 0x64, 0x6f, 0x6e,
        0x74, 0x4e, 0x65, 0x65, 0x64, 0x45, 0x46, 0x49
    };
    if (memcmp(guid, linux_fs, 16) == 0) return "Linux filesystem";
    if (memcmp(guid, efi_system, 16) == 0) return "EFI system";
    if (memcmp(guid, ms_basic, 16) == 0) return "Microsoft basic data";
    if (memcmp(guid, linux_swap, 16) == 0) return "Linux swap";
    if (memcmp(guid, bios_boot, 16) == 0) return "BIOS boot";
    return "GPT partition";
}

static void compute_free_gap(struct disk_info *disk) {
    unsigned long long cursor = ALIGN_SECTORS * SECTOR_SIZE;
    unsigned long long best_offset = 0;
    unsigned long long best_size = 0;
    disk->free_offset = 0;
    disk->free_size = 0;
    disk->free_slot = 0;
    if (disk->table == TABLE_MBR) {
        int used[5] = { 0, 0, 0, 0, 0 };
        for (int i = 0; i < disk->partition_count; i++) {
            if (disk->partitions[i].number >= 1 &&
                disk->partitions[i].number <= 4) {
                used[disk->partitions[i].number] = 1;
            }
        }
        for (int slot = 1; slot <= 4; slot++) {
            if (!used[slot]) {
                disk->free_slot = slot;
                break;
            }
        }
        if (!disk->free_slot) return;
    } else if (disk->table == TABLE_NONE) {
        disk->free_slot = 1;
    } else {
        return;
    }
    for (;;) {
        unsigned long long next_start = disk->size;
        int advanced = 0;
        for (int i = 0; i < disk->partition_count; i++) {
            unsigned long long start = disk->partitions[i].offset;
            unsigned long long end = start + disk->partitions[i].size;
            if (cursor >= start && cursor < end) {
                cursor = end;
                advanced = 1;
            } else if (start > cursor && start < next_start) {
                next_start = start;
            }
        }
        if (advanced) continue;
        if (next_start > cursor && next_start - cursor > best_size) {
            best_offset = cursor;
            best_size = next_start - cursor;
        }
        if (next_start >= disk->size) break;
        cursor = next_start;
    }
    if (best_size >= 8ULL * 1024 * 1024) {
        unsigned long long aligned = (best_offset + ALIGN_SECTORS * SECTOR_SIZE - 1) /
                                     (ALIGN_SECTORS * SECTOR_SIZE) *
                                     (ALIGN_SECTORS * SECTOR_SIZE);
        if (aligned < best_offset + best_size) {
            disk->free_offset = aligned;
            disk->free_size = best_offset + best_size - aligned;
            disk->free_size -= disk->free_size % (ALIGN_SECTORS * SECTOR_SIZE);
            if (disk->free_size < 8ULL * 1024 * 1024) {
                disk->free_offset = 0;
                disk->free_size = 0;
            }
        }
    }
}

static int read_disk(const char *path, struct disk_info *disk) {
    memset(disk, 0, sizeof(*disk));
    snprintf(disk->path, sizeof(disk->path), "%s", path);
    snprintf(disk->fs, sizeof(disk->fs), "unknown");
    disk->table = TABLE_UNKNOWN;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    off_t end = lseek(fd, 0, SEEK_END);
    if (end > 0) disk->size = (unsigned long long)end;
    disk->readable = 1;
    unsigned char sector[512];
    if (disk->size < 512 || read_at(fd, 0, sector, sizeof(sector)) != 0) {
        close(fd);
        return 0;
    }
    detect_fs(fd, 0, disk->size, disk->fs, sizeof(disk->fs));
    if (sector[510] != 0x55 || sector[511] != 0xaa) {
        disk->table = TABLE_NONE;
        compute_free_gap(disk);
        close(fd);
        return 0;
    }
    int protective = 0;
    for (int i = 0; i < 4; i++) {
        if (sector[446 + i * 16 + 4] == 0xee) protective = 1;
    }
    if (protective) {
        unsigned char header[512];
        disk->table = TABLE_GPT;
        if (read_at(fd, 512, header, sizeof(header)) == 0 &&
            memcmp(header, "EFI PART", 8) == 0) {
            uint64_t entries_lba = read_le64(header + 72);
            uint32_t entry_count = read_le32(header + 80);
            uint32_t entry_size = read_le32(header + 84);
            if (entry_count > 128) entry_count = 128;
            if (entry_size >= 128 && entry_size <= 4096 && entries_lba > 0) {
                for (uint32_t i = 0; i < entry_count &&
                                    disk->partition_count < MAX_PARTITIONS; i++) {
                    unsigned char entry[128];
                    unsigned long long at = entries_lba * SECTOR_SIZE +
                                            (unsigned long long)i * entry_size;
                    if (read_at(fd, at, entry, sizeof(entry)) != 0) break;
                    int empty = 1;
                    for (int b = 0; b < 16; b++) {
                        if (entry[b] != 0) empty = 0;
                    }
                    if (empty) continue;
                    uint64_t first = read_le64(entry + 32);
                    uint64_t last = read_le64(entry + 40);
                    if (first == 0 || last < first) continue;
                    struct partition_info *part =
                        &disk->partitions[disk->partition_count++];
                    memset(part, 0, sizeof(*part));
                    part->number = (int)i + 1;
                    part->offset = first * SECTOR_SIZE;
                    part->size = (last - first + 1) * SECTOR_SIZE;
                    part->type = 0;
                    snprintf(part->type_name, sizeof(part->type_name), "%s",
                             gpt_type_name(entry));
                    detect_fs(fd, part->offset, part->size, part->fs,
                              sizeof(part->fs));
                }
            }
        }
    } else {
        disk->table = TABLE_MBR;
        for (int i = 0; i < 4; i++) {
            const unsigned char *entry = sector + 446 + i * 16;
            unsigned int type = entry[4];
            uint32_t lba = read_le32(entry + 8);
            uint32_t sectors = read_le32(entry + 12);
            if (type == 0 || lba == 0 || sectors == 0) continue;
            struct partition_info *part =
                &disk->partitions[disk->partition_count++];
            memset(part, 0, sizeof(*part));
            part->number = i + 1;
            part->offset = (unsigned long long)lba * SECTOR_SIZE;
            part->size = (unsigned long long)sectors * SECTOR_SIZE;
            part->type = type;
            part->bootable = entry[0] == 0x80;
            snprintf(part->type_name, sizeof(part->type_name), "%s",
                     mbr_type_name(type));
            detect_fs(fd, part->offset, part->size, part->fs, sizeof(part->fs));
        }
    }
    compute_free_gap(disk);
    close(fd);
    return 0;
}

static int is_disk_name(const char *name) {
    size_t length = strlen(name);
    if (length == 3 && (strncmp(name, "sd", 2) == 0 ||
                        strncmp(name, "hd", 2) == 0 ||
                        strncmp(name, "vd", 2) == 0) &&
        name[2] >= 'a' && name[2] <= 'z') return 1;
    if (length >= 5 && strncmp(name, "nvme", 4) == 0) {
        for (size_t i = 4; i < length; i++) {
            if (!isdigit((unsigned char)name[i]) && name[i] != 'n') return 0;
        }
        return isdigit((unsigned char)name[length - 1]) != 0;
    }
    if (length >= 7 && strncmp(name, "mmcblk", 6) == 0) {
        for (size_t i = 6; i < length; i++) {
            if (!isdigit((unsigned char)name[i])) return 0;
        }
        return 1;
    }
    return 0;
}

static int enumerate_disks(struct disk_info *disks, int max_disks) {
    int count = 0;
    DIR *directory = opendir("/dev");
    if (directory) {
        struct dirent *entry;
        while ((entry = readdir(directory)) != NULL && count < max_disks) {
            if (!is_disk_name(entry->d_name)) continue;
            char path[64];
            snprintf(path, sizeof(path), "/dev/%s", entry->d_name);
            if (read_disk(path, &disks[count]) == 0) count++;
        }
        closedir(directory);
    }
    if (count == 0) {
        const char *candidates[] = {
            "/dev/sda", "/dev/hda", "/dev/sdb", "/dev/hdb",
            "/dev/sdc", "/dev/hdc", "/dev/sdd", "/dev/hdd"
        };
        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]) &&
                           count < max_disks; i++) {
            struct stat st;
            if (stat(candidates[i], &st) != 0) continue;
            if (read_disk(candidates[i], &disks[count]) == 0) count++;
        }
    }
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (strcmp(disks[j].path, disks[i].path) < 0) {
                struct disk_info swap = disks[i];
                disks[i] = disks[j];
                disks[j] = swap;
            }
        }
    }
    return count;
}

static const char *table_name(enum table_kind table) {
    switch (table) {
    case TABLE_NONE: return "none";
    case TABLE_MBR: return "mbr";
    case TABLE_GPT: return "gpt";
    case TABLE_UNKNOWN: return "unknown";
    }
    return "unknown";
}

static void partition_node(const char *disk_path, int number, char *out,
                           size_t size);

static void print_disk_list(void) {
    struct disk_info disks[MAX_DISKS];
    int count = enumerate_disks(disks, MAX_DISKS);
    for (int i = 0; i < count; i++) {
        struct disk_info *disk = &disks[i];
        printf("disk path=%s size=%llu table=%s fs=%s\n", disk->path,
               disk->size, table_name(disk->table), disk->fs);
        for (int p = 0; p < disk->partition_count; p++) {
            struct partition_info *part = &disk->partitions[p];
            char node[80];
            partition_node(disk->path, part->number, node, sizeof(node));
            printf("partition disk=%s number=%d path=%s size=%llu offset=%llu "
                   "type=0x%02x fs=%s bootable=%s type_name=%s\n",
                   disk->path, part->number, node,
                   part->size, part->offset, part->type, part->fs,
                   yes_no(part->bootable), part->type_name);
        }
        if (disk->free_size > 0 && disk->free_slot > 0) {
            printf("free disk=%s size=%llu offset=%llu slot=%d\n", disk->path,
                   disk->free_size, disk->free_offset, disk->free_slot);
        }
    }
    if (count == 0) printf("disk path=none size=0 table=none fs=none\n");
    fflush(stdout);
}

static void partition_node(const char *disk_path, int number, char *out,
                           size_t size) {
    size_t length = strlen(disk_path);
    if (length > 0 && isdigit((unsigned char)disk_path[length - 1])) {
        snprintf(out, size, "%sp%d", disk_path, number);
    } else {
        snprintf(out, size, "%s%d", disk_path, number);
    }
}

static int split_device(const char *device, char *disk_path, size_t size,
                        int *partition_number) {
    *partition_number = 0;
    snprintf(disk_path, size, "%s", device);
    struct stat st;
    const char *base = strrchr(device, '/');
    base = base ? base + 1 : device;
    if (is_disk_name(base)) return 0;
    size_t length = strlen(device);
    size_t digit_start = length;
    while (digit_start > 0 && isdigit((unsigned char)device[digit_start - 1])) {
        digit_start--;
    }
    if (digit_start == length || digit_start == 0) return -1;
    char candidate[64];
    size_t candidate_length = digit_start;
    if (candidate_length >= sizeof(candidate)) return -1;
    memcpy(candidate, device, candidate_length);
    candidate[candidate_length] = 0;
    if (candidate_length > 1 && candidate[candidate_length - 1] == 'p' &&
        isdigit((unsigned char)candidate[candidate_length - 2])) {
        candidate[candidate_length - 1] = 0;
    }
    const char *candidate_base = strrchr(candidate, '/');
    candidate_base = candidate_base ? candidate_base + 1 : candidate;
    if (!is_disk_name(candidate_base)) return -1;
    if (stat(candidate, &st) != 0) return -1;
    snprintf(disk_path, size, "%s", candidate);
    *partition_number = atoi(device + digit_start);
    if (*partition_number < 1 || *partition_number > 16) return -1;
    return 0;
}

static int mkfs_ext2(int fd, unsigned long long base_offset,
                     unsigned long long size_bytes) {
    format_base_offset = base_offset;
    if (size_bytes < 16ULL * 1024 * 1024) {
        fprintf(stderr, "jap-install: ext2 target is too small (%llu bytes)\n",
                size_bytes);
        format_base_offset = 0;
        return -1;
    }
    uint32_t blocks = (uint32_t)(size_bytes / EXT2_BLOCK_SIZE);
    uint32_t first_data_block = 1;
    uint32_t groups = (blocks - first_data_block + EXT2_BLOCKS_PER_GROUP - 1) /
                      EXT2_BLOCKS_PER_GROUP;
    unsigned long long wanted_inodes = size_bytes / 8192ULL;
    if (wanted_inodes < 1024) wanted_inodes = 1024;
    uint32_t inodes_per_group =
        (uint32_t)((wanted_inodes + groups - 1) / groups);
    inodes_per_group = (inodes_per_group + 7U) & ~7U;
    if (inodes_per_group < 64) inodes_per_group = 64;
    if (inodes_per_group > EXT2_BLOCKS_PER_GROUP) {
        inodes_per_group = EXT2_BLOCKS_PER_GROUP;
    }
    uint32_t inode_table_blocks =
        inodes_per_group * EXT2_INODE_SIZE / EXT2_BLOCK_SIZE;
    uint32_t gdt_blocks = (groups * 32U + EXT2_BLOCK_SIZE - 1) / EXT2_BLOCK_SIZE;
    uint32_t inodes = groups * inodes_per_group;
    uint32_t *block_bitmap = calloc(groups, sizeof(uint32_t));
    uint32_t *inode_bitmap = calloc(groups, sizeof(uint32_t));
    uint32_t *inode_table = calloc(groups, sizeof(uint32_t));
    uint32_t *free_blocks = calloc(groups, sizeof(uint32_t));
    uint32_t *free_inodes = calloc(groups, sizeof(uint32_t));
    unsigned char *block = calloc(1, EXT2_BLOCK_SIZE);
    unsigned char *gdt = calloc(gdt_blocks, EXT2_BLOCK_SIZE);
    if (!block_bitmap || !inode_bitmap || !inode_table || !free_blocks ||
        !free_inodes || !block || !gdt) {
        fprintf(stderr, "jap-install: out of memory while formatting\n");
        format_base_offset = 0;
        free(block_bitmap);
        free(inode_bitmap);
        free(inode_table);
        free(free_blocks);
        free(free_inodes);
        free(block);
        free(gdt);
        return -1;
    }
    uint32_t total_free_blocks = 0;
    uint32_t total_free_inodes = 0;
    for (uint32_t group = 0; group < groups; group++) {
        uint32_t group_start = first_data_block + group * EXT2_BLOCKS_PER_GROUP;
        uint32_t group_blocks = blocks - group_start;
        if (group_blocks > EXT2_BLOCKS_PER_GROUP) {
            group_blocks = EXT2_BLOCKS_PER_GROUP;
        }
        uint32_t metadata = 1U + gdt_blocks + 2U + inode_table_blocks;
        if (group == 0) metadata += 1U;
        if (group_blocks <= metadata + 4U) {
            fprintf(stderr, "jap-install: ext2 target is too small\n");
            format_base_offset = 0;
            free(block_bitmap);
            free(inode_bitmap);
            free(inode_table);
            free(free_blocks);
            free(free_inodes);
            free(block);
            free(gdt);
            return -1;
        }
        uint32_t cursor = group_start + 1U + gdt_blocks;
        block_bitmap[group] = cursor++;
        inode_bitmap[group] = cursor++;
        inode_table[group] = cursor;
        cursor += inode_table_blocks;
        uint32_t used = cursor - group_start;
        if (group == 0) used += 2U;
        free_blocks[group] = group_blocks - used;
        free_inodes[group] = inodes_per_group;
        if (group == 0) free_inodes[group] -= 11U;
        total_free_blocks += free_blocks[group];
        total_free_inodes += free_inodes[group];
        unsigned char *desc = gdt + group * 32U;
        write_le32(desc + 0, block_bitmap[group]);
        write_le32(desc + 4, inode_bitmap[group]);
        write_le32(desc + 8, inode_table[group]);
        write_le16(desc + 12, (uint16_t)free_blocks[group]);
        write_le16(desc + 14, (uint16_t)free_inodes[group]);
        write_le16(desc + 16, group == 0 ? 2 : 0);
    }
    unsigned char super[1024];
    memset(super, 0, sizeof(super));
    uint32_t now = (uint32_t)time(NULL);
    write_le32(super + 0, inodes);
    write_le32(super + 4, blocks);
    write_le32(super + 8, 0);
    write_le32(super + 12, total_free_blocks);
    write_le32(super + 16, total_free_inodes);
    write_le32(super + 20, first_data_block);
    write_le32(super + 24, 0);
    write_le32(super + 28, 0);
    write_le32(super + 32, EXT2_BLOCKS_PER_GROUP);
    write_le32(super + 36, EXT2_BLOCKS_PER_GROUP);
    write_le32(super + 40, inodes_per_group);
    write_le32(super + 44, now);
    write_le32(super + 48, now);
    write_le16(super + 52, 0);
    write_le16(super + 54, 0xffff);
    write_le16(super + 56, 0xef53);
    write_le16(super + 58, 1);
    write_le16(super + 60, 1);
    write_le16(super + 62, 0);
    write_le32(super + 64, now);
    write_le32(super + 68, 0);
    write_le32(super + 72, 0);
    write_le32(super + 76, 1);
    write_le16(super + 80, 0);
    write_le16(super + 82, 0);
    write_le32(super + 84, 11);
    write_le16(super + 88, (uint16_t)EXT2_INODE_SIZE);
    write_le16(super + 90, 0);
    write_le32(super + 92, 0);
    write_le32(super + 96, 0x2);
    write_le32(super + 100, 0);
    unsigned char uuid[16];
    if (getrandom(uuid, sizeof(uuid), 0) != (ssize_t)sizeof(uuid)) {
        memset(uuid, 0x4a, sizeof(uuid));
    }
    uuid[6] = (unsigned char)((uuid[6] & 0x0f) | 0x40);
    uuid[8] = (unsigned char)((uuid[8] & 0x3f) | 0x80);
    memcpy(super + 104, uuid, sizeof(uuid));
    memcpy(super + 120, "JapOS", 6);
    write_le32(super + 264, now);
    int result = 0;
    for (uint32_t group = 0; group < groups && result == 0; group++) {
        uint32_t group_start = first_data_block + group * EXT2_BLOCKS_PER_GROUP;
        uint32_t group_blocks = blocks - group_start;
        if (group_blocks > EXT2_BLOCKS_PER_GROUP) {
            group_blocks = EXT2_BLOCKS_PER_GROUP;
        }
        unsigned char group_super[1024];
        memcpy(group_super, super, sizeof(group_super));
        write_le16(group_super + 90, (uint16_t)group);
        if (group == 0) {
            memset(block, 0, EXT2_BLOCK_SIZE);
            if (write_at(fd, 0, block, EXT2_BLOCK_SIZE) != 0) result = -1;
            if (result == 0 &&
                write_at(fd, EXT2_BLOCK_SIZE, group_super, sizeof(group_super)) != 0) {
                result = -1;
            }
        } else if (write_at(fd, (unsigned long long)group_start * EXT2_BLOCK_SIZE,
                            group_super, sizeof(group_super)) != 0) {
            result = -1;
        }
        if (result == 0 &&
            write_at(fd, (unsigned long long)(group_start + 1U) * EXT2_BLOCK_SIZE,
                     gdt, (size_t)gdt_blocks * EXT2_BLOCK_SIZE) != 0) {
            result = -1;
        }
        memset(block, 0, EXT2_BLOCK_SIZE);
        uint32_t metadata_end = inode_table[group] + inode_table_blocks;
        for (uint32_t b = group_start; b < metadata_end; b++) {
            uint32_t index = b - group_start;
            block[index / 8] |= (unsigned char)(1U << (index % 8));
        }
        if (group == 0) {
            uint32_t root_block = metadata_end;
            uint32_t lost_block = metadata_end + 1U;
            block[(root_block - group_start) / 8] |=
                (unsigned char)(1U << ((root_block - group_start) % 8));
            block[(lost_block - group_start) / 8] |=
                (unsigned char)(1U << ((lost_block - group_start) % 8));
        }
        for (uint32_t b = group_blocks; b < EXT2_BLOCKS_PER_GROUP; b++) {
            block[b / 8] |= (unsigned char)(1U << (b % 8));
        }
        if (result == 0 &&
            write_at(fd, (unsigned long long)block_bitmap[group] * EXT2_BLOCK_SIZE,
                     block, EXT2_BLOCK_SIZE) != 0) {
            result = -1;
        }
        memset(block, 0, EXT2_BLOCK_SIZE);
        if (group == 0) {
            for (uint32_t inode = 1; inode <= 11; inode++) {
                block[(inode - 1) / 8] |=
                    (unsigned char)(1U << ((inode - 1) % 8));
            }
        }
        for (uint32_t inode = inodes_per_group;
             inode < EXT2_BLOCKS_PER_GROUP; inode++) {
            block[inode / 8] |= (unsigned char)(1U << (inode % 8));
        }
        if (result == 0 &&
            write_at(fd, (unsigned long long)inode_bitmap[group] * EXT2_BLOCK_SIZE,
                     block, EXT2_BLOCK_SIZE) != 0) {
            result = -1;
        }
        memset(block, 0, EXT2_BLOCK_SIZE);
        for (uint32_t b = 0; b < inode_table_blocks && result == 0; b++) {
            if (write_at(fd,
                         (unsigned long long)(inode_table[group] + b) *
                             EXT2_BLOCK_SIZE,
                         block, EXT2_BLOCK_SIZE) != 0) {
                result = -1;
            }
        }
    }
    if (result == 0) {
        uint32_t root_block = inode_table[0] + inode_table_blocks;
        uint32_t lost_block = root_block + 1U;
        unsigned char inode[EXT2_INODE_SIZE];
        memset(inode, 0, sizeof(inode));
        write_le16(inode + 0, 0x41ed);
        write_le32(inode + 4, EXT2_BLOCK_SIZE);
        write_le32(inode + 8, now);
        write_le32(inode + 12, now);
        write_le32(inode + 16, now);
        write_le16(inode + 26, 3);
        write_le32(inode + 28, 2);
        write_le32(inode + 40, root_block);
        unsigned long long root_inode_at =
            (unsigned long long)inode_table[0] * EXT2_BLOCK_SIZE +
            1ULL * EXT2_INODE_SIZE;
        if (write_at(fd, root_inode_at, inode, sizeof(inode)) != 0) result = -1;
        memset(inode, 0, sizeof(inode));
        write_le16(inode + 0, 0x41c0);
        write_le32(inode + 4, EXT2_BLOCK_SIZE);
        write_le32(inode + 8, now);
        write_le32(inode + 12, now);
        write_le32(inode + 16, now);
        write_le16(inode + 26, 2);
        write_le32(inode + 28, 2);
        write_le32(inode + 40, lost_block);
        unsigned long long lost_inode_at =
            (unsigned long long)inode_table[0] * EXT2_BLOCK_SIZE +
            10ULL * EXT2_INODE_SIZE;
        if (result == 0 &&
            write_at(fd, lost_inode_at, inode, sizeof(inode)) != 0) {
            result = -1;
        }
        memset(block, 0, EXT2_BLOCK_SIZE);
        write_le32(block + 0, 2);
        write_le16(block + 4, 12);
        block[6] = 1;
        block[7] = 2;
        block[8] = '.';
        write_le32(block + 12, 2);
        write_le16(block + 16, 12);
        block[18] = 2;
        block[19] = 2;
        block[20] = '.';
        block[21] = '.';
        write_le32(block + 24, 11);
        write_le16(block + 28, (uint16_t)(EXT2_BLOCK_SIZE - 24));
        block[30] = 10;
        block[31] = 2;
        memcpy(block + 32, "lost+found", 10);
        if (result == 0 &&
            write_at(fd, (unsigned long long)root_block * EXT2_BLOCK_SIZE,
                     block, EXT2_BLOCK_SIZE) != 0) {
            result = -1;
        }
        memset(block, 0, EXT2_BLOCK_SIZE);
        write_le32(block + 0, 11);
        write_le16(block + 4, 12);
        block[6] = 1;
        block[7] = 2;
        block[8] = '.';
        write_le32(block + 12, 2);
        write_le16(block + 16, (uint16_t)(EXT2_BLOCK_SIZE - 12));
        block[18] = 2;
        block[19] = 2;
        block[20] = '.';
        block[21] = '.';
        if (result == 0 &&
            write_at(fd, (unsigned long long)lost_block * EXT2_BLOCK_SIZE,
                     block, EXT2_BLOCK_SIZE) != 0) {
            result = -1;
        }
    }
    free(block_bitmap);
    free(inode_bitmap);
    free(inode_table);
    free(free_blocks);
    free(free_inodes);
    free(block);
    free(gdt);
    format_base_offset = 0;
    if (result != 0) {
        fprintf(stderr, "jap-install: writing ext2 filesystem failed: %s\n",
                strerror(errno));
        return -1;
    }
    sync();
    return 0;
}

static void fill_partition_entry(unsigned char *entry,
                                 unsigned long long offset,
                                 unsigned long long size, int bootable) {
    memset(entry, 0, 16);
    entry[0] = bootable ? 0x80 : 0x00;
    entry[1] = 0xfe;
    entry[2] = 0xff;
    entry[3] = 0xff;
    entry[4] = 0x83;
    entry[5] = 0xfe;
    entry[6] = 0xff;
    entry[7] = 0xff;
    write_le32(entry + 8, (uint32_t)(offset / SECTOR_SIZE));
    write_le32(entry + 12, (uint32_t)(size / SECTOR_SIZE));
}

static int write_new_mbr(const char *disk_path, unsigned long long offset,
                         unsigned long long size) {
    int fd = open(disk_path, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "jap-install: open %s: %s\n", disk_path, strerror(errno));
        return -1;
    }
    unsigned char sector[512];
    memset(sector, 0, sizeof(sector));
    unsigned char signature[4];
    if (getrandom(signature, sizeof(signature), 0) !=
        (ssize_t)sizeof(signature)) {
        memcpy(signature, "Jap1", 4);
    }
    memcpy(sector + 440, signature, 4);
    fill_partition_entry(sector + 446, offset, size, 0);
    sector[510] = 0x55;
    sector[511] = 0xaa;
    int result = write_at(fd, 0, sector, sizeof(sector));
    close(fd);
    if (result != 0) {
        fprintf(stderr, "jap-install: writing MBR on %s failed: %s\n",
                disk_path, strerror(errno));
        return -1;
    }
    sync();
    return 0;
}

static int write_mbr_partition(const char *disk_path, int slot,
                               unsigned long long offset,
                               unsigned long long size) {
    int fd = open(disk_path, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "jap-install: open %s: %s\n", disk_path, strerror(errno));
        return -1;
    }
    unsigned char sector[512];
    if (read_at(fd, 0, sector, sizeof(sector)) != 0 ||
        sector[510] != 0x55 || sector[511] != 0xaa) {
        fprintf(stderr, "jap-install: %s no longer has an MBR table\n", disk_path);
        close(fd);
        return -1;
    }
    unsigned char *entry = sector + 446 + (slot - 1) * 16;
    if (entry[4] != 0) {
        fprintf(stderr, "jap-install: partition slot %d on %s is no longer free\n",
                slot, disk_path);
        close(fd);
        return -1;
    }
    for (int i = 0; i < 4; i++) {
        const unsigned char *other = sector + 446 + i * 16;
        if (other[4] == 0) continue;
        unsigned long long other_start =
            (unsigned long long)read_le32(other + 8) * SECTOR_SIZE;
        unsigned long long other_end =
            other_start + (unsigned long long)read_le32(other + 12) * SECTOR_SIZE;
        if (offset < other_end && other_start < offset + size) {
            fprintf(stderr,
                    "jap-install: new partition would overlap partition %d on %s\n",
                    i + 1, disk_path);
            close(fd);
            return -1;
        }
    }
    fill_partition_entry(entry, offset, size, 1);
    int result = write_at(fd, 0, sector, sizeof(sector));
    close(fd);
    if (result != 0) {
        fprintf(stderr, "jap-install: writing partition table on %s failed: %s\n",
                disk_path, strerror(errno));
        return -1;
    }
    sync();
    return 0;
}

static int mount_source_for(const char *target, char *source, size_t size) {
    FILE *file = fopen("/proc/mounts", "r");
    if (!file) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), file)) {
        char candidate_source[128];
        char mountpoint[256];
        char type[64];
        if (sscanf(line, "%127s on %255s type %63s", candidate_source,
                   mountpoint, type) == 3 &&
            strcmp(mountpoint, target) == 0) {
            snprintf(source, size, "%s", candidate_source);
            found = 1;
        }
    }
    fclose(file);
    return found;
}

static int path_is_target_or_inside(const char *path) {
    size_t length = strlen(target_root);
    return strncmp(path, target_root, length) == 0 &&
           (path[length] == 0 || path[length] == '/');
}

static int copy_regular_file(const char *source, const char *destination,
                             const struct stat *source_stat) {
    struct stat destination_stat;
    if (lstat(destination, &destination_stat) == 0 &&
        S_ISLNK(destination_stat.st_mode)) {
        unlink(destination);
    }
    int input = open(source, O_RDONLY);
    if (input < 0) {
        fprintf(stderr, "jap-install: open %s: %s\n", source, strerror(errno));
        return -1;
    }
    int output = open(destination, O_WRONLY | O_CREAT | O_TRUNC,
                      source_stat->st_mode & 07777);
    if (output < 0) {
        fprintf(stderr, "jap-install: create %s: %s\n", destination,
                strerror(errno));
        close(input);
        return -1;
    }
    unsigned char buffer[16384];
    ssize_t count;
    int result = 0;
    while ((count = read(input, buffer, sizeof(buffer))) > 0) {
        ssize_t done = 0;
        while (done < count) {
            ssize_t written = write(output, buffer + done, (size_t)(count - done));
            if (written <= 0) {
                result = -1;
                break;
            }
            done += written;
        }
        if (result) break;
        copied_bytes += count;
    }
    if (count < 0) result = -1;
    close(input);
    close(output);
    if (result == 0) {
        chmod(destination, source_stat->st_mode & 07777);
        chown(destination, source_stat->st_uid, source_stat->st_gid);
        copied_files++;
    } else {
        fprintf(stderr, "jap-install: copy %s to %s failed\n", source, destination);
    }
    return result;
}

static int copy_entry(const char *source, const char *destination, int depth);
static int copy_directory(const char *source, const char *destination,
                          const struct stat *source_stat, int depth) {
    struct stat destination_stat;
    if (lstat(destination, &destination_stat) == 0 &&
        !S_ISDIR(destination_stat.st_mode)) {
        unlink(destination);
    }
    if (mkdir(destination, source_stat->st_mode & 07777) != 0 &&
        errno != EEXIST) {
        fprintf(stderr, "jap-install: mkdir %s: %s\n", destination,
                strerror(errno));
        return -1;
    }
    copied_dirs++;
    DIR *directory = opendir(source);
    if (!directory) {
        fprintf(stderr, "jap-install: opendir %s: %s\n", source, strerror(errno));
        return -1;
    }
    char **names = NULL;
    size_t count = 0;
    size_t capacity = 0;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (depth == 0 && (strcmp(entry->d_name, "mnt") == 0 ||
                           strcmp(entry->d_name, "proc") == 0 ||
                           strcmp(entry->d_name, "dev") == 0 ||
                           strcmp(entry->d_name, "tmp") == 0)) {
            skipped_entries++;
            continue;
        }
        if (strcmp(source, "/var/lib/pkg") == 0 &&
            strcmp(entry->d_name, "staging") == 0) {
            skipped_entries++;
            continue;
        }
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 64;
            names = realloc(names, capacity * sizeof(char *));
            if (!names) {
                closedir(directory);
                return -1;
            }
        }
        names[count++] = strdup(entry->d_name);
    }
    closedir(directory);
    int result = 0;
    for (size_t i = 0; i < count; i++) {
        char child_source[1024];
        char child_destination[1024];
        if (join_path(child_source, sizeof(child_source), source, names[i]) != 0 ||
            join_path(child_destination, sizeof(child_destination), destination,
                      names[i]) != 0) {
            fprintf(stderr, "jap-install: path too long under %s\n", source);
            result = -1;
            copy_errors++;
        } else if (!path_is_target_or_inside(child_source)) {
            if (copy_entry(child_source, child_destination, depth + 1) != 0) {
                result = -1;
                copy_errors++;
            }
        } else {
            skipped_entries++;
        }
        free(names[i]);
    }
    free(names);
    chmod(destination, source_stat->st_mode & 07777);
    chown(destination, source_stat->st_uid, source_stat->st_gid);
    return result;
}

static int copy_entry(const char *source, const char *destination, int depth) {
    struct stat source_stat;
    if (lstat(source, &source_stat) != 0) {
        fprintf(stderr, "jap-install: stat %s: %s\n", source, strerror(errno));
        return -1;
    }
    if (S_ISDIR(source_stat.st_mode)) {
        return copy_directory(source, destination, &source_stat, depth);
    }
    if (S_ISREG(source_stat.st_mode)) {
        return copy_regular_file(source, destination, &source_stat);
    }
    if (S_ISLNK(source_stat.st_mode)) {
        char target[512];
        ssize_t length = readlink(source, target, sizeof(target) - 1);
        if (length < 0) return -1;
        target[length] = 0;
        struct stat destination_stat;
        if (lstat(destination, &destination_stat) == 0) {
            if (S_ISDIR(destination_stat.st_mode)) rmdir(destination);
            else unlink(destination);
        }
        if (symlink(target, destination) != 0) {
            fprintf(stderr, "jap-install: symlink %s: %s\n", destination,
                    strerror(errno));
            return -1;
        }
        copied_files++;
        return 0;
    }
    skipped_entries++;
    return 0;
}

static int ensure_directory(const char *path, mode_t mode) {
    if (mkdir(path, mode) != 0 && errno != EEXIST) return -1;
    chmod(path, mode);
    chown(path, 0, 0);
    return 0;
}

static int remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) {
        if (unlink(path) == 0) pruned_entries++;
        return 0;
    }
    DIR *directory = opendir(path);
    if (directory) {
        char **names = NULL;
        size_t count = 0;
        size_t capacity = 0;
        struct dirent *entry;
        while ((entry = readdir(directory)) != NULL) {
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) continue;
            if (count == capacity) {
                capacity = capacity ? capacity * 2 : 32;
                names = realloc(names, capacity * sizeof(char *));
                if (!names) break;
            }
            names[count++] = strdup(entry->d_name);
        }
        closedir(directory);
        for (size_t i = 0; i < count; i++) {
            char child[1024];
            if (join_path(child, sizeof(child), path, names[i]) == 0) {
                remove_tree(child);
            }
            free(names[i]);
        }
        free(names);
    }
    if (rmdir(path) == 0) pruned_entries++;
    return 0;
}

static void prune_minimal(void) {
    static const char *paths[] = {
        "usr/apps", "bin/ui", "bin/japos-ui", "bin/guidemo", "bin/guibench",
        "bin/gputest", "bin/gpuinfo", "bin/gldemo", "bin/dispdraw",
        "usr/lib/libgui.a", "usr/lib/libTinyGL.a", "usr/include/gui.h",
        "usr/include/GL", "usr/include/tgl_japos.h", "usr/include/sys/gpu.h",
        "usr/include/sys/fb.h", "usr/include/sys/mouse.h",
        "usr/share/applications", "usr/share/icons", "usr/share/wallpapers",
        "usr/share/browser",
        "etc/ui.conf", "bin/cc", "bin/chibicc", "bin/as", "bin/ld",
        "bin/include", "usr/include", "usr/lib/crt0.o", "usr/lib/libc.a"
    };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        char path[1024];
        if (join_path(path, sizeof(path), target_root, paths[i]) == 0) {
            remove_tree(path);
        }
    }
    char apps[1024];
    join_path(apps, sizeof(apps), target_root, "usr/apps");
    ensure_directory(apps, 0755);
}

static int verify_file(const char *relative_path) {
    char source[1024];
    char destination[1024];
    join_path(source, sizeof(source), "/", relative_path);
    join_path(destination, sizeof(destination), target_root, relative_path);
    struct stat source_stat;
    struct stat destination_stat;
    int edited = strcmp(relative_path, "etc/passwd") == 0 ||
                 strcmp(relative_path, "etc/group") == 0 ||
                 strcmp(relative_path, "etc/rc") == 0 ||
                 strcmp(relative_path, "etc/hosts") == 0 ||
                 strcmp(relative_path, "etc/ui.conf") == 0 ||
                 strcmp(relative_path, "etc/pkg.conf") == 0;
    if (stat(destination, &destination_stat) != 0 ||
        destination_stat.st_size == 0 ||
        (!edited && (stat(source, &source_stat) != 0 ||
                     source_stat.st_size != destination_stat.st_size))) {
        fprintf(stderr, "jap-install: verification failed for %s\n", relative_path);
        return -1;
    }
    return 0;
}

static int verify_image(const char *base_path) {
    const char *extensions[] = { "png", "jpg" };
    for (size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++) {
        char relative_path[1024];
        char source[1024];
        char destination[1024];
        snprintf(relative_path, sizeof(relative_path), "%s.%s", base_path,
                 extensions[i]);
        join_path(source, sizeof(source), "/", relative_path);
        join_path(destination, sizeof(destination), target_root, relative_path);
        struct stat source_stat;
        struct stat destination_stat;
        if (stat(source, &source_stat) == 0 &&
            stat(destination, &destination_stat) == 0 &&
            source_stat.st_size == destination_stat.st_size) return 0;
    }
    fprintf(stderr, "jap-install: verification failed for %s.png or %s.jpg\n",
            base_path, base_path);
    return -1;
}

static int verify_install(enum profile_kind profile) {
    static const char *core[] = {
        "bin/init", "bin/shell", "bin/sh", "bin/jap-install", "bin/switch-root",
        "bin/udhcp", "bin/ping", "bin/wget", "bin/nc", "etc/passwd", "etc/rc",
        "etc/ssl/certs/ca-certificates.crt", "bin/pkg", "etc/pkg.conf",
        "bin/passwd", "bin/modctl", "usr/lib/libjmod.a",
        "lib/modules/pci-core.jmod", "lib/modules/rtl8139.jmod",
        "lib/modules/modules.index"
    };
    static const char *desktop[] = {
        "bin/cc", "bin/chibicc", "bin/as", "bin/ld", "usr/lib/crt0.o",
        "usr/lib/libc.a", "usr/include/stdio.h", "bin/include/stdarg.h",
        "bin/ui", "bin/guidemo", "usr/lib/libgui.a", "usr/include/gui.h",
        "usr/include/sys/fb.h", "etc/ui.conf",
        "usr/share/applications/files.desktop", "usr/apps/files",
        "usr/apps/notes", "usr/apps/term", "usr/apps/tasks",
        "usr/apps/image_viewer", "usr/apps/snake", "usr/apps/tetris",
        "usr/apps/pong", "bin/gpuinfo", "bin/gputest", "bin/guibench",
        "usr/include/sys/gpu.h", "bin/gldemo", "usr/lib/libTinyGL.a",
        "usr/include/GL/gl.h", "usr/include/tgl_japos.h",
        "usr/include/sys/jmod.h", "usr/share/browser/japsearch.html"
    };
    for (size_t i = 0; i < sizeof(core) / sizeof(core[0]); i++) {
        if (verify_file(core[i]) != 0) return -1;
    }
    char config_path[1024];
    struct stat config_stat;
    join_path(config_path, sizeof(config_path), target_root, "etc/japos.conf");
    if (stat(config_path, &config_stat) != 0 || config_stat.st_size == 0) {
        fprintf(stderr, "jap-install: verification failed for etc/japos.conf\n");
        return -1;
    }
    if (profile == PROFILE_MINIMAL) return 0;
    for (size_t i = 0; i < sizeof(desktop) / sizeof(desktop[0]); i++) {
        if (verify_file(desktop[i]) != 0) return -1;
    }
    if (verify_image("usr/share/icons/files") != 0) return -1;
    if (verify_image("usr/share/icons/start") != 0) return -1;
    if (verify_image("usr/share/wallpapers/default") != 0) return -1;
    return 0;
}

static int write_rc_file(const char *path, const char *device) {
    char lines[128][512];
    int line_count = 0;
    FILE *file = fopen(path, "r");
    if (file) {
        char line[512];
        while (line_count < 128 && fgets(line, sizeof(line), file)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!line[0]) continue;
            if (strncmp(line, "switch-root ", 12) == 0) continue;
            if (strncmp(line, "udhcp ", 6) == 0 || strcmp(line, "udhcp") == 0) {
                continue;
            }
            if (strncmp(line, "udhcpc ", 7) == 0 || strcmp(line, "udhcpc") == 0) {
                continue;
            }
            snprintf(lines[line_count], sizeof(lines[line_count]), "%s", line);
            line_count++;
        }
        fclose(file);
    }
    file = fopen(path, "w");
    if (!file) {
        fprintf(stderr, "jap-install: write %s: %s\n", path, strerror(errno));
        return -1;
    }
    fprintf(file, "switch-root %s %s\n", device, target_root);
    fprintf(file, "udhcp eth0\n");
    int have_service_line = 0;
    for (int i = 0; i < line_count; i++) {
        fprintf(file, "%s\n", lines[i]);
        have_service_line = 1;
    }
    if (!have_service_line) {
        fprintf(file, "echo JapOS services started\n");
        fprintf(file, "true\n");
    }
    fclose(file);
    chmod(path, 0644);
    chown(path, 0, 0);
    return 0;
}

static int write_install_marker(const char *device, const struct options *opts,
                                const char *default_user) {
    char path[1024];
    join_path(path, sizeof(path), target_root, "etc/japos-installed");
    FILE *file = fopen(path, "w");
    if (!file) return -1;
    fprintf(file, "root_device=%s\n", device);
    fprintf(file, "root_target=%s\n", target_root);
    fprintf(file, "installed_from=initrd-tar\n");
    fprintf(file, "profile=%s\n", profile_name(opts->profile));
    fprintf(file, "hostname=%s\n", opts->hostname);
    fprintf(file, "default_user=%s\n", default_user);
    fclose(file);
    chmod(path, 0644);
    chown(path, 0, 0);
    return 0;
}

struct config_entry {
    char key[48];
    char value[128];
};

static int write_system_config(const struct options *opts,
                               const char *default_user) {
    char autologin[64];
    if (strcmp(opts->autologin, "yes") == 0) {
        snprintf(autologin, sizeof(autologin), "%s", default_user);
    } else {
        snprintf(autologin, sizeof(autologin), "%s", opts->autologin);
    }
    struct config_entry entries[32];
    int entry_count = 0;
    #define ADD_ENTRY(entry_key, entry_value) do { \
        snprintf(entries[entry_count].key, sizeof(entries[entry_count].key), \
                 "%s", entry_key); \
        snprintf(entries[entry_count].value, \
                 sizeof(entries[entry_count].value), "%s", entry_value); \
        entry_count++; \
    } while (0)
    char font_scale[8];
    snprintf(font_scale, sizeof(font_scale), "%d", opts->font_scale);
    ADD_ENTRY("system.hostname", opts->hostname);
    ADD_ENTRY("system.language", opts->language);
    ADD_ENTRY("system.keyboard", opts->keyboard);
    ADD_ENTRY("system.shell", "/bin/shell");
    ADD_ENTRY("system.default_user", default_user);
    ADD_ENTRY("system.gui_boot", yes_no(opts->gui_boot));
    ADD_ENTRY("system.live", "no");
    ADD_ENTRY("system.first_boot", "yes");
    ADD_ENTRY("system.profile", profile_name(opts->profile));
    ADD_ENTRY("boot.modules", "auto");
    ADD_ENTRY("boot.module_blacklist", "");
    ADD_ENTRY("services.network", "yes");
    ADD_ENTRY("services.dhcp", "yes");
    ADD_ENTRY("services.ssh", "no");
    ADD_ENTRY("services.server", "no");
    ADD_ENTRY("services.audio", "yes");
    ADD_ENTRY("audio.volume", "80");
    ADD_ENTRY("audio.muted", "no");
    ADD_ENTRY("network.interface", "eth0");
    ADD_ENTRY("network.mode", "dhcp");
    ADD_ENTRY("network.address", "");
    ADD_ENTRY("network.netmask", "");
    ADD_ENTRY("network.gateway", "");
    ADD_ENTRY("network.dns", "");
    ADD_ENTRY("desktop.theme", opts->theme);
    ADD_ENTRY("desktop.wallpaper", opts->wallpaper);
    ADD_ENTRY("desktop.font_scale", font_scale);
    ADD_ENTRY("desktop.icon_size", "64");
    ADD_ENTRY("users.allow_new", yes_no(opts->allow_new_users));
    ADD_ENTRY("users.autologin", autologin);
    ADD_ENTRY("power.idle_minutes", "15");
    ADD_ENTRY("power.power_button", "ask");
    #undef ADD_ENTRY
    char path[1024];
    join_path(path, sizeof(path), target_root, "etc/japos.conf");
    char lines[512][512];
    int line_count = 0;
    int written[32] = { 0 };
    FILE *file = fopen(path, "r");
    if (file) {
        char line[512];
        while (line_count < 512 && fgets(line, sizeof(line), file)) {
            line[strcspn(line, "\r\n")] = 0;
            char key[64] = "";
            const char *equals = strchr(line, '=');
            if (equals && line[0] != '#') {
                size_t key_length = (size_t)(equals - line);
                while (key_length > 0 && line[key_length - 1] == ' ') {
                    key_length--;
                }
                if (key_length < sizeof(key)) {
                    memcpy(key, line, key_length);
                    key[key_length] = 0;
                }
            }
            int replaced = 0;
            for (int i = 0; i < entry_count; i++) {
                if (key[0] && strcmp(key, entries[i].key) == 0) {
                    if (!written[i]) {
                        snprintf(lines[line_count], sizeof(lines[line_count]),
                                 "%s=%s", entries[i].key, entries[i].value);
                        line_count++;
                        written[i] = 1;
                    }
                    replaced = 1;
                    break;
                }
            }
            if (!replaced) {
                snprintf(lines[line_count], sizeof(lines[line_count]), "%s",
                         line);
                line_count++;
            }
        }
        fclose(file);
    }
    file = fopen(path, "w");
    if (!file) {
        fprintf(stderr, "jap-install: write %s: %s\n", path, strerror(errno));
        return -1;
    }
    for (int i = 0; i < line_count; i++) fprintf(file, "%s\n", lines[i]);
    for (int i = 0; i < entry_count; i++) {
        if (!written[i]) {
            fprintf(file, "%s=%s\n", entries[i].key, entries[i].value);
        }
    }
    fclose(file);
    chmod(path, 0644);
    chown(path, 0, 0);
    join_path(path, sizeof(path), target_root, "etc/hostname");
    file = fopen(path, "w");
    if (file) {
        fprintf(file, "%s\n", opts->hostname);
        fclose(file);
        chmod(path, 0644);
        chown(path, 0, 0);
    }
    return 0;
}

static int update_hosts(const char *hostname) {
    char path[1024];
    join_path(path, sizeof(path), target_root, "etc/hosts");
    char lines[64][256];
    int line_count = 0;
    FILE *file = fopen(path, "r");
    if (file) {
        char line[256];
        while (line_count < 64 && fgets(line, sizeof(line), file)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!line[0]) continue;
            if (strncmp(line, "127.0.0.1", 9) == 0) continue;
            snprintf(lines[line_count], sizeof(lines[line_count]), "%s", line);
            line_count++;
        }
        fclose(file);
    }
    file = fopen(path, "w");
    if (!file) return -1;
    fprintf(file, "127.0.0.1 localhost %s\n", hostname);
    int have_gateway = 0;
    for (int i = 0; i < line_count; i++) {
        fprintf(file, "%s\n", lines[i]);
        if (strncmp(lines[i], "10.0.2.2", 8) == 0) have_gateway = 1;
    }
    if (!have_gateway) fprintf(file, "10.0.2.2 host gateway\n");
    fclose(file);
    chmod(path, 0644);
    chown(path, 0, 0);
    return 0;
}

static void update_ui_conf(const struct options *opts) {
    char path[1024];
    join_path(path, sizeof(path), target_root, "etc/ui.conf");
    struct stat st;
    if (stat(path, &st) != 0) return;
    char lines[128][256];
    int line_count = 0;
    FILE *file = fopen(path, "r");
    if (file) {
        char line[256];
        while (line_count < 128 && fgets(line, sizeof(line), file)) {
            line[strcspn(line, "\r\n")] = 0;
            if (strncmp(line, "wallpaper=", 10) == 0 ||
                strncmp(line, "theme=", 6) == 0 ||
                strncmp(line, "font_scale=", 11) == 0 ||
                strncmp(line, "icon_size=", 10) == 0) {
                continue;
            }
            snprintf(lines[line_count], sizeof(lines[line_count]), "%s", line);
            line_count++;
        }
        fclose(file);
    }
    file = fopen(path, "w");
    if (!file) return;
    for (int i = 0; i < line_count; i++) fprintf(file, "%s\n", lines[i]);
    fprintf(file, "theme=%s\n", opts->theme);
    fprintf(file, "wallpaper=%s\n", opts->wallpaper);
    fprintf(file, "font_scale=%d\n", opts->font_scale);
    fprintf(file, "icon_size=64\n");
    fclose(file);
    chmod(path, 0644);
    chown(path, 0, 0);
}

struct account_line {
    char name[64];
    int uid;
    int gid;
    char home[256];
};

static int read_accounts(const char *path, struct account_line *accounts,
                         int max_accounts) {
    FILE *file = fopen(path, "r");
    if (!file) return 0;
    char line[512];
    int count = 0;
    while (count < max_accounts && fgets(line, sizeof(line), file)) {
        char copy[512];
        snprintf(copy, sizeof(copy), "%s", line);
        char *fields[7];
        int field_count = 0;
        char *save = copy;
        for (char *p = copy;; p++) {
            if (*p == ':' || *p == '\n' || *p == 0) {
                int last = *p == '\n' || *p == 0;
                *p = 0;
                if (field_count < 7) fields[field_count++] = save;
                if (last) break;
                save = p + 1;
            }
        }
        if (field_count >= 6) {
            snprintf(accounts[count].name, sizeof(accounts[count].name), "%s",
                     fields[0]);
            accounts[count].uid = atoi(fields[2]);
            accounts[count].gid = atoi(fields[3]);
            snprintf(accounts[count].home, sizeof(accounts[count].home), "%s",
                     fields[5]);
            count++;
        }
    }
    fclose(file);
    return count;
}

static void strip_live_account(void) {
    char path[1024];
    join_path(path, sizeof(path), target_root, "etc/passwd");
    char lines[128][640];
    int line_count = 0;
    int removed = 0;
    FILE *file = fopen(path, "r");
    if (file) {
        char line[640];
        while (line_count < 128 && fgets(line, sizeof(line), file)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!line[0]) continue;
            if (strncmp(line, "live:", 5) == 0) {
                removed = 1;
                continue;
            }
            snprintf(lines[line_count], sizeof(lines[line_count]), "%s", line);
            line_count++;
        }
        fclose(file);
    }
    if (removed) {
        file = fopen(path, "w");
        if (file) {
            for (int i = 0; i < line_count; i++) {
                fprintf(file, "%s\n", lines[i]);
            }
            fclose(file);
            chmod(path, 0644);
            chown(path, 0, 0);
        }
    }
    join_path(path, sizeof(path), target_root, "etc/group");
    char group_lines[128][512];
    int group_count = 0;
    removed = 0;
    file = fopen(path, "r");
    if (file) {
        char line[512];
        while (group_count < 128 && fgets(line, sizeof(line), file)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!line[0]) continue;
            if (strncmp(line, "live:", 5) == 0) {
                removed = 1;
                continue;
            }
            char *members = strrchr(line, ':');
            if (members && strstr(members, "live")) {
                char rebuilt[512];
                char member_copy[384];
                snprintf(member_copy, sizeof(member_copy), "%s", members + 1);
                size_t prefix_length = (size_t)(members - line) + 1;
                if (prefix_length >= sizeof(rebuilt)) prefix_length = sizeof(rebuilt) - 1;
                memcpy(rebuilt, line, prefix_length);
                rebuilt[prefix_length] = 0;
                char *save = NULL;
                char *member = strtok_r(member_copy, ",", &save);
                int first = 1;
                while (member) {
                    if (strcmp(member, "live") != 0) {
                        size_t used = strlen(rebuilt);
                        snprintf(rebuilt + used, sizeof(rebuilt) - used,
                                 "%s%s", first ? "" : ",", member);
                        first = 0;
                    } else {
                        removed = 1;
                    }
                    member = strtok_r(NULL, ",", &save);
                }
                snprintf(group_lines[group_count],
                         sizeof(group_lines[group_count]), "%s", rebuilt);
                group_count++;
                continue;
            }
            snprintf(group_lines[group_count], sizeof(group_lines[group_count]),
                     "%s", line);
            group_count++;
        }
        fclose(file);
    }
    if (removed) {
        file = fopen(path, "w");
        if (file) {
            for (int i = 0; i < group_count; i++) {
                fprintf(file, "%s\n", group_lines[i]);
            }
            fclose(file);
            chmod(path, 0644);
            chown(path, 0, 0);
        }
    }
    join_path(path, sizeof(path), target_root, "home/live");
    remove_tree(path);
}

static int configure_user(const struct options *opts, char *default_user,
                          size_t default_user_size) {
    char passwd_path[1024];
    char group_path[1024];
    char home_root[1024];
    join_path(passwd_path, sizeof(passwd_path), target_root, "etc/passwd");
    join_path(group_path, sizeof(group_path), target_root, "etc/group");
    join_path(home_root, sizeof(home_root), target_root, "home");
    ensure_directory(home_root, 0755);
    if (!opts->username[0]) {
        snprintf(default_user, default_user_size, "user");
        char home[1024];
        join_path(home, sizeof(home), target_root, "home/user");
        if (mkdir(home, 0755) == 0) chown(home, 1000, 1000);
        if (opts->gui_boot) {
            char desktop[1024];
            join_path(desktop, sizeof(desktop), home, "Desktop");
            if (mkdir(desktop, 0755) == 0) chown(desktop, 1000, 1000);
        }
        return 0;
    }
    snprintf(default_user, default_user_size, "%s", opts->username);
    struct account_line accounts[64];
    int account_count = read_accounts(passwd_path, accounts, 64);
    int uid = 0;
    int gid = 0;
    int max_uid = 999;
    for (int i = 0; i < account_count; i++) {
        if (strcmp(accounts[i].name, opts->username) == 0) {
            uid = accounts[i].uid;
            gid = accounts[i].gid;
        }
        if (accounts[i].uid >= 1000 && accounts[i].uid > max_uid) {
            max_uid = accounts[i].uid;
        }
    }
    int existed = uid != 0;
    if (!existed) {
        uid = max_uid + 1;
        gid = uid;
    }
    unsigned char salt[PASSWORD_SALT_SIZE];
    if (getrandom(salt, sizeof(salt), 0) != (ssize_t)sizeof(salt)) {
        fprintf(stderr, "jap-install: cannot read random salt: %s\n",
                strerror(errno));
        return -1;
    }
    char stored[192];
    if (password_hash(opts->password, salt, sizeof(salt),
                      PASSWORD_HASH_ITERATIONS, stored, sizeof(stored)) != 0) {
        fprintf(stderr, "jap-install: cannot hash password\n");
        return -1;
    }
    char lines[128][640];
    int line_count = 0;
    FILE *file = fopen(passwd_path, "r");
    if (file) {
        char line[640];
        while (line_count < 128 && fgets(line, sizeof(line), file)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!line[0]) continue;
            char name[64];
            size_t name_length = strcspn(line, ":");
            if (name_length >= sizeof(name)) name_length = sizeof(name) - 1;
            memcpy(name, line, name_length);
            name[name_length] = 0;
            if (strcmp(name, opts->username) == 0) continue;
            snprintf(lines[line_count], sizeof(lines[line_count]), "%s", line);
            line_count++;
        }
        fclose(file);
    }
    file = fopen(passwd_path, "w");
    if (!file) {
        fprintf(stderr, "jap-install: write %s: %s\n", passwd_path,
                strerror(errno));
        return -1;
    }
    for (int i = 0; i < line_count; i++) fprintf(file, "%s\n", lines[i]);
    fprintf(file, "%s:%s:%d:%d:%s:/home/%s:/bin/shell\n", opts->username, stored,
            uid, gid, opts->username, opts->username);
    fclose(file);
    chmod(passwd_path, 0644);
    chown(passwd_path, 0, 0);
    char group_lines[128][512];
    int group_count = 0;
    int have_user_group = 0;
    file = fopen(group_path, "r");
    if (file) {
        char line[512];
        while (group_count < 128 && fgets(line, sizeof(line), file)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!line[0]) continue;
            char name[64];
            size_t name_length = strcspn(line, ":");
            if (name_length >= sizeof(name)) name_length = sizeof(name) - 1;
            memcpy(name, line, name_length);
            name[name_length] = 0;
            if (strcmp(name, opts->username) == 0) {
                have_user_group = 1;
                snprintf(group_lines[group_count],
                         sizeof(group_lines[group_count]), "%s:x:%d:%s",
                         opts->username, gid, opts->username);
                group_count++;
                continue;
            }
            if (strcmp(name, "video") == 0 && opts->gui_boot) {
                char *members = strrchr(line, ':');
                int already = 0;
                if (members) {
                    char member_copy[384];
                    snprintf(member_copy, sizeof(member_copy), "%s", members + 1);
                    char *save = NULL;
                    char *member = strtok_r(member_copy, ",", &save);
                    while (member) {
                        if (strcmp(member, opts->username) == 0) already = 1;
                        member = strtok_r(NULL, ",", &save);
                    }
                }
                if (!already && members && members[1]) {
                    snprintf(group_lines[group_count],
                             sizeof(group_lines[group_count]), "%s,%s", line,
                             opts->username);
                } else if (!already) {
                    snprintf(group_lines[group_count],
                             sizeof(group_lines[group_count]), "%s%s", line,
                             opts->username);
                } else {
                    snprintf(group_lines[group_count],
                             sizeof(group_lines[group_count]), "%s", line);
                }
                group_count++;
                continue;
            }
            snprintf(group_lines[group_count], sizeof(group_lines[group_count]),
                     "%s", line);
            group_count++;
        }
        fclose(file);
    }
    file = fopen(group_path, "w");
    if (!file) return -1;
    for (int i = 0; i < group_count; i++) fprintf(file, "%s\n", group_lines[i]);
    if (!have_user_group) {
        fprintf(file, "%s:x:%d:%s\n", opts->username, gid, opts->username);
    }
    fclose(file);
    chmod(group_path, 0644);
    chown(group_path, 0, 0);
    char home_relative[128];
    char home[1024];
    snprintf(home_relative, sizeof(home_relative), "home/%s", opts->username);
    join_path(home, sizeof(home), target_root, home_relative);
    if (mkdir(home, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "jap-install: mkdir %s: %s\n", home, strerror(errno));
        return -1;
    }
    chmod(home, 0755);
    chown(home, (uid_t)uid, (gid_t)gid);
    if (opts->gui_boot) {
        char desktop[1024];
        join_path(desktop, sizeof(desktop), home, "Desktop");
        mkdir(desktop, 0755);
        chown(desktop, (uid_t)uid, (gid_t)gid);
    }
    printf("jap-install: %s user %s (uid=%d home=/home/%s)\n",
           existed ? "updated" : "created", opts->username, uid,
           opts->username);
    return 0;
}

static int find_cached_package(const char *directory, const char *name,
                               char *out, size_t out_size) {
    DIR *dir = opendir(directory);
    if (!dir) return 0;
    char prefix[80];
    snprintf(prefix, sizeof(prefix), "%s-", name);
    size_t prefix_length = strlen(prefix);
    struct dirent *entry;
    int found = 0;
    while ((entry = readdir(dir)) != NULL) {
        size_t length = strlen(entry->d_name);
        if (strncmp(entry->d_name, prefix, prefix_length) != 0) continue;
        if (length < 4 || strcmp(entry->d_name + length - 4, ".tar") != 0) {
            continue;
        }
        join_path(out, out_size, directory, entry->d_name);
        found = 1;
        break;
    }
    closedir(dir);
    return found;
}

static int copy_file_to(const char *source, const char *destination) {
    struct stat st;
    if (stat(source, &st) != 0) return -1;
    return copy_regular_file(source, destination, &st);
}

static int write_packages_file(const struct options *opts, int *installed,
                               int *cached, int *pending,
                               char *pending_list, size_t pending_list_size) {
    char path[1024];
    char cache_dir[1024];
    char installed_dir[1024];
    char share_dir[1024];
    join_path(path, sizeof(path), target_root, "etc/japos-packages.txt");
    join_path(cache_dir, sizeof(cache_dir), target_root, "var/lib/pkg/cache");
    join_path(installed_dir, sizeof(installed_dir), target_root,
              "var/lib/pkg/installed");
    join_path(share_dir, sizeof(share_dir), target_root, "usr/share/packages");
    char parent[1024];
    join_path(parent, sizeof(parent), target_root, "var");
    ensure_directory(parent, 0755);
    join_path(parent, sizeof(parent), target_root, "var/lib");
    ensure_directory(parent, 0755);
    join_path(parent, sizeof(parent), target_root, "var/lib/pkg");
    ensure_directory(parent, 0755);
    ensure_directory(cache_dir, 0755);
    ensure_directory(installed_dir, 0755);
    *installed = 0;
    *cached = 0;
    *pending = 0;
    pending_list[0] = 0;
    FILE *file = fopen(path, "w");
    if (!file) {
        fprintf(stderr, "jap-install: write %s: %s\n", path, strerror(errno));
        return -1;
    }
    fprintf(file, "# JapOS packages selected during installation\n");
    fprintf(file, "# Format: name state, where state is installed, cached or pending\n");
    fprintf(file, "# Pending and cached packages are installed on first boot\n");
    for (int i = 0; i < opts->package_count; i++) {
        const char *name = opts->packages[i];
        char db_path[1024];
        char db_relative[128];
        snprintf(db_relative, sizeof(db_relative), "%s.db", name);
        join_path(db_path, sizeof(db_path), installed_dir, db_relative);
        struct stat st;
        const char *state;
        if (stat(db_path, &st) == 0) {
            state = "installed";
            (*installed)++;
        } else {
            char tar_path[1024];
            if (find_cached_package(cache_dir, name, tar_path, sizeof(tar_path))) {
                state = "cached";
                (*cached)++;
            } else if (find_cached_package(share_dir, name, tar_path,
                                           sizeof(tar_path))) {
                char destination[1024];
                const char *base = strrchr(tar_path, '/');
                join_path(destination, sizeof(destination), cache_dir,
                          base ? base + 1 : tar_path);
                if (copy_file_to(tar_path, destination) == 0) {
                    state = "cached";
                    (*cached)++;
                } else {
                    state = "pending";
                    (*pending)++;
                }
            } else {
                state = "pending";
                (*pending)++;
            }
        }
        if (strcmp(state, "pending") == 0) {
            size_t used = strlen(pending_list);
            snprintf(pending_list + used, pending_list_size - used, "%s%s",
                     used ? " " : "", name);
        }
        fprintf(file, "%s %s\n", name, state);
    }
    fclose(file);
    chmod(path, 0644);
    chown(path, 0, 0);
    return 0;
}

static int write_first_boot_marker(const struct options *opts,
                                   const char *default_user, int pending) {
    char path[1024];
    join_path(path, sizeof(path), target_root, "etc/japos-first-boot");
    FILE *file = fopen(path, "w");
    if (!file) return -1;
    fprintf(file, "profile=%s\n", profile_name(opts->profile));
    fprintf(file, "default_user=%s\n", default_user);
    fprintf(file, "hostname=%s\n", opts->hostname);
    fprintf(file, "packages_file=/etc/japos-packages.txt\n");
    fprintf(file, "packages_pending=%d\n", pending);
    fclose(file);
    chmod(path, 0644);
    chown(path, 0, 0);
    return 0;
}

static void print_usage(FILE *out) {
    fprintf(out,
        "usage: jap-install [--device /dev/sda] [--target /mnt] [--switch] [--force]\n"
        "       jap-install --list-disks\n"
        "       jap-install --device /dev/sda --format ext2 [options] [--yes]\n"
        "       jap-install --device /dev/sda --partition 2 --dual-boot [options]\n"
        "       jap-install --device /dev/sda --dual-boot --format ext2 [options]\n"
        "\n"
        "With no new options jap-install keeps its original behavior: it mounts\n"
        "an existing ext2 disk on /mnt and copies the live system to it.\n"
        "Any new option prints an installation plan first and asks for explicit\n"
        "confirmation (type INSTALL) unless --yes is given. Nothing is formatted\n"
        "or erased without --format ext2 plus that confirmation.\n"
        "\n"
        "Disk options:\n"
        "  --device PATH       whole disk (/dev/sda) or partition (/dev/sda2)\n"
        "  --target PATH       mount point for the target root (default /mnt)\n"
        "  --partition N       install into existing partition N (1-16)\n"
        "  --dual-boot         preserve other partitions; with no --partition,\n"
        "                      create a new MBR partition in free space\n"
        "  --create-partition  same as --dual-boot without --partition\n"
        "  --partition-size N  size in MiB for a created partition (default: all\n"
        "                      free space, or the whole disk when formatting it)\n"
        "  --format ext2       erase the selected partition or disk and create a\n"
        "                      fresh ext2 filesystem (whole disk: new MBR with\n"
        "                      one Linux partition)\n"
        "  --list-disks        print disks, partitions and free space, then exit\n"
        "  --dry-run, --plan   print the installation plan and write nothing\n"
        "  --yes               skip the confirmation prompt (plan still prints)\n"
        "  --switch            switch root to the installed system when done\n"
        "  --force             reinstall even when running from an installed disk\n"
        "\n"
        "System options:\n"
        "  --profile NAME      minimal, desktop (default), developer or full\n"
        "  --packages LIST     comma-separated pkg packages to select\n"
        "  --username NAME     create or update this account on the target\n"
        "  --password PASS     password for --username (visible in the process\n"
        "                      list; prefer --password-file)\n"
        "  --password-file F   read the password from file F; the file is removed\n"
        "                      after it is read (the GUI uses a 0600 temp file)\n"
        "  --hostname NAME     default japos\n"
        "  --language NAME     lowercase code such as en or pt-br (default en)\n"
        "  --keyboard NAME     us, pt-br or abnt2 (default us)\n"
        "  --gui-boot yes|no   start the graphical desktop at boot\n"
        "  --theme NAME        dark or light (default dark)\n"
        "  --wallpaper NAME    wallpaper base name (default default)\n"
        "  --font-scale N      desktop font scale 1, 2 or 3 (default 1)\n"
        "  --autologin VALUE   none (default), yes for the default user, or a user name\n"
        "  --allow-new-users yes|no  default yes\n");
}

static int option_value(int argc, char **argv, int *index, const char *name,
                        const char **value) {
    const char *arg = argv[*index];
    size_t name_length = strlen(name);
    if (strcmp(arg, name) == 0) {
        if (*index + 1 >= argc) {
            fprintf(stderr, "jap-install: %s needs a value\n", name);
            return -1;
        }
        *value = argv[++(*index)];
        return 1;
    }
    if (strncmp(arg, name, name_length) == 0 && arg[name_length] == '=') {
        *value = arg + name_length + 1;
        return 1;
    }
    return 0;
}

static int add_package(struct options *opts, const char *name) {
    if (!valid_token(name, 63, 1, 0) || name[0] == '.' || name[0] == '-') {
        fprintf(stderr, "jap-install: invalid package name '%s'\n", name);
        return -1;
    }
    for (int i = 0; i < opts->package_count; i++) {
        if (strcmp(opts->packages[i], name) == 0) return 0;
    }
    if (opts->package_count >= MAX_PACKAGES) {
        fprintf(stderr, "jap-install: too many packages\n");
        return -1;
    }
    snprintf(opts->packages[opts->package_count],
             sizeof(opts->packages[opts->package_count]), "%s", name);
    opts->package_count++;
    return 0;
}

static int parse_packages(struct options *opts, const char *list) {
    opts->package_count = 0;
    opts->packages_set = 1;
    if (!list[0]) return 0;
    char copy[2048];
    snprintf(copy, sizeof(copy), "%s", list);
    char *save = NULL;
    char *token = strtok_r(copy, ",", &save);
    while (token) {
        while (*token == ' ') token++;
        char *end = token + strlen(token);
        while (end > token && end[-1] == ' ') *--end = 0;
        if (*token && add_package(opts, token) != 0) return -1;
        token = strtok_r(NULL, ",", &save);
    }
    return 0;
}

static void apply_profile_package_defaults(struct options *opts) {
    if (opts->packages_set) return;
    opts->package_count = 0;
    if (opts->profile == PROFILE_DEVELOPER) {
        add_package(opts, "lua-5.3");
        add_package(opts, "zepto");
    } else if (opts->profile == PROFILE_FULL) {
        for (size_t i = 0; i < sizeof(known_packages) / sizeof(known_packages[0]);
             i++) {
            add_package(opts, known_packages[i]);
        }
    }
}

static int read_password_file(struct options *opts) {
    FILE *file = fopen(opts->password_file, "r");
    if (!file) {
        fprintf(stderr, "jap-install: open password file %s: %s\n",
                opts->password_file, strerror(errno));
        return -1;
    }
    char buffer[256];
    if (!fgets(buffer, sizeof(buffer), file)) {
        fclose(file);
        fprintf(stderr, "jap-install: password file %s is empty\n",
                opts->password_file);
        return -1;
    }
    fclose(file);
    buffer[strcspn(buffer, "\r\n")] = 0;
    if (!buffer[0] || strlen(buffer) >= sizeof(opts->password)) {
        fprintf(stderr, "jap-install: invalid password in %s\n",
                opts->password_file);
        return -1;
    }
    snprintf(opts->password, sizeof(opts->password), "%s", buffer);
    opts->password_set = 1;
    if (!opts->dry_run) unlink(opts->password_file);
    return 0;
}

static int parse_options(int argc, char **argv, struct options *opts) {
    memset(opts, 0, sizeof(*opts));
    opts->target = "/mnt";
    opts->profile = PROFILE_DESKTOP;
    opts->gui_boot = -1;
    opts->font_scale = 1;
    opts->allow_new_users = 1;
    snprintf(opts->hostname, sizeof(opts->hostname), "japos");
    snprintf(opts->language, sizeof(opts->language), "en");
    snprintf(opts->keyboard, sizeof(opts->keyboard), "us");
    snprintf(opts->theme, sizeof(opts->theme), "dark");
    snprintf(opts->autologin, sizeof(opts->autologin), "none");
    snprintf(opts->wallpaper, sizeof(opts->wallpaper), "default");
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        const char *value = NULL;
        int matched;
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            opts->help = 1;
        } else if (strcmp(arg, "--switch") == 0) {
            opts->switch_now = 1;
        } else if (strcmp(arg, "--force") == 0) {
            opts->force = 1;
        } else if (strcmp(arg, "--yes") == 0) {
            opts->yes = 1;
            opts->new_options = 1;
        } else if (strcmp(arg, "--dry-run") == 0 || strcmp(arg, "--plan") == 0) {
            opts->dry_run = 1;
            opts->new_options = 1;
        } else if (strcmp(arg, "--list-disks") == 0) {
            opts->list_disks = 1;
            opts->new_options = 1;
        } else if (strcmp(arg, "--dual-boot") == 0 ||
                   strcmp(arg, "--create-partition") == 0) {
            opts->dual_boot = 1;
            opts->new_options = 1;
        } else if ((matched = option_value(argc, argv, &i, "--device", &value))) {
            if (matched < 0) return -1;
            opts->device = value;
        } else if ((matched = option_value(argc, argv, &i, "--target", &value))) {
            if (matched < 0) return -1;
            opts->target = value;
        } else if ((matched = option_value(argc, argv, &i, "--profile", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            opts->profile_set = 1;
            if (strcmp(value, "minimal") == 0) opts->profile = PROFILE_MINIMAL;
            else if (strcmp(value, "desktop") == 0) opts->profile = PROFILE_DESKTOP;
            else if (strcmp(value, "developer") == 0) opts->profile = PROFILE_DEVELOPER;
            else if (strcmp(value, "full") == 0) opts->profile = PROFILE_FULL;
            else {
                fprintf(stderr,
                        "jap-install: invalid profile '%s' (minimal, desktop, developer, full)\n",
                        value);
                return -1;
            }
        } else if ((matched = option_value(argc, argv, &i, "--packages", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            if (parse_packages(opts, value) != 0) return -1;
        } else if ((matched = option_value(argc, argv, &i, "--username", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            snprintf(opts->username, sizeof(opts->username), "%s", value);
        } else if ((matched = option_value(argc, argv, &i, "--password", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            if (strlen(value) >= sizeof(opts->password)) {
                fprintf(stderr, "jap-install: password is too long\n");
                return -1;
            }
            snprintf(opts->password, sizeof(opts->password), "%s", value);
            opts->password_set = 1;
            opts->password_from_argv = 1;
        } else if ((matched = option_value(argc, argv, &i, "--password-file",
                                           &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            opts->password_file = value;
        } else if ((matched = option_value(argc, argv, &i, "--hostname", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            snprintf(opts->hostname, sizeof(opts->hostname), "%s", value);
        } else if ((matched = option_value(argc, argv, &i, "--language", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            snprintf(opts->language, sizeof(opts->language), "%s", value);
        } else if ((matched = option_value(argc, argv, &i, "--keyboard", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            snprintf(opts->keyboard, sizeof(opts->keyboard), "%s", value);
        } else if ((matched = option_value(argc, argv, &i, "--gui-boot", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            if (parse_yes_no(value, &opts->gui_boot) != 0) {
                fprintf(stderr, "jap-install: --gui-boot needs yes or no\n");
                return -1;
            }
        } else if ((matched = option_value(argc, argv, &i, "--theme", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            snprintf(opts->theme, sizeof(opts->theme), "%s", value);
        } else if ((matched = option_value(argc, argv, &i, "--wallpaper", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            snprintf(opts->wallpaper, sizeof(opts->wallpaper), "%s", value);
        } else if ((matched = option_value(argc, argv, &i, "--font-scale", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            opts->font_scale = atoi(value);
        } else if ((matched = option_value(argc, argv, &i, "--format", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            if (strcmp(value, "ext2") != 0) {
                fprintf(stderr,
                        "jap-install: only --format ext2 is supported\n");
                return -1;
            }
            opts->format_ext2 = 1;
        } else if ((matched = option_value(argc, argv, &i, "--partition", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            opts->partition = atoi(value);
            if (opts->partition < 1 || opts->partition > 16) {
                fprintf(stderr, "jap-install: --partition needs 1-16\n");
                return -1;
            }
        } else if ((matched = option_value(argc, argv, &i, "--partition-size",
                                           &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            long long size = strtoll(value, NULL, 10);
            if (size < 32 || size > 1048576) {
                fprintf(stderr,
                        "jap-install: --partition-size needs MiB between 32 and 1048576\n");
                return -1;
            }
            opts->partition_size_mib = (unsigned long long)size;
        } else if ((matched = option_value(argc, argv, &i, "--autologin", &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            snprintf(opts->autologin, sizeof(opts->autologin), "%s", value);
        } else if ((matched = option_value(argc, argv, &i, "--allow-new-users",
                                           &value))) {
            if (matched < 0) return -1;
            opts->new_options = 1;
            if (parse_yes_no(value, &opts->allow_new_users) != 0) {
                fprintf(stderr,
                        "jap-install: --allow-new-users needs yes or no\n");
                return -1;
            }
        } else if (arg[0] != '-' && !opts->device) {
            opts->device = arg;
        } else {
            fprintf(stderr, "jap-install: unknown option '%s'\n", arg);
            print_usage(stderr);
            return -1;
        }
    }
    if (opts->help || opts->list_disks) return 0;
    if (!valid_hostname(opts->hostname)) {
        fprintf(stderr, "jap-install: invalid hostname '%s'\n", opts->hostname);
        return -1;
    }
    if (!valid_language(opts->language)) {
        fprintf(stderr,
                "jap-install: invalid language '%s' (lowercase code such as en or pt-br)\n",
                opts->language);
        return -1;
    }
    if (strcmp(opts->keyboard, "us") != 0 &&
        strcmp(opts->keyboard, "pt-br") != 0 &&
        strcmp(opts->keyboard, "abnt2") != 0) {
        fprintf(stderr,
                "jap-install: invalid keyboard layout '%s' (us, pt-br or abnt2)\n",
                opts->keyboard);
        return -1;
    }
    if (strcmp(opts->theme, "dark") != 0 &&
        strcmp(opts->theme, "light") != 0) {
        fprintf(stderr, "jap-install: invalid theme '%s' (dark or light)\n",
                opts->theme);
        return -1;
    }
    if (!valid_token(opts->wallpaper, 31, 0, 0)) {
        fprintf(stderr, "jap-install: invalid wallpaper name\n");
        return -1;
    }
    if (opts->font_scale < 1 || opts->font_scale > 3) {
        fprintf(stderr, "jap-install: --font-scale needs 1, 2 or 3\n");
        return -1;
    }
    if (strcmp(opts->autologin, "none") != 0 &&
        strcmp(opts->autologin, "yes") != 0 &&
        strcmp(opts->autologin, "no") != 0 &&
        !valid_username(opts->autologin)) {
        fprintf(stderr,
                "jap-install: invalid --autologin '%s' (none, yes or a user name)\n",
                opts->autologin);
        return -1;
    }
    if (strcmp(opts->autologin, "no") == 0) {
        snprintf(opts->autologin, sizeof(opts->autologin), "none");
    }
    if (opts->username[0] && !valid_username(opts->username)) {
        fprintf(stderr,
                "jap-install: invalid username '%s' (letters, numbers, _ or -, max 32, not root)\n",
                opts->username);
        return -1;
    }
    if (opts->password_file && opts->password_set) {
        fprintf(stderr,
                "jap-install: use only one of --password and --password-file\n");
        return -1;
    }
    if (opts->password_file && read_password_file(opts) != 0) return -1;
    if (opts->username[0] && !opts->password_set) {
        fprintf(stderr,
                "jap-install: --username needs --password or --password-file; passwordless accounts are not created\n");
        return -1;
    }
    if (!opts->username[0] && opts->password_set) {
        fprintf(stderr, "jap-install: a password needs --username\n");
        return -1;
    }
    if (opts->password_set && !opts->password[0]) {
        fprintf(stderr, "jap-install: password must not be empty\n");
        return -1;
    }
    if (opts->gui_boot < 0) {
        opts->gui_boot = opts->profile != PROFILE_MINIMAL;
    }
    apply_profile_package_defaults(opts);
    return 0;
}

static struct partition_info *find_partition(struct disk_info *disk, int number) {
    for (int i = 0; i < disk->partition_count; i++) {
        if (disk->partitions[i].number == number) return &disk->partitions[i];
    }
    return NULL;
}

static unsigned long long requested_create_size(const struct options *opts,
                                                unsigned long long available,
                                                int *too_big) {
    unsigned long long align = ALIGN_SECTORS * SECTOR_SIZE;
    *too_big = 0;
    if (!opts->partition_size_mib) return available;
    unsigned long long wanted = opts->partition_size_mib * 1024ULL * 1024ULL;
    if (wanted > available) {
        *too_big = 1;
        return available;
    }
    return wanted - wanted % align;
}

static int resolve_plan(const struct options *opts, struct plan *plan) {
    memset(plan, 0, sizeof(*plan));
    plan->format = opts->format_ext2;
    snprintf(plan->node_fs, sizeof(plan->node_fs), "unknown");
    char mounted_source[128] = "";
    int mounted = mount_source_for(target_root, mounted_source,
                                   sizeof(mounted_source));
    if (!opts->device) {
        if (opts->format_ext2 || opts->dual_boot || opts->partition) {
            fprintf(stderr,
                    "jap-install: --format, --dual-boot and --partition need an explicit --device; see --list-disks\n");
            return -1;
        }
        if (mounted) {
            plan->action = ACTION_MOUNTED;
            plan->already_mounted = 1;
            snprintf(plan->node, sizeof(plan->node), "%s", mounted_source);
            char disk_path[64];
            int number = 0;
            if (split_device(mounted_source, disk_path, sizeof(disk_path),
                             &number) == 0 &&
                read_disk(disk_path, &plan->disk) == 0) {
                plan->have_disk = 1;
                plan->partition_number = number;
                if (number > 0) {
                    struct partition_info *part =
                        find_partition(&plan->disk, number);
                    if (part) {
                        plan->node_offset = part->offset;
                        plan->node_size = part->size;
                        snprintf(plan->node_fs, sizeof(plan->node_fs), "%s",
                                 part->fs);
                    }
                } else {
                    plan->node_size = plan->disk.size;
                    snprintf(plan->node_fs, sizeof(plan->node_fs), "%s",
                             plan->disk.fs);
                }
            }
            return 0;
        }
        const char *candidates[] = { "/dev/sda", "/dev/hda", "/dev/sdb", "/dev/hdb" };
        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
            struct stat st;
            if (stat(candidates[i], &st) != 0) continue;
            struct disk_info disk;
            if (read_disk(candidates[i], &disk) != 0) continue;
            if (strcmp(disk.fs, "ext2") == 0) {
                plan->action = ACTION_WHOLE_DISK;
                plan->disk = disk;
                plan->have_disk = 1;
                snprintf(plan->node, sizeof(plan->node), "%s", candidates[i]);
                plan->node_size = disk.size;
                snprintf(plan->node_fs, sizeof(plan->node_fs), "ext2");
                return 0;
            }
        }
        if (opts->dry_run) {
            plan->action = ACTION_LEGACY_SEARCH;
            snprintf(plan->node, sizeof(plan->node), "%s",
                     "first ext2 disk found");
            return 0;
        }
        fprintf(stderr,
                "jap-install: no ext2 disk found; attach a disk or pass --device\n");
        return -1;
    }
    char disk_path[64];
    int device_partition = 0;
    if (split_device(opts->device, disk_path, sizeof(disk_path),
                     &device_partition) != 0) {
        fprintf(stderr,
                "jap-install: %s is not a known disk or partition device; see --list-disks\n",
                opts->device);
        return -1;
    }
    if (read_disk(disk_path, &plan->disk) != 0) {
        fprintf(stderr, "jap-install: cannot read %s: %s\n", disk_path,
                strerror(errno));
        return -1;
    }
    plan->have_disk = 1;
    int partition_number = opts->partition ? opts->partition : device_partition;
    if (opts->partition && device_partition &&
        opts->partition != device_partition) {
        fprintf(stderr,
                "jap-install: --device %s and --partition %d disagree\n",
                opts->device, opts->partition);
        return -1;
    }
    if (partition_number > 0) {
        plan->partition_number = partition_number;
        partition_node(disk_path, partition_number, plan->node,
                       sizeof(plan->node));
        struct partition_info *part =
            find_partition(&plan->disk, partition_number);
        if (part) {
            plan->action = ACTION_PARTITION;
            plan->node_offset = part->offset;
            plan->node_size = part->size;
            snprintf(plan->node_fs, sizeof(plan->node_fs), "%s", part->fs);
            if (!opts->format_ext2 && strcmp(part->fs, "ext2") != 0) {
                fprintf(stderr,
                        "jap-install: %s contains %s, not ext2; pass --format ext2 to erase it or choose another partition\n",
                        plan->node, part->fs);
                return -1;
            }
        } else if (opts->dual_boot && opts->format_ext2 &&
                   plan->disk.table == TABLE_MBR && partition_number <= 4 &&
                   plan->disk.free_size > 0) {
            int too_big = 0;
            plan->action = ACTION_CREATE_PARTITION;
            plan->create_offset = plan->disk.free_offset;
            plan->create_size = requested_create_size(
                opts, plan->disk.free_size, &too_big);
            if (too_big) {
                fprintf(stderr,
                        "jap-install: requested partition size exceeds the free space on %s\n",
                        disk_path);
                return -1;
            }
            plan->node_offset = plan->create_offset;
            plan->node_size = plan->create_size;
            snprintf(plan->node_fs, sizeof(plan->node_fs), "empty");
        } else {
            fprintf(stderr,
                    "jap-install: partition %d does not exist on %s; see --list-disks\n",
                    partition_number, disk_path);
            return -1;
        }
    } else if (opts->dual_boot) {
        if (!opts->format_ext2) {
            fprintf(stderr,
                    "jap-install: creating a partition for dual boot also formats it; pass --format ext2 to authorize that, or select an existing ext2 partition with --partition\n");
            return -1;
        }
        if (plan->disk.table == TABLE_GPT) {
            fprintf(stderr,
                    "jap-install: %s uses GPT; creating GPT partitions is not supported yet, select an existing partition with --partition N --dual-boot\n",
                    disk_path);
            return -1;
        }
        if (plan->disk.table == TABLE_MBR &&
            (plan->disk.free_size == 0 || plan->disk.free_slot == 0)) {
            fprintf(stderr,
                    "jap-install: no free MBR slot or free space on %s for dual boot; see --list-disks\n",
                    disk_path);
            return -1;
        }
        if (plan->disk.table != TABLE_MBR && plan->disk.table != TABLE_NONE) {
            fprintf(stderr,
                    "jap-install: cannot read the partition table of %s\n",
                    disk_path);
            return -1;
        }
        int too_big = 0;
        plan->action = ACTION_CREATE_PARTITION;
        plan->create_mbr = plan->disk.table == TABLE_NONE;
        plan->partition_number =
            plan->create_mbr ? 1 : plan->disk.free_slot;
        plan->create_offset = plan->disk.free_offset;
        plan->create_size =
            requested_create_size(opts, plan->disk.free_size, &too_big);
        if (too_big || plan->create_size == 0) {
            fprintf(stderr,
                    "jap-install: requested partition size exceeds the free space on %s\n",
                    disk_path);
            return -1;
        }
        partition_node(disk_path, plan->partition_number, plan->node,
                       sizeof(plan->node));
        plan->node_offset = plan->create_offset;
        plan->node_size = plan->create_size;
        snprintf(plan->node_fs, sizeof(plan->node_fs), "empty");
    } else if (opts->format_ext2) {
        unsigned long long align = ALIGN_SECTORS * SECTOR_SIZE;
        if (plan->disk.size <= align + 32ULL * 1024 * 1024) {
            fprintf(stderr, "jap-install: %s is too small to install JapOS\n",
                    disk_path);
            return -1;
        }
        int too_big = 0;
        unsigned long long available = plan->disk.size - align;
        available -= available % align;
        plan->action = ACTION_WHOLE_DISK_FORMAT;
        plan->create_mbr = 1;
        plan->partition_number = 1;
        plan->create_offset = align;
        plan->create_size = requested_create_size(opts, available, &too_big);
        if (too_big) {
            fprintf(stderr,
                    "jap-install: requested partition size exceeds %s\n",
                    disk_path);
            return -1;
        }
        partition_node(disk_path, 1, plan->node, sizeof(plan->node));
        plan->node_offset = plan->create_offset;
        plan->node_size = plan->create_size;
        snprintf(plan->node_fs, sizeof(plan->node_fs), "%s", plan->disk.fs);
    } else {
        plan->action = ACTION_WHOLE_DISK;
        snprintf(plan->node, sizeof(plan->node), "%s", disk_path);
        plan->node_size = plan->disk.size;
        snprintf(plan->node_fs, sizeof(plan->node_fs), "%s", plan->disk.fs);
        if (strcmp(plan->disk.fs, "ext2") != 0) {
            if (plan->disk.partition_count > 0) {
                fprintf(stderr,
                        "jap-install: %s is partitioned (%s table) and has no whole-disk ext2 filesystem; use --partition N --dual-boot for an existing partition, --dual-boot --format ext2 for free space, or --format ext2 to erase the whole disk\n",
                        disk_path, table_name(plan->disk.table));
            } else {
                fprintf(stderr,
                        "jap-install: %s contains %s, not ext2; pass --format ext2 to erase it and create an MBR partition\n",
                        disk_path, plan->disk.fs);
            }
            return -1;
        }
    }
    if (plan->node_size > 0 && plan->node_size < 32ULL * 1024 * 1024) {
        fprintf(stderr,
                "jap-install: target %s is smaller than 32 MiB and cannot hold JapOS\n",
                plan->node);
        return -1;
    }
    if (mounted) {
        if (strcmp(mounted_source, plan->node) != 0) {
            fprintf(stderr, "jap-install: %s is already mounted from %s\n",
                    target_root, mounted_source);
            return -1;
        }
        if (plan->format || plan->action == ACTION_CREATE_PARTITION ||
            plan->action == ACTION_WHOLE_DISK_FORMAT) {
            fprintf(stderr,
                    "jap-install: %s is mounted on %s; unmount it before formatting\n",
                    plan->node, target_root);
            return -1;
        }
        plan->already_mounted = 1;
    }
    return 0;
}

static void print_plan(const struct options *opts, const struct plan *plan) {
    char size_text[32];
    char node_size_text[32];
    format_size(plan->disk.size, size_text, sizeof(size_text));
    format_size(plan->node_size, node_size_text, sizeof(node_size_text));
    printf("jap-install: installation plan\n");
    printf("  target mount: %s\n", target_root);
    if (plan->have_disk) {
        printf("  disk: %s (%s, table %s, filesystem %s)\n", plan->disk.path,
               size_text, table_name(plan->disk.table), plan->disk.fs);
    }
    switch (plan->action) {
    case ACTION_MOUNTED:
        printf("  action: install into the filesystem already mounted on %s from %s\n",
               target_root, plan->node);
        break;
    case ACTION_WHOLE_DISK:
        printf("  action: install into the existing whole-disk ext2 filesystem on %s\n",
               plan->node);
        break;
    case ACTION_WHOLE_DISK_FORMAT:
        printf("  action: ERASE %s, write a new MBR with one Linux partition and format it ext2\n",
               plan->disk.path);
        break;
    case ACTION_PARTITION:
        printf("  action: install into existing partition %s, preserving all other partitions (dual boot)\n",
               plan->node);
        break;
    case ACTION_CREATE_PARTITION:
        if (plan->create_mbr) {
            printf("  action: write a new MBR on %s with partition %s in free space and format it ext2\n",
                   plan->disk.path, plan->node);
        } else {
            printf("  action: create partition %s in free space on %s (dual boot, other partitions preserved) and format it ext2\n",
                   plan->node, plan->disk.path);
        }
        break;
    case ACTION_LEGACY_SEARCH:
        printf("  action: install into the first existing ext2 disk found\n");
        break;
    }
    if (plan->node_size > 0) {
        printf("  install device: %s (%s, current filesystem %s)\n", plan->node,
               node_size_text, plan->node_fs);
    } else {
        printf("  install device: %s\n", plan->node);
    }
    if (plan->format) {
        printf("  format: ext2, ERASES everything currently on %s\n", plan->node);
    } else {
        printf("  format: none, existing files with the same names are overwritten and other files are kept\n");
    }
    if (plan->have_disk && plan->disk.partition_count > 0 &&
        plan->action != ACTION_WHOLE_DISK_FORMAT) {
        for (int i = 0; i < plan->disk.partition_count; i++) {
            const struct partition_info *part = &plan->disk.partitions[i];
            char part_size[32];
            char part_node[80];
            format_size(part->size, part_size, sizeof(part_size));
            partition_node(plan->disk.path, part->number, part_node,
                           sizeof(part_node));
            printf("  partition %s: %s, %s, filesystem %s%s\n", part_node,
                   part_size, part->type_name, part->fs,
                   part->number == plan->partition_number ? " (selected)" : " (preserved)");
        }
    }
    if (plan->action == ACTION_WHOLE_DISK_FORMAT &&
        plan->disk.partition_count > 0) {
        printf("  warning: all %d existing partitions on %s will be erased\n",
               plan->disk.partition_count, plan->disk.path);
    }
    printf("  profile: %s\n", profile_name(opts->profile));
    if (opts->package_count == 0) {
        printf("  packages: none\n");
    } else {
        printf("  packages:");
        for (int i = 0; i < opts->package_count; i++) {
            char db_path[256];
            char tar_path[1024];
            struct stat st;
            snprintf(db_path, sizeof(db_path), "/var/lib/pkg/installed/%s.db",
                     opts->packages[i]);
            const char *state = "pending first-boot install";
            if (stat(db_path, &st) == 0) state = "installed";
            else if (find_cached_package("/var/lib/pkg/cache", opts->packages[i],
                                         tar_path, sizeof(tar_path)) ||
                     find_cached_package("/usr/share/packages",
                                         opts->packages[i], tar_path,
                                         sizeof(tar_path))) {
                state = "cached";
            }
            printf(" %s (%s)", opts->packages[i], state);
        }
        printf("\n");
    }
    if (opts->username[0]) {
        printf("  user: create or update %s with a salted password hash, home /home/%s\n",
               opts->username, opts->username);
    } else {
        printf("  user: keep the default user account\n");
    }
    printf("  hostname: %s, language: %s, keyboard: %s\n", opts->hostname,
           opts->language, opts->keyboard);
    printf("  gui boot: %s, theme: %s, wallpaper: %s, font scale: %d\n",
           yes_no(opts->gui_boot), opts->theme, opts->wallpaper,
           opts->font_scale);
    printf("  config: %s/etc/japos.conf, packages in %s/etc/japos-packages.txt\n",
           target_root, target_root);
    if (opts->password_from_argv) {
        printf("  warning: --password is visible in the process list; prefer --password-file\n");
    }
    if (geteuid() != 0) {
        printf("  warning: not running as root; the real installation will refuse to run\n");
    }
    fflush(stdout);
}

static int confirm_plan(const struct options *opts) {
    if (opts->yes || opts->dry_run || !opts->new_options) return 0;
    printf("Type INSTALL to continue, anything else aborts: ");
    fflush(stdout);
    char line[64];
    if (!fgets(line, sizeof(line), stdin)) {
        fprintf(stderr, "jap-install: aborted, nothing was written\n");
        return -1;
    }
    line[strcspn(line, "\r\n")] = 0;
    if (strcmp(line, "INSTALL") != 0) {
        fprintf(stderr, "jap-install: aborted, nothing was written\n");
        return -1;
    }
    return 0;
}

static int format_node(const struct plan *plan) {
    const char *path = plan->node;
    unsigned long long base_offset = 0;
    unsigned long long size = plan->node_size;
    if (plan->have_disk && plan->partition_number > 0 && size > 0) {
        path = plan->disk.path;
        base_offset = plan->node_offset;
    }
    int fd = open(path, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "jap-install: open %s for formatting: %s\n", path,
                strerror(errno));
        return -1;
    }
    if (size == 0) {
        off_t end = lseek(fd, 0, SEEK_END);
        if (end <= 0) {
            fprintf(stderr, "jap-install: cannot determine the size of %s\n",
                    path);
            close(fd);
            return -1;
        }
        size = (unsigned long long)end;
    }
    char size_text[32];
    format_size(size, size_text, sizeof(size_text));
    printf("jap-install: formatting %s as ext2 (%s)\n", plan->node, size_text);
    fflush(stdout);
    int result = mkfs_ext2(fd, base_offset, size);
    close(fd);
    return result;
}

int main(int argc, char **argv) {
    struct options opts;
    if (parse_options(argc, argv, &opts) != 0) return 1;
    if (opts.help) {
        print_usage(stdout);
        return 0;
    }
    if (opts.list_disks) {
        print_disk_list();
        return 0;
    }
    target_root = opts.target;
    if (!opts.dry_run && geteuid() != 0) {
        fprintf(stderr, "jap-install: must be run as root\n");
        return 1;
    }
    if (strcmp(target_root, "/") == 0) {
        fprintf(stderr, "jap-install: target cannot be /\n");
        return 1;
    }
    char root_source[128] = "";
    mount_source_for("/", root_source, sizeof(root_source));
    struct stat marker_stat;
    if (!opts.force && !opts.dry_run &&
        stat("/etc/japos-installed", &marker_stat) == 0 && root_source[0] &&
        strcmp(root_source, "initrd") != 0) {
        fprintf(stderr,
                "jap-install: JapOS is already running from %s; use --force to reinstall\n",
                root_source);
        return 1;
    }
    struct stat target_stat;
    if (stat(target_root, &target_stat) != 0) {
        if (opts.dry_run) {
            printf("jap-install: target %s would be created\n", target_root);
        } else if (mkdir(target_root, 0755) != 0) {
            fprintf(stderr, "jap-install: mkdir %s: %s\n", target_root,
                    strerror(errno));
            return 1;
        }
    } else if (!S_ISDIR(target_stat.st_mode)) {
        fprintf(stderr, "jap-install: %s is not a directory\n", target_root);
        return 1;
    }
    struct plan plan;
    if (resolve_plan(&opts, &plan) != 0) return 1;
    if (opts.new_options || opts.dry_run) print_plan(&opts, &plan);
    if (opts.dry_run) {
        printf("jap-install: dry run, nothing was written\n");
        return 0;
    }
    if (confirm_plan(&opts) != 0) return 1;
    if (plan.action == ACTION_CREATE_PARTITION ||
        plan.action == ACTION_WHOLE_DISK_FORMAT) {
        printf("jap-install: creating partition %s on %s\n", plan.node,
               plan.disk.path);
        fflush(stdout);
        int result;
        if (plan.create_mbr) {
            result = write_new_mbr(plan.disk.path, plan.create_offset,
                                   plan.create_size);
        } else {
            result = write_mbr_partition(plan.disk.path, plan.partition_number,
                                         plan.create_offset, plan.create_size);
        }
        if (result != 0) return 1;
    }
    if (plan.format) {
        if (format_node(&plan) != 0) return 1;
    }
    if (!plan.already_mounted) {
        if (mount(plan.node, target_root, "ext2", 0, NULL) != 0) {
            fprintf(stderr, "jap-install: mount %s on %s: %s\n", plan.node,
                    target_root, strerror(errno));
            return 1;
        }
    }
    printf("jap-install: installing JapOS 1.5 from initrd tar root to %s (%s)\n",
           target_root, plan.node);
    fflush(stdout);
    struct stat root_stat;
    if (stat("/", &root_stat) != 0) return 1;
    if (copy_directory("/", target_root, &root_stat, 0) != 0) {
        fprintf(stderr, "jap-install: installation copy failed\n");
        return 1;
    }
    if (opts.profile == PROFILE_MINIMAL) prune_minimal();
    char path[1024];
    join_path(path, sizeof(path), target_root, "proc");
    ensure_directory(path, 0755);
    join_path(path, sizeof(path), target_root, "dev");
    ensure_directory(path, 0755);
    join_path(path, sizeof(path), target_root, "tmp");
    ensure_directory(path, 01777);
    join_path(path, sizeof(path), target_root, "mnt");
    ensure_directory(path, 0755);
    join_path(path, sizeof(path), target_root, "var/lib/pkg/staging");
    ensure_directory(path, 0755);
    strip_live_account();
    char default_user[64];
    if (configure_user(&opts, default_user, sizeof(default_user)) != 0) return 1;
    if (write_system_config(&opts, default_user) != 0) return 1;
    if (update_hosts(opts.hostname) != 0) {
        fprintf(stderr, "jap-install: cannot write %s/etc/hosts\n", target_root);
        return 1;
    }
    if (opts.profile != PROFILE_MINIMAL) update_ui_conf(&opts);
    int installed_packages = 0;
    int cached_packages = 0;
    int pending_packages = 0;
    char pending_list[1024];
    if (write_packages_file(&opts, &installed_packages, &cached_packages,
                            &pending_packages, pending_list,
                            sizeof(pending_list)) != 0) {
        return 1;
    }
    if (verify_install(opts.profile) != 0) return 1;
    if (write_install_marker(plan.node, &opts, default_user) != 0) {
        fprintf(stderr, "jap-install: cannot write install marker\n");
        return 1;
    }
    if (write_first_boot_marker(&opts, default_user, pending_packages) != 0) {
        fprintf(stderr, "jap-install: cannot write first boot marker\n");
        return 1;
    }
    char installed_rc[1024];
    join_path(installed_rc, sizeof(installed_rc), target_root, "etc/rc");
    if (write_rc_file(installed_rc, plan.node) != 0) return 1;
    if (write_rc_file("/etc/rc", plan.node) != 0) return 1;
    sync();
    printf("jap-install: profile %s, gui boot %s, hostname %s, default user %s\n",
           profile_name(opts.profile), yes_no(opts.gui_boot), opts.hostname,
           default_user);
    if (opts.profile == PROFILE_MINIMAL) {
        printf("jap-install: minimal profile removed %lld graphical and toolchain entries\n",
               pruned_entries);
    }
    printf("jap-install: packages: %d installed, %d cached, %d pending first-boot install\n",
           installed_packages, cached_packages, pending_packages);
    if (pending_packages > 0) {
        printf("jap-install: pending packages need network on first boot: %s\n",
               pending_list);
    }
    printf("jap-install: copied %lld files, %lld directories, %lld bytes to %s (%lld runtime entries skipped)\n",
           copied_files, copied_dirs, copied_bytes, target_root, skipped_entries);
    printf("jap-install: edited %s and /etc/rc for switch-root %s %s\n",
           installed_rc, plan.node, target_root);
    printf("jap-install: reboot with the JapOS ISO and choose JapOS to boot %s; network will be configured by udhcp in rc\n",
           plan.node);
    fflush(stdout);
    if (opts.switch_now) {
        printf("jap-install: switching root now\n");
        fflush(stdout);
        char *switch_argv[] = { "switch-root", plan.node, (char *)target_root,
                                "/bin/init", NULL };
        execve("/bin/switch-root", switch_argv, environ);
        fprintf(stderr, "jap-install: exec switch-root: %s\n", strerror(errno));
        return 1;
    }
    return copy_errors ? 1 : 0;
}
