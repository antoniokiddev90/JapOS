#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>
#include "usb_ipc.h"

#define UHCI_CMD 0x00
#define UHCI_STS 0x02
#define UHCI_INTR 0x04
#define UHCI_FRNUM 0x06
#define UHCI_FLBASE 0x08
#define UHCI_SOFMOD 0x0c
#define UHCI_PORTSC 0x10
#define UHCI_PID_IN 0x69
#define UHCI_PID_OUT 0xe1
#define UHCI_PID_SETUP 0x2d
#define UHCI_DMA_SIZE 32768
#define UHCI_FL_OFF 0
#define UHCI_QH_OFF 4096
#define UHCI_TD_OFF 8192
#define UHCI_DATA_OFF 16384
#define UHCI_MAX_TDS 128

struct uhci_td {
    volatile uint32_t link;
    volatile uint32_t status;
    volatile uint32_t token;
    volatile uint32_t buffer;
    uint32_t reserved[4];
};

struct uhci_qh {
    volatile uint32_t link;
    volatile uint32_t element;
    uint32_t reserved[6];
};

struct uhci_state {
    uint32_t io_base;
    uint8_t *dma;
    uint64_t dma_phys;
    struct usb_device_info device;
    struct usb_hid_info hid;
    int toggle_in;
    int toggle_out;
    int toggle_intr;
};

static struct uhci_state state;

static uint16_t reg_read16(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(state.io_base + offset, 2, &value);
    return (uint16_t)value;
}
static void reg_write16(uint32_t offset, uint16_t value) {
    jmod_port_out(state.io_base + offset, 2, value);
}
static void barrier(void) {
    __asm__ volatile("" ::: "memory");
}
static struct uhci_qh *queue_head(void) {
    return (struct uhci_qh *)(state.dma + UHCI_QH_OFF);
}
static struct uhci_td *transfer_descriptors(void) {
    return (struct uhci_td *)(state.dma + UHCI_TD_OFF);
}
static uint32_t dma_phys32(uint32_t offset) {
    return (uint32_t)(state.dma_phys + offset);
}

static int uhci_transfer(uint32_t address, uint32_t speed, uint8_t pid,
                         uint8_t endpoint, int *toggle, uint8_t *data,
                         uint32_t length, uint32_t max_packet, uint32_t timeout_ms) {
    if (max_packet == 0 || length > USB_IPC_DATA_MAX) return -EINVAL;
    uint32_t packets = length == 0 ? 1 : (length + max_packet - 1) / max_packet;
    if (packets > UHCI_MAX_TDS) return -EINVAL;
    uint8_t *buffer = state.dma + UHCI_DATA_OFF;
    if (pid != UHCI_PID_IN && length) memcpy(buffer, data, length);
    struct uhci_td *tds = transfer_descriptors();
    int current_toggle = *toggle;
    for (uint32_t i = 0; i < packets; i++) {
        uint32_t offset = i * max_packet;
        uint32_t chunk = length - offset;
        if (chunk > max_packet) chunk = max_packet;
        if (length == 0) chunk = 0;
        memset(&tds[i], 0, sizeof(tds[i]));
        tds[i].link = i + 1 < packets
                          ? dma_phys32(UHCI_TD_OFF + (i + 1) * sizeof(struct uhci_td)) | 4U
                          : 1U;
        uint32_t status = 0x00800000U | (3U << 27);
        if (pid == UHCI_PID_IN) status |= 1U << 29;
        if (speed == USB_SPEED_LOW) status |= 1U << 26;
        tds[i].status = status;
        uint32_t max_length = chunk == 0 ? 0x7ffU : chunk - 1;
        tds[i].token = pid | (address << 8) |
                       ((uint32_t)endpoint << 15) |
                       ((uint32_t)current_toggle << 19) | (max_length << 21);
        tds[i].buffer = dma_phys32(UHCI_DATA_OFF + offset);
        current_toggle ^= 1;
    }
    barrier();
    struct uhci_qh *qh = queue_head();
    qh->element = dma_phys32(UHCI_TD_OFF);
    barrier();
    uint32_t waited = 0;
    int result = -ETIMEDOUT;
    for (;;) {
        int active = 0;
        int error = 0;
        for (uint32_t i = 0; i < packets; i++) {
            uint32_t status = tds[i].status;
            if (status & 0x00400000U) error = USB_IPC_STALL;
            else if (status & 0x003e0000U) error = -EIO;
            if (status & 0x00800000U) active = 1;
        }
        if (error) {
            result = error;
            break;
        }
        if (!active) {
            result = 0;
            break;
        }
        if (pid == UHCI_PID_IN && length) {
            int short_packet = 0;
            for (uint32_t i = 0; i < packets; i++) {
                uint32_t status = tds[i].status;
                if (status & 0x00800000U) break;
                uint32_t chunk = length - i * max_packet;
                if (chunk > max_packet) chunk = max_packet;
                uint32_t actual = (status & 0x7ffU) == 0x7ffU
                                      ? 0
                                      : (status & 0x7ffU) + 1;
                if (actual < chunk) short_packet = 1;
            }
            if (short_packet) {
                result = 0;
                break;
            }
        }
        if (waited >= timeout_ms) break;
        usleep(200);
        waited++;
    }
    qh->element = 1U;
    barrier();
    reg_write16(UHCI_STS, 0x003f);
    if (result == -ETIMEDOUT && pid == UHCI_PID_IN && length &&
        !(tds[0].status & 0x00800000U) &&
        !(tds[0].status & 0x007e0000U))
        result = 0;
    if (result != 0) {
        usleep(3000);
        return result;
    }
    uint32_t total = 0;
    int completed_toggle = *toggle;
    for (uint32_t i = 0; i < packets; i++) {
        uint32_t status = tds[i].status;
        if (status & 0x00800000U) break;
        uint32_t actual = (status & 0x7ffU) == 0x7ffU ? 0 : (status & 0x7ffU) + 1;
        total += actual;
        completed_toggle ^= 1;
        uint32_t chunk = length - i * max_packet;
        if (chunk > max_packet) chunk = max_packet;
        if (actual < chunk) break;
    }
    *toggle = completed_toggle;
    if (pid == UHCI_PID_IN && total) memcpy(data, buffer, total);
    if (total < length) usleep(2000);
    return (int)total;
}

static int uhci_control_dev(uint32_t address, uint32_t speed, uint32_t ep0_max,
                            const uint8_t setup[8], uint8_t *data,
                            uint32_t length, uint32_t timeout_ms) {
    int toggle = 0;
    uint8_t setup_copy[8];
    memcpy(setup_copy, setup, 8);
    uint32_t max_packet = ep0_max ? ep0_max : 8;
    int result = uhci_transfer(address, speed, UHCI_PID_SETUP, 0, &toggle,
                               setup_copy, 8, max_packet, timeout_ms);
    if (result < 0) return result;
    int direction_in = (setup[0] & 0x80) != 0;
    if (length) {
        toggle = 1;
        result = uhci_transfer(address, speed,
                               direction_in ? UHCI_PID_IN : UHCI_PID_OUT, 0,
                               &toggle, data, length, max_packet, timeout_ms);
        if (result < 0) return result;
    } else {
        result = 0;
    }
    int status_toggle = 1;
    int status_result = uhci_transfer(
        address, speed, length && direction_in ? UHCI_PID_OUT : UHCI_PID_IN, 0,
        &status_toggle, data, 0, max_packet, timeout_ms);
    if (status_result < 0) return status_result;
    return result;
}

static int uhci_control(void *ctx, const uint8_t setup[8], uint8_t *data,
                        uint32_t length, uint32_t timeout_ms) {
    (void)ctx;
    int result = uhci_control_dev(state.device.address, state.device.speed,
                                  state.device.ep0_max, setup, data, length,
                                  timeout_ms);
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

static int uhci_hid_control(void *ctx, const uint8_t setup[8], uint8_t *data,
                            uint32_t length, uint32_t timeout_ms) {
    (void)ctx;
    int result = uhci_control_dev(state.hid.address, state.hid.speed,
                                  state.hid.ep0_max, setup, data, length,
                                  timeout_ms);
    if (result < 0) return result;
    if (setup[0] == 0x02 && setup[1] == 1 && setup[2] == 0 && setup[3] == 0 &&
        (setup[4] & 0x80))
        state.toggle_intr = 0;
    return result;
}

static int uhci_bulk(void *ctx, int direction_in, uint8_t endpoint, uint8_t *data,
                     uint32_t length, uint32_t timeout_ms) {
    (void)ctx;
    if (direction_in)
        return uhci_transfer(state.device.address, state.device.speed,
                             UHCI_PID_IN, endpoint, &state.toggle_in, data,
                             length, state.device.bulk_in_max, timeout_ms);
    return uhci_transfer(state.device.address, state.device.speed,
                         UHCI_PID_OUT, endpoint, &state.toggle_out, data,
                         length, state.device.bulk_out_max, timeout_ms);
}

static int uhci_interrupt_in(void *ctx, int direction_in, uint8_t endpoint,
                             uint8_t *data, uint32_t length,
                             uint32_t timeout_ms) {
    (void)ctx;
    (void)direction_in;
    return uhci_transfer(state.hid.address, state.hid.speed, UHCI_PID_IN,
                         endpoint, &state.toggle_intr, data, length,
                         state.hid.interrupt_max, timeout_ms);
}

static int enumerate_port(int port, uint32_t address) {
    uint32_t offset = UHCI_PORTSC + port * 2;
    uint16_t portsc = reg_read16(offset);
    if (!(portsc & 0x0001U)) return -ENODEV;
    reg_write16(offset, 0x0200U);
    usleep(60000);
    reg_write16(offset, 0x0000U);
    usleep(10000);
    reg_write16(offset, 0x0004U);
    for (int i = 0; i < 100; i++) {
        portsc = reg_read16(offset);
        if (portsc & 0x0004U) break;
        usleep(1000);
    }
    if (!(portsc & 0x0004U)) return -EIO;
    reg_write16(offset, (uint16_t)(0x0004U | 0x0002U | 0x0008U));
    usleep(20000);
    struct usb_device_info current;
    memset(&current, 0, sizeof(current));
    current.address = 0;
    current.speed = portsc & 0x0100U ? USB_SPEED_LOW : USB_SPEED_FULL;
    current.ep0_max = 8;
    uint8_t descriptor[512];
    uint8_t setup[8];
    usb_make_setup(setup, 0x80, 6, 0x0100, 0, 8);
    int result = uhci_control_dev(current.address, current.speed,
                                  current.ep0_max, setup, descriptor, 8, 2000);
    if (result < 8) return result < 0 ? result : -EIO;
    uint32_t ep0_max = descriptor[7];
    if (ep0_max != 8 && ep0_max != 16 && ep0_max != 32 && ep0_max != 64)
        return -EIO;
    current.ep0_max = ep0_max;
    usb_make_setup(setup, 0x00, 5, (uint16_t)address, 0, 0);
    result = uhci_control_dev(current.address, current.speed, current.ep0_max,
                              setup, descriptor, 0, 2000);
    if (result < 0) return result;
    usleep(10000);
    current.address = address;
    usb_make_setup(setup, 0x80, 6, 0x0100, 0, 18);
    result = uhci_control_dev(current.address, current.speed, current.ep0_max,
                              setup, descriptor, 18, 2000);
    if (result < 18) return result < 0 ? result : -EIO;
    current.vendor = descriptor[8] | (descriptor[9] << 8);
    current.product = descriptor[10] | (descriptor[11] << 8);
    usb_make_setup(setup, 0x80, 6, 0x0200, 0, 9);
    result = uhci_control_dev(current.address, current.speed, current.ep0_max,
                              setup, descriptor, 9, 2000);
    if (result < 9) return result < 0 ? result : -EIO;
    uint32_t total = descriptor[2] | (descriptor[3] << 8);
    if (total < 9 || total > sizeof(descriptor)) return -EIO;
    usb_make_setup(setup, 0x80, 6, 0x0200, 0, (uint16_t)total);
    result = uhci_control_dev(current.address, current.speed, current.ep0_max,
                              setup, descriptor, total, 2000);
    if (result < (int)total) return result < 0 ? result : -EIO;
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
    uint32_t config_value;
    if (is_bot && !state.device.present) config_value = bot.config_value;
    else if (is_hid && !state.hid.present) config_value = hid.config_value;
    else return -ENODEV;
    usb_make_setup(setup, 0x00, 9, (uint16_t)config_value, 0, 0);
    result = uhci_control_dev(current.address, current.speed, current.ep0_max,
                              setup, descriptor, 0, 2000);
    if (result < 0) return result;
    if (is_bot && !state.device.present) {
        state.device = bot;
        state.device.present = 1;
        state.toggle_in = 0;
        state.toggle_out = 0;
    } else {
        state.hid = hid;
        state.hid.present = 1;
        state.toggle_intr = 0;
    }
    return 0;
}

static void uhci_shutdown(void *ctx) {
    (void)ctx;
    reg_write16(UHCI_INTR, 0);
    reg_write16(UHCI_CMD, 0);
    for (int port = 0; port < 2; port++)
        reg_write16(UHCI_PORTSC + port * 2, 0);
}

int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    memset(&state, 0, sizeof(state));
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    uint32_t bar4 = 0;
    if (jmod_pci_config(0, 0x20, 4, &bar4) != 0 || !(bar4 & 1U)) {
        jmod_log("UHCI I/O BAR4 not found");
        return 1;
    }
    state.io_base = bar4 & ~3U;
    uint32_t legacy = 0;
    jmod_pci_config(1, 0xc0, 2, &legacy);
    state.dma = jmod_dma_alloc(UHCI_DMA_SIZE, &state.dma_phys);
    if (!state.dma) return 1;
    memset(state.dma, 0, UHCI_DMA_SIZE);
    reg_write16(UHCI_CMD, 0);
    usleep(10000);
    reg_write16(UHCI_CMD, 0x0004U);
    usleep(50000);
    reg_write16(UHCI_CMD, 0);
    usleep(10000);
    reg_write16(UHCI_CMD, 0x0002U);
    for (int i = 0; i < 1000 && (reg_read16(UHCI_CMD) & 0x0002U); i++)
        usleep(1000);
    uint32_t *frame_list = (uint32_t *)(state.dma + UHCI_FL_OFF);
    for (int i = 0; i < 1024; i++)
        frame_list[i] = dma_phys32(UHCI_QH_OFF) | 2U;
    struct uhci_qh *qh = queue_head();
    qh->link = 1U;
    qh->element = 1U;
    barrier();
    jmod_port_out(state.io_base + UHCI_FLBASE, 4, dma_phys32(UHCI_FL_OFF));
    reg_write16(UHCI_FRNUM, 0);
    jmod_port_out(state.io_base + UHCI_SOFMOD, 1, 64);
    reg_write16(UHCI_INTR, 0x000fU);
    reg_write16(UHCI_STS, 0x003fU);
    reg_write16(UHCI_CMD, 0x00c1U);
    usleep(20000);
    for (int port = 0; port < 2; port++) {
        if (state.device.present && state.hid.present) break;
        enumerate_port(port, (uint32_t)(port + 1));
    }
    struct usb_host_ops ops;
    memset(&ops, 0, sizeof(ops));
    ops.service = "usb-uhci";
    ops.device = &state.device;
    ops.control = uhci_control;
    ops.bulk = uhci_bulk;
    ops.shutdown = uhci_shutdown;
    ops.hid_device = &state.hid;
    ops.hid_control = uhci_hid_control;
    ops.interrupt_in = uhci_interrupt_in;
    return usb_host_serve(&ops);
}
