#include <ctype.h>
#include <errno.h>
#include <err.h>
#include <fcntl.h>
#include <langinfo.h>
#include <search.h>
#include <syslog.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <sys/statvfs.h>
#include <sys/times.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

int fsync(int fd) {
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    sync();
    return 0;
}
int fdatasync(int fd) { return fsync(fd); }
int msync(void *addr, size_t length, int flags) {
    (void)addr;
    (void)length;
    (void)flags;
    sync();
    return 0;
}
int mlock(const void *addr, size_t length) {
    (void)addr;
    (void)length;
    errno = ENOSYS;
    return -1;
}
int munlock(const void *addr, size_t length) {
    (void)addr;
    (void)length;
    errno = ENOSYS;
    return -1;
}
int mlockall(int flags) {
    (void)flags;
    errno = ENOSYS;
    return -1;
}
int munlockall(void) {
    errno = ENOSYS;
    return -1;
}
ssize_t pread(int fd, void *buf, size_t count, off_t offset) {
    off_t saved = lseek(fd, 0, SEEK_CUR);
    if (saved < 0) return -1;
    if (lseek(fd, offset, SEEK_SET) < 0) return -1;
    ssize_t result = read(fd, buf, count);
    int saved_errno = errno;
    lseek(fd, saved, SEEK_SET);
    errno = saved_errno;
    return result;
}
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset) {
    off_t saved = lseek(fd, 0, SEEK_CUR);
    if (saved < 0) return -1;
    if (lseek(fd, offset, SEEK_SET) < 0) return -1;
    ssize_t result = write(fd, buf, count);
    int saved_errno = errno;
    lseek(fd, saved, SEEK_SET);
    errno = saved_errno;
    return result;
}
ssize_t readv(int fd, const struct iovec *iov, int iovcnt) {
    ssize_t total = 0;
    for (int i = 0; i < iovcnt; i++) {
        ssize_t result = read(fd, iov[i].iov_base, iov[i].iov_len);
        if (result < 0) return total > 0 ? total : -1;
        total += result;
        if ((size_t)result < iov[i].iov_len) break;
    }
    return total;
}
ssize_t writev(int fd, const struct iovec *iov, int iovcnt) {
    ssize_t total = 0;
    for (int i = 0; i < iovcnt; i++) {
        size_t done = 0;
        while (done < iov[i].iov_len) {
            ssize_t result = write(fd, (char *)iov[i].iov_base + done,
                                   iov[i].iov_len - done);
            if (result < 0) return total > 0 ? total : -1;
            if (result == 0) return total;
            done += (size_t)result;
            total += result;
        }
    }
    return total;
}
ssize_t preadv(int fd, const struct iovec *iov, int iovcnt, off_t offset) {
    off_t saved = lseek(fd, 0, SEEK_CUR);
    if (saved < 0) return -1;
    if (lseek(fd, offset, SEEK_SET) < 0) return -1;
    ssize_t result = readv(fd, iov, iovcnt);
    int saved_errno = errno;
    lseek(fd, saved, SEEK_SET);
    errno = saved_errno;
    return result;
}
ssize_t pwritev(int fd, const struct iovec *iov, int iovcnt, off_t offset) {
    off_t saved = lseek(fd, 0, SEEK_CUR);
    if (saved < 0) return -1;
    if (lseek(fd, offset, SEEK_SET) < 0) return -1;
    ssize_t result = writev(fd, iov, iovcnt);
    int saved_errno = errno;
    lseek(fd, saved, SEEK_SET);
    errno = saved_errno;
    return result;
}
struct flock_entry {
    int fd;
    char path[128];
};
static struct flock_entry flock_table[32];
static int flock_path(int fd, char *path, size_t size) {
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    snprintf(path, size, "/tmp/.japflock-%lu-%lu", (unsigned long)st.st_dev,
             (unsigned long)st.st_ino);
    return 0;
}
static struct flock_entry *flock_find(int fd) {
    for (int i = 0; i < 32; i++)
        if (flock_table[i].fd == fd && flock_table[i].path[0])
            return &flock_table[i];
    return NULL;
}
int flock(int fd, int operation) {
    char path[128];
    if (flock_path(fd, path, sizeof(path)) != 0) return -1;
    if (operation & LOCK_UN) {
        struct flock_entry *entry = flock_find(fd);
        if (entry) {
            unlink(entry->path);
            entry->fd = -1;
            entry->path[0] = 0;
        }
        return 0;
    }
    if (flock_find(fd)) return 0;
    for (;;) {
        int lock_fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (lock_fd >= 0) {
            char text[32];
            int len = snprintf(text, sizeof(text), "%d\n", (int)getpid());
            if (len > 0) write(lock_fd, text, (size_t)len);
            close(lock_fd);
            for (int i = 0; i < 32; i++) {
                if (!flock_table[i].path[0]) {
                    flock_table[i].fd = fd;
                    strcpy(flock_table[i].path, path);
                    return 0;
                }
            }
            unlink(path);
            errno = ENOLCK;
            return -1;
        }
        if (errno != EEXIST) return -1;
        int owner_fd = open(path, O_RDONLY);
        if (owner_fd >= 0) {
            char text[32] = {0};
            ssize_t got = read(owner_fd, text, sizeof(text) - 1);
            close(owner_fd);
            if (got > 0) {
                pid_t owner = (pid_t)atoi(text);
                if (owner > 0 && owner != getpid() &&
                    kill(owner, 0) != 0 && errno == ESRCH) {
                    unlink(path);
                    continue;
                }
                if (owner == getpid()) return 0;
            }
        }
        if (operation & LOCK_NB) {
            errno = EWOULDBLOCK;
            return -1;
        }
        usleep(10000);
    }
}
int lockf(int fd, int cmd, off_t len) {
    (void)len;
    if (cmd == F_ULOCK) return flock(fd, LOCK_UN);
    if (cmd == F_LOCK) return flock(fd, LOCK_EX);
    if (cmd == F_TLOCK) return flock(fd, LOCK_EX | LOCK_NB);
    if (cmd == F_TEST) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            flock(fd, LOCK_UN);
            return 0;
        }
        return -1;
    }
    errno = EINVAL;
    return -1;
}
int gethostname(char *name, size_t len) {
    struct utsname uts;
    if (!name || len == 0) {
        errno = EINVAL;
        return -1;
    }
    if (uname(&uts) != 0) return -1;
    size_t host_len = strlen(uts.nodename);
    if (host_len >= len) {
        memcpy(name, uts.nodename, len - 1);
        name[len - 1] = 0;
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(name, uts.nodename, host_len + 1);
    return 0;
}
int sethostname(const char *name, size_t len) {
    (void)name;
    (void)len;
    errno = ENOSYS;
    return -1;
}
int ttyname_r(int fd, char *buf, size_t buflen) {
    if (!isatty(fd)) return ENOTTY;
    const char *name = "/dev/tty";
    if (strlen(name) + 1 > buflen) return ERANGE;
    strcpy(buf, name);
    return 0;
}
char *ttyname(int fd) {
    static char buf[32];
    if (ttyname_r(fd, buf, sizeof(buf)) != 0) return NULL;
    return buf;
}
int getlogin_r(char *buf, size_t buflen) {
    const char *user = getenv("USER");
    if (!user || !*user) user = getuid() == 0 ? "root" : "user";
    if (strlen(user) + 1 > buflen) return ERANGE;
    strcpy(buf, user);
    return 0;
}
char *getlogin(void) {
    static char buf[64];
    if (getlogin_r(buf, sizeof(buf)) != 0) return NULL;
    return buf;
}
pid_t getpgrp(void) { return getpgid(0); }
int setpgrp(void) { return setpgid(0, 0); }
pid_t tcgetpgrp(int fd) {
    int pid = 0;
    if (ioctl(fd, 0x540f, &pid) != 0) return -1;
    return (pid_t)pid;
}
int tcsetpgrp(int fd, pid_t pgrp) {
    int pid = (int)pgrp;
    return ioctl(fd, 0x5410, &pid);
}
int nice(int inc) {
    (void)inc;
    errno = ENOSYS;
    return -1;
}
long sysconf(int name) {
    switch (name) {
    case _SC_ARG_MAX: return ARG_MAX;
    case _SC_CHILD_MAX: return CHILD_MAX;
    case _SC_HOST_NAME_MAX: return HOST_NAME_MAX;
    case _SC_LOGIN_NAME_MAX: return LOGIN_NAME_MAX;
    case _SC_CLK_TCK: return 100;
    case _SC_OPEN_MAX: return OPEN_MAX;
    case _SC_PAGESIZE: return 4096;
    case _SC_RE_DUP_MAX: return RE_DUP_MAX;
    case _SC_STREAM_MAX: return STREAM_MAX;
    case _SC_SYMLOOP_MAX: return SYMLOOP_MAX;
    case _SC_TTY_NAME_MAX: return TTY_NAME_MAX;
    case _SC_TZNAME_MAX: return TZNAME_MAX;
    case _SC_VERSION: return 200809L;
    case _SC_NPROCESSORS_CONF: return 1;
    case _SC_NPROCESSORS_ONLN: return 1;
    case _SC_GETPW_R_SIZE_MAX: return 1024;
    case _SC_GETGR_R_SIZE_MAX: return 1024;
    default:
        errno = EINVAL;
        return -1;
    }
}
long pathconf(const char *path, int name) {
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return fpathconf(-1, name);
}
long fpathconf(int fd, int name) {
    (void)fd;
    switch (name) {
    case _PC_LINK_MAX: return 32767;
    case _PC_MAX_CANON: return MAX_CANON;
    case _PC_MAX_INPUT: return MAX_INPUT;
    case _PC_NAME_MAX: return NAME_MAX;
    case _PC_PATH_MAX: return PATH_MAX;
    case _PC_PIPE_BUF: return PIPE_BUF;
    case _PC_CHOWN_RESTRICTED: return 1;
    case _PC_NO_TRUNC: return 1;
    case _PC_VDISABLE: return 0;
    case _PC_SYNC_IO: return 1;
    default:
        errno = EINVAL;
        return -1;
    }
}
size_t confstr(int name, char *buf, size_t len) {
    const char *value = name == _CS_PATH ? "/bin:/usr/bin" : NULL;
    if (!value) {
        errno = EINVAL;
        return 0;
    }
    size_t needed = strlen(value) + 1;
    if (buf && len > 0) {
        size_t copy = needed < len ? needed : len;
        memcpy(buf, value, copy - 1);
        buf[copy - 1] = 0;
    }
    return needed;
}
int getpagesize(void) { return 4096; }
int getdtablesize(void) { return OPEN_MAX; }
int fchdir(int fd) {
    (void)fd;
    errno = ENOSYS;
    return -1;
}
int lchown(const char *path, uid_t uid, gid_t gid) {
    struct stat st;
    if (lstat(path, &st) != 0) return -1;
    if (S_ISLNK(st.st_mode)) {
        errno = ENOSYS;
        return -1;
    }
    return chown(path, uid, gid);
}
int chroot(const char *path) {
    (void)path;
    errno = ENOSYS;
    return -1;
}
extern long __syscall(long number, long a1, long a2, long a3, long a4, long a5, long a6);
int openat(int dirfd, const char *path, int flags, ...) {
    mode_t mode = 0666;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    if (path[0] == '/' || dirfd == AT_FDCWD) return open(path, flags, mode);
    return (int)__syscall(257, dirfd, (long)path, flags, mode, 0, 0);
}
int fstatat(int dirfd, const char *path, struct stat *buf, int flags) {
    if (path[0] == '/' || dirfd == AT_FDCWD)
        return (flags & AT_SYMLINK_NOFOLLOW) ? lstat(path, buf) : stat(path, buf);
    return (int)__syscall(262, dirfd, (long)path, (long)buf, flags, 0, 0);
}
int mkdirat(int dirfd, const char *path, mode_t mode) {
    if (path[0] == '/' || dirfd == AT_FDCWD) return mkdir(path, mode);
    errno = ENOSYS;
    return -1;
}
int unlinkat(int dirfd, const char *path, int flags) {
    if (path[0] == '/' || dirfd == AT_FDCWD)
        return (flags & AT_REMOVEDIR) ? rmdir(path) : unlink(path);
    errno = ENOSYS;
    return -1;
}
int posix_fadvise(int fd, off_t offset, off_t len, int advice) {
    (void)offset;
    (void)len;
    (void)advice;
    struct stat st;
    if (fstat(fd, &st) != 0) return EBADF;
    return 0;
}
int posix_fallocate(int fd, off_t offset, off_t len) {
    struct stat st;
    if (fstat(fd, &st) != 0) return EBADF;
    if (offset < 0 || len <= 0) return EINVAL;
    off_t end = offset + len;
    if ((off_t)st.st_size < end && ftruncate(fd, end) != 0) return errno;
    return 0;
}
int statvfs(const char *path, struct statvfs *buf) {
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    unsigned long data[16];
    memset(data, 0, sizeof(data));
    if (__syscall(137, (long)path, (long)data, 0, 0, 0, 0) != 0) return -1;
    memset(buf, 0, sizeof(*buf));
    buf->f_bsize = data[1] ? data[1] : 4096;
    buf->f_frsize = buf->f_bsize;
    buf->f_blocks = data[2];
    buf->f_bfree = data[3];
    buf->f_bavail = data[4];
    buf->f_files = data[5];
    buf->f_ffree = data[6];
    buf->f_favail = data[6];
    buf->f_fsid = data[7];
    buf->f_namemax = data[8] ? data[8] : NAME_MAX;
    return 0;
}
int fstatvfs(int fd, struct statvfs *buf) {
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    return statvfs("/", buf);
}
static struct rlimit rlimit_table[10];
static int rlimit_ready;
static void rlimit_init(void) {
    if (rlimit_ready) return;
    rlimit_ready = 1;
    for (int i = 0; i < 10; i++) {
        rlimit_table[i].rlim_cur = RLIM_INFINITY;
        rlimit_table[i].rlim_max = RLIM_INFINITY;
    }
    rlimit_table[RLIMIT_NOFILE].rlim_cur = OPEN_MAX;
    rlimit_table[RLIMIT_NOFILE].rlim_max = OPEN_MAX;
    rlimit_table[RLIMIT_STACK].rlim_cur = 8UL * 1024 * 1024;
    rlimit_table[RLIMIT_STACK].rlim_max = 8UL * 1024 * 1024;
}
int getrlimit(int resource, struct rlimit *rlim) {
    if (resource < 0 || resource >= 10 || !rlim) {
        errno = EINVAL;
        return -1;
    }
    rlimit_init();
    *rlim = rlimit_table[resource];
    return 0;
}
int setrlimit(int resource, const struct rlimit *rlim) {
    if (resource < 0 || resource >= 10 || !rlim) {
        errno = EINVAL;
        return -1;
    }
    rlimit_init();
    rlimit_table[resource] = *rlim;
    return 0;
}
int getrusage(int who, struct rusage *usage) {
    if (!usage || (who != RUSAGE_SELF && who != RUSAGE_CHILDREN)) {
        errno = EINVAL;
        return -1;
    }
    memset(usage, 0, sizeof(*usage));
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        usage->ru_utime.tv_sec = ts.tv_sec;
        usage->ru_utime.tv_usec = ts.tv_nsec / 1000;
    }
    return 0;
}
int getpriority(int which, id_t who) {
    (void)which;
    (void)who;
    errno = ENOSYS;
    return -1;
}
int setpriority(int which, id_t who, int prio) {
    (void)which;
    (void)who;
    (void)prio;
    errno = ENOSYS;
    return -1;
}
clock_t times(struct tms *buf) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    clock_t ticks = (clock_t)(ts.tv_sec * 100 + ts.tv_nsec / 10000000);
    if (buf) {
        buf->tms_utime = ticks;
        buf->tms_stime = 0;
        buf->tms_cutime = 0;
        buf->tms_cstime = 0;
    }
    return ticks;
}
int utime(const char *path, const struct utimbuf *times) {
    (void)times;
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    errno = ENOSYS;
    return -1;
}
int utimes(const char *path, const struct timeval times[2]) {
    (void)times;
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    errno = ENOSYS;
    return -1;
}
int utimensat(int dirfd, const char *path, const struct timespec times[2], int flags) {
    (void)times;
    struct stat st;
    if (fstatat(dirfd, path, &st, flags) != 0) return -1;
    errno = ENOSYS;
    return -1;
}
int futimens(int fd, const struct timespec times[2]) {
    (void)times;
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    errno = ENOSYS;
    return -1;
}
int mkfifo(const char *path, mode_t mode) {
    (void)path;
    (void)mode;
    errno = ENOSYS;
    return -1;
}
int mknod(const char *path, mode_t mode, dev_t dev) {
    (void)dev;
    if (S_ISREG(mode)) {
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, mode & 07777);
        if (fd < 0) return -1;
        close(fd);
        return 0;
    }
    errno = ENOSYS;
    return -1;
}
static mode_t current_umask = 022;
mode_t umask(mode_t mask) {
    mode_t old = current_umask;
    current_umask = mask & 0777;
    return old;
}
char *realpath(const char *path, char *resolved) {
    if (!path) {
        errno = EINVAL;
        return NULL;
    }
    char combined[PATH_MAX * 2];
    if (path[0] == '/') {
        if (strlen(path) >= sizeof(combined)) {
            errno = ENAMETOOLONG;
            return NULL;
        }
        strcpy(combined, path);
    } else {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof(cwd))) return NULL;
        if (snprintf(combined, sizeof(combined), "%s/%s", cwd, path) >=
            (int)sizeof(combined)) {
            errno = ENAMETOOLONG;
            return NULL;
        }
    }
    char *out = resolved ? resolved : malloc(PATH_MAX);
    if (!out) return NULL;
    size_t out_len = 0;
    out[0] = 0;
    char *save = NULL;
    char *part = strtok_r(combined, "/", &save);
    int links = 0;
    while (part) {
        if (strcmp(part, ".") == 0) {
            part = strtok_r(NULL, "/", &save);
            continue;
        }
        if (strcmp(part, "..") == 0) {
            char *slash = strrchr(out, '/');
            if (slash && slash != out) *slash = 0;
            else strcpy(out, "/");
            out_len = strlen(out);
            part = strtok_r(NULL, "/", &save);
            continue;
        }
        size_t part_len = strlen(part);
        if (out_len + part_len + 2 > PATH_MAX) {
            if (!resolved) free(out);
            errno = ENAMETOOLONG;
            return NULL;
        }
        if (out_len == 0 || out[out_len - 1] != '/') {
            out[out_len++] = '/';
            out[out_len] = 0;
        }
        memcpy(out + out_len, part, part_len + 1);
        out_len += part_len;
        struct stat st;
        if (lstat(out, &st) != 0) {
            if (!resolved) free(out);
            return NULL;
        }
        if (S_ISLNK(st.st_mode)) {
            if (++links > SYMLOOP_MAX) {
                if (!resolved) free(out);
                errno = ELOOP;
                return NULL;
            }
            char target[PATH_MAX];
            ssize_t got = readlink(out, target, sizeof(target) - 1);
            if (got < 0) {
                if (!resolved) free(out);
                return NULL;
            }
            target[got] = 0;
            char rest[PATH_MAX];
            rest[0] = 0;
            char *next = strtok_r(NULL, "/", &save);
            while (next) {
                strcat(rest, "/");
                strcat(rest, next);
                next = strtok_r(NULL, "/", &save);
            }
            char rebuilt[PATH_MAX * 2];
            if (target[0] == '/') {
                snprintf(rebuilt, sizeof(rebuilt), "%s%s", target, rest);
            } else {
                char *slash = strrchr(out, '/');
                if (slash) *slash = 0;
                snprintf(rebuilt, sizeof(rebuilt), "%s/%s%s", out, target, rest);
            }
            if (strlen(rebuilt) >= sizeof(combined)) {
                if (!resolved) free(out);
                errno = ENAMETOOLONG;
                return NULL;
            }
            strcpy(combined, rebuilt);
            out[0] = 0;
            out_len = 0;
            save = NULL;
            part = strtok_r(combined, "/", &save);
            continue;
        }
        part = strtok_r(NULL, "/", &save);
    }
    if (out[0] == 0) strcpy(out, "/");
    return out;
}
int posix_memalign(void **memptr, size_t alignment, size_t size) {
    if (!memptr || alignment < sizeof(void *) ||
        (alignment & (alignment - 1)) != 0)
        return EINVAL;
    if (alignment > 4096) return ENOMEM;
    if (size == 0) size = alignment;
    size_t total = size + 4096;
    total = (total + 4095) & ~(size_t)4095;
    void *base = mmap(NULL, total, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) return ENOMEM;
    struct {
        size_t size;
        int free;
        int mapped;
        void *next;
        void *prev;
    } *block = base;
    block->size = total;
    block->free = 0;
    block->mapped = 0x4a41504f;
    block->next = NULL;
    block->prev = NULL;
    *memptr = (char *)base + 4096;
    return 0;
}
void *aligned_alloc(size_t alignment, size_t size) {
    void *ptr = NULL;
    if (posix_memalign(&ptr, alignment, size) != 0) {
        errno = ENOMEM;
        return NULL;
    }
    return ptr;
}
void *reallocarray(void *ptr, size_t count, size_t size) {
    if (count && size > (size_t)-1 / count) {
        errno = ENOMEM;
        return NULL;
    }
    return realloc(ptr, count * size);
}
int getentropy(void *buffer, size_t length) {
    extern ssize_t getrandom(void *buffer, size_t length, unsigned int flags);
    size_t done = 0;
    while (done < length) {
        ssize_t got = getrandom((char *)buffer + done, length - done, 0);
        if (got < 0) return -1;
        done += (size_t)got;
    }
    return 0;
}
void arc4random_buf(void *buffer, size_t length) {
    if (getentropy(buffer, length) != 0) {
        unsigned char *bytes = buffer;
        static unsigned int state = 0x9e3779b9u;
        for (size_t i = 0; i < length; i++) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            bytes[i] = (unsigned char)state;
        }
    }
}
unsigned int arc4random(void) {
    unsigned int value;
    arc4random_buf(&value, sizeof(value));
    return value;
}
unsigned int arc4random_uniform(unsigned int upper) {
    if (upper == 0) return 0;
    unsigned int limit = (unsigned int)-upper % upper;
    for (;;) {
        unsigned int value = arc4random();
        if (value >= limit) return value % upper;
    }
}
int posix_openpt(int flags) {
    (void)flags;
    errno = ENOSYS;
    return -1;
}
int grantpt(int fd) {
    (void)fd;
    errno = ENOSYS;
    return -1;
}
int unlockpt(int fd) {
    (void)fd;
    errno = ENOSYS;
    return -1;
}
char *ptsname(int fd) {
    (void)fd;
    errno = ENOSYS;
    return NULL;
}
int lutimes(const char *path, const struct timeval times[2]) {
    (void)times;
    struct stat st;
    if (lstat(path, &st) != 0) return -1;
    errno = ENOSYS;
    return -1;
}
int sigemptyset(sigset_t *set) {
    *set = 0;
    return 0;
}
int sigfillset(sigset_t *set) {
    *set = ~(sigset_t)0;
    return 0;
}
int sigaddset(sigset_t *set, int signum) {
    if (signum < 1 || signum >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    *set |= (sigset_t)1 << (signum - 1);
    return 0;
}
int sigdelset(sigset_t *set, int signum) {
    if (signum < 1 || signum >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    *set &= ~((sigset_t)1 << (signum - 1));
    return 0;
}
int sigismember(const sigset_t *set, int signum) {
    if (signum < 1 || signum >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    return (*set & ((sigset_t)1 << (signum - 1))) != 0;
}
int sigsuspend(const sigset_t *mask) {
    sigset_t old;
    sigprocmask(SIG_SETMASK, mask, &old);
    pause();
    sigprocmask(SIG_SETMASK, &old, NULL);
    errno = EINTR;
    return -1;
}
int sigpending(sigset_t *set) {
    *set = 0;
    return 0;
}
int killpg(pid_t pgrp, int sig) { return kill(-pgrp, sig); }
int siginterrupt(int sig, int flag) {
    (void)sig;
    (void)flag;
    return 0;
}
static const char *signal_names[] = {
    "Unknown signal", "Hangup", "Interrupt", "Quit", "Illegal instruction",
    "Trace/breakpoint trap", "Aborted", "Bus error", "Floating point exception",
    "Killed", "User defined signal 1", "Segmentation fault",
    "User defined signal 2", "Broken pipe", "Alarm clock", "Terminated",
    "Stack fault", "Child exited", "Continued", "Stopped (signal)",
    "Stopped", "Stopped (tty input)", "Stopped (tty output)",
    "Urgent I/O condition", "CPU time limit exceeded",
    "File size limit exceeded", "Virtual timer expired",
    "Profiling timer expired", "Window changed", "I/O possible",
    "Power failure", "Bad system call",
};
char *strsignal(int sig) {
    static char buf[64];
    if (sig >= 0 && sig < NSIG) return (char *)signal_names[sig];
    snprintf(buf, sizeof(buf), "Unknown signal %d", sig);
    return buf;
}
void psignal(int sig, const char *s) {
    if (s && *s) fprintf(stderr, "%s: %s\n", s, strsignal(sig));
    else fprintf(stderr, "%s\n", strsignal(sig));
}
void warnx(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
void warn(const char *fmt, ...) {
    int saved = errno;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, ": %s\n", strerror(saved));
}
void errx(int status, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(status);
}
void err(int status, const char *fmt, ...) {
    int saved = errno;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, ": %s\n", strerror(saved));
    exit(status);
}
char *nl_langinfo(nl_item item) {
    switch (item) {
    case CODESET: return "UTF-8";
    case D_T_FMT: return "%a %b %e %H:%M:%S %Y";
    case D_FMT: return "%m/%d/%y";
    case T_FMT: return "%H:%M:%S";
    case T_FMT_AMPM: return "%I:%M:%S %p";
    case AM_STR: return "AM";
    case PM_STR: return "PM";
    case RADIXCHAR: return ".";
    case THOUSEP: return "";
    case YESEXPR: return "^[yY]";
    case NOEXPR: return "^[nN]";
    case CRNCYSTR: return "";
    default: return "";
    }
}
int tcsendbreak(int fd, int duration) {
    (void)duration;
    if (!isatty(fd)) {
        errno = ENOTTY;
        return -1;
    }
    return 0;
}
int tcdrain(int fd) {
    if (!isatty(fd)) {
        errno = ENOTTY;
        return -1;
    }
    return 0;
}
int tcflush(int fd, int queue_selector) {
    (void)queue_selector;
    if (!isatty(fd)) {
        errno = ENOTTY;
        return -1;
    }
    errno = ENOSYS;
    return -1;
}
int tcflow(int fd, int action) {
    (void)action;
    if (!isatty(fd)) {
        errno = ENOTTY;
        return -1;
    }
    errno = ENOSYS;
    return -1;
}
speed_t cfgetispeed(const struct termios *termios) {
    return termios->c_cflag & CBAUD;
}
speed_t cfgetospeed(const struct termios *termios) {
    return termios->c_cflag & CBAUD;
}
int cfsetispeed(struct termios *termios, speed_t speed) {
    termios->c_cflag = (termios->c_cflag & ~(tcflag_t)CBAUD) | (speed & CBAUD);
    return 0;
}
int cfsetospeed(struct termios *termios, speed_t speed) {
    return cfsetispeed(termios, speed);
}
int cfsetspeed(struct termios *termios, speed_t speed) {
    return cfsetispeed(termios, speed);
}
void cfmakeraw(struct termios *termios) {
    termios->c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR |
                                    IGNCR | ICRNL | IXON);
    termios->c_oflag &= ~(tcflag_t)OPOST;
    termios->c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    termios->c_cflag &= ~(tcflag_t)(CSIZE | PARENB);
    termios->c_cflag |= CS8;
    termios->c_cc[VMIN] = 1;
    termios->c_cc[VTIME] = 0;
}
int clock_getres(int clock_id, struct timespec *res) {
    (void)clock_id;
    if (res) {
        res->tv_sec = 0;
        res->tv_nsec = 1000000;
    }
    return 0;
}
int clock_settime(int clock_id, const struct timespec *ts) {
    (void)clock_id;
    (void)ts;
    errno = ENOSYS;
    return -1;
}
char *tzname[2] = {(char *)"UTC", (char *)"UTC"};
long timezone;
int daylight;
void tzset(void) {
}
char *strptime(const char *s, const char *fmt, struct tm *tm) {
    static const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    static const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    while (*fmt) {
        if (*fmt != '%') {
            if (isspace((unsigned char)*fmt)) {
                while (isspace((unsigned char)*s)) s++;
                fmt++;
                continue;
            }
            if (*s != *fmt) return NULL;
            s++;
            fmt++;
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            if (*s != '%') return NULL;
            s++;
            fmt++;
            continue;
        }
        while (isspace((unsigned char)*s)) s++;
        char *end = NULL;
        long value;
        switch (*fmt) {
        case 'Y':
            value = strtol(s, &end, 10);
            if (end == s) return NULL;
            tm->tm_year = (int)value - 1900;
            s = end;
            break;
        case 'y':
            value = strtol(s, &end, 10);
            if (end == s) return NULL;
            tm->tm_year = value >= 69 ? (int)value : (int)value + 100;
            s = end;
            break;
        case 'm':
            value = strtol(s, &end, 10);
            if (end == s) return NULL;
            tm->tm_mon = (int)value - 1;
            s = end;
            break;
        case 'd':
        case 'e':
            value = strtol(s, &end, 10);
            if (end == s) return NULL;
            tm->tm_mday = (int)value;
            s = end;
            break;
        case 'H':
        case 'k':
            value = strtol(s, &end, 10);
            if (end == s) return NULL;
            tm->tm_hour = (int)value;
            s = end;
            break;
        case 'I':
        case 'l':
            value = strtol(s, &end, 10);
            if (end == s) return NULL;
            tm->tm_hour = (int)value % 12;
            s = end;
            break;
        case 'M':
            value = strtol(s, &end, 10);
            if (end == s) return NULL;
            tm->tm_min = (int)value;
            s = end;
            break;
        case 'S':
            value = strtol(s, &end, 10);
            if (end == s) return NULL;
            tm->tm_sec = (int)value;
            s = end;
            break;
        case 'j':
            value = strtol(s, &end, 10);
            if (end == s) return NULL;
            tm->tm_yday = (int)value - 1;
            s = end;
            break;
        case 'p':
        case 'P':
            if ((s[0] == 'P' || s[0] == 'p') && (s[1] == 'M' || s[1] == 'm'))
                tm->tm_hour += 12;
            else if (!((s[0] == 'A' || s[0] == 'a') &&
                       (s[1] == 'M' || s[1] == 'm')))
                return NULL;
            s += 2;
            break;
        case 'b':
        case 'B':
        case 'h': {
            int found = -1;
            for (int i = 0; i < 12; i++) {
                if (strncasecmp(s, months[i], 3) == 0) found = i;
            }
            if (found < 0) return NULL;
            tm->tm_mon = found;
            s += 3;
            while (isalpha((unsigned char)*s)) s++;
            break;
        }
        case 'a':
        case 'A': {
            int found = -1;
            for (int i = 0; i < 7; i++) {
                if (strncasecmp(s, days[i], 3) == 0) found = i;
            }
            if (found < 0) return NULL;
            tm->tm_wday = found;
            s += 3;
            while (isalpha((unsigned char)*s)) s++;
            break;
        }
        case 'n':
        case 't':
            while (isspace((unsigned char)*s)) s++;
            break;
        default:
            return NULL;
        }
        fmt++;
    }
    return (char *)s;
}
ssize_t getdelim(char **lineptr, size_t *n, int delim, FILE *stream) {
    if (!lineptr || !n || !stream) {
        errno = EINVAL;
        return -1;
    }
    if (!*lineptr || *n == 0) {
        *n = 128;
        *lineptr = malloc(*n);
        if (!*lineptr) return -1;
    }
    size_t len = 0;
    int c;
    while ((c = fgetc(stream)) != EOF) {
        if (len + 2 > *n) {
            size_t new_size = *n * 2;
            char *grown = realloc(*lineptr, new_size);
            if (!grown) return -1;
            *lineptr = grown;
            *n = new_size;
        }
        (*lineptr)[len++] = (char)c;
        if (c == delim) break;
    }
    if (len == 0) return -1;
    (*lineptr)[len] = 0;
    return (ssize_t)len;
}
ssize_t getline(char **lineptr, size_t *n, FILE *stream) {
    return getdelim(lineptr, n, '\n', stream);
}
int vasprintf(char **strp, const char *fmt, va_list ap) {
    va_list copy;
    va_copy(copy, ap);
    int needed = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (needed < 0) return -1;
    *strp = malloc((size_t)needed + 1);
    if (!*strp) return -1;
    return vsnprintf(*strp, (size_t)needed + 1, fmt, ap);
}
int asprintf(char **strp, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int result = vasprintf(strp, fmt, ap);
    va_end(ap);
    return result;
}
int vdprintf(int fd, const char *fmt, va_list ap) {
    char *text = NULL;
    int len = vasprintf(&text, fmt, ap);
    if (len < 0) return -1;
    ssize_t written = write(fd, text, (size_t)len);
    free(text);
    return written < 0 ? -1 : (int)written;
}
int dprintf(int fd, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int result = vdprintf(fd, fmt, ap);
    va_end(ap);
    return result;
}
void setlinebuf(FILE *stream) { setvbuf(stream, NULL, _IOLBF, 0); }
int putchar_unlocked(int c) { return putchar(c); }
int fputs_unlocked(const char *s, FILE *stream) { return fputs(s, stream); }
size_t fwrite_unlocked(const void *ptr, size_t size, size_t count, FILE *stream) {
    return fwrite(ptr, size, count, stream);
}
size_t fread_unlocked(void *ptr, size_t size, size_t count, FILE *stream) {
    return fread(ptr, size, count, stream);
}
int fflush_unlocked(FILE *stream) { return fflush(stream); }
char *stpcpy(char *dst, const char *src) {
    while (*src) *dst++ = *src++;
    *dst = 0;
    return dst;
}
char *stpncpy(char *dst, const char *src, size_t n) {
    size_t i = 0;
    while (i < n && src[i]) {
        dst[i] = src[i];
        i++;
    }
    size_t end = i;
    while (i < n) dst[i++] = 0;
    return dst + end;
}
void *mempcpy(void *dst, const void *src, size_t n) {
    memcpy(dst, src, n);
    return (char *)dst + n;
}
void *rawmemchr(const void *s, int c) {
    const unsigned char *p = s;
    while (*p != (unsigned char)c) p++;
    return (void *)p;
}
char *strchrnul(const char *s, int c) {
    while (*s && *s != c) s++;
    return (char *)s;
}
void *memmem(const void *haystack, size_t haystack_len, const void *needle,
             size_t needle_len) {
    if (needle_len == 0) return (void *)haystack;
    if (needle_len > haystack_len) return NULL;
    const unsigned char *h = haystack;
    for (size_t i = 0; i + needle_len <= haystack_len; i++) {
        if (memcmp(h + i, needle, needle_len) == 0) return (void *)(h + i);
    }
    return NULL;
}
char *strcasestr(const char *haystack, const char *needle) {
    if (!*needle) return (char *)haystack;
    size_t needle_len = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        if (strncasecmp(p, needle, needle_len) == 0) return (char *)p;
    }
    return NULL;
}
size_t strlcpy(char *dst, const char *src, size_t size) {
    size_t len = strlen(src);
    if (size > 0) {
        size_t copy = len < size - 1 ? len : size - 1;
        memcpy(dst, src, copy);
        dst[copy] = 0;
    }
    return len;
}
size_t strlcat(char *dst, const char *src, size_t size) {
    size_t dst_len = strnlen(dst, size);
    size_t src_len = strlen(src);
    if (dst_len < size) {
        size_t room = size - dst_len - 1;
        size_t copy = src_len < room ? src_len : room;
        memcpy(dst + dst_len, src, copy);
        dst[dst_len + copy] = 0;
    }
    return dst_len + src_len;
}
void explicit_bzero(void *s, size_t n) {
    volatile unsigned char *p = s;
    while (n--) *p++ = 0;
}
int strerror_r(int errnum, char *buf, size_t buflen) {
    const char *text = strerror(errnum);
    if (strlen(text) + 1 > buflen) return ERANGE;
    strcpy(buf, text);
    return 0;
}
char *index(const char *s, int c) { return strchr(s, c); }
char *rindex(const char *s, int c) { return strrchr(s, c); }
void bzero(void *s, size_t n) { memset(s, 0, n); }
void bcopy(const void *src, void *dst, size_t n) { memmove(dst, src, n); }
int bcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
int isascii(int c) { return c >= 0 && c < 128; }
int toascii(int c) { return c & 0x7f; }
struct lock_record {
    int pid;
    short type;
    off_t start;
    off_t len;
};
static int lock_range_overlap(off_t a_start, off_t a_len, off_t b_start, off_t b_len) {
    off_t a_end = a_len == 0 ? (off_t)0x7fffffffffffffffLL : a_start + a_len;
    off_t b_end = b_len == 0 ? (off_t)0x7fffffffffffffffLL : b_start + b_len;
    return a_start < b_end && b_start < a_end;
}
static int lock_state_open(int fd, char *path, size_t size) {
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    snprintf(path, size, "/tmp/.japlock-%lu-%lu", (unsigned long)st.st_dev,
             (unsigned long)st.st_ino);
    int state_fd = open(path, O_RDWR | O_CREAT, 0600);
    if (state_fd < 0) return -1;
    char guard[160];
    snprintf(guard, sizeof(guard), "%s.guard", path);
    for (;;) {
        int guard_fd = open(guard, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (guard_fd >= 0) {
            char text[32];
            int len = snprintf(text, sizeof(text), "%d\n", (int)getpid());
            if (len > 0) write(guard_fd, text, (size_t)len);
            close(guard_fd);
            break;
        }
        if (errno != EEXIST) {
            close(state_fd);
            return -1;
        }
        int owner_fd = open(guard, O_RDONLY);
        if (owner_fd >= 0) {
            char text[32] = {0};
            ssize_t got = read(owner_fd, text, sizeof(text) - 1);
            close(owner_fd);
            if (got > 0) {
                pid_t owner = (pid_t)atoi(text);
                if (owner > 0 && kill(owner, 0) != 0 && errno == ESRCH) {
                    unlink(guard);
                    continue;
                }
            }
        }
        usleep(1000);
    }
    return state_fd;
}
static void lock_state_close(int state_fd, const char *path) {
    char guard[160];
    snprintf(guard, sizeof(guard), "%s.guard", path);
    close(state_fd);
    unlink(guard);
}
static int lock_records_read(int state_fd, struct lock_record *records, int max) {
    lseek(state_fd, 0, SEEK_SET);
    int count = 0;
    while (count < max) {
        ssize_t got = read(state_fd, &records[count], sizeof(struct lock_record));
        if (got != (ssize_t)sizeof(struct lock_record)) break;
        if (records[count].pid > 0 &&
            (records[count].pid == (int)getpid() ||
             kill((pid_t)records[count].pid, 0) == 0 || errno != ESRCH))
            count++;
    }
    return count;
}
static void lock_records_write(int state_fd, struct lock_record *records, int count) {
    lseek(state_fd, 0, SEEK_SET);
    if (count > 0)
        write(state_fd, records, (size_t)count * sizeof(struct lock_record));
    ftruncate(state_fd, (off_t)count * (off_t)sizeof(struct lock_record));
}
int __jap_fcntl_lock(int fd, int cmd, struct flock *lock) {
    if (!lock) {
        errno = EFAULT;
        return -1;
    }
    off_t start = lock->l_start;
    if (lock->l_whence == SEEK_CUR) {
        off_t current = lseek(fd, 0, SEEK_CUR);
        if (current < 0) return -1;
        start += current;
    } else if (lock->l_whence == SEEK_END) {
        struct stat st;
        if (fstat(fd, &st) != 0) return -1;
        start += (off_t)st.st_size;
    } else if (lock->l_whence != SEEK_SET) {
        errno = EINVAL;
        return -1;
    }
    for (;;) {
        char path[128];
        int state_fd = lock_state_open(fd, path, sizeof(path));
        if (state_fd < 0) return -1;
        struct lock_record records[128];
        int count = lock_records_read(state_fd, records, 128);
        struct lock_record *conflict = NULL;
        for (int i = 0; i < count; i++) {
            if (records[i].pid == (int)getpid()) continue;
            if (!lock_range_overlap(start, lock->l_len, records[i].start,
                                    records[i].len))
                continue;
            if (lock->l_type == F_RDLCK && records[i].type == F_RDLCK)
                continue;
            conflict = &records[i];
            break;
        }
        if (cmd == F_GETLK) {
            if (conflict) {
                lock->l_type = conflict->type;
                lock->l_whence = SEEK_SET;
                lock->l_start = conflict->start;
                lock->l_len = conflict->len;
                lock->l_pid = conflict->pid;
            } else {
                lock->l_type = F_UNLCK;
            }
            lock_records_write(state_fd, records, count);
            lock_state_close(state_fd, path);
            return 0;
        }
        if (conflict && lock->l_type != F_UNLCK) {
            lock_records_write(state_fd, records, count);
            lock_state_close(state_fd, path);
            if (cmd == F_SETLKW) {
                usleep(10000);
                continue;
            }
            errno = EAGAIN;
            return -1;
        }
        int kept = 0;
        for (int i = 0; i < count; i++) {
            if (records[i].pid == (int)getpid() &&
                lock_range_overlap(start, lock->l_len, records[i].start,
                                   records[i].len))
                continue;
            records[kept++] = records[i];
        }
        count = kept;
        if (lock->l_type != F_UNLCK) {
            if (count >= 128) {
                lock_records_write(state_fd, records, count);
                lock_state_close(state_fd, path);
                errno = ENOLCK;
                return -1;
            }
            records[count].pid = (int)getpid();
            records[count].type = lock->l_type;
            records[count].start = start;
            records[count].len = lock->l_len;
            count++;
        }
        lock_records_write(state_fd, records, count);
        lock_state_close(state_fd, path);
        return 0;
    }
}
int statfs(const char *path, struct statfs *buf) {
    struct statvfs vfs;
    if (statvfs(path, &vfs) != 0) return -1;
    memset(buf, 0, sizeof(*buf));
    buf->f_type = 0x4a41504f;
    buf->f_bsize = (unsigned int)vfs.f_bsize;
    buf->f_blocks = vfs.f_blocks;
    buf->f_bfree = vfs.f_bfree;
    buf->f_bavail = vfs.f_bavail;
    buf->f_files = vfs.f_files;
    buf->f_ffree = vfs.f_ffree;
    buf->f_namelen = (unsigned int)vfs.f_namemax;
    buf->f_frsize = (unsigned int)vfs.f_frsize;
    buf->f_flags = MNT_LOCAL;
    strcpy(buf->f_fstypename, "japos");
    strncpy(buf->f_mntonname, path, sizeof(buf->f_mntonname) - 1);
    return 0;
}
int fstatfs(int fd, struct statfs *buf) {
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    return statfs("/", buf);
}
pid_t vfork(void) { return fork(); }
void setbuffer(FILE *stream, char *buf, size_t size) {
    setvbuf(stream, buf, buf ? _IOFBF : _IONBF, size);
}
void *memalign(size_t alignment, size_t size) {
    void *ptr = NULL;
    if (posix_memalign(&ptr, alignment, size) != 0) return NULL;
    return ptr;
}
void *valloc(size_t size) { return memalign(4096, size); }
void *pvalloc(size_t size) {
    return memalign(4096, (size + 4095) & ~(size_t)4095);
}
size_t malloc_usable_size(void *ptr) {
    if (!ptr) return 0;
    if ((uintptr_t)ptr % 4096 == 0) {
        size_t *header = (size_t *)((char *)ptr - 4096);
        if (((int *)header)[3] == 0x4a41504f) return header[0] - 4096;
    }
    return ((size_t *)ptr)[-4];
}
struct tnode {
    const void *key;
    struct tnode *left;
    struct tnode *right;
};
void *tfind(const void *key, void *const *rootp,
            int (*compar)(const void *, const void *)) {
    struct tnode *node = *rootp;
    while (node) {
        int order = compar(key, node->key);
        if (order == 0) return node;
        node = order < 0 ? node->left : node->right;
    }
    return NULL;
}
void *tsearch(const void *key, void **rootp,
              int (*compar)(const void *, const void *)) {
    struct tnode **link = (struct tnode **)rootp;
    while (*link) {
        int order = compar(key, (*link)->key);
        if (order == 0) return *link;
        link = order < 0 ? &(*link)->left : &(*link)->right;
    }
    struct tnode *node = malloc(sizeof(*node));
    if (!node) return NULL;
    node->key = key;
    node->left = NULL;
    node->right = NULL;
    *link = node;
    return node;
}
static struct tnode *tdelete_node(struct tnode *node, const void *key,
                                  int (*compar)(const void *, const void *),
                                  void **removed) {
    if (!node) return NULL;
    int order = compar(key, node->key);
    if (order < 0) {
        node->left = tdelete_node(node->left, key, compar, removed);
        return node;
    }
    if (order > 0) {
        node->right = tdelete_node(node->right, key, compar, removed);
        return node;
    }
    *removed = node;
    if (!node->left) {
        struct tnode *right = node->right;
        return right;
    }
    if (!node->right) return node->left;
    struct tnode *successor = node->right;
    while (successor->left) successor = successor->left;
    node->key = successor->key;
    void *ignored = NULL;
    node->right = tdelete_node(node->right, successor->key, compar, &ignored);
    if (ignored) free(ignored);
    *removed = node;
    return node;
}
void *tdelete(const void *key, void **rootp,
              int (*compar)(const void *, const void *)) {
    void *removed = NULL;
    *rootp = tdelete_node(*rootp, key, compar, &removed);
    if (removed && removed != *rootp) {
    }
    return removed;
}
static void twalk_node(const struct tnode *node,
                       void (*action)(const void *, VISIT, int), int depth) {
    if (!node) return;
    if (!node->left && !node->right) {
        action(node, leaf, depth);
        return;
    }
    action(node, preorder, depth);
    twalk_node(node->left, action, depth + 1);
    action(node, postorder, depth);
    twalk_node(node->right, action, depth + 1);
    action(node, endorder, depth);
}
void twalk(const void *root, void (*action)(const void *, VISIT, int)) {
    twalk_node(root, action, 0);
}
void tdestroy(void *root, void (*free_node)(void *)) {
    struct tnode *node = root;
    if (!node) return;
    tdestroy(node->left, free_node);
    tdestroy(node->right, free_node);
    if (free_node) free_node((void *)node->key);
    free(node);
}
static ENTRY *hash_table;
static size_t hash_size;
int hcreate(size_t nel) {
    if (hash_table) return 0;
    hash_size = nel ? nel : 128;
    hash_table = calloc(hash_size, sizeof(ENTRY));
    return hash_table != NULL;
}
void hdestroy(void) {
    free(hash_table);
    hash_table = NULL;
    hash_size = 0;
}
ENTRY *hsearch(ENTRY item, ACTION action) {
    if (!hash_table) return NULL;
    unsigned long hash = 5381;
    for (const char *p = item.key; *p; p++)
        hash = hash * 33 + (unsigned char)*p;
    size_t index = hash % hash_size;
    for (size_t i = 0; i < hash_size; i++) {
        ENTRY *slot = &hash_table[(index + i) % hash_size];
        if (!slot->key) {
            if (action == FIND) return NULL;
            *slot = item;
            return slot;
        }
        if (strcmp(slot->key, item.key) == 0) return slot;
    }
    return NULL;
}
struct qelem {
    struct qelem *next;
    struct qelem *prev;
};
void insque(void *elem, void *pred) {
    struct qelem *e = elem;
    struct qelem *p = pred;
    if (!p) {
        e->next = e;
        e->prev = e;
        return;
    }
    e->next = p->next;
    e->prev = p;
    if (p->next) p->next->prev = e;
    p->next = e;
}
void remque(void *elem) {
    struct qelem *e = elem;
    if (e->prev) e->prev->next = e->next;
    if (e->next) e->next->prev = e->prev;
}
void *lfind(const void *key, const void *base, size_t *nmemb, size_t size,
            int (*compar)(const void *, const void *)) {
    for (size_t i = 0; i < *nmemb; i++) {
        void *elem = (char *)base + i * size;
        if (compar(key, elem) == 0) return elem;
    }
    return NULL;
}
void *lsearch(const void *key, void *base, size_t *nmemb, size_t size,
              int (*compar)(const void *, const void *)) {
    void *found = lfind(key, base, nmemb, size, compar);
    if (found) return found;
    void *elem = (char *)base + *nmemb * size;
    memcpy(elem, key, size);
    (*nmemb)++;
    return elem;
}
int getloadavg(double loadavg[], int nelem) {
    FILE *stream = fopen("/proc/loadavg", "r");
    if (!stream) {
        errno = 0;
        return -1;
    }
    char text[128];
    if (!fgets(text, sizeof(text), stream)) {
        fclose(stream);
        errno = 0;
        return -1;
    }
    fclose(stream);
    char *p = text;
    int count = 0;
    while (count < nelem && count < 3) {
        char *end = NULL;
        double value = strtod(p, &end);
        if (end == p) break;
        loadavg[count++] = value;
        p = end;
    }
    return count;
}
static char syslog_ident[64];
static int syslog_option;
static int syslog_mask = 0xff;
void openlog(const char *ident, int option, int facility) {
    (void)facility;
    syslog_option = option;
    if (ident) {
        strncpy(syslog_ident, ident, sizeof(syslog_ident) - 1);
        syslog_ident[sizeof(syslog_ident) - 1] = 0;
    } else {
        syslog_ident[0] = 0;
    }
}
void vsyslog(int priority, const char *fmt, va_list ap) {
    if (!(syslog_mask & (1 << (priority & 7)))) return;
    FILE *stream = fopen("/var/log/messages", "a");
    int close_stream = stream != NULL;
    if (!stream) stream = stderr;
    if (syslog_ident[0]) fprintf(stream, "%s", syslog_ident);
    if (syslog_option & LOG_PID) fprintf(stream, "[%d]", (int)getpid());
    if (syslog_ident[0]) fprintf(stream, ": ");
    vfprintf(stream, fmt, ap);
    fputc('\n', stream);
    if (close_stream) fclose(stream);
    else fflush(stream);
}
void syslog(int priority, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsyslog(priority, fmt, ap);
    va_end(ap);
}
void closelog(void) { syslog_ident[0] = 0; }
int setlogmask(int mask) {
    int old = syslog_mask;
    if (mask) syslog_mask = mask;
    return old;
}
int sysinfo(struct sysinfo *info) {
    if (!info) {
        errno = EFAULT;
        return -1;
    }
    memset(info, 0, sizeof(*info));
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) info->uptime = ts.tv_sec;
    unsigned long data[16];
    memset(data, 0, sizeof(data));
    if (__syscall(137, (long)"/", (long)data, 0, 0, 0, 0) == 0) {
        info->totalram = data[2] * 4096;
        info->freeram = data[3] * 4096;
    }
    info->mem_unit = 1;
    return 0;
}
int sync_file_range(int fd, off_t offset, off_t nbytes, unsigned int flags) {
    (void)offset;
    (void)nbytes;
    (void)flags;
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    sync();
    return 0;
}
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
int getnameinfo(const struct sockaddr *addr, socklen_t addrlen, char *host,
                socklen_t hostlen, char *serv, socklen_t servlen, int flags) {
    (void)addrlen;
    (void)flags;
    if (!addr) return EAI_FAIL;
    if (addr->sa_family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;
        if (host && hostlen > 0) {
            if (!inet_ntop(AF_INET, &sin->sin_addr, host, hostlen))
                return EAI_FAIL;
        }
        if (serv && servlen > 0)
            snprintf(serv, servlen, "%u", (unsigned)ntohs(sin->sin_port));
        return 0;
    }
    return EAI_FAMILY;
}
static struct servent servent_entry;
static char *servent_aliases[1];
struct servent *getservbyname(const char *name, const char *proto) {
    static const struct {
        const char *name;
        int port;
    } services[] = {
        {"ftp", 21}, {"ssh", 22}, {"telnet", 23}, {"smtp", 25},
        {"domain", 53}, {"http", 80}, {"pop3", 110}, {"imap", 143},
        {"https", 443}, {"git", 9418}, {NULL, 0},
    };
    for (int i = 0; services[i].name; i++) {
        if (strcmp(name, services[i].name) == 0) {
            servent_entry.s_name = (char *)services[i].name;
            servent_entry.s_aliases = servent_aliases;
            servent_entry.s_port = htons((unsigned short)services[i].port);
            servent_entry.s_proto = (char *)(proto ? proto : "tcp");
            return &servent_entry;
        }
    }
    return NULL;
}
struct servent *getservbyport(int port, const char *proto) {
    (void)proto;
    int host_port = ntohs((unsigned short)port);
    static const struct {
        const char *name;
        int port;
    } services[] = {
        {"ftp", 21}, {"ssh", 22}, {"telnet", 23}, {"smtp", 25},
        {"domain", 53}, {"http", 80}, {"pop3", 110}, {"imap", 143},
        {"https", 443}, {"git", 9418}, {NULL, 0},
    };
    for (int i = 0; services[i].name; i++) {
        if (services[i].port == host_port)
            return getservbyname(services[i].name, proto);
    }
    return NULL;
}
static struct itimerval itimer_state;
int getitimer(int which, struct itimerval *curr_value) {
    if (which != ITIMER_REAL) {
        errno = EINVAL;
        return -1;
    }
    if (curr_value) *curr_value = itimer_state;
    return 0;
}
int setitimer(int which, const struct itimerval *new_value,
              struct itimerval *old_value) {
    if (which != ITIMER_REAL || !new_value) {
        errno = EINVAL;
        return -1;
    }
    if (old_value) *old_value = itimer_state;
    itimer_state = *new_value;
    long seconds = new_value->it_value.tv_sec;
    if (seconds == 0 && new_value->it_value.tv_usec > 0) seconds = 1;
    alarm((unsigned int)seconds);
    return 0;
}
