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

static int controller_wait_write(void) {
    for (int i = 0; i < 100000; i++) {
        if (!(inb(0x64) & 0x02)) return 0;
    }
    return -1;
}
static int controller_wait_read(void) {
    for (int i = 0; i < 100000; i++) {
        if (inb(0x64) & 0x01) return 0;
    }
    return -1;
}
static int controller_write(uint8_t value) {
    if (controller_wait_write() != 0) return -1;
    outb(0x64, value);
    return 0;
}
static int data_write(uint8_t value) {
    if (controller_wait_write() != 0) return -1;
    outb(0x60, value);
    return 0;
}
static int data_read(void) {
    if (controller_wait_read() != 0) return -1;
    return inb(0x60);
}
static void drain_controller(void) {
    for (int i = 0; i < 16 && (inb(0x64) & 0x01); i++) inb(0x60);
}
static int mouse_command(uint8_t value) {
    if (controller_write(0xd4) != 0 || data_write(value) != 0) return -1;
    int response = data_read();
    return response == 0xfa ? 0 : -1;
}
static int mouse_set_sample_rate(uint8_t rate) {
    if (mouse_command(0xf3) != 0) return -1;
    return mouse_command(rate);
}
static int mouse_get_id(void) {
    if (mouse_command(0xf2) != 0) return -1;
    return data_read();
}
void mouse_init(void) {
    mouse_x = boot_info.fb_width ? (int32_t)boot_info.fb_width / 2 : 512;
    mouse_y = boot_info.fb_height ? (int32_t)boot_info.fb_height / 2 : 384;
    controller_write(0xa7);
    drain_controller();
    if (controller_write(0xa8) != 0) {
        kprintf("mouse: PS/2 controller not responding\n");
        return;
    }
    if (controller_write(0x20) != 0) return;
    int status = data_read();
    if (status < 0) return;
    status |= 0x02;
    status &= ~0x20;
    if (controller_write(0x60) != 0 || data_write((uint8_t)status) != 0) return;
    if (mouse_command(0xff) != 0) {
        kprintf("mouse: no PS/2 mouse detected\n");
        return;
    }
    int bat = data_read();
    int id = data_read();
    if (bat != 0xaa || id < 0) {
        kprintf("mouse: PS/2 mouse self test failed\n");
        return;
    }
    present = 1;
    if (mouse_set_sample_rate(200) == 0 && mouse_set_sample_rate(100) == 0 &&
        mouse_set_sample_rate(80) == 0) {
        int wheel_id = mouse_get_id();
        if (wheel_id == 3 || wheel_id == 4) wheel_supported = 1;
    }
    mouse_set_sample_rate(100);
    if (mouse_command(0xe8) == 0) mouse_command(0x03);
    mouse_command(0xe6);
    if (mouse_command(0xf4) != 0) {
        present = 0;
        kprintf("mouse: PS/2 mouse did not enable reporting\n");
        return;
    }
    pic_unmask(12);
    kprintf("mouse: PS/2 mouse ready on IRQ12%s\n", wheel_supported ? " with wheel" : "");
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
    uint8_t status = inb(0x64);
    if (!(status & 0x01)) return;
    uint8_t byte = inb(0x60);
    if (!present || !(status & 0x20)) return;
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
