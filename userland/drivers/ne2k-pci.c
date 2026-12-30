#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define NE_CR 0x00
#define NE_PSTART 0x01
#define NE_PSTOP 0x02
#define NE_BNRY 0x03
#define NE_TPSR 0x04
#define NE_TBCR0 0x05
#define NE_TBCR1 0x06
#define NE_ISR 0x07
#define NE_RSAR0 0x08
#define NE_RSAR1 0x09
#define NE_RBCR0 0x0a
#define NE_RBCR1 0x0b
#define NE_RCR 0x0c
#define NE_TCR 0x0d
#define NE_DCR 0x0e
#define NE_IMR 0x0f
#define NE_DATA 0x10
#define NE_RESET 0x1f
#define NE_PAR0 0x01
#define NE_CURR 0x07
#define NE_MAR0 0x08
#define TX_PAGE 0x40
#define RX_START_PAGE 0x46
#define RX_STOP_PAGE 0x80
#define ISR_PRX 0x01
#define ISR_PTX 0x02
#define ISR_RXE 0x04
#define ISR_TXE 0x08
#define ISR_OVW 0x10
#define ISR_RDC 0x40
#define ISR_RST 0x80

static uint32_t io_base;
static uint8_t mac[6];
static int tx_busy;
static uint64_t rx_packets;
static uint64_t tx_packets;

static uint8_t reg_read(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 1, &value);
    return (uint8_t)value;
}
static void reg_write(uint32_t offset, uint8_t value) {
    jmod_port_out(io_base + offset, 1, value);
}
static int find_io_base(void) {
    for (int bar = 0; bar < 6; bar++) {
        uint32_t value = 0;
        if (jmod_pci_config(0, 0x10U + (uint32_t)bar * 4U, 4, &value) != 0) continue;
        if ((value & 1U) && (value & ~3U)) {
            io_base = value & ~3U;
            return 0;
        }
    }
    return -1;
}
static int wait_isr(uint8_t mask) {
    for (int i = 0; i < 10000; i++) {
        if (reg_read(NE_ISR) & mask) return 0;
        usleep(10);
    }
    return -1;
}
static int remote_read(uint16_t address, uint8_t *buffer, uint16_t length) {
    reg_write(NE_RBCR0, (uint8_t)length);
    reg_write(NE_RBCR1, (uint8_t)(length >> 8));
    reg_write(NE_RSAR0, (uint8_t)address);
    reg_write(NE_RSAR1, (uint8_t)(address >> 8));
    reg_write(NE_ISR, ISR_RDC);
    reg_write(NE_CR, 0x0a);
    for (uint16_t i = 0; i < length; i++) buffer[i] = reg_read(NE_DATA);
    if (wait_isr(ISR_RDC) != 0) return -1;
    reg_write(NE_ISR, ISR_RDC);
    return 0;
}
static int remote_write(uint16_t address, const uint8_t *buffer, uint16_t length) {
    reg_write(NE_RBCR0, (uint8_t)length);
    reg_write(NE_RBCR1, (uint8_t)(length >> 8));
    reg_write(NE_RSAR0, (uint8_t)address);
    reg_write(NE_RSAR1, (uint8_t)(address >> 8));
    reg_write(NE_ISR, ISR_RDC);
    reg_write(NE_CR, 0x12);
    for (uint16_t i = 0; i < length; i++) reg_write(NE_DATA, buffer[i]);
    if (wait_isr(ISR_RDC) != 0) return -1;
    reg_write(NE_ISR, ISR_RDC);
    return 0;
}
static int reset_and_read_mac(void) {
    uint8_t value = reg_read(NE_RESET);
    reg_write(NE_RESET, value);
    if (wait_isr(ISR_RST) != 0) return -1;
    reg_write(NE_ISR, 0xff);
    reg_write(NE_CR, 0x21);
    reg_write(NE_DCR, 0x48);
    reg_write(NE_RBCR0, 0);
    reg_write(NE_RBCR1, 0);
    reg_write(NE_RCR, 0x20);
    reg_write(NE_TCR, 0x02);
    reg_write(NE_TPSR, TX_PAGE);
    reg_write(NE_PSTART, RX_START_PAGE);
    reg_write(NE_PSTOP, RX_STOP_PAGE);
    reg_write(NE_BNRY, RX_START_PAGE);
    reg_write(NE_ISR, 0xff);
    reg_write(NE_IMR, 0x00);
    uint8_t prom[32];
    memset(prom, 0, sizeof(prom));
    if (remote_read(0, prom, sizeof(prom)) != 0) return -1;
    for (int i = 0; i < 6; i++) mac[i] = prom[i * 2];
    if ((mac[0] & 1U) || (mac[0] == 0 && mac[1] == 0 && mac[2] == 0)) {
        for (int i = 0; i < 6; i++) mac[i] = prom[i];
    }
    return (mac[0] & 1U) ? -1 : 0;
}
static void start_device(void) {
    reg_write(NE_CR, 0x61);
    for (int i = 0; i < 6; i++) reg_write(NE_PAR0 + (uint32_t)i, mac[i]);
    for (int i = 0; i < 8; i++) reg_write(NE_MAR0 + (uint32_t)i, 0xff);
    reg_write(NE_CURR, RX_START_PAGE + 1);
    reg_write(NE_CR, 0x22);
    reg_write(NE_RCR, 0x0c);
    reg_write(NE_TCR, 0x00);
    reg_write(NE_ISR, 0xff);
    reg_write(NE_IMR, ISR_PRX | ISR_PTX | ISR_RXE | ISR_TXE | ISR_OVW);
    tx_busy = 0;
}
static void recover_overflow(void) {
    uint8_t bnry = reg_read(NE_BNRY);
    reg_write(NE_CR, 0x21);
    for (int i = 0; i < 1000; i++) usleep(10);
    reg_write(NE_RBCR0, 0);
    reg_write(NE_RBCR1, 0);
    reg_write(NE_TCR, 0x02);
    reg_write(NE_CR, 0x22);
    reg_write(NE_BNRY, bnry);
    reg_write(NE_TCR, 0x00);
    reg_write(NE_ISR, ISR_OVW);
    tx_busy = 0;
}
static void drain_rx(void) {
    for (int budget = 0; budget < 32; budget++) {
        reg_write(NE_CR, 0x62);
        uint8_t curr = reg_read(NE_CURR);
        reg_write(NE_CR, 0x22);
        uint8_t bnry = reg_read(NE_BNRY);
        uint8_t next = (uint8_t)(bnry + 1);
        if (next >= RX_STOP_PAGE) next = RX_START_PAGE;
        if (next == curr) break;
        uint8_t header[4];
        if (remote_read((uint16_t)next << 8, header, 4) != 0) break;
        uint8_t status = header[0];
        uint8_t next_page = header[1];
        uint16_t length = (uint16_t)header[2] | ((uint16_t)header[3] << 8);
        if (next_page < RX_START_PAGE || next_page >= RX_STOP_PAGE ||
            length < 4 + 14 || length > 4 + 1518 + 4) {
            reg_write(NE_BNRY, (uint8_t)(curr == RX_START_PAGE ? RX_STOP_PAGE - 1 : curr - 1));
            break;
        }
        if (status & 0x01U) {
            uint16_t frame_len = (uint16_t)(length - 4);
            uint8_t frame[1518];
            uint16_t done = 0;
            int failed = 0;
            uint8_t page = next;
            uint16_t offset = 4;
            while (done < frame_len) {
                uint16_t chunk = (uint16_t)(256 - offset);
                if (chunk > frame_len - done) chunk = (uint16_t)(frame_len - done);
                if (remote_read((uint16_t)(((uint16_t)page << 8) + offset),
                                frame + done, chunk) != 0) {
                    failed = 1;
                    break;
                }
                done = (uint16_t)(done + chunk);
                offset = 0;
                page++;
                if (page >= RX_STOP_PAGE) page = RX_START_PAGE;
            }
            if (!failed && frame_len >= 14 && jmod_net_put_rx(frame, frame_len) >= 0)
                rx_packets++;
        }
        reg_write(NE_BNRY, (uint8_t)(next_page == RX_START_PAGE ? RX_STOP_PAGE - 1 : next_page - 1));
    }
}
static int tx_ready(void) {
    if (!tx_busy) return 1;
    uint8_t isr = reg_read(NE_ISR);
    if (isr & (ISR_PTX | ISR_TXE)) {
        reg_write(NE_ISR, (uint8_t)(isr & (ISR_PTX | ISR_TXE)));
        tx_busy = 0;
        return 1;
    }
    if (!(reg_read(NE_CR) & 0x04U)) {
        tx_busy = 0;
        return 1;
    }
    return 0;
}
static void drain_tx(void) {
    while (tx_ready()) {
        uint8_t frame[1518];
        int length = jmod_net_get_tx(frame, sizeof(frame), 0);
        if (length <= 0) return;
        uint16_t padded = length < 60 ? 60 : (uint16_t)length;
        uint8_t buffer[1518];
        memset(buffer, 0, padded);
        memcpy(buffer, frame, (size_t)length);
        if (remote_write((uint16_t)TX_PAGE << 8, buffer, padded) != 0) return;
        reg_write(NE_TPSR, TX_PAGE);
        reg_write(NE_TBCR0, (uint8_t)padded);
        reg_write(NE_TBCR1, (uint8_t)(padded >> 8));
        reg_write(NE_ISR, ISR_PTX | ISR_TXE);
        reg_write(NE_CR, 0x26);
        tx_busy = 1;
        tx_packets++;
    }
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0005U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    if (find_io_base() != 0) {
        jmod_log("ne2k-pci: no I/O BAR found");
        return 1;
    }
    if (reset_and_read_mac() != 0) {
        jmod_log("ne2k-pci: reset or PROM read failed");
        return 1;
    }
    start_device();
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_NETWORK;
    strncpy(reg.name, "eth1", sizeof(reg.name) - 1);
    memcpy(reg.mac, mac, 6);
    reg.mtu = 1500;
    if (jmod_register_interface(&reg) != 0) {
        reg_write(NE_IMR, 0);
        reg_write(NE_CR, 0x21);
        jmod_log("ne2k-pci: failed to register network interface");
        return 1;
    }
    jmod_net_set_link(1);
    jmod_ready();
    char message[160];
    snprintf(message, sizeof(message),
             "ne2k-pci ready mac=%02x:%02x:%02x:%02x:%02x:%02x io=%04x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], io_base);
    jmod_log(message);
    while (!jmod_should_stop()) {
        jmod_irq_wait(5);
        uint8_t isr = reg_read(NE_ISR);
        if (isr & ISR_OVW) recover_overflow();
        if (isr) reg_write(NE_ISR, (uint8_t)(isr & ~(ISR_PTX | ISR_TXE)));
        drain_rx();
        drain_tx();
    }
    reg_write(NE_IMR, 0);
    reg_write(NE_CR, 0x21);
    snprintf(message, sizeof(message), "ne2k-pci stopping rx=%llu tx=%llu",
             (unsigned long long)rx_packets, (unsigned long long)tx_packets);
    jmod_log(message);
    return 0;
}
