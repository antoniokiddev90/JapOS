#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define IGB_CTRL 0x0000
#define IGB_STATUS 0x0008
#define IGB_EERD 0x0014
#define IGB_CTRL_EXT 0x0018
#define IGB_MDIC 0x0020
#define IGB_ICR 0x00c0
#define IGB_ITR 0x00c4
#define IGB_ICS 0x00c8
#define IGB_IMS 0x00d0
#define IGB_IMC 0x00d8
#define IGB_RCTL 0x0100
#define IGB_TCTL 0x0400
#define IGB_TIPG 0x0410
#define IGB_GPIE 0x1514
#define IGB_EICS 0x1520
#define IGB_EIMS 0x1524
#define IGB_EIMC 0x1528
#define IGB_EIAM 0x1530
#define IGB_EICR 0x1580
#define IGB_IVAR0 0x1700
#define IGB_MTA 0x5200
#define IGB_RAL0 0x5400
#define IGB_RAH0 0x5404
#define IGB_MRQC 0x5818
#define IGB_RDBAL0 0xc000
#define IGB_SRRCTL0 0xc00c
#define IGB_RDH0 0xc010
#define IGB_RDT0 0xc018
#define IGB_RXDCTL0 0xc028
#define IGB_TDBAL0 0xe000
#define IGB_TDH0 0xe010
#define IGB_TDT0 0xe018
#define IGB_TXDCTL0 0xe028
#define CTRL_SLU 0x00000040U
#define CTRL_ASDE 0x00000020U
#define CTRL_LRST 0x00000008U
#define CTRL_RST 0x04000000U
#define CTRL_PHY_RST 0x80000000U
#define CTRL_EXT_DRV_LOAD 0x10000000U
#define RCTL_EN 0x00000002U
#define RCTL_SBP 0x00000004U
#define RCTL_MPE 0x00000010U
#define RCTL_BAM 0x00008000U
#define RCTL_SECRC 0x04000000U
#define TCTL_EN 0x00000002U
#define TCTL_PSP 0x00000008U
#define IMS_LSC 0x00000004U
#define IMS_RXO 0x00000040U
#define IMS_RXT0 0x00000080U
#define IMS_TXDW 0x00000001U
#define EIMS_OTHER 0x80000000U
#define RXDCTL_ENABLE 0x02000000U
#define TXDCTL_ENABLE 0x02000000U
#define RING_SIZE 64
#define BUFFER_SIZE 2048

struct rx_desc {
    uint64_t address;
    uint64_t header_address;
} __attribute__((packed));
struct tx_desc {
    uint64_t address;
    uint16_t length;
    uint8_t cso;
    uint8_t command;
    uint8_t status;
    uint8_t css;
    uint16_t special;
} __attribute__((packed));

static volatile uint8_t *regs;
static uint8_t mac[6];
static struct rx_desc *rx_descs;
static struct tx_desc *tx_descs;
static uint8_t *rx_buffers;
static uint64_t rx_buffers_phys;
static uint8_t *tx_buffers;
static uint64_t tx_buffers_phys;
static uint32_t rx_next;
static uint32_t tx_next;
static uint64_t rx_packets;
static uint64_t tx_packets;
static int link_state;

static uint32_t reg_read(uint32_t offset) {
    return *(volatile uint32_t *)(regs + offset);
}
static void reg_write(uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(regs + offset) = value;
    __asm__ volatile("mfence" ::: "memory");
}
static int find_mmio_bar(void) {
    for (int bar = 0; bar < 6; bar++) {
        uint32_t value = 0;
        if (jmod_pci_config(0, 0x10U + (uint32_t)bar * 4U, 4, &value) != 0) continue;
        if (!(value & 1U) && (value & ~0x0fU)) {
            void *mapped = jmod_mmio_map((uint32_t)bar, 0, 0x20000);
            if (!mapped) mapped = jmod_mmio_map((uint32_t)bar, 0, 0x10000);
            if (!mapped) return -1;
            regs = (volatile uint8_t *)mapped;
            return 0;
        }
    }
    return -1;
}
static uint16_t eeprom_read(uint8_t address) {
    reg_write(IGB_EERD, 1U | ((uint32_t)address << 8));
    for (int i = 0; i < 100000; i++) {
        uint32_t value = reg_read(IGB_EERD);
        if (value & 0x02U) return (uint16_t)(value >> 16);
        usleep(10);
    }
    return 0;
}
static int read_mac(void) {
    uint32_t low = reg_read(IGB_RAL0);
    uint32_t high = reg_read(IGB_RAH0);
    mac[0] = (uint8_t)low;
    mac[1] = (uint8_t)(low >> 8);
    mac[2] = (uint8_t)(low >> 16);
    mac[3] = (uint8_t)(low >> 24);
    mac[4] = (uint8_t)high;
    mac[5] = (uint8_t)(high >> 8);
    int empty = 1;
    for (int i = 0; i < 6; i++)
        if (mac[i] != 0 && mac[i] != 0xff) empty = 0;
    if (empty) {
        for (int i = 0; i < 3; i++) {
            uint16_t word = eeprom_read((uint8_t)i);
            mac[i * 2] = (uint8_t)word;
            mac[i * 2 + 1] = (uint8_t)(word >> 8);
        }
    }
    if ((mac[0] & 1U) || (mac[0] == 0 && mac[1] == 0 && mac[2] == 0)) return -1;
    uint32_t mac_low = (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) |
                       ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24);
    uint32_t mac_high = (uint32_t)mac[4] | ((uint32_t)mac[5] << 8) | 0x80000000U;
    reg_write(IGB_RAL0, mac_low);
    reg_write(IGB_RAH0, mac_high);
    return 0;
}

static uint16_t mdic_read(uint32_t phy, uint32_t reg) {
    reg_write(IGB_MDIC, (2U << 26) | (phy << 21) | (reg << 16));
    for (int i = 0; i < 100000; i++) {
        uint32_t value = reg_read(IGB_MDIC);
        if (value & 0x10000000U) return (uint16_t)value;
        usleep(10);
    }
    return 0xffff;
}
static void mdic_write(uint32_t phy, uint32_t reg, uint16_t value) {
    reg_write(IGB_MDIC, (1U << 26) | (phy << 21) | (reg << 16) | value);
    for (int i = 0; i < 100000; i++) {
        if (reg_read(IGB_MDIC) & 0x10000000U) return;
        usleep(10);
    }
}
static int current_link(void) {
    if (reg_read(IGB_STATUS) & 0x02U) return 1;
    return (mdic_read(1, 1) & 0x0004U) ? 1 : 0;
}
static void drain_rx(void) {
    for (int budget = 0; budget < RING_SIZE; budget++) {
        struct rx_desc *desc = &rx_descs[rx_next];
        __asm__ volatile("" ::: "memory");
        uint32_t status_error = (uint32_t)desc->header_address;
        if (!(status_error & 0x01U)) break;
        uint16_t length = (uint16_t)(desc->header_address >> 32);
        int error = (status_error & 0xff000000U) != 0;
        uint8_t *buffer = rx_buffers + (size_t)rx_next * BUFFER_SIZE;
        if (!error && (status_error & 0x02U) && length >= 14 && length <= 1518) {
            if (jmod_net_put_rx(buffer, length) >= 0) rx_packets++;
        }
        desc->address = rx_buffers_phys + (uint64_t)rx_next * BUFFER_SIZE;
        desc->header_address = 0;
        __asm__ volatile("mfence" ::: "memory");
        reg_write(IGB_RDT0, rx_next);
        rx_next = (rx_next + 1) % RING_SIZE;
    }
}
static void drain_tx(void) {
    for (;;) {
        struct tx_desc *desc = &tx_descs[tx_next];
        __asm__ volatile("" ::: "memory");
        if (desc->command != 0 && !(desc->status & 0x01U)) return;
        uint8_t frame[1518];
        int length = jmod_net_get_tx(frame, sizeof(frame), 0);
        if (length <= 0) return;
        uint32_t padded = length < 60 ? 60U : (uint32_t)length;
        uint8_t *buffer = tx_buffers + (size_t)tx_next * BUFFER_SIZE;
        memset(buffer, 0, padded);
        memcpy(buffer, frame, (size_t)length);
        desc->address = tx_buffers_phys + (uint64_t)tx_next * BUFFER_SIZE;
        desc->length = (uint16_t)padded;
        desc->cso = 0;
        desc->css = 0;
        desc->special = 0;
        desc->status = 0;
        __asm__ volatile("mfence" ::: "memory");
        desc->command = 0x01U | 0x02U | 0x08U;
        tx_next = (tx_next + 1) % RING_SIZE;
        __asm__ volatile("mfence" ::: "memory");
        reg_write(IGB_TDT0, tx_next);
        tx_packets++;
    }
}
static void mask_interrupts(void) {
    reg_write(IGB_EIMC, 0xffffffffU);
    reg_write(IGB_IMC, 0xffffffffU);
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0006U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    if (find_mmio_bar() != 0) {
        jmod_log("igb: no MMIO BAR found");
        return 1;
    }
    mask_interrupts();
    reg_write(IGB_RCTL, 0);
    reg_write(IGB_TCTL, TCTL_PSP);
    reg_write(IGB_CTRL, reg_read(IGB_CTRL) | CTRL_RST);
    int reset_done = 0;
    for (int i = 0; i < 10000; i++) {
        usleep(100);
        if (!(reg_read(IGB_CTRL) & CTRL_RST)) {
            reset_done = 1;
            break;
        }
    }
    if (!reset_done) {
        jmod_log("igb: reset timed out");
        return 1;
    }
    mask_interrupts();
    reg_read(IGB_ICR);
    reg_read(IGB_EICR);
    for (int i = 0; i < 128; i++) reg_write(IGB_MTA + (uint32_t)i * 4U, 0);
    if (read_mac() != 0) {
        jmod_log("igb: no valid MAC address");
        return 1;
    }
    uint64_t rx_desc_phys = 0;
    uint64_t tx_desc_phys = 0;
    rx_descs = jmod_dma_alloc(RING_SIZE * sizeof(struct rx_desc), &rx_desc_phys);
    tx_descs = jmod_dma_alloc(RING_SIZE * sizeof(struct tx_desc), &tx_desc_phys);
    rx_buffers = jmod_dma_alloc(RING_SIZE * BUFFER_SIZE, &rx_buffers_phys);
    tx_buffers = jmod_dma_alloc(RING_SIZE * BUFFER_SIZE, &tx_buffers_phys);
    if (!rx_descs || !tx_descs || !rx_buffers || !tx_buffers) {
        jmod_log("igb: DMA allocation failed");
        return 1;
    }
    memset(rx_descs, 0, RING_SIZE * sizeof(struct rx_desc));
    memset(tx_descs, 0, RING_SIZE * sizeof(struct tx_desc));
    memset(rx_buffers, 0, RING_SIZE * BUFFER_SIZE);
    memset(tx_buffers, 0, RING_SIZE * BUFFER_SIZE);
    for (int i = 0; i < RING_SIZE; i++) {
        rx_descs[i].address = rx_buffers_phys + (uint64_t)i * BUFFER_SIZE;
        tx_descs[i].address = tx_buffers_phys + (uint64_t)i * BUFFER_SIZE;
        tx_descs[i].status = 0x01U;
    }
    reg_write(IGB_MRQC, 0);
    reg_write(IGB_RDBAL0, (uint32_t)rx_desc_phys);
    reg_write(IGB_RDBAL0 + 4, (uint32_t)(rx_desc_phys >> 32));
    reg_write(IGB_RDBAL0 + 8, RING_SIZE * 16U);
    reg_write(IGB_SRRCTL0, 2U | (1U << 25));
    reg_write(IGB_RDH0, 0);
    reg_write(IGB_RDT0, RING_SIZE - 1U);
    reg_write(IGB_RXDCTL0, RXDCTL_ENABLE | 0x00010000U);
    reg_write(IGB_TDBAL0, (uint32_t)tx_desc_phys);
    reg_write(IGB_TDBAL0 + 4, (uint32_t)(tx_desc_phys >> 32));
    reg_write(IGB_TDBAL0 + 8, RING_SIZE * 16U);
    reg_write(IGB_TDH0, 0);
    reg_write(IGB_TDT0, 0);
    reg_write(IGB_TXDCTL0, TXDCTL_ENABLE | 0x00010000U);
    reg_write(IGB_TIPG, 0x0060200aU);
    uint32_t ctrl = reg_read(IGB_CTRL);
    ctrl &= ~(CTRL_PHY_RST | CTRL_LRST);
    ctrl |= CTRL_SLU | CTRL_ASDE;
    reg_write(IGB_CTRL, ctrl);
    reg_write(IGB_CTRL_EXT, reg_read(IGB_CTRL_EXT) | CTRL_EXT_DRV_LOAD);
    reg_write(IGB_RCTL, RCTL_EN | RCTL_SBP | RCTL_MPE | RCTL_BAM | RCTL_SECRC);
    reg_write(IGB_TCTL, TCTL_EN | TCTL_PSP | (16U << 4) | (64U << 12));
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_NETWORK;
    strncpy(reg.name, "eth1", sizeof(reg.name) - 1);
    memcpy(reg.mac, mac, 6);
    reg.mtu = 1500;
    if (jmod_register_interface(&reg) != 0) {
        mask_interrupts();
        reg_write(IGB_RCTL, 0);
        reg_write(IGB_TCTL, TCTL_PSP);
        jmod_log("igb: failed to register network interface");
        return 1;
    }
    mdic_write(1, 0, 0x1200);
    for (int i = 0; i < 200 && !current_link(); i++) usleep(10000);
    link_state = current_link();
    jmod_net_set_link(link_state);
    reg_write(IGB_IVAR0, 0x00008080U);
    reg_write(IGB_GPIE, 0x80000010U);
    reg_write(IGB_EIAM, 0x00000001U | EIMS_OTHER);
    reg_read(IGB_ICR);
    reg_read(IGB_EICR);
    reg_write(IGB_IMS, IMS_TXDW | IMS_LSC | IMS_RXO | IMS_RXT0);
    reg_write(IGB_EIMS, 0x00000001U | EIMS_OTHER);
    jmod_ready();
    char message[192];
    snprintf(message, sizeof(message),
             "igb ready mac=%02x:%02x:%02x:%02x:%02x:%02x status=%08x link=%s",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
             reg_read(IGB_STATUS), link_state ? "up" : "down");
    jmod_log(message);
    while (!jmod_should_stop()) {
        jmod_irq_wait(5);
        reg_read(IGB_EICR);
        reg_read(IGB_ICR);
        drain_rx();
        drain_tx();
        int link = current_link();
        if (link != link_state) {
            link_state = link;
            jmod_net_set_link(link);
            snprintf(message, sizeof(message), "igb link %s", link ? "up" : "down");
            jmod_log(message);
        }
    }
    mask_interrupts();
    reg_write(IGB_RCTL, 0);
    reg_write(IGB_TCTL, TCTL_PSP);
    reg_write(IGB_RXDCTL0, 0);
    reg_write(IGB_TXDCTL0, 0);
    reg_write(IGB_CTRL_EXT, reg_read(IGB_CTRL_EXT) & ~CTRL_EXT_DRV_LOAD);
    snprintf(message, sizeof(message), "igb stopping rx=%llu tx=%llu",
             (unsigned long long)rx_packets, (unsigned long long)tx_packets);
    jmod_log(message);
    return 0;
}
