#include "kernel.h"

#define I8042_DATA 0x60
#define I8042_STATUS 0x64
#define I8042_COMMAND 0x64
#define I8042_STATUS_OUTPUT 0x01
#define I8042_STATUS_INPUT 0x02
#define I8042_STATUS_AUX 0x20
#define I8042_QUEUE_SIZE 64
#define PIT_COUNTS_PER_MS 1193U

struct byte_queue {
    uint8_t data[I8042_QUEUE_SIZE];
    int head;
    int tail;
    int count;
};

static struct byte_queue keyboard_queue;
static struct byte_queue mouse_queue;
static int polling_ready;
static int controller_ready;
static int dual_channel;
static uint8_t desired_config;

static uint16_t pit_counter(void) {
    outb(0x43, 0x00);
    uint16_t low = inb(0x40);
    uint16_t high = inb(0x40);
    return (uint16_t)(low | (high << 8));
}

static int wait_elapsed_ms(uint16_t start, uint32_t timeout_ms) {
    uint16_t previous = start;
    uint32_t elapsed_counts = 0;
    uint32_t unchanged = 0;
    uint32_t limit = timeout_ms * PIT_COUNTS_PER_MS;
    while (elapsed_counts < limit) {
        uint16_t now = pit_counter();
        uint16_t delta = (uint16_t)((previous + PIT_COUNTS_PER_MS - now) %
                                    PIT_COUNTS_PER_MS);
        if (delta == 0) {
            unchanged++;
            if (unchanged > 200000U) {
                for (uint32_t i = 0; i < timeout_ms * 1000U; i++) inb(0x80);
                return 1;
            }
        } else {
            unchanged = 0;
            elapsed_counts += delta;
            previous = now;
        }
    }
    return 1;
}

static int wait_until_ms(uint16_t start, uint32_t timeout_ms, int (*ready)(void *), void *arg) {
    uint16_t previous = start;
    uint32_t elapsed_counts = 0;
    uint32_t unchanged = 0;
    uint32_t limit = timeout_ms * PIT_COUNTS_PER_MS;
    while (!ready(arg)) {
        uint16_t now = pit_counter();
        uint16_t delta = (uint16_t)((previous + PIT_COUNTS_PER_MS - now) %
                                    PIT_COUNTS_PER_MS);
        if (delta == 0) {
            unchanged++;
            if (unchanged > 200000U) return -1;
        } else {
            unchanged = 0;
            elapsed_counts += delta;
            previous = now;
            if (elapsed_counts >= limit) return ready(arg) ? 0 : -1;
        }
    }
    return 0;
}

static int input_empty(void *arg) {
    (void)arg;
    return !(inb(I8042_STATUS) & I8042_STATUS_INPUT);
}

static int wait_write_ready(uint32_t timeout_ms) {
    return wait_until_ms(pit_counter(), timeout_ms, input_empty, NULL);
}

static int write_command(uint8_t value) {
    if (wait_write_ready(100) != 0) return -1;
    outb(I8042_COMMAND, value);
    return 0;
}

static int write_data(uint8_t value) {
    if (wait_write_ready(100) != 0) return -1;
    outb(I8042_DATA, value);
    return 0;
}

static void queue_push(struct byte_queue *queue, uint8_t value) {
    if (queue->count == I8042_QUEUE_SIZE) {
        queue->head = (queue->head + 1) % I8042_QUEUE_SIZE;
        queue->count--;
    }
    queue->data[queue->tail] = value;
    queue->tail = (queue->tail + 1) % I8042_QUEUE_SIZE;
    queue->count++;
}

static int queue_pop(struct byte_queue *queue) {
    if (queue->count == 0) return -1;
    int value = queue->data[queue->head];
    queue->head = (queue->head + 1) % I8042_QUEUE_SIZE;
    queue->count--;
    return value;
}

static int read_byte(int aux, uint32_t timeout_ms) {
    struct byte_queue *queue = aux ? &mouse_queue : &keyboard_queue;
    int queued = queue_pop(queue);
    if (queued >= 0) return queued;
    uint16_t previous = pit_counter();
    uint32_t elapsed_counts = 0;
    uint32_t unchanged = 0;
    uint32_t limit = timeout_ms * PIT_COUNTS_PER_MS;
    for (;;) {
        uint8_t status = inb(I8042_STATUS);
        if (status & I8042_STATUS_OUTPUT) {
            uint8_t value = inb(I8042_DATA);
            int byte_aux = (status & I8042_STATUS_AUX) != 0;
            if (byte_aux == aux) return value;
            queue_push(byte_aux ? &mouse_queue : &keyboard_queue, value);
            continue;
        }
        uint16_t now = pit_counter();
        uint16_t delta = (uint16_t)((previous + PIT_COUNTS_PER_MS - now) %
                                    PIT_COUNTS_PER_MS);
        if (delta == 0) {
            unchanged++;
            if (unchanged > 200000U) return -1;
        } else {
            unchanged = 0;
            elapsed_counts += delta;
            previous = now;
            if (elapsed_counts >= limit) return -1;
        }
    }
}

static void drain_controller(uint32_t timeout_ms) {
    uint16_t start = pit_counter();
    int drained = 0;
    while (drained < 256) {
        uint8_t status = inb(I8042_STATUS);
        if (!(status & I8042_STATUS_OUTPUT)) break;
        inb(I8042_DATA);
        drained++;
    }
    if (drained == 256) wait_elapsed_ms(start, timeout_ms);
}

static int read_config(void) {
    if (write_command(0x20) != 0) return -1;
    return read_byte(0, 250);
}

static int write_config(uint8_t value) {
    if (write_command(0x60) != 0) return -1;
    return write_data(value);
}

static int controller_command_response(uint8_t command, uint32_t timeout_ms) {
    if (write_command(command) != 0) return -1;
    return read_byte(0, timeout_ms);
}

static int device_write(int aux, uint8_t value) {
    if (aux && write_command(0xd4) != 0) return -1;
    return write_data(value);
}

static int device_command(int aux, uint8_t command, int has_data, uint8_t data) {
    for (int attempt = 0; attempt < 3; attempt++) {
        if (device_write(aux, command) != 0) return -1;
        int response = -1;
        for (int i = 0; i < 8; i++) {
            response = read_byte(aux, 500);
            if (response == 0xfa || response == 0xfe || response < 0) break;
        }
        if (response == 0xfe) continue;
        if (response != 0xfa) return -1;
        if (!has_data) return 0;
        if (device_write(aux, data) != 0) return -1;
        for (int i = 0; i < 8; i++) {
            response = read_byte(aux, 500);
            if (response == 0xfa || response == 0xfe || response < 0) break;
        }
        if (response == 0xfa) return 0;
        if (response != 0xfe) return -1;
    }
    return -1;
}

static int device_reset(int aux, int *bat, int *id, int *id2) {
    *bat = -1;
    *id = -1;
    *id2 = -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (device_write(aux, 0xff) != 0) continue;
        int response = -1;
        for (int i = 0; i < 8; i++) {
            response = read_byte(aux, 500);
            if (response == 0xfa || response == 0xfe || response < 0) break;
        }
        if (response != 0xfa) continue;
        *bat = read_byte(aux, 1000);
        if (*bat != 0xaa) continue;
        if (aux) {
            *id = read_byte(aux, 500);
            if (*id >= 0) return 0;
        } else {
            *id = read_byte(aux, 100);
            if (*id == 0xab) *id2 = read_byte(aux, 100);
            return 0;
        }
    }
    return -1;
}

static int mouse_status_bytes(uint8_t param[3]) {
    if (device_command(1, 0xe9, 0, 0) != 0) return -1;
    for (int i = 0; i < 3; i++) {
        int value = read_byte(1, 250);
        if (value < 0) return -1;
        param[i] = (uint8_t)value;
    }
    return 0;
}

static int synaptics_identify(uint8_t param[3]) {
    for (int i = 0; i < 4; i++) {
        if (device_command(1, 0xe8, 1, 0) != 0) return -1;
    }
    return mouse_status_bytes(param);
}

static int elantech_identify(uint8_t param[3]) {
    if (device_command(1, 0xf5, 0, 0) != 0) return -1;
    for (int i = 0; i < 3; i++) {
        if (device_command(1, 0xe6, 0, 0) != 0) return -1;
    }
    return mouse_status_bytes(param);
}

static void apply_desired_config(void) {
    int config = read_config();
    if (config < 0) return;
    uint8_t wanted = (uint8_t)((config & 0x04) | (desired_config & ~0x04));
    if ((uint8_t)config != wanted) write_config(wanted);
}

static void init_keyboard(void) {
    int bat = -1;
    int id = -1;
    int id2 = -1;
    if (device_reset(0, &bat, &id, &id2) != 0) {
        kprintf("keyboard: PS/2 keyboard reset failed bat=%d id=%d; polling fallback armed\n",
                bat, id);
        device_command(0, 0xf4, 0, 0);
        return;
    }
    int set_ok = device_command(0, 0xf0, 1, 0x02) == 0;
    int enable_ok = device_command(0, 0xf4, 0, 0) == 0;
    if (id >= 0 && id2 >= 0) {
        kprintf("keyboard: PS/2 keyboard ready on IRQ1 bat=0x%02x id=0x%02x%02x scancode-set-2=%s enable=%s\n",
                bat, id, id2, set_ok ? "ack" : "assumed", enable_ok ? "ack" : "failed");
    } else if (id >= 0) {
        kprintf("keyboard: PS/2 keyboard ready on IRQ1 bat=0x%02x id=0x%02x scancode-set-2=%s enable=%s\n",
                bat, id, set_ok ? "ack" : "assumed", enable_ok ? "ack" : "failed");
    } else {
        kprintf("keyboard: PS/2 keyboard ready on IRQ1 bat=0x%02x id=none scancode-set-2=%s enable=%s\n",
                bat, set_ok ? "ack" : "assumed", enable_ok ? "ack" : "failed");
    }
}

static void init_mouse(void) {
    mouse_configure(0, 0);
    if (!dual_channel) {
        kprintf("mouse: no second PS/2 channel; touchpad unavailable\n");
        return;
    }
    int bat = -1;
    int id = -1;
    int id2 = -1;
    if (device_reset(1, &bat, &id, &id2) != 0) {
        kprintf("mouse: PS/2 touchpad reset failed bat=%d id=%d; polling fallback armed\n",
                bat, id);
        return;
    }
    const char *type = "ps2";
    uint8_t param[3] = {0, 0, 0};
    int identified = 0;
    if (device_command(1, 0xf5, 0, 0) == 0 && synaptics_identify(param) == 0 &&
        param[1] == 0x47) {
        type = "synaptics";
        identified = 1;
    } else if (elantech_identify(param) == 0 && param[0] == 0x3c &&
               param[1] == 0x03 && (param[2] == 0xc8 || param[2] == 0x00)) {
        type = "elantech";
        identified = 1;
    }
    if (device_reset(1, &bat, &id, &id2) != 0) {
        kprintf("mouse: PS/2 touchpad reset after identify failed type=%s bat=%d id=%d\n",
                type, bat, id);
        return;
    }
    int wheel = 0;
    if (device_command(1, 0xf3, 1, 200) == 0 &&
        device_command(1, 0xf3, 1, 100) == 0 &&
        device_command(1, 0xf3, 1, 80) == 0 &&
        device_command(1, 0xf2, 0, 0) == 0) {
        int wheel_id = read_byte(1, 250);
        if (wheel_id == 3 || wheel_id == 4) {
            wheel = 1;
            id = wheel_id;
        }
    }
    device_command(1, 0xf3, 1, 100);
    device_command(1, 0xe8, 1, 0x03);
    device_command(1, 0xe6, 0, 0);
    if (device_command(1, 0xf4, 0, 0) != 0) {
        kprintf("mouse: PS/2 touchpad did not enable reporting type=%s id=0x%02x\n",
                type, id);
        return;
    }
    mouse_configure(1, wheel);
    if (identified) {
        kprintf("mouse: PS/2 mouse ready on IRQ12 type=%s id=0x%02x identify=%02x %02x %02x wheel=%s\n",
                type, id, param[0], param[1], param[2], wheel ? "yes" : "no");
    } else {
        kprintf("mouse: PS/2 mouse ready on IRQ12 type=%s id=0x%02x wheel=%s\n",
                type, id, wheel ? "yes" : "no");
    }
}

void i8042_init(void) {
    pic_mask(1);
    pic_mask(12);
    uint8_t initial_status = inb(I8042_STATUS);
    write_command(0xad);
    write_command(0xa7);
    drain_controller(50);
    int initial_config = read_config();
    if (initial_config < 0) {
        kprintf("i8042: controller not responding status=0x%02x config=unavailable; PS/2 input disabled\n",
                initial_status);
        return;
    }
    int self_test = controller_command_response(0xaa, 500);
    int config = read_config();
    if (config < 0) config = initial_config;
    dual_channel = 0;
    if (write_command(0xa8) == 0) {
        int aux_config = read_config();
        if (aux_config >= 0 && !(aux_config & 0x20)) dual_channel = 1;
        write_command(0xa7);
    }
    int keyboard_port = controller_command_response(0xab, 500);
    int aux_port = dual_channel ? controller_command_response(0xa9, 500) : -1;
    desired_config = (uint8_t)((config & 0x04) | 0x41);
    if (dual_channel) desired_config = (uint8_t)(desired_config | 0x02);
    else desired_config = (uint8_t)(desired_config | 0x20);
    write_config(desired_config);
    int final_config = read_config();
    if (final_config < 0) final_config = desired_config;
    kprintf("i8042: status=0x%02x config=0x%02x->0x%02x dual=%s self-test=%s keyboard-port=%s aux-port=%s\n",
            initial_status, initial_config, final_config,
            dual_channel ? "yes" : "no",
            self_test == 0x55 ? "pass" : "fail",
            keyboard_port == 0 ? "pass" : "fail",
            !dual_channel ? "none" : aux_port == 0 ? "pass" : "fail");
    write_command(0xae);
    if (dual_channel) write_command(0xa8);
    apply_desired_config();
    controller_ready = 1;
    init_keyboard();
    init_mouse();
    apply_desired_config();
    pic_unmask(1);
    if (mouse_present()) pic_unmask(12);
    polling_ready = 1;
    i8042_poll();
}

void i8042_restore_keyboard(void) {
    if (!controller_ready) return;
    uint64_t flags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(flags) :: "memory");
    pic_mask(1);
    write_command(0xae);
    apply_desired_config();
    device_command(0, 0xf0, 1, 0x02);
    device_command(0, 0xf4, 0, 0);
    pic_unmask(1);
    if (flags & 0x200) sti();
}

void i8042_poll(void) {
    if (!polling_ready || !controller_ready) return;
    if (!keyboard_module_owned()) {
        int queued_keyboard;
        while ((queued_keyboard = queue_pop(&keyboard_queue)) >= 0)
            keyboard_handle_byte((uint8_t)queued_keyboard);
    }
    int queued_mouse;
    while ((queued_mouse = queue_pop(&mouse_queue)) >= 0)
        mouse_handle_byte((uint8_t)queued_mouse);
    for (int i = 0; i < 64; i++) {
        uint8_t status = inb(I8042_STATUS);
        if (!(status & I8042_STATUS_OUTPUT)) return;
        int aux = (status & I8042_STATUS_AUX) != 0;
        if (!aux && keyboard_module_owned()) return;
        uint8_t value = inb(I8042_DATA);
        if (aux) mouse_handle_byte(value);
        else keyboard_handle_byte(value);
    }
}
