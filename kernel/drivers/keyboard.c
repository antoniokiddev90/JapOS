#include "kernel.h"

static int shift_down;
static int ctrl_down;
static int caps_lock;
static int extended;
static int module_owned;
static const char keymap_normal[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' ', 0
};
static const char keymap_shift[128] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' ', 0
};
void keyboard_init(void) {
    while (inb(0x64) & 0x01) inb(0x60);
    outb(0x64, 0xae);
}
static void send_escape(const char *seq) {
    while (*seq) console_input_byte((uint8_t)*seq++);
}
int keyboard_module_owned(void) {
    return module_owned;
}
static int controller_wait_write(void) {
    for (int i = 0; i < 100000; i++) {
        if (!(inb(0x64) & 0x02)) return 0;
    }
    return -1;
}
static int controller_read_keyboard_byte(void) {
    for (int i = 0; i < 100000; i++) {
        uint8_t status = inb(0x64);
        if ((status & 0x01) && !(status & 0x20)) return inb(0x60);
    }
    return -1;
}
static void keyboard_restore_builtin_mode(void) {
    if (controller_wait_write() != 0) return;
    outb(0x64, 0x20);
    int command = controller_read_keyboard_byte();
    if (command >= 0 && !(command & 0x40)) {
        if (controller_wait_write() != 0) return;
        outb(0x64, 0x60);
        if (controller_wait_write() != 0) return;
        outb(0x60, (uint8_t)(command | 0x40));
    }
    const uint8_t sequence[2] = {0xf0, 0x02};
    for (int i = 0; i < 2; i++) {
        if (controller_wait_write() != 0) return;
        outb(0x60, sequence[i]);
        for (int j = 0; j < 16; j++) {
            int response = controller_read_keyboard_byte();
            if (response == 0xfa || response < 0) break;
        }
    }
}
void keyboard_set_module_owned(int owned) {
    shift_down = 0;
    ctrl_down = 0;
    caps_lock = 0;
    extended = 0;
    if (owned) {
        module_owned = 1;
        return;
    }
    outb(0x64, 0xae);
    keyboard_restore_builtin_mode();
    module_owned = 0;
    for (int i = 0; i < 32; i++) {
        uint8_t status = inb(0x64);
        if (!(status & 0x01) || (status & 0x20)) break;
        keyboard_irq();
    }
}
void keyboard_irq(void) {
    if (module_owned) return;
    uint8_t scancode = inb(0x60);
    if (scancode == 0xe0) {
        extended = 1;
        return;
    }
    int released = (scancode & 0x80) != 0;
    uint8_t code = scancode & 0x7f;
    if (extended) {
        extended = 0;
        if (released) {
            if (code == 0x1d) ctrl_down = 0;
            return;
        }
        switch (code) {
        case 0x48: send_escape("\033[A"); return;
        case 0x50: send_escape("\033[B"); return;
        case 0x4d: send_escape("\033[C"); return;
        case 0x4b: send_escape("\033[D"); return;
        case 0x47: send_escape("\033[H"); return;
        case 0x4f: send_escape("\033[F"); return;
        case 0x49: send_escape("\033[5~"); return;
        case 0x51: send_escape("\033[6~"); return;
        case 0x53: send_escape("\033[3~"); return;
        case 0x1d: ctrl_down = 1; return;
        default: return;
        }
    }
    if (code == 0x2a || code == 0x36) {
        shift_down = !released;
        return;
    }
    if (code == 0x1d) {
        ctrl_down = !released;
        return;
    }
    if (released) return;
    if (code == 0x3a) {
        caps_lock = !caps_lock;
        return;
    }
    if (code >= 128) return;
    char c = shift_down ? keymap_shift[code] : keymap_normal[code];
    if (!c) return;
    if (caps_lock && c >= 'a' && c <= 'z') c = c - 'a' + 'A';
    else if (caps_lock && c >= 'A' && c <= 'Z' && shift_down) c = c - 'A' + 'a';
    if (ctrl_down && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
        c = (char)((c | 32) - 'a' + 1);
    }
    console_input_byte((uint8_t)c);
}
