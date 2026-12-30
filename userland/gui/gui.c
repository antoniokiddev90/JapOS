#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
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
    GUI_EV_CLOSE != GUI_EVENT_CLOSE || GUI_EV_FOCUS != GUI_EVENT_FOCUS
#error "gui.h event values must match gui_protocol.h"
#endif

#define GUI_MAX_WINDOWS 16
#define GUI_EVENT_QUEUE 32
#define GUI_HANDSHAKE_TIMEOUT_MS 5000
#define GUI_MAX_IMAGE_BYTES (64 * 1024 * 1024)

struct gui_window {
    int id;
    int width;
    int height;
    int used;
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

static void queue_event(gui_t *gui, const struct gui_event *event) {
    if (gui->queue_count == GUI_EVENT_QUEUE) {
        gui->queue_head = (gui->queue_head + 1) % GUI_EVENT_QUEUE;
        gui->queue_count--;
    }
    int tail = (gui->queue_head + gui->queue_count) % GUI_EVENT_QUEUE;
    gui->queue[tail] = *event;
    gui->queue_count++;
}

static int decode_event(struct gui_msg *msg, struct gui_event *event) {
    memset(event, 0, sizeof(*event));
    event->type = msg->type;
    event->window = (int)msg->window;
    msg->text[GUI_TEXT_MAX] = '\0';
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
    default:
        return 0;
    }
}

static int recv_msg(gui_t *gui, int timeout_ms, struct gui_msg *out) {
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
            ssize_t count = ipc_recv(gui->fd, gui->recv_buf,
                                     sizeof(gui->recv_buf), 0);
            if (count == 0) {
                gui->disconnected = 1;
                errno = ECONNRESET;
                return -1;
            }
            if (count < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                gui->disconnected = 1;
                return -1;
            }
            if (count < (ssize_t)sizeof(struct gui_msg)) {
                gui->disconnected = 1;
                errno = EPROTONOSUPPORT;
                return -1;
            }
            memcpy(out, gui->recv_buf, sizeof(*out));
            if (out->magic != GUI_MAGIC ||
                out->version != GUI_PROTOCOL_VERSION) {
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
            close(gui->fd);
            free(gui);
            errno = ETIMEDOUT;
            return NULL;
        }
        struct gui_msg msg;
        int result = recv_msg(gui, (int)left, &msg);
        if (result == 0) continue;
        if (result < 0) {
            int saved = errno;
            fprintf(stderr,
                    "gui_connect: window manager \"%s\" disconnected: %s\n",
                    GUI_SERVICE_NAME, strerror(saved));
            close(gui->fd);
            free(gui);
            errno = saved;
            return NULL;
        }
        if (msg.type == GUI_WELCOME) {
            gui->screen_width = msg.a;
            gui->screen_height = msg.b;
            return gui;
        }
        if (msg.type == GUI_WINDOW_CREATED) {
            handle_created_orphan(gui, &msg);
            continue;
        }
        struct gui_event event;
        if (decode_event(&msg, &event)) queue_event(gui, &event);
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
        int result = recv_msg(gui, (int)left, &msg);
        if (result == 0) continue;
        if (result < 0) return -1;
        if (msg.type == GUI_WELCOME) {
            gui->screen_width = msg.a;
            gui->screen_height = msg.b;
            continue;
        }
        if (msg.type == GUI_WINDOW_CREATED) {
            int window = (int)msg.window;
            if (window <= 0 || find_window(gui, window)) {
                handle_created_orphan(gui, &msg);
                errno = EPROTONOSUPPORT;
                return -1;
            }
            gui->windows[slot].id = window;
            gui->windows[slot].width = msg.a > 0 ? msg.a : width;
            gui->windows[slot].height = msg.b > 0 ? msg.b : height;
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
        struct gui_event event;
        if (decode_event(&msg, &event)) queue_event(gui, &event);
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
        int result = recv_msg(gui, (int)left, &msg);
        if (result == 0) continue;
        if (result < 0) return -1;
        if (msg.type == GUI_SYNC_ACK) return 0;
        if (msg.type == GUI_WELCOME) {
            gui->screen_width = msg.a;
            gui->screen_height = msg.b;
            continue;
        }
        if (msg.type == GUI_WINDOW_CREATED) {
            handle_created_orphan(gui, &msg);
            continue;
        }
        struct gui_event event;
        if (decode_event(&msg, &event)) queue_event(gui, &event);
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
    memset(event, 0, sizeof(*event));
    event->type = GUI_EV_NONE;
    if (gui_flush(gui) < 0 && gui->queue_count == 0) {
        event->type = GUI_EV_DISCONNECTED;
        return -1;
    }
    if (gui->queue_count > 0) {
        *event = gui->queue[gui->queue_head];
        gui->queue_head = (gui->queue_head + 1) % GUI_EVENT_QUEUE;
        gui->queue_count--;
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
        int result = recv_msg(gui, wait, &msg);
        if (result == 0) return 0;
        if (result < 0) {
            event->type = GUI_EV_DISCONNECTED;
            return -1;
        }
        if (msg.type == GUI_WELCOME) {
            gui->screen_width = msg.a;
            gui->screen_height = msg.b;
            if (deadline >= 0 && now_ms() >= deadline) return 0;
            continue;
        }
        if (msg.type == GUI_WINDOW_CREATED) {
            handle_created_orphan(gui, &msg);
            if (deadline >= 0 && now_ms() >= deadline) return 0;
            continue;
        }
        if (msg.type == GUI_SYNC_ACK) {
            if (deadline >= 0 && now_ms() >= deadline) return 0;
            continue;
        }
        if (decode_event(&msg, event)) return 1;
        if (deadline >= 0 && now_ms() >= deadline) return 0;
    }
}

int gui_wait_event(gui_t *gui, struct gui_event *event) {
    return gui_poll_event(gui, event, -1);
}
