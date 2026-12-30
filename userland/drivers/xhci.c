#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>
#include "usb_ipc.h"

#define XHCI_DMA_SIZE 65536
#define XHCI_DCBAA_OFF 0
#define XHCI_SCRATCH_ARRAY_OFF 4096
#define XHCI_CMD_RING_OFF 8192
#define XHCI_EVENT_RING_OFF 12288
#define XHCI_ERST_OFF 16384
#define XHCI_INPUT_CTX_OFF 20480
#define XHCI_DEVICE_CTX_OFF 24576
#define XHCI_DEV_RING_OFF 32768
#define XHCI_DATA_OFF 57344
#define XHCI_RING_TRBS 64

struct xhci_ring {
    uint32_t offset;
    uint32_t enqueue;
    int cycle;
};

struct xhci_dev {
    struct usb_device_info info;
    struct usb_hid_info hid;
    int in_use;
    int is_hid;
    uint32_t slot;
    uint32_t port;
    uint32_t speed_id;
    uint32_t ctx_offset;
    struct xhci_ring ep0_ring;
    struct xhci_ring out_ring;
    struct xhci_ring in_ring;
    uint64_t intr_trb;
    int intr_pending;
    uint32_t intr_length;
};

struct xhci_state {
    volatile uint8_t *mmio;
    uint32_t mmio_length;
    uint32_t op_offset;
    uint32_t runtime_offset;
    uint32_t doorbell_offset;
    uint32_t context_size;
    uint32_t max_ports;
    uint32_t max_slots;
    uint8_t *dma;
    uint64_t dma_phys;
    struct xhci_ring command_ring;
    uint32_t event_dequeue;
    int event_cycle;
    struct xhci_dev devs[2];
    struct xhci_dev *bot;
    struct xhci_dev *hid;
    struct usb_device_info bot_info;
    struct usb_hid_info hid_info;
    uint32_t bot_generation;
    uint32_t hid_generation;
    int watch_port;
    uint32_t port_state[65];
    uint64_t port_since_ms[65];
    int port_attempts[65];
    int port_slot_busy[65];
    uint64_t last_poll_ms;
};

enum xhci_port_state {
    XHCI_PORT_EMPTY = 0,
    XHCI_PORT_SETTLING,
    XHCI_PORT_CLAIMED_BOT,
    XHCI_PORT_CLAIMED_HID,
    XHCI_PORT_IGNORED
};

static struct xhci_state state;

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
static void op_write64(uint32_t offset, uint64_t value) {
    op_write(offset, (uint32_t)value);
    op_write(offset + 4, (uint32_t)(value >> 32));
}
static void barrier(void) {
    __asm__ volatile("" ::: "memory");
}
static uint64_t dma_phys(uint32_t offset) {
    return state.dma_phys + offset;
}
static volatile uint32_t *trb_at(uint32_t ring_offset, uint32_t index) {
    return (volatile uint32_t *)(state.dma + ring_offset + index * 16);
}
static void ring_init(struct xhci_ring *ring, uint32_t offset) {
    ring->offset = offset;
    ring->enqueue = 0;
    ring->cycle = 1;
    memset(state.dma + offset, 0, XHCI_RING_TRBS * 16);
}
static uint64_t ring_push(struct xhci_ring *ring, uint64_t parameter,
                          uint32_t status, uint32_t control) {
    volatile uint32_t *trb = trb_at(ring->offset, ring->enqueue);
    uint64_t address = dma_phys(ring->offset + ring->enqueue * 16);
    trb[0] = (uint32_t)parameter;
    trb[1] = (uint32_t)(parameter >> 32);
    trb[2] = status;
    barrier();
    trb[3] = control | (uint32_t)ring->cycle;
    barrier();
    ring->enqueue++;
    if (ring->enqueue == XHCI_RING_TRBS - 1) {
        volatile uint32_t *link = trb_at(ring->offset, ring->enqueue);
        uint64_t target = dma_phys(ring->offset);
        link[0] = (uint32_t)target;
        link[1] = (uint32_t)(target >> 32);
        link[2] = 0;
        barrier();
        link[3] = (6U << 10) | (1U << 1) | (uint32_t)ring->cycle;
        barrier();
        ring->cycle ^= 1;
        ring->enqueue = 0;
    }
    return address;
}
static int consume_event(uint32_t event[4]) {
    volatile uint32_t *trb = trb_at(XHCI_EVENT_RING_OFF, state.event_dequeue);
    uint32_t control = trb[3];
    if ((int)(control & 1U) != state.event_cycle) return -EAGAIN;
    event[0] = trb[0];
    event[1] = trb[1];
    event[2] = trb[2];
    event[3] = control;
    state.event_dequeue++;
    if (state.event_dequeue == XHCI_RING_TRBS) {
        state.event_dequeue = 0;
        state.event_cycle ^= 1;
    }
    uint32_t interrupter = state.runtime_offset + 0x20;
    uint64_t erdp = dma_phys(XHCI_EVENT_RING_OFF +
                             state.event_dequeue * 16) | (1U << 3);
    reg_write(interrupter + 0x18, (uint32_t)erdp);
    reg_write(interrupter + 0x1c, (uint32_t)(erdp >> 32));
    reg_write(interrupter, 3U);
    return 0;
}

static uint32_t portsc_read(uint32_t port) {
    return reg_read(state.op_offset + 0x400 + (port - 1) * 16);
}

static int wait_event(uint32_t timeout_ms, uint32_t event[4]) {
    uint32_t waited = 0;
    for (;;) {
        if (consume_event(event) == 0) return 0;
        if (state.watch_port > 0 &&
            !(portsc_read((uint32_t)state.watch_port) & 1U))
            return -ENODEV;
        if (waited >= timeout_ms) return -ETIMEDOUT;
        usleep(200);
        waited++;
    }
}

static void drain_events(void) {
    for (;;) {
        volatile uint32_t *trb = trb_at(XHCI_EVENT_RING_OFF,
                                        state.event_dequeue);
        if ((int)(trb[3] & 1U) != state.event_cycle) return;
        uint32_t event_type = (trb[3] >> 10) & 0x3fU;
        if (event_type == 32U) return;
        uint32_t event[4];
        if (consume_event(event) != 0) return;
    }
}
static int xhci_command(uint32_t type, uint64_t parameter, uint32_t status,
                        uint32_t control_extra, uint32_t timeout_ms,
                        uint32_t event[4]) {
    int saved_watch = state.watch_port;
    state.watch_port = 0;
    ring_push(&state.command_ring, parameter, status,
              (type << 10) | control_extra);
    barrier();
    reg_write(state.doorbell_offset, 0);
    uint32_t waited = 0;
    for (;;) {
        uint32_t remaining = timeout_ms > waited ? timeout_ms - waited : 0;
        if (wait_event(remaining, event) != 0) {
            state.watch_port = saved_watch;
            return -ETIMEDOUT;
        }
        uint32_t event_type = (event[3] >> 10) & 0x3fU;
        if (event_type == 33U) {
            uint32_t code = event[2] >> 24;
            state.watch_port = saved_watch;
            if (code == 1U) return 0;
            return code == 6U ? USB_IPC_STALL : -EIO;
        }
        waited++;
        if (waited > timeout_ms) {
            state.watch_port = saved_watch;
            return -ETIMEDOUT;
        }
    }
}
static uint32_t *input_context(uint32_t index) {
    return (uint32_t *)(state.dma + XHCI_INPUT_CTX_OFF +
                        index * state.context_size);
}
static uint32_t *device_context(struct xhci_dev *dev, uint32_t index) {
    return (uint32_t *)(state.dma + dev->ctx_offset +
                        index * state.context_size);
}
static void fill_slot_context(struct xhci_dev *dev, uint32_t *slot,
                              uint32_t context_entries) {
    memset(slot, 0, state.context_size);
    slot[0] = (dev->speed_id << 20) | (context_entries << 27);
    slot[1] = dev->port << 16;
}
static void fill_endpoint_context(uint32_t *endpoint, uint32_t type,
                                  uint32_t max_packet, struct xhci_ring *ring,
                                  uint32_t average_length, uint32_t interval) {
    memset(endpoint, 0, state.context_size);
    endpoint[0] = interval << 16;
    endpoint[1] = (3U << 1) | (type << 3) | (max_packet << 16);
    uint64_t dequeue = dma_phys(ring->offset) | 1U;
    endpoint[2] = (uint32_t)dequeue;
    endpoint[3] = (uint32_t)(dequeue >> 32);
    endpoint[4] = average_length | (max_packet << 16);
}
static int reset_endpoint(struct xhci_dev *dev, uint32_t endpoint,
                          int direction_in) {
    uint32_t dci = endpoint * 2 + (direction_in ? 1U : 0U);
    struct xhci_ring *ring = direction_in ? &dev->in_ring : &dev->out_ring;
    uint32_t event[4];
    int result = xhci_command(14, 0, 0, (dci << 16) | (dev->slot << 24),
                              2000, event);
    if (result != 0) return result;
    uint64_t dequeue = dma_phys(ring->offset + ring->enqueue * 16) |
                       (uint64_t)ring->cycle;
    if (direction_in && dev->is_hid) dev->intr_pending = 0;
    return xhci_command(16, dequeue, 0, (dci << 16) | (dev->slot << 24),
                        2000, event);
}

static int stop_endpoint(struct xhci_dev *dev, uint32_t endpoint,
                         int direction_in) {
    uint32_t dci = endpoint * 2 + (direction_in ? 1U : 0U);
    struct xhci_ring *ring = endpoint == 0 ? &dev->ep0_ring
                             : direction_in ? &dev->in_ring
                                            : &dev->out_ring;
    uint32_t event[4];
    int result = xhci_command(15, 0, 0, (dci << 16) | (dev->slot << 24),
                              2000, event);
    if (result != 0) return result;
    uint64_t dequeue = dma_phys(ring->offset + ring->enqueue * 16) |
                       (uint64_t)ring->cycle;
    if (direction_in && dev->is_hid) dev->intr_pending = 0;
    return xhci_command(16, dequeue, 0, (dci << 16) | (dev->slot << 24),
                        2000, event);
}

static void reset_control_endpoint(struct xhci_dev *dev) {
    uint32_t event[4];
    if (xhci_command(14, 0, 0, (1U << 16) | (dev->slot << 24), 2000,
                     event) != 0)
        return;
    uint64_t dequeue = dma_phys(dev->ep0_ring.offset +
                                dev->ep0_ring.enqueue * 16) |
                       (uint64_t)dev->ep0_ring.cycle;
    xhci_command(16, dequeue, 0, (1U << 16) | (dev->slot << 24), 2000,
                 event);
}

static int xhci_control_dev(struct xhci_dev *dev, const uint8_t setup[8],
                            uint8_t *data, uint32_t length,
                            uint32_t timeout_ms) {
    if (length > USB_IPC_DATA_MAX) return -EINVAL;
    uint8_t *buffer = state.dma + XHCI_DATA_OFF;
    int direction_in = (setup[0] & 0x80) != 0;
    if (length && !direction_in) memcpy(buffer, data, length);
    uint64_t setup_parameter = 0;
    memcpy(&setup_parameter, setup, 8);
    uint32_t transfer_type = length == 0 ? 0 : direction_in ? 3U : 2U;
    ring_push(&dev->ep0_ring, setup_parameter, 8,
              (1U << 6) | (2U << 10) | (transfer_type << 16));
    uint64_t data_trb = 0;
    if (length) {
        data_trb = ring_push(&dev->ep0_ring, dma_phys(XHCI_DATA_OFF), length,
                             (1U << 2) | (1U << 5) | (3U << 10) |
                                 ((uint32_t)direction_in << 16));
    }
    uint32_t status_direction = length && direction_in ? 0 : 1;
    uint64_t status_trb = ring_push(&dev->ep0_ring, 0, 0,
                                    (1U << 5) | (4U << 10) |
                                        (status_direction << 16));
    barrier();
    reg_write(state.doorbell_offset + dev->slot * 4, 1U);
    int actual = length ? -1 : 0;
    uint32_t waited = 0;
    for (;;) {
        uint32_t event[4];
        uint32_t remaining = timeout_ms > waited ? timeout_ms - waited : 0;
        int wait_result = wait_event(remaining, event);
        if (wait_result != 0) {
            if (wait_result == -ENODEV) return -ENODEV;
            stop_endpoint(dev, 0, 1);
            return -ETIMEDOUT;
        }
        waited++;
        uint32_t event_type = (event[3] >> 10) & 0x3fU;
        if (event_type != 32U) continue;
        uint64_t event_trb = event[0] | ((uint64_t)event[1] << 32);
        uint32_t code = event[2] >> 24;
        uint32_t residual = event[2] & 0xffffffU;
        if (event_trb == data_trb) {
            if (code == 6U) {
                reset_control_endpoint(dev);
                return USB_IPC_STALL;
            }
            if (code != 1U && code != 13U) return -EIO;
            actual = (int)(length - residual);
            if (direction_in && actual > 0) memcpy(data, buffer, (size_t)actual);
        } else if (event_trb == status_trb) {
            if (code == 6U) {
                reset_control_endpoint(dev);
                return USB_IPC_STALL;
            }
            if (code != 1U && code != 13U) return -EIO;
            if (actual < 0) actual = (int)length;
            break;
        }
        if (waited > timeout_ms) {
            stop_endpoint(dev, 0, 1);
            return -ETIMEDOUT;
        }
    }
    if (setup[0] == 0x02 && setup[1] == 1 && setup[2] == 0 && setup[3] == 0) {
        reset_endpoint(dev, setup[4] & 0x0fU, (setup[4] & 0x80) != 0);
    }
    return actual;
}

static int xhci_control(void *ctx, const uint8_t setup[8], uint8_t *data,
                        uint32_t length, uint32_t timeout_ms) {
    (void)ctx;
    if (!state.bot) return -ENODEV;
    state.watch_port = (int)state.bot->port;
    int result = xhci_control_dev(state.bot, setup, data, length, timeout_ms);
    state.watch_port = 0;
    return result;
}

static int xhci_hid_control(void *ctx, const uint8_t setup[8], uint8_t *data,
                            uint32_t length, uint32_t timeout_ms) {
    (void)ctx;
    if (!state.hid) return -ENODEV;
    state.watch_port = (int)state.hid->port;
    int result = xhci_control_dev(state.hid, setup, data, length, timeout_ms);
    state.watch_port = 0;
    return result;
}

static int xhci_bulk_dev(void *ctx, int direction_in, uint8_t endpoint, uint8_t *data,
                     uint32_t length, uint32_t timeout_ms) {
    (void)ctx;
    if (!state.bot) return -ENODEV;
    struct xhci_dev *dev = state.bot;
    if (length == 0 || length > USB_IPC_DATA_MAX) return -EINVAL;
    uint8_t *buffer = state.dma + XHCI_DATA_OFF;
    if (!direction_in) memcpy(buffer, data, length);
    struct xhci_ring *ring = direction_in ? &dev->in_ring : &dev->out_ring;
    uint32_t dci = endpoint * 2 + (direction_in ? 1U : 0U);
    uint64_t trb = ring_push(ring, dma_phys(XHCI_DATA_OFF), length,
                             (1U << 2) | (1U << 5) | (1U << 10));
    barrier();
    reg_write(state.doorbell_offset + dev->slot * 4, dci);
    uint32_t waited = 0;
    for (;;) {
        uint32_t event[4];
        uint32_t remaining = timeout_ms > waited ? timeout_ms - waited : 0;
        int wait_result = wait_event(remaining, event);
        if (wait_result != 0) {
            if (wait_result == -ENODEV) return -ENODEV;
            stop_endpoint(dev, endpoint, direction_in);
            return -ETIMEDOUT;
        }
        waited++;
        uint32_t event_type = (event[3] >> 10) & 0x3fU;
        if (event_type != 32U) continue;
        uint64_t event_trb = event[0] | ((uint64_t)event[1] << 32);
        if (event_trb != trb) continue;
        uint32_t code = event[2] >> 24;
        uint32_t residual = event[2] & 0xffffffU;
        if (code == 6U) return USB_IPC_STALL;
        if (code != 1U && code != 13U) return -EIO;
        uint32_t actual = length >= residual ? length - residual : 0;
        if (direction_in && actual) memcpy(data, buffer, actual);
        return (int)actual;
    }
}

static int xhci_bulk(void *ctx, int direction_in, uint8_t endpoint,
                     uint8_t *data, uint32_t length, uint32_t timeout_ms) {
    if (!state.bot) return -ENODEV;
    state.watch_port = (int)state.bot->port;
    int result = xhci_bulk_dev(ctx, direction_in, endpoint, data, length,
                               timeout_ms);
    state.watch_port = 0;
    return result;
}

static int xhci_interrupt_dev(void *ctx, int direction_in, uint8_t endpoint,
                             uint8_t *data, uint32_t length,
                             uint32_t timeout_ms) {
    (void)ctx;
    (void)direction_in;
    if (!state.hid) return -ENODEV;
    struct xhci_dev *dev = state.hid;
    if (length == 0 || length > USB_IPC_DATA_MAX) return -EINVAL;
    uint8_t *buffer = state.dma + XHCI_DATA_OFF;
    if (!dev->intr_pending) {
        dev->intr_length = length;
        dev->intr_trb = ring_push(&dev->in_ring, dma_phys(XHCI_DATA_OFF),
                                  length, (1U << 2) | (1U << 5) | (1U << 10));
        dev->intr_pending = 1;
        barrier();
        reg_write(state.doorbell_offset + dev->slot * 4,
                  (uint32_t)endpoint * 2 + 1U);
    }
    uint32_t waited = 0;
    for (;;) {
        uint32_t event[4];
        uint32_t remaining = timeout_ms > waited ? timeout_ms - waited : 0;
        int wait_result = wait_event(remaining, event);
        if (wait_result != 0) {
            if (wait_result == -ENODEV) dev->intr_pending = 0;
            return wait_result;
        }
        waited++;
        uint32_t event_type = (event[3] >> 10) & 0x3fU;
        if (event_type != 32U) continue;
        uint64_t event_trb = event[0] | ((uint64_t)event[1] << 32);
        if (event_trb != dev->intr_trb) continue;
        uint32_t code = event[2] >> 24;
        uint32_t residual = event[2] & 0xffffffU;
        dev->intr_pending = 0;
        if (code == 6U) return USB_IPC_STALL;
        if (code != 1U && code != 13U) return -EIO;
        uint32_t actual = dev->intr_length >= residual
                              ? dev->intr_length - residual
                              : 0;
        if (actual > length) actual = length;
        if (actual) memcpy(data, buffer, actual);
        return (int)actual;
    }
}

static int xhci_interrupt_in(void *ctx, int direction_in, uint8_t endpoint,
                             uint8_t *data, uint32_t length,
                             uint32_t timeout_ms) {
    if (!state.hid) return -ENODEV;
    state.watch_port = (int)state.hid->port;
    int result = xhci_interrupt_dev(ctx, direction_in, endpoint, data, length,
                                    timeout_ms);
    state.watch_port = 0;
    return result;
}

static uint32_t interrupt_interval_value(struct xhci_dev *dev,
                                         uint32_t b_interval) {
    if (dev->speed_id >= 3) {
        if (b_interval == 0) return 0;
        return b_interval - 1 > 15 ? 15 : b_interval - 1;
    }
    uint32_t value = 3;
    uint32_t period = b_interval ? b_interval : 1;
    while (period > 1 && value < 10) {
        period >>= 1;
        value++;
    }
    return value;
}

static int enumerate_port(uint32_t port) {
    int dev_index = -1;
    for (int i = 0; i < 2; i++) {
        if (!state.devs[i].in_use) dev_index = i;
    }
    if (dev_index < 0) {
        state.port_state[port] = XHCI_PORT_IGNORED;
        state.port_slot_busy[port] = 3;
        return USB_ENUM_IGNORED;
    }
    state.watch_port = (int)port;
    uint32_t offset = state.op_offset + 0x400 + (port - 1) * 16;
    uint32_t portsc = reg_read(offset);
    if (!(portsc & 1U)) {
        state.watch_port = 0;
        return -ENODEV;
    }
    reg_write(offset, (1U << 9) | (portsc & 0x00fe0000U));
    reg_write(offset, (1U << 9) | (1U << 4));
    int reset_done = 0;
    for (int i = 0; i < 500; i++) {
        portsc = reg_read(offset);
        if (portsc & (1U << 21)) {
            reset_done = 1;
            break;
        }
        usleep(1000);
    }
    reg_write(offset, (1U << 9) | (portsc & 0x00fe0000U));
    portsc = reg_read(offset);
    if (!reset_done || !(portsc & (1U << 1))) {
        state.watch_port = 0;
        return (portsc & 1U) ? -EIO : -ENODEV;
    }
    usleep(20000);
    struct xhci_dev *dev = &state.devs[dev_index];
    memset(dev, 0, sizeof(*dev));
    dev->in_use = 1;
    dev->port = port;
    dev->speed_id = (portsc >> 10) & 0x0fU;
    if (dev->speed_id == 0) dev->speed_id = 3;
    dev->ctx_offset = XHCI_DEVICE_CTX_OFF + (uint32_t)dev_index * 4096U;
    uint32_t ring_base = XHCI_DEV_RING_OFF + (uint32_t)dev_index * 12288U;
    uint32_t event[4];
    int result = xhci_command(9, 0, 0, 0, 2000, event);
    if (result != 0) {
        dev->in_use = 0;
        state.watch_port = 0;
        return result;
    }
    dev->slot = event[3] >> 24;
    if (dev->slot == 0 || dev->slot > state.max_slots) {
        dev->in_use = 0;
        state.watch_port = 0;
        return -EIO;
    }
    ring_init(&dev->ep0_ring, ring_base);
    ring_init(&dev->out_ring, ring_base + 4096U);
    ring_init(&dev->in_ring, ring_base + 8192U);
    memset(state.dma + XHCI_INPUT_CTX_OFF, 0, 33 * state.context_size);
    memset(state.dma + dev->ctx_offset, 0, 32 * state.context_size);
    uint32_t ep0_max = dev->speed_id == 4 ? 512 :
                       dev->speed_id == 3 ? 64 : 8;
    uint32_t *control = input_context(0);
    control[1] = 0x03U;
    fill_slot_context(dev, input_context(1), 1);
    fill_endpoint_context(input_context(2), 4, ep0_max, &dev->ep0_ring, 8, 0);
    uint64_t *dcbaa = (uint64_t *)(state.dma + XHCI_DCBAA_OFF);
    dcbaa[dev->slot] = dma_phys(dev->ctx_offset);
    barrier();
    result = xhci_command(11, dma_phys(XHCI_INPUT_CTX_OFF), 0,
                          dev->slot << 24, 2000, event);
    if (result != 0) goto disable_slot;
    dev->info.address = device_context(dev, 0)[3] & 0xffU;
    dev->info.speed = dev->speed_id == 1 ? USB_SPEED_FULL :
                      dev->speed_id == 2 ? USB_SPEED_LOW :
                      dev->speed_id == 4 ? USB_SPEED_SUPER : USB_SPEED_HIGH;
    dev->info.ep0_max = ep0_max;
    uint8_t descriptor[512];
    uint8_t setup[8];
    usb_make_setup(setup, 0x80, 6, 0x0100, 0, 8);
    result = xhci_control_dev(dev, setup, descriptor, 8, 2000);
    if (result < 8) goto fail;
    uint32_t actual_ep0 = dev->speed_id == 4 ? (1U << descriptor[7])
                                             : descriptor[7];
    if (actual_ep0 != 8 && actual_ep0 != 16 && actual_ep0 != 32 &&
        actual_ep0 != 64 && actual_ep0 != 512) {
        result = -EIO;
        goto fail;
    }
    if (actual_ep0 != ep0_max) {
        memset(state.dma + XHCI_INPUT_CTX_OFF, 0, 33 * state.context_size);
        input_context(0)[1] = 0x02U;
        fill_endpoint_context(input_context(2), 4, actual_ep0,
                              &dev->ep0_ring, 8, 0);
        input_context(2)[2] = (uint32_t)dma_phys(
            dev->ep0_ring.offset + dev->ep0_ring.enqueue * 16) |
            (uint32_t)dev->ep0_ring.cycle;
        result = xhci_command(13, dma_phys(XHCI_INPUT_CTX_OFF), 0,
                              dev->slot << 24, 2000, event);
        if (result != 0) goto fail;
        dev->info.ep0_max = actual_ep0;
    }
    usb_make_setup(setup, 0x80, 6, 0x0100, 0, 18);
    result = xhci_control_dev(dev, setup, descriptor, 18, 2000);
    if (result < 18) goto fail;
    dev->info.vendor = descriptor[8] | (descriptor[9] << 8);
    dev->info.product = descriptor[10] | (descriptor[11] << 8);
    usb_make_setup(setup, 0x80, 6, 0x0200, 0, 9);
    result = xhci_control_dev(dev, setup, descriptor, 9, 2000);
    if (result < 9) goto fail;
    uint32_t total = descriptor[2] | (descriptor[3] << 8);
    if (total < 9 || total > sizeof(descriptor)) {
        result = -EIO;
        goto fail;
    }
    usb_make_setup(setup, 0x80, 6, 0x0200, 0, (uint16_t)total);
    result = xhci_control_dev(dev, setup, descriptor, total, 2000);
    if (result < (int)total) goto fail;
    struct usb_device_info bot = dev->info;
    struct usb_hid_info hid;
    memset(&hid, 0, sizeof(hid));
    hid.address = dev->info.address;
    hid.speed = dev->info.speed;
    hid.vendor = dev->info.vendor;
    hid.product = dev->info.product;
    hid.ep0_max = dev->info.ep0_max;
    int is_bot = usb_parse_bot_config(descriptor, total, &bot) == 0;
    int is_hid = usb_parse_hid_config(descriptor, total, &hid) == 0;
    int take_bot = is_bot && !state.bot;
    int take_hid = !take_bot && is_hid && !state.hid;
    if (!take_bot && !take_hid) {
        state.port_slot_busy[port] =
            (is_bot && state.bot != NULL ? 1 : 0) |
            (is_hid && state.hid != NULL ? 2 : 0);
        state.port_state[port] = XHCI_PORT_IGNORED;
        result = USB_ENUM_IGNORED;
        goto disable_slot;
    }
    uint32_t config_value = take_bot ? bot.config_value : hid.config_value;
    usb_make_setup(setup, 0x00, 9, (uint16_t)config_value, 0, 0);
    result = xhci_control_dev(dev, setup, descriptor, 0, 2000);
    if (result < 0) goto fail;
    memset(state.dma + XHCI_INPUT_CTX_OFF, 0, 33 * state.context_size);
    if (take_bot) {
        dev->info = bot;
        uint32_t out_dci = bot.bulk_out_ep * 2;
        uint32_t in_dci = bot.bulk_in_ep * 2 + 1;
        uint32_t entries = out_dci > in_dci ? out_dci : in_dci;
        input_context(0)[1] = 1U | (1U << out_dci) | (1U << in_dci);
        fill_slot_context(dev, input_context(1), entries);
        fill_endpoint_context(input_context(out_dci + 1), 2,
                              bot.bulk_out_max, &dev->out_ring,
                              bot.bulk_out_max, 0);
        fill_endpoint_context(input_context(in_dci + 1), 6,
                              bot.bulk_in_max, &dev->in_ring,
                              bot.bulk_in_max, 0);
    } else {
        dev->is_hid = 1;
        dev->hid = hid;
        uint32_t in_dci = hid.interrupt_ep * 2 + 1;
        input_context(0)[1] = 1U | (1U << in_dci);
        fill_slot_context(dev, input_context(1), in_dci);
        fill_endpoint_context(input_context(in_dci + 1), 7,
                              hid.interrupt_max, &dev->in_ring,
                              hid.interrupt_max,
                              interrupt_interval_value(dev,
                                                       hid.interrupt_interval));
    }
    result = xhci_command(12, dma_phys(XHCI_INPUT_CTX_OFF), 0,
                          dev->slot << 24, 2000, event);
    if (result != 0) goto fail;
    if (take_bot) {
        dev->info.present = 1;
        dev->info.port = port;
        dev->info.generation = usb_next_generation(&state.bot_generation);
        state.bot = dev;
        state.bot_info = dev->info;
        state.port_state[port] = XHCI_PORT_CLAIMED_BOT;
    } else {
        dev->hid.present = 1;
        dev->hid.port = port;
        dev->hid.generation = usb_next_generation(&state.hid_generation);
        state.hid = dev;
        state.hid_info = dev->hid;
        state.port_state[port] = XHCI_PORT_CLAIMED_HID;
    }
    state.port_attempts[port] = 0;
    state.port_slot_busy[port] = 0;
    state.watch_port = 0;
    return USB_ENUM_CLAIMED;
fail:
    if (result >= 0) result = -EIO;
disable_slot:
    xhci_command(10, 0, 0, dev->slot << 24, 2000, event);
    dcbaa[dev->slot] = 0;
    dev->in_use = 0;
    dev->intr_pending = 0;
    state.watch_port = 0;
    return result;
}

static void xhci_teardown_port(uint32_t port) {
    uint32_t event[4];
    uint64_t *dcbaa = (uint64_t *)(state.dma + XHCI_DCBAA_OFF);
    if (state.bot && state.bot->port == port) {
        struct xhci_dev *dev = state.bot;
        uint32_t vendor = dev->info.vendor;
        uint32_t product = dev->info.product;
        xhci_command(10, 0, 0, dev->slot << 24, 2000, event);
        dcbaa[dev->slot] = 0;
        state.bot = NULL;
        uint32_t generation = usb_next_generation(&state.bot_generation);
        memset(&state.bot_info, 0, sizeof(state.bot_info));
        state.bot_info.generation = generation;
        state.bot_info.port = port;
        dev->in_use = 0;
        dev->intr_pending = 0;
        usb_hotplug_event("usb-xhci", 0, 0, port, generation, vendor,
                          product);
    }
    if (state.hid && state.hid->port == port) {
        struct xhci_dev *dev = state.hid;
        uint32_t vendor = dev->hid.vendor;
        uint32_t product = dev->hid.product;
        xhci_command(10, 0, 0, dev->slot << 24, 2000, event);
        dcbaa[dev->slot] = 0;
        state.hid = NULL;
        uint32_t generation = usb_next_generation(&state.hid_generation);
        memset(&state.hid_info, 0, sizeof(state.hid_info));
        state.hid_info.generation = generation;
        state.hid_info.port = port;
        dev->in_use = 0;
        dev->intr_pending = 0;
        usb_hotplug_event("usb-xhci", 0, 1, port, generation, vendor,
                          product);
    }
}

static void xhci_poll(void *ctx) {
    (void)ctx;
    uint64_t now = usb_now_ms();
    if (now - state.last_poll_ms < 100) return;
    state.last_poll_ms = now;
    drain_events();
    uint32_t ports = state.max_ports > 64 ? 64 : state.max_ports;
    for (uint32_t port = 1; port <= ports; port++) {
        uint32_t offset = state.op_offset + 0x400 + (port - 1) * 16;
        uint32_t portsc = reg_read(offset);
        if (portsc & 0x00fe0000U)
            reg_write(offset, (portsc & (1U << 9)) |
                                  (portsc & 0x00fe0000U));
        int connected = (portsc & 1U) != 0;
        if (!connected) {
            if (state.port_state[port] != XHCI_PORT_EMPTY)
                xhci_teardown_port(port);
            state.port_state[port] = XHCI_PORT_EMPTY;
            state.port_attempts[port] = 0;
            state.port_slot_busy[port] = 0;
            continue;
        }
        if (state.port_state[port] == XHCI_PORT_CLAIMED_BOT ||
            state.port_state[port] == XHCI_PORT_CLAIMED_HID)
            continue;
        if (state.port_state[port] == XHCI_PORT_EMPTY) {
            state.port_state[port] = XHCI_PORT_SETTLING;
            state.port_since_ms[port] = now;
            continue;
        }
        if (state.port_state[port] == XHCI_PORT_IGNORED &&
            !((state.port_slot_busy[port] & 1) && !state.bot) &&
            !((state.port_slot_busy[port] & 2) && !state.hid))
            continue;
        if (now - state.port_since_ms[port] < 150) continue;
        int result = enumerate_port(port);
        if (result == USB_ENUM_CLAIMED) {
            if (state.port_state[port] == XHCI_PORT_CLAIMED_BOT)
                usb_hotplug_event("usb-xhci", 1, 0, port,
                                  state.bot_info.generation,
                                  state.bot_info.vendor,
                                  state.bot_info.product);
            else
                usb_hotplug_event("usb-xhci", 1, 1, port,
                                  state.hid_info.generation,
                                  state.hid_info.vendor,
                                  state.hid_info.product);
        } else if (result == USB_ENUM_IGNORED) {
            state.port_state[port] = XHCI_PORT_IGNORED;
            state.port_since_ms[port] = now;
            char message[128];
            snprintf(message, sizeof(message),
                     "usb-hotplug: ignoring unsupported or duplicate USB device service=usb-xhci port=%u",
                     port);
            jmod_log(message);
        } else if (result == -ENODEV) {
            state.port_state[port] = XHCI_PORT_EMPTY;
            state.port_attempts[port] = 0;
        } else {
            state.port_attempts[port]++;
            state.port_since_ms[port] = now + 850;
            if (state.port_attempts[port] >= 5) {
                state.port_state[port] = XHCI_PORT_IGNORED;
                state.port_slot_busy[port] = 0;
                char message[128];
                snprintf(message, sizeof(message),
                         "usb-hotplug: enumeration failed repeatedly service=usb-xhci port=%u result=%d, waiting for replug",
                         port, result);
                jmod_log(message);
            }
        }
    }
}

static void xhci_shutdown(void *ctx) {
    (void)ctx;
    op_write(0x00, op_read(0x00) & ~0x05U);
    for (int i = 0; i < 100 && !(op_read(0x04) & 1U); i++) usleep(1000);
}

static void claim_legacy(void) {
    uint32_t hccparams = reg_read(0x10);
    uint32_t offset = ((hccparams >> 16) & 0xffffU) * 4;
    for (int i = 0; i < 32 && offset && offset + 8 <= state.mmio_length; i++) {
        uint32_t value = reg_read(offset);
        uint32_t id = value & 0xffU;
        uint32_t next = ((value >> 8) & 0xffU) * 4;
        if (id == 1U) {
            if (value & (1U << 16)) {
                reg_write(offset, value | (1U << 24));
                for (int wait = 0; wait < 100; wait++) {
                    value = reg_read(offset);
                    if (!(value & (1U << 16))) break;
                    usleep(10000);
                }
            }
            reg_write(offset + 4, 0xe0000000U);
            return;
        }
        if (next == 0) return;
        offset += next;
    }
}

int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    memset(&state, 0, sizeof(state));
    state.watch_port = 0;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    void *mmio = NULL;
    uint32_t lengths[] = {16384, 8192, 4096};
    for (int i = 0; i < 3 && !mmio; i++) {
        mmio = jmod_mmio_map(0, 0, lengths[i]);
        if (mmio) state.mmio_length = lengths[i];
    }
    if (!mmio) {
        jmod_log("xHCI MMIO BAR0 not found");
        return 1;
    }
    state.mmio = mmio;
    state.op_offset = *(volatile uint8_t *)state.mmio;
    uint32_t hcsparams1 = reg_read(0x04);
    uint32_t hcsparams2 = reg_read(0x08);
    uint32_t hccparams1 = reg_read(0x10);
    state.max_slots = hcsparams1 & 0xffU;
    state.max_ports = (hcsparams1 >> 24) & 0xffU;
    state.context_size = hccparams1 & (1U << 2) ? 64 : 32;
    state.runtime_offset = reg_read(0x18) & ~0x1fU;
    state.doorbell_offset = reg_read(0x14) & ~0x03U;
    if (state.max_slots == 0 || state.max_ports == 0 ||
        state.runtime_offset + 0x40 > state.mmio_length ||
        state.doorbell_offset + 0x100 > state.mmio_length ||
        state.op_offset + 0x400 + state.max_ports * 16 > state.mmio_length) {
        jmod_log("xHCI register layout is not supported");
        return 1;
    }
    claim_legacy();
    state.dma = jmod_dma_alloc(XHCI_DMA_SIZE, &state.dma_phys);
    if (!state.dma) return 1;
    memset(state.dma, 0, XHCI_DMA_SIZE);
    op_write(0x00, op_read(0x00) & ~1U);
    for (int i = 0; i < 100 && !(op_read(0x04) & 1U); i++) usleep(1000);
    op_write(0x00, 1U << 1);
    for (int i = 0; i < 1000 && (op_read(0x00) & (1U << 1)); i++) usleep(1000);
    for (int i = 0; i < 1000 && (op_read(0x04) & (1U << 11)); i++) usleep(1000);
    ring_init(&state.command_ring, XHCI_CMD_RING_OFF);
    memset(state.dma + XHCI_EVENT_RING_OFF, 0, XHCI_RING_TRBS * 16);
    state.event_dequeue = 0;
    state.event_cycle = 1;
    uint32_t slots_enabled = state.max_slots > 16 ? 16 : state.max_slots;
    op_write(0x38, slots_enabled);
    uint64_t *dcbaa = (uint64_t *)(state.dma + XHCI_DCBAA_OFF);
    uint32_t scratchpad = (((hcsparams2 >> 21) & 0x1fU) << 5) |
                          ((hcsparams2 >> 27) & 0x1fU);
    if (scratchpad) {
        if (scratchpad > 64) {
            jmod_log("xHCI scratchpad requirement is too large");
            return 1;
        }
        uint64_t scratch_phys = 0;
        uint8_t *scratch = jmod_dma_alloc(scratchpad * 4096, &scratch_phys);
        if (!scratch) return 1;
        memset(scratch, 0, scratchpad * 4096);
        uint64_t *array = (uint64_t *)(state.dma + XHCI_SCRATCH_ARRAY_OFF);
        for (uint32_t i = 0; i < scratchpad; i++)
            array[i] = scratch_phys + i * 4096;
        dcbaa[0] = dma_phys(XHCI_SCRATCH_ARRAY_OFF);
    }
    barrier();
    op_write64(0x30, dma_phys(XHCI_DCBAA_OFF));
    op_write64(0x18, dma_phys(XHCI_CMD_RING_OFF) | 1U);
    uint64_t *erst = (uint64_t *)(state.dma + XHCI_ERST_OFF);
    erst[0] = dma_phys(XHCI_EVENT_RING_OFF);
    erst[1] = XHCI_RING_TRBS;
    uint32_t interrupter = state.runtime_offset + 0x20;
    reg_write(interrupter + 0x08, 1U);
    reg_write(interrupter + 0x10, (uint32_t)dma_phys(XHCI_ERST_OFF));
    reg_write(interrupter + 0x14, (uint32_t)(dma_phys(XHCI_ERST_OFF) >> 32));
    uint64_t erdp = dma_phys(XHCI_EVENT_RING_OFF) | (1U << 3);
    reg_write(interrupter + 0x18, (uint32_t)erdp);
    reg_write(interrupter + 0x1c, (uint32_t)(erdp >> 32));
    reg_write(interrupter + 0x04, 0);
    reg_write(interrupter, 3U);
    op_write(0x14, 0);
    op_write(0x04, 0x0000041fU);
    op_write(0x00, 0x05U);
    usleep(20000);
    uint32_t initial_ports = state.max_ports > 64 ? 64 : state.max_ports;
    for (uint32_t port = 1; port <= initial_ports; port++) {
        if (state.bot && state.hid) break;
        enumerate_port(port);
    }
    struct usb_host_ops ops;
    memset(&ops, 0, sizeof(ops));
    ops.service = "usb-xhci";
    ops.device = &state.bot_info;
    ops.control = xhci_control;
    ops.bulk = xhci_bulk;
    ops.shutdown = xhci_shutdown;
    ops.hid_device = &state.hid_info;
    ops.hid_control = xhci_hid_control;
    ops.interrupt_in = xhci_interrupt_in;
    ops.poll = xhci_poll;
    return usb_host_serve(&ops);
}
