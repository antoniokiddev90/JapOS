#ifndef SYS_FB_H
#define SYS_FB_H
#include <stdint.h>


#define FBIOGET_INFO 0x4600
#define FBIO_BLIT 0x4601
#define FBIO_SET_GRAPHICS 0x4602

struct fb_info {
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t bpp;
};

struct fb_blit {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t src_pitch;
    const void *pixels;
};

#endif
