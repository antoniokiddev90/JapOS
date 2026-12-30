#include "kernel.h"
#include "net.h"

#define IPC_MAX_NAME 63
#define IPC_MAX_MESSAGE 16384
#define IPC_QUEUE_MESSAGES 32
#define IPC_QUEUE_BYTES 262144
#define IPC_BACKLOG 16
#define IPC_FLAG_NONBLOCK 1
#define IPC_FLAG_CLOEXEC 2
#define IPC_FLAG_PUBLIC 4
#define IPC_MSG_DONTWAIT 1
#define IPC_MSG_PEEK 2

struct ipc_message {
    struct ipc_message *next;
    size_t len;
    int sender_pid;
    struct file *passed;
    uint8_t data[];
};
struct ipc_queue {
    struct ipc_message *head;
    struct ipc_message *tail;
    int count;
    size_t bytes;
};
struct ipc_channel {
    int refcount;
    int closed[2];
    struct ipc_queue queues[2];
};
struct ipc_pending {
    struct ipc_pending *next;
    struct ipc_channel *channel;
};
struct ipc_service {
    char name[IPC_MAX_NAME + 1];
    uint32_t owner_uid;
    int owner_pid;
    int public;
    int closed;
    int refcount;
    int pending_count;
    struct ipc_pending *pending_head;
    struct ipc_pending *pending_tail;
    struct ipc_service *next;
};
struct ipc_private {
    int is_service;
    int side;
    struct ipc_channel *channel;
    struct ipc_service *service;
};
static struct ipc_service *services;
static const struct inode_ops ipc_ops;
static uint64_t next_ipc_ino = 300000;

static void ipc_wake_all(void) {
    for (struct task *task = task_list; task; task = task->next) {
        if (task->state == TASK_BLOCKED && task->sleep_until == 0) task->state = TASK_READY;
    }
}
static int ipc_interrupted(void) {
    return current_task && (signal_interrupt_pending(current_task));
}
static void ipc_block(void) {
    current_task->state = TASK_BLOCKED;
    schedule();
}
static struct ipc_channel *channel_alloc(void) {
    struct ipc_channel *channel = kmalloc(sizeof(*channel));
    if (!channel) return NULL;
    memset(channel, 0, sizeof(*channel));
    channel->refcount = 2;
    return channel;
}
static void queue_clear(struct ipc_queue *queue) {
    struct ipc_message *message = queue->head;
    while (message) {
        struct ipc_message *next = message->next;
        if (message->passed) file_put(message->passed);
        kfree(message);
        message = next;
    }
    queue->head = NULL;
    queue->tail = NULL;
    queue->count = 0;
    queue->bytes = 0;
}
static void channel_put(struct ipc_channel *channel) {
    if (--channel->refcount > 0) return;
    queue_clear(&channel->queues[0]);
    queue_clear(&channel->queues[1]);
    kfree(channel);
}
static void channel_close_side(struct ipc_channel *channel, int side) {
    channel->closed[side] = 1;
    queue_clear(&channel->queues[side]);
    ipc_wake_all();
}
static struct file *endpoint_file(struct ipc_channel *channel, int side, int flags) {
    struct inode *inode = inode_alloc(S_IFIFO | 0600, &ipc_ops);
    struct ipc_private *priv = kmalloc(sizeof(*priv));
    if (!inode || !priv) {
        kfree(inode);
        kfree(priv);
        return NULL;
    }
    memset(priv, 0, sizeof(*priv));
    priv->side = side;
    priv->channel = channel;
    inode->private = priv;
    inode->ino = next_ipc_ino++;
    inode->dev_id = 4;
    int file_flags = O_RDWR;
    if (flags & IPC_FLAG_NONBLOCK) file_flags |= O_NONBLOCK;
    if (flags & IPC_FLAG_CLOEXEC) file_flags |= O_CLOEXEC;
    return file_alloc(inode, file_flags);
}
static struct file *service_file(struct ipc_service *service, int flags) {
    struct inode *inode = inode_alloc(S_IFIFO | 0600, &ipc_ops);
    struct ipc_private *priv = kmalloc(sizeof(*priv));
    if (!inode || !priv) {
        kfree(inode);
        kfree(priv);
        return NULL;
    }
    memset(priv, 0, sizeof(*priv));
    priv->is_service = 1;
    priv->service = service;
    inode->private = priv;
    inode->ino = next_ipc_ino++;
    inode->dev_id = 4;
    int file_flags = O_RDWR;
    if (flags & IPC_FLAG_NONBLOCK) file_flags |= O_NONBLOCK;
    if (flags & IPC_FLAG_CLOEXEC) file_flags |= O_CLOEXEC;
    return file_alloc(inode, file_flags);
}
static int valid_name(const char *name) {
    size_t len = strlen(name);
    if (len == 0 || len > IPC_MAX_NAME) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return 0;
    }
    return 1;
}
static struct ipc_service *find_service(const char *name) {
    for (struct ipc_service *service = services; service; service = service->next) {
        if (!service->closed && strcmp(service->name, name) == 0) return service;
    }
    return NULL;
}
int ipc_create_service(const char *name, int flags, struct file **out) {
    if (!valid_name(name)) return -EINVAL;
    if (flags & ~(IPC_FLAG_NONBLOCK | IPC_FLAG_CLOEXEC | IPC_FLAG_PUBLIC)) return -EINVAL;
    if (find_service(name)) return -EADDRINUSE;
    struct ipc_service *service = kmalloc(sizeof(*service));
    if (!service) return -ENOMEM;
    memset(service, 0, sizeof(*service));
    strcpy(service->name, name);
    service->owner_uid = current_task->euid;
    service->owner_pid = current_task->pid;
    service->public = (flags & IPC_FLAG_PUBLIC) != 0;
    service->refcount = 1;
    service->next = services;
    services = service;
    *out = service_file(service, flags);
    if (!*out) {
        services = service->next;
        kfree(service);
        return -ENOMEM;
    }
    return 0;
}
int ipc_connect_service(const char *name, int flags, struct file **out) {
    if (!valid_name(name)) return -EINVAL;
    if (flags & ~(IPC_FLAG_NONBLOCK | IPC_FLAG_CLOEXEC)) return -EINVAL;
    for (;;) {
        struct ipc_service *service = find_service(name);
        if (!service) return -ECONNREFUSED;
        if (!service->public && current_task->euid != 0 &&
            current_task->euid != service->owner_uid) return -EACCES;
        if (service->pending_count < IPC_BACKLOG) {
            struct ipc_channel *channel = channel_alloc();
            struct ipc_pending *pending = kmalloc(sizeof(*pending));
            if (!channel || !pending) {
                kfree(channel);
                kfree(pending);
                return -ENOMEM;
            }
            pending->next = NULL;
            pending->channel = channel;
            if (service->pending_tail) service->pending_tail->next = pending;
            else service->pending_head = pending;
            service->pending_tail = pending;
            service->pending_count++;
            *out = endpoint_file(channel, 0, flags);
            if (!*out) {
                channel_close_side(channel, 0);
                channel_put(channel);
                ipc_wake_all();
                return -ENOMEM;
            }
            ipc_wake_all();
            return 0;
        }
        if (flags & IPC_FLAG_NONBLOCK) return -EAGAIN;
        if (ipc_interrupted()) return -EINTR;
        ipc_block();
    }
}
int ipc_accept_connection(struct file *listen_file, int flags, struct file **out) {
    struct ipc_private *priv = listen_file->inode->private;
    if (!priv || !priv->is_service) return -EINVAL;
    if (flags & ~(IPC_FLAG_NONBLOCK | IPC_FLAG_CLOEXEC)) return -EINVAL;
    struct ipc_service *service = priv->service;
    for (;;) {
        if (service->pending_head) {
            struct ipc_pending *pending = service->pending_head;
            service->pending_head = pending->next;
            if (!service->pending_head) service->pending_tail = NULL;
            service->pending_count--;
            struct ipc_channel *channel = pending->channel;
            kfree(pending);
            *out = endpoint_file(channel, 1, flags);
            ipc_wake_all();
            if (!*out) {
                channel_close_side(channel, 1);
                channel_put(channel);
                return -ENOMEM;
            }
            return 0;
        }
        if (service->closed) return -ECONNABORTED;
        if ((flags & IPC_FLAG_NONBLOCK) || (listen_file->flags & O_NONBLOCK)) return -EAGAIN;
        if (ipc_interrupted()) return -EINTR;
        ipc_block();
    }
}
int ipc_create_pair(int flags, struct file **first, struct file **second) {
    if (flags & ~(IPC_FLAG_NONBLOCK | IPC_FLAG_CLOEXEC)) return -EINVAL;
    struct ipc_channel *channel = channel_alloc();
    if (!channel) return -ENOMEM;
    *first = endpoint_file(channel, 0, flags);
    *second = *first ? endpoint_file(channel, 1, flags) : NULL;
    if (!*first || !*second) {
        if (*first) file_put(*first);
        else channel_put(channel);
        if (*second) file_put(*second);
        else channel_put(channel);
        *first = NULL;
        *second = NULL;
        return -ENOMEM;
    }
    return 0;
}
int ipc_is_endpoint(struct file *f) {
    if (!f || !f->inode || f->inode->ops != &ipc_ops) return 0;
    struct ipc_private *priv = f->inode->private;
    return priv && !priv->is_service;
}
static int queue_has_space(struct ipc_queue *queue, size_t len) {
    return queue->count < IPC_QUEUE_MESSAGES && queue->bytes + len <= IPC_QUEUE_BYTES;
}
int ipc_send_message_fd(struct file *f, const void *buf, size_t len, int flags,
                        struct file *passed) {
    struct ipc_private *priv = f->inode->private;
    if (!priv || priv->is_service) return -EINVAL;
    if (passed && !memfd_is_file(passed)) return -EINVAL;
    if (len == 0) return -EINVAL;
    if (len > IPC_MAX_MESSAGE) return -EMSGSIZE;
    if (flags & ~IPC_MSG_DONTWAIT) return -EINVAL;
    struct ipc_channel *channel = priv->channel;
    int side = priv->side;
    struct ipc_queue *queue = &channel->queues[1 - side];
    for (;;) {
        if (channel->closed[1 - side] || channel->closed[side]) return -EPIPE;
        if (queue_has_space(queue, len)) {
            struct ipc_message *message = kmalloc(sizeof(*message) + len);
            if (!message) return -ENOMEM;
            message->next = NULL;
            message->len = len;
            message->sender_pid = current_task->pid;
            message->passed = passed;
            if (passed) file_get(passed);
            if (len) memcpy(message->data, buf, len);
            if (queue->tail) queue->tail->next = message;
            else queue->head = message;
            queue->tail = message;
            queue->count++;
            queue->bytes += len;
            ipc_wake_all();
            return (int)len;
        }
        if ((flags & IPC_MSG_DONTWAIT) || (f->flags & O_NONBLOCK)) return -EAGAIN;
        if (ipc_interrupted()) return -EINTR;
        ipc_block();
    }
}
int ipc_send_message(struct file *f, const void *buf, size_t len, int flags) {
    return ipc_send_message_fd(f, buf, len, flags, NULL);
}
static int ipc_fd_table_has_space(void) {
    for (int i = 0; i < MAX_FDS; i++) {
        if (!current_task->fds[i]) return 1;
    }
    return 0;
}
int ipc_recv_message_fd(struct file *f, void *buf, size_t len, int flags, int *sender_pid,
                        struct file **passed_out, int want_fd) {
    struct ipc_private *priv = f->inode->private;
    if (!priv || priv->is_service) return -EINVAL;
    if (flags & ~(IPC_MSG_DONTWAIT | IPC_MSG_PEEK)) return -EINVAL;
    if (passed_out) *passed_out = NULL;
    struct ipc_channel *channel = priv->channel;
    int side = priv->side;
    struct ipc_queue *queue = &channel->queues[side];
    for (;;) {
        struct ipc_message *message = queue->head;
        if (message) {
            if (message->len > len) return -EMSGSIZE;
            if (!(flags & IPC_MSG_PEEK) && message->passed && want_fd &&
                !ipc_fd_table_has_space()) return -EMFILE;
            if (message->len) memcpy(buf, message->data, message->len);
            if (sender_pid) *sender_pid = message->sender_pid;
            int result = (int)message->len;
            if (!(flags & IPC_MSG_PEEK)) {
                struct file *passed = message->passed;
                queue->head = message->next;
                if (!queue->head) queue->tail = NULL;
                queue->count--;
                queue->bytes -= message->len;
                kfree(message);
                if (passed && want_fd && passed_out) *passed_out = passed;
                else if (passed) file_put(passed);
                ipc_wake_all();
            }
            return result;
        }
        if (channel->closed[1 - side] || channel->closed[side]) {
            if (sender_pid) *sender_pid = 0;
            return 0;
        }
        if ((flags & IPC_MSG_DONTWAIT) || (f->flags & O_NONBLOCK)) return -EAGAIN;
        if (ipc_interrupted()) return -EINTR;
        ipc_block();
    }
}
int ipc_recv_message(struct file *f, void *buf, size_t len, int flags, int *sender_pid) {
    return ipc_recv_message_fd(f, buf, len, flags, sender_pid, NULL, 0);
}
static int ipc_read(struct file *f, void *buf, size_t len) {
    return ipc_recv_message(f, buf, len, 0, NULL);
}
static int ipc_write(struct file *f, const void *buf, size_t len) {
    return ipc_send_message(f, buf, len, 0);
}
static int ipc_poll(struct file *f, int events) {
    struct ipc_private *priv = f->inode->private;
    int result = 0;
    if (priv->is_service) {
        if ((events & POLLIN) && priv->service->pending_count > 0) result |= POLLIN;
        if (priv->service->closed) result |= POLLHUP | POLLERR;
        return result;
    }
    struct ipc_channel *channel = priv->channel;
    int side = priv->side;
    if ((events & POLLIN) && (channel->queues[side].count > 0 || channel->closed[1 - side]))
        result |= POLLIN;
    if ((events & POLLOUT) && !channel->closed[1 - side] &&
        queue_has_space(&channel->queues[1 - side], 1)) result |= POLLOUT;
    if (channel->closed[1 - side]) result |= POLLHUP;
    return result;
}
static void service_release(struct ipc_service *service) {
    service->closed = 1;
    struct ipc_service **link = &services;
    while (*link && *link != service) link = &(*link)->next;
    if (*link) *link = service->next;
    struct ipc_pending *pending = service->pending_head;
    while (pending) {
        struct ipc_pending *next = pending->next;
        channel_close_side(pending->channel, 1);
        channel_put(pending->channel);
        kfree(pending);
        pending = next;
    }
    service->pending_head = NULL;
    service->pending_tail = NULL;
    service->pending_count = 0;
    ipc_wake_all();
    if (--service->refcount <= 0) kfree(service);
}
static void ipc_release(struct inode *inode) {
    struct ipc_private *priv = inode->private;
    if (priv->is_service) {
        service_release(priv->service);
    } else {
        channel_close_side(priv->channel, priv->side);
        channel_put(priv->channel);
    }
    kfree(priv);
    kfree(inode);
}
static const struct inode_ops ipc_ops = {
    .read = ipc_read,
    .write = ipc_write,
    .poll = ipc_poll,
    .release = ipc_release
};
void ipc_format_proc(char *buf, size_t size) {
    size_t used = 0;
    used += (size_t)ksnprintf(buf + used, size - used,
                               "name owner_uid owner_pid public pending\n");
    for (struct ipc_service *service = services; service && used + 128 < size;
         service = service->next) {
        used += (size_t)ksnprintf(buf + used, size - used, "%s %u %d %d %d\n",
                                   service->name, service->owner_uid, service->owner_pid,
                                   service->public, service->pending_count);
    }
}
