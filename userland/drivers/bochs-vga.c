#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define MODE_WIDTH 1024U
#define MODE_HEIGHT 768U
#define DISPI_INDEX_PORT 0x01ceU
#define DISPI_DATA_PORT 0x01cfU
#define DISPI_MMIO_OFFSET 0x500U
#define DISPI_REG_ID 0U
#define DISPI_REG_XRES 1U
#define DISPI_REG_YRES 2U
#define DISPI_REG_BPP 3U
#define DISPI_REG_ENABLE 4U
#define DISPI_REG_BANK 5U
#define DISPI_REG_VIRT_WIDTH 6U
#define DISPI_REG_VIRT_HEIGHT 7U
#define DISPI_REG_X_OFFSET 8U
#define DISPI_REG_Y_OFFSET 9U
#define DISPI_ENABLED 0x01U
#define DISPI_LFB_ENABLED 0x40U
#define DISPI_NOCLEAR 0x80U

static volatile uint8_t *lfb;
static volatile uint8_t *mmio_regs;
static uint32_t pitch;
static uint16_t saved_xres;
static uint16_t saved_yres;
static uint16_t saved_bpp;
static uint16_t saved_enable;
static uint16_t saved_bank;
static uint16_t saved_virt_width;
static uint16_t saved_virt_height;
static uint16_t saved_x_offset;
static uint16_t saved_y_offset;
static int mode_saved;
static uint64_t present_count;
static uint64_t present_pixels;

static uint16_t dispi_read(uint32_t reg) {
    if (mmio_regs) return *(volatile uint16_t *)(mmio_regs + DISPI_MMIO_OFFSET + reg * 2U);
    uint32_t value = 0;
    jmod_port_out(DISPI_INDEX_PORT, 2, reg);
    jmod_port_in(DISPI_DATA_PORT, 2, &value);
    return (uint16_t)value;
}

static void dispi_write(uint32_t reg, uint16_t value) {
    if (mmio_regs) {
        *(volatile uint16_t *)(mmio_regs + DISPI_MMIO_OFFSET + reg * 2U) = value;
        return;
    }
    jmod_port_out(DISPI_INDEX_PORT, 2, reg);
    jmod_port_out(DISPI_DATA_PORT, 2, value);
}

static int dispi_id_valid(uint16_t id) {
    return (id & 0xfff0U) == 0xb0c0U;
}

static void save_mode(void) {
    saved_xres = dispi_read(DISPI_REG_XRES);
    saved_yres = dispi_read(DISPI_REG_YRES);
    saved_bpp = dispi_read(DISPI_REG_BPP);
    saved_enable = dispi_read(DISPI_REG_ENABLE);
    saved_bank = dispi_read(DISPI_REG_BANK);
    saved_virt_width = dispi_read(DISPI_REG_VIRT_WIDTH);
    saved_virt_height = dispi_read(DISPI_REG_VIRT_HEIGHT);
    saved_x_offset = dispi_read(DISPI_REG_X_OFFSET);
    saved_y_offset = dispi_read(DISPI_REG_Y_OFFSET);
    mode_saved = 1;
}

static void restore_mode(void) {
    if (!mode_saved) return;
    dispi_write(DISPI_REG_ENABLE, 0);
    if (saved_xres == 0 || saved_yres == 0 || saved_bpp == 0) return;
    dispi_write(DISPI_REG_XRES, saved_xres);
    dispi_write(DISPI_REG_YRES, saved_yres);
    dispi_write(DISPI_REG_BPP, saved_bpp);
    if (saved_virt_width) dispi_write(DISPI_REG_VIRT_WIDTH, saved_virt_width);
    if (saved_virt_height) dispi_write(DISPI_REG_VIRT_HEIGHT, saved_virt_height);
    dispi_write(DISPI_REG_X_OFFSET, saved_x_offset);
    dispi_write(DISPI_REG_Y_OFFSET, saved_y_offset);
    dispi_write(DISPI_REG_BANK, saved_bank);
    dispi_write(DISPI_REG_ENABLE, (uint16_t)(saved_enable | DISPI_NOCLEAR));
}

static int set_mode(void) {
    dispi_write(DISPI_REG_ENABLE, 0);
    dispi_write(DISPI_REG_XRES, MODE_WIDTH);
    dispi_write(DISPI_REG_YRES, MODE_HEIGHT);
    dispi_write(DISPI_REG_BPP, 32);
    dispi_write(DISPI_REG_VIRT_WIDTH, MODE_WIDTH);
    dispi_write(DISPI_REG_VIRT_HEIGHT, MODE_HEIGHT);
    dispi_write(DISPI_REG_X_OFFSET, 0);
    dispi_write(DISPI_REG_Y_OFFSET, 0);
    dispi_write(DISPI_REG_BANK, 0);
    dispi_write(DISPI_REG_ENABLE, DISPI_ENABLED | DISPI_LFB_ENABLED | DISPI_NOCLEAR);
    if (dispi_read(DISPI_REG_XRES) != MODE_WIDTH ||
        dispi_read(DISPI_REG_YRES) != MODE_HEIGHT ||
        dispi_read(DISPI_REG_BPP) != 32)
        return -1;
    uint32_t virt_width = dispi_read(DISPI_REG_VIRT_WIDTH);
    if (virt_width < MODE_WIDTH) virt_width = MODE_WIDTH;
    pitch = virt_width * 4U;
    return 0;
}

static int present_rect(const struct jmod_request *request) {
    uint32_t x = (uint32_t)(request->arg0 >> 32);
    uint32_t y = (uint32_t)request->arg0;
    uint32_t width = (uint32_t)(request->arg1 >> 32);
    uint32_t height = (uint32_t)request->arg1;
    if (width == 0 || height == 0) return 0;
    if ((uint64_t)width * height * 4U > request->length) return -EINVAL;
    if (x >= MODE_WIDTH || y >= MODE_HEIGHT) return 0;
    if (width > MODE_WIDTH - x) width = MODE_WIDTH - x;
    if (height > MODE_HEIGHT - y) height = MODE_HEIGHT - y;
    present_count++;
    present_pixels += (uint64_t)width * height;
    uint32_t src_pitch = (uint32_t)(request->arg1 >> 32) * 4U;
    for (uint32_t row = 0; row < height; row++) {
        volatile uint8_t *dst = lfb + (uint64_t)(y + row) * pitch + (uint64_t)x * 4U;
        const uint8_t *src = request->data + (size_t)row * src_pitch;
        for (uint32_t i = 0; i < width * 4U; i++) dst[i] = src[i];
    }
    return 0;
}

int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x03U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    uint32_t bar0 = 0;
    if (jmod_pci_config(0, 0x10, 4, &bar0) != 0 || (bar0 & 1U) || !(bar0 & ~0xfU)) {
        jmod_log("bochs-vga: BAR0 is not a framebuffer");
        return 1;
    }
    uint16_t port_id = 0;
    {
        uint32_t value = 0;
        jmod_port_out(DISPI_INDEX_PORT, 2, DISPI_REG_ID);
        jmod_port_in(DISPI_DATA_PORT, 2, &value);
        port_id = (uint16_t)value;
    }
    uint16_t mmio_id = 0;
    void *mapped_regs = jmod_mmio_map(2, 0, 0x1000);
    if (mapped_regs) {
        mmio_id = *(volatile uint16_t *)((volatile uint8_t *)mapped_regs +
                                          DISPI_MMIO_OFFSET);
        if (dispi_id_valid(mmio_id)) mmio_regs = mapped_regs;
    }
    char message[192];
    snprintf(message, sizeof(message),
             "bochs-vga: dispi port id=0x%04x mmio id=0x%04x path=%s",
             port_id, mmio_id, mmio_regs ? "mmio-bar2" : "portio");
    jmod_log(message);
    if (!mmio_regs && !dispi_id_valid(port_id)) {
        jmod_log("bochs-vga: Bochs VBE dispi interface not found");
        return 1;
    }
    save_mode();
    if (set_mode() != 0) {
        jmod_log("bochs-vga: modeset 1024x768x32 failed");
        restore_mode();
        return 1;
    }
    void *mapped_lfb = jmod_mmio_map(0, 0, (size_t)pitch * MODE_HEIGHT);
    if (!mapped_lfb) {
        jmod_log("bochs-vga: framebuffer map failed");
        restore_mode();
        return 1;
    }
    lfb = mapped_lfb;
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_DISPLAY;
    strncpy(reg.name, "bochs-vga", sizeof(reg.name) - 1);
    reg.width = MODE_WIDTH;
    reg.height = MODE_HEIGHT;
    reg.refresh_hz = 60;
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("bochs-vga: failed to register display interface");
        restore_mode();
        return 1;
    }
    jmod_ready();
    snprintf(message, sizeof(message),
             "bochs-vga ready mode=%ux%ux32 pitch=%u saved=%ux%ux%u enable=0x%04x",
             MODE_WIDTH, MODE_HEIGHT, pitch, saved_xres, saved_yres, saved_bpp,
             saved_enable);
    jmod_log(message);
    while (!jmod_should_stop()) {
        struct jmod_request request;
        if (jmod_request_get(&request, 1000) != 0) continue;
        if (request.op == JMOD_REQ_DISPLAY_PRESENT)
            request.result = present_rect(&request);
        else
            request.result = -EINVAL;
        jmod_request_complete(&request);
    }
    restore_mode();
    snprintf(message, sizeof(message),
             "bochs-vga stopping presents=%llu pixels=%llu, previous dispi mode restored",
             (unsigned long long)present_count, (unsigned long long)present_pixels);
    jmod_log(message);
    return 0;
}
