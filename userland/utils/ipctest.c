#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/memfd.h>
#include <sys/mouse.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
static void check(int condition, const char *name) {
    if (condition) {
        printf("ipctest: %s ok\n", name);
    } else {
        printf("ipctest: %s FAILED errno=%d %s\n", name, errno, strerror(errno));
        failures++;
    }
    fflush(stdout);
}
static void fill_pattern(uint8_t *buf, size_t len, int seed) {
    for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)(seed + (int)i * 31);
}
static int pattern_ok(const uint8_t *buf, size_t len, int seed) {
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != (uint8_t)(seed + (int)i * 31)) return 0;
    }
    return 1;
}
static void test_pair(void) {
    int fds[2];
    check(ipc_pair(fds, IPC_CLOEXEC) == 0, "pair create");
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        static uint8_t buf[IPC_MAX_MESSAGE];
        for (;;) {
            ssize_t count = ipc_recv(fds[1], buf, sizeof(buf), 0);
            if (count == 0) _exit(0);
            if (count < 0) _exit(2);
            if (ipc_send(fds[1], buf, (size_t)count, 0) != count) _exit(3);
        }
    }
    close(fds[1]);
    static uint8_t out[IPC_MAX_MESSAGE];
    static uint8_t in[IPC_MAX_MESSAGE];
    size_t sizes[] = { 1, 100, 4096, IPC_MAX_MESSAGE };
    int ok = 1;
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        fill_pattern(out, sizes[i], (int)i + 1);
        if (ipc_send(fds[0], out, sizes[i], 0) != (ssize_t)sizes[i]) ok = 0;
        ssize_t count = ipc_recv(fds[0], in, sizeof(in), 0);
        if (count != (ssize_t)sizes[i] || !pattern_ok(in, sizes[i], (int)i + 1)) ok = 0;
    }
    check(ok, "pair ping-pong sizes 1..16384");
    check(write(fds[0], "boundary", 8) == 8, "write sends one message");
    memset(in, 0, sizeof(in));
    check(read(fds[0], in, sizeof(in)) == 8 && memcmp(in, "boundary", 8) == 0,
          "read receives one message");
    close(fds[0]);
    int status = 0;
    check(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "pair peer sees EOF and exits");
}
static void test_named(void) {
    int listen_fd = ipc_create("ipctest", IPC_PUBLIC);
    check(listen_fd >= 0, "named service create");
    check(ipc_create("ipctest", 0) < 0 && errno == EADDRINUSE, "duplicate service rejected");
    check(ipc_connect("ipctest-missing", IPC_NONBLOCK) < 0 && errno == ECONNREFUSED,
          "connect missing service refused");
    pid_t pid = fork();
    if (pid == 0) {
        int client = ipc_accept(listen_fd, 0);
        if (client < 0) _exit(2);
        char buf[64];
        pid_t sender = 0;
        ssize_t count = ipc_recv_from(client, buf, sizeof(buf), 0, &sender);
        if (count != 5 || memcmp(buf, "hello", 5) != 0 || sender != getppid()) _exit(3);
        if (ipc_send(client, "world", 5, 0) != 5) _exit(4);
        close(client);
        _exit(0);
    }
    int fd = ipc_connect("ipctest", 0);
    check(fd >= 0, "named service connect");
    struct pollfd pfd = { fd, POLLOUT, 0 };
    check(poll(&pfd, 1, 1000) == 1 && (pfd.revents & POLLOUT), "poll reports writable");
    check(ipc_send(fd, "hello", 5, 0) == 5, "named send");
    pfd.events = POLLIN;
    pfd.revents = 0;
    check(poll(&pfd, 1, 5000) == 1 && (pfd.revents & POLLIN), "poll reports readable");
    char buf[64];
    ssize_t count = ipc_recv(fd, buf, sizeof(buf), 0);
    check(count == 5 && memcmp(buf, "world", 5) == 0, "named reply");
    check(ipc_recv(fd, buf, sizeof(buf), 0) == 0, "named peer close is EOF");
    check(ipc_send(fd, "x", 1, 0) < 0 && errno == EPIPE, "send after close is EPIPE");
    close(fd);
    close(listen_fd);
    int status = 0;
    check(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "named server exits cleanly");
}
static void test_limits(void) {
    int fds[2];
    check(ipc_pair(fds, IPC_NONBLOCK) == 0, "nonblock pair create");
    char buf[64];
    check(ipc_recv(fds[0], buf, sizeof(buf), 0) < 0 && errno == EAGAIN,
          "empty nonblock recv is EAGAIN");
    static uint8_t big[IPC_MAX_MESSAGE + 1];
    check(ipc_send(fds[0], buf, 0, 0) < 0 && errno == EINVAL,
          "zero-length send is EINVAL");
    check(ipc_send(fds[0], big, sizeof(big), 0) < 0 && errno == EMSGSIZE,
          "oversized send is EMSGSIZE");
    check(ipc_send(fds[0], "0123456789", 10, 0) == 10, "small send for peek");
    check(ipc_recv(fds[1], buf, 4, 0) < 0 && errno == EMSGSIZE,
          "small recv buffer is EMSGSIZE");
    memset(buf, 0, sizeof(buf));
    check(ipc_recv(fds[1], buf, sizeof(buf), IPC_MSG_PEEK) == 10 &&
          memcmp(buf, "0123456789", 10) == 0, "peek keeps message");
    check(ipc_recv(fds[1], buf, sizeof(buf), 0) == 10, "message still there after peek");
    int sent = 0;
    while (ipc_send(fds[0], "q", 1, 0) == 1) sent++;
    check(sent == IPC_QUEUE_MESSAGES && errno == EAGAIN, "full queue is EAGAIN");
    int drained = 0;
    while (ipc_recv(fds[1], buf, sizeof(buf), 0) == 1) drained++;
    check(drained == IPC_QUEUE_MESSAGES, "queue drains completely");
    close(fds[0]);
    close(fds[1]);
}
static void test_memfd_basic(void) {
    check(memfd_create("bad-flags", 2) < 0 && errno == EINVAL,
          "memfd unknown flags rejected");
    int fd = memfd_create("ipctest-basic", MFD_CLOEXEC);
    check(fd >= 0, "memfd create");
    if (fd < 0) return;
    struct stat st;
    check(fstat(fd, &st) == 0 && st.st_size == 0, "memfd initial size is zero");
    check(ftruncate(fd, 8192) == 0, "memfd ftruncate grows");
    check(fstat(fd, &st) == 0 && st.st_size == 8192, "memfd fstat shows size");
    check(ftruncate(fd, (off_t)MEMFD_MAX_SIZE + 4096) < 0 && errno == EFBIG,
          "memfd ftruncate over 32 MiB rejected");
    check(write(fd, "hello-memfd", 11) == 11, "memfd write");
    check(lseek(fd, 0, SEEK_SET) == 0, "memfd lseek set");
    char buf[32];
    memset(buf, 0, sizeof(buf));
    check(read(fd, buf, 11) == 11 && memcmp(buf, "hello-memfd", 11) == 0,
          "memfd read back");
    check(lseek(fd, 0, SEEK_END) == 8192, "memfd lseek end");
    check(write(fd, "tail", 4) == 4, "memfd write extends");
    check(fstat(fd, &st) == 0 && st.st_size == 8196, "memfd size after extend");
    check(ftruncate(fd, 8192) == 0, "memfd ftruncate shrinks");
    check(mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0) == MAP_FAILED &&
          errno == EACCES, "memfd mmap PROT_EXEC rejected");
    check(mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 8192) == MAP_FAILED,
          "memfd mmap at end rejected");
    check(mmap(NULL, 8192, PROT_READ, MAP_SHARED, fd, 4096) == MAP_FAILED,
          "memfd mmap beyond object rejected");
    check(mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 1) == MAP_FAILED &&
          errno == EINVAL, "memfd mmap unaligned offset rejected");
    uint8_t *priv = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    check(priv != MAP_FAILED && memcmp(priv, "hello-memfd", 11) == 0,
          "memfd MAP_PRIVATE copies content");
    if (priv != MAP_FAILED) {
        priv[0] = 'X';
        check(mprotect(priv, 4096, PROT_READ | PROT_EXEC) < 0 && errno == EACCES,
              "memfd mprotect PROT_EXEC rejected");
        munmap(priv, 4096);
    }
    memset(buf, 0, sizeof(buf));
    check(lseek(fd, 0, SEEK_SET) == 0 && read(fd, buf, 11) == 11 &&
          memcmp(buf, "hello-memfd", 11) == 0, "memfd private write stays private");
    close(fd);
}
static void test_memfd_shared_fork(void) {
    int fd = memfd_create("ipctest-shared", MFD_CLOEXEC);
    check(fd >= 0 && ftruncate(fd, 4096) == 0, "shared memfd setup");
    if (fd < 0) return;
    uint8_t *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check(shared != MAP_FAILED, "memfd MAP_SHARED mmap");
    if (shared == MAP_FAILED) {
        close(fd);
        return;
    }
    memcpy(shared, "parent-data", 11);
    shared[4095] = 'P';
    pid_t pid = fork();
    if (pid == 0) {
        if (memcmp(shared, "parent-data", 11) != 0) _exit(2);
        shared[0] = 'C';
        shared[4095] = 'Z';
        _exit(0);
    }
    int status = 0;
    check(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
          WEXITSTATUS(status) == 0, "shared child ran");
    check(shared[0] == 'C' && shared[4095] == 'Z',
          "shared writes visible after fork without COW");
    check(mprotect(shared, 4096, PROT_READ) == 0, "shared mprotect read");
    check(mprotect(shared, 4096, PROT_READ | PROT_WRITE) == 0,
          "shared mprotect write again");
    shared[1] = 'Q';
    char buf[16];
    memset(buf, 0, sizeof(buf));
    check(lseek(fd, 0, SEEK_SET) == 0 && read(fd, buf, 11) == 11 && buf[1] == 'Q',
          "shared write visible through fd");
    munmap(shared, 4096);
    pid = fork();
    if (pid == 0) {
        uint8_t *child_map = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (child_map == MAP_FAILED) _exit(2);
        child_map[2] = 'R';
        munmap(child_map, 4096);
        close(fd);
        _exit(0);
    }
    status = 0;
    check(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
          WEXITSTATUS(status) == 0, "shared child mmap ran");
    uint8_t *again = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
    check(again != MAP_FAILED && again[2] == 'R',
          "shared write visible in later mapping");
    if (again != MAP_FAILED) munmap(again, 4096);
    close(fd);
}
static void test_ipc_fd_pass(void) {
    int fds[2];
    check(ipc_pair(fds, IPC_CLOEXEC) == 0, "fd pass pair create");
    int memfd = memfd_create("ipctest-pass", MFD_CLOEXEC);
    check(memfd >= 0 && ftruncate(memfd, 4096) == 0, "fd pass memfd setup");
    if (memfd < 0) return;
    uint8_t *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
    check(shared != MAP_FAILED, "fd pass sender mmap");
    if (shared == MAP_FAILED) return;
    memcpy(shared, "frame-data", 10);
    check(ipc_send_fd(fds[0], "bad", 3, 0, fds[0]) < 0 && errno == EINVAL,
          "passing non-memfd fd rejected");
    check(ipc_send_fd(fds[0], "bad", 3, 0, 0) < 0 && errno == EINVAL,
          "passing stdin rejected");
    check(ipc_send_fd(fds[0], "fd", 2, 0, memfd) == 2, "ipc_send_fd queues memfd");
    munmap(shared, 4096);
    close(memfd);
    char buf[64];
    int out_fd = -2;
    pid_t sender = 0;
    memset(buf, 0, sizeof(buf));
    check(ipc_recv_fd(fds[1], buf, sizeof(buf), IPC_MSG_PEEK, &out_fd, &sender) == 2 &&
          out_fd == -1 && sender == getpid(), "peek does not install fd");
    check(ipc_recv_fd(fds[1], buf, sizeof(buf), 0, &out_fd, &sender) == 2 &&
          memcmp(buf, "fd", 2) == 0 && out_fd >= 0 && sender == getpid(),
          "ipc_recv_fd installs fd after sender closed it");
    if (out_fd < 0) return;
    uint8_t *received = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, out_fd, 0);
    check(received != MAP_FAILED && memcmp(received, "frame-data", 10) == 0,
          "passed memfd content visible");
    if (received != MAP_FAILED) {
        memcpy(received, "back-data!", 10);
        munmap(received, 4096);
    }
    memset(buf, 0, sizeof(buf));
    check(lseek(out_fd, 0, SEEK_SET) == 0 && read(out_fd, buf, 10) == 10 &&
          memcmp(buf, "back-data!", 10) == 0, "passed memfd write visible through fd");
    check(ipc_send(fds[0], "plain", 5, 0) == 5, "plain send for recv_fd");
    memset(buf, 0, sizeof(buf));
    int plain_out = -2;
    check(ipc_recv_fd(fds[1], buf, sizeof(buf), 0, &plain_out, &sender) == 5 &&
          plain_out == -1, "recv_fd without fd gives out_fd -1");
    check(ipc_send_fd(fds[0], "drop", 4, 0, out_fd) == 4, "send fd for plain recv");
    memset(buf, 0, sizeof(buf));
    check(ipc_recv(fds[1], buf, sizeof(buf), 0) == 4 &&
          memcmp(buf, "drop", 4) == 0, "plain recv discards passed fd");
    check(ipc_send_fd(fds[0], "keep", 4, 0, out_fd) == 4, "send fd for small buffer");
    int kept_fd = -2;
    check(ipc_recv_fd(fds[1], buf, 2, 0, &kept_fd, &sender) < 0 &&
          errno == EMSGSIZE, "small recv_fd buffer is EMSGSIZE");
    memset(buf, 0, sizeof(buf));
    check(ipc_recv_fd(fds[1], buf, sizeof(buf), 0, &kept_fd, &sender) == 4 &&
          kept_fd >= 0, "fd message kept after EMSGSIZE");
    if (kept_fd >= 0) close(kept_fd);
    check(ipc_send_fd(fds[0], "null", 4, 0, out_fd) == 4, "send fd for NULL out_fd");
    memset(buf, 0, sizeof(buf));
    check(ipc_recv_fd(fds[1], buf, sizeof(buf), 0, NULL, NULL) == 4 &&
          memcmp(buf, "null", 4) == 0, "recv_fd NULL out_fd discards fd");
    close(out_fd);
    close(fds[0]);
    close(fds[1]);
}
static void test_ipc_fd_table_full(void) {
    int fds[2];
    check(ipc_pair(fds, 0) == 0, "table full pair create");
    int memfd = memfd_create("ipctest-full", 0);
    check(memfd >= 0 && ftruncate(memfd, 4096) == 0, "table full memfd setup");
    if (memfd < 0) return;
    check(ipc_send_fd(fds[0], "full", 4, 0, memfd) == 4, "table full send fd");
    int held[64];
    int held_count = 0;
    for (;;) {
        int dup_fd = dup(memfd);
        if (dup_fd < 0) break;
        if (held_count < 64) held[held_count++] = dup_fd;
    }
    check(errno == EMFILE, "fd table filled");
    char buf[64];
    int out_fd = -2;
    pid_t sender = 0;
    check(ipc_recv_fd(fds[1], buf, sizeof(buf), IPC_MSG_DONTWAIT, &out_fd, &sender) < 0 &&
          errno == EMFILE, "recv_fd with full table is EMFILE");
    if (held_count > 0) close(held[--held_count]);
    memset(buf, 0, sizeof(buf));
    check(ipc_recv_fd(fds[1], buf, sizeof(buf), 0, &out_fd, &sender) == 4 &&
          memcmp(buf, "full", 4) == 0 && out_fd >= 0,
          "message kept after EMFILE and delivered later");
    if (out_fd >= 0) close(out_fd);
    for (int i = 0; i < held_count; i++) close(held[i]);
    close(memfd);
    close(fds[0]);
    close(fds[1]);
}
static void test_mmap_protection(void) {
    uint8_t *priv = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(priv != MAP_FAILED, "anon private mmap");
    if (priv == MAP_FAILED) return;
    priv[0] = 'A';
    pid_t pid = fork();
    if (pid == 0) {
        if (mprotect(priv, 4096, PROT_READ) != 0) _exit(2);
        if (mprotect(priv, 4096, PROT_READ | PROT_WRITE) != 0) _exit(3);
        priv[0] = 'B';
        _exit(0);
    }
    int status = 0;
    check(waitpid(pid, &status, 0) == pid && WEXITSTATUS(status) == 0,
          "cow mprotect child ran");
    check(priv[0] == 'A', "cow page stays private across mprotect cycle");
    munmap(priv, 4096);
    uint8_t *readonly = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(readonly != MAP_FAILED, "anon readonly mmap");
    if (readonly == MAP_FAILED) return;
    pid = fork();
    if (pid == 0) {
        if (mprotect(readonly, 4096, PROT_READ | PROT_WRITE) != 0) _exit(2);
        readonly[0] = 'C';
        _exit(0);
    }
    status = 0;
    check(waitpid(pid, &status, 0) == pid && WEXITSTATUS(status) == 0,
          "readonly cow child ran");
    check(readonly[0] == 0, "readonly page copied before child write");
    munmap(readonly, 4096);
    uint8_t *anon_shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    check(anon_shared != MAP_FAILED, "anon shared mmap");
    if (anon_shared == MAP_FAILED) return;
    pid = fork();
    if (pid == 0) {
        anon_shared[0] = 'S';
        _exit(0);
    }
    status = 0;
    check(waitpid(pid, &status, 0) == pid && anon_shared[0] == 'S',
          "anon shared write visible after fork");
    munmap(anon_shared, 4096);
    int fd = memfd_create("ipctest-fixed", MFD_CLOEXEC);
    check(fd >= 0 && ftruncate(fd, 8192) == 0, "fixed memfd setup");
    if (fd < 0) return;
    uint8_t *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check(shared != MAP_FAILED, "fixed shared mmap");
    if (shared == MAP_FAILED) return;
    shared[0] = 'F';
    uint8_t *hint = mmap(shared, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 4096);
    check(hint != MAP_FAILED && hint != shared && shared[0] == 'F',
          "mmap hint does not clobber existing mapping");
    if (hint != MAP_FAILED) munmap(hint, 4096);
    uint8_t *fixed = mmap(shared, 4096, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    check(fixed == shared, "MAP_FIXED replaces mapping");
    if (fixed != MAP_FAILED) {
        fixed[0] = 'X';
        munmap(fixed, 4096);
    }
    char buf[4];
    memset(buf, 0, sizeof(buf));
    check(lseek(fd, 0, SEEK_SET) == 0 && read(fd, buf, 1) == 1 && buf[0] == 'F',
          "replaced shared mapping released its reference");
    uint8_t *shrunk = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check(shrunk != MAP_FAILED, "shrink shared mmap");
    if (shrunk != MAP_FAILED) {
        shrunk[4096] = 'K';
        check(ftruncate(fd, 4096) == 0, "ftruncate shrink while mapped");
        close(fd);
        fd = -1;
        check(shrunk[4096] == 'K', "mapping survives shrink and close");
        shrunk[4096] = 'L';
        munmap(shrunk, 8192);
    }
    if (fd >= 0) close(fd);
    int fresh = memfd_create("ipctest-fresh", MFD_CLOEXEC);
    check(fresh >= 0 && ftruncate(fresh, 8192) == 0, "fresh memfd setup");
    if (fresh >= 0) {
        uint8_t *zeroed = mmap(NULL, 8192, PROT_READ, MAP_SHARED, fresh, 0);
        check(zeroed != MAP_FAILED && zeroed[0] == 0 && zeroed[4096] == 0,
              "recycled memfd pages are zeroed");
        if (zeroed != MAP_FAILED) munmap(zeroed, 8192);
        close(fresh);
    }
    check(memfd_create(NULL, 0) < 0 && errno == EFAULT, "memfd NULL name rejected");
}
static void test_memfd_exec(void) {
    int fd = memfd_create("ipctest-exec", 0);
    check(fd >= 0 && ftruncate(fd, 4096) == 0, "exec memfd setup");
    if (fd < 0) return;
    uint8_t *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check(shared != MAP_FAILED, "exec shared mmap");
    if (shared == MAP_FAILED) return;
    char fd_text[16];
    snprintf(fd_text, sizeof(fd_text), "%d", fd);
    pid_t pid = fork();
    if (pid == 0) {
        execl("/bin/ipctest", "ipctest", "memfd-exec", fd_text, (char *)NULL);
        _exit(2);
    }
    int status = 0;
    check(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
          WEXITSTATUS(status) == 0, "exec child ran");
    check(shared[3] == 'E', "memfd fd survives exec and write is visible");
    munmap(shared, 4096);
    close(fd);
}
static int test_mouse(void) {
    int fd = open("/dev/mouse", O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        printf("ipctest: cannot open /dev/mouse: %s\n", strerror(errno));
        return 1;
    }
    struct pollfd pfd = { fd, POLLIN, 0 };
    int ready = poll(&pfd, 1, 10000);
    if (ready <= 0 || !(pfd.revents & POLLIN)) {
        printf("ipctest: no mouse event within 10s\n");
        close(fd);
        return 1;
    }
    struct mouse_event events[16];
    ssize_t count = read(fd, events, sizeof(events));
    if (count < (ssize_t)sizeof(struct mouse_event)) {
        printf("ipctest: short mouse read %ld errno=%d\n", (long)count, errno);
        close(fd);
        return 1;
    }
    size_t total = (size_t)count / sizeof(struct mouse_event);
    for (size_t i = 0; i < total; i++) {
        printf("mouse-event x=%d y=%d dx=%d dy=%d buttons=%u wheel=%d time=%llu\n",
               events[i].x, events[i].y, events[i].dx, events[i].dy,
               events[i].buttons, events[i].wheel,
               (unsigned long long)events[i].time_ms);
    }
    fflush(stdout);
    close(fd);
    return 0;
}
int main(int argc, char **argv) {
    if (argc > 2 && strcmp(argv[1], "memfd-exec") == 0) {
        int fd = atoi(argv[2]);
        uint8_t *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (shared == MAP_FAILED) return 2;
        shared[3] = 'E';
        munmap(shared, 4096);
        close(fd);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "mouse") == 0) return test_mouse();
    if (argc > 1 && strcmp(argv[1], "mouse-denied") == 0) {
        setgroups(0, NULL);
        setgid(1000);
        setuid(1000);
        int fd = open("/dev/mouse", O_RDONLY | O_NONBLOCK);
        if (fd >= 0) {
            printf("ipctest: mouse open unexpectedly succeeded without video group\n");
            close(fd);
            return 1;
        }
        printf("ipctest: mouse denied without video group errno=%d\n", errno);
        return errno == EACCES ? 0 : 1;
    }
    test_pair();
    test_named();
    test_limits();
    test_memfd_basic();
    test_memfd_shared_fork();
    test_ipc_fd_pass();
    test_ipc_fd_table_full();
    test_mmap_protection();
    test_memfd_exec();
    if (failures) {
        printf("ipctest: %d failures\n", failures);
        return 1;
    }
    printf("ipctest: all tests passed\n");
    return 0;
}
