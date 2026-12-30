#include <errno.h>
#include <gui.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <tgl_japos.h>

struct gui_gl {
    gui_t *gui;
    int window;
    int width;
    int height;
    tgl_surface_t *surface;
    uint8_t *damage_pixels;
    size_t damage_capacity;
    int surface_failed;
};

static int blend_div255(int value) {
    int adjusted = value + 128;
    return (adjusted + (adjusted >> 8)) >> 8;
}

static uint32_t blend_rgba_pixel(uint32_t dst, const uint8_t *src) {
    int alpha = src[3];
    if (alpha <= 0) return dst;
    if (alpha >= 255)
        return ((uint32_t)src[0] << 16) | ((uint32_t)src[1] << 8) | src[2];
    int inv = 255 - alpha;
    int r = blend_div255(src[0] * alpha + (int)((dst >> 16) & 0xff) * inv);
    int g = blend_div255(src[1] * alpha + (int)((dst >> 8) & 0xff) * inv);
    int b = blend_div255(src[2] * alpha + (int)(dst & 0xff) * inv);
    return (uint32_t)(r << 16) | (uint32_t)(g << 8) | (uint32_t)b;
}

gui_gl_t *gui_gl_create(gui_t *gui, int window) {
    int width = 0;
    int height = 0;
    if (!gui || gui_window_size(gui, window, &width, &height) < 0) {
        if (!errno) errno = EINVAL;
        return NULL;
    }
    gui_gl_t *gl = calloc(1, sizeof(*gl));
    if (!gl) return NULL;
    gl->gui = gui;
    gl->window = window;
    gl->width = width;
    gl->height = height;
    gl->surface = tgl_surface_create(width, height, TGL_SURFACE_OFFSCREEN);
    if (!gl->surface) {
        int saved = errno;
        free(gl);
        errno = saved;
        return NULL;
    }
    return gl;
}

void gui_gl_destroy(gui_gl_t *gl) {
    if (!gl) return;
    tgl_surface_destroy(gl->surface);
    free(gl->damage_pixels);
    free(gl);
}

int gui_gl_make_current(gui_gl_t *gl) {
    if (!gl) {
        errno = EINVAL;
        return -1;
    }
    return tgl_surface_make_current(gl->surface);
}

int gui_gl_swap_buffers(gui_gl_t *gl) {
    if (!gl) {
        errno = EINVAL;
        return -1;
    }
    if (tgl_surface_swap_buffers(gl->surface) < 0) return -1;
    struct tgl_stats stats;
    if (tgl_surface_stats(gl->surface, &stats) < 0) return -1;
    int width = stats.last_damage_width;
    int height = stats.last_damage_height;
    if (width <= 0 || height <= 0) return gui_present(gl->gui, gl->window);
    int pitch = 0;
    const uint8_t *frame = tgl_surface_pixels(gl->surface, &pitch);
    if (!frame) return -1;
    int stride = 0;
    uint32_t *surface = gl->surface_failed
                            ? NULL
                            : gui_window_pixels(gl->gui, gl->window, &stride);
    if (!surface) gl->surface_failed = 1;
    if (surface) {
        if (gui_flush(gl->gui) < 0) return -1;
        int x0 = stats.last_damage_x < 0 ? 0 : stats.last_damage_x;
        int y0 = stats.last_damage_y < 0 ? 0 : stats.last_damage_y;
        int x1 = stats.last_damage_x + width > gl->width
                     ? gl->width
                     : stats.last_damage_x + width;
        int y1 = stats.last_damage_y + height > gl->height
                     ? gl->height
                     : stats.last_damage_y + height;
        for (int row = y0; row < y1; row++) {
            const uint8_t *src = frame + (size_t)row * (size_t)pitch +
                                 (size_t)x0 * 4;
            uint32_t *dst = surface + (size_t)row * (size_t)stride + x0;
            for (int col = x0; col < x1; col++) {
                *dst = blend_rgba_pixel(*dst, src);
                dst++;
                src += 4;
            }
        }
        if (x1 <= x0 || y1 <= y0) return gui_present(gl->gui, gl->window);
        return gui_present_rect(gl->gui, gl->window, x0, y0, x1 - x0, y1 - y0);
    }
    size_t needed = (size_t)width * (size_t)height * 4;
    if (needed > gl->damage_capacity) {
        uint8_t *pixels = realloc(gl->damage_pixels, needed);
        if (!pixels) return -1;
        gl->damage_pixels = pixels;
        gl->damage_capacity = needed;
    }
    const uint8_t *pixels = frame;
    for (int y = 0; y < height; y++) {
        const uint8_t *src = pixels +
            (size_t)(stats.last_damage_y + y) * (size_t)pitch +
            (size_t)stats.last_damage_x * 4;
        memcpy(gl->damage_pixels + (size_t)y * width * 4, src,
               (size_t)width * 4);
    }
    if (gui_draw_image_rgba(gl->gui, gl->window, stats.last_damage_x,
                            stats.last_damage_y, width, height,
                            gl->damage_pixels) < 0)
        return -1;
    return gui_present(gl->gui, gl->window);
}

int gui_gl_size(gui_gl_t *gl, int *width, int *height) {
    if (!gl) {
        errno = EINVAL;
        return -1;
    }
    if (width) *width = gl->width;
    if (height) *height = gl->height;
    return 0;
}

int gui_gl_resize(gui_gl_t *gl, int width, int height) {
    if (!gl) {
        errno = EINVAL;
        return -1;
    }
    int window_width = 0;
    int window_height = 0;
    if (gui_window_size(gl->gui, gl->window, &window_width,
                        &window_height) < 0)
        return -1;
    if (width != window_width || height != window_height) {
        errno = EINVAL;
        return -1;
    }
    if (tgl_surface_resize(gl->surface, width, height) < 0) return -1;
    gl->width = width;
    gl->height = height;
    return 0;
}

int gui_gl_stats(gui_gl_t *gl, struct gui_gl_stats *stats) {
    if (!gl || !stats) {
        errno = EINVAL;
        return -1;
    }
    struct tgl_stats surface_stats;
    if (tgl_surface_stats(gl->surface, &surface_stats) < 0) return -1;
    stats->frames = surface_stats.frames;
    stats->damage_pixels = surface_stats.damage_pixels;
    stats->full_pixels = surface_stats.full_pixels;
    stats->convert_ns = surface_stats.convert_ns;
    stats->present_ns = surface_stats.present_ns;
    stats->last_damage_width = surface_stats.last_damage_width;
    stats->last_damage_height = surface_stats.last_damage_height;
    return 0;
}
