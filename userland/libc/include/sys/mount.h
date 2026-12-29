#ifndef SYS_MOUNT_H
#define SYS_MOUNT_H
int mount(const char *source, const char *target, const char *type, unsigned long flags, const void *data);
int umount(const char *target);
int umount2(const char *target, int flags);
int pivot_root(const char *new_root, const char *put_old);
#endif
