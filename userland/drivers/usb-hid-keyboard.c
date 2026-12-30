#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/jmod.h>
#include <unistd.h>
#include "usb_ipc.h"

static int ipc_fd;
static const char *service_name;
static struct usb_hid_info hid;
static struct usb_ipc_request request;
static struct usb_ipc_response response;
static uint32_t next_id;
static uint8_t previous_keys[6];
static int caps_lock;
static int num_lock;
static uint64_t keys_injected;

static int ipc_call(uint32_t op, const uint8_t setup[8], uint8_t *data,
                    uint32_t length, uint32_t timeout_ms) {
    memset(&request, 0, sizeof(request));
    request.op = op;
    request.id = ++next_id;
    request.length = length;
    request.timeout_ms = timeout_ms;
    if (setup) memcpy(request.setup, setup, 8);
    if (data && length && op != USB_IPC_OP_INTERRUPT_IN)
        memcpy(request.data, data, length);
    size_t send_length = sizeof(request) - USB_IPC_DATA_MAX +
                         (op == USB_IPC_OP_INTERRUPT_IN ? 0 : length);
    if (ipc_send(ipc_fd, &request, send_length, 0) < 0) return -EIO;
    struct pollfd pfd;
    pfd.fd = ipc_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int ready = poll(&pfd, 1, (int)timeout_ms + 2000);
    if (ready <= 0) return -ETIMEDOUT;
    ssize_t received = ipc_recv(ipc_fd, &response, sizeof(response), 0);
    if (received <= 0) return -EIO;
    if (response.op != op || response.id != request.id) return -EIO;
    if (response.status != 0) return response.status;
    if (data && response.length) {
        uint32_t copy = response.length;
        if (copy > length) copy = length;
        memcpy(data, response.data, copy);
    }
    return (int)response.length;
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
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    ipc_fd = -1;
    const char *services[] = {"usb-uhci", "usb-ehci", "usb-xhci"};
    for (int i = 0; i < 3; i++) {
        int fd = ipc_connect(services[i], 0);
        if (fd < 0) continue;
        ipc_fd = fd;
        service_name = services[i];
        next_id = 0;
        int result = ipc_call(USB_IPC_OP_QUERY_HID, NULL, NULL, 0, 3000);
        if (result >= 0 && response.device.present) {
            memcpy(&hid, &response.device, sizeof(hid));
            break;
        }
        close(fd);
        ipc_fd = -1;
        service_name = NULL;
    }
    if (ipc_fd < 0) {
        jmod_log("no USB HID boot keyboard on any USB host controller");
        fprintf(stderr,
                "usb-hid-keyboard: no USB HID boot keyboard on any USB host controller\n");
        return 1;
    }
    uint8_t setup[8];
    usb_make_setup(setup, 0x21, 0x0b, 0, (uint16_t)hid.interface_number, 0);
    int protocol_result = hid_control(setup, NULL, 0);
    usb_make_setup(setup, 0x21, 0x0a, 0, (uint16_t)hid.interface_number, 0);
    int idle_result = hid_control(setup, NULL, 0);
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_KEYBOARD;
    strncpy(reg.name, "usb-hid-keyboard", sizeof(reg.name) - 1);
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("usb-hid-keyboard: failed to register keyboard interface");
        close(ipc_fd);
        return 1;
    }
    update_leds();
    jmod_ready();
    char message[224];
    snprintf(message, sizeof(message),
             "usb-hid-keyboard ready %04x:%04x via %s interrupt-in=%u/%u boot-protocol=%s set-idle=%s",
             hid.vendor, hid.product, service_name, hid.interrupt_ep,
             hid.interrupt_max, protocol_result >= 0 ? "set" : "assumed",
             idle_result >= 0 ? "set" : "assumed");
    jmod_log(message);
    int errors = 0;
    int controller_lost = 0;
    while (!jmod_should_stop()) {
        uint8_t report[8];
        memset(report, 0, sizeof(report));
        int result = ipc_call(USB_IPC_OP_INTERRUPT_IN, NULL, report,
                              sizeof(report), 300);
        if (result == -ETIMEDOUT) {
            errors = 0;
            continue;
        }
        if (result < 0) {
            struct pollfd pfd;
            pfd.fd = ipc_fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            if (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLHUP | POLLERR))) {
                controller_lost = 1;
                break;
            }
            if (++errors > 50) {
                controller_lost = 1;
                break;
            }
            usleep(50000);
            continue;
        }
        errors = 0;
        if (result >= 3) process_report(report);
    }
    close(ipc_fd);
    if (controller_lost) {
        jmod_log("USB host controller connection lost, usb-hid-keyboard removed");
        return 1;
    }
    snprintf(message, sizeof(message), "usb-hid-keyboard stopping keys=%llu",
             (unsigned long long)keys_injected);
    jmod_log(message);
    return 0;
}
