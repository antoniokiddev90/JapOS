#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/jdbg.h>
#include <sys/mount.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

int errno;
char **environ;
extern int main(int argc, char **argv, char **envp);
void __libc_init_stdio(void);
void __libc_flush_stdio(void);
static void (*atexit_handlers[32])(void);
static int atexit_count;
int atexit(void (*func)(void)) {
    if (atexit_count >= 32) return -1;
    atexit_handlers[atexit_count++] = func;
    return 0;
}
int __libc_start(int argc, char **argv, char **envp) {
    environ = envp;
    __libc_init_stdio();
    int result = main(argc, argv, envp);
    for (int i = atexit_count - 1; i >= 0; i--) atexit_handlers[i]();
    __libc_flush_stdio();
    return result;
}
long __syscall(long number, long a1, long a2, long a3, long a4, long a5, long a6) {
    long result;
    register long r10 __asm__("r10") = a4;
    register long r8 __asm__("r8") = a5;
    register long r9 __asm__("r9") = a6;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(number), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    if (result < 0 && result >= -4095) {
        errno = (int)-result;
        return -1;
    }
    return result;
}
#define SYS1(n, a) __syscall(n, (long)(a), 0, 0, 0, 0, 0)
#define SYS2(n, a, b) __syscall(n, (long)(a), (long)(b), 0, 0, 0, 0)
#define SYS3(n, a, b, c) __syscall(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define SYS4(n, a, b, c, d) __syscall(n, (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)
#define SYS5(n, a, b, c, d, e) __syscall(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), 0)
#define SYS6(n, a, b, c, d, e, f) __syscall(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))

ssize_t read(int fd, void *buf, size_t count) { return SYS3(0, fd, buf, count); }
ssize_t write(int fd, const void *buf, size_t count) { return SYS3(1, fd, buf, count); }
int open(const char *path, int flags, ...) {
    mode_t mode = 0666;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    return (int)SYS3(2, path, flags, mode);
}
int creat(const char *path, mode_t mode) { return open(path, O_WRONLY | O_CREAT | O_TRUNC, mode); }
int close(int fd) { return (int)SYS1(3, fd); }
int stat(const char *path, struct stat *buf) { return (int)SYS2(4, path, buf); }
int fstat(int fd, struct stat *buf) { return (int)SYS2(5, fd, buf); }
int lstat(const char *path, struct stat *buf) { return (int)SYS2(6, path, buf); }
off_t lseek(int fd, off_t offset, int whence) { return SYS3(8, fd, offset, whence); }
void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
    long result = SYS6(9, addr, length, prot, flags, fd, offset);
    return result == -1 ? MAP_FAILED : (void *)result;
}
int mprotect(void *addr, size_t length, int prot) { return (int)SYS3(10, addr, length, prot); }
int munmap(void *addr, size_t length) { return (int)SYS2(11, addr, length); }
int brk(void *addr) {
    long result = SYS1(12, addr);
    if (result == -1) return -1;
    return result == (long)addr || addr == NULL ? 0 : -1;
}
void *sbrk(long increment) {
    long current = SYS1(12, 0);
    if (increment == 0) return (void *)current;
    long result = SYS1(12, current + increment);
    if (result != current + increment) {
        errno = ENOMEM;
        return (void *)-1;
    }
    return (void *)current;
}
int sigaction(int signum, const struct sigaction *act, struct sigaction *oldact) {
    return (int)SYS3(13, signum, act, oldact);
}
int sigprocmask(int how, const sigset_t *set, sigset_t *oldset) {
    return (int)SYS3(14, how, set, oldset);
}
sighandler_t signal(int signum, sighandler_t handler) {
    struct sigaction action;
    struct sigaction old;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handler;
    if (sigaction(signum, &action, &old) != 0) return SIG_ERR;
    return old.sa_handler;
}
int ioctl(int fd, unsigned long request, ...) {
    va_list ap;
    va_start(ap, request);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    return (int)SYS3(16, fd, request, arg);
}
int access(const char *path, int mode) { return (int)SYS2(21, path, mode); }
int pipe(int pipefd[2]) { return (int)SYS1(22, pipefd); }
int sched_yield(void) { return (int)SYS1(24, 0); }
int dup(int oldfd) { return (int)SYS1(32, oldfd); }
int dup2(int oldfd, int newfd) { return (int)SYS2(33, oldfd, newfd); }
int nanosleep(const struct timespec *request, struct timespec *remain) {
    return (int)SYS2(35, request, remain);
}
unsigned int alarm(unsigned int seconds) { return (unsigned int)SYS1(37, seconds); }
pid_t getpid(void) { return (pid_t)SYS1(39, 0); }
pid_t fork(void) { return (pid_t)SYS1(57, 0); }
int execve(const char *path, char *const argv[], char *const envp[]) {
    return (int)SYS3(59, path, argv, envp);
}
int execv(const char *path, char *const argv[]) { return execve(path, argv, environ); }
int execl(const char *path, const char *arg, ...) {
    char *argv[64];
    int count = 0;
    va_list ap;
    va_start(ap, arg);
    argv[count++] = (char *)arg;
    while (count < 63) {
        char *next = va_arg(ap, char *);
        argv[count++] = next;
        if (!next) break;
    }
    va_end(ap);
    return execve(path, argv, environ);
}
int execvp(const char *file, char *const argv[]) {
    if (strchr(file, '/')) return execve(file, argv, environ);
    const char *path = getenv("PATH");
    if (!path || !*path) path = "/bin:/usr/bin";
    int saved_errno = ENOENT;
    const char *start = path;
    for (;;) {
        const char *colon = strchr(start, ':');
        size_t dir_len = colon ? (size_t)(colon - start) : strlen(start);
        char candidate[512];
        size_t file_len = strlen(file);
        if (dir_len == 0) {
            if (file_len + 3 <= sizeof(candidate)) {
                candidate[0] = '.';
                candidate[1] = '/';
                memcpy(candidate + 2, file, file_len + 1);
                execve(candidate, argv, environ);
                if (errno != ENOENT && errno != ENOTDIR) saved_errno = errno;
            }
        } else if (dir_len + 1 + file_len + 1 <= sizeof(candidate)) {
            memcpy(candidate, start, dir_len);
            candidate[dir_len] = '/';
            memcpy(candidate + dir_len + 1, file, file_len + 1);
            execve(candidate, argv, environ);
            if (errno != ENOENT && errno != ENOTDIR) saved_errno = errno;
        }
        if (!colon) break;
        start = colon + 1;
    }
    errno = saved_errno;
    return -1;
}
int execlp(const char *file, const char *arg, ...) {
    char *argv[64];
    int count = 0;
    va_list ap;
    va_start(ap, arg);
    argv[count++] = (char *)arg;
    while (count < 63) {
        char *next = va_arg(ap, char *);
        argv[count++] = next;
        if (!next) break;
    }
    va_end(ap);
    return execvp(file, argv);
}
void _exit(int status) {
    SYS1(60, status);
    for (;;) {
    }
}
void exit(int status) {
    for (int i = atexit_count - 1; i >= 0; i--) atexit_handlers[i]();
    __libc_flush_stdio();
    _exit(status);
}
void abort(void) {
    raise(SIGABRT);
    _exit(134);
}
pid_t waitpid(pid_t pid, int *status, int options) {
    return (pid_t)SYS3(61, pid, status, options);
}
pid_t wait(int *status) { return waitpid(-1, status, 0); }
int kill(pid_t pid, int sig) { return (int)SYS2(62, pid, sig); }
int raise(int sig) { return kill(getpid(), sig); }
int uname(struct utsname *buf) { return (int)SYS1(63, buf); }
int __jap_fcntl_lock(int fd, int cmd, void *lock);
int fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    long arg = va_arg(ap, long);
    va_end(ap);
    if (cmd == 5 || cmd == 6 || cmd == 7)
        return __jap_fcntl_lock(fd, cmd, (void *)arg);
    return (int)SYS3(72, fd, cmd, arg);
}
int truncate(const char *path, off_t length) { return (int)SYS2(76, path, length); }
int ftruncate(int fd, off_t length) { return (int)SYS2(77, fd, length); }
char *getcwd(char *buf, size_t size) {
    long result = SYS2(79, buf, size);
    return result == -1 ? NULL : buf;
}
int chdir(const char *path) { return (int)SYS1(80, path); }
int rename(const char *oldpath, const char *newpath) { return (int)SYS2(82, oldpath, newpath); }
int mkdir(const char *path, mode_t mode) { return (int)SYS2(83, path, mode); }
int rmdir(const char *path) { return (int)SYS1(84, path); }
int link(const char *oldpath, const char *newpath) { return (int)SYS2(86, oldpath, newpath); }
int unlink(const char *path) { return (int)SYS1(87, path); }
int symlink(const char *target, const char *path) { return (int)SYS2(88, target, path); }
ssize_t readlink(const char *path, char *buf, size_t size) { return SYS3(89, path, buf, size); }
int chmod(const char *path, mode_t mode) { return (int)SYS2(90, path, mode); }
int fchmod(int fd, mode_t mode) { return (int)SYS2(91, fd, mode); }
int chown(const char *path, uid_t uid, gid_t gid) { return (int)SYS3(92, path, uid, gid); }
int fchown(int fd, uid_t uid, gid_t gid) { return (int)SYS3(93, fd, uid, gid); }
uid_t getuid(void) { return (uid_t)SYS1(102, 0); }
gid_t getgid(void) { return (gid_t)SYS1(104, 0); }
int setuid(uid_t uid) { return (int)SYS1(105, uid); }
int setgid(gid_t gid) { return (int)SYS1(106, gid); }
uid_t geteuid(void) { return (uid_t)SYS1(107, 0); }
gid_t getegid(void) { return (gid_t)SYS1(108, 0); }
int getgroups(int size, gid_t list[]) { return (int)SYS2(115, size, list); }
int setgroups(size_t size, const gid_t *list) { return (int)SYS2(116, size, list); }
int setpgid(pid_t pid, pid_t pgid) { return (int)SYS2(109, pid, pgid); }
pid_t getppid(void) { return (pid_t)SYS1(110, 0); }
pid_t setsid(void) { return (pid_t)SYS1(112, 0); }
pid_t getpgid(pid_t pid) { return (pid_t)SYS1(121, pid); }
void sync(void) { SYS1(162, 0); }
int mount(const char *source, const char *target, const char *type, unsigned long flags, const void *data) {
    return (int)SYS6(165, source, target, type, flags, data, 0);
}
int umount2(const char *target, int flags) { return (int)SYS2(166, target, flags); }
int umount(const char *target) { return umount2(target, 0); }
int pivot_root(const char *new_root, const char *put_old) {
    return (int)SYS2(155, new_root, put_old);
}
int clock_gettime(int clock_id, struct timespec *ts) { return (int)SYS2(228, clock_id, ts); }
ssize_t getrandom(void *buffer, size_t length, unsigned int flags) {
    return SYS3(318, buffer, length, flags);
}
unsigned int sleep(unsigned int seconds) {
    struct timespec request = { (time_t)seconds, 0 };
    return nanosleep(&request, NULL) == 0 ? 0 : seconds;
}
int usleep(unsigned int usec) {
    struct timespec request = { (time_t)(usec / 1000000), (long)(usec % 1000000) * 1000 };
    return nanosleep(&request, NULL);
}
int isatty(int fd) {
    struct stat st;
    if (fstat(fd, &st) != 0) return 0;
    return S_ISCHR(st.st_mode);
}
int tcgetattr(int fd, struct termios *termios) {
    if (ioctl(fd, TCGETS, termios) != 0) return -1;
    if (termios->c_cflag == 0) termios->c_cflag = B38400 | CS8 | CREAD | CLOCAL;
    if (termios->c_iflag == 0) termios->c_iflag = ICRNL | IXON;
    if (termios->c_oflag == 0) termios->c_oflag = OPOST | ONLCR;
    if (termios->c_cc[VINTR] == 0) {
        termios->c_cc[VINTR] = 3;
        termios->c_cc[VQUIT] = 28;
        termios->c_cc[VERASE] = 127;
        termios->c_cc[VKILL] = 21;
        termios->c_cc[VEOF] = 4;
        termios->c_cc[VMIN] = 1;
        termios->c_cc[VTIME] = 0;
        termios->c_cc[VSTART] = 17;
        termios->c_cc[VSTOP] = 19;
        termios->c_cc[VSUSP] = 26;
        termios->c_cc[VREPRINT] = 18;
        termios->c_cc[VDISCARD] = 15;
        termios->c_cc[VWERASE] = 23;
        termios->c_cc[VLNEXT] = 22;
    }
    return 0;
}
int tcsetattr(int fd, int action, const struct termios *termios) {
    (void)action;
    return ioctl(fd, TCSETS, termios);
}
int pause(void) {
    for (;;) {
        struct timespec request = { 3600, 0 };
        if (nanosleep(&request, NULL) != 0) return -1;
    }
}
long jdbg(int request, pid_t pid, unsigned long addr, void *buf, size_t len) {
    return SYS5(540, request, pid, addr, buf, len);
}
