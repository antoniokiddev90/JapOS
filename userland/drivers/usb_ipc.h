#ifndef USB_IPC_H
#define USB_IPC_H
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/jmod.h>
#include <unistd.h>

#define USB_IPC_DATA_MAX 4096
#define USB_IPC_OP_QUERY 1U
#define USB_IPC_OP_CONTROL 2U
#define USB_IPC_OP_BULK_IN 3U
#define USB_IPC_OP_BULK_OUT 4U
#define USB_IPC_OP_QUERY_HID 5U
#define USB_IPC_OP_CONTROL_HID 6U
#define USB_IPC_OP_INTERRUPT_IN 7U
#define USB_IPC_STALL (-1001)
#define USB_SPEED_LOW 1U
#define USB_SPEED_FULL 2U
#define USB_SPEED_HIGH 3U
#define USB_SPEED_SUPER 4U

struct usb_device_info {
    uint32_t present;
    uint32_t address;
    uint32_t speed;
    uint32_t vendor;
    uint32_t product;
    uint32_t interface_number;
    uint32_t config_value;
    uint32_t bulk_in_ep;
    uint32_t bulk_out_ep;
    uint32_t bulk_in_max;
    uint32_t bulk_out_max;
    uint32_t ep0_max;
};

struct usb_hid_info {
    uint32_t present;
    uint32_t address;
    uint32_t speed;
    uint32_t vendor;
    uint32_t product;
    uint32_t interface_number;
    uint32_t config_value;
    uint32_t interrupt_ep;
    uint32_t interrupt_interval;
    uint32_t interrupt_max;
    uint32_t reserved;
    uint32_t ep0_max;
};

struct usb_ipc_request {
    uint32_t op;
    uint32_t id;
    uint32_t length;
    uint32_t timeout_ms;
    uint8_t setup[8];
    uint8_t data[USB_IPC_DATA_MAX];
};

struct usb_ipc_response {
    uint32_t op;
    uint32_t id;
    int32_t status;
    uint32_t length;
    struct usb_device_info device;
    uint8_t data[USB_IPC_DATA_MAX];
};

typedef int (*usb_control_fn)(void *ctx, const uint8_t setup[8], uint8_t *data,
                              uint32_t length, uint32_t timeout_ms);
typedef int (*usb_bulk_fn)(void *ctx, int direction_in, uint8_t endpoint,
                           uint8_t *data, uint32_t length, uint32_t timeout_ms);

struct usb_host_ops {
    const char *service;
    void *ctx;
    struct usb_device_info *device;
    usb_control_fn control;
    usb_bulk_fn bulk;
    void (*shutdown)(void *ctx);
    struct usb_hid_info *hid_device;
    usb_control_fn hid_control;
    usb_bulk_fn interrupt_in;
};

static inline void usb_make_setup(uint8_t setup[8], uint8_t request_type,
                                  uint8_t request, uint16_t value, uint16_t index,
                                  uint16_t length) {
    setup[0] = request_type;
    setup[1] = request;
    setup[2] = (uint8_t)(value & 0xff);
    setup[3] = (uint8_t)(value >> 8);
    setup[4] = (uint8_t)(index & 0xff);
    setup[5] = (uint8_t)(index >> 8);
    setup[6] = (uint8_t)(length & 0xff);
    setup[7] = (uint8_t)(length >> 8);
}

static inline int usb_get_descriptor(usb_control_fn control, void *ctx, uint8_t type,
                                     uint8_t index, uint8_t *data, uint32_t length) {
    uint8_t setup[8];
    usb_make_setup(setup, 0x80, 6, (uint16_t)((type << 8) | index), 0,
                   (uint16_t)length);
    return control(ctx, setup, data, length, 2000);
}

static inline int usb_parse_bot_config(const uint8_t *desc, uint32_t length,
                                       struct usb_device_info *info) {
    uint32_t offset = 0;
    int in_bot_interface = 0;
    uint32_t interface_number = 0;
    uint32_t bulk_in = 0;
    uint32_t bulk_out = 0;
    uint32_t bulk_in_max = 0;
    uint32_t bulk_out_max = 0;
    if (length < 9 || desc[1] != 2) return -1;
    info->config_value = desc[5];
    while (offset + 2 <= length) {
        uint32_t size = desc[offset];
        uint32_t type = desc[offset + 1];
        if (size < 2 || offset + size > length) break;
        if (type == 4 && size >= 9) {
            if (in_bot_interface && bulk_in && bulk_out) break;
            in_bot_interface = desc[offset + 5] == 0x08 &&
                               desc[offset + 6] == 0x06 &&
                               desc[offset + 7] == 0x50;
            interface_number = desc[offset + 2];
            if (in_bot_interface) {
                bulk_in = 0;
                bulk_out = 0;
                bulk_in_max = 0;
                bulk_out_max = 0;
            }
        } else if (type == 5 && size >= 7 && in_bot_interface) {
            uint32_t address = desc[offset + 2];
            uint32_t attributes = desc[offset + 3];
            uint32_t max_packet = desc[offset + 4] | (desc[offset + 5] << 8);
            max_packet &= 0x07ff;
            if ((attributes & 0x03) == 2 && max_packet) {
                if (address & 0x80) {
                    bulk_in = address & 0x0f;
                    bulk_in_max = max_packet;
                } else {
                    bulk_out = address & 0x0f;
                    bulk_out_max = max_packet;
                }
            }
        }
        offset += size;
    }
    if (!bulk_in || !bulk_out) return -1;
    info->interface_number = interface_number;
    info->bulk_in_ep = bulk_in;
    info->bulk_out_ep = bulk_out;
    info->bulk_in_max = bulk_in_max;
    info->bulk_out_max = bulk_out_max;
    return 0;
}

static inline int usb_parse_hid_config(const uint8_t *desc, uint32_t length,
                                       struct usb_hid_info *info) {
    uint32_t offset = 0;
    int in_hid_interface = 0;
    uint32_t interface_number = 0;
    uint32_t interrupt_ep = 0;
    uint32_t interrupt_max = 0;
    uint32_t interrupt_interval = 0;
    if (length < 9 || desc[1] != 2) return -1;
    info->config_value = desc[5];
    while (offset + 2 <= length) {
        uint32_t size = desc[offset];
        uint32_t type = desc[offset + 1];
        if (size < 2 || offset + size > length) break;
        if (type == 4 && size >= 9) {
            if (in_hid_interface && interrupt_ep) break;
            in_hid_interface = desc[offset + 5] == 0x03 &&
                               desc[offset + 6] == 0x01 &&
                               desc[offset + 7] == 0x01;
            interface_number = desc[offset + 2];
            if (in_hid_interface) {
                interrupt_ep = 0;
                interrupt_max = 0;
                interrupt_interval = 0;
            }
        } else if (type == 5 && size >= 7 && in_hid_interface) {
            uint32_t address = desc[offset + 2];
            uint32_t attributes = desc[offset + 3];
            uint32_t max_packet = desc[offset + 4] | (desc[offset + 5] << 8);
            max_packet &= 0x07ff;
            if ((attributes & 0x03) == 3 && (address & 0x80) && max_packet) {
                interrupt_ep = address & 0x0f;
                interrupt_max = max_packet;
                interrupt_interval = desc[offset + 6];
            }
        }
        offset += size;
    }
    if (!interrupt_ep) return -1;
    info->interface_number = interface_number;
    info->interrupt_ep = interrupt_ep;
    info->interrupt_max = interrupt_max;
    info->interrupt_interval = interrupt_interval;
    return 0;
}

static inline int usb_host_serve(const struct usb_host_ops *ops) {
    static struct usb_ipc_request request;
    static struct usb_ipc_response response;
    int listen_fd = ipc_create(ops->service, 0);
    if (listen_fd < 0) {
        jmod_log("failed to create USB IPC service");
        return 1;
    }
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_PCI;
    strncpy(reg.name, ops->service, sizeof(reg.name) - 1);
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("failed to register USB host interface");
        close(listen_fd);
        return 1;
    }
    jmod_ready();
    char message[256];
    if (ops->device->present) {
        snprintf(message, sizeof(message),
                 "USB mass storage %04x:%04x address=%u speed=%u bulk-in=%u/%u bulk-out=%u/%u service=%s",
                 ops->device->vendor, ops->device->product, ops->device->address,
                 ops->device->speed, ops->device->bulk_in_ep,
                 ops->device->bulk_in_max, ops->device->bulk_out_ep,
                 ops->device->bulk_out_max, ops->service);
    } else {
        snprintf(message, sizeof(message),
                 "no USB mass storage device found, service=%s", ops->service);
    }
    jmod_log(message);
    if (ops->hid_device && ops->hid_device->present) {
        snprintf(message, sizeof(message),
                 "USB HID boot keyboard %04x:%04x address=%u speed=%u interrupt-in=%u/%u interval=%u service=%s",
                 ops->hid_device->vendor, ops->hid_device->product,
                 ops->hid_device->address, ops->hid_device->speed,
                 ops->hid_device->interrupt_ep, ops->hid_device->interrupt_max,
                 ops->hid_device->interrupt_interval, ops->service);
    } else {
        snprintf(message, sizeof(message),
                 "no USB HID boot keyboard found, service=%s", ops->service);
    }
    jmod_log(message);
    int clients[4];
    for (int i = 0; i < 4; i++) clients[i] = -1;
    while (!jmod_should_stop()) {
        struct pollfd fds[5];
        fds[0].fd = listen_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        for (int i = 0; i < 4; i++) {
            fds[i + 1].fd = clients[i];
            fds[i + 1].events = clients[i] >= 0 ? POLLIN : 0;
            fds[i + 1].revents = 0;
        }
        int ready = poll(fds, 5, 200);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) {
            int accepted = ipc_accept(listen_fd, 0);
            if (accepted >= 0) {
                int placed = 0;
                for (int i = 0; i < 4; i++) {
                    if (clients[i] < 0) {
                        clients[i] = accepted;
                        placed = 1;
                        break;
                    }
                }
                if (!placed) close(accepted);
            }
        }
        for (int i = 0; i < 4; i++) {
            if (clients[i] < 0) continue;
            if (!(fds[i + 1].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t received = ipc_recv(clients[i], &request, sizeof(request), 0);
            if (received <= 0) {
                close(clients[i]);
                clients[i] = -1;
                continue;
            }
            memset(&response, 0, sizeof(response));
            response.op = request.op;
            response.id = request.id;
            response.device = *ops->device;
            uint32_t timeout = request.timeout_ms;
            if (timeout < 100) timeout = 100;
            if (timeout > 10000) timeout = 10000;
            int hid_present = ops->hid_device && ops->hid_device->present;
            if (request.length > USB_IPC_DATA_MAX) {
                response.status = -EINVAL;
            } else if (request.op == USB_IPC_OP_QUERY) {
                response.status = ops->device->present ? 0 : -ENODEV;
            } else if (request.op == USB_IPC_OP_QUERY_HID) {
                if (ops->hid_device)
                    memcpy(&response.device, ops->hid_device,
                           sizeof(response.device));
                response.status = hid_present ? 0 : -ENODEV;
            } else if (request.op == USB_IPC_OP_CONTROL) {
                if (!ops->device->present) {
                    response.status = -ENODEV;
                } else {
                    uint32_t length = request.setup[6] | (request.setup[7] << 8);
                    if (length > USB_IPC_DATA_MAX) {
                        response.status = -EINVAL;
                    } else {
                        memcpy(response.data, request.data, length);
                        int result = ops->control(ops->ctx, request.setup,
                                                  response.data, length, timeout);
                        if (result < 0) response.status = result;
                        else response.length = (uint32_t)result;
                    }
                }
            } else if (request.op == USB_IPC_OP_CONTROL_HID) {
                if (!hid_present || !ops->hid_control) {
                    response.status = -ENODEV;
                } else {
                    memcpy(&response.device, ops->hid_device,
                           sizeof(response.device));
                    uint32_t length = request.setup[6] | (request.setup[7] << 8);
                    if (length > USB_IPC_DATA_MAX) {
                        response.status = -EINVAL;
                    } else {
                        memcpy(response.data, request.data, length);
                        int result = ops->hid_control(ops->ctx, request.setup,
                                                      response.data, length,
                                                      timeout);
                        if (result < 0) response.status = result;
                        else response.length = (uint32_t)result;
                    }
                }
            } else if (request.op == USB_IPC_OP_BULK_IN) {
                if (!ops->device->present) {
                    response.status = -ENODEV;
                } else {
                    int result = ops->bulk(ops->ctx, 1,
                                           (uint8_t)ops->device->bulk_in_ep,
                                           response.data, request.length,
                                           timeout);
                    if (result < 0) response.status = result;
                    else response.length = (uint32_t)result;
                }
            } else if (request.op == USB_IPC_OP_BULK_OUT) {
                if (!ops->device->present) {
                    response.status = -ENODEV;
                } else {
                    memcpy(response.data, request.data, request.length);
                    int result = ops->bulk(ops->ctx, 0,
                                           (uint8_t)ops->device->bulk_out_ep,
                                           response.data, request.length,
                                           timeout);
                    if (result < 0) response.status = result;
                    else response.length = (uint32_t)result;
                }
            } else if (request.op == USB_IPC_OP_INTERRUPT_IN) {
                if (!hid_present || !ops->interrupt_in) {
                    response.status = -ENODEV;
                } else {
                    memcpy(&response.device, ops->hid_device,
                           sizeof(response.device));
                    int result = ops->interrupt_in(
                        ops->ctx, 1, (uint8_t)ops->hid_device->interrupt_ep,
                        response.data, request.length, timeout);
                    if (result < 0) response.status = result;
                    else response.length = (uint32_t)result;
                }
            } else {
                response.status = -EINVAL;
            }
            size_t send_length = sizeof(response) - USB_IPC_DATA_MAX +
                                 response.length;
            if (ipc_send(clients[i], &response, send_length, 0) < 0) {
                close(clients[i]);
                clients[i] = -1;
            }
        }
    }
    for (int i = 0; i < 4; i++) {
        if (clients[i] >= 0) close(clients[i]);
    }
    close(listen_fd);
    if (ops->shutdown) ops->shutdown(ops->ctx);
    jmod_log("USB host controller stopping");
    return 0;
}

#endif
