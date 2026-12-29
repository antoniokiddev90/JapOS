#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/mouse.h>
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
    if (failures) {
        printf("ipctest: %d failures\n", failures);
        return 1;
    }
    printf("ipctest: all tests passed\n");
    return 0;
}
