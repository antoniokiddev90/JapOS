#ifndef UNISTD_H
#define UNISTD_H
#include <stddef.h>
#include <sys/types.h>
#define _POSIX_VERSION 200809L
#define _POSIX2_VERSION 200809L
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4
ssize_t read(int fd, void *buf, size_t count);
ssize_t write(int fd, const void *buf, size_t count);
int close(int fd);
off_t lseek(int fd, off_t offset, int whence);
int dup(int oldfd);
int dup2(int oldfd, int newfd);
int pipe(int pipefd[2]);
pid_t fork(void);
int execve(const char *path, char *const argv[], char *const envp[]);
int execv(const char *path, char *const argv[]);
int execl(const char *path, const char *arg, ...);
int execvp(const char *file, char *const argv[]);
int execlp(const char *file, const char *arg, ...);
pid_t getpid(void);
pid_t getppid(void);
uid_t getuid(void);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
int getgroups(int size, gid_t list[]);
int setgroups(size_t size, const gid_t *list);
int setuid(uid_t uid);
int setgid(gid_t gid);
pid_t setsid(void);
int setpgid(pid_t pid, pid_t pgid);
pid_t getpgid(pid_t pid);
int chdir(const char *path);
char *getcwd(char *buf, size_t size);
int unlink(const char *path);
int rmdir(const char *path);
int symlink(const char *target, const char *path);
ssize_t readlink(const char *path, char *buf, size_t size);
int link(const char *oldpath, const char *newpath);
int access(const char *path, int mode);
int truncate(const char *path, off_t length);
int ftruncate(int fd, off_t length);
int isatty(int fd);
int ioctl(int fd, unsigned long request, ...);
void *sbrk(long increment);
int brk(void *addr);
void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
int munmap(void *addr, size_t length);
int mprotect(void *addr, size_t length, int prot);
unsigned int sleep(unsigned int seconds);
int usleep(unsigned int usec);
int sched_yield(void);
void sync(void);
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_SHARED 1
#define MAP_PRIVATE 2
#define MAP_FIXED 16
#define MAP_ANONYMOUS 32
#define MAP_FAILED ((void *)-1)
ssize_t pread(int fd, void *buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
int fsync(int fd);
int fdatasync(int fd);
int gethostname(char *name, size_t len);
int sethostname(const char *name, size_t len);
char *ttyname(int fd);
int ttyname_r(int fd, char *buf, size_t buflen);
char *getlogin(void);
int getlogin_r(char *buf, size_t buflen);
pid_t getpgrp(void);
int setpgrp(void);
pid_t tcgetpgrp(int fd);
int tcsetpgrp(int fd, pid_t pgrp);
int nice(int inc);
long sysconf(int name);
long pathconf(const char *path, int name);
long fpathconf(int fd, int name);
size_t confstr(int name, char *buf, size_t len);
int getpagesize(void);
int getdtablesize(void);
int fchdir(int fd);
int lchown(const char *path, uid_t uid, gid_t gid);
int chroot(const char *path);
int lockf(int fd, int cmd, off_t len);
#define F_ULOCK 0
#define F_LOCK 1
#define F_TLOCK 2
#define F_TEST 3
#define _SC_ARG_MAX 0
#define _SC_CHILD_MAX 1
#define _SC_HOST_NAME_MAX 2
#define _SC_LOGIN_NAME_MAX 3
#define _SC_CLK_TCK 4
#define _SC_OPEN_MAX 5
#define _SC_PAGESIZE 6
#define _SC_PAGE_SIZE 6
#define _SC_RE_DUP_MAX 7
#define _SC_STREAM_MAX 8
#define _SC_SYMLOOP_MAX 9
#define _SC_TTY_NAME_MAX 10
#define _SC_TZNAME_MAX 11
#define _SC_VERSION 12
#define _SC_NPROCESSORS_CONF 13
#define _SC_NPROCESSORS_ONLN 14
#define _SC_PHYS_PAGES 15
#define _SC_AVPHYS_PAGES 16
#define _SC_GETPW_R_SIZE_MAX 17
#define _SC_GETGR_R_SIZE_MAX 18
#define _PC_LINK_MAX 0
#define _PC_MAX_CANON 1
#define _PC_MAX_INPUT 2
#define _PC_NAME_MAX 3
#define _PC_PATH_MAX 4
#define _PC_PIPE_BUF 5
#define _PC_CHOWN_RESTRICTED 6
#define _PC_NO_TRUNC 7
#define _PC_VDISABLE 8
#define _PC_SYNC_IO 9
#define _CS_PATH 0
extern char *optarg;
extern int optind;
extern int opterr;
extern int optopt;
int getopt(int argc, char *const argv[], const char *optstring);
pid_t vfork(void);
#endif
