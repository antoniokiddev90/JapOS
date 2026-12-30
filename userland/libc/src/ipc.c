#include <sys/ipc.h>

long __syscall(long number, long a1, long a2, long a3, long a4, long a5, long a6);
int ipc_create(const char *name, int flags) {
    return (int)__syscall(500, (long)name, flags, 0, 0, 0, 0);
}
int ipc_connect(const char *name, int flags) {
    return (int)__syscall(501, (long)name, flags, 0, 0, 0, 0);
}
int ipc_accept(int listen_fd, int flags) {
    return (int)__syscall(502, listen_fd, flags, 0, 0, 0, 0);
}
int ipc_pair(int fds[2], int flags) {
    return (int)__syscall(503, (long)fds, flags, 0, 0, 0, 0);
}
ssize_t ipc_send(int fd, const void *buf, size_t len, int flags) {
    return __syscall(504, fd, (long)buf, (long)len, flags, 0, 0);
}
ssize_t ipc_recv(int fd, void *buf, size_t len, int flags) {
    return __syscall(505, fd, (long)buf, (long)len, flags, 0, 0);
}
ssize_t ipc_recv_from(int fd, void *buf, size_t len, int flags, pid_t *sender_pid) {
    return __syscall(505, fd, (long)buf, (long)len, flags, (long)sender_pid, 0);
}
ssize_t ipc_send_fd(int fd, const void *buf, size_t len, int flags, int pass_fd) {
    return __syscall(506, fd, (long)buf, (long)len, flags, pass_fd, 0);
}
ssize_t ipc_recv_fd(int fd, void *buf, size_t len, int flags, int *out_fd,
                    pid_t *sender_pid) {
    return __syscall(507, fd, (long)buf, (long)len, flags, (long)out_fd,
                     (long)sender_pid);
}
