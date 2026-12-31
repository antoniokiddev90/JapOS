#ifndef JAPOS_KERNEL_H
#define JAPOS_KERNEL_H
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdbool.h>
#include "jmod.h"

#define PAGE_SIZE 4096ULL
#define PAGE_MASK (~(PAGE_SIZE - 1))
#define USER_BASE 0x8000000000ULL
#define USER_MMAP_BASE 0x8004000000ULL
#define USER_STACK_TOP 0x8008000000ULL
#define USER_STACK_LIMIT 0x8007F00000ULL
#define USER_SIGTRAMP 0x8009000000ULL
#define MAX_FDS 64
#define MAX_GROUPS 16
#define VIDEO_GID 44
#define MAX_TASKS 256
#define MAX_CPUS 16
#define SIG_COUNT 32
#define SIGINT 2
#define SIGQUIT 3
#define SIGILL 4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGFPE 8
#define SIGKILL 9
#define SIGSEGV 11
#define SIGPIPE 13
#define SIGALRM 14
#define SIGTERM 15
#define SIGCHLD 17
#define SIGCONT 18
#define SIGSTOP 19
#define EPERM 1
#define ENOENT 2
#define ESRCH 3
#define EINTR 4
#define EIO 5
#define ENXIO 6
#define ENOEXEC 8
#define EBADF 9
#define ECHILD 10
#define EAGAIN 11
#define ENOMEM 12
#define EACCES 13
#define EFAULT 14
#define EBUSY 16
#define EEXIST 17
#define EXDEV 18
#define ENODEV 19
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define ENFILE 23
#define EMFILE 24
#define EFBIG 27
#define ENOSPC 28
#define ESPIPE 29
#define EROFS 30
#define ENAMETOOLONG 36
#define ENOSYS 38
#define ENOTEMPTY 39
#define ELOOP 40
#define EPIPE 32
#define ENOTSOCK 88
#define EDESTADDRREQ 89
#define EMSGSIZE 90
#define EPROTOTYPE 91
#define ENOPROTOOPT 92
#define EPROTONOSUPPORT 93
#define EOPNOTSUPP 95
#define EAFNOSUPPORT 97
#define EADDRINUSE 98
#define EADDRNOTAVAIL 99
#define ENETDOWN 100
#define ENETUNREACH 101
#define ECONNABORTED 103
#define ECONNRESET 104
#define ENOBUFS 105
#define EISCONN 106
#define ENOTCONN 107
#define ETIMEDOUT 110
#define ECONNREFUSED 111
#define EHOSTUNREACH 113
#define EALREADY 114
#define EINPROGRESS 115
#define S_IFMT 0170000
#define S_IFREG 0100000
#define S_IFDIR 0040000
#define S_IFCHR 0020000
#define S_IFBLK 0060000
#define S_IFIFO 0010000
#define S_IFLNK 0120000
#define S_IFSOCK 0140000
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISCHR(m) (((m) & S_IFMT) == S_IFCHR)
#define S_ISBLK(m) (((m) & S_IFMT) == S_IFBLK)
#define S_ISFIFO(m) (((m) & S_IFMT) == S_IFIFO)
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)
#define S_ISSOCK(m) (((m) & S_IFMT) == S_IFSOCK)
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_APPEND 02000
#define O_NONBLOCK 04000
#define O_DIRECTORY 0200000
#define O_CLOEXEC 02000000
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define AT_FDCWD (-100)

typedef struct regs {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t int_no, err_code;
    uint64_t rip, cs, rflags, user_rsp, ss;
} regs_t;

struct stat {
    uint64_t st_dev;
    uint64_t st_ino;
    uint32_t st_mode;
    uint32_t st_nlink;
    uint32_t st_uid;
    uint32_t st_gid;
    uint64_t st_size;
    int64_t st_atime;
    int64_t st_mtime;
    int64_t st_ctime;
    uint64_t st_blksize;
    uint64_t st_blocks;
};

struct dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    uint16_t d_reclen;
    uint8_t d_type;
    char d_name[256];
};

struct timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

struct utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
};

struct termios {
    uint32_t c_iflag;
    uint32_t c_oflag;
    uint32_t c_cflag;
    uint32_t c_lflag;
    uint8_t c_cc[32];
};
#define TCGETS 0x5401
#define TCSETS 0x5402
#define TIOCGWINSZ 0x5413
#define TIOCSPGRP 0x5410
#define TIOCGPGRP 0x540F
#define ICANON 0x0002
#define ECHO 0x0008
#define ISIG 0x0001

struct winsize {
    uint16_t ws_row;
    uint16_t ws_col;
    uint16_t ws_xpixel;
    uint16_t ws_ypixel;
};

#define FBIOGET_INFO 0x4600
#define FBIO_BLIT 0x4601
#define FBIO_SET_GRAPHICS 0x4602
struct fb_info {
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t bpp;
};
struct fb_blit {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t src_pitch;
    const void *pixels;
};

#define GPU_IOC_GET_INFO 0x4700
#define GPU_IOC_GET_SCANOUT 0x4701
#define GPU_IOC_SET_MASTER 0x4702
#define GPU_IOC_DROP_MASTER 0x4703
#define GPU_IOC_CREATE_BUFFER 0x4704
#define GPU_IOC_DESTROY_BUFFER 0x4705
#define GPU_IOC_WRITE_BUFFER 0x4706
#define GPU_IOC_READ_BUFFER 0x4707
#define GPU_IOC_SET_SCANOUT 0x4708
#define GPU_IOC_PAGE_FLIP 0x4709
#define GPU_IOC_WAIT_FENCE 0x470a
#define GPU_IOC_SET_CURSOR 0x470b
#define GPU_IOC_MOVE_CURSOR 0x470c
#define GPU_FEATURE_SCANOUT 0x00000001U
#define GPU_FEATURE_PAGE_FLIP 0x00000002U
#define GPU_FEATURE_HARDWARE_CURSOR 0x00000004U
#define GPU_FEATURE_DUMB_BUFFER 0x00000008U
#define GPU_FEATURE_BUFFER_WRITE 0x00000010U
#define GPU_FEATURE_BUFFER_READ 0x00000020U
#define GPU_FEATURE_FENCE 0x00000040U
#define GPU_FORMAT_XRGB8888 1U
#define GPU_FORMAT_ARGB8888 2U
#define GPU_BUFFER_SCANOUT 0x00000001U
#define GPU_BUFFER_CURSOR 0x00000002U
#define GPU_PAGE_FLIP_WAIT 0x00000001U
struct gpu_info {
    uint32_t version_major;
    uint32_t version_minor;
    uint32_t present;
    uint32_t scanout_count;
    uint32_t preferred_width;
    uint32_t preferred_height;
    uint32_t max_width;
    uint32_t max_height;
    uint32_t features;
    uint32_t cursor_width;
    uint32_t cursor_height;
    uint32_t reserved;
    char name[32];
};
struct gpu_scanout {
    uint32_t scanout_id;
    uint32_t enabled;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t current_handle;
    uint32_t reserved;
};
struct gpu_create_buffer {
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t flags;
    uint32_t handle;
    uint32_t pitch;
    uint64_t size;
};
struct gpu_destroy_buffer {
    uint32_t handle;
    uint32_t reserved;
};
struct gpu_buffer_io {
    uint32_t handle;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t reserved;
    void *pixels;
};
struct gpu_set_scanout {
    uint32_t scanout_id;
    uint32_t handle;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
};
struct gpu_page_flip {
    uint32_t scanout_id;
    uint32_t handle;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t flags;
    uint32_t reserved;
    uint64_t fence;
};
struct gpu_wait_fence {
    uint64_t fence;
    uint32_t timeout_ms;
    uint32_t reserved;
};
struct gpu_set_cursor {
    uint32_t scanout_id;
    uint32_t handle;
    int32_t x;
    int32_t y;
    uint32_t hot_x;
    uint32_t hot_y;
    uint32_t enabled;
    uint32_t reserved;
};
struct gpu_move_cursor {
    uint32_t scanout_id;
    int32_t x;
    int32_t y;
    uint32_t reserved;
};

struct sigaction {
    uint64_t sa_handler;
    uint64_t sa_mask;
    uint64_t sa_flags;
    uint64_t sa_restorer;
};

void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
size_t strnlen(const char *s, size_t max);
char *strcpy(char *dst, const char *src);
char *strncpy(char *dst, const char *src, size_t n);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strcat(char *dst, const char *src);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
int atoi(const char *s);
long strtol(const char *s, char **end, int base);
void qsort(void *base, size_t count, size_t size, int (*cmp)(const void *, const void *));

static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void outb(uint16_t port, uint8_t v) {
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
static inline uint16_t inw(uint16_t port) {
    uint16_t v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void outw(uint16_t port, uint16_t v) {
    __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port));
}
static inline uint32_t inl(uint16_t port) {
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void outl(uint16_t port, uint32_t v) {
    __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(port));
}
static inline void cli(void) { __asm__ volatile("cli"); }
static inline void sti(void) { __asm__ volatile("sti"); }
static inline uint64_t read_cr2(void) {
    uint64_t v;
    __asm__ volatile("mov %%cr2, %0" : "=r"(v));
    return v;
}
static inline uint64_t read_cr3(void) {
    uint64_t v;
    __asm__ volatile("mov %%cr3, %0" : "=r"(v));
    return v;
}
static inline void write_cr3(uint64_t v) {
    __asm__ volatile("mov %0, %%cr3" : : "r"(v) : "memory");
}
static inline void invlpg(uint64_t addr) {
    __asm__ volatile("invlpg (%0)" : : "r"(addr) : "memory");
}
static inline uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

extern const uint8_t font8x16[256][16];
void serial_init(void);
void serial_putc(char c);
void serial_write(const char *s, size_t n);
int serial_rx_ready(void);
int serial_getc(void);
void console_init(uint64_t fb_addr, uint32_t pitch, uint32_t width, uint32_t height, uint8_t bpp);
void console_putc(char c);
void console_write(const char *s, size_t n);
int console_cols(void);
int console_rows(void);
void console_input_byte(uint8_t c);
int console_read(char *buf, size_t n, int nonblock);
int console_input_ready(void);
void console_set_raw(int raw);
void console_set_echo(int echo);
int console_is_raw(void);
int console_echo_enabled(void);
int console_fb_info(struct fb_info *info);
uint64_t console_fb_size(void);
int console_fb_blit(const struct fb_blit *blit);
int console_fb_set_graphics(int enabled);
int console_fb_graphics(void);
int console_fb_read(uint64_t offset, void *buf, size_t len);
int console_fb_write(uint64_t offset, const void *buf, size_t len);
extern volatile int console_fg_pid;
int kprintf(const char *fmt, ...);
int kvprintf(const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t size, const char *fmt, ...);
void panic(const char *msg) __attribute__((noreturn));

void gdt_init(void);
void gdt_init_cpu(int cpu_id);
void tss_set_rsp0(uint64_t rsp);
void idt_init(void);
void idt_load_cpu(void);
void pic_init(void);
void pic_eoi(uint8_t irq);
void pic_unmask(uint8_t irq);
void pic_mask(uint8_t irq);
void pit_init(uint32_t hz);
void i8042_init(void);
void i8042_poll(void);
void i8042_restore_keyboard(void);
int keyboard_module_owned(void);
void keyboard_irq(void);
void keyboard_handle_byte(uint8_t scancode);
struct mouse_event {
    int32_t x;
    int32_t y;
    int32_t dx;
    int32_t dy;
    uint32_t buttons;
    int32_t wheel;
    uint64_t time_ms;
};
void mouse_configure(int is_present, int has_wheel);
void mouse_irq(void);
void mouse_handle_byte(uint8_t byte);
int mouse_read(void *buf, size_t len, int nonblock);
int mouse_poll_ready(void);
int mouse_present(void);
struct file;
struct address_space;
int ipc_create_service(const char *name, int flags, struct file **out);
int ipc_connect_service(const char *name, int flags, struct file **out);
int ipc_accept_connection(struct file *listen_file, int flags, struct file **out);
int ipc_create_pair(int flags, struct file **first, struct file **second);
int ipc_send_message(struct file *f, const void *buf, size_t len, int flags);
int ipc_send_message_fd(struct file *f, const void *buf, size_t len, int flags,
                        struct file *passed);
int ipc_recv_message(struct file *f, void *buf, size_t len, int flags, int *sender_pid);
int ipc_recv_message_fd(struct file *f, void *buf, size_t len, int flags, int *sender_pid,
                        struct file **passed_out, int want_fd);
int ipc_is_endpoint(struct file *f);
#define MFD_CLOEXEC 1
#define MEMFD_MAX_SIZE (32ULL * 1024ULL * 1024ULL)
int memfd_create_file(const char *name, int flags, struct file **out);
int memfd_is_file(struct file *f);
int memfd_validate_mmap(struct file *f, uint64_t len, int prot, int flags, uint64_t offset);
int memfd_map(struct file *f, struct address_space *as, uint64_t base, uint64_t len,
              int prot, int flags, uint64_t offset);
void ipc_format_proc(char *buf, size_t size);
void serial_irq(void);
void interrupt_dispatch(regs_t *regs);
extern volatile uint64_t tick_count;
uint64_t uptime_ms(void);
void cpu_halt(void);

struct multiboot_info {
    uint32_t magic;
    uint64_t info_addr;
    uint64_t fb_addr;
    uint32_t fb_pitch;
    uint32_t fb_width;
    uint32_t fb_height;
    uint8_t fb_bpp;
    uint64_t initrd_start;
    uint64_t initrd_end;
    char cmdline[256];
    uint64_t mem_total_kb;
    uint64_t rsdp_addr;
};
extern struct multiboot_info boot_info;
void multiboot_parse(uint32_t magic, uint64_t info_addr);

void pmm_init(void);
uint64_t pmm_alloc_page(void);
uint64_t pmm_alloc_contiguous(size_t pages);
void pmm_free_page(uint64_t phys);
void pmm_ref_page(uint64_t phys);
uint16_t pmm_page_refcount(uint64_t phys);
uint64_t pmm_total_pages(void);
uint64_t pmm_free_pages(void);
uint64_t pmm_used_pages(void);

#define VMM_PRESENT 0x001ULL
#define VMM_WRITE 0x002ULL
#define VMM_USER 0x004ULL
#define VMM_WANT_WRITE 0x100ULL
#define VMM_COW 0x200ULL
#define VMM_SHARED 0x400ULL
#define VMM_NOEXEC 0x800ULL
#define VMM_NX 0x8000000000000000ULL
struct address_space {
    uint64_t pml4_phys;
    uint64_t brk_start;
    uint64_t brk;
    uint64_t mmap_next;
    int refcount;
};
extern struct address_space kernel_as;
void vmm_init(void);
struct address_space *vmm_create_address_space(void);
struct address_space *vmm_clone_address_space(struct address_space *src);
void vmm_destroy_address_space(struct address_space *as);
int vmm_map(struct address_space *as, uint64_t virt, uint64_t phys, uint64_t flags);
int vmm_unmap(struct address_space *as, uint64_t virt);
int vmm_unmap_no_free(struct address_space *as, uint64_t virt);
uint64_t vmm_translate(struct address_space *as, uint64_t virt);
uint64_t vmm_get_pte(struct address_space *as, uint64_t virt);
int vmm_set_flags(struct address_space *as, uint64_t virt, uint64_t flags);
int vmm_handle_cow(struct address_space *as, uint64_t virt);
void vmm_switch(struct address_space *as);
int vmm_map_mmio(uint64_t phys);

void heap_init(void);
void *kmalloc(size_t size);
void *kcalloc(size_t count, size_t size);
void *krealloc(void *ptr, size_t size);
void kfree(void *ptr);
void *kmalloc_aligned(size_t size, size_t align);
uint64_t heap_used_bytes(void);
uint64_t heap_total_bytes(void);

struct inode;
struct file;
struct blkdev {
    char name[16];
    uint64_t sectors;
    uint32_t sector_size;
    int (*read_sectors)(struct blkdev *dev, uint64_t lba, uint32_t count, void *buf);
    int (*write_sectors)(struct blkdev *dev, uint64_t lba, uint32_t count, const void *buf);
    int (*flush)(struct blkdev *dev);
    void *private;
    struct blkdev *next;
};
void blkdev_register(struct blkdev *dev);
void blkdev_unregister(struct blkdev *dev);
struct blkdev *blkdev_find(const char *name);
struct blkdev *blkdev_first(void);
int blkdev_partition(struct blkdev *dev, int number, uint64_t *offset, uint64_t *size);
int blkdev_resolve(const char *name, struct blkdev **dev, uint64_t *offset, uint64_t *size);
int blkdev_read(struct blkdev *dev, uint64_t offset, void *buf, size_t len);
int blkdev_write(struct blkdev *dev, uint64_t offset, const void *buf, size_t len);
void blkdev_sync_all(void);
void power_sync_filesystems(void);
int power_capabilities(void);
void power_off_system(void) __attribute__((noreturn));
void power_halt_system(void) __attribute__((noreturn));
void power_reboot_system(void) __attribute__((noreturn));
void pci_init(void);
uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value);
void ahci_init(void);
void ata_init(void);

struct inode_ops {
    int (*read)(struct file *f, void *buf, size_t len);
    int (*write)(struct file *f, const void *buf, size_t len);
    int (*readdir)(struct file *f, uint64_t index, char *name, uint64_t *ino, uint8_t *type);
    struct inode *(*lookup)(struct inode *dir, const char *name);
    struct inode *(*create)(struct inode *dir, const char *name, uint32_t mode);
    int (*mkdir)(struct inode *dir, const char *name, uint32_t mode);
    int (*unlink)(struct inode *dir, const char *name);
    int (*rmdir)(struct inode *dir, const char *name);
    int (*rename)(struct inode *olddir, const char *oldname, struct inode *newdir, const char *newname);
    int (*link)(struct inode *dir, const char *name, struct inode *target);
    int (*symlink)(struct inode *dir, const char *name, const char *target);
    int (*readlink)(struct inode *inode, char *buf, size_t size);
    int (*truncate)(struct inode *inode, uint64_t len);
    int (*chmod)(struct inode *inode, uint32_t mode);
    int (*chown)(struct inode *inode, uint32_t uid, uint32_t gid);
    int (*poll)(struct file *f, int events);
    void (*release)(struct inode *inode);
};
struct inode {
    uint64_t ino;
    uint32_t mode;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint64_t size;
    int64_t atime;
    int64_t mtime;
    int64_t ctime;
    int refcount;
    int persistent;
    const struct inode_ops *ops;
    void *private;
    uint64_t dev_id;
};
struct file {
    struct inode *inode;
    uint64_t offset;
    int flags;
    int refcount;
    void *private;
    void (*release)(struct file *f);
};
struct inode *inode_alloc(uint32_t mode, const struct inode_ops *ops);
void inode_get(struct inode *inode);
void inode_put(struct inode *inode);
void vfs_init(void);
int vfs_mount(const char *target, struct inode *root, const char *type, const char *source);
int vfs_umount(const char *target);
int vfs_switch_root(const char *target);
struct inode *vfs_resolve(const char *path, int follow_final);
struct inode *vfs_resolve_parent(const char *path, char *name_out, size_t name_size);
int vfs_normalize(const char *path, const char *cwd, char *out, size_t size);
int vfs_open(const char *path, int flags, uint32_t mode, struct file **out);
int vfs_stat_path(const char *path, struct stat *st, int follow);
void inode_to_stat(struct inode *inode, struct stat *st);
int vfs_mkdir(const char *path, uint32_t mode);
int vfs_unlink(const char *path);
int vfs_rmdir(const char *path);
int vfs_rename(const char *oldpath, const char *newpath);
int vfs_link(const char *oldpath, const char *newpath);
int vfs_symlink(const char *target, const char *path);
int vfs_readlink(const char *path, char *buf, size_t size);
int vfs_chmod(const char *path, uint32_t mode);
int vfs_chown(const char *path, uint32_t uid, uint32_t gid);
int vfs_access_check(struct inode *inode, int want);
struct inode *ramfs_create_root(void);
int ramfs_load_tar(struct inode *root, uint64_t start, uint64_t end);
struct inode *procfs_create_root(void);
struct inode *devfs_create_root(void);
int devfs_is_fb(struct file *f);
int devfs_is_gpu(struct file *f);
int devfs_fb_ioctl(struct file *f, uint64_t request, void *arg);
void virtio_gpu_init(void);
void virtio_gpu_irq(void);
int virtio_gpu_present(void);
int gpu_ioctl(struct file *f, uint64_t request, void *arg);
void gpu_format_proc(char *buf, size_t size);
struct inode *ext2_mount(struct blkdev *dev);
struct inode *ext2_mount_at(struct blkdev *dev, uint64_t offset, uint64_t size);
int ext2_umount(struct inode *root);
void vfs_list_mounts(char *buf, size_t size);
uint64_t vfs_mount_count(void);
struct file *file_alloc(struct inode *inode, int flags);
void file_get(struct file *f);
void file_put(struct file *f);
int pipe_create(struct file **read_end, struct file **write_end);

enum task_state { TASK_READY, TASK_RUNNING, TASK_BLOCKED, TASK_STOPPED, TASK_ZOMBIE, TASK_DEAD };
struct task {
    int pid;
    int ppid;
    int pgid;
    enum task_state state;
    int priority;
    int timeslice;
    int ticks_left;
    uint64_t wait_ticks;
    uint64_t kernel_stack_base;
    uint64_t kernel_stack_top;
    uint64_t kernel_rsp;
    struct address_space *as;
    void *jmod;
    struct file *fds[MAX_FDS];
    char cwd[256];
    uint32_t uid, gid, euid, egid;
    uint32_t groups[MAX_GROUPS];
    int ngroups;
    uint64_t pending;
    uint64_t blocked;
    uint64_t handlers[SIG_COUNT];
    int exit_code;
    char name[32];
    uint64_t sleep_until;
    int wait_pid;
    int *wait_status_ptr;
    void (*entry_func)(void *);
    void *entry_arg;
    uint64_t user_rip;
    uint64_t user_rsp;
    regs_t fork_regs;
    int tracer_pid;
    int stop_signal;
    int stop_reported;
    regs_t *debug_regs;
    int is_user;
    int cpu;
    int last_cpu;
    int bkl_depth;
    uint64_t cpu_ticks;
    int alarm_tick_set;
    uint64_t alarm_at;
    __attribute__((aligned(16))) uint8_t fxstate[512];
    struct task *next;
};
extern struct task *task_list;
struct cpu_info {
    struct cpu_info *self;
    struct task *current;
    volatile int need_resched;
    int cpu_id;
    uint32_t apic_id;
    volatile int online;
    volatile int idle_waiting;
    struct task *idle;
    uint64_t ticks;
    uint64_t user_ticks;
    uint64_t kernel_ticks;
    uint64_t idle_ticks;
    uint64_t resched_ipis;
    uint64_t timer_irqs;
    uint64_t shootdowns;
    uint64_t bkl_spins;
};
extern struct cpu_info cpus[MAX_CPUS];
extern int cpu_count;
extern volatile int cpus_online;
static inline struct cpu_info *smp_this_cpu(void) {
    struct cpu_info *cpu;
    __asm__ volatile("mov %%gs:0, %0" : "=r"(cpu));
    return cpu;
}
static inline struct task **smp_current_slot(void) {
    return &smp_this_cpu()->current;
}
static inline volatile int *smp_need_resched_slot(void) {
    return &smp_this_cpu()->need_resched;
}
#define current_task (*smp_current_slot())
#define need_resched (*smp_need_resched_slot())
static inline int smp_cpu_id(void) {
    return smp_this_cpu()->cpu_id;
}
void smp_early_init(void);
void smp_discover(void);
void smp_init(void);
void smp_ap_entry(int cpu_id) __attribute__((noreturn));
void bkl_acquire(void);
void bkl_release(void);
void bkl_transfer(struct task *next);
int bkl_held_by_current(void);
void smp_kick_idle_if_needed(void);
void smp_tlb_shootdown(void);
void smp_tlb_ipi_handler(void);
void smp_panic_ipi_handler(void) __attribute__((noreturn));
void smp_spurious_handler(void);
void smp_timer_tick(regs_t *regs);
void smp_resched_ipi(void);
void smp_account_tick(regs_t *regs);
void smp_lapic_timer_set_masked(int masked);
void smp_panic_halt_others(void);
void smp_format_proc(char *buf, size_t size);
int sched_ready_count(void);
void idle_loop(void) __attribute__((noreturn));
void sched_init(void);
struct task *task_create_kernel(const char *name, void (*func)(void *), void *arg, int priority);
struct task *task_create_user(const char *name, struct address_space *as, uint64_t rip, uint64_t rsp);
struct task *task_find(int pid);
int task_in_group(struct task *task, uint32_t gid);
void schedule(void);
void task_yield(void);
void task_block(void);
void task_wake(struct task *task);
void task_exit(int code) __attribute__((noreturn));
int task_fork(regs_t *regs);
int task_execve(const char *path, char *const argv[], char *const envp[], regs_t *regs);
int elf_load(struct address_space *as, struct file *f, uint64_t *entry_out, uint64_t *brk_out);
void signal_send(struct task *task, int sig);
int signal_interrupt_pending(struct task *task);
void signal_deliver(regs_t *regs);
void timer_tick(void);
void switch_context(uint64_t *old_rsp, uint64_t new_rsp);
void return_to_user(regs_t *regs) __attribute__((noreturn));
void enter_user(uint64_t rip, uint64_t rsp) __attribute__((noreturn));
int copy_from_user(void *dst, const void *src, size_t n);
int copy_to_user(void *dst, const void *src, size_t n);
int strncpy_from_user(char *dst, const char *src, size_t max);
int user_ptr_valid(const void *ptr, size_t n, int write);

void syscall_init(void);
int64_t jmod_syscall(uint64_t number, regs_t *regs);
void jmod_irq_notify(uint8_t irq);
void jmod_irq_tick(void);
void jmod_task_exit(struct task *task);
void jmod_format_proc(char *buf, size_t size);
int jmod_custom_read(const char *name, void *buf, size_t len, int nonblock);
int jmod_custom_write(const char *name, const void *buf, size_t len);
int jmod_custom_poll(const char *name, int events);
int jmod_custom_exists(const char *name);
int jmod_custom_list(int index, char *name, size_t size);
int jmod_fs_mount(const char *source, const char *target, const char *type);
int jmod_display_present(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void *pixels, uint32_t pitch);
void syscall_dispatch(regs_t *regs);
#define JDBG_TRACEME 0
#define JDBG_ATTACH 1
#define JDBG_DETACH 2
#define JDBG_CONT 3
#define JDBG_STEP 4
#define JDBG_GETREGS 5
#define JDBG_SETREGS 6
#define JDBG_PEEK 7
#define JDBG_POKE 8
#define JDBG_KILL 9
#define JDBG_WAIT 10
struct jdbg_regs {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp, rsp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rip, rflags;
};
int debug_is_traced(struct task *task);
void debug_stop(regs_t *regs, int sig);
int debug_handle_trap(regs_t *regs);
void debug_exec_stop(regs_t *regs);
int64_t debug_syscall(regs_t *regs);
void irq_dispatch(regs_t *regs);
void exception_dispatch(regs_t *regs);

int64_t wall_time_seconds(void);
void wall_time_set(int64_t seconds);
void random_init(void);
void random_bytes(void *buffer, size_t length);
void random_mix(const void *data, size_t length);
int random_source_hardware(void);
#endif
