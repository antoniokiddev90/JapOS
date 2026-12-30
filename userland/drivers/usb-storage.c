#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/jmod.h>
#include <unistd.h>
#include "usb_ipc.h"

struct storage_state {
    int fd;
    const char *service;
    struct usb_device_info device;
    uint32_t next_id;
    uint32_t tag;
    uint32_t lun;
    uint64_t sectors;
    uint32_t sector_size;
    uint32_t writes_since_sync;
};

static struct storage_state state;
static struct usb_ipc_request request;
static struct usb_ipc_response response;

static int ipc_call(uint32_t op, const uint8_t setup[8], uint8_t *data,
                    uint32_t length, uint32_t timeout_ms) {
    memset(&request, 0, sizeof(request));
    request.op = op;
    request.id = ++state.next_id;
    request.length = length;
    request.timeout_ms = timeout_ms;
    if (setup) memcpy(request.setup, setup, 8);
    if (data && length && op != USB_IPC_OP_BULK_IN)
        memcpy(request.data, data, length);
    size_t send_length = sizeof(request) - USB_IPC_DATA_MAX +
                         (op == USB_IPC_OP_BULK_IN ? 0 : length);
    if (ipc_send(state.fd, &request, send_length, 0) < 0) return -EIO;
    struct pollfd pfd;
    pfd.fd = state.fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int ready = poll(&pfd, 1, (int)timeout_ms + 3000);
    if (ready <= 0) return -ETIMEDOUT;
    ssize_t received = ipc_recv(state.fd, &response, sizeof(response), 0);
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

static int storage_control(const uint8_t setup[8], uint8_t *data, uint32_t length) {
    return ipc_call(USB_IPC_OP_CONTROL, setup, data, length, 3000);
}
static int clear_halt(uint32_t endpoint_address) {
    uint8_t setup[8];
    usb_make_setup(setup, 0x02, 1, 0, (uint16_t)endpoint_address, 0);
    return storage_control(setup, NULL, 0);
}
static int bot_reset(void) {
    uint8_t setup[8];
    usb_make_setup(setup, 0x21, 0xff, 0,
                   (uint16_t)state.device.interface_number, 0);
    int result = storage_control(setup, NULL, 0);
    clear_halt(0x80U | state.device.bulk_in_ep);
    clear_halt(state.device.bulk_out_ep);
    return result;
}
static void put_be32(uint8_t *data, uint32_t value) {
    data[0] = (uint8_t)(value >> 24);
    data[1] = (uint8_t)(value >> 16);
    data[2] = (uint8_t)(value >> 8);
    data[3] = (uint8_t)value;
}
static uint32_t get_be32(const uint8_t *data) {
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | data[3];
}
static uint64_t get_be64(const uint8_t *data) {
    return ((uint64_t)get_be32(data) << 32) | get_be32(data + 4);
}

static int scsi_command(const uint8_t *command, uint32_t command_length,
                        uint8_t *data, uint32_t data_length, int direction_in,
                        int request_sense_on_error) {
    uint8_t cbw[31];
    memset(cbw, 0, sizeof(cbw));
    cbw[0] = 'U';
    cbw[1] = 'S';
    cbw[2] = 'B';
    cbw[3] = 'C';
    uint32_t tag = ++state.tag;
    memcpy(cbw + 4, &tag, 4);
    memcpy(cbw + 8, &data_length, 4);
    cbw[12] = direction_in ? 0x80 : 0x00;
    cbw[13] = (uint8_t)state.lun;
    cbw[14] = (uint8_t)command_length;
    memcpy(cbw + 15, command, command_length);
    int result = ipc_call(USB_IPC_OP_BULK_OUT, NULL, cbw, sizeof(cbw), 3000);
    if (result < 0) {
        char message[96];
        snprintf(message, sizeof(message), "SCSI %02x CBW failed result=%d",
                 command[0], result);
        jmod_log(message);
        if (result == USB_IPC_STALL) clear_halt(state.device.bulk_out_ep);
        return result;
    }
    int actual = 0;
    if (data_length) {
        result = ipc_call(direction_in ? USB_IPC_OP_BULK_IN : USB_IPC_OP_BULK_OUT,
                          NULL, data, data_length, 5000);
        if (result == USB_IPC_STALL) {
            clear_halt(direction_in ? 0x80U | state.device.bulk_in_ep
                                    : state.device.bulk_out_ep);
        } else if (result < 0) {
            return result;
        } else {
            actual = result;
        }
    }
    uint8_t csw[13];
    result = ipc_call(USB_IPC_OP_BULK_IN, NULL, csw, sizeof(csw), 3000);
    if (result == USB_IPC_STALL) {
        clear_halt(0x80U | state.device.bulk_in_ep);
        result = ipc_call(USB_IPC_OP_BULK_IN, NULL, csw, sizeof(csw), 3000);
    }
    if (result < (int)sizeof(csw)) return result < 0 ? result : -EIO;
    if (memcmp(csw, "USBS", 4) != 0) {
        bot_reset();
        return -EIO;
    }
    uint32_t csw_tag = 0;
    memcpy(&csw_tag, csw + 4, 4);
    if (csw_tag != tag) {
        bot_reset();
        return -EIO;
    }
    if (csw[12] == 2) {
        bot_reset();
        return -EIO;
    }
    if (csw[12] != 0) {
        if (request_sense_on_error) {
            uint8_t sense_command[6] = {0x03, 0, 0, 0, 18, 0};
            uint8_t sense[18];
            memset(sense, 0, sizeof(sense));
            int sense_result = scsi_command(sense_command, 6, sense,
                                            sizeof(sense), 1, 0);
            if (sense_result >= 14) {
                char message[128];
                snprintf(message, sizeof(message),
                         "SCSI sense key=%u asc=%02x ascq=%02x",
                         sense[2] & 0x0fU, sense[12], sense[13]);
                jmod_log(message);
            }
        }
        return -EIO;
    }
    return actual;
}

static int synchronize_cache(void) {
    uint8_t command[10];
    memset(command, 0, sizeof(command));
    command[0] = 0x35;
    int result = scsi_command(command, 10, NULL, 0, 0, 1);
    if (result >= 0) state.writes_since_sync = 0;
    return result;
}

static int initialize_device(void) {
    uint8_t setup[8];
    uint8_t max_lun = 0;
    usb_make_setup(setup, 0xa1, 0xfe, 0,
                   (uint16_t)state.device.interface_number, 1);
    int result = storage_control(setup, &max_lun, 1);
    state.lun = 0;
    if (result >= 1 && max_lun > 0) {
        char message[96];
        snprintf(message, sizeof(message),
                 "device reports max LUN %u, using LUN 0", max_lun);
        jmod_log(message);
    }
    bot_reset();
    uint8_t inquiry_command[6] = {0x12, 0, 0, 0, 36, 0};
    uint8_t inquiry[36];
    memset(inquiry, 0, sizeof(inquiry));
    result = scsi_command(inquiry_command, 6, inquiry, sizeof(inquiry), 1, 1);
    if (result < 36) {
        bot_reset();
        memset(inquiry, 0, sizeof(inquiry));
        result = scsi_command(inquiry_command, 6, inquiry, sizeof(inquiry), 1, 1);
    }
    if (result < 36) return result < 0 ? result : -EIO;
    char vendor[9];
    char product[17];
    memcpy(vendor, inquiry + 8, 8);
    vendor[8] = 0;
    memcpy(product, inquiry + 16, 16);
    product[16] = 0;
    for (int i = 7; i >= 0 && vendor[i] == ' '; i--) vendor[i] = 0;
    for (int i = 15; i >= 0 && product[i] == ' '; i--) product[i] = 0;
    char message[192];
    snprintf(message, sizeof(message), "USB storage %s %s via %s", vendor,
             product, state.service);
    jmod_log(message);
    uint8_t ready_command[6] = {0x00, 0, 0, 0, 0, 0};
    int ready = 0;
    for (int i = 0; i < 20; i++) {
        result = scsi_command(ready_command, 6, NULL, 0, 0, 1);
        if (result >= 0) {
            ready = 1;
            break;
        }
        usleep(100000);
    }
    if (!ready) return -EIO;
    uint8_t capacity_command[10];
    memset(capacity_command, 0, sizeof(capacity_command));
    capacity_command[0] = 0x25;
    uint8_t capacity[32];
    memset(capacity, 0, sizeof(capacity));
    result = scsi_command(capacity_command, 10, capacity, 8, 1, 1);
    if (result < 8) return result < 0 ? result : -EIO;
    uint32_t last_lba = get_be32(capacity);
    state.sector_size = get_be32(capacity + 4);
    if (last_lba == 0xffffffffU) {
        uint8_t capacity16[16];
        memset(capacity16, 0, sizeof(capacity16));
        capacity16[0] = 0x9e;
        capacity16[1] = 0x10;
        put_be32(capacity16 + 10, 32);
        result = scsi_command(capacity16, 16, capacity, 32, 1, 1);
        if (result < 12) return result < 0 ? result : -EIO;
        state.sectors = get_be64(capacity) + 1;
        state.sector_size = get_be32(capacity + 8);
    } else {
        state.sectors = (uint64_t)last_lba + 1;
    }
    if (state.sectors == 0 || (state.sector_size != 512 &&
                               state.sector_size != 2048 &&
                               state.sector_size != 4096))
        return -EIO;
    return 0;
}

static int read_sector(uint64_t lba, uint8_t *data) {
    uint8_t command[10];
    memset(command, 0, sizeof(command));
    command[0] = 0x28;
    put_be32(command + 2, (uint32_t)lba);
    command[7] = 0;
    command[8] = 1;
    int result = scsi_command(command, 10, data, state.sector_size, 1, 1);
    return result == (int)state.sector_size ? 0 : -EIO;
}
static int write_sector(uint64_t lba, uint8_t *data) {
    uint8_t command[10];
    memset(command, 0, sizeof(command));
    command[0] = 0x2a;
    put_be32(command + 2, (uint32_t)lba);
    command[7] = 0;
    command[8] = 1;
    int result = scsi_command(command, 10, data, state.sector_size, 0, 1);
    if (result < 0) return -EIO;
    state.writes_since_sync++;
    if (state.writes_since_sync >= 32) synchronize_cache();
    return 0;
}

int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    memset(&state, 0, sizeof(state));
    state.fd = -1;
    const char *services[] = {"usb-uhci", "usb-ehci", "usb-xhci"};
    for (int i = 0; i < 3; i++) {
        int fd = ipc_connect(services[i], 0);
        if (fd < 0) continue;
        state.fd = fd;
        state.service = services[i];
        state.next_id = 0;
        int result = ipc_call(USB_IPC_OP_QUERY, NULL, NULL, 0, 3000);
        if (result >= 0 && response.device.present) {
            state.device = response.device;
            break;
        }
        close(fd);
        state.fd = -1;
        state.service = NULL;
    }
    if (state.fd < 0) {
        jmod_log("no USB mass storage device on any USB host controller");
        fprintf(stderr,
                "usb-storage: no USB mass storage device on any USB host controller\n");
        return 1;
    }
    if (initialize_device() != 0) {
        jmod_log("USB mass storage initialization failed");
        fprintf(stderr, "usb-storage: device initialization failed\n");
        close(state.fd);
        return 1;
    }
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_DISK;
    strncpy(reg.name, "usb0", sizeof(reg.name) - 1);
    reg.sectors = state.sectors;
    reg.sector_size = state.sector_size;
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("failed to register /dev/usb0");
        close(state.fd);
        return 1;
    }
    jmod_ready();
    char message[160];
    snprintf(message, sizeof(message), "/dev/usb0 ready sectors=%llu sector-size=%u via %s",
             (unsigned long long)state.sectors, state.sector_size, state.service);
    jmod_log(message);
    static struct jmod_request disk_request;
    int controller_lost = 0;
    while (!jmod_should_stop()) {
        int result = jmod_request_get(&disk_request, 200);
        if (result == 0) {
            if (disk_request.arg0 >= state.sectors ||
                disk_request.arg1 != state.sector_size) {
                disk_request.result = -EINVAL;
            } else if (disk_request.op == JMOD_REQ_DISK_READ) {
                disk_request.result = read_sector(disk_request.arg0,
                                                  disk_request.data);
                disk_request.length = state.sector_size;
            } else if (disk_request.op == JMOD_REQ_DISK_WRITE) {
                disk_request.result = write_sector(disk_request.arg0,
                                                   disk_request.data);
            } else {
                disk_request.result = -EINVAL;
            }
            if (disk_request.result != 0) {
                char message[128];
                snprintf(message, sizeof(message),
                         "disk request op=%u lba=%llu result=%d",
                         disk_request.op,
                         (unsigned long long)disk_request.arg0,
                         disk_request.result);
                jmod_log(message);
            }
            jmod_request_complete(&disk_request);
            continue;
        }
        struct pollfd pfd;
        pfd.fd = state.fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLHUP | POLLERR))) {
            controller_lost = 1;
            break;
        }
    }
    if (!controller_lost && state.writes_since_sync) synchronize_cache();
    close(state.fd);
    if (controller_lost) {
        jmod_log("USB host controller connection lost, /dev/usb0 removed");
        return 1;
    }
    jmod_log("USB mass storage stopping");
    return 0;
}
