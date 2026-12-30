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
static int mouse_fd = -1;
static int listen_fd = -1;
static uint32_t *backbuffer;
static uint32_t *wallpaper_px;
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
static int locked;
static uint32_t *lock_px;
static int lock_w;
static int lock_h;
static uint32_t idle_lock_ms = 300000; /* 5 minutes */
static long last_input_ms;
static long lock_ignore_until_ms;
static int confirm_action = -1; /* -1 none, 0 reboot, 1 poweroff */
static int confirm_hover = -1;  /* 0 cancel, 1 confirm */
static void draw_confirm(struct canvas *c);
static char lock_wallpaper[256] = "/etc/lock.jpg";
static char current_user[64] = "user";
static char avatar_path[256] = "/usr/share/icons/user.png";
static struct image logo_img;
static struct image avatar_img;
static int app_uses[MAX_APPS];
static int caret_on = 1;
static long caret_next_ms;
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

static uint32_t blend_px(uint32_t dst, uint32_t src, int alpha) {
    if (alpha <= 0) return dst;
    if (alpha >= 255) return src & 0xffffffu;
    int r = (int)((src >> 16) & 0xff) * alpha + (int)((dst >> 16) & 0xff) * (255 - alpha);
    int g = (int)((src >> 8) & 0xff) * alpha + (int)((dst >> 8) & 0xff) * (255 - alpha);
    int b = (int)(src & 0xff) * alpha + (int)(dst & 0xff) * (255 - alpha);
    return (uint32_t)((r / 255) << 16) | (uint32_t)((g / 255) << 8) | (uint32_t)(b / 255);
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

static void round_rect(struct canvas *c, int x, int y, int w, int h, int r, uint32_t color) {
    int x0 = maxi(x, c->cx0);
    int y0 = maxi(y, c->cy0);
    int x1 = mini(x + w, c->cx1);
    int y1 = mini(y + h, c->cy1);
    for (int yy = y0; yy < y1; yy++) {
        for (int xx = x0; xx < x1; xx++) {
            if (in_round_rect(xx, yy, x, y, w, h, r)) put_px(c, xx, yy, color);
        }
    }
}

static void round_rect_border(struct canvas *c, int x, int y, int w, int h, int r,
                              uint32_t color) {
    int x0 = maxi(x, c->cx0);
    int y0 = maxi(y, c->cy0);
    int x1 = mini(x + w, c->cx1);
    int y1 = mini(y + h, c->cy1);
    for (int yy = y0; yy < y1; yy++) {
        for (int xx = x0; xx < x1; xx++) {
            if (in_round_rect(xx, yy, x, y, w, h, r) &&
                !in_round_rect(xx, yy, x + 1, y + 1, w - 2, h - 2, r > 0 ? r - 1 : 0)) {
                put_px(c, xx, yy, color);
            }
        }
    }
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
            for (int xx = cx - r; xx <= cx + r; xx++) {
                int dx = xx - cx;
                int dy = yy - cy;
                if (dx * dx + dy * dy <= r * r) put_px(c, xx, yy, color);
            }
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
        for (int row = 0; row < 16; row++) {
            uint8_t bits = ui_font8x16[glyph][row];
            for (int col = 0; col < 8; col++) {
                if (bits & (0x80 >> col)) {
                    fill_rect(c, cx + col * scale, y + row * scale, scale, scale, color);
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

static void invalidate_rect(int x, int y, int w, int h) {
    scene_dirty = 1;
    if (w <= 0 || h <= 0) return;
    struct rect r;
    r.x = clampi(x, 0, screen_w);
    r.y = clampi(y, 0, screen_h);
    r.w = clampi(x + w, 0, screen_w) - r.x;
    r.h = clampi(y + h, 0, screen_h) - r.y;
    if (r.w <= 0 || r.h <= 0) return;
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

static void invalidate_window(struct window *win) {
    if (!win) return;
    invalidate_rect(win->x - 16, win->y - 8, win->cw + WIN_PAD * 2 + 32,
                    win->ch + TITLE_H + WIN_PAD + 24);
    invalidate_rect(0, screen_h - TASKBAR_H, screen_w, TASKBAR_H);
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

static void draw_icon_or_glyph(struct canvas *c, const char *name, int x, int y, int size,
                               const char *glyph) {
    const struct image *img = get_icon(name);
    if (img) {
        draw_image_scaled(c, img, x, y, size, size);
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

static void load_lock_wallpaper(void) {
    struct image img;
    memset(&img, 0, sizeof(img));
    if (load_image_file(lock_wallpaper, &img) != 0) {
        if (load_image_file("/etc/lock.jpg", &img) != 0) return;
    }
    if (lock_px) free(lock_px);
    lock_px = malloc((size_t)screen_w * (size_t)screen_h * sizeof(uint32_t));
    if (!lock_px) { free(img.px); return; }
    /* scale cover */
    for (int y = 0; y < screen_h; y++) {
        int sy = (int)((long long)y * img.h / (screen_h > 0 ? screen_h : 1));
        if (sy >= img.h) sy = img.h - 1;
        for (int x = 0; x < screen_w; x++) {
            int sx = (int)((long long)x * img.w / (screen_w > 0 ? screen_w : 1));
            if (sx >= img.w) sx = img.w - 1;
            lock_px[y * screen_w + x] = img.px[sy * img.w + sx];
        }
    }
    lock_w = screen_w; lock_h = screen_h;
    free(img.px);
}

static void load_logo(void) {
    if (logo_img.px) return;
    if (load_image_file("/etc/japos-logo-64.png", &logo_img) != 0)
        load_image_file("/etc/japos-logo.png", &logo_img);
}

static void load_app_usage(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/.config/ui-usage", home_dir);
    FILE *f = fopen(path, "r");
    char line[256];
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0;
            for (int i = 0; i < app_count; i++) {
                if (strcmp(apps[i].name, line) == 0) {
                    app_uses[i] = atoi(eq + 1);
                    break;
                }
            }
        }
        fclose(f);
    }
    /* stable sort apps by use count descending */
    for (int i = 0; i < app_count; i++) {
        for (int j = i + 1; j < app_count; j++) {
            if (app_uses[j] > app_uses[i]) {
                struct app_entry tmp = apps[i]; apps[i] = apps[j]; apps[j] = tmp;
                int u = app_uses[i]; app_uses[i] = app_uses[j]; app_uses[j] = u;
            }
        }
    }
}

static void save_app_usage(void) {
    char dir[512], path[512];
    snprintf(dir, sizeof(dir), "%s/.config", home_dir);
    mkdir(dir, 0755);
    snprintf(path, sizeof(path), "%s/.config/ui-usage", home_dir);
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < app_count; i++) {
        if (app_uses[i] > 0) fprintf(f, "%s=%d\n", apps[i].name, app_uses[i]);
    }
    fclose(f);
}

static void note_app_launch(const char *name) {
    for (int i = 0; i < app_count; i++) {
        if (strcmp(apps[i].name, name) == 0) { app_uses[i]++; save_app_usage(); return; }
    }
}

static void load_current_user(void) {
    const char *u = getenv("USER");
    if (u && u[0]) { copy_str(current_user, sizeof(current_user), u); return; }
    uid_t uid = getuid();
    FILE *f = fopen("/etc/passwd", "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *fields[7]; int n=0; char *save=line;
        for (char *p=line;;p++) { if (*p==':'||*p=='\n'||*p==0){ int last=(*p=='\n'||*p==0); *p=0; if(n<7)fields[n++]=save; save=p+1; if(last) break; } }
        if (n>=3 && atoi(fields[2]) == (int)uid) { copy_str(current_user, sizeof(current_user), fields[0]); break; }
    }
    fclose(f);
}

static int wifi_connected(void) {
    FILE *f = fopen("/proc/net/route", "r");
    char line[256];
    if (!f) return 0;
    int ok = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "eth0") || strstr(line, "wlan")) { ok = 1; break; }
    }
    fclose(f);
    return ok;
}

static void load_ui_settings(void) {
    FILE *f = fopen("/etc/ui.conf", "r");
    char line[512];
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (!line[0] || line[0]=='#') continue;
        char *eq=strchr(line,'=');
        if(!eq) continue; *eq=0; trim(line); trim(eq+1);
        if (strcmp(line, "lock_wallpaper")==0 && eq[1]) copy_str(lock_wallpaper,sizeof(lock_wallpaper),eq+1);
        if (strcmp(line, "lock_timeout_seconds")==0) { int v=atoi(eq+1); if(v>=30) idle_lock_ms=(uint32_t)v*1000; }
        if (strcmp(line, "avatar")==0 && eq[1]) {
            copy_str(avatar_path, sizeof(avatar_path), eq+1);
            if (avatar_img.px) { free(avatar_img.px); memset(&avatar_img, 0, sizeof(avatar_img)); }
            load_image_file(avatar_path, &avatar_img);
        }
    }
    fclose(f);
}

static void load_wallpaper_from_config(void) {
    char name[256] = "";
    char path[512];
    read_config_wallpaper("/etc/ui.conf", name, sizeof(name));
    snprintf(path, sizeof(path), "%s/.config/ui.conf", home_dir);
    read_config_wallpaper(path, name, sizeof(name));
    if (name[0] && load_wallpaper_named(name) == 0) return;
    render_gradient_wallpaper();
    wallpaper_name[0] = 0;
}

static void do_lock_screen(void) {
    locked = 1;
    menu_open = 0;
    /* ignore the mouse release / stray keys from the click that locked */
    lock_ignore_until_ms = now_ms() + 500;
    last_input_ms = now_ms();
    invalidate_full();
}

static void do_unlock_screen(void) {
    locked = 0;
    last_input_ms = now_ms();
    invalidate_full();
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
            note_app_launch(app->name);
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
        invalidate_window(old);
    }
    if (win && win->used) {
        send_msg(win->client, GUI_EVENT_FOCUS, win->id, 1, 0, 0, 0, 0, NULL);
        invalidate_window(win);
    }
    invalidate_rect(0, screen_h - TASKBAR_H, screen_w, TASKBAR_H);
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

static struct canvas window_canvas(struct window *win) {
    struct canvas c;
    c.px = win->content;
    c.w = win->cw;
    c.h = win->ch;
    c.stride = win->cw;
    canvas_full_clip(&c);
    return c;
}

static int handle_client_message(struct client *client, const uint8_t *buf, ssize_t size) {
    if (size < (ssize_t)sizeof(struct gui_msg)) return -1;
    struct gui_msg msg;
    memcpy(&msg, buf, sizeof(msg));
    if (msg.magic != GUI_MAGIC || msg.version != GUI_PROTOCOL_VERSION) return -1;
    if (msg.type < GUI_HELLO || msg.type > GUI_IMAGE_DATA) return -1;
    if (msg.type != GUI_IMAGE_DATA && size != (ssize_t)sizeof(struct gui_msg)) return -1;
    char text[128];
    sanitize_text(text, sizeof(text), msg.text, sizeof(msg.text));
    if (!client->hello && msg.type != GUI_HELLO) return -1;
    if (msg.type == GUI_HELLO) {
        if (client->hello) return -1;
        client->hello = 1;
        copy_str(client->name, sizeof(client->name), text[0] ? text : "Aplicativo");
        send_msg(client, GUI_WELCOME, 0, screen_w, screen_h, 0, 0, 0, NULL);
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
        invalidate_window(win);
        break;
    case GUI_DESTROY_WINDOW:
        destroy_window(win);
        break;
    case GUI_SET_TITLE:
        copy_str(win->title, sizeof(win->title), text[0] ? text : "Window");
        invalidate_window(win);
        break;
    case GUI_CLEAR:
        fill_rect(&c, 0, 0, win->cw, win->ch, msg.color);
        break;
    case GUI_FILL_RECT:
        if (msg.c < 0 || msg.d < 0) return -1;
        fill_rect(&c, msg.a, msg.b, msg.c, msg.d, msg.color);
        break;
    case GUI_ROUND_RECT:
        if (msg.c < 0 || msg.d < 0 || msg.e < 0) return -1;
        round_rect(&c, msg.a, msg.b, msg.c, msg.d, msg.e, msg.color);
        if (msg.color2 != 0) {
            round_rect_border(&c, msg.a, msg.b, msg.c, msg.d, msg.e, msg.color2);
        }
        break;
    case GUI_LINE:
        draw_line(&c, msg.a, msg.b, msg.c, msg.d, msg.color);
        break;
    case GUI_CIRCLE:
        if (msg.c < 0 || msg.c > 2000) return -1;
        draw_circle(&c, msg.a, msg.b, msg.c, msg.d != 0, msg.color);
        break;
    case GUI_TEXT:
        if (msg.c < 1 || msg.c > 4) return -1;
        draw_text(&c, msg.a, msg.b, text, msg.c, msg.color);
        break;
    case GUI_PRESENT:
        invalidate_rect(window_content_x(win), window_content_y(win), win->cw, win->ch);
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
        invalidate_rect(window_content_x(win) + widget->x, window_content_y(win) + widget->y,
                        widget->w, widget->h);
        break;
    }
    case GUI_WIDGET_REMOVE: {
        struct widget *widget = find_widget(win, msg.a);
        if (widget) {
            invalidate_rect(window_content_x(win) + widget->x,
                            window_content_y(win) + widget->y, widget->w, widget->h);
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
        free(win->img_buf);
        win->img_buf = malloc((size_t)msg.e);
        if (!win->img_buf) return -1;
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
            free(win->img_buf);
            win->img_buf = NULL;
            win->img_active = 0;
        }
        break;
    }
    default:
        return -1;
    }
    return 0;
}

static void service_client(struct client *client) {
    static uint8_t buf[16384];
    for (int i = 0; i < 64; i++) {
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

#define MENU_ACTIONS 5
#define MENU_HEADER_H 86
static int menu_visible_apps(void) {
    int max_panel = screen_h - TASKBAR_H - 16;
    int fixed = MENU_HEADER_H + 14 + MENU_ACTIONS * 38 + 16;
    int visible = (max_panel - fixed) / 44;
    if (visible > 8) visible = 8;
    if (visible < 1) visible = 1;
    return mini(app_count, visible);
}

static struct rect menu_rect(void) {
    int visible = menu_visible_apps();
    int h = MENU_HEADER_H + visible * 44 + 14 + MENU_ACTIONS * 38 + 16;
    struct rect r = {8, screen_h - TASKBAR_H - 8 - h, 360, h};
    return r;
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
    canvas_clip(c, window_content_x(win), window_content_y(win),
                window_content_x(win) + win->cw, window_content_y(win) + win->ch);
    if (widget->type == GUI_BUTTON) {
        uint32_t top = widget->pressed ? 0x1d4fa3 : (widget->hover ? 0x4a86f5 : 0x2f6fed);
        uint32_t bottom = widget->pressed ? 0x2f6fed : (widget->hover ? 0x2f6fed : 0x1d4fa3);
        round_rect(c, x, y, widget->w, widget->h, 8, top);
        canvas_clip(c, x, y + widget->h / 2, x + widget->w, y + widget->h);
        round_rect(c, x, y, widget->w, widget->h, 8, bottom);
        canvas_clip(c, window_content_x(win), window_content_y(win),
                    window_content_x(win) + win->cw, window_content_y(win) + win->ch);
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
        canvas_clip(c, x + 4, y + 2, x + widget->w - 4, y + widget->h - 2);
        draw_text(c, x + 7 - scroll, text_y, widget->text, 1, 0x18202eu);
        if (focused && caret_on) {
            fill_rect(c, x + 7 + cursor_px - scroll, text_y + 1, 2, 14, COL_ACCENT);
        }
        canvas_clip(c, window_content_x(win), window_content_y(win),
                    window_content_x(win) + win->cw, window_content_y(win) + win->ch);
    } else if (widget->type == GUI_LABEL) {
        draw_text(c, x, y, widget->text, 1, widget->color);
    }
    canvas_full_clip(c);
}

static void draw_window(struct canvas *c, struct window *win) {
    int ow = window_outer_w(win);
    int oh = window_outer_h(win);
    int focused = focused_window == win;
    round_rect(c, win->x + 5, win->y + 9, ow, oh, 12, 0x38000000u);
    round_rect(c, win->x + 2, win->y + 5, ow, oh, 12, 0x55000000u);
    round_rect(c, win->x, win->y, ow, oh, 10, focused ? 0xe8edf5u : 0xc9d1deu);
    canvas_clip(c, win->x, win->y, win->x + ow, win->y + TITLE_H);
    gradient_rect(c, win->x, win->y, ow, TITLE_H, focused ? 0x2f6fed : 0x6b7686,
                  focused ? 0x1d4fa3 : 0x4c5563, 255);
    canvas_full_clip(c);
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
    for (int y = 0; y < win->ch; y++) {
        int sy = cy + y;
        if (sy < 0 || sy >= screen_h) continue;
        for (int x = 0; x < win->cw; x++) {
            int sx = cx + x;
            if (sx < 0 || sx >= screen_w) continue;
            c->px[sy * c->stride + sx] = win->content[y * win->cw + x] & 0xffffffu;
        }
    }
    for (int i = 0; i < MAX_WIDGETS; i++) {
        if (win->widgets[i].used) draw_widget(c, win, &win->widgets[i]);
    }
    round_rect_border(c, win->x, win->y, ow, oh, 10,
                      focused ? 0xaa9fc2ffu : 0x66707f8fu);
}

static void draw_taskbar(struct canvas *c) {
    int y = screen_h - TASKBAR_H;
    gradient_rect(c, 0, y, screen_w, TASKBAR_H, 0x1b2433, 0x0f1622, 238);
    fill_rect(c, 0, y, screen_w, 1, 0x66ffffffu);
    struct rect start = start_button_rect();
    round_rect(c, start.x, start.y, start.w, start.h, 9,
               menu_open ? COL_ACCENT : (start_hover ? 0x33455fu : 0x27334au));
    if (logo_img.px) draw_image_scaled(c, &logo_img, start.x + 6, start.y + 2, 30, 30);
    else draw_icon_or_glyph(c, "start", start.x + 8, start.y + 3, 28, "J");
    draw_text(c, start.x + 42, start.y + 9, "JapOS", 1, COL_WHITE);
    int count = taskbar_window_count();
    for (int i = 0; i < count; i++) {
        struct window *win = taskbar_window_at(i);
        if (!win) continue;
        struct rect r = taskbar_button_rect(i);
        if (r.x + r.w > screen_w - 240) break;
        int active = focused_window == win && !win->minimized;
        uint32_t bg = active ? COL_ACCENT : (task_hover == i ? 0x33455fu : 0x27334au);
        if (win->minimized) bg = task_hover == i ? 0x2a3648u : 0x1e2838u;
        round_rect(c, r.x, r.y, r.w, r.h, 9, bg);
        draw_icon_or_glyph(c, win->icon, r.x + 6, r.y + 5, 24, "J");
        draw_text_clipped(c, r.x + 36, r.y + 9, r.w - 42, win->title, 1,
                          win->minimized ? COL_TEXT_DIM : COL_WHITE);
    }
    /* status area */
    const char *net = wifi_connected() ? "NET" : "NO NET";
    uint32_t netcol = wifi_connected() ? 0x7ddc9au : 0xff9a9au;
    draw_text(c, screen_w - 236, y + 15, net, 1, netcol);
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
    draw_text(c, screen_w - 14 - date_w, y + 24, date_text, 1, COL_TEXT_DIM);
}

static void draw_menu(struct canvas *c) {
    struct rect r = menu_rect();
    round_rect(c, r.x + 4, r.y + 8, r.w, r.h, 14, 0x55000000u);
    round_rect(c, r.x, r.y, r.w, r.h, 14, 0x1c2433u);
    round_rect_border(c, r.x, r.y, r.w, r.h, 14, 0x55ffffffu);
    if (logo_img.px) draw_image_scaled(c, &logo_img, r.x + 14, r.y + 10, 40, 40);
    else draw_icon_or_glyph(c, "start", r.x + 16, r.y + 11, 32, "J");
    draw_text(c, r.x + 62, r.y + 10, "JapOS", 2, COL_WHITE);
    char userline[96];
    snprintf(userline, sizeof(userline), "User: %s", current_user);
    draw_text_clipped(c, r.x + 62, r.y + 44, r.w - 130, userline, 1, COL_TEXT_DIM);
    int av = r.x + r.w - 56;
    if (avatar_img.px) draw_image_scaled(c, &avatar_img, av, r.y + 12, 40, 40);
    else draw_icon_or_glyph(c, "user", av, r.y + 12, 40, "U");
    draw_text(c, r.x + 16, r.y + MENU_HEADER_H - 18, "Most used apps", 1, 0x9fb0c8u);
    int visible = menu_visible_apps();
    int list_y = r.y + MENU_HEADER_H;
    for (int i = 0; i < visible; i++) {
        int index = menu_scroll + i;
        if (index >= app_count) break;
        int row_y = list_y + i * 44;
        if (menu_hover == index || menu_key_sel == index) {
            round_rect(c, r.x + 8, row_y + 2, r.w - 16, 40, 9, 0x33455fu);
        }
        draw_icon_or_glyph(c, apps[index].icon, r.x + 16, row_y + 6, 30, "J");
        draw_text_clipped(c, r.x + 56, row_y + 4, r.w - 74, apps[index].name, 1, COL_WHITE);
        if (apps[index].comment[0]) {
            draw_text_clipped(c, r.x + 56, row_y + 22, r.w - 74, apps[index].comment, 1,
                              COL_TEXT_DIM);
        }
    }
    if (app_count > visible) {
        int track_h = visible * 44;
        int thumb_h = maxi(24, track_h * visible / app_count);
        int thumb_y = list_y + (track_h - thumb_h) * menu_scroll /
                                   maxi(1, app_count - visible);
        round_rect(c, r.x + r.w - 10, thumb_y, 4, thumb_h, 2, 0x88ffffffu);
    }
    int sep_y = list_y + visible * 44 + 6;
    fill_rect(c, r.x + 14, sep_y, r.w - 28, 1, 0x44ffffffu);
    const char *labels[MENU_ACTIONS] = {"Change wallpaper", "Lock screen", "Restart", "Power off", "Exit window manager"};
    const char *icon_names[MENU_ACTIONS] = {"wallpaper", "lock", "refresh", "power", "close"};
    for (int i = 0; i < MENU_ACTIONS; i++) {
        int item = app_count + i;
        int row_y = sep_y + 8 + i * 38;
        if (menu_hover == item || menu_key_sel == item) {
            uint32_t bg = (i >= 2) ? 0x5a2733u : 0x33455fu;
            round_rect(c, r.x + 8, row_y, r.w - 16, 34, 9, bg);
        }
        draw_icon_or_glyph(c, icon_names[i], r.x + 16, row_y + 5, 24, i == 4 ? "X" : ">");
        draw_text(c, r.x + 52, row_y + 9, labels[i], 1, COL_WHITE);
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

static void draw_lock_screen(struct canvas *c) {
    if (lock_px) {
        memcpy(backbuffer, lock_px, (size_t)screen_w * (size_t)screen_h * sizeof(uint32_t));
        fill_rect(c, 0, 0, screen_w, screen_h, 0xaa080d18u);
    } else {
        gradient_rect(c, 0, 0, screen_w, screen_h, 0x162238, 0x0b111c, 238);
    }
    int pw = 440, ph = 232;
    int px = (screen_w - pw) / 2;
    int py = (screen_h - ph) / 2 - 20;
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    round_rect(c, px + 5, py + 8, pw, ph, 18, 0x66000000u);
    round_rect(c, px, py, pw, ph, 18, 0xd8182434u);
    round_rect_border(c, px, py, pw, ph, 18, 0x66ffffffu);
    fill_rect(c, px + 20, py + 86, pw - 40, 1, 0x44ffffffu);
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    static const char *const days[] = {"Sunday", "Monday", "Tuesday", "Wednesday",
                                       "Thursday", "Friday", "Saturday"};
    char clock_text[16], date_text[48];
    snprintf(clock_text, sizeof(clock_text), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
    snprintf(date_text, sizeof(date_text), "%s, %02d/%02d/%04d",
             days[clampi(tmv.tm_wday, 0, 6)], tmv.tm_mday, tmv.tm_mon + 1,
             tmv.tm_year + 1900);
    int cw = text_width(clock_text, 3);
    draw_text(c, px + (pw - cw) / 2 + 1, py + 18 + 1, clock_text, 3, 0x66000000u);
    draw_text(c, px + (pw - cw) / 2, py + 18, clock_text, 3, COL_WHITE);
    int dw = text_width(date_text, 1);
    draw_text(c, px + (pw - dw) / 2, py + 60, date_text, 1, COL_TEXT_DIM);
    if (avatar_img.px) draw_image_scaled(c, &avatar_img, px + 24, py + 106, 40, 40);
    else draw_icon_or_glyph(c, "user", px + 24, py + 106, 40, "U");
    char ul[96]; snprintf(ul, sizeof(ul), "%s", current_user);
    draw_text_clipped(c, px + 76, py + 108, pw - 110, ul, 2, COL_WHITE);
    draw_text(c, px + 76, py + 132, "JapOS - Locked", 1, 0x9fb0c8u);
    draw_text(c, px + 24, py + 168, "Press Enter or click to unlock", 1, COL_WHITE);
    draw_text(c, px + 24, py + 192, "Ctrl+L to lock | auto-lock in etc/ui.conf", 1, 0x9fb0c8u);
    if (logo_img.px) draw_image_scaled(c, &logo_img, px + pw - 44, py + 108, 28, 28);
}

static void compose(void) {
    struct canvas *c = &screen_canvas;
    canvas_full_clip(c);
    if (locked) {
        draw_lock_screen(c);
        scene_dirty = 0;
        return;
    }
    memcpy(backbuffer, wallpaper_px, (size_t)screen_w * (size_t)screen_h * sizeof(uint32_t));
    draw_desktop_icons(c);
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
    draw_taskbar(c);
    if (menu_open) draw_menu(c);
    draw_toast(c);
    if (confirm_action >= 0) draw_confirm(c);
    scene_dirty = 0;
}

static void blit_rect(struct rect r) {
    if (r.w <= 0 || r.h <= 0) return;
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

static void draw_cursor_patch(void) {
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
    struct fb_blit blit;
    blit.x = x;
    blit.y = y;
    blit.width = (uint32_t)pw;
    blit.height = (uint32_t)ph;
    blit.src_pitch = (uint32_t)w * 4u;
    blit.pixels = patch;
    ioctl(fb_fd, FBIO_BLIT, &blit);
    cursor_drawn_x = x;
    cursor_drawn_y = y;
}

static void present(void) {
    int cursor_moved = cursor_x != cursor_drawn_x || cursor_y != cursor_drawn_y;
    if (!scene_dirty && dirty_count == 0 && !cursor_moved) return;
    if (scene_dirty) {
        compose();
        /* compose() repaints the entire backbuffer: always blit the full
         * frame, otherwise partial dirty rects leave stale/black regions. */
        struct rect full = {0, 0, screen_w, screen_h};
        blit_rect(full);
        dirty_count = 0;
        draw_cursor_patch();
        return;
    }
    long area = 0;
    for (int i = 0; i < dirty_count; i++) area += (long)dirty[i].w * dirty[i].h;
    if (area > (long)screen_w * screen_h * 3 / 5) {
        struct rect full = {0, 0, screen_w, screen_h};
        blit_rect(full);
    } else {
        for (int i = 0; i < dirty_count; i++) blit_rect(dirty[i]);
        if (cursor_moved && dirty_count == 0) {
            struct rect old = {cursor_drawn_x, cursor_drawn_y, 16, 20};
            old.x = clampi(old.x, 0, screen_w);
            old.y = clampi(old.y, 0, screen_h);
            old.w = mini(old.w, screen_w - old.x);
            old.h = mini(old.h, screen_h - old.y);
            blit_rect(old);
        }
    }
    dirty_count = 0;
    draw_cursor_patch();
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
    int list_y = r.y + MENU_HEADER_H;
    for (int i = 0; i < visible; i++) {
        struct rect row = {r.x + 8, list_y + i * 44 + 2, r.w - 16, 40};
        if (point_in_rect(x, y, row)) return menu_scroll + i;
    }
    int sep_y = list_y + visible * 44 + 6;
    for (int i = 0; i < MENU_ACTIONS; i++) {
        struct rect row = {r.x + 8, sep_y + 8 + i * 38, r.w - 16, 34};
        if (point_in_rect(x, y, row)) return app_count + i;
    }
    return -1;
}

static struct rect confirm_rect(void) {
    struct rect r = {(screen_w - 440) / 2, (screen_h - 200) / 2, 440, 200};
    return r;
}
static struct rect confirm_btn_rect(int i) {
    struct rect r = confirm_rect();
    struct rect b = {r.x + 36 + i * 196, r.y + 138, 172, 38};
    return b;
}
static void draw_confirm(struct canvas *c) {
    fill_rect(c, 0, 0, screen_w, screen_h, 0x9905080eu);
    struct rect r = confirm_rect();
    round_rect(c, r.x + 5, r.y + 8, r.w, r.h, 16, 0x66000000u);
    round_rect(c, r.x, r.y, r.w, r.h, 16, 0xe81c2433u);
    round_rect_border(c, r.x, r.y, r.w, r.h, 16, 0x88ffffffu);
    const char *title = confirm_action == 0 ? "Restart JapOS?" : "Power off JapOS?";
    const char *btn = confirm_action == 0 ? "Restart" : "Power off";
    int tw = text_width(title, 2);
    draw_text(c, r.x + (r.w - tw) / 2, r.y + 22, title, 2, COL_WHITE);
    const char *msg = "This will end your current session.";
    int mw = text_width(msg, 1);
    draw_text(c, r.x + (r.w - mw) / 2, r.y + 62, msg, 1, COL_TEXT_DIM);
    for (int i = 0; i < 2; i++) {
        struct rect b = confirm_btn_rect(i);
        uint32_t bg = i == 1 ? (confirm_hover == i ? 0xd9424fu : 0xb8333fu)
                             : (confirm_hover == i ? 0x3d506bu : 0x2a3648u);
        round_rect(c, b.x, b.y, b.w, b.h, 9, bg);
        round_rect_border(c, b.x, b.y, b.w, b.h, 9, 0x55ffffffu);
        const char *label = i == 0 ? "Cancel" : btn;
        int lw = text_width(label, 1);
        draw_text(c, b.x + (b.w - lw) / 2, b.y + 11, label, 1, COL_WHITE);
    }
}
static void run_power_action(int action) {
    if (access("/bin/japos-power", X_OK) != 0) {
        show_toast("japos-power helper unavailable");
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[4];
        argv[0] = "/bin/japos-power";
        argv[1] = "--confirm";
        argv[2] = action ? "poweroff" : "reboot";
        argv[3] = NULL;
        execv(argv[0], argv);
        _exit(127);
    }
    if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
    }
}
static void confirm_choice(int choice) {
    int action = confirm_action;
    confirm_action = -1;
    confirm_hover = -1;
    invalidate_full();
    if (choice == 1 && action >= 0) run_power_action(action);
}

static void activate_menu_item(int item) {
    if (item >= 0 && item < app_count) {
        menu_open = 0;
        invalidate_full();
        launch_app(&apps[item]);
    } else if (item == app_count) {
        menu_open = 0;
        invalidate_full();
        cycle_wallpaper();
    } else if (item == app_count + 1) {
        menu_open = 0;
        do_lock_screen();
    } else if (item == app_count + 2) {
        menu_open = 0;
        confirm_action = 0;
        invalidate_full();
    } else if (item == app_count + 3) {
        menu_open = 0;
        confirm_action = 1;
        invalidate_full();
    } else if (item == app_count + 4) {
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
        invalidate_rect(0, screen_h - TASKBAR_H, screen_w, TASKBAR_H);
    }
    int new_task = -1;
    if (y >= screen_h - TASKBAR_H) {
        int count = taskbar_window_count();
        for (int i = 0; i < count; i++) {
            if (point_in_rect(x, y, taskbar_button_rect(i))) new_task = i;
        }
    }
    if (new_task != task_hover) {
        task_hover = new_task;
        invalidate_rect(0, screen_h - TASKBAR_H, screen_w, TASKBAR_H);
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
        if (hover_button_window) invalidate_window(hover_button_window);
        hover_win_button = new_button;
        hover_button_window = new_button_win;
        if (new_button_win) invalidate_window(new_button_win);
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
    if (left_down || left_up || wheel != 0 || moved) last_input_ms = now_ms();
    if (locked) {
        if (now_ms() >= lock_ignore_until_ms && left_down) do_unlock_screen();
        return;
    }
    if (confirm_action >= 0) {
        int hover = -1;
        for (int i = 0; i < 2; i++) {
            if (point_in_rect(x, y, confirm_btn_rect(i))) hover = i;
        }
        if (hover != confirm_hover) { confirm_hover = hover; invalidate_full(); }
        if (left_down && hover >= 0) confirm_choice(hover);
        return;
    }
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
            menu_open = 0;
            invalidate_full();
            if (point_in_rect(x, y, start_button_rect())) return;
        }
        if (point_in_rect(x, y, start_button_rect())) {
            menu_open = !menu_open;
            menu_hover = -1;
            menu_key_sel = -1;
            menu_scroll = 0;
            invalidate_full();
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
                        win->focused_widget = -1;
                        invalidate_window(win);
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
            desktop_selected = clicked;
            desktop_last_click = -1;
            invalidate_rect(0, 0, screen_w, screen_h - TASKBAR_H);
            launch_app(&apps[clicked]);
            return;
        }
        desktop_selected = clicked;
        desktop_last_click = clicked;
        desktop_last_click_ms = now;
        if (focused_window) set_focused(NULL);
        invalidate_rect(0, 0, screen_w, screen_h - TASKBAR_H);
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
    win->focused_widget = ids[next];
    caret_on = 1;
    invalidate_window(win);
    return 1;
}

static void handle_key(int keysym, const char *utf8, int utf8_len) {
    last_input_ms = now_ms();
    if (locked) {
        if (now_ms() >= lock_ignore_until_ms &&
            (keysym == GUI_KEY_ENTER || keysym == ' ' || keysym == GUI_KEY_ESCAPE)) {
            do_unlock_screen();
        }
        return;
    }
    if (confirm_action >= 0) {
        if (keysym == GUI_KEY_ESCAPE) confirm_choice(0);
        else if (keysym == GUI_KEY_ENTER || keysym == ' ') confirm_choice(1);
        return;
    }
    /* Ctrl+L locks the screen */
    if (keysym == 12) { do_lock_screen(); return; }
    if (menu_open) {
        int total = app_count + MENU_ACTIONS;
        if (keysym == GUI_KEY_ESCAPE) {
            menu_open = 0;
            invalidate_full();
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
            win->focused_widget = -1;
            invalidate_window(win);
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
                if (final == 'W') { /* Win/Super key */
                    menu_open = !menu_open;
                    invalidate_full();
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
    if (!locked && idle_lock_ms > 0 && last_input_ms > 0 && (uint32_t)(now - last_input_ms) >= idle_lock_ms) {
        do_lock_screen();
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

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    const char *home = getenv("HOME");
    if (home && home[0]) copy_str(home_dir, sizeof(home_dir), home);
    for (int i = 0; i < MAX_CLIENTS; i++) clients[i].fd = -1;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);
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
    screen_w = clampi((int)info.width, 320, 4096);
    screen_h = clampi((int)info.height, 240, 4096);
    cursor_x = screen_w / 2;
    cursor_y = screen_h / 2;
    listen_fd = ipc_create("ui", IPC_PUBLIC);
    if (listen_fd < 0) {
        if (errno == EADDRINUSE) {
            fprintf(stderr, "ui: window manager already running\n");
        } else {
            fprintf(stderr, "ui: cannot create IPC service: %s\n", strerror(errno));
        }
        close(fb_fd);
        return 1;
    }
    mouse_fd = open("/dev/mouse", O_RDONLY | O_NONBLOCK);
    if (mouse_fd < 0) {
        fprintf(stderr, "ui: cannot open /dev/mouse: %s\n", strerror(errno));
        close(listen_fd);
        close(fb_fd);
        return 1;
    }
    backbuffer = calloc((size_t)screen_w * (size_t)screen_h, sizeof(uint32_t));
    wallpaper_px = calloc((size_t)screen_w * (size_t)screen_h, sizeof(uint32_t));
    if (!backbuffer || !wallpaper_px) {
        fprintf(stderr, "ui: out of memory\n");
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
    load_ui_settings();
    load_app_usage();
    if (!avatar_img.px) load_image_file(avatar_path, &avatar_img);
    load_wallpaper_from_config();
    load_lock_wallpaper();
    load_logo();
    load_current_user();
    last_input_ms = now_ms();
    if (tcgetattr(0, &saved_term) == 0) {
        struct termios raw = saved_term;
        raw.c_lflag &= (unsigned int)~(ICANON | ECHO);
        if (tcsetattr(0, TCSANOW, &raw) == 0) term_saved = 1;
    }
    int graphics = 1;
    if (ioctl(fb_fd, FBIO_SET_GRAPHICS, &graphics) != 0) {
        fprintf(stderr, "ui: cannot enable graphics mode: %s\n", strerror(errno));
        if (term_saved) tcsetattr(0, TCSANOW, &saved_term);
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
                            int mx = events[j].x * screen_w / 1024;
                            int my = events[j].y * screen_h / 768;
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
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].used) disconnect_client(&clients[i]);
    }
    int graphics_off = 0;
    ioctl(fb_fd, FBIO_SET_GRAPHICS, &graphics_off);
    if (term_saved) tcsetattr(0, TCSANOW, &saved_term);
    close(mouse_fd);
    close(listen_fd);
    close(fb_fd);
    free(backbuffer);
    free(wallpaper_px);
    return 0;
}
