#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define RTL_MAC0 0x00
#define RTL_MAR0 0x08
#define RTL_TX_STATUS0 0x10
#define RTL_TX_ADDR0 0x20
#define RTL_RX_BUF 0x30
#define RTL_CMD 0x37
#define RTL_CAPR 0x38
#define RTL_CBR 0x3a
#define RTL_IMR 0x3c
#define RTL_ISR 0x3e
#define RTL_TCR 0x40
#define RTL_RCR 0x44
#define RTL_CONFIG1 0x52
#define RTL_RX_SIZE 65536
#define RTL_TX_SLOTS 4
#define RTL_TX_SIZE 2048

static uint32_t io_base;
static uint8_t *rx_buffer;
static uint32_t rx_offset;
static uint8_t *tx_buffers[RTL_TX_SLOTS];
static int tx_slot;
static uint64_t rx_packets;
static uint64_t tx_packets;

static uint8_t reg_read8(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 1, &value);
    return (uint8_t)value;
}
static uint16_t reg_read16(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 2, &value);
    return (uint16_t)value;
}
static uint32_t reg_read32(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 4, &value);
    return value;
}
static void reg_write8(uint32_t offset, uint8_t value) {
    jmod_port_out(io_base + offset, 1, value);
}
static void reg_write16(uint32_t offset, uint16_t value) {
    jmod_port_out(io_base + offset, 2, value);
}
static void reg_write32(uint32_t offset, uint32_t value) {
    jmod_port_out(io_base + offset, 4, value);
}
static int find_io_base(void) {
    uint32_t bar0 = 0;
    if (jmod_pci_config(0, 0x10, 4, &bar0) != 0) return -1;
    if (!(bar0 & 1U)) return -1;
    io_base = bar0 & ~3U;
    return io_base ? 0 : -1;
}
static void drain_rx(void) {
    for (int packets = 0; packets < 64 && !(reg_read8(RTL_CMD) & 0x01); packets++) {
        uint16_t status = *(uint16_t *)(rx_buffer + rx_offset);
        uint16_t length = *(uint16_t *)(rx_buffer + rx_offset + 2);
        if (length < 64 || length > 1518 + 4) {
            reg_write16(RTL_CAPR, (uint16_t)(rx_offset - 16));
            break;
        }
        if (status & 0x01) {
            uint32_t frame_len = length - 4;
            uint8_t frame[1518];
            uint32_t start = rx_offset + 4;
            for (uint32_t i = 0; i < frame_len; i++)
                frame[i] = rx_buffer[(start + i) % RTL_RX_SIZE];
            if (jmod_net_put_rx(frame, frame_len) >= 0) rx_packets++;
        }
        rx_offset = (rx_offset + length + 4 + 3) & ~3U;
        rx_offset %= RTL_RX_SIZE;
        reg_write16(RTL_CAPR, (uint16_t)(rx_offset - 16));
    }
}
static void drain_tx(void) {
    uint8_t frame[1518];
    for (;;) {
        int length = jmod_net_get_tx(frame, sizeof(frame), 0);
        if (length <= 0) return;
        int slot = tx_slot;
        for (int tries = 0; tries < 10000; tries++) {
            uint32_t status = reg_read32(RTL_TX_STATUS0 + slot * 4);
            if (status & 0x2000U) break;
            if (tries == 9999) return;
        }
        memcpy(tx_buffers[slot], frame, (size_t)length);
        reg_write32(RTL_TX_STATUS0 + slot * 4, (uint32_t)length);
        tx_slot = (tx_slot + 1) % RTL_TX_SLOTS;
        tx_packets++;
    }
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    if (find_io_base() != 0) {
        jmod_log("no I/O BAR found");
        return 1;
    }
    uint8_t mac[6];
    for (int i = 0; i < 6; i++) mac[i] = reg_read8(RTL_MAC0 + i);
    reg_write8(RTL_CONFIG1, 0x00);
    reg_write8(RTL_CMD, 0x10);
    for (int i = 0; i < 10000 && (reg_read8(RTL_CMD) & 0x10); i++) usleep(100);
    uint64_t rx_phys = 0;
    rx_buffer = jmod_dma_alloc(RTL_RX_SIZE + 8192, &rx_phys);
    if (!rx_buffer) return 1;
    memset(rx_buffer, 0, RTL_RX_SIZE + 8192);
    for (int i = 0; i < RTL_TX_SLOTS; i++) {
        uint64_t tx_phys = 0;
        tx_buffers[i] = jmod_dma_alloc(RTL_TX_SIZE, &tx_phys);
        if (!tx_buffers[i]) return 1;
        reg_write32(RTL_TX_ADDR0 + i * 4, (uint32_t)tx_phys);
    }
    reg_write32(RTL_RX_BUF, (uint32_t)rx_phys);
    reg_write16(RTL_IMR, 0x0005);
    reg_write32(RTL_RCR, 0x0000ff0fU);
    reg_write32(RTL_TCR, 0x03000700U);
    for (int i = 0; i < 8; i++) reg_write8(RTL_MAR0 + i, 0xff);
    reg_write8(RTL_CMD, 0x0c);
    rx_offset = 0;
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_NETWORK;
    strncpy(reg.name, "eth1", sizeof(reg.name) - 1);
    memcpy(reg.mac, mac, 6);
    reg.mtu = 1500;
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("failed to register network interface");
        return 1;
    }
    jmod_net_set_link(1);
    jmod_ready();
    char message[160];
    snprintf(message, sizeof(message),
             "RTL8139 ready mac=%02x:%02x:%02x:%02x:%02x:%02x io=%04x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], io_base);
    jmod_log(message);
    while (!jmod_should_stop()) {
        jmod_irq_wait(5);
        uint16_t isr = reg_read16(RTL_ISR);
        if (isr) reg_write16(RTL_ISR, isr);
        drain_rx();
        drain_tx();
    }
    reg_write16(RTL_IMR, 0);
    reg_write8(RTL_CMD, 0x00);
    snprintf(message, sizeof(message), "RTL8139 stopping rx=%llu tx=%llu",
             (unsigned long long)rx_packets, (unsigned long long)tx_packets);
    jmod_log(message);
    return 0;
}
