#ifndef TGL_JAPOS_H
#define TGL_JAPOS_H
#include <stdint.h>

typedef struct tgl_surface tgl_surface_t;

#define TGL_BACKEND_CPU 0
#define TGL_BACKEND_GPU 1
#define TGL_BACKEND_FRAMEBUFFER 2
#define TGL_BACKEND_WINDOW 3

#define TGL_SURFACE_FULLSCREEN 1
#define TGL_SURFACE_OFFSCREEN 2

struct tgl_stats {
    uint64_t frames;
    uint64_t damage_pixels;
    uint64_t full_pixels;
    uint64_t convert_ns;
    uint64_t present_ns;
    int backend;
    int last_damage_x;
    int last_damage_y;
    int last_damage_width;
    int last_damage_height;
};

tgl_surface_t *tgl_surface_create(int width, int height, int flags);
void tgl_surface_destroy(tgl_surface_t *surface);
int tgl_surface_make_current(tgl_surface_t *surface);
int tgl_surface_resize(tgl_surface_t *surface, int width, int height);
int tgl_surface_swap_buffers(tgl_surface_t *surface);
int tgl_surface_size(tgl_surface_t *surface, int *width, int *height);
int tgl_surface_backend(tgl_surface_t *surface);
const char *tgl_backend_name(int backend);
int tgl_surface_stats(tgl_surface_t *surface, struct tgl_stats *stats);
const uint8_t *tgl_surface_pixels(tgl_surface_t *surface, int *pitch);

#endif
