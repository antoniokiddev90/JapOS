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
    struct usb_client clients[3];
    int bound;
    struct usb_device_info device;
    uint32_t tag;
    uint32_t lun;
    uint64_t sectors;
    uint32_t sector_size;
    uint32_t writes_since_sync;
    int initialized;
    int device_lost;
    uint32_t failed_generation;
    int failed_service;
    uint64_t retry_after_ms;
    uint64_t next_query_ms;
    uint64_t reconnect_after_ms[3];
    uint8_t cache[4096];
    uint64_t cache_lba;
    int cache_valid;
};

static struct storage_state state;
static const char *const service_names[3] = {"usb-uhci", "usb-ehci",
                                             "usb-xhci"};

static int ipc_call(uint32_t op, const uint8_t setup[8], uint8_t *data,
                    uint32_t length, uint32_t timeout_ms) {
    if (state.bound < 0) return -ENODEV;
    int result = usb_client_call(&state.clients[state.bound], op, setup, data,
                                 length, timeout_ms, 0);
    if (result == -ENODEV) state.device_lost = 1;
    return result;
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
        if (result == -ENODEV) return -ENODEV;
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
        if (result == -ENODEV) {
            return -ENODEV;
        } else if (result == USB_IPC_STALL) {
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
    if (result == -ENODEV) return -ENODEV;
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
    if (result == -ENODEV) return -ENODEV;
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
    snprintf(message, sizeof(message), "USB storage %s %s via %s generation=%u",
             vendor, product, service_names[state.bound],
             state.device.generation);
    jmod_log(message);
    uint8_t ready_command[6] = {0x00, 0, 0, 0, 0, 0};
    int ready = 0;
    for (int i = 0; i < 20; i++) {
        result = scsi_command(ready_command, 6, NULL, 0, 0, 1);
        if (result == -ENODEV) return -ENODEV;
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

static int read_device_sector(uint64_t lba, uint8_t *data) {
    if (lba > 0xffffffffULL) return -EIO;
    uint8_t command[10];
    memset(command, 0, sizeof(command));
    command[0] = 0x28;
    put_be32(command + 2, (uint32_t)lba);
    command[7] = 0;
    command[8] = 1;
    int result = scsi_command(command, 10, data, state.sector_size, 1, 1);
    if (result == -ENODEV) return -ENODEV;
    return result == (int)state.sector_size ? 0 : -EIO;
}

static int write_device_sector(uint64_t lba, uint8_t *data) {
    if (lba > 0xffffffffULL) return -EIO;
    uint8_t command[10];
    memset(command, 0, sizeof(command));
    command[0] = 0x2a;
    put_be32(command + 2, (uint32_t)lba);
    command[7] = 0;
    command[8] = 1;
    int result = scsi_command(command, 10, data, state.sector_size, 0, 1);
    if (result < 0) return result == -ENODEV ? -ENODEV : -EIO;
    state.writes_since_sync++;
    if (state.writes_since_sync >= 32) synchronize_cache();
    return 0;
}

static int load_cache_sector(uint64_t device_lba) {
    if (state.cache_valid && state.cache_lba == device_lba) return 0;
    int result = read_device_sector(device_lba, state.cache);
    if (result != 0) {
        state.cache_valid = 0;
        return result;
    }
    state.cache_lba = device_lba;
    state.cache_valid = 1;
    return 0;
}

static int read_sector(uint64_t lba, uint8_t *data) {
    if (!state.initialized) return -ENODEV;
    uint64_t byte_offset = lba * 512U;
    if (byte_offset + 512U > state.sectors * state.sector_size) return -EIO;
    if (state.sector_size == 512) return read_device_sector(lba, data);
    uint64_t device_lba = byte_offset / state.sector_size;
    uint32_t offset = (uint32_t)(byte_offset % state.sector_size);
    int result = load_cache_sector(device_lba);
    if (result != 0) return result;
    memcpy(data, state.cache + offset, 512);
    return 0;
}

static int write_sector(uint64_t lba, uint8_t *data) {
    if (!state.initialized) return -ENODEV;
    uint64_t byte_offset = lba * 512U;
    if (byte_offset + 512U > state.sectors * state.sector_size) return -EIO;
    if (state.sector_size == 512) {
        int result = write_device_sector(lba, data);
        if (result == 0 && state.cache_valid && state.cache_lba == lba)
            memcpy(state.cache, data, 512);
        return result;
    }
    uint64_t device_lba = byte_offset / state.sector_size;
    uint32_t offset = (uint32_t)(byte_offset % state.sector_size);
    int result = load_cache_sector(device_lba);
    if (result != 0) return result;
    memcpy(state.cache + offset, data, 512);
    result = write_device_sector(device_lba, state.cache);
    if (result != 0) state.cache_valid = 0;
    return result;
}

static void unbind_device(const char *reason) {
    if (state.bound < 0) return;
    char message[192];
    snprintf(message, sizeof(message),
             "/dev/usb0 device removed via %s generation=%u (%s), requests return ENODEV until a device returns",
             service_names[state.bound], state.device.generation, reason);
    jmod_log(message);
    state.clients[state.bound].generation = 0;
    state.bound = -1;
    state.initialized = 0;
    state.device_lost = 0;
    state.writes_since_sync = 0;
    state.cache_valid = 0;
    memset(&state.device, 0, sizeof(state.device));
}

static void try_initialize(uint64_t now) {
    state.cache_valid = 0;
    state.writes_since_sync = 0;
    if (initialize_device() == 0) {
        state.initialized = 1;
        state.failed_generation = 0;
        state.failed_service = -1;
        char message[224];
        snprintf(message, sizeof(message),
                 "/dev/usb0 ready sectors=%llu sector-size=%u via %s generation=%u",
                 (unsigned long long)state.sectors, state.sector_size,
                 service_names[state.bound], state.device.generation);
        jmod_log(message);
    } else {
        int first_failure = state.failed_generation !=
                                state.device.generation ||
                            state.failed_service != state.bound;
        state.initialized = 0;
        state.failed_generation = state.device.generation;
        state.failed_service = state.bound;
        state.retry_after_ms = now + 2000;
        if (first_failure) {
            char message[192];
            snprintf(message, sizeof(message),
                     "USB mass storage initialization failed via %s generation=%u, retrying while it stays connected",
                     service_names[state.bound], state.device.generation);
            jmod_log(message);
        }
    }
}

static void poll_hosts(uint64_t now) {
    int candidate = -1;
    struct usb_device_info candidate_info;
    memset(&candidate_info, 0, sizeof(candidate_info));
    for (int i = 0; i < 3; i++) {
        if (state.clients[i].fd < 0) {
            if (now < state.reconnect_after_ms[i]) continue;
            int fd = ipc_connect(service_names[i], 0);
            if (fd < 0) {
                state.reconnect_after_ms[i] = now + 1000;
                continue;
            }
            state.clients[i].fd = fd;
            state.clients[i].next_id = 0;
            state.clients[i].generation = 0;
        }
        int result = usb_client_call(&state.clients[i], USB_IPC_OP_QUERY,
                                     NULL, NULL, 0, 1000, 700);
        if (result == -EIO) {
            close(state.clients[i].fd);
            state.clients[i].fd = -1;
            state.reconnect_after_ms[i] = now + 500;
            if (state.bound == i) unbind_device("controller connection lost");
            continue;
        }
        if (result == -ETIMEDOUT) continue;
        struct usb_device_info info = state.clients[i].response.device;
        if (state.bound == i &&
            (!info.present || info.generation != state.device.generation)) {
            unbind_device(info.present ? "device replaced"
                                       : "device disconnected");
        }
        if (info.present && candidate < 0 && state.bound != i) {
            candidate = i;
            candidate_info = info;
        }
    }
    state.device_lost = 0;
    if (state.bound < 0 && candidate >= 0) {
        if (candidate == state.failed_service &&
            candidate_info.generation == state.failed_generation &&
            now < state.retry_after_ms)
            return;
        state.bound = candidate;
        state.device = candidate_info;
        state.clients[candidate].generation = candidate_info.generation;
        state.initialized = 0;
        try_initialize(now);
    } else if (state.bound >= 0 && !state.initialized &&
               now >= state.retry_after_ms) {
        try_initialize(now);
    }
}

int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    memset(&state, 0, sizeof(state));
    state.bound = -1;
    state.failed_service = -1;
    for (int i = 0; i < 3; i++) state.clients[i].fd = -1;
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_DISK;
    strncpy(reg.name, "usb0", sizeof(reg.name) - 1);
    reg.sectors = 0xffffffffULL;
    reg.sector_size = 512;
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("failed to register /dev/usb0");
        return 1;
    }
    jmod_ready();
    jmod_log("/dev/usb0 registered for USB hotplug, waiting for mass storage on usb-uhci, usb-ehci or usb-xhci");
    static struct jmod_request disk_request;
    while (!jmod_should_stop()) {
        uint64_t now = usb_now_ms();
        if (state.device_lost || now >= state.next_query_ms) {
            poll_hosts(now);
            state.next_query_ms =
                usb_now_ms() + (state.initialized ? 500 : 250);
        }
        int result = jmod_request_get(&disk_request, 200);
        if (result != 0) continue;
        if (disk_request.arg1 != 512) {
            disk_request.result = -EINVAL;
        } else if (!state.initialized) {
            disk_request.result = -ENODEV;
        } else if (disk_request.op == JMOD_REQ_DISK_READ) {
            disk_request.result = read_sector(disk_request.arg0,
                                              disk_request.data);
            disk_request.length = 512;
        } else if (disk_request.op == JMOD_REQ_DISK_WRITE) {
            disk_request.result = write_sector(disk_request.arg0,
                                               disk_request.data);
        } else {
            disk_request.result = -EINVAL;
        }
        if (disk_request.result != 0 && disk_request.result != -ENODEV) {
            char message[128];
            snprintf(message, sizeof(message),
                     "disk request op=%u lba=%llu result=%d",
                     disk_request.op,
                     (unsigned long long)disk_request.arg0,
                     disk_request.result);
            jmod_log(message);
        }
        jmod_request_complete(&disk_request);
    }
    if (state.initialized && state.writes_since_sync) synchronize_cache();
    for (int i = 0; i < 3; i++) {
        if (state.clients[i].fd >= 0) close(state.clients[i].fd);
    }
    jmod_log("USB mass storage stopping");
    return 0;
}
