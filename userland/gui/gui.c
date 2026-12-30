#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/memfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <gui.h>
#include "gui_protocol.h"

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_SIMD
#define STBI_ASSERT(x) ((void)(x))
#define STB_IMAGE_IMPLEMENTATION
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#pragma clang diagnostic ignored "-Wimplicit-fallthrough"
#endif
#include "../stb/stb_image.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#if GUI_EV_MOUSE != GUI_EVENT_MOUSE || GUI_EV_KEY != GUI_EVENT_KEY || \
    GUI_EV_BUTTON != GUI_EVENT_BUTTON || GUI_EV_TEXT != GUI_EVENT_TEXT || \
    GUI_EV_TEXT_ENTER != GUI_EVENT_TEXT_ENTER || \
    GUI_EV_CLOSE != GUI_EVENT_CLOSE || GUI_EV_FOCUS != GUI_EVENT_FOCUS || \
    GUI_EV_DROP != GUI_EVENT_DROP || \
    GUI_EV_DRAG_DONE != GUI_EVENT_DRAG_DONE
#error "gui.h event values must match gui_protocol.h"
#endif

#define GUI_MAX_WINDOWS 16
#define GUI_EVENT_QUEUE 32
#define GUI_HANDSHAKE_TIMEOUT_MS 5000
#define GUI_CLIPBOARD_TIMEOUT_MS 5000
#define GUI_MAX_IMAGE_BYTES (64 * 1024 * 1024)

struct gui_window {
    int id;
    int width;
    int height;
    int used;
    uint32_t *surface;
    size_t surface_size;
    int surface_fd;
    int surface_failed;
};

struct gui {
    int fd;
    int screen_width;
    int screen_height;
    int disconnected;
    struct gui_window windows[GUI_MAX_WINDOWS];
    struct gui_event queue[GUI_EVENT_QUEUE];
    int queue_head;
    int queue_count;
    int batch_depth;
    int batch_count;
    char *drop_data;
    struct gui_msg batch[GUI_BATCH_MAX_RECORDS];
    uint8_t recv_buf[16384];
};

static int64_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void copy_text(char *dst, const char *src) {
    size_t len = src ? strlen(src) : 0;
    if (len > GUI_TEXT_MAX) len = GUI_TEXT_MAX;
    if (len) memcpy(dst, src, len);
    dst[len] = '\0';
}

static void init_msg(struct gui_msg *msg, int type, int window) {
    memset(msg, 0, sizeof(*msg));
    msg->magic = GUI_MAGIC;
    msg->version = GUI_PROTOCOL_VERSION;
    msg->type = (uint16_t)type;
    msg->window = (uint32_t)window;
}

static struct gui_window *find_window(gui_t *gui, int window) {
    for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (gui->windows[i].used && gui->windows[i].id == window)
            return &gui->windows[i];
    }
    return NULL;
}

static void release_surface(struct gui_window *entry) {
    if (entry->surface) munmap(entry->surface, entry->surface_size);
    if (entry->surface_fd >= 0) close(entry->surface_fd);
    entry->surface = NULL;
    entry->surface_size = 0;
    entry->surface_fd = -1;
    entry->surface_failed = 0;
}

static int blend_div255(int value) {
    int adjusted = value + 128;
    return (adjusted + (adjusted >> 8)) >> 8;
}

static uint32_t blend_rgba_pixel(uint32_t dst, const uint8_t *src) {
    int alpha = src[3];
    if (alpha <= 0) return dst;
    if (alpha >= 255)
        return ((uint32_t)src[0] << 16) | ((uint32_t)src[1] << 8) | src[2];
    int inv = 255 - alpha;
    int r = blend_div255(src[0] * alpha + (int)((dst >> 16) & 0xff) * inv);
    int g = blend_div255(src[1] * alpha + (int)((dst >> 8) & 0xff) * inv);
    int b = blend_div255(src[2] * alpha + (int)(dst & 0xff) * inv);
    return (uint32_t)(r << 16) | (uint32_t)(g << 8) | (uint32_t)b;
}

static int check_gui(gui_t *gui) {
    if (!gui) {
        errno = EINVAL;
        return -1;
    }
    if (gui->disconnected) {
        errno = ENOTCONN;
        return -1;
    }
    return 0;
}

static int check_window(gui_t *gui, int window) {
    if (check_gui(gui) < 0) return -1;
    if (!find_window(gui, window)) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

static int send_raw(gui_t *gui, const void *buf, size_t size) {
    ssize_t sent = ipc_send(gui->fd, buf, size, 0);
    if (sent != (ssize_t)size) {
        if (sent >= 0) errno = EIO;
        if (errno == EPIPE || errno == ECONNRESET) gui->disconnected = 1;
        return -1;
    }
    return 0;
}

static int send_msg(gui_t *gui, const struct gui_msg *msg) {
    return send_raw(gui, msg, sizeof(*msg));
}

int gui_flush(gui_t *gui) {
    if (!gui) {
        errno = EINVAL;
        return -1;
    }
    if (gui->batch_count == 0) return gui->disconnected ? -1 : 0;
    if (gui->disconnected) {
        gui->batch_count = 0;
        errno = ENOTCONN;
        return -1;
    }
    int count = gui->batch_count;
    gui->batch_count = 0;
    if (count == 1) return send_msg(gui, &gui->batch[0]);
    struct gui_msg head;
    init_msg(&head, GUI_BATCH, 0);
    head.a = count;
    memcpy(gui->recv_buf, &head, sizeof(head));
    memcpy(gui->recv_buf + sizeof(head), gui->batch,
           (size_t)count * sizeof(struct gui_msg));
    return send_raw(gui, gui->recv_buf,
                    sizeof(head) + (size_t)count * sizeof(struct gui_msg));
}

int gui_begin_batch(gui_t *gui) {
    if (check_gui(gui) < 0) return -1;
    gui->batch_depth++;
    return 0;
}

int gui_end_batch(gui_t *gui) {
    if (!gui) {
        errno = EINVAL;
        return -1;
    }
    if (gui->batch_depth > 0) gui->batch_depth--;
    if (gui->batch_depth == 0) return gui_flush(gui);
    return 0;
}

static int queue_msg(gui_t *gui, const struct gui_msg *msg) {
    if (gui->batch_count >= GUI_BATCH_MAX_RECORDS && gui_flush(gui) < 0) return -1;
    gui->batch[gui->batch_count++] = *msg;
    return 0;
}

static void fill_fields(struct gui_msg *msg, int type, int window, int a, int b,
                        int c, int d, int e, gui_color_t color, gui_color_t color2,
                        const char *text) {
    init_msg(msg, type, window);
    msg->a = a;
    msg->b = b;
    msg->c = c;
    msg->d = d;
    msg->e = e;
    msg->color = color;
    msg->color2 = color2;
    copy_text(msg->text, text);
}

static int send_fields(gui_t *gui, int type, int window, int a, int b, int c,
                       int d, int e, gui_color_t color, gui_color_t color2,
                       const char *text) {
    struct gui_msg msg;
    fill_fields(&msg, type, window, a, b, c, d, e, color, color2, text);
    return queue_msg(gui, &msg);
}

static int send_fields_direct(gui_t *gui, int type, int window, int a, int b,
                              int c, int d, int e, gui_color_t color,
                              gui_color_t color2, const char *text) {
    struct gui_msg msg;
    fill_fields(&msg, type, window, a, b, c, d, e, color, color2, text);
    return send_msg(gui, &msg);
}

static int valid_payload_format(int format) {
    return format == GUI_CLIPBOARD_TEXT || format == GUI_CLIPBOARD_FILES;
}

static int valid_drag_action(int action) {
    return action == GUI_DRAG_COPY || action == GUI_DRAG_MOVE;
}

static char *read_payload_fd(int fd, int size) {
    struct stat st;
    if (fstat(fd, &st) < 0) return NULL;
    if (st.st_size != (unsigned long)size) {
        errno = EPROTONOSUPPORT;
        return NULL;
    }
    char *data = malloc((size_t)size + 1);
    if (!data) {
        errno = ENOMEM;
        return NULL;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) {
        int saved = errno;
        free(data);
        errno = saved;
        return NULL;
    }
    size_t done = 0;
    while (done < (size_t)size) {
        ssize_t count = read(fd, data + done, (size_t)size - done);
        if (count < 0) {
            if (errno == EINTR) continue;
            int saved = errno;
            free(data);
            errno = saved;
            return NULL;
        }
        if (count == 0) {
            free(data);
            errno = EIO;
            return NULL;
        }
        done += (size_t)count;
    }
    data[size] = '\0';
    if (size > 0 && memchr(data, '\0', (size_t)size)) {
        free(data);
        errno = EPROTONOSUPPORT;
        return NULL;
    }
    return data;
}

static int make_payload_fd(const char *name, const char *data, size_t size) {
    int fd = memfd_create(name, 0);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    size_t done = 0;
    while (done < size) {
        ssize_t count = write(fd, data + done, size - done);
        if (count < 0) {
            if (errno == EINTR) continue;
            int saved = errno;
            close(fd);
            errno = saved;
            return -1;
        }
        if (count == 0) {
            close(fd);
            errno = EIO;
            return -1;
        }
        done += (size_t)count;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

static int send_msg_fd(gui_t *gui, const struct gui_msg *msg, int pass_fd) {
    ssize_t sent = ipc_send_fd(gui->fd, msg, sizeof(*msg), 0, pass_fd);
    if (sent != (ssize_t)sizeof(*msg)) {
        if (sent >= 0) errno = EIO;
        if (errno == EPIPE || errno == ECONNRESET) gui->disconnected = 1;
        return -1;
    }
    return 0;
}

static int validate_files_payload(const char *paths, size_t *out_size) {
    size_t size = strlen(paths);
    while (size > 0 && paths[size - 1] == '\n') size--;
    if (size == 0) {
        *out_size = 0;
        return 0;
    }
    if (paths[0] == '\n') {
        errno = EINVAL;
        return -1;
    }
    for (size_t i = 0; i < size; i++) {
        unsigned char ch = (unsigned char)paths[i];
        if (ch == '\n') {
            if (paths[i + 1] == '\n') {
                errno = EINVAL;
                return -1;
            }
        } else if (ch < 0x20 || ch == 0x7f) {
            errno = EINVAL;
            return -1;
        }
    }
    *out_size = size;
    return 0;
}

static void queue_event(gui_t *gui, const struct gui_event *event) {
    if (gui->queue_count == GUI_EVENT_QUEUE) {
        free(gui->queue[gui->queue_head].drop_data);
        gui->queue[gui->queue_head].drop_data = NULL;
        gui->queue_head = (gui->queue_head + 1) % GUI_EVENT_QUEUE;
        gui->queue_count--;
    }
    int tail = (gui->queue_head + gui->queue_count) % GUI_EVENT_QUEUE;
    gui->queue[tail] = *event;
    gui->queue_count++;
}

static int decode_event(struct gui_msg *msg, int fd, struct gui_event *event) {
    memset(event, 0, sizeof(*event));
    event->type = msg->type;
    event->window = (int)msg->window;
    msg->text[GUI_TEXT_MAX] = '\0';
    if (msg->type != GUI_EVENT_DROP && fd >= 0) close(fd);
    switch (msg->type) {
    case GUI_EVENT_MOUSE:
        event->x = msg->a;
        event->y = msg->b;
        event->buttons = msg->c;
        event->wheel = msg->d;
        event->kind = msg->e;
        return 1;
    case GUI_EVENT_KEY:
        event->key = msg->a;
        event->kind = msg->b;
        return 1;
    case GUI_EVENT_BUTTON:
        event->widget = msg->a;
        return 1;
    case GUI_EVENT_TEXT:
    case GUI_EVENT_TEXT_ENTER:
        event->widget = msg->a;
        copy_text(event->text, msg->text);
        return 1;
    case GUI_EVENT_CLOSE:
        return 1;
    case GUI_EVENT_FOCUS:
        event->kind = msg->a;
        return 1;
    case GUI_EVENT_DROP: {
        if (!valid_payload_format(msg->a) || !valid_drag_action(msg->c) ||
            msg->b < 0 || msg->b > GUI_DRAG_MAX_BYTES || fd < 0) {
            if (fd >= 0) close(fd);
            return 0;
        }
        char *data = read_payload_fd(fd, msg->b);
        close(fd);
        if (!data) return 0;
        event->x = msg->d;
        event->y = msg->e;
        event->drop_format = msg->a;
        event->drop_size = msg->b;
        event->drop_action = msg->c;
        event->drop_data = data;
        copy_text(event->text, msg->text);
        return 1;
    }
    case GUI_EVENT_DRAG_DONE:
        event->kind = msg->a ? 1 : 0;
        event->drop_action = msg->b;
        return 1;
    default:
        return 0;
    }
}

static void queue_async_event(gui_t *gui, struct gui_msg *msg, int fd) {
    struct gui_event event;
    if (decode_event(msg, fd, &event)) queue_event(gui, &event);
}

static void free_queued_drop_data(gui_t *gui) {
    for (int i = 0; i < gui->queue_count; i++) {
        int index = (gui->queue_head + i) % GUI_EVENT_QUEUE;
        free(gui->queue[index].drop_data);
        gui->queue[index].drop_data = NULL;
    }
    gui->queue_head = 0;
    gui->queue_count = 0;
}

static int recv_msg(gui_t *gui, int timeout_ms, struct gui_msg *out,
                    int *out_fd) {
    *out_fd = -1;
    int64_t deadline = timeout_ms < 0 ? -1 : now_ms() + timeout_ms;
    for (;;) {
        int wait = -1;
        if (deadline >= 0) {
            int64_t left = deadline - now_ms();
            if (left < 0) left = 0;
            wait = left > 2147483647 ? 2147483647 : (int)left;
        }
        struct pollfd pfd;
        pfd.fd = gui->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int ready = poll(&pfd, 1, wait);
        if (ready < 0) {
            if (errno == EINTR) {
                if (deadline >= 0 && now_ms() >= deadline) return 0;
                continue;
            }
            return -1;
        }
        if (ready == 0) return 0;
        if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t count = ipc_recv_fd(gui->fd, gui->recv_buf,
                                        sizeof(gui->recv_buf), 0, out_fd,
                                        NULL);
            if (count == 0) {
                gui->disconnected = 1;
                errno = ECONNRESET;
                return -1;
            }
            if (count < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                if (errno != EMFILE) gui->disconnected = 1;
                return -1;
            }
            if (count < (ssize_t)sizeof(struct gui_msg)) {
                if (*out_fd >= 0) close(*out_fd);
                *out_fd = -1;
                gui->disconnected = 1;
                errno = EPROTONOSUPPORT;
                return -1;
            }
            memcpy(out, gui->recv_buf, sizeof(*out));
            if (out->magic != GUI_MAGIC ||
                out->version != GUI_PROTOCOL_VERSION) {
                if (*out_fd >= 0) close(*out_fd);
                *out_fd = -1;
                gui->disconnected = 1;
                errno = EPROTONOSUPPORT;
                return -1;
            }
            return 1;
        }
        if (pfd.revents & POLLNVAL) {
            gui->disconnected = 1;
            errno = EBADF;
            return -1;
        }
    }
}

static void handle_created_orphan(gui_t *gui, struct gui_msg *msg) {
    struct gui_msg destroy;
    init_msg(&destroy, GUI_DESTROY_WINDOW, (int)msg->window);
    ipc_send(gui->fd, &destroy, sizeof(destroy), 0);
}

static uint32_t *ensure_surface(gui_t *gui, struct gui_window *entry, int retry) {
    if (entry->surface) return entry->surface;
    if (entry->surface_failed && !retry) {
        errno = EOPNOTSUPP;
        return NULL;
    }
    entry->surface_failed = 0;
    if (gui_flush(gui) < 0) {
        entry->surface_failed = 1;
        return NULL;
    }
    size_t size = (size_t)entry->width * (size_t)entry->height * 4;
    int fd = memfd_create("gui-surface", 0);
    if (fd < 0) {
        entry->surface_failed = 1;
        return NULL;
    }
    if (ftruncate(fd, (off_t)size) < 0) {
        int saved = errno;
        close(fd);
        entry->surface_failed = 1;
        errno = saved;
        return NULL;
    }
    uint32_t *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        int saved = errno;
        close(fd);
        entry->surface_failed = 1;
        errno = saved;
        return NULL;
    }
    struct gui_msg msg;
    init_msg(&msg, GUI_SURFACE_ATTACH, entry->id);
    msg.a = entry->width;
    msg.b = entry->height;
    msg.c = entry->width;
    msg.d = (int)size;
    msg.e = GUI_SURFACE_FORMAT_XRGB8888;
    ssize_t sent = ipc_send_fd(gui->fd, &msg, sizeof(msg), 0, fd);
    if (sent != (ssize_t)sizeof(msg)) {
        int saved = sent >= 0 ? EIO : errno;
        if (saved == EPIPE || saved == ECONNRESET) gui->disconnected = 1;
        munmap(pixels, size);
        close(fd);
        entry->surface_failed = 1;
        errno = saved;
        return NULL;
    }
    int64_t deadline = now_ms() + GUI_HANDSHAKE_TIMEOUT_MS;
    for (;;) {
        int64_t left = deadline - now_ms();
        if (left <= 0) {
            munmap(pixels, size);
            close(fd);
            entry->surface_failed = 1;
            errno = ETIMEDOUT;
            return NULL;
        }
        struct gui_msg reply;
        int reply_fd = -1;
        int result = recv_msg(gui, (int)left, &reply, &reply_fd);
        if (result == 0) continue;
        if (result < 0) {
            int saved = errno;
            munmap(pixels, size);
            close(fd);
            entry->surface_failed = 1;
            errno = saved;
            return NULL;
        }
        if (reply.type == GUI_SURFACE_ACK && (int)reply.window == entry->id) {
            if (reply_fd >= 0) close(reply_fd);
            if (reply.a != 0) {
                munmap(pixels, size);
                close(fd);
                entry->surface_failed = 1;
                errno = reply.b > 0 ? reply.b : EIO;
                return NULL;
            }
            entry->surface = pixels;
            entry->surface_size = size;
            entry->surface_fd = fd;
            return pixels;
        }
        if (reply.type == GUI_WELCOME) {
            if (reply_fd >= 0) close(reply_fd);
            gui->screen_width = reply.a;
            gui->screen_height = reply.b;
            continue;
        }
        if (reply.type == GUI_WINDOW_CREATED) {
            if (reply_fd >= 0) close(reply_fd);
            handle_created_orphan(gui, &reply);
            continue;
        }
        queue_async_event(gui, &reply, reply_fd);
    }
}

gui_t *gui_connect(const char *app_name) {
    gui_t *gui = calloc(1, sizeof(*gui));
    if (!gui) {
        fprintf(stderr, "gui_connect: out of memory\n");
        errno = ENOMEM;
        return NULL;
    }
    gui->fd = ipc_connect(GUI_SERVICE_NAME, 0);
    if (gui->fd < 0) {
        int saved = errno;
        fprintf(stderr,
                "gui_connect: cannot connect to window manager \"%s\": %s\n",
                GUI_SERVICE_NAME, strerror(saved));
        free(gui);
        errno = saved;
        return NULL;
    }
    const char *name = app_name && app_name[0] ? app_name : "app";
    if (send_fields_direct(gui, GUI_HELLO, 0, 0, 0, 0, 0, 0, 0, 0, name) < 0) {
        int saved = errno;
        fprintf(stderr, "gui_connect: cannot greet window manager: %s\n",
                strerror(saved));
        close(gui->fd);
        free(gui);
        errno = saved;
        return NULL;
    }
    int64_t deadline = now_ms() + GUI_HANDSHAKE_TIMEOUT_MS;
    for (;;) {
        int64_t left = deadline - now_ms();
        if (left <= 0) {
            fprintf(stderr,
                    "gui_connect: window manager \"%s\" did not respond\n",
                    GUI_SERVICE_NAME);
            free_queued_drop_data(gui);
            close(gui->fd);
            free(gui);
            errno = ETIMEDOUT;
            return NULL;
        }
        struct gui_msg msg;
        int msg_fd = -1;
        int result = recv_msg(gui, (int)left, &msg, &msg_fd);
        if (result == 0) continue;
        if (result < 0) {
            int saved = errno;
            fprintf(stderr,
                    "gui_connect: window manager \"%s\" disconnected: %s\n",
                    GUI_SERVICE_NAME, strerror(saved));
            free_queued_drop_data(gui);
            close(gui->fd);
            free(gui);
            errno = saved;
            return NULL;
        }
        if (msg.type == GUI_WELCOME) {
            if (msg_fd >= 0) close(msg_fd);
            gui->screen_width = msg.a;
            gui->screen_height = msg.b;
            return gui;
        }
        if (msg.type == GUI_WINDOW_CREATED) {
            if (msg_fd >= 0) close(msg_fd);
            handle_created_orphan(gui, &msg);
            continue;
        }
        queue_async_event(gui, &msg, msg_fd);
    }
}

void gui_disconnect(gui_t *gui) {
    if (!gui) return;
    if (!gui->disconnected) gui_flush(gui);
    if (!gui->disconnected) {
        for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
            if (gui->windows[i].used) {
                struct gui_msg msg;
                init_msg(&msg, GUI_DESTROY_WINDOW, gui->windows[i].id);
                ipc_send(gui->fd, &msg, sizeof(msg), 0);
            }
        }
    }
    for (int i = 0; i < GUI_MAX_WINDOWS; i++) release_surface(&gui->windows[i]);
    free(gui->drop_data);
    free_queued_drop_data(gui);
    close(gui->fd);
    free(gui);
}

int gui_fd(gui_t *gui) {
    if (!gui) {
        errno = EINVAL;
        return -1;
    }
    return gui->fd;
}

int gui_screen_size(gui_t *gui, int *width, int *height) {
    if (!gui) {
        errno = EINVAL;
        return -1;
    }
    if (width) *width = gui->screen_width;
    if (height) *height = gui->screen_height;
    return 0;
}

int gui_create_window(gui_t *gui, const char *title, int width, int height,
                      const char *icon_name) {
    if (check_gui(gui) < 0) return -1;
    if (width < 1 || height < 1 || width > 4096 || height > 4096) {
        errno = EINVAL;
        return -1;
    }
    int slot = -1;
    for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (!gui->windows[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        errno = ENOSPC;
        return -1;
    }
    if (gui_flush(gui) < 0) return -1;
    if (send_fields_direct(gui, GUI_CREATE_WINDOW, 0, width, height, 0, 0, 0, 0, 0,
                    title ? title : "") < 0)
        return -1;
    int64_t deadline = now_ms() + GUI_HANDSHAKE_TIMEOUT_MS;
    for (;;) {
        int64_t left = deadline - now_ms();
        if (left <= 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        struct gui_msg msg;
        int msg_fd = -1;
        int result = recv_msg(gui, (int)left, &msg, &msg_fd);
        if (result == 0) continue;
        if (result < 0) return -1;
        if (msg.type == GUI_WELCOME) {
            if (msg_fd >= 0) close(msg_fd);
            gui->screen_width = msg.a;
            gui->screen_height = msg.b;
            continue;
        }
        if (msg.type == GUI_WINDOW_CREATED) {
            if (msg_fd >= 0) close(msg_fd);
            int window = (int)msg.window;
            if (window <= 0 || find_window(gui, window)) {
                handle_created_orphan(gui, &msg);
                errno = EPROTONOSUPPORT;
                return -1;
            }
            gui->windows[slot].id = window;
            gui->windows[slot].width = msg.a > 0 ? msg.a : width;
            gui->windows[slot].height = msg.b > 0 ? msg.b : height;
            gui->windows[slot].surface = NULL;
            gui->windows[slot].surface_size = 0;
            gui->windows[slot].surface_fd = -1;
            gui->windows[slot].surface_failed = 0;
            gui->windows[slot].used = 1;
            if (icon_name && icon_name[0] &&
                gui_set_icon(gui, window, icon_name) < 0) {
                int saved = errno;
                gui_destroy_window(gui, window);
                errno = saved;
                return -1;
            }
            return window;
        }
        queue_async_event(gui, &msg, msg_fd);
    }
}

int gui_destroy_window(gui_t *gui, int window) {
    if (!gui) {
        errno = EINVAL;
        return -1;
    }
    struct gui_window *entry = find_window(gui, window);
    if (!entry) {
        errno = EINVAL;
        return -1;
    }
    int result = 0;
    if (!gui->disconnected) {
        result = send_fields(gui, GUI_DESTROY_WINDOW, window, 0, 0, 0, 0, 0,
                             0, 0, NULL);
        if (result == 0 && gui->batch_depth == 0) result = gui_flush(gui);
    }
    release_surface(entry);
    entry->used = 0;
    return result;
}

int gui_window_size(gui_t *gui, int window, int *width, int *height) {
    if (!gui) {
        errno = EINVAL;
        return -1;
    }
    struct gui_window *entry = find_window(gui, window);
    if (!entry) {
        errno = EINVAL;
        return -1;
    }
    if (width) *width = entry->width;
    if (height) *height = entry->height;
    return 0;
}

int gui_set_title(gui_t *gui, int window, const char *title) {
    if (check_window(gui, window) < 0) return -1;
    return send_fields(gui, GUI_SET_TITLE, window, 0, 0, 0, 0, 0, 0, 0,
                       title ? title : "");
}

int gui_set_icon(gui_t *gui, int window, const char *icon_name) {
    if (check_window(gui, window) < 0) return -1;
    return send_fields(gui, GUI_SET_ICON, window, 0, 0, 0, 0, 0, 0, 0,
                       icon_name ? icon_name : "");
}

int gui_clear(gui_t *gui, int window, gui_color_t color) {
    if (check_window(gui, window) < 0) return -1;
    return send_fields(gui, GUI_CLEAR, window, 0, 0, 0, 0, 0, color, 0, NULL);
}

int gui_fill_rect(gui_t *gui, int window, int x, int y, int width, int height,
                  gui_color_t color) {
    if (check_window(gui, window) < 0) return -1;
    if (width < 0 || height < 0) {
        errno = EINVAL;
        return -1;
    }
    if (width == 0 || height == 0) return 0;
    return send_fields(gui, GUI_FILL_RECT, window, x, y, width, height, 0,
                       color, 0, NULL);
}

int gui_round_rect(gui_t *gui, int window, int x, int y, int width, int height,
                   int radius, gui_color_t color, gui_color_t border) {
    if (check_window(gui, window) < 0) return -1;
    if (width < 0 || height < 0 || radius < 0) {
        errno = EINVAL;
        return -1;
    }
    if (width == 0 || height == 0) return 0;
    return send_fields(gui, GUI_ROUND_RECT, window, x, y, width, height,
                       radius, color, border, NULL);
}

int gui_line(gui_t *gui, int window, int x1, int y1, int x2, int y2,
             gui_color_t color) {
    if (check_window(gui, window) < 0) return -1;
    return send_fields(gui, GUI_LINE, window, x1, y1, x2, y2, 0, color, 0,
                       NULL);
}

int gui_circle(gui_t *gui, int window, int cx, int cy, int radius, int filled,
               gui_color_t color) {
    if (check_window(gui, window) < 0) return -1;
    if (radius < 0 || radius > 2000) {
        errno = EINVAL;
        return -1;
    }
    if (radius == 0) return 0;
    return send_fields(gui, GUI_CIRCLE, window, cx, cy, radius,
                       filled ? 1 : 0, 0, color, 0, NULL);
}

int gui_text(gui_t *gui, int window, int x, int y, int scale,
             gui_color_t color, const char *text) {
    if (check_window(gui, window) < 0) return -1;
    if (scale < 1 || scale > 4) {
        errno = EINVAL;
        return -1;
    }
    return send_fields(gui, GUI_TEXT, window, x, y, scale, 0, 0, color, 0,
                       text ? text : "");
}

int gui_text_width(const char *text, int scale) {
    if (!text) return 0;
    if (scale < 1) scale = 1;
    int chars = 0;
    for (const uint8_t *p = (const uint8_t *)text; *p; p++) {
        if ((*p & 0xc0) != 0x80) chars++;
    }
    return chars * GUI_FONT_WIDTH * scale;
}

int gui_text_height(int scale) {
    if (scale < 1) scale = 1;
    return GUI_FONT_HEIGHT * scale;
}

int gui_draw_image_rgba(gui_t *gui, int window, int x, int y, int width,
                        int height, const uint8_t *pixels) {
    if (check_window(gui, window) < 0) return -1;
    if (!pixels || width < 1 || height < 1 || width > 960 || height > 660) {
        errno = EINVAL;
        return -1;
    }
    int64_t bytes = (int64_t)width * height * 4;
    if (bytes > GUI_MAX_IMAGE_BYTES) {
        errno = EINVAL;
        return -1;
    }
    if (gui_flush(gui) < 0) return -1;
    struct gui_window *entry = find_window(gui, window);
    if (x < entry->width && y < entry->height && x + width > 0 && y + height > 0) {
        uint32_t *surface = ensure_surface(gui, entry, 0);
        if (surface) {
            int x0 = x < 0 ? 0 : x;
            int y0 = y < 0 ? 0 : y;
            int x1 = x + width > entry->width ? entry->width : x + width;
            int y1 = y + height > entry->height ? entry->height : y + height;
            for (int row = y0; row < y1; row++) {
                const uint8_t *src = pixels +
                    ((size_t)(row - y) * (size_t)width + (size_t)(x0 - x)) * 4;
                uint32_t *dst = surface + (size_t)row * (size_t)entry->width + x0;
                for (int col = x0; col < x1; col++) {
                    *dst = blend_rgba_pixel(*dst, src);
                    dst++;
                    src += 4;
                }
            }
            return gui_present_rect(gui, window, x0, y0, x1 - x0, y1 - y0);
        }
        if (gui->disconnected) return -1;
    } else {
        return 0;
    }
    if (send_fields_direct(gui, GUI_IMAGE_BEGIN, window, x, y, width, height,
                    (int)bytes, 0, 0, NULL) < 0)
        return -1;
    int64_t offset = 0;
    while (offset < bytes) {
        int64_t left = bytes - offset;
        int chunk_len = left > GUI_IMAGE_CHUNK_MAX ? GUI_IMAGE_CHUNK_MAX
                                                   : (int)left;
        struct gui_image_chunk chunk;
        init_msg(&chunk.head, GUI_IMAGE_DATA, window);
        chunk.head.a = (int32_t)offset;
        chunk.head.b = chunk_len;
        memcpy(chunk.data, pixels + offset, (size_t)chunk_len);
        size_t total = sizeof(struct gui_msg) + (size_t)chunk_len;
        ssize_t sent = ipc_send(gui->fd, &chunk, total, 0);
        if (sent != (ssize_t)total) {
            if (sent >= 0) errno = EIO;
            gui->disconnected = 1;
            return -1;
        }
        offset += chunk_len;
    }
    return 0;
}

int gui_draw_image_file(gui_t *gui, int window, const char *path, int x, int y,
                        int width, int height) {
    if (check_window(gui, window) < 0) return -1;
    if (!path || !path[0]) {
        errno = EINVAL;
        return -1;
    }
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    if (fseek(file, 0, SEEK_END) < 0) {
        int saved = errno;
        fclose(file);
        errno = saved;
        return -1;
    }
    long size = ftell(file);
    if (size <= 0 || size > GUI_MAX_IMAGE_BYTES) {
        fclose(file);
        errno = EINVAL;
        return -1;
    }
    if (fseek(file, 0, SEEK_SET) < 0) {
        int saved = errno;
        fclose(file);
        errno = saved;
        return -1;
    }
    uint8_t *encoded = malloc((size_t)size);
    if (!encoded) {
        fclose(file);
        errno = ENOMEM;
        return -1;
    }
    if (fread(encoded, 1, (size_t)size, file) != (size_t)size) {
        free(encoded);
        fclose(file);
        errno = EIO;
        return -1;
    }
    fclose(file);
    int image_width = 0;
    int image_height = 0;
    int channels = 0;
    uint8_t *pixels = stbi_load_from_memory(encoded, (int)size, &image_width,
                                            &image_height, &channels, 4);
    free(encoded);
    if (!pixels || image_width < 1 || image_height < 1 ||
        image_width > 16384 || image_height > 16384 ||
        (int64_t)image_width * image_height * 4 > GUI_MAX_IMAGE_BYTES * 4) {
        if (pixels) stbi_image_free(pixels);
        errno = EINVAL;
        return -1;
    }
    int dest_width = width;
    int dest_height = height;
    if (dest_width <= 0 && dest_height <= 0) {
        dest_width = image_width;
        dest_height = image_height;
    } else if (dest_width <= 0) {
        dest_width = (int)((int64_t)image_width * dest_height / image_height);
        if (dest_width < 1) dest_width = 1;
    } else if (dest_height <= 0) {
        dest_height = (int)((int64_t)image_height * dest_width / image_width);
        if (dest_height < 1) dest_height = 1;
    }
    if (width <= 0 && height <= 0 &&
        (dest_width > 960 || dest_height > 660)) {
        if (dest_width * 660 > dest_height * 960) {
            dest_height = dest_height * 960 / dest_width;
            dest_width = 960;
        } else {
            dest_width = dest_width * 660 / dest_height;
            dest_height = 660;
        }
        if (dest_width < 1) dest_width = 1;
        if (dest_height < 1) dest_height = 1;
    }
    int result;
    if (dest_width == image_width && dest_height == image_height) {
        result = gui_draw_image_rgba(gui, window, x, y, dest_width,
                                     dest_height, pixels);
        stbi_image_free(pixels);
        return result;
    }
    if (dest_width > 960 || dest_height > 660 ||
        (int64_t)dest_width * dest_height * 4 > GUI_MAX_IMAGE_BYTES) {
        stbi_image_free(pixels);
        errno = EINVAL;
        return -1;
    }
    uint8_t *scaled = malloc((size_t)dest_width * (size_t)dest_height * 4);
    if (!scaled) {
        stbi_image_free(pixels);
        errno = ENOMEM;
        return -1;
    }
    for (int dy = 0; dy < dest_height; dy++) {
        int sy = (int)((int64_t)dy * image_height / dest_height);
        for (int dx = 0; dx < dest_width; dx++) {
            int sx = (int)((int64_t)dx * image_width / dest_width);
            memcpy(scaled + ((size_t)dy * dest_width + dx) * 4,
                   pixels + ((size_t)sy * image_width + sx) * 4, 4);
        }
    }
    stbi_image_free(pixels);
    result = gui_draw_image_rgba(gui, window, x, y, dest_width, dest_height,
                                 scaled);
    free(scaled);
    return result;
}

int gui_present(gui_t *gui, int window) {
    if (check_window(gui, window) < 0) return -1;
    if (send_fields(gui, GUI_PRESENT, window, 0, 0, 0, 0, 0, 0, 0, NULL) < 0)
        return -1;
    if (gui->batch_depth == 0) return gui_flush(gui);
    return 0;
}

uint32_t *gui_window_pixels(gui_t *gui, int window, int *stride_pixels) {
    if (check_window(gui, window) < 0) return NULL;
    struct gui_window *entry = find_window(gui, window);
    uint32_t *pixels = ensure_surface(gui, entry, 1);
    if (!pixels) return NULL;
    if (stride_pixels) *stride_pixels = entry->width;
    return pixels;
}

int gui_present_rect(gui_t *gui, int window, int x, int y, int width, int height) {
    if (check_window(gui, window) < 0) return -1;
    if (width < 0 || height < 0) {
        errno = EINVAL;
        return -1;
    }
    if (width == 0 || height == 0) return 0;
    if (send_fields(gui, GUI_PRESENT_RECT, window, x, y, width, height, 0, 0, 0,
                    NULL) < 0)
        return -1;
    if (gui->batch_depth == 0) return gui_flush(gui);
    return 0;
}

int gui_sync(gui_t *gui) {
    if (check_gui(gui) < 0) return -1;
    if (gui_flush(gui) < 0) return -1;
    if (send_fields_direct(gui, GUI_SYNC, 0, 0, 0, 0, 0, 0, 0, 0, NULL) < 0)
        return -1;
    int64_t deadline = now_ms() + GUI_HANDSHAKE_TIMEOUT_MS;
    for (;;) {
        int64_t left = deadline - now_ms();
        if (left <= 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        struct gui_msg msg;
        int msg_fd = -1;
        int result = recv_msg(gui, (int)left, &msg, &msg_fd);
        if (result == 0) continue;
        if (result < 0) return -1;
        if (msg.type == GUI_SYNC_ACK) {
            if (msg_fd >= 0) close(msg_fd);
            return 0;
        }
        if (msg.type == GUI_WELCOME) {
            if (msg_fd >= 0) close(msg_fd);
            gui->screen_width = msg.a;
            gui->screen_height = msg.b;
            continue;
        }
        if (msg.type == GUI_WINDOW_CREATED) {
            if (msg_fd >= 0) close(msg_fd);
            handle_created_orphan(gui, &msg);
            continue;
        }
        queue_async_event(gui, &msg, msg_fd);
    }
}

static int check_widget(gui_t *gui, int window, int id) {
    if (check_window(gui, window) < 0) return -1;
    if (id < 0) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int gui_button(gui_t *gui, int window, int id, int x, int y, int width,
               int height, const char *label) {
    if (check_widget(gui, window, id) < 0) return -1;
    if (width < 1 || height < 1) {
        errno = EINVAL;
        return -1;
    }
    return send_fields(gui, GUI_BUTTON, window, id, x, y, width, height, 0, 0,
                       label ? label : "");
}

int gui_textbox(gui_t *gui, int window, int id, int x, int y, int width,
                int height, const char *initial) {
    if (check_widget(gui, window, id) < 0) return -1;
    if (width < 1 || height < 1) {
        errno = EINVAL;
        return -1;
    }
    return send_fields(gui, GUI_TEXTBOX, window, id, x, y, width, height, 0, 0,
                       initial ? initial : "");
}

int gui_label(gui_t *gui, int window, int id, int x, int y,
              gui_color_t color, const char *text) {
    if (check_widget(gui, window, id) < 0) return -1;
    return send_fields(gui, GUI_LABEL, window, id, x, y, 0, 0, color, 0,
                       text ? text : "");
}

int gui_widget_remove(gui_t *gui, int window, int id) {
    if (check_widget(gui, window, id) < 0) return -1;
    return send_fields(gui, GUI_WIDGET_REMOVE, window, id, 0, 0, 0, 0, 0, 0,
                       NULL);
}

int gui_poll_event(gui_t *gui, struct gui_event *event, int timeout_ms) {
    if (!gui || !event) {
        errno = EINVAL;
        return -1;
    }
    free(gui->drop_data);
    gui->drop_data = NULL;
    memset(event, 0, sizeof(*event));
    event->type = GUI_EV_NONE;
    if (gui_flush(gui) < 0 && gui->queue_count == 0) {
        event->type = GUI_EV_DISCONNECTED;
        return -1;
    }
    if (gui->queue_count > 0) {
        *event = gui->queue[gui->queue_head];
        gui->queue[gui->queue_head].drop_data = NULL;
        gui->queue_head = (gui->queue_head + 1) % GUI_EVENT_QUEUE;
        gui->queue_count--;
        gui->drop_data = event->drop_data;
        return 1;
    }
    if (gui->disconnected) {
        event->type = GUI_EV_DISCONNECTED;
        errno = ENOTCONN;
        return -1;
    }
    int64_t deadline = timeout_ms < 0 ? -1 : now_ms() + timeout_ms;
    for (;;) {
        int wait = -1;
        if (deadline >= 0) {
            int64_t left = deadline - now_ms();
            if (left < 0) left = 0;
            wait = (int)left;
        }
        struct gui_msg msg;
        int msg_fd = -1;
        int result = recv_msg(gui, wait, &msg, &msg_fd);
        if (result == 0) return 0;
        if (result < 0) {
            event->type = GUI_EV_DISCONNECTED;
            return -1;
        }
        if (msg.type == GUI_WELCOME) {
            if (msg_fd >= 0) close(msg_fd);
            gui->screen_width = msg.a;
            gui->screen_height = msg.b;
            if (deadline >= 0 && now_ms() >= deadline) return 0;
            continue;
        }
        if (msg.type == GUI_WINDOW_CREATED) {
            if (msg_fd >= 0) close(msg_fd);
            handle_created_orphan(gui, &msg);
            if (deadline >= 0 && now_ms() >= deadline) return 0;
            continue;
        }
        if (msg.type == GUI_SYNC_ACK) {
            if (msg_fd >= 0) close(msg_fd);
            if (deadline >= 0 && now_ms() >= deadline) return 0;
            continue;
        }
        if (decode_event(&msg, msg_fd, event)) {
            gui->drop_data = event->drop_data;
            return 1;
        }
        if (deadline >= 0 && now_ms() >= deadline) return 0;
    }
}

int gui_wait_event(gui_t *gui, struct gui_event *event) {
    return gui_poll_event(gui, event, -1);
}

int gui_notify(gui_t *gui, const char *title, const char *body, int urgency) {
    if (check_gui(gui) < 0) return -1;
    if (urgency < GUI_NOTIFY_LOW || urgency > GUI_NOTIFY_CRITICAL) {
        errno = EINVAL;
        return -1;
    }
    const char *safe_title = title ? title : "";
    const char *safe_body = body ? body : "";
    if (!safe_title[0] && !safe_body[0]) {
        errno = EINVAL;
        return -1;
    }
    char text[128];
    size_t pos = 0;
    for (size_t i = 0; safe_title[i] && pos < GUI_TEXT_MAX; i++) {
        char ch = safe_title[i];
        text[pos++] = ch == '\n' || ch == '\r' ? ' ' : ch;
    }
    if (safe_body[0] && pos < GUI_TEXT_MAX) {
        if (safe_title[0]) text[pos++] = '\n';
        for (size_t i = 0; safe_body[i] && pos < GUI_TEXT_MAX; i++)
            text[pos++] = safe_body[i];
    }
    text[pos] = '\0';
    if (gui_flush(gui) < 0) return -1;
    return send_fields_direct(gui, GUI_NOTIFY, 0, urgency,
                              GUI_NOTIFY_TIMEOUT_MS, 0, 0, 0, 0, 0, text);
}

static int clipboard_set(gui_t *gui, int format, const char *data,
                         size_t size) {
    if (gui_flush(gui) < 0) return -1;
    int fd = make_payload_fd("gui-clipboard", data, size);
    if (fd < 0) return -1;
    struct gui_msg msg;
    init_msg(&msg, GUI_CLIPBOARD_SET, 0);
    msg.a = format;
    msg.b = (int32_t)size;
    int result = send_msg_fd(gui, &msg, fd);
    int saved = errno;
    close(fd);
    if (result < 0) errno = saved;
    return result;
}

int gui_clipboard_set_text(gui_t *gui, const char *text) {
    if (check_gui(gui) < 0) return -1;
    if (!text) {
        errno = EINVAL;
        return -1;
    }
    size_t size = strlen(text);
    if (size > GUI_CLIPBOARD_MAX_BYTES) {
        errno = EMSGSIZE;
        return -1;
    }
    return clipboard_set(gui, GUI_CLIPBOARD_TEXT, text, size);
}

int gui_clipboard_set_files(gui_t *gui, const char *paths) {
    if (check_gui(gui) < 0) return -1;
    if (!paths) {
        errno = EINVAL;
        return -1;
    }
    size_t size = 0;
    if (validate_files_payload(paths, &size) < 0) return -1;
    if (size > GUI_CLIPBOARD_MAX_BYTES) {
        errno = EMSGSIZE;
        return -1;
    }
    return clipboard_set(gui, GUI_CLIPBOARD_FILES, paths, size);
}

static char *clipboard_get(gui_t *gui, int format) {
    if (check_gui(gui) < 0) return NULL;
    if (gui_flush(gui) < 0) return NULL;
    if (send_fields_direct(gui, GUI_CLIPBOARD_GET, 0, format, 0, 0, 0, 0, 0,
                           0, NULL) < 0)
        return NULL;
    int64_t deadline = now_ms() + GUI_CLIPBOARD_TIMEOUT_MS;
    for (;;) {
        int64_t left = deadline - now_ms();
        if (left <= 0) {
            errno = ETIMEDOUT;
            return NULL;
        }
        struct gui_msg msg;
        int msg_fd = -1;
        int result = recv_msg(gui, (int)left, &msg, &msg_fd);
        if (result == 0) continue;
        if (result < 0) return NULL;
        if (msg.type == GUI_CLIPBOARD_DATA) {
            if (msg.a == -1) {
                if (msg_fd >= 0) close(msg_fd);
                errno = msg.b > 0 ? msg.b : EIO;
                return NULL;
            }
            if (msg.a != format) {
                if (msg_fd >= 0) close(msg_fd);
                errno = EPROTONOSUPPORT;
                return NULL;
            }
            if (msg.b < 0) {
                if (msg_fd >= 0) close(msg_fd);
                errno = EPROTONOSUPPORT;
                return NULL;
            }
            if (msg.b > GUI_CLIPBOARD_MAX_BYTES) {
                if (msg_fd >= 0) close(msg_fd);
                errno = EMSGSIZE;
                return NULL;
            }
            if (msg_fd < 0) {
                errno = EPROTONOSUPPORT;
                return NULL;
            }
            char *data = read_payload_fd(msg_fd, msg.b);
            int saved = errno;
            close(msg_fd);
            if (!data) errno = saved;
            return data;
        }
        if (msg.type == GUI_WELCOME) {
            if (msg_fd >= 0) close(msg_fd);
            gui->screen_width = msg.a;
            gui->screen_height = msg.b;
            continue;
        }
        if (msg.type == GUI_WINDOW_CREATED) {
            if (msg_fd >= 0) close(msg_fd);
            handle_created_orphan(gui, &msg);
            continue;
        }
        if (msg.type == GUI_SYNC_ACK) {
            if (msg_fd >= 0) close(msg_fd);
            continue;
        }
        queue_async_event(gui, &msg, msg_fd);
    }
}

char *gui_clipboard_get_text(gui_t *gui) {
    return clipboard_get(gui, GUI_CLIPBOARD_TEXT);
}

char *gui_clipboard_get_files(gui_t *gui) {
    return clipboard_get(gui, GUI_CLIPBOARD_FILES);
}

static int drag_start(gui_t *gui, int window, int format, const char *data,
                      size_t size, int action) {
    char label[128];
    size_t pos = 0;
    for (size_t i = 0; i < size && data[i] != '\n' && pos < GUI_TEXT_MAX;
         i++) {
        unsigned char ch = (unsigned char)data[i];
        label[pos++] = ch < 0x20 || ch == 0x7f ? ' ' : (char)ch;
    }
    label[pos] = '\0';
    if (gui_flush(gui) < 0) return -1;
    int fd = make_payload_fd("gui-drag", data, size);
    if (fd < 0) return -1;
    struct gui_msg msg;
    init_msg(&msg, GUI_DRAG_START, window);
    msg.a = format;
    msg.b = (int32_t)size;
    msg.c = action;
    copy_text(msg.text, label);
    int result = send_msg_fd(gui, &msg, fd);
    int saved = errno;
    close(fd);
    if (result < 0) errno = saved;
    return result;
}

int gui_drag_start_text(gui_t *gui, int window, const char *text, int action) {
    if (check_window(gui, window) < 0) return -1;
    if (!text || !valid_drag_action(action)) {
        errno = EINVAL;
        return -1;
    }
    size_t size = strlen(text);
    if (size == 0) {
        errno = EINVAL;
        return -1;
    }
    if (size > GUI_DRAG_MAX_BYTES) {
        errno = EMSGSIZE;
        return -1;
    }
    return drag_start(gui, window, GUI_CLIPBOARD_TEXT, text, size, action);
}

int gui_drag_start_files(gui_t *gui, int window, const char *paths,
                         int action) {
    if (check_window(gui, window) < 0) return -1;
    if (!paths || !valid_drag_action(action)) {
        errno = EINVAL;
        return -1;
    }
    size_t size = 0;
    if (validate_files_payload(paths, &size) < 0) return -1;
    if (size == 0) {
        errno = EINVAL;
        return -1;
    }
    if (size > GUI_DRAG_MAX_BYTES) {
        errno = EMSGSIZE;
        return -1;
    }
    return drag_start(gui, window, GUI_CLIPBOARD_FILES, paths, size, action);
}
