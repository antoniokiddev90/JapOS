#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/gpu.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}
static void usage(void) {
    printf("usage: gputest [--frames N] [--hold-seconds N]\n");
    printf("       gputest --try-master\n");
    printf("       gputest --denied-test\n");
    printf("exit: 0 ok, 1 usage, 2 no GPU, 3 permission, 4 master busy, 5 I/O error\n");
}
static uint32_t rgb(uint32_t r, uint32_t g, uint32_t b) {
    return 0xff000000U | (r << 16) | (g << 8) | b;
}
static void fill_rect(uint32_t *pixels, uint32_t pitch_pixels, uint32_t width,
                      uint32_t height, int x, int y, int rect_width,
                      int rect_height, uint32_t color) {
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + rect_width;
    int y1 = y + rect_height;
    if (x1 > (int)width) x1 = (int)width;
    if (y1 > (int)height) y1 = (int)height;
    for (int row = y0; row < y1; row++) {
        for (int col = x0; col < x1; col++)
            pixels[(uint32_t)row * pitch_pixels + (uint32_t)col] = color;
    }
}
static void draw_pattern(uint32_t *pixels, uint32_t width, uint32_t height,
                         int frame) {
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t r = width > 1 ? x * 255 / (width - 1) : 0;
            uint32_t g = height > 1 ? y * 255 / (height - 1) : 0;
            uint32_t b = 255 - ((x + y) * 255 / (width + height));
            pixels[y * width + x] = rgb(r, g, b);
        }
    }
    fill_rect(pixels, width, width, height, 0, 0, (int)width, 12, rgb(255, 255, 255));
    fill_rect(pixels, width, width, height, 0, (int)height - 12, (int)width, 12,
              rgb(255, 255, 255));
    fill_rect(pixels, width, width, height, 0, 0, 12, (int)height,
              rgb(255, 255, 255));
    fill_rect(pixels, width, width, height, (int)width - 12, 0, 12, (int)height,
              rgb(255, 255, 255));
    int travel = width > 260 ? (int)width - 260 : 1;
    int offset = travel > 0 ? (frame * 7) % travel : 0;
    fill_rect(pixels, width, width, height, 40 + offset, 50, 220, 140,
              rgb(255, 64, 64));
    fill_rect(pixels, width, width, height, 90 + offset, 90, 220, 140,
              rgb(64, 255, 96));
    fill_rect(pixels, width, width, height, 140 + offset, 130, 220, 140,
              rgb(64, 128, 255));
    int center_x = (int)width / 2;
    int center_y = (int)height / 2;
    for (int i = -90; i <= 90; i++) {
        fill_rect(pixels, width, width, height, center_x + i, center_y + i, 5, 5,
                  rgb(255, 255, 0));
        fill_rect(pixels, width, width, height, center_x + i, center_y - i, 5, 5,
                  rgb(255, 0, 255));
    }
}
static int denied_test(void) {
    setgroups(0, NULL);
    setgid(1000);
    setuid(1000);
    int fd = open("/dev/gpu0", O_RDWR);
    if (fd >= 0) {
        close(fd);
        fprintf(stderr, "gputest: gpu0 opened without video group\n");
        return 5;
    }
    if (errno != EACCES) {
        fprintf(stderr, "gputest: expected EACCES, got %s\n", strerror(errno));
        return 5;
    }
    printf("gputest: gpu0 denied without video group\n");
    return 0;
}
static int try_master(void) {
    int fd = open("/dev/gpu0", O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "gputest: cannot open /dev/gpu0: %s\n", strerror(errno));
        return errno == EACCES ? 3 : 5;
    }
    struct gpu_info info;
    memset(&info, 0, sizeof(info));
    if (ioctl(fd, GPU_IOC_GET_INFO, &info) != 0 || !info.present) {
        printf("gputest: no VirtioGPU device, framebuffer fallback\n");
        close(fd);
        return 2;
    }
    if (ioctl(fd, GPU_IOC_SET_MASTER, NULL) != 0) {
        if (errno == EBUSY) {
            printf("gputest: gpu master busy\n");
            close(fd);
            return 4;
        }
        fprintf(stderr, "gputest: set master failed: %s\n", strerror(errno));
        close(fd);
        return 5;
    }
    printf("gputest: gpu master acquired\n");
    ioctl(fd, GPU_IOC_DROP_MASTER, NULL);
    close(fd);
    return 0;
}
int main(int argc, char **argv) {
    int frames = 120;
    int hold_seconds = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        }
        if (strcmp(argv[i], "--try-master") == 0) return try_master();
        if (strcmp(argv[i], "--denied-test") == 0) return denied_test();
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--hold-seconds") == 0 && i + 1 < argc) {
            hold_seconds = atoi(argv[++i]);
        } else {
            usage();
            return 1;
        }
    }
    if (frames < 1 || frames > 100000 || hold_seconds < 0 || hold_seconds > 3600) {
        usage();
        return 1;
    }
    int fd = open("/dev/gpu0", O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "gputest: cannot open /dev/gpu0: %s\n", strerror(errno));
        return errno == EACCES ? 3 : 5;
    }
    struct gpu_info info;
    memset(&info, 0, sizeof(info));
    if (ioctl(fd, GPU_IOC_GET_INFO, &info) != 0) {
        fprintf(stderr, "gputest: GPU_IOC_GET_INFO failed: %s\n", strerror(errno));
        close(fd);
        return 5;
    }
    if (!info.present) {
        printf("gputest: no VirtioGPU device, framebuffer fallback\n");
        close(fd);
        return 2;
    }
    printf("gputest: %s %ux%u scanouts=%u features=0x%x\n", info.name,
           info.preferred_width, info.preferred_height, info.scanout_count,
           info.features);
    fflush(stdout);
    if (ioctl(fd, GPU_IOC_SET_MASTER, NULL) != 0) {
        if (errno == EBUSY) {
            printf("gputest: gpu master busy\n");
            close(fd);
            return 4;
        }
        fprintf(stderr, "gputest: set master failed: %s\n", strerror(errno));
        close(fd);
        return 5;
    }
    uint32_t width = info.preferred_width;
    uint32_t height = info.preferred_height;
    struct gpu_create_buffer buffers[2];
    memset(buffers, 0, sizeof(buffers));
    uint32_t *pixels = malloc((size_t)width * height * 4);
    if (!pixels) {
        fprintf(stderr, "gputest: cannot allocate frame\n");
        ioctl(fd, GPU_IOC_DROP_MASTER, NULL);
        close(fd);
        return 5;
    }
    int result = 5;
    for (int i = 0; i < 2; i++) {
        buffers[i].width = width;
        buffers[i].height = height;
        buffers[i].format = GPU_FORMAT_XRGB8888;
        buffers[i].flags = GPU_BUFFER_SCANOUT;
        if (ioctl(fd, GPU_IOC_CREATE_BUFFER, &buffers[i]) != 0) {
            fprintf(stderr, "gputest: create buffer failed: %s\n", strerror(errno));
            goto cleanup;
        }
    }
    struct gpu_create_buffer cursor;
    memset(&cursor, 0, sizeof(cursor));
    cursor.width = 64;
    cursor.height = 64;
    cursor.format = GPU_FORMAT_ARGB8888;
    cursor.flags = GPU_BUFFER_CURSOR;
    if (ioctl(fd, GPU_IOC_CREATE_BUFFER, &cursor) != 0) {
        fprintf(stderr, "gputest: create cursor failed: %s\n", strerror(errno));
        goto cleanup;
    }
    uint32_t cursor_pixels[64 * 64];
    memset(cursor_pixels, 0, sizeof(cursor_pixels));
    for (int y = 0; y < 40; y++) {
        for (int x = 0; x < 24 && x <= y * 24 / 40 + 2; x++)
            cursor_pixels[y * 64 + x] = rgb(255, 255, 255);
    }
    struct gpu_buffer_io cursor_io;
    memset(&cursor_io, 0, sizeof(cursor_io));
    cursor_io.handle = cursor.handle;
    cursor_io.width = 64;
    cursor_io.height = 64;
    cursor_io.pitch = 64 * 4;
    cursor_io.pixels = cursor_pixels;
    if (ioctl(fd, GPU_IOC_WRITE_BUFFER, &cursor_io) != 0) {
        fprintf(stderr, "gputest: write cursor failed: %s\n", strerror(errno));
        goto cleanup_cursor;
    }
    uint64_t total_start = now_ms();
    uint64_t flip_total_ms = 0;
    uint64_t last_fence = 0;
    for (int frame = 0; frame < frames; frame++) {
        draw_pattern(pixels, width, height, frame);
        struct gpu_buffer_io io;
        memset(&io, 0, sizeof(io));
        io.handle = buffers[frame % 2].handle;
        io.width = width;
        io.height = height;
        io.pitch = width * 4;
        io.pixels = pixels;
        if (ioctl(fd, GPU_IOC_WRITE_BUFFER, &io) != 0) {
            fprintf(stderr, "gputest: write buffer failed: %s\n", strerror(errno));
            goto cleanup_cursor;
        }
        if (frame == 0) {
            uint32_t sample = 0;
            struct gpu_buffer_io read_io;
            memset(&read_io, 0, sizeof(read_io));
            read_io.handle = buffers[0].handle;
            read_io.x = 0;
            read_io.y = 0;
            read_io.width = 1;
            read_io.height = 1;
            read_io.pitch = 4;
            read_io.pixels = &sample;
            if (ioctl(fd, GPU_IOC_READ_BUFFER, &read_io) != 0 ||
                sample != pixels[0]) {
                fprintf(stderr, "gputest: buffer readback mismatch\n");
                goto cleanup_cursor;
            }
            printf("gputest: buffer readback ok\n");
        }
        struct gpu_page_flip flip;
        memset(&flip, 0, sizeof(flip));
        flip.scanout_id = 0;
        flip.handle = buffers[frame % 2].handle;
        flip.width = width;
        flip.height = height;
        flip.flags = GPU_PAGE_FLIP_WAIT;
        uint64_t flip_start = now_ms();
        if (ioctl(fd, GPU_IOC_PAGE_FLIP, &flip) != 0) {
            fprintf(stderr, "gputest: page flip failed: %s\n", strerror(errno));
            goto cleanup_cursor;
        }
        flip_total_ms += now_ms() - flip_start;
        last_fence = flip.fence;
        if (frame == 0) {
            struct gpu_set_cursor set_cursor;
            memset(&set_cursor, 0, sizeof(set_cursor));
            set_cursor.scanout_id = 0;
            set_cursor.handle = cursor.handle;
            set_cursor.x = (int32_t)width / 2;
            set_cursor.y = (int32_t)height / 2;
            set_cursor.enabled = 1;
            if (ioctl(fd, GPU_IOC_SET_CURSOR, &set_cursor) != 0) {
                fprintf(stderr, "gputest: set cursor failed: %s\n",
                        strerror(errno));
                goto cleanup_cursor;
            }
        }
        struct gpu_move_cursor move;
        memset(&move, 0, sizeof(move));
        move.scanout_id = 0;
        move.x = (int32_t)((frame * 5) % (width > 64 ? width - 64 : width));
        move.y = (int32_t)((frame * 3) % (height > 64 ? height - 64 : height));
        if (ioctl(fd, GPU_IOC_MOVE_CURSOR, &move) != 0) {
            fprintf(stderr, "gputest: move cursor failed: %s\n", strerror(errno));
            goto cleanup_cursor;
        }
    }
    struct gpu_wait_fence wait;
    memset(&wait, 0, sizeof(wait));
    wait.fence = last_fence;
    wait.timeout_ms = 1000;
    if (ioctl(fd, GPU_IOC_WAIT_FENCE, &wait) != 0) {
        fprintf(stderr, "gputest: wait fence failed: %s\n", strerror(errno));
        goto cleanup_cursor;
    }
    uint64_t total_ms = now_ms() - total_start;
    printf("gputest: presented %d frames in %lu ms, flip total %lu ms, fence %lu\n",
           frames, (unsigned long)total_ms, (unsigned long)flip_total_ms,
           (unsigned long)last_fence);
    fflush(stdout);
    if (hold_seconds > 0) sleep((unsigned int)hold_seconds);
    result = 0;
cleanup_cursor:
    {
        struct gpu_set_cursor set_cursor;
        memset(&set_cursor, 0, sizeof(set_cursor));
        set_cursor.scanout_id = 0;
        set_cursor.enabled = 0;
        ioctl(fd, GPU_IOC_SET_CURSOR, &set_cursor);
        struct gpu_destroy_buffer destroy;
        memset(&destroy, 0, sizeof(destroy));
        destroy.handle = cursor.handle;
        if (cursor.handle) ioctl(fd, GPU_IOC_DESTROY_BUFFER, &destroy);
    }
cleanup:
    {
        struct gpu_set_scanout set_scanout;
        memset(&set_scanout, 0, sizeof(set_scanout));
        set_scanout.scanout_id = 0;
        set_scanout.handle = 0;
        ioctl(fd, GPU_IOC_SET_SCANOUT, &set_scanout);
        for (int i = 0; i < 2; i++) {
            if (buffers[i].handle) {
                struct gpu_destroy_buffer destroy;
                memset(&destroy, 0, sizeof(destroy));
                destroy.handle = buffers[i].handle;
                ioctl(fd, GPU_IOC_DESTROY_BUFFER, &destroy);
            }
        }
    }
    free(pixels);
    ioctl(fd, GPU_IOC_DROP_MASTER, NULL);
    close(fd);
    if (result == 0) printf("gputest: all tests passed\n");
    return result;
}
