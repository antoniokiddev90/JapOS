#ifndef SYS_MOUNT_H
#define SYS_MOUNT_H
#include <sys/types.h>
#define MNT_LOCAL 0x1000
#define MNT_RDONLY 0x1
struct statfs {
    unsigned int f_type;
    unsigned int f_bsize;
    unsigned long f_blocks;
    unsigned long f_bfree;
    unsigned long f_bavail;
    unsigned long f_files;
    unsigned long f_ffree;
    struct {
        int val[2];
    } f_fsid;
    unsigned int f_namelen;
    unsigned int f_frsize;
    unsigned int f_flags;
    char f_fstypename[16];
    char f_mntonname[512];
    char f_mntfromname[512];
};
int mount(const char *source, const char *target, const char *type, unsigned long flags, const void *data);
int umount(const char *target);
int umount2(const char *target, int flags);
int pivot_root(const char *new_root, const char *put_old);
int statfs(const char *path, struct statfs *buf);
int fstatfs(int fd, struct statfs *buf);
#endif
