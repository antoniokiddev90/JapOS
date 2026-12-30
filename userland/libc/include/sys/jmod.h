#ifndef SYS_JMOD_H
#define SYS_JMOD_H
#include <stdint.h>
#include <stddef.h>

#define JMOD_ABI_VERSION 1U
#define JMOD_MAGIC "JAPMOD1"
#define JMOD_NAME_MAX 32
#define JMOD_VERSION_MAX 16
#define JMOD_DESC_MAX 96
#define JMOD_MAX_DEPS 8
#define JMOD_MAX_PCI_IDS 8
#define JMOD_MAX_MODULES 64
#define JMOD_REQUEST_DATA_MAX 4096
#define JMOD_PATH_MAX 256

enum jmod_type {
    JMOD_TYPE_INVALID = 0,
    JMOD_TYPE_NETWORK = 1,
    JMOD_TYPE_DISK = 2,
    JMOD_TYPE_FILESYSTEM = 3,
    JMOD_TYPE_DISPLAY = 4,
    JMOD_TYPE_KEYBOARD = 5,
    JMOD_TYPE_PCI = 6,
    JMOD_TYPE_CUSTOM = 7
};

#define JMOD_CAP_PCI_CONFIG 0x00000001U
#define JMOD_CAP_PCI_SCAN 0x00000002U
#define JMOD_CAP_MMIO 0x00000004U
#define JMOD_CAP_PORTIO 0x00000008U
#define JMOD_CAP_DMA 0x00000010U
#define JMOD_CAP_IRQ 0x00000020U
#define JMOD_CAP_NET_RAW 0x00000040U
#define JMOD_CAP_BLKDEV 0x00000080U
#define JMOD_CAP_MOUNT 0x00000100U
#define JMOD_CAP_DISPLAY_PRESENT 0x00000200U
#define JMOD_CAP_INPUT_INJECT 0x00000400U
#define JMOD_CAP_CHARDEV 0x00000800U
#define JMOD_CAP_ALL 0x00000fffU

enum jmod_state {
    JMOD_STATE_LOADING = 1,
    JMOD_STATE_RUNNING = 2,
    JMOD_STATE_UNLOADING = 3
};

struct jmod_pci_id {
    uint16_t vendor;
    uint16_t device;
};

struct jmod_manifest {
    uint32_t abi_version;
    uint32_t type;
    uint32_t caps;
    uint32_t dep_count;
    uint32_t dep_any_count;
    uint32_t pci_id_count;
    uint32_t io_port_base;
    uint32_t io_port_count;
    char name[JMOD_NAME_MAX];
    char version[JMOD_VERSION_MAX];
    char description[JMOD_DESC_MAX];
    char depends[JMOD_MAX_DEPS][JMOD_NAME_MAX];
    char depends_any[JMOD_MAX_DEPS][JMOD_NAME_MAX];
    struct jmod_pci_id pci_ids[JMOD_MAX_PCI_IDS];
    uint8_t sha256[32];
};

struct jmod_load_result {
    uint32_t module_id;
    uint32_t reserved;
    uint64_t token;
};

struct jmod_info {
    uint32_t module_id;
    uint32_t type;
    uint32_t state;
    uint32_t caps;
    int32_t pid;
    uint32_t dep_count;
    uint32_t dep_any_count;
    uint32_t pci_vendor;
    uint32_t pci_device;
    uint32_t pci_bus;
    uint32_t pci_slot;
    uint32_t pci_func;
    uint32_t irq;
    uint32_t has_pci;
    uint32_t interface_ready;
    char name[JMOD_NAME_MAX];
    char version[JMOD_VERSION_MAX];
    char description[JMOD_DESC_MAX];
    char interface_name[JMOD_NAME_MAX];
    char depends[JMOD_MAX_DEPS][JMOD_NAME_MAX];
    char depends_any[JMOD_MAX_DEPS][JMOD_NAME_MAX];
};

struct jmod_pci_device {
    uint16_t vendor;
    uint16_t device;
    uint8_t bus;
    uint8_t slot;
    uint8_t func;
    uint8_t irq;
    uint32_t class_code;
    uint32_t bars[6];
    uint32_t bar_sizes[6];
};

struct jmod_dma_result {
    uint64_t user_addr;
    uint64_t phys_addr;
    uint64_t size;
};

struct jmod_register {
    uint32_t type;
    uint32_t flags;
    char name[JMOD_NAME_MAX];
    uint8_t mac[6];
    uint16_t mtu;
    uint64_t sectors;
    uint32_t sector_size;
    uint32_t width;
    uint32_t height;
    uint32_t refresh_hz;
    uint32_t reserved;
};

enum jmod_request_op {
    JMOD_REQ_DISK_READ = 1,
    JMOD_REQ_DISK_WRITE = 2,
    JMOD_REQ_FS_MOUNT = 3,
    JMOD_REQ_FS_LOOKUP = 4,
    JMOD_REQ_FS_READDIR = 5,
    JMOD_REQ_FS_READ = 6,
    JMOD_REQ_DISPLAY_PRESENT = 7,
    JMOD_REQ_CUSTOM_WRITE = 8
};

struct jmod_request {
    uint32_t id;
    uint32_t op;
    uint64_t arg0;
    uint64_t arg1;
    uint32_t length;
    int32_t result;
    char path[JMOD_PATH_MAX];
    uint8_t data[JMOD_REQUEST_DATA_MAX];
};

#define JMOD_SYS_LOAD 510
#define JMOD_SYS_ATTACH 511
#define JMOD_SYS_UNLOAD 512
#define JMOD_SYS_LIST 513
#define JMOD_SYS_INFO 514
#define JMOD_SYS_PCI_CONFIG 515
#define JMOD_SYS_PCI_SCAN 516
#define JMOD_SYS_MMIO_MAP 517
#define JMOD_SYS_PORT_IO 518
#define JMOD_SYS_DMA_ALLOC 519
#define JMOD_SYS_DMA_FREE 520
#define JMOD_SYS_IRQ_WAIT 521
#define JMOD_SYS_REGISTER 522
#define JMOD_SYS_NET_GET_TX 523
#define JMOD_SYS_NET_PUT_RX 524
#define JMOD_SYS_NET_LINK 525
#define JMOD_SYS_REQUEST_GET 526
#define JMOD_SYS_REQUEST_COMPLETE 527
#define JMOD_SYS_INPUT_INJECT 528
#define JMOD_SYS_CUSTOM_PUSH 529
#define JMOD_SYS_LOG 530
#define JMOD_SYS_READY 531


int jmod_driver_main(int argc, char **argv);
volatile int *jmod_stop_flag(void);
int jmod_should_stop(void);
void jmod_install_stop_handler(void);
int jmod_log(const char *message);
int jmod_ready(void);
int jmod_pci_config(int write, uint32_t offset, uint32_t size, uint32_t *value);
int jmod_pci_scan(struct jmod_pci_device *devices, int capacity);
void *jmod_mmio_map(uint32_t bar, uint64_t offset, size_t length);
int jmod_port_in(uint32_t port, uint32_t size, uint32_t *value);
int jmod_port_out(uint32_t port, uint32_t size, uint32_t value);
void *jmod_dma_alloc(size_t size, uint64_t *phys_addr);
int jmod_dma_free(void *addr);
int jmod_irq_wait(int timeout_ms);
int jmod_register_interface(const struct jmod_register *reg);
int jmod_net_get_tx(void *frame, size_t capacity, int timeout_ms);
int jmod_net_put_rx(const void *frame, size_t length);
int jmod_net_set_link(int link_up);
int jmod_request_get(struct jmod_request *request, int timeout_ms);
int jmod_request_complete(const struct jmod_request *request);
int jmod_input_inject(const void *bytes, size_t length);
int jmod_custom_push(const void *bytes, size_t length);
const char *jmod_type_name(uint32_t type);
uint32_t jmod_type_from_name(const char *name);
uint32_t jmod_cap_from_name(const char *name);
const char *jmod_cap_name(uint32_t cap_bit);

#endif
