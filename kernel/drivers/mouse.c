#include "kernel.h"

#define MOUSE_QUEUE_SIZE 128
static struct mouse_event event_queue[MOUSE_QUEUE_SIZE];
static int queue_head;
static int queue_tail;
static int queue_count;
static struct task *mouse_waiter;
static int present;
static int wheel_supported;
static uint8_t packet[4];
static int packet_len;
static int32_t mouse_x;
static int32_t mouse_y;
static uint32_t mouse_buttons;

void mouse_configure(int is_present, int has_wheel) {
    present = is_present;
    wheel_supported = has_wheel;
    packet_len = 0;
    mouse_buttons = 0;
    if (!mouse_x && !mouse_y) {
        mouse_x = boot_info.fb_width ? (int32_t)boot_info.fb_width / 2 : 512;
        mouse_y = boot_info.fb_height ? (int32_t)boot_info.fb_height / 2 : 384;
    }
}
static void queue_event(int32_t dx, int32_t dy, int32_t wheel) {
    int32_t width = boot_info.fb_width ? (int32_t)boot_info.fb_width : 1024;
    int32_t height = boot_info.fb_height ? (int32_t)boot_info.fb_height : 768;
    mouse_x += dx;
    mouse_y -= dy;
    if (mouse_x < 0) mouse_x = 0;
    if (mouse_y < 0) mouse_y = 0;
    if (mouse_x >= width) mouse_x = width - 1;
    if (mouse_y >= height) mouse_y = height - 1;
    struct mouse_event event;
    event.x = mouse_x;
    event.y = mouse_y;
    event.dx = dx;
    event.dy = dy;
    event.buttons = mouse_buttons;
    event.wheel = wheel;
    event.time_ms = tick_count;
    if (queue_count == MOUSE_QUEUE_SIZE) {
        queue_head = (queue_head + 1) % MOUSE_QUEUE_SIZE;
        queue_count--;
    }
    event_queue[queue_tail] = event;
    queue_tail = (queue_tail + 1) % MOUSE_QUEUE_SIZE;
    queue_count++;
    if (mouse_waiter && mouse_waiter->state == TASK_BLOCKED) mouse_waiter->state = TASK_READY;
}
void mouse_irq(void) {
    for (int i = 0; i < 64; i++) {
        uint8_t status = inb(0x64);
        if (!(status & 0x01) || !(status & 0x20)) return;
        mouse_handle_byte(inb(0x60));
    }
}
void mouse_handle_byte(uint8_t byte) {
    if (!present) return;
    if (packet_len == 0 && !(byte & 0x08)) return;
    packet[packet_len++] = byte;
    int expected = wheel_supported ? 4 : 3;
    if (packet_len < expected) return;
    packet_len = 0;
    if (packet[0] & 0xc0) return;
    int32_t dx = packet[1];
    int32_t dy = packet[2];
    if (packet[0] & 0x10) dx -= 256;
    if (packet[0] & 0x20) dy -= 256;
    mouse_buttons = packet[0] & 0x07;
    int32_t wheel = 0;
    if (wheel_supported) {
        wheel = packet[3] & 0x0f;
        if (wheel & 0x08) wheel -= 16;
        wheel = -wheel;
    }
    queue_event(dx, dy, wheel);
}
int mouse_present(void) {
    return present;
}
int mouse_poll_ready(void) {
    return queue_count > 0;
}
int mouse_read(void *buf, size_t len, int nonblock) {
    if (len < sizeof(struct mouse_event)) return -EINVAL;
    if (!present) return -ENODEV;
    struct mouse_event *out = buf;
    size_t capacity = len / sizeof(struct mouse_event);
    for (;;) {
        if (queue_count > 0) {
            size_t count = capacity < (size_t)queue_count ? capacity : (size_t)queue_count;
            for (size_t i = 0; i < count; i++) {
                out[i] = event_queue[queue_head];
                queue_head = (queue_head + 1) % MOUSE_QUEUE_SIZE;
                queue_count--;
            }
            return (int)(count * sizeof(struct mouse_event));
        }
        if (nonblock) return -EAGAIN;
        if (current_task && (signal_interrupt_pending(current_task))) return -EINTR;
        mouse_waiter = current_task;
        current_task->state = TASK_BLOCKED;
        schedule();
        mouse_waiter = NULL;
    }
}
