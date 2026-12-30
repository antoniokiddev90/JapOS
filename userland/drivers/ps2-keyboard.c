#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define PS2_DATA 0x60U
#define PS2_STATUS 0x64U
#define PS2_COMMAND 0x64U

static int shift_down;
static int ctrl_down;
static int caps_lock;
static int num_lock;
static int extended;
static uint64_t keys_injected;
static int saved_command_byte = -1;

static const char keymap_normal[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0, 'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};
static const char keymap_shift[128] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static uint8_t port_in(uint32_t port) {
    uint32_t value = 0;
    jmod_port_in(port, 1, &value);
    return (uint8_t)value;
}
static void port_out(uint32_t port, uint8_t value) {
    jmod_port_out(port, 1, value);
}
static int wait_write_ready(void) {
    for (int i = 0; i < 100000; i++) {
        if (!(port_in(PS2_STATUS) & 0x02U)) return 0;
    }
    return -1;
}
static int controller_command_byte(int write, uint8_t value) {
    if (wait_write_ready() != 0) return -1;
    port_out(PS2_COMMAND, write ? 0x60 : 0x20);
    if (write) {
        if (wait_write_ready() != 0) return -1;
        port_out(PS2_DATA, value);
        return 0;
    }
    for (int i = 0; i < 100000; i++) {
        uint8_t status = port_in(PS2_STATUS);
        if ((status & 0x01U) && !(status & 0x20U)) return port_in(PS2_DATA);
    }
    return -1;
}
static void inject(const char *bytes, size_t length) {
    if (jmod_input_inject(bytes, length) > 0) keys_injected++;
}
static void inject_escape(const char *seq) {
    inject(seq, strlen(seq));
}
static void process_scancode(uint8_t scancode);
static int keyboard_command(uint8_t command, int has_data, uint8_t data) {
    if (wait_write_ready() != 0) return -1;
    port_out(PS2_DATA, command);
    for (int stage = 0; stage < (has_data ? 2 : 1); stage++) {
        int acknowledged = 0;
        for (int i = 0; i < 200; i++) {
            uint8_t status = port_in(PS2_STATUS);
            if ((status & 0x01U) && !(status & 0x20U)) {
                uint8_t response = port_in(PS2_DATA);
                if (response == 0xfaU) {
                    acknowledged = 1;
                    break;
                }
                if (response == 0xfeU) return -1;
                process_scancode(response);
            }
            usleep(200);
        }
        if (!acknowledged) return -1;
        if (stage == 0 && has_data) {
            if (wait_write_ready() != 0) return -1;
            port_out(PS2_DATA, data);
        }
    }
    return 0;
}
static void update_leds(void) {
    uint8_t leds = (uint8_t)((caps_lock ? 0x04U : 0U) |
                             (num_lock ? 0x02U : 0U));
    keyboard_command(0xed, 1, leds);
}
static void process_extended(uint8_t code, int released) {
    if (code == 0x1d) {
        ctrl_down = !released;
        return;
    }
    if (released) return;
    switch (code) {
    case 0x48: inject_escape("\033[A"); return;
    case 0x50: inject_escape("\033[B"); return;
    case 0x4d: inject_escape("\033[C"); return;
    case 0x4b: inject_escape("\033[D"); return;
    case 0x47: inject_escape("\033[H"); return;
    case 0x4f: inject_escape("\033[F"); return;
    case 0x49: inject_escape("\033[5~"); return;
    case 0x51: inject_escape("\033[6~"); return;
    case 0x52: inject_escape("\033[2~"); return;
    case 0x53: inject_escape("\033[3~"); return;
    case 0x1c: inject("\n", 1); return;
    case 0x35: inject("/", 1); return;
    default: return;
    }
}
static void process_function_key(uint8_t code) {
    switch (code) {
    case 0x3b: inject_escape("\033OP"); return;
    case 0x3c: inject_escape("\033OQ"); return;
    case 0x3d: inject_escape("\033OR"); return;
    case 0x3e: inject_escape("\033OS"); return;
    case 0x3f: inject_escape("\033[15~"); return;
    case 0x40: inject_escape("\033[17~"); return;
    case 0x41: inject_escape("\033[18~"); return;
    case 0x42: inject_escape("\033[19~"); return;
    case 0x43: inject_escape("\033[20~"); return;
    case 0x44: inject_escape("\033[21~"); return;
    case 0x57: inject_escape("\033[23~"); return;
    case 0x58: inject_escape("\033[24~"); return;
    default: return;
    }
}
static void process_scancode(uint8_t scancode) {
    if (scancode == 0xe0U) {
        extended = 1;
        return;
    }
    if (scancode == 0xe1U) return;
    int released = (scancode & 0x80U) != 0;
    uint8_t code = (uint8_t)(scancode & 0x7fU);
    if (extended) {
        extended = 0;
        process_extended(code, released);
        return;
    }
    if (code == 0x2a || code == 0x36) {
        shift_down = !released;
        return;
    }
    if (code == 0x1d) {
        ctrl_down = !released;
        return;
    }
    if (code == 0x38) return;
    if (released) return;
    if (code == 0x3a) {
        caps_lock = !caps_lock;
        update_leds();
        return;
    }
    if (code == 0x45) {
        num_lock = !num_lock;
        update_leds();
        return;
    }
    if (code >= 0x3b && code <= 0x44) {
        process_function_key(code);
        return;
    }
    if (code == 0x57 || code == 0x58) {
        process_function_key(code);
        return;
    }
    if (!num_lock && code >= 0x47 && code <= 0x53) {
        process_extended(code, 0);
        return;
    }
    char c = shift_down ? keymap_shift[code] : keymap_normal[code];
    if (!c) return;
    if (caps_lock && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    else if (caps_lock && c >= 'A' && c <= 'Z' && shift_down)
        c = (char)(c - 'A' + 'a');
    if (ctrl_down) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
            c = (char)((c | 32) - 'a' + 1);
        else if (c == '[') c = 27;
        else if (c == '\\') c = 28;
        else if (c == ']') c = 29;
        else if (c == '^' || c == '6') c = 30;
        else if (c == '_' || c == '-') c = 31;
        else if (c == ' ') c = 0;
        else if (c == '?' || c == '/') c = 127;
    }
    inject(&c, 1);
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_KEYBOARD;
    strncpy(reg.name, "ps2-keyboard", sizeof(reg.name) - 1);
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("ps2-keyboard: failed to register keyboard interface");
        return 1;
    }
    if (wait_write_ready() == 0) port_out(PS2_COMMAND, 0xae);
    saved_command_byte = controller_command_byte(0, 0);
    if (saved_command_byte >= 0) {
        uint8_t command = (uint8_t)saved_command_byte;
        command &= (uint8_t)~0x40U;
        command &= (uint8_t)~0x10U;
        controller_command_byte(1, command);
    }
    for (int i = 0; i < 64; i++) {
        uint8_t status = port_in(PS2_STATUS);
        if (!(status & 0x01U) || (status & 0x20U)) break;
        port_in(PS2_DATA);
    }
    int set1 = keyboard_command(0xf0, 1, 0x01) == 0;
    keyboard_command(0xf4, 0, 0);
    update_leds();
    jmod_ready();
    char message[160];
    snprintf(message, sizeof(message),
             "ps2-keyboard ready ports=0x60/0x64 scancode-set-1=%s polling",
             set1 ? "confirmed" : "assumed");
    jmod_log(message);
    while (!jmod_should_stop()) {
        int handled = 0;
        for (int i = 0; i < 64; i++) {
            uint8_t status = port_in(PS2_STATUS);
            if (!(status & 0x01U) || (status & 0x20U)) break;
            process_scancode(port_in(PS2_DATA));
            handled = 1;
        }
        if (!handled) usleep(2000);
    }
    keyboard_command(0xf0, 1, 0x02);
    if (saved_command_byte >= 0)
        controller_command_byte(1, (uint8_t)saved_command_byte);
    snprintf(message, sizeof(message), "ps2-keyboard stopping keys=%llu",
             (unsigned long long)keys_injected);
    jmod_log(message);
    return 0;
}
