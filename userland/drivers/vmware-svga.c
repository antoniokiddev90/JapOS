#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define MODE_WIDTH 1024U
#define MODE_HEIGHT 768U
#define SVGA_INDEX_PORT 0U
#define SVGA_VALUE_PORT 1U
#define SVGA_REG_ID 0U
#define SVGA_REG_ENABLE 1U
#define SVGA_REG_WIDTH 2U
#define SVGA_REG_HEIGHT 3U
#define SVGA_REG_MAX_WIDTH 4U
#define SVGA_REG_MAX_HEIGHT 5U
#define SVGA_REG_BITS_PER_PIXEL 7U
#define SVGA_REG_BYTES_PER_LINE 12U
#define SVGA_REG_FB_OFFSET 14U
#define SVGA_REG_FB_SIZE 16U
#define SVGA_REG_CAPABILITIES 17U
#define SVGA_REG_MEM_SIZE 19U
#define SVGA_REG_CONFIG_DONE 20U
#define SVGA_REG_SYNC 21U
#define SVGA_REG_BUSY 22U
#define SVGA_REG_GUEST_ID 23U
#define SVGA_ID_0 0x90000000U
#define SVGA_ID_1 0x90000001U
#define SVGA_ID_2 0x90000002U
#define SVGA_FIFO_MIN 0U
#define SVGA_FIFO_MAX 1U
#define SVGA_FIFO_NEXT_CMD 2U
#define SVGA_FIFO_STOP 3U
#define SVGA_FIFO_CAPABILITIES 4U
#define SVGA_FIFO_FLAGS 5U
#define SVGA_CMD_UPDATE 1U
#define FIFO_RING_MIN 0x1000U

static uint32_t io_base;
static volatile uint8_t *fb;
static volatile uint32_t *fifo;
static uint32_t pitch;
static uint32_t fb_offset;
static uint32_t fifo_size;
static uint32_t saved_enable;
static uint32_t saved_width;
static uint32_t saved_height;
static uint32_t saved_bpp;
static uint32_t saved_config_done;
static int mode_saved;
static uint64_t present_count;
static uint64_t present_pixels;

static uint32_t svga_read(uint32_t reg) {
    uint32_t value = 0;
    jmod_port_out(io_base + SVGA_INDEX_PORT, 4, reg);
    jmod_port_in(io_base + SVGA_VALUE_PORT, 4, &value);
    return value;
}

static void svga_write(uint32_t reg, uint32_t value) {
    jmod_port_out(io_base + SVGA_INDEX_PORT, 4, reg);
    jmod_port_out(io_base + SVGA_VALUE_PORT, 4, value);
}

static void fifo_sync(void) {
    svga_write(SVGA_REG_SYNC, 1);
    for (int i = 0; i < 100000; i++) {
        if (svga_read(SVGA_REG_BUSY) == 0) return;
    }
}

static void fifo_update(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    uint32_t next = fifo[SVGA_FIFO_NEXT_CMD];
    if (next < FIFO_RING_MIN || next + 20U > fifo_size) {
        fifo_sync();
        next = FIFO_RING_MIN;
        fifo[SVGA_FIFO_STOP] = next;
        fifo[SVGA_FIFO_NEXT_CMD] = next;
    }
    volatile uint32_t *cmd = (volatile uint32_t *)((volatile uint8_t *)fifo + next);
    cmd[0] = SVGA_CMD_UPDATE;
    cmd[1] = x;
    cmd[2] = y;
    cmd[3] = width;
    cmd[4] = height;
    fifo[SVGA_FIFO_NEXT_CMD] = next + 20U;
    fifo_sync();
}

static void save_mode(void) {
    saved_enable = svga_read(SVGA_REG_ENABLE);
    saved_width = svga_read(SVGA_REG_WIDTH);
    saved_height = svga_read(SVGA_REG_HEIGHT);
    saved_bpp = svga_read(SVGA_REG_BITS_PER_PIXEL);
    saved_config_done = svga_read(SVGA_REG_CONFIG_DONE);
    mode_saved = 1;
}

static void restore_mode(void) {
    if (!mode_saved) return;
    fifo_sync();
    svga_write(SVGA_REG_ENABLE, 0);
    svga_write(SVGA_REG_CONFIG_DONE, 0);
    if (saved_width && saved_height && saved_bpp) {
        svga_write(SVGA_REG_WIDTH, saved_width);
        svga_write(SVGA_REG_HEIGHT, saved_height);
        svga_write(SVGA_REG_BITS_PER_PIXEL, saved_bpp);
    }
    if (saved_config_done) svga_write(SVGA_REG_CONFIG_DONE, 1);
    if (saved_enable) svga_write(SVGA_REG_ENABLE, saved_enable);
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
        volatile uint8_t *dst = fb + fb_offset + (uint64_t)(y + row) * pitch +
                                (uint64_t)x * 4U;
        const uint8_t *src = request->data + (size_t)row * src_pitch;
        for (uint32_t i = 0; i < width * 4U; i++) dst[i] = src[i];
    }
    fifo_update(x, y, width, height);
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
    uint32_t bar1 = 0;
    uint32_t bar2 = 0;
    if (jmod_pci_config(0, 0x10, 4, &bar0) != 0 || !(bar0 & 1U) || !(bar0 & ~3U)) {
        jmod_log("vmware-svga: BAR0 is not an I/O register block");
        return 1;
    }
    if (jmod_pci_config(0, 0x14, 4, &bar1) != 0 || (bar1 & 1U) || !(bar1 & ~0xfU)) {
        jmod_log("vmware-svga: BAR1 is not a framebuffer");
        return 1;
    }
    if (jmod_pci_config(0, 0x18, 4, &bar2) != 0 || (bar2 & 1U) || !(bar2 & ~0xfU)) {
        jmod_log("vmware-svga: BAR2 is not a FIFO block");
        return 1;
    }
    io_base = bar0 & ~3U;
    uint32_t id = 0;
    const uint32_t ids[] = { SVGA_ID_2, SVGA_ID_1, SVGA_ID_0 };
    for (int i = 0; i < 3; i++) {
        svga_write(SVGA_REG_ID, ids[i]);
        id = svga_read(SVGA_REG_ID);
        if (id == ids[i]) break;
    }
    char message[224];
    snprintf(message, sizeof(message),
             "vmware-svga: id=0x%08x io=0x%x fb=0x%08x fifo=0x%08x caps=0x%08x max=%ux%u",
             id, io_base, bar1 & ~0xfU, bar2 & ~0xfU,
             svga_read(SVGA_REG_CAPABILITIES), svga_read(SVGA_REG_MAX_WIDTH),
             svga_read(SVGA_REG_MAX_HEIGHT));
    jmod_log(message);
    if (id != SVGA_ID_2 && id != SVGA_ID_1 && id != SVGA_ID_0) {
        jmod_log("vmware-svga: unsupported SVGA ID");
        return 1;
    }
    uint32_t mem_size = svga_read(SVGA_REG_MEM_SIZE);
    fifo_size = mem_size;
    if (fifo_size > 0x10000U) fifo_size = 0x10000U;
    if (fifo_size < FIFO_RING_MIN + 0x1000U) {
        jmod_log("vmware-svga: FIFO memory too small");
        return 1;
    }
    void *mapped_fifo = jmod_mmio_map(2, 0, fifo_size);
    if (!mapped_fifo) {
        jmod_log("vmware-svga: FIFO map failed");
        return 1;
    }
    fifo = mapped_fifo;
    save_mode();
    svga_write(SVGA_REG_GUEST_ID, 0x500aU);
    svga_write(SVGA_REG_ENABLE, 0);
    svga_write(SVGA_REG_WIDTH, MODE_WIDTH);
    svga_write(SVGA_REG_HEIGHT, MODE_HEIGHT);
    svga_write(SVGA_REG_BITS_PER_PIXEL, 32);
    fifo[SVGA_FIFO_MIN] = FIFO_RING_MIN;
    fifo[SVGA_FIFO_MAX] = fifo_size;
    fifo[SVGA_FIFO_NEXT_CMD] = FIFO_RING_MIN;
    fifo[SVGA_FIFO_STOP] = FIFO_RING_MIN;
    fifo[SVGA_FIFO_CAPABILITIES] = 0;
    fifo[SVGA_FIFO_FLAGS] = 0;
    svga_write(SVGA_REG_CONFIG_DONE, 1);
    svga_write(SVGA_REG_ENABLE, 1);
    uint32_t width = svga_read(SVGA_REG_WIDTH);
    uint32_t height = svga_read(SVGA_REG_HEIGHT);
    uint32_t bpp = svga_read(SVGA_REG_BITS_PER_PIXEL);
    pitch = svga_read(SVGA_REG_BYTES_PER_LINE);
    fb_offset = svga_read(SVGA_REG_FB_OFFSET);
    uint32_t fb_size = svga_read(SVGA_REG_FB_SIZE);
    snprintf(message, sizeof(message),
             "vmware-svga: mode readback %ux%ux%u pitch=%u fb_offset=%u fb_size=%u fifo_size=%u saved enable=%u %ux%ux%u config_done=%u",
             width, height, bpp, pitch, fb_offset, fb_size, fifo_size,
             saved_enable, saved_width, saved_height, saved_bpp, saved_config_done);
    jmod_log(message);
    if (width != MODE_WIDTH || height != MODE_HEIGHT || bpp != 32 ||
        pitch < MODE_WIDTH * 4U ||
        (uint64_t)fb_offset + (uint64_t)pitch * MODE_HEIGHT > fb_size) {
        jmod_log("vmware-svga: modeset 1024x768x32 failed");
        restore_mode();
        return 1;
    }
    void *mapped_fb = jmod_mmio_map(1, 0, (size_t)fb_offset + (size_t)pitch * MODE_HEIGHT);
    if (!mapped_fb) {
        jmod_log("vmware-svga: framebuffer map failed");
        restore_mode();
        return 1;
    }
    fb = mapped_fb;
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_DISPLAY;
    strncpy(reg.name, "vmware-svga", sizeof(reg.name) - 1);
    reg.width = MODE_WIDTH;
    reg.height = MODE_HEIGHT;
    reg.refresh_hz = 60;
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("vmware-svga: failed to register display interface");
        restore_mode();
        return 1;
    }
    jmod_ready();
    snprintf(message, sizeof(message),
             "vmware-svga ready mode=%ux%ux32 pitch=%u present=fb+fifo-update",
             MODE_WIDTH, MODE_HEIGHT, pitch);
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
             "vmware-svga stopping presents=%llu pixels=%llu, previous SVGA state restored",
             (unsigned long long)present_count, (unsigned long long)present_pixels);
    jmod_log(message);
    return 0;
}
