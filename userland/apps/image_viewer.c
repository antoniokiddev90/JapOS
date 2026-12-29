#include <dirent.h>
#include <errno.h>
#include <gui.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define WIDGET_PREV 1
#define WIDGET_NEXT 2
#define WIDGET_OPEN 3
#define WIDGET_PATH 4
#define WIDGET_STATUS 5
#define MAX_ENTRIES 512
#define PATH_MAX_LEN 512
#define NAME_MAX_LEN 256
#define ZOOM_FIT_INDEX 3

static const int zoom_levels[] = {25, 50, 75, 100, 125, 150, 200, 300, 400};
#define ZOOM_COUNT ((int)(sizeof(zoom_levels) / sizeof(zoom_levels[0])))

static gui_t *gui;
static int window_id;
static int win_w = 760;
static int win_h = 560;
static char current_path[PATH_MAX_LEN];
static int image_w;
static int image_h;
static int zoom_index = ZOOM_FIT_INDEX;
static char entries[MAX_ENTRIES][NAME_MAX_LEN];
static int entry_count;
static int entry_index = -1;
static char status_text[160];
static int status_is_error;
static char textbox_text[128];

static gui_color_t col_bg(void) { return GUI_RGB(238, 242, 247); }
static gui_color_t col_ink(void) { return GUI_RGB(24, 32, 48); }
static gui_color_t col_muted(void) { return GUI_RGB(96, 108, 128); }
static gui_color_t col_border(void) { return GUI_RGB(180, 192, 210); }
static gui_color_t col_panel(void) { return GUI_RGB(226, 232, 240); }
static gui_color_t col_error(void) { return GUI_RGB(190, 40, 40); }

static int area_x(void) { return 12; }
static int area_y(void) { return 58; }
static int area_w(void) { return win_w - 24; }
static int area_h(void) { return win_h - 58 - 44; }

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void dir_name(const char *path, char *out, size_t size) {
    const char *slash = strrchr(path, '/');
    size_t len;
    if (!slash) {
        snprintf(out, size, ".");
        return;
    }
    if (slash == path) {
        snprintf(out, size, "/");
        return;
    }
    len = (size_t)(slash - path);
    if (len >= size) len = size - 1;
    memcpy(out, path, len);
    out[len] = '\0';
}

static int has_image_extension(const char *name) {
    size_t len = strlen(name);
    if (len > 4 && strcasecmp(name + len - 4, ".jpg") == 0) return 1;
    if (len > 5 && strcasecmp(name + len - 5, ".jpeg") == 0) return 1;
    if (len > 4 && strcasecmp(name + len - 4, ".png") == 0) return 1;
    return 0;
}

static int compare_names(const void *a, const void *b) {
    int result = strcasecmp((const char *)a, (const char *)b);
    if (result != 0) return result;
    return strcmp((const char *)a, (const char *)b);
}

static void refresh_entries(void) {
    char dir[PATH_MAX_LEN];
    DIR *handle;
    struct dirent *entry;
    int i;
    entry_count = 0;
    entry_index = -1;
    if (!current_path[0]) return;
    dir_name(current_path, dir, sizeof(dir));
    handle = opendir(dir);
    if (!handle) return;
    while ((entry = readdir(handle)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        if (!has_image_extension(entry->d_name)) continue;
        if (entry_count >= MAX_ENTRIES) break;
        snprintf(entries[entry_count], NAME_MAX_LEN, "%s", entry->d_name);
        entry_count++;
    }
    closedir(handle);
    qsort(entries, (size_t)entry_count, NAME_MAX_LEN, compare_names);
    for (i = 0; i < entry_count; i++) {
        if (strcmp(entries[i], base_name(current_path)) == 0) {
            entry_index = i;
            break;
        }
    }
}

static uint32_t read_be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int parse_png(FILE *file, int *out_w, int *out_h) {
    unsigned char head[24];
    static const unsigned char signature[8] = {0x89, 0x50, 0x4e, 0x47,
                                               0x0d, 0x0a, 0x1a, 0x0a};
    uint32_t w;
    uint32_t h;
    if (fseek(file, 0, SEEK_SET) != 0) return -1;
    if (fread(head, 1, sizeof(head), file) != sizeof(head)) return -1;
    if (memcmp(head, signature, 8) != 0) return -1;
    if (memcmp(head + 12, "IHDR", 4) != 0) return -1;
    w = read_be32(head + 16);
    h = read_be32(head + 20);
    if (w == 0 || h == 0 || w > 65536 || h > 65536) return 0;
    *out_w = (int)w;
    *out_h = (int)h;
    return 1;
}

static int parse_jpeg(FILE *file, int *out_w, int *out_h) {
    int i;
    if (fseek(file, 0, SEEK_SET) != 0) return -1;
    if (fgetc(file) != 0xff || fgetc(file) != 0xd8) return -1;
    for (i = 0; i < 512; i++) {
        int marker;
        int hi;
        int lo;
        int length;
        int c;
        do {
            c = fgetc(file);
            if (c == EOF) return -1;
        } while (c != 0xff);
        do {
            marker = fgetc(file);
            if (marker == EOF) return -1;
        } while (marker == 0xff);
        if (marker == 0x00) continue;
        if (marker == 0xd9 || marker == 0xda) return -1;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd8)) continue;
        hi = fgetc(file);
        lo = fgetc(file);
        if (hi == EOF || lo == EOF) return -1;
        length = (hi << 8) | lo;
        if (length < 2) return -1;
        if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 &&
            marker != 0xc8 && marker != 0xcc) {
            int precision = fgetc(file);
            int hh = fgetc(file);
            int hl = fgetc(file);
            int wh = fgetc(file);
            int wl = fgetc(file);
            if (precision == EOF || hh == EOF || hl == EOF || wh == EOF ||
                wl == EOF)
                return -1;
            *out_h = (hh << 8) | hl;
            *out_w = (wh << 8) | wl;
            if (*out_w <= 0 || *out_h <= 0) return 0;
            return 1;
        }
        if (fseek(file, length - 2, SEEK_CUR) != 0) return -1;
    }
    return -1;
}

static int probe_image(const char *path, int *out_w, int *out_h) {
    FILE *file = fopen(path, "rb");
    int saved;
    int result;
    *out_w = 0;
    *out_h = 0;
    if (!file) return -1;
    result = parse_png(file, out_w, out_h);
    if (result < 0) result = parse_jpeg(file, out_w, out_h);
    saved = errno;
    fclose(file);
    errno = saved;
    return result;
}

static void compose_status(void) {
    if (status_is_error) return;
    if (!current_path[0]) {
        snprintf(status_text, sizeof(status_text), "No image loaded");
        return;
    }
    if (image_w > 0 && entry_count > 0 && entry_index >= 0) {
        snprintf(status_text, sizeof(status_text),
                 "%.34s - %dx%d - %d/%d - %d%%", base_name(current_path),
                 image_w, image_h, entry_index + 1, entry_count,
                 zoom_levels[zoom_index]);
    } else if (image_w > 0) {
        snprintf(status_text, sizeof(status_text), "%.40s - %dx%d - %d%%",
                 base_name(current_path), image_w, image_h,
                 zoom_levels[zoom_index]);
    } else if (entry_count > 0 && entry_index >= 0) {
        snprintf(status_text, sizeof(status_text), "%.40s - %d/%d - %d%%",
                 base_name(current_path), entry_index + 1, entry_count,
                 zoom_levels[zoom_index]);
    } else {
        snprintf(status_text, sizeof(status_text), "%.48s - %d%%",
                 base_name(current_path), zoom_levels[zoom_index]);
    }
}

static void draw_status(void) {
    const char *hint = "Left/Right browse  Wheel/+/- zoom  0 fit  Esc close";
    int hint_x;
    compose_status();
    gui_fill_rect(gui, window_id, 0, win_h - 38, win_w, 38, col_bg());
    gui_label(gui, window_id, WIDGET_STATUS, 12, win_h - 30,
              status_is_error ? col_error() : col_ink(), status_text);
    hint_x = win_w - 12 - gui_text_width(hint, 1);
    if (hint_x > win_w / 2)
        gui_text(gui, window_id, hint_x, win_h - 30, 1, col_muted(), hint);
}

static void draw_checker(int x, int y, int w, int h) {
    int px;
    int py;
    uint8_t *pixels;
    if (w <= 0 || h <= 0) return;
    pixels = malloc((size_t)w * (size_t)h * 4);
    if (!pixels) {
        gui_fill_rect(gui, window_id, x, y, w, h, GUI_WHITE);
        return;
    }
    for (py = 0; py < h; py++) {
        for (px = 0; px < w; px++) {
            uint8_t *p = pixels + ((size_t)py * (size_t)w + (size_t)px) * 4;
            unsigned char shade = ((px / 16 + py / 16) & 1) ? 203 : 255;
            p[0] = shade;
            p[1] = shade == 255 ? 255 : 212;
            p[2] = shade == 255 ? 255 : 224;
            p[3] = 255;
        }
    }
    gui_draw_image_rgba(gui, window_id, x, y, w, h, pixels);
    free(pixels);
}

static void image_rect(int *out_x, int *out_y, int *out_w, int *out_h) {
    int aw = area_w();
    int ah = area_h();
    int fit_w;
    int fit_h;
    int w;
    int h;
    if (image_w <= 0 || image_h <= 0) {
        w = aw * zoom_levels[zoom_index] / 100;
        if (w < 1) w = 1;
        if (w > 960) w = 960;
        *out_x = area_x() + (aw - w) / 2;
        *out_y = area_y();
        *out_w = w;
        *out_h = -1;
        return;
    }
    if ((long long)aw * image_h <= (long long)ah * image_w) {
        fit_w = aw;
        fit_h = (int)((long long)aw * image_h / image_w);
    } else {
        fit_h = ah;
        fit_w = (int)((long long)ah * image_w / image_h);
    }
    if (fit_w < 1) fit_w = 1;
    if (fit_h < 1) fit_h = 1;
    w = fit_w * zoom_levels[zoom_index] / 100;
    h = fit_h * zoom_levels[zoom_index] / 100;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > 960) {
        h = h * 960 / w;
        w = 960;
    }
    if (h > 660) {
        w = w * 660 / h;
        h = 660;
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *out_x = area_x() + (aw - w) / 2;
    *out_y = area_y() + (ah - h) / 2;
    *out_w = w;
    *out_h = h;
}

static void draw_scene(void) {
    int ax = area_x();
    int ay = area_y();
    int aw = area_w();
    int ah = area_h();
    gui_clear(gui, window_id, col_bg());
    gui_fill_rect(gui, window_id, ax, ay, aw, ah, col_panel());
    if (current_path[0]) {
        int x;
        int y;
        int w;
        int h;
        int cx;
        int cy;
        int cw;
        int ch;
        image_rect(&x, &y, &w, &h);
        cx = x < ax ? ax : x;
        cy = y < ay ? ay : y;
        cw = (h > 0 ? x + w : ax + aw) - cx;
        ch = (h > 0 ? y + h : ay + ah) - cy;
        if (cx + cw > ax + aw) cw = ax + aw - cx;
        if (cy + ch > ay + ah) ch = ay + ah - cy;
        draw_checker(cx, cy, cw, ch);
        gui_draw_image_file(gui, window_id, current_path, x, y, w, h);
        gui_fill_rect(gui, window_id, 0, 0, win_w, ay, col_bg());
        gui_fill_rect(gui, window_id, 0, ay + ah, win_w, win_h - ay - ah,
                      col_bg());
        gui_fill_rect(gui, window_id, 0, ay, ax, ah, col_bg());
        gui_fill_rect(gui, window_id, ax + aw, ay, win_w - ax - aw, ah,
                      col_bg());
    } else {
        const char *line1 = "No image loaded";
        const char *line2 = "Type a JPEG or PNG path above and press Enter";
        gui_text(gui, window_id,
                 ax + (aw - gui_text_width(line1, 2)) / 2, ay + ah / 2 - 28,
                 2, col_ink(), line1);
        gui_text(gui, window_id,
                 ax + (aw - gui_text_width(line2, 1)) / 2, ay + ah / 2 + 12,
                 1, col_muted(), line2);
    }
    gui_line(gui, window_id, ax, ay, ax + aw - 1, ay, col_border());
    gui_line(gui, window_id, ax, ay + ah - 1, ax + aw - 1, ay + ah - 1,
             col_border());
    gui_line(gui, window_id, ax, ay, ax, ay + ah - 1, col_border());
    gui_line(gui, window_id, ax + aw - 1, ay, ax + aw - 1, ay + ah - 1,
             col_border());
    draw_status();
    gui_present(gui, window_id);
}

static void set_error(const char *message) {
    snprintf(status_text, sizeof(status_text), "%.150s", message);
    status_is_error = 1;
}

static int open_image(const char *path) {
    char trimmed[PATH_MAX_LEN];
    char message[PATH_MAX_LEN + 64];
    size_t len;
    const char *start = path;
    int parsed;
    int new_w = 0;
    int new_h = 0;
    while (*start == ' ' || *start == '\t') start++;
    snprintf(trimmed, sizeof(trimmed), "%s", start);
    len = strlen(trimmed);
    while (len > 0 && (trimmed[len - 1] == ' ' || trimmed[len - 1] == '\t' ||
                       trimmed[len - 1] == '\r' || trimmed[len - 1] == '\n'))
        trimmed[--len] = '\0';
    if (len == 0) {
        set_error("Error: empty path");
        draw_status();
        gui_present(gui, window_id);
        return -1;
    }
    parsed = probe_image(trimmed, &new_w, &new_h);
    if (parsed < 0) {
        if (errno == ENOENT || errno == EACCES || errno == ENOTDIR) {
            snprintf(message, sizeof(message), "Error: cannot open %.60s: %s",
                     base_name(trimmed), strerror(errno));
        } else {
            snprintf(message, sizeof(message),
                     "Error: %.60s is not a JPEG or PNG image",
                     base_name(trimmed));
        }
        set_error(message);
        draw_status();
        gui_present(gui, window_id);
        return -1;
    }
    if (gui_draw_image_file(gui, window_id, trimmed, 0, 0, 1, 1) < 0) {
        gui_fill_rect(gui, window_id, 0, 0, 1, 1, col_bg());
        snprintf(message, sizeof(message),
                 "Error: cannot decode %.60s (JPEG/PNG only)",
                 base_name(trimmed));
        set_error(message);
        draw_status();
        gui_present(gui, window_id);
        return -1;
    }
    snprintf(current_path, sizeof(current_path), "%s", trimmed);
    image_w = new_w;
    image_h = new_h;
    zoom_index = ZOOM_FIT_INDEX;
    status_is_error = 0;
    refresh_entries();
    snprintf(message, sizeof(message), "Image Viewer - %.100s",
             base_name(current_path));
    gui_set_title(gui, window_id, message);
    snprintf(textbox_text, sizeof(textbox_text), "%.127s", current_path);
    gui_textbox(gui, window_id, WIDGET_PATH, 256, 10, win_w - 268, 36,
                current_path);
    draw_scene();
    return 0;
}

static void navigate(int delta) {
    char dir[PATH_MAX_LEN];
    int start;
    int tries;
    if (!current_path[0]) {
        set_error("Error: no image loaded yet");
        draw_status();
        gui_present(gui, window_id);
        return;
    }
    refresh_entries();
    if (entry_count == 0) {
        set_error("Error: no JPEG/PNG images in this folder");
        draw_status();
        gui_present(gui, window_id);
        return;
    }
    dir_name(current_path, dir, sizeof(dir));
    start = entry_index;
    if (start < 0) start = delta > 0 ? -1 : 0;
    for (tries = 1; tries <= entry_count; tries++) {
        int index = (start + delta * tries) % entry_count;
        char candidate[PATH_MAX_LEN];
        if (index < 0) index += entry_count;
        if (strcmp(dir, ".") == 0) {
            snprintf(candidate, sizeof(candidate), "%s", entries[index]);
        } else if (strcmp(dir, "/") == 0) {
            snprintf(candidate, sizeof(candidate), "/%s", entries[index]);
        } else {
            snprintf(candidate, sizeof(candidate), "%s/%s", dir,
                     entries[index]);
        }
        if (open_image(candidate) == 0) return;
        refresh_entries();
        if (entry_count == 0) break;
    }
}

static void change_zoom(int steps) {
    int next = zoom_index + steps;
    if (!current_path[0]) return;
    if (next < 0) next = 0;
    if (next >= ZOOM_COUNT) next = ZOOM_COUNT - 1;
    if (next == zoom_index) return;
    zoom_index = next;
    draw_scene();
}

static void reset_zoom(void) {
    if (!current_path[0] || zoom_index == ZOOM_FIT_INDEX) return;
    zoom_index = ZOOM_FIT_INDEX;
    draw_scene();
}

static int create_widgets(const char *initial_path) {
    if (gui_button(gui, window_id, WIDGET_PREV, 12, 10, 72, 36, "Prev") < 0)
        return -1;
    gui_button(gui, window_id, WIDGET_NEXT, 92, 10, 72, 36, "Next");
    gui_button(gui, window_id, WIDGET_OPEN, 172, 10, 72, 36, "Open");
    snprintf(textbox_text, sizeof(textbox_text), "%.127s", initial_path);
    gui_textbox(gui, window_id, WIDGET_PATH, 256, 10, win_w - 268, 36,
                initial_path);
    gui_label(gui, window_id, WIDGET_STATUS, 12, win_h - 30, col_ink(), "");
    return 0;
}

int main(int argc, char **argv) {
    const char *initial = "/usr/share/wallpapers/default.jpg";
    char path_copy[PATH_MAX_LEN];
    if (argc > 2) {
        fprintf(stderr, "usage: image_viewer [image.jpg|image.png]\n");
        return 1;
    }
    if (argc == 2) initial = argv[1];
    snprintf(path_copy, sizeof(path_copy), "%s", initial);
    gui = gui_connect("image_viewer");
    if (!gui) {
        fprintf(stderr, "image_viewer: start the window manager first (ui)\n");
        return 1;
    }
    window_id = gui_create_window(gui, "Image Viewer", 760, 560,
                                  "image_viewer");
    if (window_id < 0) {
        fprintf(stderr, "image_viewer: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, window_id, &win_w, &win_h);
    if (create_widgets(path_copy) < 0) {
        fprintf(stderr, "image_viewer: cannot create widgets: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    if (open_image(path_copy) < 0) draw_scene();
    for (;;) {
        struct gui_event event;
        int result = gui_wait_event(gui, &event);
        int wheel_steps = 0;
        int done = 0;
        if (result < 0) {
            fprintf(stderr, "image_viewer: disconnected: %s\n",
                    strerror(errno));
            gui_disconnect(gui);
            return 1;
        }
        for (;;) {
            if (event.type == GUI_EV_CLOSE) {
                done = 1;
            } else if (event.type == GUI_EV_BUTTON) {
                if (event.widget == WIDGET_PREV) navigate(-1);
                if (event.widget == WIDGET_NEXT) navigate(1);
                if (event.widget == WIDGET_OPEN) open_image(textbox_text);
            } else if (event.type == GUI_EV_TEXT &&
                       event.widget == WIDGET_PATH) {
                snprintf(textbox_text, sizeof(textbox_text), "%s",
                         event.text);
            } else if (event.type == GUI_EV_TEXT_ENTER &&
                       event.widget == WIDGET_PATH) {
                snprintf(textbox_text, sizeof(textbox_text), "%s",
                         event.text);
                open_image(event.text);
            } else if (event.type == GUI_EV_MOUSE && event.wheel != 0) {
                wheel_steps += event.wheel > 0 ? 1 : -1;
            } else if (event.type == GUI_EV_KEY) {
                if (event.key == GUI_KEY_ESCAPE) {
                    done = 1;
                } else if (event.key == GUI_KEY_LEFT ||
                           event.key == GUI_KEY_PAGE_UP) {
                    navigate(-1);
                } else if (event.key == GUI_KEY_RIGHT ||
                           event.key == GUI_KEY_PAGE_DOWN) {
                    navigate(1);
                } else if (event.key == '+' || event.key == '=') {
                    change_zoom(1);
                } else if (event.key == '-' || event.key == '_') {
                    change_zoom(-1);
                } else if (event.key == '0' || event.key == 'f' ||
                           event.key == 'F') {
                    reset_zoom();
                }
            }
            if (done) break;
            if (gui_poll_event(gui, &event, 0) != 1) break;
        }
        if (done) break;
        if (wheel_steps != 0) change_zoom(wheel_steps);
    }
    gui_destroy_window(gui, window_id);
    gui_disconnect(gui);
    return 0;
}
