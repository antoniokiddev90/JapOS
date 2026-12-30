#include <errno.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

extern long __syscall(long number, long a1, long a2, long a3, long a4, long a5, long a6);

static volatile int stop_flag;

static void stop_handler(int signal_number) {
    (void)signal_number;
    stop_flag = 1;
}
volatile int *jmod_stop_flag(void) {
    return &stop_flag;
}
int jmod_should_stop(void) {
    return stop_flag;
}
void jmod_install_stop_handler(void) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = stop_handler;
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
}
int main(int argc, char **argv) {
    jmod_install_stop_handler();
    return jmod_driver_main(argc, argv);
}
int jmod_log(const char *message) {
    return (int)__syscall(JMOD_SYS_LOG, (long)message, 0, 0, 0, 0, 0);
}
int jmod_ready(void) {
    return (int)__syscall(JMOD_SYS_READY, 0, 0, 0, 0, 0, 0);
}
int jmod_pci_config(int write, uint32_t offset, uint32_t size, uint32_t *value) {
    return (int)__syscall(JMOD_SYS_PCI_CONFIG, write, offset, size, (long)value, 0, 0);
}
int jmod_pci_scan(struct jmod_pci_device *devices, int capacity) {
    return (int)__syscall(JMOD_SYS_PCI_SCAN, (long)devices, capacity, 0, 0, 0, 0);
}
void *jmod_mmio_map(uint32_t bar, uint64_t offset, size_t length) {
    long result = __syscall(JMOD_SYS_MMIO_MAP, bar, (long)offset, (long)length, 0, 0, 0);
    return result < 0 ? NULL : (void *)result;
}
int jmod_port_in(uint32_t port, uint32_t size, uint32_t *value) {
    return (int)__syscall(JMOD_SYS_PORT_IO, 0, port, size, (long)value, 0, 0);
}
int jmod_port_out(uint32_t port, uint32_t size, uint32_t value) {
    return (int)__syscall(JMOD_SYS_PORT_IO, 1, port, size, value, 0, 0);
}
void *jmod_dma_alloc(size_t size, uint64_t *phys_addr) {
    struct jmod_dma_result result;
    memset(&result, 0, sizeof(result));
    if (__syscall(JMOD_SYS_DMA_ALLOC, (long)size, (long)&result, 0, 0, 0, 0) != 0)
        return NULL;
    if (phys_addr) *phys_addr = result.phys_addr;
    return (void *)result.user_addr;
}
int jmod_dma_free(void *addr) {
    return (int)__syscall(JMOD_SYS_DMA_FREE, (long)addr, 0, 0, 0, 0, 0);
}
int jmod_irq_wait(int timeout_ms) {
    return (int)__syscall(JMOD_SYS_IRQ_WAIT, timeout_ms, 0, 0, 0, 0, 0);
}
int jmod_register_interface(const struct jmod_register *reg) {
    return (int)__syscall(JMOD_SYS_REGISTER, (long)reg, 0, 0, 0, 0, 0);
}
int jmod_net_get_tx(void *frame, size_t capacity, int timeout_ms) {
    return (int)__syscall(JMOD_SYS_NET_GET_TX, (long)frame, (long)capacity, timeout_ms, 0, 0, 0);
}
int jmod_net_put_rx(const void *frame, size_t length) {
    return (int)__syscall(JMOD_SYS_NET_PUT_RX, (long)frame, (long)length, 0, 0, 0, 0);
}
int jmod_net_set_link(int link_up) {
    return (int)__syscall(JMOD_SYS_NET_LINK, link_up, 0, 0, 0, 0, 0);
}
int jmod_request_get(struct jmod_request *request, int timeout_ms) {
    return (int)__syscall(JMOD_SYS_REQUEST_GET, (long)request, timeout_ms, 0, 0, 0, 0);
}
int jmod_request_complete(const struct jmod_request *request) {
    return (int)__syscall(JMOD_SYS_REQUEST_COMPLETE, (long)request, 0, 0, 0, 0, 0);
}
int jmod_input_inject(const void *bytes, size_t length) {
    return (int)__syscall(JMOD_SYS_INPUT_INJECT, (long)bytes, (long)length, 0, 0, 0, 0);
}
int jmod_custom_push(const void *bytes, size_t length) {
    return (int)__syscall(JMOD_SYS_CUSTOM_PUSH, (long)bytes, (long)length, 0, 0, 0, 0);
}
