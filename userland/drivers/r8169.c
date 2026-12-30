#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define RTL_IDR0 0x00
#define RTL_MAR0 0x08
#define RTL_DTCCR 0x10
#define RTL_TX_DESC_LOW 0x20
#define RTL_TX_DESC_HIGH 0x24
#define RTL_CHIP_CMD 0x37
#define RTL_TX_POLL 0x38
#define RTL_INTR_MASK 0x3c
#define RTL_INTR_STATUS 0x3e
#define RTL_TX_CONFIG 0x40
#define RTL_RX_CONFIG 0x44
#define RTL_CONFIG_9346 0x50
#define RTL_PHY_STATUS 0x6c
#define RTL_RX_MAX_SIZE 0xda
#define RTL_CPLUS_CMD 0xe0
#define RTL_RX_DESC_LOW 0xe4
#define RTL_RX_DESC_HIGH 0xe8
#define DESC_OWN 0x80000000U
#define DESC_EOR 0x40000000U
#define DESC_FS 0x20000000U
#define DESC_LS 0x10000000U
#define RING_SIZE 32
#define BUFFER_SIZE 2048

struct rtl_desc {
    uint32_t opts1;
    uint32_t opts2;
    uint64_t addr;
};

static volatile uint8_t *regs;
static uint8_t mac[6];
static struct rtl_desc *rx_descs;
static struct rtl_desc *tx_descs;
static uint8_t *rx_buffers;
static uint64_t rx_buffers_phys;
static uint8_t *tx_buffers;
static uint64_t tx_buffers_phys;
static uint8_t *tally;
static uint64_t tally_phys;
static uint32_t rx_next;
static uint32_t tx_next;
static uint64_t rx_packets;
static uint64_t tx_packets;
static int link_state;

static uint8_t reg_read8(uint32_t offset) {
    return *(volatile uint8_t *)(regs + offset);
}
static uint16_t reg_read16(uint32_t offset) {
    return *(volatile uint16_t *)(regs + offset);
}
static uint32_t reg_read32(uint32_t offset) {
    return *(volatile uint32_t *)(regs + offset);
}
static void reg_write8(uint32_t offset, uint8_t value) {
    *(volatile uint8_t *)(regs + offset) = value;
    __asm__ volatile("mfence" ::: "memory");
}
static void reg_write16(uint32_t offset, uint16_t value) {
    *(volatile uint16_t *)(regs + offset) = value;
    __asm__ volatile("mfence" ::: "memory");
}
static void reg_write32(uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(regs + offset) = value;
    __asm__ volatile("mfence" ::: "memory");
}
static int find_mmio_bar(void) {
    for (int bar = 0; bar < 6; bar++) {
        uint32_t value = 0;
        if (jmod_pci_config(0, 0x10U + (uint32_t)bar * 4U, 4, &value) != 0) continue;
        if (!(value & 1U) && (value & ~0x0fU)) {
            void *mapped = jmod_mmio_map((uint32_t)bar, 0, 0x1000);
            if (!mapped) mapped = jmod_mmio_map((uint32_t)bar, 0, 0x100);
            if (!mapped) continue;
            regs = (volatile uint8_t *)mapped;
            return 0;
        }
    }
    return -1;
}
static int current_link(void) {
    return (reg_read8(RTL_PHY_STATUS) & 0x02U) ? 1 : 0;
}
static void drain_rx(void) {
    for (int budget = 0; budget < RING_SIZE; budget++) {
        struct rtl_desc *desc = &rx_descs[rx_next];
        __asm__ volatile("" ::: "memory");
        uint32_t opts1 = desc->opts1;
        if (opts1 & DESC_OWN) break;
        uint32_t length = opts1 & 0x3fffU;
        int error = (opts1 & 0x00780000U) != 0;
        if (!error && (opts1 & DESC_LS) && length >= 14 + 4 && length - 4 <= 1518) {
            uint8_t *frame = rx_buffers + (size_t)rx_next * BUFFER_SIZE;
            if (jmod_net_put_rx(frame, length - 4) >= 0) rx_packets++;
        }
        desc->opts2 = 0;
        desc->addr = rx_buffers_phys + (uint64_t)rx_next * BUFFER_SIZE;
        __asm__ volatile("mfence" ::: "memory");
        desc->opts1 = DESC_OWN | (rx_next == RING_SIZE - 1 ? DESC_EOR : 0) | BUFFER_SIZE;
        rx_next = (rx_next + 1) % RING_SIZE;
    }
}
static void drain_tx(void) {
    for (;;) {
        struct rtl_desc *desc = &tx_descs[tx_next];
        __asm__ volatile("" ::: "memory");
        if (desc->opts1 & DESC_OWN) return;
        uint8_t frame[1518];
        int length = jmod_net_get_tx(frame, sizeof(frame), 0);
        if (length <= 0) return;
        uint32_t padded = length < 60 ? 60U : (uint32_t)length;
        uint8_t *buffer = tx_buffers + (size_t)tx_next * BUFFER_SIZE;
        memset(buffer, 0, padded);
        memcpy(buffer, frame, (size_t)length);
        desc->opts2 = 0;
        desc->addr = tx_buffers_phys + (uint64_t)tx_next * BUFFER_SIZE;
        __asm__ volatile("mfence" ::: "memory");
        desc->opts1 = DESC_OWN | DESC_FS | DESC_LS |
                      (tx_next == RING_SIZE - 1 ? DESC_EOR : 0) | padded;
        __asm__ volatile("mfence" ::: "memory");
        reg_write8(RTL_TX_POLL, 0x40);
        tx_next = (tx_next + 1) % RING_SIZE;
        tx_packets++;
    }
}
static void dump_tally(void) {
    if (!tally) return;
    memset(tally, 0, 64);
    reg_write32(RTL_DTCCR, (uint32_t)tally_phys | 1U);
    reg_write32(RTL_DTCCR + 4, (uint32_t)(tally_phys >> 32));
    for (int i = 0; i < 1000; i++) {
        if (!(reg_read32(RTL_DTCCR) & 1U)) break;
        usleep(100);
    }
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    if (find_mmio_bar() != 0) {
        jmod_log("r8169: no MMIO BAR found");
        return 1;
    }
    for (int i = 0; i < 6; i++) mac[i] = reg_read8(RTL_IDR0 + (uint32_t)i);
    reg_write16(RTL_INTR_MASK, 0);
    reg_write8(RTL_CHIP_CMD, 0x10);
    int reset_done = 0;
    for (int i = 0; i < 10000; i++) {
        usleep(100);
        if (!(reg_read8(RTL_CHIP_CMD) & 0x10U)) {
            reset_done = 1;
            break;
        }
    }
    if (!reset_done) {
        jmod_log("r8169: reset timed out");
        return 1;
    }
    if ((mac[0] & 1U) || (mac[0] == 0 && mac[1] == 0 && mac[2] == 0)) {
        for (int i = 0; i < 6; i++) mac[i] = reg_read8(RTL_IDR0 + (uint32_t)i);
    }
    if ((mac[0] & 1U) || (mac[0] == 0 && mac[1] == 0 && mac[2] == 0)) {
        jmod_log("r8169: no valid MAC address");
        return 1;
    }
    uint64_t rx_desc_phys = 0;
    uint64_t tx_desc_phys = 0;
    rx_descs = jmod_dma_alloc(RING_SIZE * sizeof(struct rtl_desc), &rx_desc_phys);
    tx_descs = jmod_dma_alloc(RING_SIZE * sizeof(struct rtl_desc), &tx_desc_phys);
    rx_buffers = jmod_dma_alloc(RING_SIZE * BUFFER_SIZE, &rx_buffers_phys);
    tx_buffers = jmod_dma_alloc(RING_SIZE * BUFFER_SIZE, &tx_buffers_phys);
    tally = jmod_dma_alloc(64, &tally_phys);
    if (!rx_descs || !tx_descs || !rx_buffers || !tx_buffers || !tally) {
        jmod_log("r8169: DMA allocation failed");
        return 1;
    }
    memset(rx_descs, 0, RING_SIZE * sizeof(struct rtl_desc));
    memset(tx_descs, 0, RING_SIZE * sizeof(struct rtl_desc));
    memset(rx_buffers, 0, RING_SIZE * BUFFER_SIZE);
    memset(tx_buffers, 0, RING_SIZE * BUFFER_SIZE);
    for (int i = 0; i < RING_SIZE; i++) {
        rx_descs[i].addr = rx_buffers_phys + (uint64_t)i * BUFFER_SIZE;
        rx_descs[i].opts1 = DESC_OWN | (i == RING_SIZE - 1 ? DESC_EOR : 0) | BUFFER_SIZE;
        tx_descs[i].addr = tx_buffers_phys + (uint64_t)i * BUFFER_SIZE;
        tx_descs[i].opts1 = i == RING_SIZE - 1 ? DESC_EOR : 0;
    }
    reg_write8(RTL_CONFIG_9346, 0xc0);
    for (int i = 0; i < 6; i++) reg_write8(RTL_IDR0 + (uint32_t)i, mac[i]);
    for (int i = 0; i < 8; i++) reg_write8(RTL_MAR0 + (uint32_t)i, 0xff);
    reg_write8(RTL_CONFIG_9346, 0x00);
    reg_write32(RTL_TX_DESC_LOW, (uint32_t)tx_desc_phys);
    reg_write32(RTL_TX_DESC_HIGH, (uint32_t)(tx_desc_phys >> 32));
    reg_write32(RTL_RX_DESC_LOW, (uint32_t)rx_desc_phys);
    reg_write32(RTL_RX_DESC_HIGH, (uint32_t)(rx_desc_phys >> 32));
    reg_write16(RTL_RX_MAX_SIZE, 1536);
    reg_write32(RTL_RX_CONFIG, 0x0000e70eU);
    reg_write32(RTL_TX_CONFIG, 0x03000700U);
    reg_write16(RTL_CPLUS_CMD, (uint16_t)(reg_read16(RTL_CPLUS_CMD) & ~0x00e8U));
    reg_write16(RTL_INTR_STATUS, 0xffff);
    reg_write8(RTL_CHIP_CMD, 0x0c);
    reg_write16(RTL_INTR_MASK, 0x007f);
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_NETWORK;
    strncpy(reg.name, "eth1", sizeof(reg.name) - 1);
    memcpy(reg.mac, mac, 6);
    reg.mtu = 1500;
    if (jmod_register_interface(&reg) != 0) {
        reg_write16(RTL_INTR_MASK, 0);
        reg_write8(RTL_CHIP_CMD, 0);
        jmod_log("r8169: failed to register network interface");
        return 1;
    }
    for (int i = 0; i < 200 && !current_link(); i++) usleep(10000);
    link_state = current_link();
    jmod_net_set_link(link_state);
    jmod_ready();
    char message[192];
    snprintf(message, sizeof(message),
             "r8169 ready mac=%02x:%02x:%02x:%02x:%02x:%02x phy=%02x link=%s",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
             reg_read8(RTL_PHY_STATUS), link_state ? "up" : "down");
    jmod_log(message);
    while (!jmod_should_stop()) {
        jmod_irq_wait(5);
        uint16_t status = reg_read16(RTL_INTR_STATUS);
        if (status) reg_write16(RTL_INTR_STATUS, status);
        drain_rx();
        drain_tx();
        int link = current_link();
        if (link != link_state) {
            link_state = link;
            jmod_net_set_link(link);
            snprintf(message, sizeof(message), "r8169 link %s", link ? "up" : "down");
            jmod_log(message);
        }
    }
    dump_tally();
    uint64_t tally_tx = 0;
    uint64_t tally_rx = 0;
    memcpy(&tally_tx, tally, 8);
    memcpy(&tally_rx, tally + 8, 8);
    reg_write16(RTL_INTR_MASK, 0);
    reg_write8(RTL_CHIP_CMD, 0);
    snprintf(message, sizeof(message),
             "r8169 stopping rx=%llu tx=%llu tally_rx=%llu tally_tx=%llu",
             (unsigned long long)rx_packets, (unsigned long long)tx_packets,
             (unsigned long long)tally_rx, (unsigned long long)tally_tx);
    jmod_log(message);
    return 0;
}
