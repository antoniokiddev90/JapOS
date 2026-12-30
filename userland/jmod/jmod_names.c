#include <stddef.h>
#include <string.h>
#include <sys/jmod.h>

static const char *const type_names[] = {
    "invalid", "network", "disk", "filesystem", "display", "keyboard", "pci", "custom"
};
const char *jmod_type_name(uint32_t type) {
    return type <= JMOD_TYPE_CUSTOM ? type_names[type] : "invalid";
}
uint32_t jmod_type_from_name(const char *name) {
    for (uint32_t i = 1; i <= JMOD_TYPE_CUSTOM; i++) {
        if (strcmp(name, type_names[i]) == 0) return i;
    }
    return JMOD_TYPE_INVALID;
}
struct cap_name {
    const char *name;
    uint32_t bit;
};
static const struct cap_name cap_names[] = {
    { "pci-config", JMOD_CAP_PCI_CONFIG }, { "pci-scan", JMOD_CAP_PCI_SCAN },
    { "mmio", JMOD_CAP_MMIO }, { "portio", JMOD_CAP_PORTIO },
    { "dma", JMOD_CAP_DMA }, { "irq", JMOD_CAP_IRQ },
    { "net-raw", JMOD_CAP_NET_RAW }, { "blkdev", JMOD_CAP_BLKDEV },
    { "mount", JMOD_CAP_MOUNT }, { "display-present", JMOD_CAP_DISPLAY_PRESENT },
    { "input-inject", JMOD_CAP_INPUT_INJECT }, { "chardev", JMOD_CAP_CHARDEV }
};
uint32_t jmod_cap_from_name(const char *name) {
    for (size_t i = 0; i < sizeof(cap_names) / sizeof(cap_names[0]); i++) {
        if (strcmp(name, cap_names[i].name) == 0) return cap_names[i].bit;
    }
    return 0;
}
const char *jmod_cap_name(uint32_t cap_bit) {
    for (size_t i = 0; i < sizeof(cap_names) / sizeof(cap_names[0]); i++) {
        if (cap_names[i].bit == cap_bit) return cap_names[i].name;
    }
    return "unknown";
}
