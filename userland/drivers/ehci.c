#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>
#include "usb_ipc.h"

#define EHCI_DMA_SIZE 32768
#define EHCI_PERIODIC_OFF 0
#define EHCI_QH_OFF 4096
#define EHCI_QTD_OFF 8192
#define EHCI_DATA_OFF 16384
#define EHCI_PID_OUT 0
#define EHCI_PID_IN 1
#define EHCI_PID_SETUP 2

struct ehci_qtd {
    volatile uint32_t next;
    volatile uint32_t alt_next;
    volatile uint32_t token;
    volatile uint32_t buffers[5];
    uint32_t reserved[3];
};

struct ehci_qh {
    volatile uint32_t link;
    volatile uint32_t info1;
    volatile uint32_t info2;
    volatile uint32_t current;
    volatile uint32_t next;
    volatile uint32_t alt_next;
    volatile uint32_t token;
    volatile uint32_t buffers[5];
    uint32_t reserved[8];
};

enum ehci_port_state {
    EHCI_PORT_EMPTY = 0,
    EHCI_PORT_SETTLING,
    EHCI_PORT_CLAIMED_BOT,
    EHCI_PORT_CLAIMED_HID,
    EHCI_PORT_IGNORED,
    EHCI_PORT_HANDED_OFF
};

struct ehci_state {
    volatile uint8_t *mmio;
    uint32_t op_offset;
    uint32_t port_count;
    uint8_t *dma;
    uint64_t dma_phys;
    struct usb_device_info device;
    struct usb_hid_info hid;
    int toggle_in;
    int toggle_out;
    int toggle_intr;
    int bot_port;
    int hid_port;
    int watch_port;
    uint32_t bot_generation;
    uint32_t hid_generation;
    enum ehci_port_state port_state[15];
    uint64_t port_since_ms[15];
    int port_attempts[15];
    int port_slot_busy[15];
    uint64_t last_poll_ms;
};

static struct ehci_state state;

static uint32_t reg_read(uint32_t offset) {
    return *(volatile uint32_t *)(state.mmio + offset);
}
static void reg_write(uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(state.mmio + offset) = value;
}
static uint32_t op_read(uint32_t offset) {
    return reg_read(state.op_offset + offset);
}
static void op_write(uint32_t offset, uint32_t value) {
    reg_write(state.op_offset + offset, value);
}
static void barrier(void) {
    __asm__ volatile("" ::: "memory");
}
static uint32_t dma_phys32(uint32_t offset) {
    return (uint32_t)(state.dma_phys + offset);
}
static struct ehci_qh *queue_head(void) {
    return (struct ehci_qh *)(state.dma + EHCI_QH_OFF);
}

static void ehci_deactivate(void) {
    struct ehci_qh *qh = queue_head();
    qh->info1 |= 1U << 7;
    barrier();
    op_write(0x00, op_read(0x00) | (1U << 6));
    for (int i = 0; i < 100; i++) {
        if (op_read(0x04) & (1U << 5)) break;
        usleep(1000);
    }
    op_write(0x04, 1U << 5);
    qh->info1 &= ~(1U << 7);
    qh->next = 1U;
    qh->token = 0;
    barrier();
    usleep(2000);
}

static int ehci_packet(uint32_t address, uint32_t speed, uint8_t pid,
                       uint8_t endpoint, int toggle, uint8_t *data,
                       uint32_t length, uint32_t max_packet, uint32_t timeout_ms) {
    if (length > max_packet) return -EINVAL;
    if (state.watch_port >= 0 &&
        !(op_read(0x44 + (uint32_t)state.watch_port * 4) & 1U))
        return -ENODEV;
    uint8_t *buffer = state.dma + EHCI_DATA_OFF;
    if (pid != EHCI_PID_IN && length) memcpy(buffer, data, length);
    struct ehci_qtd *qtd = (struct ehci_qtd *)(state.dma + EHCI_QTD_OFF);
    memset(qtd, 0, sizeof(*qtd));
    qtd->next = 1U;
    qtd->alt_next = 1U;
    qtd->token = 0x80U | ((uint32_t)pid << 8) | (3U << 10) | (1U << 15) |
                 (length << 16) | ((uint32_t)toggle << 31);
    uint32_t buffer_phys = dma_phys32(EHCI_DATA_OFF);
    for (int i = 0; i < 5; i++)
        qtd->buffers[i] = (buffer_phys + (uint32_t)i * 4096U) & ~0xfffU;
    qtd->buffers[0] = buffer_phys;
    struct ehci_qh *qh = queue_head();
    uint32_t speed_code = speed == USB_SPEED_HIGH ? 2U :
                          speed == USB_SPEED_LOW ? 1U : 0U;
    uint32_t info1 = address | ((uint32_t)endpoint << 8) |
                     (speed_code << 12) | (1U << 14) | (1U << 15) |
                     (max_packet << 16) | (8U << 28);
    if (endpoint == 0 && speed != USB_SPEED_HIGH)
        info1 |= 1U << 27;
    qh->info1 = info1;
    qh->info2 = 1U << 30;
    qh->current = 0;
    qh->alt_next = 1U;
    qh->token = 0;
    barrier();
    qh->next = dma_phys32(EHCI_QTD_OFF);
    barrier();
    op_write(0x04, 1U << 5);
    op_write(0x00, op_read(0x00) | (1U << 6));
    uint32_t waited = 0;
    for (;;) {
        if (state.watch_port >= 0 &&
            !(op_read(0x44 + (uint32_t)state.watch_port * 4) & 1U)) {
            ehci_deactivate();
            return -ENODEV;
        }
        uint32_t token = qtd->token;
        uint32_t status = token & 0xffU;
        if (status & 0x40U) {
            ehci_deactivate();
            return USB_IPC_STALL;
        }
        if (status & 0x38U) {
            ehci_deactivate();
            return -EIO;
        }
        if (!(status & 0x80U)) {
            uint32_t remaining = (token >> 16) & 0x7fffU;
            uint32_t actual = length >= remaining ? length - remaining : 0;
            if (pid == EHCI_PID_IN && actual) memcpy(data, buffer, actual);
            op_write(0x04, 0x3fU);
            return (int)actual;
        }
        if (waited >= timeout_ms) {
            ehci_deactivate();
            token = qtd->token;
            status = token & 0xffU;
            if (!(status & 0x80U) && !(status & 0x78U)) {
                uint32_t remaining = (token >> 16) & 0x7fffU;
                uint32_t actual = length >= remaining ? length - remaining : 0;
                if (pid == EHCI_PID_IN && actual)
                    memcpy(data, buffer, actual);
                op_write(0x04, 0x3fU);
                return (int)actual;
            }
            return -ETIMEDOUT;
        }
        usleep(200);
        waited++;
        if (waited % 5 == 0) {
            op_write(0x04, 1U << 5);
            op_write(0x00, op_read(0x00) | (1U << 6));
        }
    }
}

static int ehci_transfer(uint32_t address, uint32_t speed, uint8_t pid,
                         uint8_t endpoint, int *toggle, uint8_t *data,
                         uint32_t length, uint32_t max_packet,
                         uint32_t timeout_ms) {
    if (max_packet == 0 || length > USB_IPC_DATA_MAX) return -EINVAL;
    if (length == 0) {
        int result = ehci_packet(address, speed, pid, endpoint, *toggle, data,
                                 0, max_packet, timeout_ms);
        if (result >= 0) *toggle ^= 1;
        return result;
    }
    uint32_t total = 0;
    while (total < length) {
        uint32_t chunk = length - total;
        if (chunk > max_packet) chunk = max_packet;
        int result = ehci_packet(address, speed, pid, endpoint, *toggle,
                                 data + total, chunk, max_packet, timeout_ms);
        if (result < 0) return result;
        *toggle ^= 1;
        total += (uint32_t)result;
        if ((uint32_t)result < chunk) break;
    }
    return (int)total;
}

static int ehci_control_dev(uint32_t address, uint32_t speed, uint32_t ep0_max,
                            const uint8_t setup[8], uint8_t *data,
                            uint32_t length, uint32_t timeout_ms) {
    uint32_t max_packet = ep0_max ? ep0_max : 64;
    int toggle = 0;
    uint8_t setup_copy[8];
    memcpy(setup_copy, setup, 8);
    int result = ehci_transfer(address, speed, EHCI_PID_SETUP, 0, &toggle,
                               setup_copy, 8, max_packet, timeout_ms);
    if (result < 0) return result;
    int direction_in = (setup[0] & 0x80) != 0;
    if (length) {
        toggle = 1;
        result = ehci_transfer(address, speed,
                               direction_in ? EHCI_PID_IN : EHCI_PID_OUT, 0,
                               &toggle, data, length, max_packet, timeout_ms);
        if (result < 0) return result;
    } else {
        result = 0;
    }
    int status_toggle = 1;
    int status_result = ehci_transfer(
        address, speed, length && direction_in ? EHCI_PID_OUT : EHCI_PID_IN, 0,
        &status_toggle, data, 0, max_packet, timeout_ms);
    if (status_result < 0) return status_result;
    return result;
}

static int ehci_control(void *ctx, const uint8_t setup[8], uint8_t *data,
                        uint32_t length, uint32_t timeout_ms) {
    (void)ctx;
    state.watch_port = state.bot_port;
    int result = ehci_control_dev(state.device.address, state.device.speed,
                                  state.device.ep0_max, setup, data, length,
                                  timeout_ms);
    state.watch_port = -1;
    if (result < 0) return result;
    if (setup[0] == 0x02 && setup[1] == 1 && setup[2] == 0 && setup[3] == 0) {
        if (setup[4] & 0x80) state.toggle_in = 0;
        else state.toggle_out = 0;
    }
    if (setup[0] == 0x21 && setup[1] == 0xff) {
        state.toggle_in = 0;
        state.toggle_out = 0;
    }
    return result;
}

static int ehci_hid_control(void *ctx, const uint8_t setup[8], uint8_t *data,
                            uint32_t length, uint32_t timeout_ms) {
    (void)ctx;
    state.watch_port = state.hid_port;
    int result = ehci_control_dev(state.hid.address, state.hid.speed,
                                  state.hid.ep0_max, setup, data, length,
                                  timeout_ms);
    state.watch_port = -1;
    if (result < 0) return result;
    if (setup[0] == 0x02 && setup[1] == 1 && setup[2] == 0 && setup[3] == 0 &&
        (setup[4] & 0x80))
        state.toggle_intr = 0;
    return result;
}

static int ehci_bulk(void *ctx, int direction_in, uint8_t endpoint, uint8_t *data,
                     uint32_t length, uint32_t timeout_ms) {
    (void)ctx;
    state.watch_port = state.bot_port;
    int result;
    if (direction_in)
        result = ehci_transfer(state.device.address, state.device.speed,
                               EHCI_PID_IN, endpoint, &state.toggle_in, data,
                               length, state.device.bulk_in_max, timeout_ms);
    else
        result = ehci_transfer(state.device.address, state.device.speed,
                               EHCI_PID_OUT, endpoint, &state.toggle_out, data,
                               length, state.device.bulk_out_max, timeout_ms);
    state.watch_port = -1;
    return result;
}

static int ehci_interrupt_in(void *ctx, int direction_in, uint8_t endpoint,
                             uint8_t *data, uint32_t length,
                             uint32_t timeout_ms) {
    (void)ctx;
    (void)direction_in;
    state.watch_port = state.hid_port;
    int result = ehci_transfer(state.hid.address, state.hid.speed,
                               EHCI_PID_IN, endpoint, &state.toggle_intr, data,
                               length, state.hid.interrupt_max, timeout_ms);
    state.watch_port = -1;
    return result;
}

static int companion_present(void) {
    static struct jmod_pci_device devices[64];
    int count = jmod_pci_scan(devices, 64);
    if (count < 0) return 0;
    if (count > 64) count = 64;
    for (int i = 0; i < count; i++) {
        uint32_t prog_if = devices[i].class_code & 0xffU;
        uint32_t subclass = (devices[i].class_code >> 8) & 0xffU;
        uint32_t class_code = (devices[i].class_code >> 16) & 0xffU;
        if (class_code == 0x0cU && subclass == 0x03U &&
            (prog_if == 0x00U || prog_if == 0x10U))
            return 1;
    }
    return 0;
}

static int enumerate_port(uint32_t port, uint32_t address) {
    state.watch_port = (int)port;
    uint32_t offset = 0x44 + port * 4;
    uint32_t portsc = op_read(offset);
    if (!(portsc & 1U)) {
        state.watch_port = -1;
        return -ENODEV;
    }
    uint32_t value = (portsc & ~0x2aU & ~(1U << 2)) | (1U << 8) | (1U << 12);
    op_write(offset, value);
    usleep(60000);
    value &= ~(1U << 8);
    op_write(offset, value);
    int enabled = 0;
    for (int i = 0; i < 100; i++) {
        portsc = op_read(offset);
        if (portsc & (1U << 2)) {
            enabled = 1;
            break;
        }
        usleep(1000);
    }
    op_write(offset, (portsc & ~0x2aU) | 0x2aU | (1U << 12));
    uint32_t speed = USB_SPEED_HIGH;
    if (!enabled) {
        if (!(portsc & 1U)) {
            state.watch_port = -1;
            return -ENODEV;
        }
        uint32_t line_status = (portsc >> 10) & 3U;
        if (companion_present()) {
            op_write(offset, (portsc & ~0x2aU) | (1U << 13) | (1U << 12));
            state.port_state[port] = EHCI_PORT_HANDED_OFF;
            state.watch_port = -1;
            char message[128];
            snprintf(message, sizeof(message),
                     "usb-hotplug: EHCI port %u handed to companion controller",
                     port);
            jmod_log(message);
            return USB_ENUM_HANDED_OFF;
        }
        speed = line_status == 1U ? USB_SPEED_LOW : USB_SPEED_FULL;
        op_write(offset, (portsc & ~0x2aU & ~(1U << 13)) | (1U << 2) |
                             (1U << 12));
        usleep(20000);
        portsc = op_read(offset);
        if (!(portsc & (1U << 2))) {
            state.watch_port = -1;
            return -ENODEV;
        }
        char message[128];
        snprintf(message, sizeof(message),
                 "EHCI port %u full/low-speed device without companion, trying direct operation speed=%u",
                 port, speed);
        jmod_log(message);
    }
    usleep(20000);
    struct usb_device_info current;
    memset(&current, 0, sizeof(current));
    current.address = 0;
    current.speed = speed;
    current.ep0_max = speed == USB_SPEED_HIGH ? 64 : 8;
    uint8_t descriptor[512];
    uint8_t setup[8];
    usb_make_setup(setup, 0x80, 6, 0x0100, 0, 8);
    int result = ehci_control_dev(current.address, current.speed,
                                  current.ep0_max, setup, descriptor, 8, 2000);
    if (result < 8) {
        state.watch_port = -1;
        return result < 0 ? result : -EIO;
    }
    uint32_t ep0_max = descriptor[7];
    if (ep0_max != 8 && ep0_max != 16 && ep0_max != 32 && ep0_max != 64) {
        state.watch_port = -1;
        return -EIO;
    }
    current.ep0_max = ep0_max;
    usb_make_setup(setup, 0x00, 5, (uint16_t)address, 0, 0);
    result = ehci_control_dev(current.address, current.speed, current.ep0_max,
                              setup, descriptor, 0, 2000);
    if (result < 0) {
        state.watch_port = -1;
        return result;
    }
    usleep(10000);
    current.address = address;
    usb_make_setup(setup, 0x80, 6, 0x0100, 0, 18);
    result = ehci_control_dev(current.address, current.speed, current.ep0_max,
                              setup, descriptor, 18, 2000);
    if (result < 18) {
        state.watch_port = -1;
        return result < 0 ? result : -EIO;
    }
    current.vendor = descriptor[8] | (descriptor[9] << 8);
    current.product = descriptor[10] | (descriptor[11] << 8);
    usb_make_setup(setup, 0x80, 6, 0x0200, 0, 9);
    result = ehci_control_dev(current.address, current.speed, current.ep0_max,
                              setup, descriptor, 9, 2000);
    if (result < 9) {
        state.watch_port = -1;
        return result < 0 ? result : -EIO;
    }
    uint32_t total = descriptor[2] | (descriptor[3] << 8);
    if (total < 9 || total > sizeof(descriptor)) {
        state.watch_port = -1;
        return -EIO;
    }
    usb_make_setup(setup, 0x80, 6, 0x0200, 0, (uint16_t)total);
    result = ehci_control_dev(current.address, current.speed, current.ep0_max,
                              setup, descriptor, total, 2000);
    if (result < (int)total) {
        state.watch_port = -1;
        return result < 0 ? result : -EIO;
    }
    struct usb_device_info bot = current;
    struct usb_hid_info hid;
    memset(&hid, 0, sizeof(hid));
    hid.address = current.address;
    hid.speed = current.speed;
    hid.vendor = current.vendor;
    hid.product = current.product;
    hid.ep0_max = current.ep0_max;
    int is_bot = usb_parse_bot_config(descriptor, total, &bot) == 0;
    int is_hid = usb_parse_hid_config(descriptor, total, &hid) == 0;
    int take_bot = is_bot && !state.device.present;
    int take_hid = !take_bot && is_hid && !state.hid.present;
    if (!take_bot && !take_hid) {
        state.port_slot_busy[port] =
            (is_bot && state.device.present ? 1 : 0) |
            (is_hid && state.hid.present ? 2 : 0);
        uint32_t current_portsc = op_read(offset);
        op_write(offset, (current_portsc & ~0x2aU & ~(1U << 2) &
                          ~(1U << 8)) |
                             0x2aU | (1U << 12));
        state.watch_port = -1;
        return USB_ENUM_IGNORED;
    }
    uint32_t config_value = take_bot ? bot.config_value : hid.config_value;
    usb_make_setup(setup, 0x00, 9, (uint16_t)config_value, 0, 0);
    result = ehci_control_dev(current.address, current.speed, current.ep0_max,
                              setup, descriptor, 0, 2000);
    if (result < 0) {
        state.watch_port = -1;
        return result;
    }
    if (take_bot) {
        state.device = bot;
        state.device.present = 1;
        state.device.port = port;
        state.device.generation = usb_next_generation(&state.bot_generation);
        state.bot_port = (int)port;
        state.toggle_in = 0;
        state.toggle_out = 0;
        state.port_state[port] = EHCI_PORT_CLAIMED_BOT;
    } else {
        state.hid = hid;
        state.hid.present = 1;
        state.hid.port = port;
        state.hid.generation = usb_next_generation(&state.hid_generation);
        state.hid_port = (int)port;
        state.toggle_intr = 0;
        state.port_state[port] = EHCI_PORT_CLAIMED_HID;
    }
    state.port_attempts[port] = 0;
    state.port_slot_busy[port] = 0;
    state.watch_port = -1;
    return USB_ENUM_CLAIMED;
}

static void ehci_teardown_port(uint32_t port) {
    if (state.bot_port == (int)port && state.device.present) {
        uint32_t vendor = state.device.vendor;
        uint32_t product = state.device.product;
        uint32_t generation = usb_next_generation(&state.bot_generation);
        memset(&state.device, 0, sizeof(state.device));
        state.device.generation = generation;
        state.device.port = port;
        state.bot_port = -1;
        state.toggle_in = 0;
        state.toggle_out = 0;
        usb_hotplug_event("usb-ehci", 0, 0, port, generation, vendor,
                          product);
    }
    if (state.hid_port == (int)port && state.hid.present) {
        uint32_t vendor = state.hid.vendor;
        uint32_t product = state.hid.product;
        uint32_t generation = usb_next_generation(&state.hid_generation);
        memset(&state.hid, 0, sizeof(state.hid));
        state.hid.generation = generation;
        state.hid.port = port;
        state.hid_port = -1;
        state.toggle_intr = 0;
        usb_hotplug_event("usb-ehci", 0, 1, port, generation, vendor,
                          product);
    }
}

static void ehci_poll(void *ctx) {
    (void)ctx;
    uint64_t now = usb_now_ms();
    if (now - state.last_poll_ms < 100) return;
    state.last_poll_ms = now;
    for (uint32_t port = 0; port < state.port_count; port++) {
        uint32_t offset = 0x44 + port * 4;
        uint32_t portsc = op_read(offset);
        if (portsc & (1U << 13)) {
            state.port_state[port] = EHCI_PORT_HANDED_OFF;
            continue;
        }
        if (portsc & 0x2aU)
            op_write(offset, (portsc & ~0x2aU & ~(1U << 8)) | 0x2aU |
                                 (1U << 12));
        int connected = (portsc & 1U) != 0;
        if (!connected) {
            if (state.port_state[port] != EHCI_PORT_EMPTY &&
                state.port_state[port] != EHCI_PORT_HANDED_OFF)
                ehci_teardown_port(port);
            state.port_state[port] = EHCI_PORT_EMPTY;
            state.port_attempts[port] = 0;
            state.port_slot_busy[port] = 0;
            continue;
        }
        if (state.port_state[port] == EHCI_PORT_CLAIMED_BOT ||
            state.port_state[port] == EHCI_PORT_CLAIMED_HID)
            continue;
        if (state.port_state[port] == EHCI_PORT_EMPTY ||
            state.port_state[port] == EHCI_PORT_HANDED_OFF) {
            state.port_state[port] = EHCI_PORT_SETTLING;
            state.port_since_ms[port] = now;
            continue;
        }
        if (state.port_state[port] == EHCI_PORT_IGNORED &&
            !((state.port_slot_busy[port] & 1) && !state.device.present) &&
            !((state.port_slot_busy[port] & 2) && !state.hid.present))
            continue;
        if (now - state.port_since_ms[port] < 150) continue;
        int result = enumerate_port(port, port + 1);
        if (result == USB_ENUM_CLAIMED) {
            if (state.port_state[port] == EHCI_PORT_CLAIMED_BOT)
                usb_hotplug_event("usb-ehci", 1, 0, port,
                                  state.device.generation,
                                  state.device.vendor, state.device.product);
            else
                usb_hotplug_event("usb-ehci", 1, 1, port,
                                  state.hid.generation, state.hid.vendor,
                                  state.hid.product);
        } else if (result == USB_ENUM_IGNORED) {
            state.port_state[port] = EHCI_PORT_IGNORED;
            state.port_since_ms[port] = now;
            char message[128];
            snprintf(message, sizeof(message),
                     "usb-hotplug: ignoring unsupported or duplicate USB device service=usb-ehci port=%u",
                     port);
            jmod_log(message);
        } else if (result == USB_ENUM_HANDED_OFF) {
            state.port_state[port] = EHCI_PORT_HANDED_OFF;
        } else if (result == -ENODEV) {
            state.port_state[port] = EHCI_PORT_EMPTY;
            state.port_attempts[port] = 0;
        } else {
            state.port_attempts[port]++;
            state.port_since_ms[port] = now + 850;
            if (state.port_attempts[port] >= 5) {
                state.port_state[port] = EHCI_PORT_IGNORED;
                state.port_slot_busy[port] = 0;
                char message[128];
                snprintf(message, sizeof(message),
                         "usb-hotplug: enumeration failed repeatedly service=usb-ehci port=%u result=%d, waiting for replug",
                         port, result);
                jmod_log(message);
            }
        }
    }
}

static void ehci_shutdown(void *ctx) {
    (void)ctx;
    op_write(0x08, 0);
    op_write(0x00, op_read(0x00) & ~0x31U);
    for (int i = 0; i < 100 && !(op_read(0x04) & 1U); i++) usleep(1000);
}

static void claim_legacy(void) {
    uint32_t hccparams = reg_read(0x08);
    uint32_t offset = (hccparams >> 8) & 0xffU;
    for (int i = 0; i < 16 && offset >= 0x40 && offset < 0xfc; i++) {
        uint32_t value = 0;
        if (jmod_pci_config(0, offset, 4, &value) != 0) return;
        if ((value & 0xffU) == 1U) {
            if (value & (1U << 16)) {
                value |= 1U << 24;
                jmod_pci_config(1, offset, 4, &value);
                for (int wait = 0; wait < 100; wait++) {
                    jmod_pci_config(0, offset, 4, &value);
                    if (!(value & (1U << 16))) break;
                    usleep(10000);
                }
            }
            uint32_t control = 0;
            jmod_pci_config(1, offset + 4, 4, &control);
            return;
        }
        offset = (value >> 8) & 0xffU;
    }
}

int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    memset(&state, 0, sizeof(state));
    state.bot_port = -1;
    state.hid_port = -1;
    state.watch_port = -1;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    void *mmio = jmod_mmio_map(0, 0, 4096);
    if (!mmio) mmio = jmod_mmio_map(0, 0, 256);
    if (!mmio) {
        jmod_log("EHCI MMIO BAR0 not found");
        return 1;
    }
    state.mmio = mmio;
    state.op_offset = *(volatile uint8_t *)state.mmio;
    uint32_t hcsparams = reg_read(0x04);
    state.port_count = hcsparams & 0x0fU;
    if (state.port_count == 0 || state.port_count > 15) state.port_count = 4;
    claim_legacy();
    state.dma = jmod_dma_alloc(EHCI_DMA_SIZE, &state.dma_phys);
    if (!state.dma) return 1;
    memset(state.dma, 0, EHCI_DMA_SIZE);
    op_write(0x00, op_read(0x00) & ~1U);
    for (int i = 0; i < 100 && !(op_read(0x04) & 1U); i++) usleep(1000);
    op_write(0x00, 1U << 1);
    for (int i = 0; i < 1000 && (op_read(0x00) & (1U << 1)); i++) usleep(1000);
    uint32_t *periodic = (uint32_t *)(state.dma + EHCI_PERIODIC_OFF);
    for (int i = 0; i < 1024; i++) periodic[i] = 1U;
    struct ehci_qh *qh = queue_head();
    qh->link = dma_phys32(EHCI_QH_OFF) | 2U;
    qh->info1 = (1U << 14) | (1U << 15) | (64U << 16);
    qh->info2 = 1U << 30;
    qh->next = 1U;
    qh->alt_next = 1U;
    qh->token = 0;
    barrier();
    op_write(0x10, 0);
    op_write(0x14, dma_phys32(EHCI_PERIODIC_OFF));
    op_write(0x18, dma_phys32(EHCI_QH_OFF));
    op_write(0x08, 0);
    op_write(0x04, 0x3fU);
    op_write(0x40, 1U);
    usleep(10000);
    for (uint32_t port = 0; port < state.port_count; port++) {
        uint32_t offset = 0x44 + port * 4;
        uint32_t portsc = op_read(offset);
        if (hcsparams & (1U << 4)) {
            op_write(offset, (portsc & ~0x2aU) | (1U << 12));
        }
    }
    usleep(50000);
    op_write(0x00, 0x00010031U);
    for (int i = 0; i < 100 && !(op_read(0x04) & (1U << 15)); i++) usleep(1000);
    for (uint32_t port = 0; port < state.port_count; port++) {
        if (state.device.present && state.hid.present) break;
        if (enumerate_port(port, port + 1) == USB_ENUM_IGNORED)
            state.port_state[port] = EHCI_PORT_IGNORED;
    }
    struct usb_host_ops ops;
    memset(&ops, 0, sizeof(ops));
    ops.service = "usb-ehci";
    ops.device = &state.device;
    ops.control = ehci_control;
    ops.bulk = ehci_bulk;
    ops.shutdown = ehci_shutdown;
    ops.hid_device = &state.hid;
    ops.hid_control = ehci_hid_control;
    ops.interrupt_in = ehci_interrupt_in;
    ops.poll = ehci_poll;
    return usb_host_serve(&ops);
}
