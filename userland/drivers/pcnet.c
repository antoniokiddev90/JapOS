#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define PCNET_RDP 0x10
#define PCNET_RAP 0x12
#define PCNET_RESET 0x14
#define PCNET_BDP 0x16
#define CSR0_INIT 0x0001
#define CSR0_STRT 0x0002
#define CSR0_STOP 0x0004
#define CSR0_TDMD 0x0008
#define CSR0_INEA 0x0040
#define CSR0_IDON 0x0100
#define CSR0_INTR_MASK 0x7f00
#define DESC_OWN 0x8000
#define DESC_ERR 0x4000
#define DESC_STP 0x0200
#define DESC_ENP 0x0100
#define RING_SIZE 16
#define BUFFER_SIZE 1536

struct pcnet_desc {
    uint32_t addr;
    int16_t length;
    uint16_t status;
    uint32_t misc;
    uint32_t reserved;
};
struct pcnet_init {
    uint16_t mode;
    uint8_t rlen;
    uint8_t tlen;
    uint8_t padr[6];
    uint16_t reserved;
    uint8_t ladrf[8];
    uint32_t rdra;
    uint32_t tdra;
};

static uint32_t io_base;
static uint8_t mac[6];
static struct pcnet_desc *rx_descs;
static struct pcnet_desc *tx_descs;
static uint8_t *rx_buffers;
static uint64_t rx_buffers_phys;
static uint8_t *tx_buffers;
static uint64_t tx_buffers_phys;
static uint32_t rx_next;
static uint32_t tx_next;
static uint64_t rx_packets;
static uint64_t tx_packets;

static uint8_t io_read8(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 1, &value);
    return (uint8_t)value;
}
static uint16_t io_read16(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(io_base + offset, 2, &value);
    return (uint16_t)value;
}
static void io_write16(uint32_t offset, uint16_t value) {
    jmod_port_out(io_base + offset, 2, value);
}
static uint16_t csr_read(uint16_t reg) {
    io_write16(PCNET_RAP, reg);
    return io_read16(PCNET_RDP);
}
static void csr_write(uint16_t reg, uint16_t value) {
    io_write16(PCNET_RAP, reg);
    io_write16(PCNET_RDP, value);
}
static uint16_t bcr_read(uint16_t reg) {
    io_write16(PCNET_RAP, reg);
    return io_read16(PCNET_BDP);
}
static void bcr_write(uint16_t reg, uint16_t value) {
    io_write16(PCNET_RAP, reg);
    io_write16(PCNET_BDP, value);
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
static void barrier(void) {
    __asm__ volatile("mfence" ::: "memory");
}
static void drain_rx(void) {
    for (int budget = 0; budget < RING_SIZE; budget++) {
        struct pcnet_desc *desc = &rx_descs[rx_next];
        barrier();
        if (desc->status & DESC_OWN) break;
        uint16_t status = desc->status;
        uint32_t length = desc->misc & 0x0fffU;
        if (!(status & DESC_ERR) && (status & DESC_ENP) && length >= 14 + 4 &&
            length - 4 <= 1518) {
            uint8_t *frame = rx_buffers + (size_t)rx_next * BUFFER_SIZE;
            if (jmod_net_put_rx(frame, length - 4) >= 0) rx_packets++;
        }
        desc->length = (int16_t)-BUFFER_SIZE;
        desc->misc = 0;
        barrier();
        desc->status = DESC_OWN;
        rx_next = (rx_next + 1) % RING_SIZE;
    }
}
static void drain_tx(void) {
    for (;;) {
        struct pcnet_desc *desc = &tx_descs[tx_next];
        barrier();
        if (desc->status & DESC_OWN) return;
        uint8_t frame[1518];
        int length = jmod_net_get_tx(frame, sizeof(frame), 0);
        if (length <= 0) return;
        uint32_t padded = length < 60 ? 60U : (uint32_t)length;
        uint8_t *buffer = tx_buffers + (size_t)tx_next * BUFFER_SIZE;
        memset(buffer, 0, padded);
        memcpy(buffer, frame, (size_t)length);
        desc->addr = (uint32_t)(tx_buffers_phys + (uint64_t)tx_next * BUFFER_SIZE);
        desc->length = (int16_t)(-(int32_t)padded);
        desc->misc = 0;
        desc->reserved = 0;
        barrier();
        desc->status = DESC_OWN | DESC_STP | DESC_ENP;
        barrier();
        csr_write(0, CSR0_INEA | CSR0_TDMD);
        tx_next = (tx_next + 1) % RING_SIZE;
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
        jmod_log("pcnet: no I/O BAR found");
        return 1;
    }
    for (int i = 0; i < 6; i++) mac[i] = io_read8((uint32_t)i);
    io_read16(PCNET_RESET);
    usleep(1000);
    csr_write(0, CSR0_STOP);
    uint16_t chip_low = csr_read(88);
    uint16_t chip_high = csr_read(89);
    uint32_t chip_version = ((uint32_t)chip_high << 16) | chip_low;
    bcr_write(18, (uint16_t)(bcr_read(18) & ~0x0080U));
    csr_write(58, (uint16_t)((csr_read(58) & ~0x000fU) | 0x0002U));
    uint64_t rx_desc_phys = 0;
    uint64_t tx_desc_phys = 0;
    rx_descs = jmod_dma_alloc(RING_SIZE * sizeof(struct pcnet_desc), &rx_desc_phys);
    tx_descs = jmod_dma_alloc(RING_SIZE * sizeof(struct pcnet_desc), &tx_desc_phys);
    rx_buffers = jmod_dma_alloc(RING_SIZE * BUFFER_SIZE, &rx_buffers_phys);
    tx_buffers = jmod_dma_alloc(RING_SIZE * BUFFER_SIZE, &tx_buffers_phys);
    if (!rx_descs || !tx_descs || !rx_buffers || !tx_buffers) {
        jmod_log("pcnet: DMA allocation failed");
        return 1;
    }
    memset(rx_descs, 0, RING_SIZE * sizeof(struct pcnet_desc));
    memset(tx_descs, 0, RING_SIZE * sizeof(struct pcnet_desc));
    memset(rx_buffers, 0, RING_SIZE * BUFFER_SIZE);
    memset(tx_buffers, 0, RING_SIZE * BUFFER_SIZE);
    for (int i = 0; i < RING_SIZE; i++) {
        rx_descs[i].addr = (uint32_t)(rx_buffers_phys + (uint64_t)i * BUFFER_SIZE);
        rx_descs[i].length = (int16_t)-BUFFER_SIZE;
        rx_descs[i].status = DESC_OWN;
        tx_descs[i].addr = (uint32_t)(tx_buffers_phys + (uint64_t)i * BUFFER_SIZE);
        tx_descs[i].length = (int16_t)-BUFFER_SIZE;
        tx_descs[i].status = 0;
    }
    uint64_t init_phys = 0;
    struct pcnet_init *init = jmod_dma_alloc(sizeof(struct pcnet_init), &init_phys);
    if (!init) return 1;
    memset(init, 0, sizeof(*init));
    init->mode = 0x0000;
    init->rlen = 4U << 4;
    init->tlen = 4U << 4;
    memcpy(init->padr, mac, 6);
    memset(init->ladrf, 0xff, sizeof(init->ladrf));
    init->rdra = (uint32_t)rx_desc_phys;
    init->tdra = (uint32_t)tx_desc_phys;
    barrier();
    csr_write(1, (uint16_t)init_phys);
    csr_write(2, (uint16_t)(init_phys >> 16));
    csr_write(0, CSR0_INIT);
    int initialized = 0;
    for (int i = 0; i < 10000; i++) {
        if (csr_read(0) & CSR0_IDON) {
            initialized = 1;
            break;
        }
        usleep(100);
    }
    if (!initialized) {
        jmod_log("pcnet: initialization timed out");
        return 1;
    }
    csr_write(0, CSR0_IDON);
    csr_write(4, (uint16_t)(csr_read(4) | 0x0c00U));
    csr_write(0, CSR0_STRT | CSR0_INEA);
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_NETWORK;
    strncpy(reg.name, "eth1", sizeof(reg.name) - 1);
    memcpy(reg.mac, mac, 6);
    reg.mtu = 1500;
    if (jmod_register_interface(&reg) != 0) {
        csr_write(0, CSR0_STOP);
        jmod_log("pcnet: failed to register network interface");
        return 1;
    }
    jmod_net_set_link(1);
    jmod_ready();
    char message[192];
    snprintf(message, sizeof(message),
             "pcnet ready mac=%02x:%02x:%02x:%02x:%02x:%02x io=%04x chip=%08x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], io_base, chip_version);
    jmod_log(message);
    while (!jmod_should_stop()) {
        jmod_irq_wait(5);
        uint16_t status = csr_read(0);
        if (status & CSR0_INTR_MASK)
            csr_write(0, (uint16_t)((status & CSR0_INTR_MASK) | CSR0_INEA));
        drain_rx();
        drain_tx();
    }
    csr_write(0, CSR0_STOP);
    snprintf(message, sizeof(message), "pcnet stopping rx=%llu tx=%llu",
             (unsigned long long)rx_packets, (unsigned long long)tx_packets);
    jmod_log(message);
    return 0;
}
