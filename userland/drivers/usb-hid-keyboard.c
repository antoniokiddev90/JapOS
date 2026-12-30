#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/jmod.h>
#include <unistd.h>
#include "usb_ipc.h"

static struct usb_client clients[3];
static const char *const service_names[3] = {"usb-uhci", "usb-ehci",
                                             "usb-xhci"};
static int bound = -1;
static struct usb_hid_info hid;
static uint8_t previous_keys[6];
static int caps_lock;
static int num_lock;
static uint64_t keys_injected;
static uint64_t reconnect_after_ms[3];

static int ipc_call(uint32_t op, const uint8_t setup[8], uint8_t *data,
                    uint32_t length, uint32_t timeout_ms) {
    if (bound < 0) return -ENODEV;
    return usb_client_call(&clients[bound], op, setup, data, length,
                           timeout_ms, 0);
}
static int hid_control(const uint8_t setup[8], uint8_t *data, uint32_t length) {
    return ipc_call(USB_IPC_OP_CONTROL_HID, setup, data, length, 2000);
}
static void update_leds(void) {
    uint8_t setup[8];
    uint8_t leds = (uint8_t)((num_lock ? 0x01U : 0U) |
                             (caps_lock ? 0x02U : 0U));
    usb_make_setup(setup, 0x21, 0x09, 0x0200,
                   (uint16_t)hid.interface_number, 1);
    hid_control(setup, &leds, 1);
}
static void inject(const char *bytes, size_t length) {
    if (jmod_input_inject(bytes, length) > 0) keys_injected++;
}
static void inject_escape(const char *seq) {
    inject(seq, strlen(seq));
}
static char usage_char(uint8_t usage, int shift) {
    static const char digits[] = "1234567890";
    static const char digits_shift[] = "!@#$%^&*()";
    if (usage >= 0x04 && usage <= 0x1d) {
        char c = (char)('a' + usage - 0x04);
        if (shift != caps_lock) c = (char)(c - 'a' + 'A');
        return c;
    }
    if (usage >= 0x1e && usage <= 0x27)
        return shift ? digits_shift[usage - 0x1e] : digits[usage - 0x1e];
    switch (usage) {
    case 0x28: return '\n';
    case 0x29: return 27;
    case 0x2a: return '\b';
    case 0x2b: return '\t';
    case 0x2c: return ' ';
    case 0x2d: return shift ? '_' : '-';
    case 0x2e: return shift ? '+' : '=';
    case 0x2f: return shift ? '{' : '[';
    case 0x30: return shift ? '}' : ']';
    case 0x31: return shift ? '|' : '\\';
    case 0x33: return shift ? ':' : ';';
    case 0x34: return shift ? '"' : '\'';
    case 0x35: return shift ? '~' : '`';
    case 0x36: return shift ? '<' : ',';
    case 0x37: return shift ? '>' : '.';
    case 0x38: return shift ? '?' : '/';
    case 0x54: return '/';
    case 0x55: return '*';
    case 0x56: return '-';
    case 0x57: return '+';
    case 0x58: return '\n';
    case 0x63: return '.';
    default: return 0;
    }
}
static int process_usage(uint8_t usage, uint8_t modifiers) {
    int shift = (modifiers & 0x22U) != 0;
    int ctrl = (modifiers & 0x11U) != 0;
    if (usage == 0x39) {
        caps_lock = !caps_lock;
        update_leds();
        return 0;
    }
    if (usage == 0x53) {
        num_lock = !num_lock;
        update_leds();
        return 0;
    }
    if (!num_lock && usage >= 0x59 && usage <= 0x63) {
        switch (usage) {
        case 0x59: inject_escape("\033[F"); return 0;
        case 0x5a: inject_escape("\033[B"); return 0;
        case 0x5b: inject_escape("\033[6~"); return 0;
        case 0x5c: inject_escape("\033[D"); return 0;
        case 0x5e: inject_escape("\033[C"); return 0;
        case 0x5f: inject_escape("\033[H"); return 0;
        case 0x60: inject_escape("\033[A"); return 0;
        case 0x61: inject_escape("\033[5~"); return 0;
        case 0x62: inject_escape("\033[2~"); return 0;
        case 0x63: inject_escape("\033[3~"); return 0;
        default: return 0;
        }
    }
    if (num_lock && usage >= 0x59 && usage <= 0x62) {
        char c = usage == 0x62 ? '0' : (char)('1' + usage - 0x59);
        inject(&c, 1);
        return 0;
    }
    switch (usage) {
    case 0x3a: inject_escape("\033OP"); return 0;
    case 0x3b: inject_escape("\033OQ"); return 0;
    case 0x3c: inject_escape("\033OR"); return 0;
    case 0x3d: inject_escape("\033OS"); return 0;
    case 0x3e: inject_escape("\033[15~"); return 0;
    case 0x3f: inject_escape("\033[17~"); return 0;
    case 0x40: inject_escape("\033[18~"); return 0;
    case 0x41: inject_escape("\033[19~"); return 0;
    case 0x42: inject_escape("\033[20~"); return 0;
    case 0x43: inject_escape("\033[21~"); return 0;
    case 0x44: inject_escape("\033[23~"); return 0;
    case 0x45: inject_escape("\033[24~"); return 0;
    case 0x49: inject_escape("\033[2~"); return 0;
    case 0x4a: inject_escape("\033[H"); return 0;
    case 0x4b: inject_escape("\033[5~"); return 0;
    case 0x4c: inject_escape("\033[3~"); return 0;
    case 0x4d: inject_escape("\033[F"); return 0;
    case 0x4e: inject_escape("\033[6~"); return 0;
    case 0x4f: inject_escape("\033[C"); return 0;
    case 0x50: inject_escape("\033[D"); return 0;
    case 0x51: inject_escape("\033[B"); return 0;
    case 0x52: inject_escape("\033[A"); return 0;
    default: break;
    }
    char c = usage_char(usage, shift);
    if (!c) return 0;
    if (ctrl) {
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
    return 0;
}
static void process_report(const uint8_t report[8]) {
    uint8_t modifiers = report[0];
    for (int i = 0; i < 6; i++) {
        uint8_t usage = report[2 + i];
        if (usage == 0 || usage == 0x01) continue;
        int already = 0;
        for (int j = 0; j < 6; j++) {
            if (previous_keys[j] == usage) already = 1;
        }
        if (!already) process_usage(usage, modifiers);
    }
    memcpy(previous_keys, report + 2, 6);
}
static void unbind_keyboard(const char *reason) {
    if (bound < 0) return;
    char message[192];
    snprintf(message, sizeof(message),
             "usb-hid-keyboard device removed via %s generation=%u (%s), waiting for a keyboard to return",
             service_names[bound], hid.generation, reason);
    jmod_log(message);
    clients[bound].generation = 0;
    bound = -1;
    memset(&hid, 0, sizeof(hid));
    memset(previous_keys, 0, sizeof(previous_keys));
}

static void configure_keyboard(void) {
    uint8_t setup[8];
    usb_make_setup(setup, 0x21, 0x0b, 0, (uint16_t)hid.interface_number, 0);
    int protocol_result = hid_control(setup, NULL, 0);
    usb_make_setup(setup, 0x21, 0x0a, 0, (uint16_t)hid.interface_number, 0);
    int idle_result = hid_control(setup, NULL, 0);
    memset(previous_keys, 0, sizeof(previous_keys));
    update_leds();
    char message[224];
    snprintf(message, sizeof(message),
             "usb-hid-keyboard ready %04x:%04x via %s generation=%u interrupt-in=%u/%u boot-protocol=%s set-idle=%s",
             hid.vendor, hid.product, service_names[bound], hid.generation,
             hid.interrupt_ep, hid.interrupt_max,
             protocol_result >= 0 ? "set" : "assumed",
             idle_result >= 0 ? "set" : "assumed");
    jmod_log(message);
}

static void poll_hosts(uint64_t now) {
    int candidate = -1;
    struct usb_hid_info candidate_info;
    memset(&candidate_info, 0, sizeof(candidate_info));
    for (int i = 0; i < 3; i++) {
        if (clients[i].fd < 0) {
            if (now < reconnect_after_ms[i]) continue;
            int fd = ipc_connect(service_names[i], 0);
            if (fd < 0) {
                reconnect_after_ms[i] = now + 1000;
                continue;
            }
            clients[i].fd = fd;
            clients[i].next_id = 0;
            clients[i].generation = 0;
        }
        int result = usb_client_call(&clients[i], USB_IPC_OP_QUERY_HID, NULL,
                                     NULL, 0, 1000, 700);
        if (result == -EIO) {
            close(clients[i].fd);
            clients[i].fd = -1;
            reconnect_after_ms[i] = now + 500;
            if (bound == i) unbind_keyboard("controller connection lost");
            continue;
        }
        if (result == -ETIMEDOUT) continue;
        struct usb_hid_info info;
        memcpy(&info, &clients[i].response.device, sizeof(info));
        if (bound == i &&
            (!info.present || info.generation != hid.generation)) {
            unbind_keyboard(info.present ? "device replaced"
                                         : "device disconnected");
        }
        if (info.present && candidate < 0 && bound != i) {
            candidate = i;
            candidate_info = info;
        }
    }
    if (bound < 0 && candidate >= 0) {
        bound = candidate;
        hid = candidate_info;
        clients[candidate].generation = candidate_info.generation;
        configure_keyboard();
    }
}

int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    bound = -1;
    for (int i = 0; i < 3; i++) clients[i].fd = -1;
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_KEYBOARD;
    strncpy(reg.name, "usb-hid-keyboard", sizeof(reg.name) - 1);
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("usb-hid-keyboard: failed to register keyboard interface");
        return 1;
    }
    jmod_ready();
    jmod_log("usb-hid-keyboard registered for USB hotplug, waiting for a boot keyboard on usb-uhci, usb-ehci or usb-xhci");
    int errors = 0;
    uint64_t next_query_ms = 0;
    while (!jmod_should_stop()) {
        uint64_t now = usb_now_ms();
        if (bound < 0) {
            if (now >= next_query_ms) {
                poll_hosts(now);
                next_query_ms = usb_now_ms() + 250;
            }
            if (bound < 0) {
                usleep(50000);
                continue;
            }
        }
        uint8_t report[8];
        memset(report, 0, sizeof(report));
        int result = ipc_call(USB_IPC_OP_INTERRUPT_IN, NULL, report,
                              sizeof(report), 300);
        if (result == -ETIMEDOUT) {
            errors = 0;
            if (usb_now_ms() >= next_query_ms) {
                poll_hosts(usb_now_ms());
                next_query_ms = usb_now_ms() + 1000;
            }
            continue;
        }
        if (result == -ENODEV) {
            unbind_keyboard("device disconnected");
            errors = 0;
            next_query_ms = 0;
            continue;
        }
        if (result < 0) {
            if (result == USB_IPC_STALL) {
                uint8_t setup[8];
                usb_make_setup(setup, 0x02, 1, 0,
                               (uint16_t)(0x80U | hid.interrupt_ep), 0);
                hid_control(setup, NULL, 0);
            }
            if (++errors > 20) {
                poll_hosts(usb_now_ms());
                errors = 0;
                if (bound >= 0) usleep(100000);
            } else {
                usleep(50000);
            }
            continue;
        }
        errors = 0;
        if (result >= 3) process_report(report);
    }
    for (int i = 0; i < 3; i++) {
        if (clients[i].fd >= 0) close(clients[i].fd);
    }
    char message[128];
    snprintf(message, sizeof(message), "usb-hid-keyboard stopping keys=%llu",
             (unsigned long long)keys_injected);
    jmod_log(message);
    return 0;
}
