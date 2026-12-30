#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/gpu.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(void) {
    int fd = open("/dev/gpu0", O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "gpuinfo: cannot open /dev/gpu0: %s\n", strerror(errno));
        return 3;
    }
    struct gpu_info info;
    memset(&info, 0, sizeof(info));
    if (ioctl(fd, GPU_IOC_GET_INFO, &info) != 0) {
        fprintf(stderr, "gpuinfo: GPU_IOC_GET_INFO failed: %s\n", strerror(errno));
        close(fd);
        return 5;
    }
    printf("device: /dev/gpu0\n");
    printf("present: %u\n", info.present);
    printf("name: %s\n", info.name);
    printf("api: %u.%u\n", info.version_major, info.version_minor);
    if (!info.present) {
        printf("fallback: framebuffer\n");
        close(fd);
        return 0;
    }
    printf("scanouts: %u\n", info.scanout_count);
    printf("preferred: %ux%u\n", info.preferred_width, info.preferred_height);
    printf("max_buffer: %ux%u\n", info.max_width, info.max_height);
    printf("cursor: %ux%u\n", info.cursor_width, info.cursor_height);
    printf("features: 0x%x\n", info.features);
    for (uint32_t i = 0; i < info.scanout_count; i++) {
        struct gpu_scanout scanout;
        memset(&scanout, 0, sizeof(scanout));
        scanout.scanout_id = i;
        if (ioctl(fd, GPU_IOC_GET_SCANOUT, &scanout) == 0) {
            printf("scanout%u: enabled=%u mode=%ux%u at %u,%u\n", i,
                   scanout.enabled, scanout.width, scanout.height, scanout.x,
                   scanout.y);
        }
    }
    close(fd);
    return 0;
}
