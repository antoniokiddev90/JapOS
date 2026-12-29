#include "kernel.h"
#include "net.h"

#define E1000_CTRL 0x0000
#define E1000_STATUS 0x0008
#define E1000_EERD 0x0014
#define E1000_ICR 0x00c0
#define E1000_ITR 0x00c4
#define E1000_ICS 0x00c8
#define E1000_IMS 0x00d0
#define E1000_IMC 0x00d8
#define E1000_RCTL 0x0100
#define E1000_TCTL 0x0400
#define E1000_TIPG 0x0410
#define E1000_RDBAL 0x2800
#define E1000_RDBAH 0x2804
#define E1000_RDLEN 0x2808
#define E1000_RDH 0x2810
#define E1000_RDT 0x2818
#define E1000_RDTR 0x2820
#define E1000_RXDCTL 0x2828
#define E1000_RADV 0x282c
#define E1000_TDBAL 0x3800
#define E1000_TDBAH 0x3804
#define E1000_TDLEN 0x3808
#define E1000_TDH 0x3810
#define E1000_TDT 0x3818
#define E1000_TIDV 0x3820
#define E1000_TXDCTL 0x3828
#define E1000_TADV 0x382c
#define E1000_MTA 0x5200
#define E1000_RAL0 0x5400
#define E1000_RAH0 0x5404
#define E1000_CTRL_SLU 0x00000040U
#define E1000_CTRL_ASDE 0x00000020U
#define E1000_CTRL_RST 0x04000000U
#define E1000_CTRL_PHY_RST 0x80000000U
#define E1000_RCTL_EN 0x00000002U
#define E1000_RCTL_SBP 0x00000004U
#define E1000_RCTL_UPE 0x00000008U
#define E1000_RCTL_MPE 0x00000010U
#define E1000_RCTL_BAM 0x00008000U
#define E1000_RCTL_SECRC 0x04000000U
#define E1000_TCTL_EN 0x00000002U
#define E1000_TCTL_PSP 0x00000008U
#define E1000_IMS_TXDW 0x00000001U
#define E1000_IMS_LSC 0x00000004U
#define E1000_IMS_RXDMT0 0x00000010U
#define E1000_IMS_RXO 0x00000040U
#define E1000_IMS_RXT0 0x00000080U
#define E1000_RX_DESC_COUNT 64
#define E1000_TX_DESC_COUNT 64
#define E1000_BUFFER_SIZE 2048
#define E1000_MAX_FRAME 1518

struct e1000_rx_desc {
    uint64_t address;
    uint16_t length;
    uint16_t checksum;
    uint8_t status;
    uint8_t errors;
    uint16_t special;
} __attribute__((packed));
struct e1000_tx_desc {
    uint64_t address;
    uint16_t length;
    uint8_t cso;
    uint8_t command;
    uint8_t status;
    uint8_t css;
    uint16_t special;
} __attribute__((packed));
struct e1000_device {
    volatile uint8_t *regs;
    uint8_t irq;
    uint16_t device_id;
    uint8_t mac[6];
    struct e1000_rx_desc *rx_descs;
    struct e1000_tx_desc *tx_descs;
    uint8_t *rx_buffers;
    uint8_t *tx_buffers;
    uint32_t rx_next;
    uint32_t tx_next;
    uint32_t tx_clean;
    int present;
};
static struct e1000_device e1000;

static uint32_t e1000_read(uint32_t offset) {
    return *(volatile uint32_t *)(e1000.regs + offset);
}
static void e1000_write(uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(e1000.regs + offset) = value;
    __asm__ volatile("mfence" ::: "memory");
}
static void e1000_delay(void) {
    for (volatile int i = 0; i < 100000; i++) {
    }
}
static int e1000_supported(uint16_t device) {
    return device == 0x100e || device == 0x100f || device == 0x1010 ||
           device == 0x1019 || device == 0x1026 || device == 0x107c ||
           device == 0x10d3 || device == 0x150c;
}
static uint16_t e1000_eeprom_read(uint8_t address) {
    e1000_write(E1000_EERD, 1U | ((uint32_t)address << 8));
    for (int i = 0; i < 100000; i++) {
        uint32_t value = e1000_read(E1000_EERD);
        if (value & 0x10U) return (uint16_t)(value >> 16);
    }
    return 0;
}
static void e1000_read_mac(void) {
    uint32_t low = e1000_read(E1000_RAL0);
    uint32_t high = e1000_read(E1000_RAH0);
    e1000.mac[0] = (uint8_t)low;
    e1000.mac[1] = (uint8_t)(low >> 8);
    e1000.mac[2] = (uint8_t)(low >> 16);
    e1000.mac[3] = (uint8_t)(low >> 24);
    e1000.mac[4] = (uint8_t)high;
    e1000.mac[5] = (uint8_t)(high >> 8);
    int empty = 1;
    for (int i = 0; i < 6; i++) {
        if (e1000.mac[i] != 0 && e1000.mac[i] != 0xff) empty = 0;
    }
    if (empty) {
        for (int i = 0; i < 3; i++) {
            uint16_t word = e1000_eeprom_read((uint8_t)i);
            e1000.mac[i * 2] = (uint8_t)word;
            e1000.mac[i * 2 + 1] = (uint8_t)(word >> 8);
        }
    }
    if ((e1000.mac[0] & 1) || (e1000.mac[0] == 0 && e1000.mac[1] == 0 && e1000.mac[2] == 0)) {
        e1000.mac[0] = 0x52;
        e1000.mac[1] = 0x54;
        e1000.mac[2] = 0x00;
        e1000.mac[3] = 0x12;
        e1000.mac[4] = 0x34;
        e1000.mac[5] = 0x56;
    }
    uint32_t mac_low = (uint32_t)e1000.mac[0] | ((uint32_t)e1000.mac[1] << 8) |
                       ((uint32_t)e1000.mac[2] << 16) | ((uint32_t)e1000.mac[3] << 24);
    uint32_t mac_high = (uint32_t)e1000.mac[4] | ((uint32_t)e1000.mac[5] << 8) | 0x80000000U;
    e1000_write(E1000_RAL0, mac_low);
    e1000_write(E1000_RAH0, mac_high);
}
static void e1000_update_link(void) {
    uint32_t status = e1000_read(E1000_STATUS);
    int link_up = (status & 0x02U) != 0;
    net_device_set_link(link_up);
}
static int e1000_transmit(const uint8_t *frame, size_t len) {
    if (!e1000.present) return -ENODEV;
    if (len < 14 || len > E1000_MAX_FRAME) return -EMSGSIZE;
    uint32_t index = e1000.tx_next;
    struct e1000_tx_desc *desc = &e1000.tx_descs[index];
    if (desc->command != 0 && !(desc->status & 0x01U)) return -EAGAIN;
    uint8_t *buffer = e1000.tx_buffers + (size_t)index * E1000_BUFFER_SIZE;
    size_t frame_len = len < 60 ? 60 : len;
    memset(buffer, 0, frame_len);
    memcpy(buffer, frame, len);
    desc->address = (uint64_t)buffer;
    desc->length = (uint16_t)frame_len;
    desc->cso = 0;
    desc->css = 0;
    desc->special = 0;
    desc->status = 0;
    __asm__ volatile("mfence" ::: "memory");
    desc->command = 0x01U | 0x02U | 0x08U;
    e1000.tx_next = (index + 1) % E1000_TX_DESC_COUNT;
    __asm__ volatile("mfence" ::: "memory");
    e1000_write(E1000_TDT, e1000.tx_next);
    return 0;
}
int e1000_poll_rx(void) {
    if (!e1000.present) return 0;
    int received = 0;
    for (int budget = 0; budget < E1000_RX_DESC_COUNT; budget++) {
        uint32_t index = e1000.rx_next;
        struct e1000_rx_desc *desc = &e1000.rx_descs[index];
        if (!(desc->status & 0x01U)) break;
        uint16_t length = desc->length;
        uint8_t status = desc->status;
        uint8_t errors = desc->errors;
        uint8_t *buffer = e1000.rx_buffers + (size_t)index * E1000_BUFFER_SIZE;
        if ((status & 0x02U) && errors == 0 && length >= 14 && length <= E1000_MAX_FRAME) {
            net_input_frame(buffer, length);
            received++;
        }
        desc->status = 0;
        desc->errors = 0;
        desc->length = 0;
        e1000.rx_next = (index + 1) % E1000_RX_DESC_COUNT;
        __asm__ volatile("mfence" ::: "memory");
        e1000_write(E1000_RDT, index);
    }
    return received;
}
void e1000_irq(void) {
    if (!e1000.present) return;
    uint32_t cause = e1000_read(E1000_ICR);
    if (cause & E1000_IMS_LSC) {
        e1000_update_link();
        kprintf("e1000: link %s\n", (e1000_read(E1000_STATUS) & 0x02U) ? "up" : "down");
    }
    if (cause) net_device_irq();
}
void e1000_init(void) {
    memset(&e1000, 0, sizeof(e1000));
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            uint32_t id = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 0);
            uint16_t vendor = (uint16_t)id;
            uint16_t device = (uint16_t)(id >> 16);
            if (vendor != 0x8086 || !e1000_supported(device)) continue;
            uint32_t bar0 = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 0x10);
            if ((bar0 & 1U) || !(bar0 & ~0x0fU)) continue;
            uint32_t command = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 4);
            pci_write32((uint8_t)bus, (uint8_t)slot, 0, 4, (command | 0x06U) & ~0x400U);
            uint32_t interrupt = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 0x3c);
            e1000.regs = (volatile uint8_t *)(uint64_t)(bar0 & ~0x0fU);
            e1000.irq = (uint8_t)interrupt;
            e1000.device_id = device;
            e1000_write(E1000_IMC, 0xffffffffU);
            uint32_t ctrl = e1000_read(E1000_CTRL);
            e1000_write(E1000_CTRL, ctrl | E1000_CTRL_RST);
            e1000_delay();
            e1000_write(E1000_IMC, 0xffffffffU);
            e1000_read(E1000_ICR);
            for (int i = 0; i < 128; i++) e1000_write(E1000_MTA + (uint32_t)i * 4U, 0);
            e1000_read_mac();
            uint64_t rx_desc_page = pmm_alloc_page();
            uint64_t tx_desc_page = pmm_alloc_page();
            uint64_t rx_buffer_pages = pmm_alloc_contiguous(32);
            uint64_t tx_buffer_pages = pmm_alloc_contiguous(32);
            if (!rx_desc_page || !tx_desc_page || !rx_buffer_pages || !tx_buffer_pages) {
                kprintf("e1000: cannot allocate DMA buffers\n");
                return;
            }
            e1000.rx_descs = (struct e1000_rx_desc *)rx_desc_page;
            e1000.tx_descs = (struct e1000_tx_desc *)tx_desc_page;
            e1000.rx_buffers = (uint8_t *)rx_buffer_pages;
            e1000.tx_buffers = (uint8_t *)tx_buffer_pages;
            memset(e1000.rx_descs, 0, PAGE_SIZE);
            memset(e1000.tx_descs, 0, PAGE_SIZE);
            for (int i = 0; i < E1000_RX_DESC_COUNT; i++) {
                e1000.rx_descs[i].address =
                    (uint64_t)(e1000.rx_buffers + (size_t)i * E1000_BUFFER_SIZE);
                e1000.rx_descs[i].status = 0;
            }
            for (int i = 0; i < E1000_TX_DESC_COUNT; i++) {
                e1000.tx_descs[i].address =
                    (uint64_t)(e1000.tx_buffers + (size_t)i * E1000_BUFFER_SIZE);
                e1000.tx_descs[i].status = 0x01U;
                e1000.tx_descs[i].command = 0;
            }
            e1000.rx_next = 0;
            e1000.tx_next = 0;
            e1000.tx_clean = 0;
            e1000_write(E1000_RDBAL, (uint32_t)rx_desc_page);
            e1000_write(E1000_RDBAH, (uint32_t)(rx_desc_page >> 32));
            e1000_write(E1000_RDLEN, E1000_RX_DESC_COUNT * 16U);
            e1000_write(E1000_RDH, 0);
            e1000_write(E1000_RDT, E1000_RX_DESC_COUNT - 1U);
            e1000_write(E1000_RDTR, 0);
            e1000_write(E1000_RADV, 0);
            e1000_write(E1000_RXDCTL, 0x01010000U);
            e1000_write(E1000_TDBAL, (uint32_t)tx_desc_page);
            e1000_write(E1000_TDBAH, (uint32_t)(tx_desc_page >> 32));
            e1000_write(E1000_TDLEN, E1000_TX_DESC_COUNT * 16U);
            e1000_write(E1000_TDH, 0);
            e1000_write(E1000_TDT, 0);
            e1000_write(E1000_TIDV, 0);
            e1000_write(E1000_TADV, 0);
            e1000_write(E1000_TXDCTL, 0x01010000U);
            e1000_write(E1000_TIPG, 0x0060200aU);
            ctrl = e1000_read(E1000_CTRL);
            ctrl &= ~(E1000_CTRL_PHY_RST | 0x08U);
            ctrl |= E1000_CTRL_SLU | E1000_CTRL_ASDE;
            e1000_write(E1000_CTRL, ctrl);
            e1000_write(E1000_RCTL, E1000_RCTL_EN | E1000_RCTL_SBP | E1000_RCTL_BAM |
                                        E1000_RCTL_SECRC);
            e1000_write(E1000_TCTL, E1000_TCTL_EN | E1000_TCTL_PSP | (16U << 4) |
                                        (64U << 12));
            e1000.present = 1;
            net_device_register(e1000.mac, e1000_transmit);
            e1000_update_link();
            e1000_write(E1000_ITR, 0);
            e1000_write(E1000_IMS, E1000_IMS_TXDW | E1000_IMS_LSC | E1000_IMS_RXDMT0 |
                                       E1000_IMS_RXO | E1000_IMS_RXT0);
            if (e1000.irq < 16) pic_unmask(e1000.irq);
            kprintf("e1000: Intel %04x at %02x:%02x bar=%p irq=%u mac=%02x:%02x:%02x:%02x:%02x:%02x link=%s\n",
                    device, bus, slot, (void *)(uint64_t)(bar0 & ~0x0fU), e1000.irq,
                    e1000.mac[0], e1000.mac[1], e1000.mac[2], e1000.mac[3],
                    e1000.mac[4], e1000.mac[5],
                    (e1000_read(E1000_STATUS) & 0x02U) ? "up" : "down");
            return;
        }
    }
    kprintf("e1000: no supported Intel network adapter found\n");
}
