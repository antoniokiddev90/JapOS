#include "kernel.h"

#define PIPE_SIZE 65536
struct pipe {
    uint8_t buffer[PIPE_SIZE];
    size_t head;
    size_t tail;
    size_t count;
    int readers;
    int writers;
    struct task *reader_waiter;
    struct task *writer_waiter;
};
struct pipe_info {
    struct pipe *pipe;
    int is_write;
};
static const struct inode_ops pipe_ops;
static void pipe_wake(struct task **waiter) {
    if (*waiter && (*waiter)->state == TASK_BLOCKED) (*waiter)->state = TASK_READY;
}
static int pipe_read(struct file *f, void *buf, size_t len) {
    struct pipe_info *info = f->inode->private;
    struct pipe *pipe = info->pipe;
    uint8_t *out = buf;
    for (;;) {
        if (pipe->count > 0) {
            size_t count = len < pipe->count ? len : pipe->count;
            for (size_t i = 0; i < count; i++) {
                out[i] = pipe->buffer[pipe->head];
                pipe->head = (pipe->head + 1) % PIPE_SIZE;
            }
            pipe->count -= count;
            pipe_wake(&pipe->writer_waiter);
            return (int)count;
        }
        if (pipe->writers == 0) return 0;
        if (current_task && (current_task->pending & ~current_task->blocked)) return -EINTR;
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        pipe->reader_waiter = current_task;
        current_task->state = TASK_BLOCKED;
        schedule();
        pipe->reader_waiter = NULL;
    }
}
static int pipe_write(struct file *f, const void *buf, size_t len) {
    struct pipe_info *info = f->inode->private;
    struct pipe *pipe = info->pipe;
    const uint8_t *in = buf;
    size_t done = 0;
    while (done < len) {
        if (pipe->readers == 0) {
            if (current_task) signal_send(current_task, SIGPIPE);
            return done ? (int)done : -EPIPE;
        }
        if (pipe->count < PIPE_SIZE) {
            size_t space = PIPE_SIZE - pipe->count;
            size_t chunk = len - done < space ? len - done : space;
            for (size_t i = 0; i < chunk; i++) {
                pipe->buffer[pipe->tail] = in[done + i];
                pipe->tail = (pipe->tail + 1) % PIPE_SIZE;
            }
            pipe->count += chunk;
            done += chunk;
            pipe_wake(&pipe->reader_waiter);
            continue;
        }
        if (f->flags & O_NONBLOCK) return done ? (int)done : -EAGAIN;
        pipe->writer_waiter = current_task;
        current_task->state = TASK_BLOCKED;
        schedule();
        pipe->writer_waiter = NULL;
    }
    return (int)done;
}
static int pipe_poll(struct file *f, int events) {
    struct pipe_info *info = f->inode->private;
    struct pipe *pipe = info->pipe;
    int result = 0;
    if (!info->is_write && (events & 0x001) && (pipe->count > 0 || pipe->writers == 0))
        result |= 0x001;
    if (info->is_write && (events & 0x004) && pipe->readers > 0 && pipe->count < PIPE_SIZE)
        result |= 0x004;
    if (info->is_write && pipe->readers == 0) result |= 0x008;
    if (!info->is_write && pipe->writers == 0 && pipe->count == 0) result |= 0x010;
    return result;
}
static void pipe_release(struct inode *inode) {
    struct pipe_info *info = inode->private;
    struct pipe *pipe = info->pipe;
    if (info->is_write) {
        pipe->writers--;
        pipe_wake(&pipe->reader_waiter);
    } else {
        pipe->readers--;
        pipe_wake(&pipe->writer_waiter);
    }
    kfree(info);
    if (pipe->readers == 0 && pipe->writers == 0) kfree(pipe);
    kfree(inode);
}
static const struct inode_ops pipe_ops = {
    .read = pipe_read,
    .write = pipe_write,
    .poll = pipe_poll,
    .release = pipe_release
};
int pipe_create(struct file **read_end, struct file **write_end) {
    struct pipe *pipe = kmalloc(sizeof(*pipe));
    if (!pipe) return -ENOMEM;
    memset(pipe, 0, sizeof(*pipe));
    pipe->readers = 1;
    pipe->writers = 1;
    struct inode *read_inode = inode_alloc(S_IFIFO | 0600, &pipe_ops);
    struct inode *write_inode = inode_alloc(S_IFIFO | 0600, &pipe_ops);
    struct pipe_info *read_info = kmalloc(sizeof(*read_info));
    struct pipe_info *write_info = kmalloc(sizeof(*write_info));
    read_info->pipe = pipe;
    read_info->is_write = 0;
    write_info->pipe = pipe;
    write_info->is_write = 1;
    read_inode->private = read_info;
    write_inode->private = write_info;
    *read_end = file_alloc(read_inode, O_RDONLY);
    *write_end = file_alloc(write_inode, O_WRONLY);
    return 0;
}
