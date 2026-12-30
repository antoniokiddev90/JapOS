#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fb.h>
#include <sys/ioctl.h>
#include <unistd.h>

static uint32_t *pixels;
static uint32_t screen_width;
static uint32_t screen_height;

static void fill_rect(int32_t x, int32_t y, int32_t width, int32_t height, uint32_t color) {
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = x + width;
    int32_t y1 = y + height;
    if (x1 > (int32_t)screen_width) x1 = (int32_t)screen_width;
    if (y1 > (int32_t)screen_height) y1 = (int32_t)screen_height;
    for (int32_t row = y0; row < y1; row++)
        for (int32_t col = x0; col < x1; col++)
            pixels[(uint32_t)row * screen_width + (uint32_t)col] = color;
}

static void draw_pattern(void) {
    for (uint32_t y = 0; y < screen_height; y++) {
        for (uint32_t x = 0; x < screen_width; x++) {
            uint32_t red = screen_width > 1 ? x * 255U / (screen_width - 1U) : 0;
            uint32_t green = screen_height > 1 ? y * 255U / (screen_height - 1U) : 0;
            pixels[y * screen_width + x] = (red << 16) | (green << 8) | 0x80U;
        }
    }
    int32_t w = (int32_t)screen_width;
    int32_t h = (int32_t)screen_height;
    fill_rect(0, 0, w, 16, 0x00ffffffU);
    fill_rect(0, h - 16, w, 16, 0x00ffffffU);
    fill_rect(0, 0, 16, h, 0x00ffffffU);
    fill_rect(w - 16, 0, 16, h, 0x00ffffffU);
    fill_rect(64, 64, 256, 192, 0x00ff0000U);
    fill_rect(w - 320, 64, 256, 192, 0x0000ff00U);
    fill_rect(64, h - 256, 256, 192, 0x000000ffU);
    fill_rect(w - 320, h - 256, 256, 192, 0x00ffff00U);
    fill_rect(w / 2 - 96, h / 2 - 96, 192, 192, 0x00ff00ffU);
    fill_rect(w / 2 - 48, h / 2 - 48, 96, 96, 0x0000ffffU);
    for (int32_t i = 0; i < 32; i++) {
        int32_t x = 64 + i * ((w - 128) / 32);
        int32_t y = 64 + i * ((h - 128) / 32);
        fill_rect(x, y, 24, 24, 0x00000000U);
    }
    for (uint32_t x = 0; x + 32U <= screen_width; x += 32U) {
        uint32_t color = ((x / 32U) & 1U) ? 0x00000000U : 0x00ffffffU;
        fill_rect((int32_t)x, h / 2 - 16, 32, 32, color);
    }
}

int main(int argc, char **argv) {
    int partial = argc > 1 && strcmp(argv[1], "partial") == 0;
    int fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "dispdraw: cannot open /dev/fb0: %s\n", strerror(errno));
        return 1;
    }
    struct fb_info info;
    memset(&info, 0, sizeof(info));
    if (ioctl(fd, FBIOGET_INFO, &info) != 0) {
        fprintf(stderr, "dispdraw: FBIOGET_INFO failed: %s\n", strerror(errno));
        close(fd);
        return 1;
    }
    printf("dispdraw: fb0 %ux%u pitch=%u bpp=%u\n", info.width, info.height,
           info.pitch, info.bpp);
    if (info.width == 0 || info.height == 0 || info.bpp != 32) {
        fprintf(stderr, "dispdraw: unsupported framebuffer mode\n");
        close(fd);
        return 1;
    }
    screen_width = info.width;
    screen_height = info.height;
    pixels = malloc((size_t)screen_width * screen_height * 4U);
    if (!pixels) {
        fprintf(stderr, "dispdraw: out of memory\n");
        close(fd);
        return 1;
    }
    draw_pattern();
    struct fb_blit blit;
    memset(&blit, 0, sizeof(blit));
    blit.x = 0;
    blit.y = 0;
    blit.width = screen_width;
    blit.height = screen_height;
    blit.src_pitch = screen_width * 4U;
    blit.pixels = pixels;
    if (ioctl(fd, FBIO_BLIT, &blit) != 0) {
        fprintf(stderr, "dispdraw: FBIO_BLIT failed: %s\n", strerror(errno));
        free(pixels);
        close(fd);
        return 1;
    }
    printf("dispdraw: pattern presented %ux%u\n", screen_width, screen_height);
    if (partial) {
        uint32_t small_width = 300;
        uint32_t small_height = 200;
        uint32_t *small = malloc((size_t)small_width * small_height * 4U);
        if (!small) {
            fprintf(stderr, "dispdraw: out of memory\n");
            free(pixels);
            close(fd);
            return 1;
        }
        for (uint32_t i = 0; i < small_width * small_height; i++)
            small[i] = 0x00ff8000U;
        struct fb_blit edge;
        memset(&edge, 0, sizeof(edge));
        edge.x = -50;
        edge.y = -50;
        edge.width = small_width;
        edge.height = small_height;
        edge.src_pitch = small_width * 4U;
        edge.pixels = small;
        if (ioctl(fd, FBIO_BLIT, &edge) != 0) {
            fprintf(stderr, "dispdraw: partial FBIO_BLIT failed: %s\n", strerror(errno));
            free(small);
            free(pixels);
            close(fd);
            return 1;
        }
        edge.x = (int32_t)screen_width - 50;
        edge.y = (int32_t)screen_height - 50;
        if (ioctl(fd, FBIO_BLIT, &edge) != 0) {
            fprintf(stderr, "dispdraw: partial FBIO_BLIT failed: %s\n", strerror(errno));
            free(small);
            free(pixels);
            close(fd);
            return 1;
        }
        printf("dispdraw: partial edge rectangles presented\n");
        free(small);
    }
    free(pixels);
    close(fd);
    return 0;
}
