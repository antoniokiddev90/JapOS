#ifndef SYS_IPC_H
#define SYS_IPC_H
#include <stddef.h>
#include <sys/types.h>

#define IPC_MAX_NAME 63
#define IPC_MAX_MESSAGE 16384
#define IPC_QUEUE_MESSAGES 32
#define IPC_QUEUE_BYTES 262144
#define IPC_BACKLOG 16
#define IPC_NONBLOCK 1
#define IPC_CLOEXEC 2
#define IPC_PUBLIC 4
#define IPC_MSG_DONTWAIT 1
#define IPC_MSG_PEEK 2

int ipc_create(const char *name, int flags);
int ipc_connect(const char *name, int flags);
int ipc_accept(int listen_fd, int flags);
int ipc_pair(int fds[2], int flags);
ssize_t ipc_send(int fd, const void *buf, size_t len, int flags);
ssize_t ipc_recv(int fd, void *buf, size_t len, int flags);
ssize_t ipc_recv_from(int fd, void *buf, size_t len, int flags, pid_t *sender_pid);
ssize_t ipc_send_fd(int fd, const void *buf, size_t len, int flags, int pass_fd);
ssize_t ipc_recv_fd(int fd, void *buf, size_t len, int flags, int *out_fd,
                    pid_t *sender_pid);
#endif
