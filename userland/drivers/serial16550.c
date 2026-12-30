#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define UART_RBR 0
#define UART_THR 0
#define UART_IER 1
#define UART_FCR 2
#define UART_LCR 3
#define UART_MCR 4
#define UART_LSR 5
#define UART_MSR 6
#define UART_SCR 7
#define UART_DLL 0
#define UART_DLM 1

static uint32_t io_base;
static uint64_t bytes_rx;
static uint64_t bytes_tx;
static uint64_t bytes_dropped;

static uint8_t reg_read(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 1, &value);
    return (uint8_t)value;
}
static void reg_write(uint32_t offset, uint8_t value) {
    jmod_port_out(io_base + offset, 1, value);
}
static int find_io_bar(void) {
    for (uint32_t bar = 0; bar < 6; bar++) {
        uint32_t value = 0;
        if (jmod_pci_config(0, 0x10 + bar * 4, 4, &value) != 0) return -1;
        if ((value & 1U) && (value & ~3U)) {
            io_base = value & ~3U;
            return 0;
        }
    }
    return -1;
}
static int uart_present(void) {
    reg_write(UART_SCR, 0x5a);
    if (reg_read(UART_SCR) != 0x5a) return 0;
    reg_write(UART_SCR, 0xa5);
    return reg_read(UART_SCR) == 0xa5;
}
static void uart_init(void) {
    reg_write(UART_IER, 0x00);
    reg_write(UART_LCR, 0x80);
    reg_write(UART_DLL, 0x01);
    reg_write(UART_DLM, 0x00);
    reg_write(UART_LCR, 0x03);
    reg_write(UART_FCR, 0xc7);
    reg_write(UART_MCR, 0x03);
    (void)reg_read(UART_RBR);
    (void)reg_read(UART_LSR);
    (void)reg_read(UART_MSR);
}
static int uart_write_byte(uint8_t byte) {
    for (int i = 0; i < 100000; i++) {
        if (reg_read(UART_LSR) & 0x20U) {
            reg_write(UART_THR, byte);
            bytes_tx++;
            return 0;
        }
        if (jmod_should_stop()) return -1;
        usleep(50);
    }
    return -1;
}
static void drain_rx(void) {
    uint8_t data[256];
    uint32_t length = 0;
    while (length < sizeof(data) && (reg_read(UART_LSR) & 0x01U))
        data[length++] = reg_read(UART_RBR);
    if (!length) return;
    int pushed = jmod_custom_push(data, length);
    if (pushed < 0) pushed = 0;
    bytes_rx += (uint64_t)pushed;
    bytes_dropped += length - (uint32_t)pushed;
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0003U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    if (find_io_bar() != 0) {
        jmod_log("serial16550: no I/O BAR found");
        return 1;
    }
    if (!uart_present()) {
        jmod_log("serial16550: UART scratch register test failed");
        return 1;
    }
    uart_init();
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_CUSTOM;
    strncpy(reg.name, "ttys1", sizeof(reg.name) - 1);
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("serial16550: failed to register /dev/ttys1");
        return 1;
    }
    jmod_ready();
    char message[192];
    snprintf(message, sizeof(message),
             "serial16550 ready /dev/ttys1 io=0x%x 115200 8n1 fifo polling",
             io_base);
    jmod_log(message);
    static struct jmod_request request;
    while (!jmod_should_stop()) {
        drain_rx();
        int result = jmod_request_get(&request, 5);
        if (result != 0) continue;
        if (request.op != JMOD_REQ_CUSTOM_WRITE) {
            request.result = -EINVAL;
            jmod_request_complete(&request);
            continue;
        }
        request.result = 0;
        for (uint32_t i = 0; i < request.length; i++) {
            if (uart_write_byte(request.data[i]) != 0) {
                request.result = -EIO;
                break;
            }
            if ((i & 0x3fU) == 0x3fU) drain_rx();
        }
        jmod_request_complete(&request);
    }
    reg_write(UART_IER, 0x00);
    reg_write(UART_MCR, 0x00);
    snprintf(message, sizeof(message),
             "serial16550 stopping rx=%llu tx=%llu dropped=%llu",
             (unsigned long long)bytes_rx, (unsigned long long)bytes_tx,
             (unsigned long long)bytes_dropped);
    jmod_log(message);
    return 0;
}
