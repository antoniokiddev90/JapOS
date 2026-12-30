#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fb.h>
#include <sys/gpu.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/mouse.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_SIMD
#define STBI_ASSERT(x) ((void)0)
#include "../stb/stb_image.h"
#include "../gui/gui_protocol.h"

extern const uint8_t ui_font8x16[256][16];

#define MAX_CLIENTS 16
#define MAX_WINDOWS 16
#define MAX_WIDGETS 32
#define MAX_APPS 64
#define MAX_ICONS 64
#define MAX_DIRTY 64
#define MAX_LAUNCHES 16
#define TASKBAR_H 46
#define TITLE_H 34
#define WIN_PAD 6
#define MAX_CONTENT_W 960
#define MAX_CONTENT_H 660

#define COL_WHITE 0xffffffu
#define COL_BLACK 0x000000u
#define COL_ACCENT 0x4f8cffU
#define COL_ACCENT_DARK 0x2b5fc7U
#define COL_PANEL 0x182235u
#define COL_TEXT_DIM 0xb8c2d4u

struct rect {
    int x;
    int y;
    int w;
    int h;
};

struct image {
    int w;
    int h;
    uint32_t *px;
};

struct canvas {
    uint32_t *px;
    int w;
    int h;
    int stride;
    int cx0;
    int cy0;
    int cx1;
    int cy1;
};

struct app_entry {
    char file[128];
    char name[96];
    char exec[256];
    char icon[128];
    char comment[160];
};

struct icon_entry {
    char name[128];
    struct image img;
    int tried;
};

struct widget {
    int used;
    int id;
    int type;
    int x;
    int y;
    int w;
    int h;
    char text[128];
    uint32_t color;
    int cursor;
    int hover;
    int pressed;
};

struct client {
    int used;
    int fd;
    int hello;
    int sync_pending;
    char name[128];
};

struct window {
    int used;
    uint32_t id;
    struct client *client;
    int x;
    int y;
    int cw;
    int ch;
    int minimized;
    int z;
    char title[128];
    char icon[128];
    uint32_t *content;
    struct widget widgets[MAX_WIDGETS];
    int focused_widget;
    int close_deadline_ms;
    int img_active;
    int img_x;
    int img_y;
    int img_w;
    int img_h;
    int img_total;
    int img_got;
    uint8_t *img_buf;
    int img_capacity;
    struct rect damage;
    int damage_valid;
};

struct launch {
    int used;
    pid_t pid;
    int pipe_fd;
    char name[96];
};

static int screen_w = 1024;
static int screen_h = 768;
static int fb_fd = -1;
static int fb_w = 1024;
static int fb_h = 768;
static int gpu_fd = -1;
static int gpu_active;
static int gpu_hw_cursor;
static uint32_t gpu_buffers[2];
static uint32_t gpu_cursor_buffer;
static int gpu_front;
static struct rect gpu_damage[2][MAX_DIRTY];
static int gpu_damage_count[2];
static int force_cpu;
static int mouse_fd = -1;
static int listen_fd = -1;
static uint32_t *backbuffer;
static uint32_t *wallpaper_px;
static uint32_t *base_layer;
static int base_dirty = 1;
static char wallpaper_name[256];
static struct canvas screen_canvas;
static struct rect dirty[MAX_DIRTY];
static int dirty_count;
static int scene_dirty = 1;
static int cursor_x = 512;
static int cursor_y = 384;
static int cursor_drawn_x = -100;
static int cursor_drawn_y = -100;
static uint32_t mouse_buttons;
static struct termios saved_term;
static int term_saved;
static volatile int quit_flag;
static struct app_entry apps[MAX_APPS];
static int app_count;
static struct icon_entry icons[MAX_ICONS];
static int icon_count;
static struct client clients[MAX_CLIENTS];
static struct window windows[MAX_WINDOWS];
static uint32_t next_window_id = 1;
static int next_z = 1;
static struct window *focused_window;
static int menu_open;
static int menu_hover = -1;
static int menu_scroll;
static int menu_key_sel = -1;
static int start_hover;
static int task_hover = -1;
static int desktop_selected = -1;
static int desktop_last_click = -1;
static long desktop_last_click_ms;
static struct window *drag_window;
static int drag_dx;
static int drag_dy;
static struct window *press_window;
static int press_widget_id = -1;
static int hover_win_button;
static struct window *hover_button_window;
static char toast_text[256];
static long toast_until_ms;
static struct launch launches[MAX_LAUNCHES];
static int clock_minute = -1;
static int caret_on = 1;
static long caret_next_ms;
static int ui_stats;
static unsigned long long stat_presents;
static unsigned long long stat_compose_calls;
static unsigned long long stat_compose_ns;
static unsigned long long stat_present_ns;
static unsigned long long stat_dirty_pixels;
static unsigned long long stat_blit_rects;
static unsigned long long stat_cursor_moves;
static unsigned long long stat_compose_pixels;
static unsigned long long stat_gpu_writes;
static unsigned long long stat_gpu_flips;
static unsigned long long stat_gpu_bytes;
static unsigned long long stat_batch_messages;
static unsigned long long stat_batch_records;
static char home_dir[256] = "/home/user";

static int clampi(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int mini(int a, int b) {
    return a < b ? a : b;
}

static int maxi(int a, int b) {
    return a > b ? a : b;
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static unsigned long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000000ULL +
           (unsigned long long)ts.tv_nsec;
}

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void sanitize_text(char *dst, size_t cap, const char *src, size_t max_len) {
    size_t out = 0;
    if (!cap) return;
    for (size_t i = 0; i < max_len && src[i] && out + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20 || c == 0x7f) c = ' ';
        dst[out++] = (char)c;
    }
    dst[out] = 0;
}

static int utf8_decode(const char *s, int *cp) {
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    if ((c & 0xe0) == 0xc0 && (s[1] & 0xc0) == 0x80) {
        *cp = ((c & 0x1f) << 6) | (s[1] & 0x3f);
        return 2;
    }
    if ((c & 0xf0) == 0xe0 && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80) {
        *cp = ((c & 0x0f) << 12) | ((s[1] & 0x3f) << 6) | (s[2] & 0x3f);
        return 3;
    }
    if ((c & 0xf8) == 0xf0 && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80 &&
        (s[3] & 0xc0) == 0x80) {
        *cp = ((c & 0x07) << 18) | ((s[1] & 0x3f) << 12) | ((s[2] & 0x3f) << 6) |
              (s[3] & 0x3f);
        return 4;
    }
    *cp = '?';
    return 1;
}

static int text_width(const char *s, int scale) {
    int n = 0;
    while (*s) {
        int cp;
        s += utf8_decode(s, &cp);
        n++;
    }
    return n * 8 * scale;
}

static int div255(int value) {
    int adjusted = value + 128;
    return (adjusted + (adjusted >> 8)) >> 8;
}

static uint32_t blend_px(uint32_t dst, uint32_t src, int alpha) {
    if (alpha <= 0) return dst;
    if (alpha >= 255) return src & 0xffffffu;
    int inv = 255 - alpha;
    int r = div255((int)((src >> 16) & 0xff) * alpha + (int)((dst >> 16) & 0xff) * inv);
    int g = div255((int)((src >> 8) & 0xff) * alpha + (int)((dst >> 8) & 0xff) * inv);
    int b = div255((int)(src & 0xff) * alpha + (int)(dst & 0xff) * inv);
    return (uint32_t)(r << 16) | (uint32_t)(g << 8) | (uint32_t)b;
}

static int color_alpha(uint32_t color) {
    int a = (int)(color >> 24);
    return a ? a : 255;
}

static void canvas_clip(struct canvas *c, int x0, int y0, int x1, int y1) {
    c->cx0 = clampi(x0, 0, c->w);
    c->cy0 = clampi(y0, 0, c->h);
    c->cx1 = clampi(x1, 0, c->w);
    c->cy1 = clampi(y1, 0, c->h);
}

static void canvas_full_clip(struct canvas *c) {
    canvas_clip(c, 0, 0, c->w, c->h);
}

static void canvas_clip_intersect(struct canvas *c, int x0, int y0, int x1, int y1) {
    c->cx0 = maxi(c->cx0, clampi(x0, 0, c->w));
    c->cy0 = maxi(c->cy0, clampi(y0, 0, c->h));
    c->cx1 = mini(c->cx1, clampi(x1, 0, c->w));
    c->cy1 = mini(c->cy1, clampi(y1, 0, c->h));
    if (c->cx1 < c->cx0) c->cx1 = c->cx0;
    if (c->cy1 < c->cy0) c->cy1 = c->cy0;
}

static void put_px(struct canvas *c, int x, int y, uint32_t color) {
    if (x < c->cx0 || x >= c->cx1 || y < c->cy0 || y >= c->cy1) return;
    int a = color_alpha(color);
    uint32_t *p = &c->px[y * c->stride + x];
    *p = a >= 255 ? (color & 0xffffffu) : blend_px(*p, color, a);
}

static void fill_rect(struct canvas *c, int x, int y, int w, int h, uint32_t color) {
    int x0 = maxi(x, c->cx0);
    int y0 = maxi(y, c->cy0);
    int x1 = mini(x + w, c->cx1);
    int y1 = mini(y + h, c->cy1);
    int a = color_alpha(color);
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *row = &c->px[yy * c->stride];
        if (a >= 255) {
            for (int xx = x0; xx < x1; xx++) row[xx] = color & 0xffffffu;
        } else {
            for (int xx = x0; xx < x1; xx++) row[xx] = blend_px(row[xx], color, a);
        }
    }
}

static void gradient_rect(struct canvas *c, int x, int y, int w, int h, uint32_t top,
                          uint32_t bottom, int alpha) {
    if (h <= 0) return;
    for (int yy = 0; yy < h; yy++) {
        int t = h > 1 ? yy * 255 / (h - 1) : 0;
        int r = (int)((top >> 16) & 0xff) + ((int)((bottom >> 16) & 0xff) -
                                               (int)((top >> 16) & 0xff)) * t / 255;
        int g = (int)((top >> 8) & 0xff) +
                ((int)((bottom >> 8) & 0xff) - (int)((top >> 8) & 0xff)) * t / 255;
        int b = (int)(top & 0xff) + ((int)(bottom & 0xff) - (int)(top & 0xff)) * t / 255;
        uint32_t col = ((uint32_t)alpha << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) |
                       (uint32_t)b;
        fill_rect(c, x, y + yy, w, 1, col);
    }
}

static int in_round_rect(int px, int py, int x, int y, int w, int h, int r) {
    if (px < x || px >= x + w || py < y || py >= y + h) return 0;
    r = mini(r, mini(w, h) / 2);
    if (r <= 0) return 1;
    int cx = px < x + r ? x + r : (px >= x + w - r ? x + w - r - 1 : px);
    int cy = py < y + r ? y + r : (py >= y + h - r ? y + h - r - 1 : py);
    int dx = px - cx;
    int dy = py - cy;
    return dx * dx + dy * dy <= r * r;
}

static int isqrt_int(int value) {
    int root = 0;
    int bit = 1 << 30;
    while (bit > value) bit >>= 2;
    while (bit) {
        if (value >= root + bit) {
            value -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return root;
}

static void round_rect(struct canvas *c, int x, int y, int w, int h, int r, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    r = mini(r, mini(w, h) / 2);
    int y0 = maxi(y, c->cy0);
    int y1 = mini(y + h, c->cy1);
    for (int yy = y0; yy < y1; yy++) {
        int inset = 0;
        if (r > 0 && yy < y + r) {
            int dy = (y + r - 1) - yy;
            inset = r - isqrt_int(r * r - dy * dy);
        } else if (r > 0 && yy >= y + h - r) {
            int dy = yy - (y + h - r);
            inset = r - isqrt_int(r * r - dy * dy);
        }
        fill_rect(c, x + inset, yy, w - inset * 2, 1, color);
    }
}

static int round_rect_inset(int yy, int y, int h, int r) {
    if (r <= 0) return 0;
    if (yy < y + r) {
        int dy = (y + r - 1) - yy;
        return r - isqrt_int(r * r - dy * dy);
    }
    if (yy >= y + h - r) {
        int dy = yy - (y + h - r);
        return r - isqrt_int(r * r - dy * dy);
    }
    return 0;
}

static void round_rect_band(struct canvas *c, int x, int y, int w, int h, int r,
                            int thickness, uint32_t color) {
    if (w <= 0 || h <= 0 || thickness <= 0) return;
    r = mini(r, mini(w, h) / 2);
    int inner_w = w - thickness * 2;
    int inner_h = h - thickness * 2;
    int inner_r = r > thickness ? r - thickness : 0;
    int y0 = maxi(y, c->cy0);
    int y1 = mini(y + h, c->cy1);
    for (int yy = y0; yy < y1; yy++) {
        int inset = round_rect_inset(yy, y, h, r);
        int outer_x0 = x + inset;
        int outer_x1 = x + w - inset;
        if (inner_w <= 0 || inner_h <= 0 || yy < y + thickness ||
            yy >= y + h - thickness) {
            fill_rect(c, outer_x0, yy, outer_x1 - outer_x0, 1, color);
            continue;
        }
        int inner_inset = round_rect_inset(yy, y + thickness, inner_h, inner_r);
        int inner_x0 = x + thickness + inner_inset;
        int inner_x1 = x + w - thickness - inner_inset;
        fill_rect(c, outer_x0, yy, inner_x0 - outer_x0, 1, color);
        fill_rect(c, inner_x1, yy, outer_x1 - inner_x1, 1, color);
    }
}

static void round_rect_border(struct canvas *c, int x, int y, int w, int h, int r,
                              uint32_t color) {
    round_rect_band(c, x, y, w, h, r, 1, color);
}

static void draw_line(struct canvas *c, int x1, int y1, int x2, int y2, uint32_t color) {
    int dx = abs(x2 - x1);
    int sx = x1 < x2 ? 1 : -1;
    int dy = -abs(y2 - y1);
    int sy = y1 < y2 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        put_px(c, x1, y1, color);
        if (x1 == x2 && y1 == y2) break;
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x1 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y1 += sy;
        }
    }
}

static void draw_circle(struct canvas *c, int cx, int cy, int r, int filled, uint32_t color) {
    if (r < 0) return;
    if (filled) {
        for (int yy = cy - r; yy <= cy + r; yy++) {
            int dy = yy - cy;
            int dx = isqrt_int(r * r - dy * dy);
            fill_rect(c, cx - dx, yy, dx * 2 + 1, 1, color);
        }
        return;
    }
    int x = r;
    int y = 0;
    int err = 1 - r;
    while (x >= y) {
        put_px(c, cx + x, cy + y, color);
        put_px(c, cx + y, cy + x, color);
        put_px(c, cx - y, cy + x, color);
        put_px(c, cx - x, cy + y, color);
        put_px(c, cx - x, cy - y, color);
        put_px(c, cx - y, cy - x, color);
        put_px(c, cx + y, cy - x, color);
        put_px(c, cx + x, cy - y, color);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x) + 1;
        }
    }
}

static void draw_text(struct canvas *c, int x, int y, const char *s, int scale, uint32_t color) {
    scale = clampi(scale, 1, 4);
    int cx = x;
    while (*s) {
        int cp;
        int len = utf8_decode(s, &cp);
        s += len;
        if (cp == '\n') {
            cx = x;
            y += 16 * scale;
            continue;
        }
        int glyph = cp >= 0 && cp < 256 ? cp : '?';
        if (scale == 1) {
            int alpha = color_alpha(color);
            for (int row = 0; row < 16; row++) {
                int yy = y + row;
                if (yy < c->cy0 || yy >= c->cy1) continue;
                uint8_t bits = ui_font8x16[glyph][row];
                uint32_t *dst = &c->px[yy * c->stride];
                for (int col = 0; col < 8; col++) {
                    int xx = cx + col;
                    if ((bits & (0x80 >> col)) && xx >= c->cx0 && xx < c->cx1) {
                        dst[xx] = alpha >= 255 ? (color & 0xffffffu)
                                               : blend_px(dst[xx], color, alpha);
                    }
                }
            }
        } else {
            for (int row = 0; row < 16; row++) {
                uint8_t bits = ui_font8x16[glyph][row];
                for (int col = 0; col < 8; col++) {
                    if (bits & (0x80 >> col)) {
                        fill_rect(c, cx + col * scale, y + row * scale, scale, scale,
                                  color);
                    }
                }
            }
        }
        cx += 8 * scale;
    }
}

static void draw_text_clipped(struct canvas *c, int x, int y, int max_w, const char *s,
                              int scale, uint32_t color) {
    char buf[256];
    copy_str(buf, sizeof(buf), s);
    while (buf[0] && text_width(buf, scale) > max_w) {
        size_t n = strlen(buf);
        buf[n - 1] = 0;
        while (n > 1 && ((unsigned char)buf[n - 2] & 0xc0) == 0x80) {
            buf[--n - 1] = 0;
        }
    }
    draw_text(c, x, y, buf, scale, color);
}

static void draw_image_scaled(struct canvas *c, const struct image *img, int x, int y, int w,
                              int h) {
    if (!img || !img->px || img->w <= 0 || img->h <= 0 || w <= 0 || h <= 0) return;
    int x0 = maxi(x, c->cx0);
    int y0 = maxi(y, c->cy0);
    int x1 = mini(x + w, c->cx1);
    int y1 = mini(y + h, c->cy1);
    for (int yy = y0; yy < y1; yy++) {
        int sy = (yy - y) * img->h / h;
        for (int xx = x0; xx < x1; xx++) {
            int sx = (xx - x) * img->w / w;
            uint32_t p = img->px[sy * img->w + sx];
            int a = (int)(p >> 24);
            if (a == 0) continue;
            uint32_t *dst = &c->px[yy * c->stride + xx];
            *dst = a >= 255 ? (p & 0xffffffu) : blend_px(*dst, p, a);
        }
    }
}

static struct rect rect_intersection(struct rect a, struct rect b) {
    struct rect r;
    r.x = maxi(a.x, b.x);
    r.y = maxi(a.y, b.y);
    r.w = mini(a.x + a.w, b.x + b.w) - r.x;
    r.h = mini(a.y + a.h, b.y + b.h) - r.y;
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

static int rects_touch(struct rect a, struct rect b) {
    return a.x <= b.x + b.w && b.x <= a.x + a.w && a.y <= b.y + b.h &&
           b.y <= a.y + a.h;
}

static struct rect rect_union(struct rect a, struct rect b) {
    struct rect r;
    r.x = mini(a.x, b.x);
    r.y = mini(a.y, b.y);
    r.w = maxi(a.x + a.w, b.x + b.w) - r.x;
    r.h = maxi(a.y + a.h, b.y + b.h) - r.y;
    return r;
}

static int merge_rects(struct rect *rects, int count) {
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int i = 0; i < count && !changed; i++) {
            for (int j = i + 1; j < count; j++) {
                if (!rects_touch(rects[i], rects[j])) continue;
                rects[i] = rect_union(rects[i], rects[j]);
                rects[j] = rects[--count];
                changed = 1;
                break;
            }
        }
    }
    long area = 0;
    for (int i = 0; i < count; i++) area += (long)rects[i].w * rects[i].h;
    if (count > 1 && area > (long)screen_w * screen_h * 7 / 10) {
        rects[0].x = 0;
        rects[0].y = 0;
        rects[0].w = screen_w;
        rects[0].h = screen_h;
        return 1;
    }
    return count;
}

static void invalidate_rect(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    struct rect r;
    r.x = clampi(x, 0, screen_w);
    r.y = clampi(y, 0, screen_h);
    r.w = clampi(x + w, 0, screen_w) - r.x;
    r.h = clampi(y + h, 0, screen_h) - r.y;
    if (r.w <= 0 || r.h <= 0) return;
    scene_dirty = 1;
    for (int i = 0; i < dirty_count; i++) {
        if (rects_touch(dirty[i], r)) {
            dirty[i] = rect_union(dirty[i], r);
            return;
        }
    }
    if (dirty_count >= MAX_DIRTY) {
        struct rect full = {0, 0, screen_w, screen_h};
        dirty[0] = full;
        dirty_count = 1;
        return;
    }
    dirty[dirty_count++] = r;
}

static void invalidate_full(void) {
    dirty_count = 0;
    invalidate_rect(0, 0, screen_w, screen_h);
}

static void invalidate_taskbar(void) {
    invalidate_rect(0, screen_h - TASKBAR_H, screen_w, TASKBAR_H);
}

static void invalidate_window_frame(struct window *win) {
    if (!win) return;
    invalidate_rect(win->x - 16, win->y - 8, win->cw + WIN_PAD * 2 + 32,
                    win->ch + TITLE_H + WIN_PAD + 24);
}

static void invalidate_window_title(struct window *win) {
    if (!win) return;
    invalidate_rect(win->x - 4, win->y - 4, win->cw + WIN_PAD * 2 + 8, TITLE_H + 8);
}

static void invalidate_window(struct window *win) {
    if (!win) return;
    invalidate_window_frame(win);
    invalidate_taskbar();
}

static void invalidate_widget_rect(struct window *win, struct widget *widget) {
    if (!win || !widget) return;
    invalidate_rect(win->x + WIN_PAD + widget->x - 3,
                    win->y + TITLE_H + widget->y - 3, widget->w + 6, widget->h + 6);
}

static uint8_t *read_file(const char *path, long *size_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size <= 0 || size > 32L * 1024L * 1024L) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    uint8_t *buf = malloc((size_t)size);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *size_out = size;
    return buf;
}

static int load_image_file(const char *path, struct image *out) {
    long size = 0;
    uint8_t *data = read_file(path, &size);
    if (!data) return -1;
    int w = 0;
    int h = 0;
    int comp = 0;
    unsigned char *pixels = stbi_load_from_memory(data, (int)size, &w, &h, &comp, 4);
    free(data);
    if (!pixels || w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        if (pixels) stbi_image_free(pixels);
        return -1;
    }
    out->px = malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (!out->px) {
        stbi_image_free(pixels);
        return -1;
    }
    out->w = w;
    out->h = h;
    for (int i = 0; i < w * h; i++) {
        out->px[i] = ((uint32_t)pixels[i * 4 + 3] << 24) |
                     ((uint32_t)pixels[i * 4] << 16) | ((uint32_t)pixels[i * 4 + 1] << 8) |
                     (uint32_t)pixels[i * 4 + 2];
    }
    stbi_image_free(pixels);
    return 0;
}

static int has_image_ext(const char *name) {
    size_t n = strlen(name);
    if (n > 4 && (strcasecmp(name + n - 4, ".png") == 0 ||
                  strcasecmp(name + n - 4, ".jpg") == 0)) return 1;
    if (n > 5 && strcasecmp(name + n - 5, ".jpeg") == 0) return 1;
    return 0;
}

static int try_load_named(const char *dir, const char *name, struct image *out) {
    char path[512];
    if (has_image_ext(name)) {
        snprintf(path, sizeof(path), "%s/%s", dir, name);
        return load_image_file(path, out);
    }
    snprintf(path, sizeof(path), "%s/%s.png", dir, name);
    if (load_image_file(path, out) == 0) return 0;
    snprintf(path, sizeof(path), "%s/%s.jpg", dir, name);
    if (load_image_file(path, out) == 0) return 0;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return load_image_file(path, out);
}

static const struct image *get_icon(const char *name) {
    if (!name || !name[0]) name = "app";
    for (int i = 0; i < icon_count; i++) {
        if (strcmp(icons[i].name, name) == 0) {
            return icons[i].img.px ? &icons[i].img : NULL;
        }
    }
    if (icon_count >= MAX_ICONS) return NULL;
    struct icon_entry *entry = &icons[icon_count++];
    memset(entry, 0, sizeof(*entry));
    copy_str(entry->name, sizeof(entry->name), name);
    entry->tried = 1;
    int ok;
    if (strchr(name, '/')) {
        ok = load_image_file(name, &entry->img) == 0;
        if (!ok && !has_image_ext(name)) {
            char path[512];
            snprintf(path, sizeof(path), "%s.png", name);
            ok = load_image_file(path, &entry->img) == 0;
            if (!ok) {
                snprintf(path, sizeof(path), "%s.jpg", name);
                ok = load_image_file(path, &entry->img) == 0;
            }
        }
    } else {
        ok = try_load_named("/usr/share/icons", name, &entry->img) == 0;
    }
    if (!ok && strcmp(name, "app") != 0 && strcmp(name, "file") != 0) {
        const struct image *fallback = get_icon("app");
        if (!fallback) fallback = get_icon("file");
        if (fallback) {
            entry->img = *fallback;
            return &entry->img;
        }
    }
    return entry->img.px ? &entry->img : NULL;
}

struct scaled_icon {
    const uint32_t *source;
    int size;
    struct image img;
};

static struct scaled_icon scaled_icons[128];
static int scaled_icon_count;

static const struct image *get_scaled_icon(const struct image *img, int size) {
    for (int i = 0; i < scaled_icon_count; i++) {
        if (scaled_icons[i].source == img->px && scaled_icons[i].size == size) {
            return &scaled_icons[i].img;
        }
    }
    if (scaled_icon_count >= 128) return img;
    struct scaled_icon *entry = &scaled_icons[scaled_icon_count];
    entry->img.px = malloc((size_t)size * (size_t)size * sizeof(uint32_t));
    if (!entry->img.px) return img;
    entry->source = img->px;
    entry->size = size;
    entry->img.w = size;
    entry->img.h = size;
    for (int yy = 0; yy < size; yy++) {
        int sy = yy * img->h / size;
        for (int xx = 0; xx < size; xx++) {
            int sx = xx * img->w / size;
            entry->img.px[yy * size + xx] = img->px[sy * img->w + sx];
        }
    }
    scaled_icon_count++;
    return &entry->img;
}

static void draw_icon_or_glyph(struct canvas *c, const char *name, int x, int y, int size,
                               const char *glyph) {
    const struct image *img = get_icon(name);
    if (img) {
        draw_image_scaled(c, get_scaled_icon(img, size), x, y, size, size);
        return;
    }
    round_rect(c, x, y, size, size, size / 5, COL_ACCENT);
    round_rect_border(c, x, y, size, size, size / 5, 0x88ffffffu);
    int scale = size >= 48 ? 3 : (size >= 28 ? 2 : 1);
    int tw = text_width(glyph, scale);
    draw_text(c, x + (size - tw) / 2, y + (size - 16 * scale) / 2, glyph, scale, COL_WHITE);
}

static void render_gradient_wallpaper(void) {
    struct canvas c;
    c.px = wallpaper_px;
    c.w = screen_w;
    c.h = screen_h;
    c.stride = screen_w;
    canvas_full_clip(&c);
    gradient_rect(&c, 0, 0, screen_w, screen_h, 0x1b3a6b, 0x0b1020, 255);
    for (int i = 0; i < 90; i++) {
        int x = (i * 137 + 41) % screen_w;
        int y = (i * 89 + 17) % (screen_h - TASKBAR_H);
        int r = 1 + (i % 3);
        draw_circle(&c, x, y, r, 1, 0x55aaccffu);
    }
    draw_circle(&c, screen_w - 180, 130, 90, 1, 0x332f6fedu);
    draw_circle(&c, screen_w - 180, 130, 62, 1, 0x442f6fedu);
    draw_circle(&c, 240, screen_h - 220, 130, 1, 0x227a4fd0u);
}

static int apply_wallpaper_image(const struct image *img) {
    if (!img || !img->px) return -1;
    double scale_x = (double)screen_w / (double)img->w;
    double scale_y = (double)screen_h / (double)img->h;
    double scale = scale_x > scale_y ? scale_x : scale_y;
    int src_w = (int)((double)screen_w / scale);
    int src_h = (int)((double)screen_h / scale);
    if (src_w < 1) src_w = 1;
    if (src_h < 1) src_h = 1;
    if (src_w > img->w) src_w = img->w;
    if (src_h > img->h) src_h = img->h;
    int src_x = (img->w - src_w) / 2;
    int src_y = (img->h - src_h) / 2;
    for (int y = 0; y < screen_h; y++) {
        double fy = (double)src_y + (double)y * (double)(src_h - 1) /
                                        (double)(screen_h > 1 ? screen_h - 1 : 1);
        int iy = (int)fy;
        double ty = fy - (double)iy;
        if (iy >= img->h - 1) {
            iy = img->h - 2;
            ty = 1.0;
        }
        if (iy < 0) {
            iy = 0;
            ty = 0.0;
        }
        for (int x = 0; x < screen_w; x++) {
            double fx = (double)src_x + (double)x * (double)(src_w - 1) /
                                            (double)(screen_w > 1 ? screen_w - 1 : 1);
            int ix = (int)fx;
            double tx = fx - (double)ix;
            if (ix >= img->w - 1) {
                ix = img->w - 2;
                tx = 1.0;
            }
            if (ix < 0) {
                ix = 0;
                tx = 0.0;
            }
            uint32_t p00 = img->px[iy * img->w + ix];
            uint32_t p10 = img->px[iy * img->w + ix + 1];
            uint32_t p01 = img->px[(iy + 1) * img->w + ix];
            uint32_t p11 = img->px[(iy + 1) * img->w + ix + 1];
            int r = (int)(((p00 >> 16) & 0xff) * (1.0 - tx) * (1.0 - ty) +
                          ((p10 >> 16) & 0xff) * tx * (1.0 - ty) +
                          ((p01 >> 16) & 0xff) * (1.0 - tx) * ty +
                          ((p11 >> 16) & 0xff) * tx * ty);
            int g = (int)(((p00 >> 8) & 0xff) * (1.0 - tx) * (1.0 - ty) +
                          ((p10 >> 8) & 0xff) * tx * (1.0 - ty) +
                          ((p01 >> 8) & 0xff) * (1.0 - tx) * ty +
                          ((p11 >> 8) & 0xff) * tx * ty);
            int b = (int)((p00 & 0xff) * (1.0 - tx) * (1.0 - ty) +
                          (p10 & 0xff) * tx * (1.0 - ty) + (p01 & 0xff) * (1.0 - tx) * ty +
                          (p11 & 0xff) * tx * ty);
            wallpaper_px[y * screen_w + x] =
                ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
    return 0;
}

static int load_wallpaper_named(const char *name) {
    struct image img;
    memset(&img, 0, sizeof(img));
    int ok;
    if (strchr(name, '/')) {
        ok = load_image_file(name, &img) == 0;
        if (!ok && !has_image_ext(name)) {
            char path[512];
            snprintf(path, sizeof(path), "%s.jpg", name);
            ok = load_image_file(path, &img) == 0;
            if (!ok) {
                snprintf(path, sizeof(path), "%s.png", name);
                ok = load_image_file(path, &img) == 0;
            }
        }
    } else if (has_image_ext(name)) {
        ok = try_load_named("/usr/share/wallpapers", name, &img) == 0;
    } else {
        char path[512];
        snprintf(path, sizeof(path), "/usr/share/wallpapers/%s.jpg", name);
        ok = load_image_file(path, &img) == 0;
        if (!ok) {
            snprintf(path, sizeof(path), "/usr/share/wallpapers/%s.png", name);
            ok = load_image_file(path, &img) == 0;
        }
    }
    if (!ok) return -1;
    int rc = apply_wallpaper_image(&img);
    free(img.px);
    if (rc == 0) copy_str(wallpaper_name, sizeof(wallpaper_name), name);
    return rc;
}

static void trim(char *s) {
    char *start = s;
    while (*start == ' ' || *start == '\t') start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' ||
                     s[n - 1] == '\n')) {
        s[--n] = 0;
    }
}

static int read_config_wallpaper(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[512];
    int found = -1;
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (line[0] == '#' || line[0] == 0) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        trim(line);
        trim(eq + 1);
        if (strcmp(line, "wallpaper") == 0 && eq[1]) {
            copy_str(out, cap, eq + 1);
            found = 0;
        }
    }
    fclose(f);
    return found;
}

static void load_wallpaper_from_config(void) {
    char name[256] = "";
    char path[512];
    read_config_wallpaper("/etc/ui.conf", name, sizeof(name));
    snprintf(path, sizeof(path), "%s/.config/ui.conf", home_dir);
    read_config_wallpaper(path, name, sizeof(name));
    if (name[0] && load_wallpaper_named(name) == 0) {
        base_dirty = 1;
        return;
    }
    render_gradient_wallpaper();
    base_dirty = 1;
    wallpaper_name[0] = 0;
}

static void show_toast(const char *text) {
    copy_str(toast_text, sizeof(toast_text), text);
    toast_until_ms = now_ms() + 4500;
    invalidate_rect(screen_w - 380, screen_h - TASKBAR_H - 110, 380, 110);
}

static void persist_wallpaper(const char *name) {
    char dir[512];
    char path[512];
    snprintf(dir, sizeof(dir), "%s/.config", home_dir);
    mkdir(dir, 0755);
    snprintf(path, sizeof(path), "%s/.config/ui.conf", home_dir);
    char kept[2048] = "";
    FILE *f = fopen(path, "r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof(line), f)) {
            char probe[512];
            copy_str(probe, sizeof(probe), line);
            trim(probe);
            if (strncmp(probe, "wallpaper", 9) == 0) {
                char *p = probe + 9;
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '=') continue;
            }
            if (strlen(kept) + strlen(line) < sizeof(kept) - 1) strcat(kept, line);
        }
        fclose(f);
    }
    f = fopen(path, "w");
    if (!f) return;
    if (kept[0]) fputs(kept, f);
    fprintf(f, "wallpaper=%s\n", name);
    fclose(f);
}

static int cmp_str(const void *a, const void *b) {
    return strcmp((const char *)a, (const char *)b);
}

static void cycle_wallpaper(void) {
    static char names[64][128];
    int count = 0;
    DIR *dir = opendir("/usr/share/wallpapers");
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL && count < 64) {
            if (has_image_ext(ent->d_name)) {
                copy_str(names[count], sizeof(names[count]), ent->d_name);
                count++;
            }
        }
        closedir(dir);
    }
    if (count == 0) {
        show_toast("No wallpaper installed.");
        return;
    }
    qsort(names, (size_t)count, sizeof(names[0]), cmp_str);
    int index = -1;
    for (int i = 0; i < count; i++) {
        if (strcmp(names[i], wallpaper_name) == 0) index = i;
        char base[128];
        copy_str(base, sizeof(base), names[i]);
        char *dot = strrchr(base, '.');
        if (dot) *dot = 0;
        if (strcmp(base, wallpaper_name) == 0) index = i;
    }
    for (int step = 1; step <= count; step++) {
        const char *candidate = names[(index + step) % count];
        if (load_wallpaper_named(candidate) == 0) {
            base_dirty = 1;
            persist_wallpaper(candidate);
            invalidate_full();
            return;
        }
    }
    show_toast("Failed to load wallpaper.");
}

static void parse_desktop_file(const char *path, const char *file) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    struct app_entry entry;
    memset(&entry, 0, sizeof(entry));
    copy_str(entry.file, sizeof(entry.file), file);
    copy_str(entry.icon, sizeof(entry.icon), "app");
    int in_entry = 1;
    int no_display = 0;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (!line[0] || line[0] == '#') continue;
        if (line[0] == '[') {
            in_entry = strcmp(line, "[Desktop Entry]") == 0;
            continue;
        }
        if (!in_entry) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        trim(line);
        trim(eq + 1);
        if (strcmp(line, "Name") == 0) {
            copy_str(entry.name, sizeof(entry.name), eq + 1);
        } else if (strcmp(line, "Exec") == 0) {
            copy_str(entry.exec, sizeof(entry.exec), eq + 1);
        } else if (strcmp(line, "Icon") == 0) {
            copy_str(entry.icon, sizeof(entry.icon), eq + 1);
        } else if (strcmp(line, "Comment") == 0) {
            copy_str(entry.comment, sizeof(entry.comment), eq + 1);
        } else if (strcmp(line, "NoDisplay") == 0) {
            no_display = strcmp(eq + 1, "true") == 0 || strcmp(eq + 1, "1") == 0;
        }
    }
    fclose(f);
    if (no_display || !entry.name[0] || !entry.exec[0]) return;
    for (int i = 0; i < app_count; i++) {
        if (strcmp(apps[i].file, entry.file) == 0) {
            apps[i] = entry;
            return;
        }
    }
    if (app_count < MAX_APPS) apps[app_count++] = entry;
}

static int cmp_app(const void *a, const void *b) {
    return strcasecmp(((const struct app_entry *)a)->name,
                      ((const struct app_entry *)b)->name);
}

static void load_apps_dir(const char *dir_path) {
    DIR *dir = opendir(dir_path);
    if (!dir) return;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        size_t n = strlen(ent->d_name);
        if (n <= 8 || strcmp(ent->d_name + n - 8, ".desktop") != 0) continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", dir_path, ent->d_name);
        parse_desktop_file(path, ent->d_name);
    }
    closedir(dir);
}

static void load_apps(void) {
    app_count = 0;
    load_apps_dir("/usr/share/applications");
    char path[512];
    snprintf(path, sizeof(path), "%s/Desktop", home_dir);
    load_apps_dir(path);
    qsort(apps, (size_t)app_count, sizeof(apps[0]), cmp_app);
}

static int split_exec(const char *exec, char *storage, size_t cap, char **argv, int max_argv) {
    copy_str(storage, cap, exec);
    int argc = 0;
    char *p = storage;
    while (*p && argc < max_argv - 1) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        argv[argc] = p;
        char *out = p;
        int quote = 0;
        while (*p && (quote || (*p != ' ' && *p != '\t'))) {
            if (quote) {
                if (*p == quote) {
                    quote = 0;
                    p++;
                } else if (*p == '\\' && p[1]) {
                    *out++ = p[1];
                    p += 2;
                } else {
                    *out++ = *p++;
                }
            } else if (*p == '"' || *p == '\'') {
                quote = *p++;
            } else if (*p == '\\' && p[1]) {
                *out++ = p[1];
                p += 2;
            } else {
                *out++ = *p++;
            }
        }
        if (*p) p++;
        *out = 0;
        if (argv[argc][0] == '%' && argv[argc][1] && !argv[argc][2]) continue;
        if (argv[argc][0]) argc++;
    }
    argv[argc] = NULL;
    return argc;
}

static void launch_app(const struct app_entry *app) {
    char storage[256];
    char *argv[24];
    int argc = split_exec(app->exec, storage, sizeof(storage), argv, 24);
    if (argc == 0) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Failed to launch %s: empty command", app->name);
        show_toast(msg);
        return;
    }
    int pipe_fds[2];
    if (pipe(pipe_fds) != 0) {
        pipe_fds[0] = -1;
        pipe_fds[1] = -1;
    } else {
        fcntl(pipe_fds[1], F_SETFD, FD_CLOEXEC);
        int flags = fcntl(pipe_fds[0], F_GETFL, 0);
        if (flags >= 0) fcntl(pipe_fds[0], F_SETFL, flags | O_NONBLOCK);
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (pipe_fds[0] >= 0) close(pipe_fds[0]);
        if (pipe_fds[1] >= 0) close(pipe_fds[1]);
        char msg[256];
        snprintf(msg, sizeof(msg), "Failed to launch %s: %s", app->name, strerror(errno));
        show_toast(msg);
        return;
    }
    if (pid == 0) {
        if (pipe_fds[0] >= 0) close(pipe_fds[0]);
        if (fb_fd >= 0) close(fb_fd);
        if (mouse_fd >= 0) close(mouse_fd);
        if (listen_fd >= 0) close(listen_fd);
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].used) close(clients[i].fd);
        }
        int null_fd = open("/dev/null", O_RDWR);
        if (null_fd >= 0) {
            dup2(null_fd, 0);
            dup2(null_fd, 1);
            dup2(null_fd, 2);
            if (null_fd > 2) close(null_fd);
        }
        setenv("PATH", "/bin:/usr/bin:/usr/apps", 0);
        execvp(argv[0], argv);
        int saved = errno;
        if (pipe_fds[1] >= 0) {
            ssize_t ignored = write(pipe_fds[1], &saved, sizeof(saved));
            (void)ignored;
        }
        _exit(127);
    }
    if (pipe_fds[1] >= 0) close(pipe_fds[1]);
    for (int i = 0; i < MAX_LAUNCHES; i++) {
        if (!launches[i].used) {
            launches[i].used = 1;
            launches[i].pid = pid;
            launches[i].pipe_fd = pipe_fds[0];
            copy_str(launches[i].name, sizeof(launches[i].name), app->name);
            return;
        }
    }
    if (pipe_fds[0] >= 0) close(pipe_fds[0]);
}

static void poll_launches(void) {
    for (int i = 0; i < MAX_LAUNCHES; i++) {
        if (!launches[i].used || launches[i].pipe_fd < 0) continue;
        int err = 0;
        ssize_t n = read(launches[i].pipe_fd, &err, sizeof(err));
        if (n == (ssize_t)sizeof(err)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Failed to launch %s: %s", launches[i].name,
                     strerror(err));
            show_toast(msg);
            close(launches[i].pipe_fd);
            launches[i].used = 0;
        } else if (n == 0) {
            close(launches[i].pipe_fd);
            launches[i].used = 0;
        }
    }
    int status;
    while (waitpid(-1, &status, WNOHANG) > 0) {
    }
}

static int window_outer_w(const struct window *win) {
    return win->cw + WIN_PAD * 2;
}

static int window_outer_h(const struct window *win) {
    return win->ch + TITLE_H + WIN_PAD;
}

static int window_content_x(const struct window *win) {
    return win->x + WIN_PAD;
}

static int window_content_y(const struct window *win) {
    return win->y + TITLE_H;
}

static struct window *find_window(struct client *client, uint32_t id) {
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (windows[i].used && windows[i].id == id && windows[i].client == client) {
            return &windows[i];
        }
    }
    return NULL;
}

static int send_msg(struct client *client, uint16_t type, uint32_t window, int a, int b, int c,
                    int d, int e, const char *text) {
    struct gui_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.magic = GUI_MAGIC;
    msg.version = GUI_PROTOCOL_VERSION;
    msg.type = type;
    msg.window = window;
    msg.a = a;
    msg.b = b;
    msg.c = c;
    msg.d = d;
    msg.e = e;
    if (text) copy_str(msg.text, sizeof(msg.text), text);
    ssize_t n = ipc_send(client->fd, &msg, sizeof(msg), IPC_MSG_DONTWAIT);
    return n == (ssize_t)sizeof(msg) ? 0 : -1;
}

static void destroy_window(struct window *win);
static void disconnect_client(struct client *client);
static void update_focus(void);

static void set_focused(struct window *win) {
    if (focused_window == win) return;
    struct window *old = focused_window;
    focused_window = win;
    if (old && old->used) {
        send_msg(old->client, GUI_EVENT_FOCUS, old->id, 0, 0, 0, 0, 0, NULL);
        invalidate_window_title(old);
        invalidate_rect(old->x - 4, old->y - 4, old->cw + WIN_PAD * 2 + 8,
                        old->ch + TITLE_H + WIN_PAD + 8);
    }
    if (win && win->used) {
        send_msg(win->client, GUI_EVENT_FOCUS, win->id, 1, 0, 0, 0, 0, NULL);
        invalidate_window_title(win);
        invalidate_rect(win->x - 4, win->y - 4, win->cw + WIN_PAD * 2 + 8,
                        win->ch + TITLE_H + WIN_PAD + 8);
    }
    invalidate_taskbar();
}

static void update_focus(void) {
    struct window *best = NULL;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!windows[i].used || windows[i].minimized) continue;
        if (!best || windows[i].z > best->z) best = &windows[i];
    }
    set_focused(best);
}

static void raise_window(struct window *win) {
    win->z = next_z++;
    win->minimized = 0;
    set_focused(win);
    invalidate_window(win);
}

static void destroy_window(struct window *win) {
    if (!win || !win->used) return;
    invalidate_window(win);
    if (drag_window == win) drag_window = NULL;
    if (press_window == win) press_window = NULL;
    if (hover_button_window == win) hover_button_window = NULL;
    if (focused_window == win) focused_window = NULL;
    free(win->content);
    free(win->img_buf);
    memset(win, 0, sizeof(*win));
    update_focus();
    invalidate_rect(0, screen_h - TASKBAR_H, screen_w, TASKBAR_H);
}

static void disconnect_client(struct client *client) {
    if (!client || !client->used) return;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (windows[i].used && windows[i].client == client) destroy_window(&windows[i]);
    }
    close(client->fd);
    memset(client, 0, sizeof(*client));
    client->fd = -1;
    update_focus();
}

static struct window *create_window(struct client *client, int cw, int ch, const char *title) {
    struct window *win = NULL;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!windows[i].used) {
            win = &windows[i];
            break;
        }
    }
    if (!win) return NULL;
    memset(win, 0, sizeof(*win));
    win->cw = clampi(cw, 120, mini(MAX_CONTENT_W, screen_w - WIN_PAD * 2 - 16));
    win->ch = clampi(ch, 80, mini(MAX_CONTENT_H, screen_h - TASKBAR_H - TITLE_H - WIN_PAD - 16));
    win->content = malloc((size_t)win->cw * (size_t)win->ch * sizeof(uint32_t));
    if (!win->content) {
        memset(win, 0, sizeof(*win));
        return NULL;
    }
    for (int i = 0; i < win->cw * win->ch; i++) win->content[i] = 0xf2f4f8u;
    win->used = 1;
    win->id = next_window_id++;
    if (next_window_id == 0) next_window_id = 1;
    win->client = client;
    int cascade = (int)(win->id % 8) * 28;
    win->x = clampi((screen_w - window_outer_w(win)) / 2 + cascade - 84, 0,
                    maxi(0, screen_w - window_outer_w(win)));
    win->y = clampi((screen_h - TASKBAR_H - window_outer_h(win)) / 2 + cascade - 84, 0,
                    maxi(0, screen_h - TASKBAR_H - window_outer_h(win)));
    win->z = next_z++;
    win->focused_widget = -1;
    copy_str(win->icon, sizeof(win->icon), "app");
    if (title && title[0]) {
        copy_str(win->title, sizeof(win->title), title);
    } else if (client->name[0]) {
        copy_str(win->title, sizeof(win->title), client->name);
    } else {
        copy_str(win->title, sizeof(win->title), "Window");
    }
    set_focused(win);
    invalidate_window(win);
    return win;
}

static struct widget *find_widget(struct window *win, int id) {
    for (int i = 0; i < MAX_WIDGETS; i++) {
        if (win->widgets[i].used && win->widgets[i].id == id) return &win->widgets[i];
    }
    return NULL;
}

static void send_widget_text(struct window *win, struct widget *widget, int enter) {
    send_msg(win->client, enter ? GUI_EVENT_TEXT_ENTER : GUI_EVENT_TEXT, win->id, widget->id,
             0, 0, 0, 0, widget->text);
}

static void mark_window_damage(struct window *win, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    struct rect r;
    r.x = clampi(x, 0, win->cw);
    r.y = clampi(y, 0, win->ch);
    r.w = clampi(x + w, 0, win->cw) - r.x;
    r.h = clampi(y + h, 0, win->ch) - r.y;
    if (r.w <= 0 || r.h <= 0) return;
    if (!win->damage_valid) {
        win->damage = r;
        win->damage_valid = 1;
    } else {
        win->damage = rect_union(win->damage, r);
    }
}

static struct canvas window_canvas(struct window *win) {
    struct canvas c;
    c.px = win->content;
    c.w = win->cw;
    c.h = win->ch;
    c.stride = win->cw;
    canvas_full_clip(&c);
    return c;
}

static int handle_single_message(struct client *client, const uint8_t *buf, ssize_t size) {
    if (size < (ssize_t)sizeof(struct gui_msg)) return -1;
    struct gui_msg msg;
    memcpy(&msg, buf, sizeof(msg));
    if (msg.magic != GUI_MAGIC || msg.version != GUI_PROTOCOL_VERSION) return -1;
    if (msg.type < GUI_HELLO || msg.type > GUI_SYNC) return -1;
    if (msg.type != GUI_IMAGE_DATA && size != (ssize_t)sizeof(struct gui_msg)) return -1;
    char text[128];
    sanitize_text(text, sizeof(text), msg.text, sizeof(msg.text));
    if (!client->hello && msg.type != GUI_HELLO) return -1;
    if (msg.type == GUI_HELLO) {
        if (client->hello) return -1;
        client->hello = 1;
        copy_str(client->name, sizeof(client->name), text[0] ? text : "Application");
        send_msg(client, GUI_WELCOME, 0, screen_w, screen_h, 0, 0, 0, NULL);
        return 0;
    }
    if (msg.type == GUI_SYNC) {
        client->sync_pending = 1;
        return 0;
    }
    if (msg.type == GUI_CREATE_WINDOW) {
        if (msg.a <= 0 || msg.b <= 0) return -1;
        struct window *win = create_window(client, msg.a, msg.b, text);
        if (!win) return -1;
        send_msg(client, GUI_WINDOW_CREATED, win->id, win->cw, win->ch, 0, 0, 0, NULL);
        return 0;
    }
    struct window *win = find_window(client, msg.window);
    if (!win) return -1;
    struct canvas c = window_canvas(win);
    switch (msg.type) {
    case GUI_SET_ICON:
        copy_str(win->icon, sizeof(win->icon), text[0] ? text : "app");
        invalidate_window_title(win);
        invalidate_taskbar();
        break;
    case GUI_DESTROY_WINDOW:
        destroy_window(win);
        break;
    case GUI_SET_TITLE:
        copy_str(win->title, sizeof(win->title), text[0] ? text : "Window");
        invalidate_window_title(win);
        invalidate_taskbar();
        break;
    case GUI_CLEAR:
        fill_rect(&c, 0, 0, win->cw, win->ch, msg.color);
        mark_window_damage(win, 0, 0, win->cw, win->ch);
        break;
    case GUI_FILL_RECT:
        if (msg.c < 0 || msg.d < 0) return -1;
        fill_rect(&c, msg.a, msg.b, msg.c, msg.d, msg.color);
        mark_window_damage(win, msg.a, msg.b, msg.c, msg.d);
        break;
    case GUI_ROUND_RECT:
        if (msg.c < 0 || msg.d < 0 || msg.e < 0) return -1;
        round_rect(&c, msg.a, msg.b, msg.c, msg.d, msg.e, msg.color);
        if (msg.color2 != 0) {
            round_rect_border(&c, msg.a, msg.b, msg.c, msg.d, msg.e, msg.color2);
        }
        mark_window_damage(win, msg.a, msg.b, msg.c, msg.d);
        break;
    case GUI_LINE:
        draw_line(&c, msg.a, msg.b, msg.c, msg.d, msg.color);
        mark_window_damage(win, mini(msg.a, msg.c), mini(msg.b, msg.d),
                           abs(msg.c - msg.a) + 1, abs(msg.d - msg.b) + 1);
        break;
    case GUI_CIRCLE:
        if (msg.c < 0 || msg.c > 2000) return -1;
        draw_circle(&c, msg.a, msg.b, msg.c, msg.d != 0, msg.color);
        mark_window_damage(win, msg.a - msg.c, msg.b - msg.c, msg.c * 2 + 1,
                           msg.c * 2 + 1);
        break;
    case GUI_TEXT:
        if (msg.c < 1 || msg.c > 4) return -1;
        draw_text(&c, msg.a, msg.b, text, msg.c, msg.color);
        mark_window_damage(win, msg.a, msg.b, text_width(text, msg.c), 16 * msg.c);
        break;
    case GUI_PRESENT:
        if (win->damage_valid) {
            invalidate_rect(window_content_x(win) + win->damage.x,
                            window_content_y(win) + win->damage.y, win->damage.w,
                            win->damage.h);
            win->damage_valid = 0;
        }
        break;
    case GUI_BUTTON:
    case GUI_TEXTBOX:
    case GUI_LABEL: {
        struct widget *widget = find_widget(win, msg.a);
        if (!widget) {
            for (int i = 0; i < MAX_WIDGETS; i++) {
                if (!win->widgets[i].used) {
                    widget = &win->widgets[i];
                    break;
                }
            }
        }
        if (!widget) return -1;
        int is_new = !widget->used || widget->type != msg.type;
        if (widget->used) invalidate_widget_rect(win, widget);
        memset(widget, 0, sizeof(*widget));
        widget->used = 1;
        widget->id = msg.a;
        widget->type = msg.type;
        widget->x = clampi(msg.b, -win->cw, win->cw);
        widget->y = clampi(msg.c, -win->ch, win->ch);
        if (msg.type == GUI_LABEL) {
            widget->w = clampi(text_width(text, 1), 8, win->cw);
            widget->h = 16;
            widget->color = msg.color ? msg.color : COL_BLACK;
        } else {
            if (msg.d <= 0 || msg.e <= 0) return -1;
            widget->w = clampi(msg.d, 16, win->cw);
            widget->h = clampi(msg.e, 16, win->ch);
            widget->color = msg.color;
        }
        copy_str(widget->text, sizeof(widget->text), text);
        widget->cursor = (int)strlen(widget->text);
        if (is_new && win->focused_widget == widget->id) win->focused_widget = -1;
        invalidate_widget_rect(win, widget);
        break;
    }
    case GUI_WIDGET_REMOVE: {
        struct widget *widget = find_widget(win, msg.a);
        if (widget) {
            invalidate_widget_rect(win, widget);
            if (win->focused_widget == msg.a) win->focused_widget = -1;
            memset(widget, 0, sizeof(*widget));
        }
        break;
    }
    case GUI_IMAGE_BEGIN:
        if (msg.c <= 0 || msg.d <= 0 || msg.c > MAX_CONTENT_W || msg.d > MAX_CONTENT_H) {
            return -1;
        }
        if (msg.e != msg.c * msg.d * 4) return -1;
        if (msg.e > win->img_capacity) {
            uint8_t *buf = realloc(win->img_buf, (size_t)msg.e);
            if (!buf) return -1;
            win->img_buf = buf;
            win->img_capacity = msg.e;
        }
        win->img_active = 1;
        win->img_x = msg.a;
        win->img_y = msg.b;
        win->img_w = msg.c;
        win->img_h = msg.d;
        win->img_total = msg.e;
        win->img_got = 0;
        break;
    case GUI_IMAGE_DATA: {
        if (!win->img_active) return -1;
        ssize_t chunk = size - (ssize_t)sizeof(struct gui_msg);
        if (chunk <= 0 || win->img_got + chunk > win->img_total) return -1;
        memcpy(win->img_buf + win->img_got, buf + sizeof(struct gui_msg), (size_t)chunk);
        win->img_got += (int)chunk;
        if (win->img_got == win->img_total) {
            for (int y = 0; y < win->img_h; y++) {
                for (int x = 0; x < win->img_w; x++) {
                    const uint8_t *p = &win->img_buf[(y * win->img_w + x) * 4];
                    uint32_t color = ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) |
                                     ((uint32_t)p[1] << 8) | (uint32_t)p[2];
                    if (p[3] != 0) put_px(&c, win->img_x + x, win->img_y + y, color);
                }
            }
            mark_window_damage(win, win->img_x, win->img_y, win->img_w, win->img_h);
            win->img_active = 0;
        }
        break;
    }
    default:
        return -1;
    }
    return 0;
}

static int handle_client_message(struct client *client, const uint8_t *buf, ssize_t size) {
    if (size < (ssize_t)sizeof(struct gui_msg)) return -1;
    struct gui_msg head;
    memcpy(&head, buf, sizeof(head));
    if (head.type != GUI_BATCH) return handle_single_message(client, buf, size);
    if (head.magic != GUI_MAGIC || head.version != GUI_PROTOCOL_VERSION) return -1;
    if (!client->hello) return -1;
    int count = head.a;
    if (count < 1 || count > GUI_BATCH_MAX_RECORDS) return -1;
    if (size != (ssize_t)(sizeof(struct gui_msg) +
                          (size_t)count * sizeof(struct gui_msg))) return -1;
    stat_batch_messages++;
    stat_batch_records += (unsigned long long)count;
    for (int i = 0; i < count; i++) {
        const uint8_t *record = buf + sizeof(struct gui_msg) +
                                (size_t)i * sizeof(struct gui_msg);
        struct gui_msg msg;
        memcpy(&msg, record, sizeof(msg));
        if (msg.type == GUI_HELLO || msg.type == GUI_CREATE_WINDOW ||
            msg.type == GUI_IMAGE_BEGIN || msg.type == GUI_IMAGE_DATA ||
            msg.type == GUI_BATCH || msg.type == GUI_SYNC) return -1;
        if (handle_single_message(client, record, (ssize_t)sizeof(struct gui_msg)) != 0)
            return -1;
        if (!client->used) return 0;
    }
    return 0;
}

static void service_client(struct client *client) {
    static uint8_t buf[16384];
    for (int i = 0; i < 512; i++) {
        ssize_t n = ipc_recv(client->fd, buf, sizeof(buf), IPC_MSG_DONTWAIT);
        if (n == 0) {
            disconnect_client(client);
            return;
        }
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return;
            disconnect_client(client);
            return;
        }
        if (handle_client_message(client, buf, n) != 0) {
            disconnect_client(client);
            return;
        }
        if (!client->used) return;
    }
}

static void accept_clients(void) {
    for (;;) {
        int fd = ipc_accept(listen_fd, IPC_NONBLOCK);
        if (fd < 0) return;
        struct client *slot = NULL;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (!clients[i].used) {
                slot = &clients[i];
                break;
            }
        }
        if (!slot) {
            close(fd);
            continue;
        }
        memset(slot, 0, sizeof(*slot));
        slot->used = 1;
        slot->fd = fd;
    }
}

static int desktop_rows(void) {
    int rows = (screen_h - TASKBAR_H - 24) / 108;
    return rows < 1 ? 1 : rows;
}

static struct rect desktop_icon_rect(int index) {
    int rows = desktop_rows();
    int col = index / rows;
    int row = index % rows;
    struct rect r = {14 + col * 100, 12 + row * 108, 92, 102};
    return r;
}

static struct rect start_button_rect(void) {
    struct rect r = {8, screen_h - TASKBAR_H + 6, 132, TASKBAR_H - 12};
    return r;
}

static int taskbar_window_count(void) {
    int count = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (windows[i].used) count++;
    }
    return count;
}

static struct window *taskbar_window_at(int index) {
    struct window *best = NULL;
    uint32_t last_id = 0;
    for (int n = 0; n <= index; n++) {
        best = NULL;
        for (int i = 0; i < MAX_WINDOWS; i++) {
            if (!windows[i].used || windows[i].id <= last_id) continue;
            if (!best || windows[i].id < best->id) best = &windows[i];
        }
        if (!best) return NULL;
        last_id = best->id;
    }
    return best;
}

static struct rect taskbar_button_rect(int index) {
    int count = maxi(1, taskbar_window_count());
    int avail = screen_w - 148 - 184;
    int bw = clampi(avail / count, 64, 190);
    struct rect r = {148 + index * (bw + 6), screen_h - TASKBAR_H + 6, bw, TASKBAR_H - 12};
    return r;
}

static int menu_visible_apps(void) {
    int max_panel = screen_h - TASKBAR_H - 16;
    int fixed = 54 + 14 + 2 * 42 + 16;
    int visible = (max_panel - fixed) / 46;
    if (visible > 9) visible = 9;
    if (visible < 1) visible = 1;
    return mini(app_count, visible);
}

static struct rect menu_rect(void) {
    int visible = menu_visible_apps();
    int h = 54 + visible * 46 + 14 + 2 * 42 + 16;
    struct rect r = {8, screen_h - TASKBAR_H - 8 - h, 340, h};
    return r;
}

static void invalidate_menu_area(void) {
    struct rect r = menu_rect();
    invalidate_rect(r.x - 8, r.y - 8, r.w + 16, r.h + 16);
    struct rect start = start_button_rect();
    invalidate_rect(start.x - 2, start.y - 2, start.w + 4, start.h + 4);
}

static int point_in_rect(int x, int y, struct rect r) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static void draw_desktop_icons(struct canvas *c) {
    for (int i = 0; i < app_count; i++) {
        struct rect r = desktop_icon_rect(i);
        if (r.x + r.w > screen_w) break;
        if (i == desktop_selected) {
            round_rect(c, r.x, r.y, r.w, r.h, 12, 0x552f6fedu);
            round_rect_border(c, r.x, r.y, r.w, r.h, 12, 0xaa9fc2ffu);
        }
        draw_icon_or_glyph(c, apps[i].icon, r.x + (r.w - 64) / 2, r.y + 4, 64, "J");
        const char *name = apps[i].name;
        if (text_width(name, 1) <= r.w - 4) {
            int tw = text_width(name, 1);
            draw_text(c, r.x + (r.w - tw) / 2 + 1, r.y + 72 + 1, name, 1, 0xaa000000u);
            draw_text(c, r.x + (r.w - tw) / 2, r.y + 72, name, 1, COL_WHITE);
        } else {
            char line1[64];
            char line2[64];
            copy_str(line1, sizeof(line1), name);
            line2[0] = 0;
            while (line1[0] && text_width(line1, 1) > r.w - 4) {
                char *space = strrchr(line1, ' ');
                if (space && space != line1) {
                    *space = 0;
                } else {
                    size_t n = strlen(line1);
                    line1[n - 1] = 0;
                }
            }
            size_t used = strlen(line1);
            const char *rest = name + used;
            while (*rest == ' ') rest++;
            copy_str(line2, sizeof(line2), rest);
            while (line2[0] && text_width(line2, 1) > r.w - 4) {
                size_t n = strlen(line2);
                line2[n - 1] = 0;
            }
            int tw1 = text_width(line1, 1);
            int tw2 = text_width(line2, 1);
            draw_text(c, r.x + (r.w - tw1) / 2 + 1, r.y + 70 + 1, line1, 1, 0xaa000000u);
            draw_text(c, r.x + (r.w - tw1) / 2, r.y + 70, line1, 1, COL_WHITE);
            if (line2[0]) {
                draw_text(c, r.x + (r.w - tw2) / 2 + 1, r.y + 86 + 1, line2, 1, 0xaa000000u);
                draw_text(c, r.x + (r.w - tw2) / 2, r.y + 86, line2, 1, COL_WHITE);
            }
        }
    }
}

static void draw_widget(struct canvas *c, struct window *win, struct widget *widget) {
    int x = window_content_x(win) + widget->x;
    int y = window_content_y(win) + widget->y;
    int saved_cx0 = c->cx0;
    int saved_cy0 = c->cy0;
    int saved_cx1 = c->cx1;
    int saved_cy1 = c->cy1;
    canvas_clip_intersect(c, window_content_x(win), window_content_y(win),
                          window_content_x(win) + win->cw,
                          window_content_y(win) + win->ch);
    if (c->cx0 >= c->cx1 || c->cy0 >= c->cy1) {
        c->cx0 = saved_cx0;
        c->cy0 = saved_cy0;
        c->cx1 = saved_cx1;
        c->cy1 = saved_cy1;
        return;
    }
    if (widget->type == GUI_BUTTON) {
        uint32_t top = widget->pressed ? 0x1d4fa3 : (widget->hover ? 0x4a86f5 : 0x2f6fed);
        uint32_t bottom = widget->pressed ? 0x2f6fed : (widget->hover ? 0x2f6fed : 0x1d4fa3);
        round_rect(c, x, y, widget->w, widget->h, 8, top);
        int clip_cx0 = c->cx0;
        int clip_cy0 = c->cy0;
        int clip_cx1 = c->cx1;
        int clip_cy1 = c->cy1;
        canvas_clip_intersect(c, x, y + widget->h / 2, x + widget->w, y + widget->h);
        round_rect(c, x, y, widget->w, widget->h, 8, bottom);
        c->cx0 = clip_cx0;
        c->cy0 = clip_cy0;
        c->cx1 = clip_cx1;
        c->cy1 = clip_cy1;
        if (win->focused_widget == widget->id) {
            round_rect_border(c, x - 2, y - 2, widget->w + 4, widget->h + 4, 10, 0x88ffffffu);
        }
        int tw = text_width(widget->text, 1);
        int tx = x + maxi(4, (widget->w - tw) / 2);
        int ty = y + maxi(0, (widget->h - 16) / 2) + (widget->pressed ? 1 : 0);
        draw_text_clipped(c, tx, ty, widget->w - 8, widget->text, 1, COL_WHITE);
    } else if (widget->type == GUI_TEXTBOX) {
        int focused = win->focused_widget == widget->id && focused_window == win;
        round_rect(c, x, y, widget->w, widget->h, 6, COL_WHITE);
        round_rect_border(c, x, y, widget->w, widget->h, 6,
                          focused ? COL_ACCENT : 0x9aa5b5u);
        int text_y = y + maxi(0, (widget->h - 16) / 2);
        int avail = widget->w - 14;
        int scroll = 0;
        int cursor_px = 0;
        for (int i = 0; i < widget->cursor && widget->text[i];) {
            int cp;
            i += utf8_decode(widget->text + i, &cp);
            cursor_px += 8;
        }
        if (cursor_px > avail) scroll = cursor_px - avail;
        int clip_cx0 = c->cx0;
        int clip_cy0 = c->cy0;
        int clip_cx1 = c->cx1;
        int clip_cy1 = c->cy1;
        canvas_clip_intersect(c, x + 4, y + 2, x + widget->w - 4, y + widget->h - 2);
        draw_text(c, x + 7 - scroll, text_y, widget->text, 1, 0x18202eu);
        if (focused && caret_on) {
            fill_rect(c, x + 7 + cursor_px - scroll, text_y + 1, 2, 14, COL_ACCENT);
        }
        c->cx0 = clip_cx0;
        c->cy0 = clip_cy0;
        c->cx1 = clip_cx1;
        c->cy1 = clip_cy1;
    } else if (widget->type == GUI_LABEL) {
        draw_text(c, x, y, widget->text, 1, widget->color);
    }
    c->cx0 = saved_cx0;
    c->cy0 = saved_cy0;
    c->cx1 = saved_cx1;
    c->cy1 = saved_cy1;
}

static void draw_window(struct canvas *c, struct window *win) {
    int ow = window_outer_w(win);
    int oh = window_outer_h(win);
    if (win->x + ow + 8 <= c->cx0 || win->x - 4 >= c->cx1 ||
        win->y + oh + 12 <= c->cy0 || win->y - 4 >= c->cy1) return;
    int focused = focused_window == win;
    round_rect_band(c, win->x + 5, win->y + 9, ow, oh, 12, 14, 0x38000000u);
    round_rect_band(c, win->x + 2, win->y + 5, ow, oh, 12, 10, 0x55000000u);
    round_rect_band(c, win->x, win->y, ow, oh, 10, WIN_PAD + 2,
                    focused ? 0xe8edf5u : 0xc9d1deu);
    int saved_cx0 = c->cx0;
    int saved_cy0 = c->cy0;
    int saved_cx1 = c->cx1;
    int saved_cy1 = c->cy1;
    canvas_clip_intersect(c, win->x, win->y, win->x + ow, win->y + TITLE_H);
    gradient_rect(c, win->x, win->y, ow, TITLE_H, focused ? 0x2f6fed : 0x6b7686,
                  focused ? 0x1d4fa3 : 0x4c5563, 255);
    c->cx0 = saved_cx0;
    c->cy0 = saved_cy0;
    c->cx1 = saved_cx1;
    c->cy1 = saved_cy1;
    draw_icon_or_glyph(c, win->icon, win->x + 8, win->y + 5, 24, "J");
    draw_text_clipped(c, win->x + 40, win->y + 9, ow - 40 - 72, win->title, 1, COL_WHITE);
    int btn_y = win->y + 5;
    int close_x = win->x + ow - 38;
    int min_x = close_x - 34;
    int hover_min = hover_button_window == win && hover_win_button == 1;
    int hover_close = hover_button_window == win && hover_win_button == 2;
    round_rect(c, min_x, btn_y, 30, 24, 7, hover_min ? 0x55ffffffu : 0x22ffffffu);
    fill_rect(c, min_x + 9, btn_y + 15, 12, 3, COL_WHITE);
    round_rect(c, close_x, btn_y, 30, 24, 7, hover_close ? 0xe81123u : 0x22ffffffu);
    draw_line(c, close_x + 10, btn_y + 7, close_x + 20, btn_y + 17, COL_WHITE);
    draw_line(c, close_x + 20, btn_y + 7, close_x + 10, btn_y + 17, COL_WHITE);
    int cx = window_content_x(win);
    int cy = window_content_y(win);
    int copy_x0 = maxi(cx, c->cx0);
    int copy_y0 = maxi(cy, c->cy0);
    int copy_x1 = mini(cx + win->cw, c->cx1);
    int copy_y1 = mini(cy + win->ch, c->cy1);
    for (int sy = copy_y0; sy < copy_y1; sy++) {
        memcpy(&c->px[sy * c->stride + copy_x0],
               &win->content[(sy - cy) * win->cw + (copy_x0 - cx)],
               (size_t)(copy_x1 - copy_x0) * sizeof(uint32_t));
    }
    for (int i = 0; i < MAX_WIDGETS; i++) {
        if (win->widgets[i].used) draw_widget(c, win, &win->widgets[i]);
    }
    round_rect_border(c, win->x, win->y, ow, oh, 10,
                      focused ? 0xaa9fc2ffu : 0x66707f8fu);
}

static void draw_taskbar(struct canvas *c) {
    int y = screen_h - TASKBAR_H;
    gradient_rect(c, 0, y, screen_w, TASKBAR_H, 0x232f45, 0x121a29, 238);
    fill_rect(c, 0, y, screen_w, 1, 0x66ffffffu);
    struct rect start = start_button_rect();
    round_rect(c, start.x, start.y, start.w, start.h, 9,
               menu_open ? COL_ACCENT : (start_hover ? 0x33455fu : 0x27334au));
    draw_icon_or_glyph(c, "start", start.x + 8, start.y + 3, 28, "J");
    draw_text(c, start.x + 44, start.y + 9, "Start", 1, COL_WHITE);
    int count = taskbar_window_count();
    for (int i = 0; i < count; i++) {
        struct window *win = taskbar_window_at(i);
        if (!win) continue;
        struct rect r = taskbar_button_rect(i);
        if (r.x + r.w > screen_w - 184) break;
        int active = focused_window == win && !win->minimized;
        uint32_t bg = active ? COL_ACCENT : (task_hover == i ? 0x33455fu : 0x27334au);
        if (win->minimized) bg = task_hover == i ? 0x2a3648u : 0x1e2838u;
        round_rect(c, r.x, r.y, r.w, r.h, 9, bg);
        draw_icon_or_glyph(c, win->icon, r.x + 6, r.y + 5, 24, "J");
        draw_text_clipped(c, r.x + 36, r.y + 9, r.w - 42, win->title, 1,
                          win->minimized ? COL_TEXT_DIM : COL_WHITE);
    }
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    static const char *const weekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    char clock_text[16];
    char date_text[32];
    snprintf(clock_text, sizeof(clock_text), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
    snprintf(date_text, sizeof(date_text), "%s %02d/%02d/%04d",
             weekdays[clampi(tmv.tm_wday, 0, 6)], tmv.tm_mday, tmv.tm_mon + 1,
             tmv.tm_year + 1900);
    int clock_w = text_width(clock_text, 1);
    int date_w = text_width(date_text, 1);
    draw_text(c, screen_w - 14 - clock_w, y + 5, clock_text, 1, COL_WHITE);
    draw_text(c, screen_w - 13 - clock_w, y + 5, clock_text, 1, COL_WHITE);
    draw_text(c, screen_w - 14 - date_w, y + 24, date_text, 1, COL_TEXT_DIM);
}

static void draw_menu(struct canvas *c) {
    struct rect r = menu_rect();
    round_rect(c, r.x + 4, r.y + 8, r.w, r.h, 14, 0x55000000u);
    round_rect(c, r.x, r.y, r.w, r.h, 14, 0x1c2433u);
    round_rect_border(c, r.x, r.y, r.w, r.h, 14, 0x55ffffffu);
    draw_icon_or_glyph(c, "start", r.x + 16, r.y + 11, 32, "J");
    draw_text(c, r.x + 58, r.y + 10, "JapOS", 2, COL_WHITE);
    draw_text(c, r.x + 58 + text_width("JapOS", 2) + 10, r.y + 24, "Desktop", 1, COL_TEXT_DIM);
    int visible = menu_visible_apps();
    int list_y = r.y + 54;
    for (int i = 0; i < visible; i++) {
        int index = menu_scroll + i;
        if (index >= app_count) break;
        int row_y = list_y + i * 46;
        if (menu_hover == index || menu_key_sel == index) {
            round_rect(c, r.x + 8, row_y + 2, r.w - 16, 42, 9, 0x33455fu);
        }
        draw_icon_or_glyph(c, apps[index].icon, r.x + 16, row_y + 7, 32, "J");
        draw_text_clipped(c, r.x + 58, row_y + 4, r.w - 70, apps[index].name, 1, COL_WHITE);
        if (apps[index].comment[0]) {
            draw_text_clipped(c, r.x + 58, row_y + 22, r.w - 70, apps[index].comment, 1,
                              COL_TEXT_DIM);
        }
    }
    if (app_count > visible) {
        int track_h = visible * 46;
        int thumb_h = maxi(24, track_h * visible / app_count);
        int thumb_y = list_y + (track_h - thumb_h) * menu_scroll /
                                   maxi(1, app_count - visible);
        round_rect(c, r.x + r.w - 10, thumb_y, 4, thumb_h, 2, 0x88ffffffu);
    }
    int sep_y = list_y + visible * 46 + 6;
    fill_rect(c, r.x + 14, sep_y, r.w - 28, 1, 0x44ffffffu);
    const char *labels[2] = {"Change wallpaper", "Exit window manager"};
    const char *icon_names[2] = {"wallpaper", "power"};
    for (int i = 0; i < 2; i++) {
        int item = app_count + i;
        int row_y = sep_y + 8 + i * 42;
        if (menu_hover == item || menu_key_sel == item) {
            round_rect(c, r.x + 8, row_y, r.w - 16, 38, 9,
                       i == 1 ? 0x5a2733u : 0x33455fu);
        }
        draw_icon_or_glyph(c, icon_names[i], r.x + 16, row_y + 5, 28, i == 1 ? "X" : "W");
        draw_text(c, r.x + 58, row_y + 11, labels[i], 1, COL_WHITE);
    }
}

static void draw_toast(struct canvas *c) {
    if (!toast_text[0] || now_ms() > toast_until_ms) return;
    int w = 360;
    int x = screen_w - w - 14;
    int y = screen_h - TASKBAR_H - 76;
    round_rect(c, x + 3, y + 5, w, 62, 12, 0x55000000u);
    round_rect(c, x, y, w, 62, 12, 0xf22a1f2eu);
    round_rect_border(c, x, y, w, 62, 12, 0x88ff9f9fu);
    draw_icon_or_glyph(c, "warning", x + 12, y + 15, 32, "!");
    char line1[64];
    char line2[128];
    copy_str(line1, sizeof(line1), toast_text);
    line2[0] = 0;
    while (line1[0] && text_width(line1, 1) > w - 64) {
        size_t n = strlen(line1);
        line1[n - 1] = 0;
    }
    if (strlen(line1) < strlen(toast_text)) {
        copy_str(line2, sizeof(line2), toast_text + strlen(line1));
        trim(line2);
    }
    draw_text_clipped(c, x + 56, y + 10, w - 64, line1, 1, COL_WHITE);
    if (line2[0]) draw_text_clipped(c, x + 56, y + 30, w - 64, line2, 1, COL_TEXT_DIM);
}

static void rebuild_base_layer(void) {
    if (!base_layer) return;
    memcpy(base_layer, wallpaper_px,
           (size_t)screen_w * (size_t)screen_h * sizeof(uint32_t));
    struct canvas c;
    c.px = base_layer;
    c.w = screen_w;
    c.h = screen_h;
    c.stride = screen_w;
    canvas_full_clip(&c);
    draw_desktop_icons(&c);
    base_dirty = 0;
}

static void compose_rect(struct rect r) {
    stat_compose_pixels += (unsigned long long)r.w * (unsigned long long)r.h;
    if (base_dirty) rebuild_base_layer();
    for (int y = r.y; y < r.y + r.h; y++) {
        memcpy(&backbuffer[y * screen_w + r.x], &base_layer[y * screen_w + r.x],
               (size_t)r.w * sizeof(uint32_t));
    }
    struct canvas *c = &screen_canvas;
    canvas_clip(c, r.x, r.y, r.x + r.w, r.y + r.h);
    int order[MAX_WINDOWS];
    int count = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (windows[i].used && !windows[i].minimized) order[count++] = i;
    }
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (windows[order[j]].z < windows[order[i]].z) {
                int tmp = order[i];
                order[i] = order[j];
                order[j] = tmp;
            }
        }
    }
    for (int i = 0; i < count; i++) draw_window(c, &windows[order[i]]);
    if (r.y + r.h > screen_h - TASKBAR_H) draw_taskbar(c);
    if (menu_open) {
        struct rect menu = menu_rect();
        if (rects_touch(r, menu)) draw_menu(c);
    }
    draw_toast(c);
    canvas_full_clip(c);
}

static void compose(void) {
    dirty_count = merge_rects(dirty, dirty_count);
    if (dirty_count == 0) {
        struct rect full = {0, 0, screen_w, screen_h};
        compose_rect(full);
    } else {
        for (int i = 0; i < dirty_count; i++) compose_rect(dirty[i]);
    }
    scene_dirty = 0;
}

static void blit_rect(struct rect r) {
    if (r.w <= 0 || r.h <= 0) return;
    stat_blit_rects++;
    stat_dirty_pixels += (unsigned long long)r.w * (unsigned long long)r.h;
    struct fb_blit blit;
    blit.x = r.x;
    blit.y = r.y;
    blit.width = (uint32_t)r.w;
    blit.height = (uint32_t)r.h;
    blit.src_pitch = (uint32_t)screen_w * 4u;
    blit.pixels = &backbuffer[r.y * screen_w + r.x];
    ioctl(fb_fd, FBIO_BLIT, &blit);
}

static const char *const cursor_shape[] = {
    "X           ",
    "XX          ",
    "XWX         ",
    "XWWX        ",
    "XWWWX       ",
    "XWWWWX      ",
    "XWWWWWX     ",
    "XWWWWWWX    ",
    "XWWWWWWWX   ",
    "XWWWWXXXXX  ",
    "XWWXWWX     ",
    "XWX XWWX    ",
    "XX  XWWX    ",
    "X    XWWX   ",
    "     XWWX   ",
    "      XWX   ",
    "      XX    ",
};

static int fallback_to_cpu(const char *reason);

static int gpu_write_rect(uint32_t handle, struct rect r, const uint32_t *pixels,
                          uint32_t pitch) {
    if (r.w <= 0 || r.h <= 0) return 0;
    struct gpu_buffer_io io;
    memset(&io, 0, sizeof(io));
    io.handle = handle;
    io.x = (uint32_t)r.x;
    io.y = (uint32_t)r.y;
    io.width = (uint32_t)r.w;
    io.height = (uint32_t)r.h;
    io.pitch = pitch;
    io.pixels = (void *)pixels;
    if (ioctl(gpu_fd, GPU_IOC_WRITE_BUFFER, &io) != 0) return -1;
    stat_gpu_writes++;
    stat_gpu_bytes += (unsigned long long)r.w * (unsigned long long)r.h * 4ULL;
    return 0;
}

static int gpu_flip_rect(uint32_t handle, struct rect r) {
    struct gpu_page_flip flip;
    memset(&flip, 0, sizeof(flip));
    flip.scanout_id = 0;
    flip.handle = handle;
    flip.x = (uint32_t)r.x;
    flip.y = (uint32_t)r.y;
    flip.width = (uint32_t)r.w;
    flip.height = (uint32_t)r.h;
    flip.flags = GPU_PAGE_FLIP_WAIT;
    if (ioctl(gpu_fd, GPU_IOC_PAGE_FLIP, &flip) != 0) return -1;
    stat_gpu_flips++;
    struct gpu_wait_fence wait;
    memset(&wait, 0, sizeof(wait));
    wait.fence = flip.fence;
    wait.timeout_ms = 1000;
    if (flip.fence && ioctl(gpu_fd, GPU_IOC_WAIT_FENCE, &wait) != 0) return -1;
    return 0;
}

static void gpu_add_damage(struct rect r) {
    for (int buffer = 0; buffer < 2; buffer++) {
        int merged = 0;
        for (int i = 0; i < gpu_damage_count[buffer]; i++) {
            if (rects_touch(gpu_damage[buffer][i], r)) {
                gpu_damage[buffer][i] = rect_union(gpu_damage[buffer][i], r);
                merged = 1;
                break;
            }
        }
        if (merged) continue;
        if (gpu_damage_count[buffer] >= MAX_DIRTY) {
            gpu_damage[buffer][0].x = 0;
            gpu_damage[buffer][0].y = 0;
            gpu_damage[buffer][0].w = screen_w;
            gpu_damage[buffer][0].h = screen_h;
            gpu_damage_count[buffer] = 1;
        } else {
            gpu_damage[buffer][gpu_damage_count[buffer]++] = r;
        }
    }
}

static int gpu_present_dirty(void) {
    for (int i = 0; i < dirty_count; i++) gpu_add_damage(dirty[i]);
    int target = gpu_front == 0 ? 1 : 0;
    int count = merge_rects(gpu_damage[target], gpu_damage_count[target]);
    gpu_damage_count[target] = count;
    if (count == 0) return 0;
    struct rect bounds = gpu_damage[target][0];
    for (int i = 0; i < count; i++) {
        struct rect r = gpu_damage[target][i];
        bounds = rect_union(bounds, r);
        stat_blit_rects++;
        stat_dirty_pixels += (unsigned long long)r.w * (unsigned long long)r.h;
        if (gpu_write_rect(gpu_buffers[target], r,
                           &backbuffer[r.y * screen_w + r.x],
                           (uint32_t)screen_w * 4u) != 0) return -1;
    }
    if (gpu_flip_rect(gpu_buffers[target], bounds) != 0) return -1;
    gpu_front = target;
    gpu_damage_count[target] = 0;
    return 0;
}

static void gpu_shutdown(void) {
    if (gpu_fd < 0) return;
    if (gpu_active) {
        struct gpu_set_cursor cursor;
        memset(&cursor, 0, sizeof(cursor));
        cursor.scanout_id = 0;
        cursor.enabled = 0;
        ioctl(gpu_fd, GPU_IOC_SET_CURSOR, &cursor);
        struct gpu_set_scanout scanout;
        memset(&scanout, 0, sizeof(scanout));
        scanout.scanout_id = 0;
        scanout.handle = 0;
        ioctl(gpu_fd, GPU_IOC_SET_SCANOUT, &scanout);
        if (gpu_cursor_buffer) {
            struct gpu_destroy_buffer destroy;
            memset(&destroy, 0, sizeof(destroy));
            destroy.handle = gpu_cursor_buffer;
            ioctl(gpu_fd, GPU_IOC_DESTROY_BUFFER, &destroy);
        }
        for (int i = 0; i < 2; i++) {
            if (!gpu_buffers[i]) continue;
            struct gpu_destroy_buffer destroy;
            memset(&destroy, 0, sizeof(destroy));
            destroy.handle = gpu_buffers[i];
            ioctl(gpu_fd, GPU_IOC_DESTROY_BUFFER, &destroy);
        }
        ioctl(gpu_fd, GPU_IOC_DROP_MASTER, NULL);
    }
    close(gpu_fd);
    gpu_fd = -1;
    gpu_active = 0;
    gpu_hw_cursor = 0;
    gpu_buffers[0] = 0;
    gpu_buffers[1] = 0;
    gpu_cursor_buffer = 0;
    gpu_front = -1;
    gpu_damage_count[0] = 0;
    gpu_damage_count[1] = 0;
}

static int gpu_try_init(char *reason, size_t reason_cap) {
    gpu_front = -1;
    if (force_cpu) {
        copy_str(reason, reason_cap, "forced CPU path");
        return -1;
    }
    gpu_fd = open("/dev/gpu0", O_RDWR);
    if (gpu_fd < 0) {
        snprintf(reason, reason_cap, "cannot open /dev/gpu0: %s", strerror(errno));
        return -1;
    }
    struct gpu_info info;
    memset(&info, 0, sizeof(info));
    if (ioctl(gpu_fd, GPU_IOC_GET_INFO, &info) != 0) {
        snprintf(reason, reason_cap, "GPU query failed: %s", strerror(errno));
        close(gpu_fd);
        gpu_fd = -1;
        return -1;
    }
    if (!info.present) {
        copy_str(reason, reason_cap, "no VirtioGPU device");
        close(gpu_fd);
        gpu_fd = -1;
        return -1;
    }
    if (info.preferred_width < 320 || info.preferred_height < 240 ||
        info.preferred_width > 4096 || info.preferred_height > 4096 ||
        info.scanout_count == 0) {
        copy_str(reason, reason_cap, "unsupported VirtioGPU mode");
        close(gpu_fd);
        gpu_fd = -1;
        return -1;
    }
    if (ioctl(gpu_fd, GPU_IOC_SET_MASTER, NULL) != 0) {
        snprintf(reason, reason_cap, "GPU master unavailable: %s", strerror(errno));
        close(gpu_fd);
        gpu_fd = -1;
        return -1;
    }
    gpu_active = 1;
    screen_w = (int)info.preferred_width;
    screen_h = (int)info.preferred_height;
    for (int i = 0; i < 2; i++) {
        struct gpu_create_buffer create;
        memset(&create, 0, sizeof(create));
        create.width = (uint32_t)screen_w;
        create.height = (uint32_t)screen_h;
        create.format = GPU_FORMAT_XRGB8888;
        create.flags = GPU_BUFFER_SCANOUT;
        if (ioctl(gpu_fd, GPU_IOC_CREATE_BUFFER, &create) != 0) {
            snprintf(reason, reason_cap, "GPU buffer creation failed: %s",
                     strerror(errno));
            gpu_shutdown();
            return -1;
        }
        gpu_buffers[i] = create.handle;
    }
    if (info.features & GPU_FEATURE_HARDWARE_CURSOR) {
        struct gpu_create_buffer create;
        memset(&create, 0, sizeof(create));
        create.width = 64;
        create.height = 64;
        create.format = GPU_FORMAT_ARGB8888;
        create.flags = GPU_BUFFER_CURSOR;
        if (ioctl(gpu_fd, GPU_IOC_CREATE_BUFFER, &create) == 0) {
            gpu_cursor_buffer = create.handle;
            static uint32_t cursor_pixels[64 * 64];
            memset(cursor_pixels, 0, sizeof(cursor_pixels));
            struct canvas c;
            c.px = cursor_pixels;
            c.w = 64;
            c.h = 64;
            c.stride = 64;
            canvas_full_clip(&c);
            for (int row = 0; row < 17; row++) {
                for (int col = 0; cursor_shape[row][col]; col++) {
                    if (cursor_shape[row][col] == 'X')
                        cursor_pixels[(row + 1) * 64 + col + 1] = 0x66000000u;
                }
            }
            for (int row = 0; row < 17; row++) {
                for (int col = 0; cursor_shape[row][col]; col++) {
                    if (cursor_shape[row][col] == 'X')
                        cursor_pixels[row * 64 + col] = 0xff000000u;
                    if (cursor_shape[row][col] == 'W')
                        cursor_pixels[row * 64 + col] = 0xffffffffu;
                }
            }
            struct rect full = {0, 0, 64, 64};
            if (gpu_write_rect(gpu_cursor_buffer, full, cursor_pixels, 64 * 4u) == 0) {
                struct gpu_set_cursor cursor;
                memset(&cursor, 0, sizeof(cursor));
                cursor.scanout_id = 0;
                cursor.handle = gpu_cursor_buffer;
                cursor.x = screen_w / 2;
                cursor.y = screen_h / 2;
                cursor.hot_x = 0;
                cursor.hot_y = 0;
                cursor.enabled = 1;
                if (ioctl(gpu_fd, GPU_IOC_SET_CURSOR, &cursor) == 0)
                    gpu_hw_cursor = 1;
            }
        }
    }
    return 0;
}

static int draw_cursor_patch(void) {
    int w = 16;
    int h = 20;
    int x = clampi(cursor_x, 0, screen_w - 1);
    int y = clampi(cursor_y, 0, screen_h - 1);
    static uint32_t patch[16 * 20];
    int pw = mini(w, screen_w - x);
    int ph = mini(h, screen_h - y);
    for (int yy = 0; yy < ph; yy++) {
        for (int xx = 0; xx < pw; xx++) {
            patch[yy * w + xx] = backbuffer[(y + yy) * screen_w + x + xx];
        }
    }
    struct canvas c;
    c.px = patch;
    c.w = w;
    c.h = h;
    c.stride = w;
    canvas_full_clip(&c);
    for (int row = 0; row < 17; row++) {
        for (int col = 0; cursor_shape[row][col]; col++) {
            if (cursor_shape[row][col] == 'X') put_px(&c, col + 1, row + 1, 0x66000000u);
        }
    }
    for (int row = 0; row < 17; row++) {
        for (int col = 0; cursor_shape[row][col]; col++) {
            if (cursor_shape[row][col] == 'X') put_px(&c, col, row, COL_BLACK);
            if (cursor_shape[row][col] == 'W') put_px(&c, col, row, COL_WHITE);
        }
    }
    if (gpu_active) {
        struct rect r = {x, y, pw, ph};
        if (gpu_front < 0 || gpu_write_rect(gpu_buffers[gpu_front], r, patch,
                                            (uint32_t)w * 4u) != 0 ||
            gpu_flip_rect(gpu_buffers[gpu_front], r) != 0) return -1;
        gpu_add_damage(r);
    } else {
        struct fb_blit blit;
        blit.x = x;
        blit.y = y;
        blit.width = (uint32_t)pw;
        blit.height = (uint32_t)ph;
        blit.src_pitch = (uint32_t)w * 4u;
        blit.pixels = patch;
        ioctl(fb_fd, FBIO_BLIT, &blit);
    }
    cursor_drawn_x = x;
    cursor_drawn_y = y;
    return 0;
}

static void present(void) {
    int cursor_moved = cursor_x != cursor_drawn_x || cursor_y != cursor_drawn_y;
    if (!scene_dirty && dirty_count == 0 && !cursor_moved) return;
    unsigned long long present_start = now_ns();
    if (scene_dirty) {
        unsigned long long compose_start = now_ns();
        compose();
        stat_compose_calls++;
        stat_compose_ns += now_ns() - compose_start;
    } else {
        dirty_count = merge_rects(dirty, dirty_count);
    }
    int failed = 0;
    if (gpu_active) {
        if (dirty_count > 0 && gpu_present_dirty() != 0) failed = 1;
        if (!failed && gpu_hw_cursor && cursor_moved) {
            struct gpu_move_cursor move;
            memset(&move, 0, sizeof(move));
            move.scanout_id = 0;
            move.x = clampi(cursor_x, 0, screen_w - 1);
            move.y = clampi(cursor_y, 0, screen_h - 1);
            if (ioctl(gpu_fd, GPU_IOC_MOVE_CURSOR, &move) != 0) {
                gpu_hw_cursor = 0;
                fprintf(stderr, "ui: hardware cursor failed, using software cursor\n");
                cursor_drawn_x = -100;
                cursor_drawn_y = -100;
                cursor_moved = 1;
            } else {
                cursor_drawn_x = move.x;
                cursor_drawn_y = move.y;
            }
        }
        if (!failed && !gpu_hw_cursor) {
            if (cursor_moved && cursor_drawn_x >= 0) {
                struct rect old = {cursor_drawn_x, cursor_drawn_y, 16, 20};
                old.w = mini(old.w, screen_w - old.x);
                old.h = mini(old.h, screen_h - old.y);
                if (old.w > 0 && old.h > 0 && gpu_front >= 0) {
                    if (gpu_write_rect(gpu_buffers[gpu_front], old,
                                       &backbuffer[old.y * screen_w + old.x],
                                       (uint32_t)screen_w * 4u) != 0 ||
                        gpu_flip_rect(gpu_buffers[gpu_front], old) != 0) failed = 1;
                    gpu_add_damage(old);
                }
            }
            if (!failed && draw_cursor_patch() != 0) failed = 1;
        }
    } else {
        for (int i = 0; i < dirty_count; i++) blit_rect(dirty[i]);
        if (cursor_moved && cursor_drawn_x >= 0) {
            struct rect old = {cursor_drawn_x, cursor_drawn_y, 16, 20};
            old.x = clampi(old.x, 0, screen_w);
            old.y = clampi(old.y, 0, screen_h);
            old.w = mini(old.w, screen_w - old.x);
            old.h = mini(old.h, screen_h - old.y);
            blit_rect(old);
        }
        draw_cursor_patch();
    }
    dirty_count = 0;
    if (cursor_moved) stat_cursor_moves++;
    stat_presents++;
    stat_present_ns += now_ns() - present_start;
    if (failed) fallback_to_cpu("GPU presentation failed");
}

static struct window *window_at(int x, int y) {
    struct window *best = NULL;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!windows[i].used || windows[i].minimized) continue;
        struct rect r = {windows[i].x, windows[i].y, window_outer_w(&windows[i]),
                         window_outer_h(&windows[i])};
        if (point_in_rect(x, y, r) && (!best || windows[i].z > best->z)) best = &windows[i];
    }
    return best;
}

static int menu_item_at(int x, int y) {
    if (!menu_open) return -1;
    struct rect r = menu_rect();
    if (!point_in_rect(x, y, r)) return -2;
    int visible = menu_visible_apps();
    int list_y = r.y + 54;
    for (int i = 0; i < visible; i++) {
        struct rect row = {r.x + 8, list_y + i * 46 + 2, r.w - 16, 42};
        if (point_in_rect(x, y, row)) return menu_scroll + i;
    }
    int sep_y = list_y + visible * 46 + 6;
    for (int i = 0; i < 2; i++) {
        struct rect row = {r.x + 8, sep_y + 8 + i * 42, r.w - 16, 38};
        if (point_in_rect(x, y, row)) return app_count + i;
    }
    return -1;
}

static void activate_menu_item(int item) {
    if (item >= 0 && item < app_count) {
        invalidate_menu_area();
        menu_open = 0;
        launch_app(&apps[item]);
    } else if (item == app_count) {
        invalidate_menu_area();
        menu_open = 0;
        cycle_wallpaper();
    } else if (item == app_count + 1) {
        quit_flag = 1;
    }
}

static void send_mouse_event(struct window *win, int x, int y, int buttons, int wheel,
                             int kind) {
    send_msg(win->client, GUI_EVENT_MOUSE, win->id, x - window_content_x(win),
             y - window_content_y(win), buttons, wheel, kind, NULL);
}

static struct widget *widget_at(struct window *win, int x, int y) {
    int cx = x - window_content_x(win);
    int cy = y - window_content_y(win);
    struct widget *best = NULL;
    for (int i = 0; i < MAX_WIDGETS; i++) {
        struct widget *widget = &win->widgets[i];
        if (!widget->used || widget->type == GUI_LABEL) continue;
        if (cx >= widget->x && cx < widget->x + widget->w && cy >= widget->y &&
            cy < widget->y + widget->h) {
            best = widget;
        }
    }
    return best;
}

static void update_hover(int x, int y) {
    int new_start = point_in_rect(x, y, start_button_rect());
    if (new_start != start_hover) {
        start_hover = new_start;
        struct rect r = start_button_rect();
        invalidate_rect(r.x - 2, r.y - 2, r.w + 4, r.h + 4);
    }
    int new_task = -1;
    if (y >= screen_h - TASKBAR_H) {
        int count = taskbar_window_count();
        for (int i = 0; i < count; i++) {
            if (point_in_rect(x, y, taskbar_button_rect(i))) new_task = i;
        }
    }
    if (new_task != task_hover) {
        if (task_hover >= 0) {
            struct rect r = taskbar_button_rect(task_hover);
            invalidate_rect(r.x - 2, r.y - 2, r.w + 4, r.h + 4);
        }
        task_hover = new_task;
        if (task_hover >= 0) {
            struct rect r = taskbar_button_rect(task_hover);
            invalidate_rect(r.x - 2, r.y - 2, r.w + 4, r.h + 4);
        }
    }
    if (menu_open) {
        int item = menu_item_at(x, y);
        int new_hover = item >= 0 ? item : -1;
        if (new_hover != menu_hover) {
            menu_hover = new_hover;
            struct rect r = menu_rect();
            invalidate_rect(r.x - 8, r.y - 8, r.w + 16, r.h + 16);
        }
    }
    struct window *win = window_at(x, y);
    int new_button = 0;
    struct window *new_button_win = NULL;
    if (win && y < win->y + TITLE_H) {
        int ow = window_outer_w(win);
        struct rect close_r = {win->x + ow - 38, win->y + 5, 30, 24};
        struct rect min_r = {win->x + ow - 72, win->y + 5, 30, 24};
        if (point_in_rect(x, y, close_r)) {
            new_button = 2;
            new_button_win = win;
        } else if (point_in_rect(x, y, min_r)) {
            new_button = 1;
            new_button_win = win;
        }
    }
    if (new_button != hover_win_button || new_button_win != hover_button_window) {
        if (hover_button_window) invalidate_window_title(hover_button_window);
        hover_win_button = new_button;
        hover_button_window = new_button_win;
        if (new_button_win) invalidate_window_title(new_button_win);
    }
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!windows[i].used) continue;
        for (int j = 0; j < MAX_WIDGETS; j++) {
            struct widget *widget = &windows[i].widgets[j];
            if (!widget->used || widget->type != GUI_BUTTON) continue;
            int hover = &windows[i] == win && widget_at(win, x, y) == widget;
            if (hover != widget->hover) {
                widget->hover = hover;
                invalidate_rect(window_content_x(&windows[i]) + widget->x,
                                window_content_y(&windows[i]) + widget->y, widget->w,
                                widget->h);
            }
        }
    }
}

static void handle_mouse(int x, int y, uint32_t buttons, int wheel) {
    x = clampi(x, 0, screen_w - 1);
    y = clampi(y, 0, screen_h - 1);
    int moved = x != cursor_x || y != cursor_y;
    cursor_x = x;
    cursor_y = y;
    uint32_t pressed = buttons & ~mouse_buttons;
    uint32_t released = mouse_buttons & ~buttons;
    int left_down = (pressed & MOUSE_BUTTON_LEFT) != 0;
    int left_up = (released & MOUSE_BUTTON_LEFT) != 0;
    mouse_buttons = buttons;
    if (drag_window) {
        if (buttons & MOUSE_BUTTON_LEFT) {
            int old_x = drag_window->x;
            int old_y = drag_window->y;
            drag_window->x = clampi(x - drag_dx, -window_outer_w(drag_window) + 80,
                                    screen_w - 80);
            drag_window->y = clampi(y - drag_dy, 0, screen_h - TASKBAR_H - 24);
            if (drag_window->x != old_x || drag_window->y != old_y) {
                invalidate_rect(mini(old_x, drag_window->x) - 16,
                                mini(old_y, drag_window->y) - 8,
                                window_outer_w(drag_window) + abs(drag_window->x - old_x) + 32,
                                window_outer_h(drag_window) + abs(drag_window->y - old_y) + 24);
            }
            update_hover(x, y);
            return;
        }
        drag_window = NULL;
    }
    update_hover(x, y);
    if (wheel != 0) {
        if (menu_open && point_in_rect(x, y, menu_rect())) {
            int visible = menu_visible_apps();
            int max_scroll = maxi(0, app_count - visible);
            int next = clampi(menu_scroll + (wheel > 0 ? -1 : 1), 0, max_scroll);
            if (next != menu_scroll) {
                menu_scroll = next;
                struct rect r = menu_rect();
                invalidate_rect(r.x - 8, r.y - 8, r.w + 16, r.h + 16);
            }
            return;
        }
        if (focused_window && !focused_window->minimized) {
            struct rect content = {window_content_x(focused_window),
                                   window_content_y(focused_window), focused_window->cw,
                                   focused_window->ch};
            if (point_in_rect(x, y, content)) {
                send_mouse_event(focused_window, x, y, (int)buttons, wheel, 0);
            }
        }
        return;
    }
    if (left_down) {
        if (menu_open) {
            int item = menu_item_at(x, y);
            if (item >= 0) {
                activate_menu_item(item);
                return;
            }
            if (item == -1) return;
            invalidate_menu_area();
            menu_open = 0;
            if (point_in_rect(x, y, start_button_rect())) return;
        }
        if (point_in_rect(x, y, start_button_rect())) {
            invalidate_menu_area();
            menu_open = !menu_open;
            menu_hover = -1;
            menu_key_sel = -1;
            menu_scroll = 0;
            invalidate_menu_area();
            return;
        }
        if (y >= screen_h - TASKBAR_H) {
            int count = taskbar_window_count();
            for (int i = 0; i < count; i++) {
                if (!point_in_rect(x, y, taskbar_button_rect(i))) continue;
                struct window *win = taskbar_window_at(i);
                if (!win) return;
                if (focused_window == win && !win->minimized) {
                    win->minimized = 1;
                    invalidate_window(win);
                    update_focus();
                } else {
                    raise_window(win);
                }
                return;
            }
            return;
        }
        struct window *win = window_at(x, y);
        if (win) {
            if (focused_window != win) raise_window(win);
            int ow = window_outer_w(win);
            struct rect close_r = {win->x + ow - 38, win->y + 5, 30, 24};
            struct rect min_r = {win->x + ow - 72, win->y + 5, 30, 24};
            if (point_in_rect(x, y, close_r)) {
                send_msg(win->client, GUI_EVENT_CLOSE, win->id, 0, 0, 0, 0, 0, NULL);
                win->close_deadline_ms = (int)(now_ms() + 1500);
                return;
            }
            if (point_in_rect(x, y, min_r)) {
                win->minimized = 1;
                invalidate_window(win);
                update_focus();
                return;
            }
            if (y < win->y + TITLE_H) {
                drag_window = win;
                drag_dx = x - win->x;
                drag_dy = y - win->y;
                return;
            }
            struct rect content = {window_content_x(win), window_content_y(win), win->cw,
                                   win->ch};
            if (point_in_rect(x, y, content)) {
                struct widget *widget = widget_at(win, x, y);
                if (widget) {
                    win->focused_widget = widget->id;
                    press_window = win;
                    press_widget_id = widget->id;
                    if (widget->type == GUI_BUTTON) {
                        widget->pressed = 1;
                        invalidate_rect(window_content_x(win) + widget->x,
                                        window_content_y(win) + widget->y, widget->w,
                                        widget->h);
                    } else if (widget->type == GUI_TEXTBOX) {
                        int rel = x - window_content_x(win) - widget->x - 7;
                        int pos = 0;
                        int px = 0;
                        while (widget->text[pos]) {
                            int cp;
                            int len = utf8_decode(widget->text + pos, &cp);
                            if (px + 4 >= rel) break;
                            px += 8;
                            pos += len;
                        }
                        widget->cursor = pos;
                        caret_on = 1;
                        invalidate_rect(window_content_x(win) + widget->x,
                                        window_content_y(win) + widget->y, widget->w,
                                        widget->h);
                    }
                } else {
                    if (win->focused_widget != -1) {
                        invalidate_widget_rect(
                            win, find_widget(win, win->focused_widget));
                        win->focused_widget = -1;
                    }
                    send_mouse_event(win, x, y, (int)buttons, 0, 1);
                }
                return;
            }
            return;
        }
        int clicked = -1;
        for (int i = 0; i < app_count; i++) {
            if (point_in_rect(x, y, desktop_icon_rect(i))) clicked = i;
        }
        long now = now_ms();
        if (clicked >= 0 && clicked == desktop_last_click &&
            now - desktop_last_click_ms < 500) {
            if (desktop_selected != clicked) {
                if (desktop_selected >= 0) {
                    struct rect r = desktop_icon_rect(desktop_selected);
                    invalidate_rect(r.x, r.y, r.w, r.h);
                }
                desktop_selected = clicked;
                base_dirty = 1;
                struct rect r = desktop_icon_rect(clicked);
                invalidate_rect(r.x, r.y, r.w, r.h);
            }
            desktop_last_click = -1;
            launch_app(&apps[clicked]);
            return;
        }
        if (desktop_selected != clicked) {
            if (desktop_selected >= 0) {
                struct rect r = desktop_icon_rect(desktop_selected);
                invalidate_rect(r.x, r.y, r.w, r.h);
            }
            desktop_selected = clicked;
            base_dirty = 1;
            if (clicked >= 0) {
                struct rect r = desktop_icon_rect(clicked);
                invalidate_rect(r.x, r.y, r.w, r.h);
            }
        }
        desktop_last_click = clicked;
        desktop_last_click_ms = now;
        if (focused_window) set_focused(NULL);
        return;
    }
    if (left_up) {
        if (press_window && press_window->used) {
            struct widget *widget = find_widget(press_window, press_widget_id);
            if (widget && widget->type == GUI_BUTTON) {
                int inside = widget_at(press_window, x, y) == widget;
                widget->pressed = 0;
                invalidate_rect(window_content_x(press_window) + widget->x,
                                window_content_y(press_window) + widget->y, widget->w,
                                widget->h);
                if (inside) {
                    send_msg(press_window->client, GUI_EVENT_BUTTON, press_window->id,
                             widget->id, 0, 0, 0, 0, NULL);
                }
            }
        }
        press_window = NULL;
        press_widget_id = -1;
        if (focused_window && !focused_window->minimized) {
            struct rect content = {window_content_x(focused_window),
                                   window_content_y(focused_window), focused_window->cw,
                                   focused_window->ch};
            if (point_in_rect(x, y, content) && !widget_at(focused_window, x, y)) {
                send_mouse_event(focused_window, x, y, (int)buttons, 0, 2);
            }
        }
        return;
    }
    if (moved && focused_window && !focused_window->minimized && !menu_open) {
        struct rect content = {window_content_x(focused_window),
                               window_content_y(focused_window), focused_window->cw,
                               focused_window->ch};
        if (point_in_rect(x, y, content)) {
            send_mouse_event(focused_window, x, y, (int)buttons, 0, 0);
        }
    }
}

static void cycle_windows(int direction) {
    struct window *list[MAX_WINDOWS];
    int count = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (windows[i].used && !windows[i].minimized) list[count++] = &windows[i];
    }
    if (count < 2) return;
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (list[j]->z > list[i]->z) {
                struct window *tmp = list[i];
                list[i] = list[j];
                list[j] = tmp;
            }
        }
    }
    int index = 0;
    for (int i = 0; i < count; i++) {
        if (list[i] == focused_window) index = i;
    }
    int next = (index + direction + count) % count;
    raise_window(list[next]);
}

static int textbox_key(struct window *win, struct widget *widget, int keysym,
                       const char *utf8, int utf8_len) {
    int len = (int)strlen(widget->text);
    int changed = 0;
    if (keysym == GUI_KEY_ENTER) {
        send_widget_text(win, widget, 1);
        return 1;
    }
    if (keysym == GUI_KEY_BACKSPACE) {
        if (widget->cursor > 0) {
            int start = widget->cursor - 1;
            while (start > 0 && ((unsigned char)widget->text[start] & 0xc0) == 0x80) start--;
            memmove(widget->text + start, widget->text + widget->cursor,
                    (size_t)(len - widget->cursor + 1));
            widget->cursor = start;
            changed = 1;
        }
    } else if (keysym == GUI_KEY_DELETE) {
        if (widget->cursor < len) {
            int cp;
            int step = utf8_decode(widget->text + widget->cursor, &cp);
            memmove(widget->text + widget->cursor, widget->text + widget->cursor + step,
                    (size_t)(len - widget->cursor - step + 1));
            changed = 1;
        }
    } else if (keysym == GUI_KEY_LEFT) {
        if (widget->cursor > 0) {
            widget->cursor--;
            while (widget->cursor > 0 &&
                   ((unsigned char)widget->text[widget->cursor] & 0xc0) == 0x80) {
                widget->cursor--;
            }
        }
    } else if (keysym == GUI_KEY_RIGHT) {
        if (widget->cursor < len) {
            int cp;
            widget->cursor += utf8_decode(widget->text + widget->cursor, &cp);
        }
    } else if (keysym == GUI_KEY_HOME) {
        widget->cursor = 0;
    } else if (keysym == GUI_KEY_END) {
        widget->cursor = len;
    } else if (utf8 && utf8_len > 0 && len + utf8_len < (int)sizeof(widget->text)) {
        memmove(widget->text + widget->cursor + utf8_len, widget->text + widget->cursor,
                (size_t)(len - widget->cursor + 1));
        memcpy(widget->text + widget->cursor, utf8, (size_t)utf8_len);
        widget->cursor += utf8_len;
        changed = 1;
    } else {
        return 0;
    }
    caret_on = 1;
    caret_next_ms = now_ms() + 530;
    invalidate_rect(window_content_x(win) + widget->x, window_content_y(win) + widget->y,
                    widget->w, widget->h);
    if (changed) send_widget_text(win, widget, 0);
    return 1;
}

static int focus_next_widget(struct window *win, int direction) {
    int ids[MAX_WIDGETS];
    int count = 0;
    for (int i = 0; i < MAX_WIDGETS; i++) {
        if (win->widgets[i].used && win->widgets[i].type != GUI_LABEL) {
            ids[count++] = win->widgets[i].id;
        }
    }
    if (count == 0) return 0;
    int index = -1;
    for (int i = 0; i < count; i++) {
        if (ids[i] == win->focused_widget) index = i;
    }
    int next = index < 0 ? 0 : (index + direction + count) % count;
    struct widget *old_widget = find_widget(win, win->focused_widget);
    win->focused_widget = ids[next];
    caret_on = 1;
    invalidate_widget_rect(win, old_widget);
    invalidate_widget_rect(win, find_widget(win, win->focused_widget));
    return 1;
}

static void handle_key(int keysym, const char *utf8, int utf8_len) {
    if (menu_open) {
        int total = app_count + 2;
        if (keysym == GUI_KEY_ESCAPE) {
            invalidate_menu_area();
            menu_open = 0;
            return;
        }
        if (keysym == GUI_KEY_DOWN || keysym == GUI_KEY_UP) {
            int dir = keysym == GUI_KEY_DOWN ? 1 : -1;
            if (menu_key_sel < 0) {
                menu_key_sel = dir > 0 ? 0 : total - 1;
            } else {
                menu_key_sel = (menu_key_sel + dir + total) % total;
            }
            if (menu_key_sel < app_count) {
                int visible = menu_visible_apps();
                if (menu_key_sel < menu_scroll) menu_scroll = menu_key_sel;
                if (menu_key_sel >= menu_scroll + visible) {
                    menu_scroll = menu_key_sel - visible + 1;
                }
            }
            struct rect r = menu_rect();
            invalidate_rect(r.x - 8, r.y - 8, r.w + 16, r.h + 16);
            return;
        }
        if (keysym == GUI_KEY_ENTER && menu_key_sel >= 0) {
            activate_menu_item(menu_key_sel);
            return;
        }
        return;
    }
    struct window *win = focused_window;
    if (!win || win->minimized) {
        if (keysym == GUI_KEY_ENTER && desktop_selected >= 0 &&
            desktop_selected < app_count) {
            launch_app(&apps[desktop_selected]);
        }
        return;
    }
    struct widget *widget = win->focused_widget >= 0
                                ? find_widget(win, win->focused_widget)
                                : NULL;
    if (keysym == GUI_KEY_TAB) {
        if (focus_next_widget(win, 1)) return;
    }
    if (widget && widget->type == GUI_TEXTBOX) {
        if (keysym == GUI_KEY_ESCAPE) {
            invalidate_widget_rect(win, widget);
            win->focused_widget = -1;
            return;
        }
        if (textbox_key(win, widget, keysym, utf8, utf8_len)) return;
    }
    if (widget && widget->type == GUI_BUTTON &&
        (keysym == GUI_KEY_ENTER || keysym == ' ')) {
        send_msg(win->client, GUI_EVENT_BUTTON, win->id, widget->id, 0, 0, 0, 0, NULL);
        return;
    }
    int is_char = utf8_len > 0;
    send_msg(win->client, GUI_EVENT_KEY, win->id, keysym, is_char, 0, 0, 0, NULL);
}

static uint8_t key_buf[256];
static int key_buf_len;
static long key_buf_since_ms;

static void parse_keys(void) {
    int i = 0;
    while (i < key_buf_len) {
        uint8_t b = key_buf[i];
        if (b == 0x1b) {
            if (i + 1 >= key_buf_len) break;
            uint8_t next = key_buf[i + 1];
            if (next == '\t') {
                cycle_windows(1);
                i += 2;
                continue;
            }
            if (next == '[') {
                if (i + 2 >= key_buf_len) break;
                uint8_t final = key_buf[i + 2];
                if (final >= '0' && final <= '9') {
                    if (i + 3 >= key_buf_len) break;
                    uint8_t tilde = key_buf[i + 3];
                    if (tilde == '~') {
                        int code = final - '0';
                        int keysym = 0;
                        if (code == 1 || code == 7) keysym = GUI_KEY_HOME;
                        if (code == 2) keysym = 0;
                        if (code == 3) keysym = GUI_KEY_DELETE;
                        if (code == 4 || code == 8) keysym = GUI_KEY_END;
                        if (code == 5) keysym = GUI_KEY_PAGE_UP;
                        if (code == 6) keysym = GUI_KEY_PAGE_DOWN;
                        if (keysym) handle_key(keysym, NULL, 0);
                        i += 4;
                        continue;
                    }
                    if (i + 4 >= key_buf_len) break;
                    i += 5;
                    continue;
                }
                int keysym = 0;
                if (final == 'A') keysym = GUI_KEY_UP;
                if (final == 'B') keysym = GUI_KEY_DOWN;
                if (final == 'C') keysym = GUI_KEY_RIGHT;
                if (final == 'D') keysym = GUI_KEY_LEFT;
                if (final == 'H') keysym = GUI_KEY_HOME;
                if (final == 'F') keysym = GUI_KEY_END;
                if (final == 'Z') {
                    cycle_windows(-1);
                    i += 3;
                    continue;
                }
                if (keysym) handle_key(keysym, NULL, 0);
                i += 3;
                continue;
            }
            if (next == 'O') {
                if (i + 2 >= key_buf_len) break;
                uint8_t final = key_buf[i + 2];
                int keysym = 0;
                if (final == 'A') keysym = GUI_KEY_UP;
                if (final == 'B') keysym = GUI_KEY_DOWN;
                if (final == 'C') keysym = GUI_KEY_RIGHT;
                if (final == 'D') keysym = GUI_KEY_LEFT;
                if (final == 'H') keysym = GUI_KEY_HOME;
                if (final == 'F') keysym = GUI_KEY_END;
                if (keysym) handle_key(keysym, NULL, 0);
                i += 3;
                continue;
            }
            handle_key(GUI_KEY_ESCAPE, NULL, 0);
            i += 1;
            continue;
        }
        if (b == '\r' || b == '\n') {
            handle_key(GUI_KEY_ENTER, NULL, 0);
            i++;
            continue;
        }
        if (b == 0x7f || b == 0x08) {
            handle_key(GUI_KEY_BACKSPACE, NULL, 0);
            i++;
            continue;
        }
        if (b == '\t') {
            handle_key(GUI_KEY_TAB, NULL, 0);
            i++;
            continue;
        }
        if (b < 0x20) {
            handle_key(b, NULL, 0);
            i++;
            continue;
        }
        int cp;
        int len = utf8_decode((const char *)key_buf + i, &cp);
        if (i + len > key_buf_len) break;
        char utf8[8];
        memcpy(utf8, key_buf + i, (size_t)len);
        utf8[len] = 0;
        handle_key(cp, utf8, len);
        i += len;
    }
    if (i > 0) {
        memmove(key_buf, key_buf + i, (size_t)(key_buf_len - i));
        key_buf_len -= i;
    }
    if (key_buf_len > 0 && key_buf_since_ms == 0) key_buf_since_ms = now_ms();
    if (key_buf_len == 0) key_buf_since_ms = 0;
}

static void flush_pending_escape(void) {
    if (key_buf_len == 1 && key_buf[0] == 0x1b && key_buf_since_ms &&
        now_ms() - key_buf_since_ms > 40) {
        key_buf_len = 0;
        key_buf_since_ms = 0;
        handle_key(GUI_KEY_ESCAPE, NULL, 0);
    } else if (key_buf_len > 0 && key_buf_since_ms &&
               now_ms() - key_buf_since_ms > 200) {
        key_buf_len = 0;
        key_buf_since_ms = 0;
    }
}

static void on_signal(int sig) {
    (void)sig;
    quit_flag = 1;
}

static void run_timers(void) {
    long now = now_ms();
    time_t wall = time(NULL);
    struct tm tmv;
    localtime_r(&wall, &tmv);
    if (tmv.tm_min != clock_minute) {
        clock_minute = tmv.tm_min;
        invalidate_rect(screen_w - 184, screen_h - TASKBAR_H, 184, TASKBAR_H);
    }
    if (focused_window && focused_window->focused_widget >= 0 && now >= caret_next_ms) {
        struct widget *widget = find_widget(focused_window, focused_window->focused_widget);
        if (widget && widget->type == GUI_TEXTBOX) {
            caret_on = !caret_on;
            invalidate_rect(window_content_x(focused_window) + widget->x,
                            window_content_y(focused_window) + widget->y, widget->w,
                            widget->h);
        }
        caret_next_ms = now + 530;
    }
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (windows[i].used && windows[i].close_deadline_ms &&
            now > windows[i].close_deadline_ms) {
            destroy_window(&windows[i]);
        }
    }
    if (toast_text[0] && now > toast_until_ms) {
        toast_text[0] = 0;
        invalidate_rect(screen_w - 380, screen_h - TASKBAR_H - 110, 380, 110);
    }
    flush_pending_escape();
    poll_launches();
}

static int fallback_to_cpu(const char *reason) {
    if (!gpu_active) return 0;
    fprintf(stderr, "ui: %s, falling back to framebuffer %dx%d\n", reason, fb_w, fb_h);
    gpu_shutdown();
    screen_w = fb_w;
    screen_h = fb_h;
    uint32_t *new_backbuffer = calloc((size_t)screen_w * (size_t)screen_h, sizeof(uint32_t));
    uint32_t *new_wallpaper = calloc((size_t)screen_w * (size_t)screen_h, sizeof(uint32_t));
    uint32_t *new_base = calloc((size_t)screen_w * (size_t)screen_h, sizeof(uint32_t));
    if (!new_backbuffer || !new_wallpaper || !new_base) {
        free(new_backbuffer);
        free(new_wallpaper);
        free(new_base);
        quit_flag = 1;
        return -1;
    }
    free(backbuffer);
    free(wallpaper_px);
    free(base_layer);
    backbuffer = new_backbuffer;
    wallpaper_px = new_wallpaper;
    base_layer = new_base;
    screen_canvas.px = backbuffer;
    screen_canvas.w = screen_w;
    screen_canvas.h = screen_h;
    screen_canvas.stride = screen_w;
    canvas_full_clip(&screen_canvas);
    load_wallpaper_from_config();
    base_dirty = 1;
    cursor_x = clampi(cursor_x, 0, screen_w - 1);
    cursor_y = clampi(cursor_y, 0, screen_h - 1);
    cursor_drawn_x = -100;
    cursor_drawn_y = -100;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!windows[i].used) continue;
        windows[i].x = clampi(windows[i].x, -window_outer_w(&windows[i]) + 80,
                              maxi(0, screen_w - 80));
        windows[i].y = clampi(windows[i].y, 0, maxi(0, screen_h - TASKBAR_H - 24));
    }
    dirty_count = 0;
    invalidate_full();
    present();
    return 0;
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    const char *stats_env = getenv("JAPOS_UI_STATS");
    ui_stats = stats_env && stats_env[0] == '1';
    const char *force_env = getenv("JAPOS_UI_FORCE_CPU");
    force_cpu = force_env && force_env[0] == '1';
    const char *home = getenv("HOME");
    if (home && home[0]) copy_str(home_dir, sizeof(home_dir), home);
    for (int i = 0; i < MAX_CLIENTS; i++) clients[i].fd = -1;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGHUP, on_signal);
    fb_fd = open("/dev/fb0", O_RDWR);
    if (fb_fd < 0) {
        fprintf(stderr, "ui: cannot open /dev/fb0: %s\n", strerror(errno));
        return 1;
    }
    struct fb_info info;
    memset(&info, 0, sizeof(info));
    if (ioctl(fb_fd, FBIOGET_INFO, &info) != 0 || info.width == 0 || info.height == 0) {
        fprintf(stderr, "ui: cannot query framebuffer: %s\n", strerror(errno));
        close(fb_fd);
        return 1;
    }
    fb_w = clampi((int)info.width, 320, 4096);
    fb_h = clampi((int)info.height, 240, 4096);
    screen_w = fb_w;
    screen_h = fb_h;
    char gpu_reason[160] = "";
    if (gpu_try_init(gpu_reason, sizeof(gpu_reason)) == 0) {
        fprintf(stderr, "ui: using VirtioGPU %dx%d with %s cursor\n", screen_w,
                screen_h, gpu_hw_cursor ? "hardware" : "software");
    } else {
        screen_w = fb_w;
        screen_h = fb_h;
        fprintf(stderr, "ui: using framebuffer fallback %dx%d (%s)\n", screen_w,
                screen_h, gpu_reason);
    }
    cursor_x = screen_w / 2;
    cursor_y = screen_h / 2;
    listen_fd = ipc_create("ui", IPC_PUBLIC);
    if (listen_fd < 0) {
        if (errno == EADDRINUSE) {
            fprintf(stderr, "ui: window manager already running\n");
        } else {
            fprintf(stderr, "ui: cannot create IPC service: %s\n", strerror(errno));
        }
        gpu_shutdown();
        close(fb_fd);
        return 1;
    }
    mouse_fd = open("/dev/mouse", O_RDONLY | O_NONBLOCK);
    if (mouse_fd < 0) {
        fprintf(stderr, "ui: cannot open /dev/mouse: %s\n", strerror(errno));
        gpu_shutdown();
        close(listen_fd);
        close(fb_fd);
        return 1;
    }
    backbuffer = calloc((size_t)screen_w * (size_t)screen_h, sizeof(uint32_t));
    wallpaper_px = calloc((size_t)screen_w * (size_t)screen_h, sizeof(uint32_t));
    base_layer = calloc((size_t)screen_w * (size_t)screen_h, sizeof(uint32_t));
    if (!backbuffer || !wallpaper_px || !base_layer) {
        fprintf(stderr, "ui: out of memory\n");
        gpu_shutdown();
        close(mouse_fd);
        close(listen_fd);
        close(fb_fd);
        return 1;
    }
    screen_canvas.px = backbuffer;
    screen_canvas.w = screen_w;
    screen_canvas.h = screen_h;
    screen_canvas.stride = screen_w;
    canvas_full_clip(&screen_canvas);
    load_apps();
    load_wallpaper_from_config();
    if (tcgetattr(0, &saved_term) == 0) {
        struct termios raw = saved_term;
        raw.c_lflag &= (unsigned int)~(ICANON | ECHO);
        if (tcsetattr(0, TCSANOW, &raw) == 0) term_saved = 1;
    }
    int graphics = 1;
    if (ioctl(fb_fd, FBIO_SET_GRAPHICS, &graphics) != 0) {
        fprintf(stderr, "ui: cannot enable graphics mode: %s\n", strerror(errno));
        if (term_saved) tcsetattr(0, TCSANOW, &saved_term);
        gpu_shutdown();
        close(mouse_fd);
        close(listen_fd);
        close(fb_fd);
        return 1;
    }
    invalidate_full();
    caret_next_ms = now_ms() + 530;
    present();
    int stdin_open = 1;
    while (!quit_flag) {
        struct pollfd fds[3 + MAX_CLIENTS];
        int kinds[3 + MAX_CLIENTS];
        int count = 0;
        if (stdin_open) {
        fds[count].fd = 0;
        fds[count].events = POLLIN;
        fds[count].revents = 0;
        kinds[count++] = 0;
        }
        fds[count].fd = mouse_fd;
        fds[count].events = POLLIN;
        fds[count].revents = 0;
        kinds[count++] = 1;
        fds[count].fd = listen_fd;
        fds[count].events = POLLIN;
        fds[count].revents = 0;
        kinds[count++] = 2;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (!clients[i].used) continue;
            fds[count].fd = clients[i].fd;
            fds[count].events = POLLIN;
            fds[count].revents = 0;
            kinds[count++] = 3 + i;
        }
        int ready = poll(fds, (nfds_t)count, 50);
        if (ready > 0) {
            for (int i = 0; i < count; i++) {
                if (!fds[i].revents) continue;
                if (kinds[i] == 0) {
                    uint8_t buf[128];
                    ssize_t n = read(0, buf, sizeof(buf));
                    if (n == 0) stdin_open = 0;
                    if (n > 0) {
                        int space = (int)sizeof(key_buf) - key_buf_len;
                        int take = mini((int)n, space);
                        memcpy(key_buf + key_buf_len, buf, (size_t)take);
                        key_buf_len += take;
                        parse_keys();
                    }
                } else if (kinds[i] == 1) {
                    struct mouse_event events[32];
                    ssize_t n = read(mouse_fd, events, sizeof(events));
                    if (n >= (ssize_t)sizeof(struct mouse_event)) {
                        int total = (int)(n / (ssize_t)sizeof(struct mouse_event));
                        for (int j = 0; j < total; j++) {
                            if (j + 1 < total && events[j].wheel == 0 &&
                                events[j + 1].wheel == 0 &&
                                events[j].buttons == events[j + 1].buttons &&
                                events[j].buttons == mouse_buttons) continue;
                            int mx = events[j].x * screen_w / fb_w;
                            int my = events[j].y * screen_h / fb_h;
                            handle_mouse(mx, my, events[j].buttons, events[j].wheel);
                        }
                    }
                } else if (kinds[i] == 2) {
                    accept_clients();
                } else {
                    int index = kinds[i] - 3;
                    if (clients[index].used) service_client(&clients[index]);
                }
            }
        }
        run_timers();
        present();
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].used && clients[i].sync_pending) {
                clients[i].sync_pending = 0;
                send_msg(&clients[i], GUI_SYNC_ACK, 0, 0, 0, 0, 0, 0, NULL);
            }
        }
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].used) disconnect_client(&clients[i]);
    }
    int stats_gpu = gpu_active;
    int stats_screen_w = screen_w;
    int stats_screen_h = screen_h;
    gpu_shutdown();
    int graphics_off = 0;
    ioctl(fb_fd, FBIO_SET_GRAPHICS, &graphics_off);
    if (term_saved) tcsetattr(0, TCSANOW, &saved_term);
    close(mouse_fd);
    close(listen_fd);
    close(fb_fd);
    if (ui_stats) {
        fprintf(stderr,
                "ui: stats backend=%s screen=%dx%d presents=%llu compose_calls=%llu "
                "compose_ms=%llu present_ms=%llu compose_pixels=%llu "
                "dirty_pixels=%llu blit_rects=%llu cursor_moves=%llu gpu_writes=%llu "
                "gpu_flips=%llu gpu_bytes=%llu batch_messages=%llu batch_records=%llu\n",
                stats_gpu ? "virtio-gpu" : "framebuffer", stats_screen_w, stats_screen_h,
                stat_presents, stat_compose_calls, stat_compose_ns / 1000000ULL,
                stat_present_ns / 1000000ULL, stat_compose_pixels, stat_dirty_pixels,
                stat_blit_rects, stat_cursor_moves, stat_gpu_writes, stat_gpu_flips,
                stat_gpu_bytes, stat_batch_messages, stat_batch_records);
    }
    free(backbuffer);
    free(wallpaper_px);
    free(base_layer);
    return 0;
}
