#include <errno.h>
#include <gui.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_BENCH_WINDOWS 8
#define MENU_BUTTON_BASE 1
#define MENU_STATUS_LABEL 4
#define TYPING_TEXTBOX 1

enum bench_scenario {
    SCENARIO_COMMANDS,
    SCENARIO_DRAG,
    SCENARIO_MENU,
    SCENARIO_TYPING,
    SCENARIO_SCROLL,
    SCENARIO_IMAGE,
    SCENARIO_SURFACE
};

struct bench {
    gui_t *gui;
    enum bench_scenario scenario;
    uint8_t *image;
    int image_width;
    int image_height;
};

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void usage(void) {
    printf("usage: guibench [--scenario NAME] [--frames N] [--windows N]\n");
    printf("                [--width N] [--height N] [--no-sync]\n");
    printf("       guibench --help\n");
    printf("scenarios: commands drag menu typing scroll image surface\n");
}

static const char *scenario_name(enum bench_scenario scenario) {
    switch (scenario) {
    case SCENARIO_DRAG: return "drag";
    case SCENARIO_MENU: return "menu";
    case SCENARIO_TYPING: return "typing";
    case SCENARIO_SCROLL: return "scroll";
    case SCENARIO_IMAGE: return "image";
    case SCENARIO_SURFACE: return "surface";
    case SCENARIO_COMMANDS:
    default: return "commands";
    }
}

static int parse_scenario(const char *name, enum bench_scenario *scenario) {
    if (strcmp(name, "commands") == 0) *scenario = SCENARIO_COMMANDS;
    else if (strcmp(name, "drag") == 0) *scenario = SCENARIO_DRAG;
    else if (strcmp(name, "menu") == 0) *scenario = SCENARIO_MENU;
    else if (strcmp(name, "typing") == 0) *scenario = SCENARIO_TYPING;
    else if (strcmp(name, "scroll") == 0) *scenario = SCENARIO_SCROLL;
    else if (strcmp(name, "image") == 0) *scenario = SCENARIO_IMAGE;
    else if (strcmp(name, "surface") == 0) *scenario = SCENARIO_SURFACE;
    else return -1;
    return 0;
}

static int min_int(int a, int b) {
    return a < b ? a : b;
}

static int max_int(int a, int b) {
    return a > b ? a : b;
}

static int clamp_int(int value, int low, int high) {
    return min_int(max_int(value, low), high);
}

static int triangle_wave(int position, int range) {
    if (range <= 0) return 0;
    int period = range * 2;
    int phase = position % period;
    if (phase < 0) phase += period;
    return phase <= range ? phase : period - phase;
}

static uint32_t frame_color(int frame, int index, int salt) {
    uint32_t value = (uint32_t)(frame * 1103515245 + index * 12345 + salt * 2654435761u);
    value ^= value >> 13;
    value *= 1274126177u;
    value ^= value >> 16;
    return GUI_RGB((value >> 16) & 0xff, (value >> 8) & 0xff, value & 0xff);
}

static void draw_commands(struct bench *bench, int win, int width, int height,
                          int frame, int w, long *messages) {
    gui_t *gui = bench->gui;
    gui_clear(gui, win, frame_color(frame, w, 1));
    (*messages)++;
    for (int i = 0; i < 40; i++) {
        int x = (frame * 7 + i * 53 + w * 31) % (width - 90);
        int y = 36 + (frame * 5 + i * 37 + w * 17) % (height - 110);
        gui_fill_rect(gui, win, x, y, 72, 42, frame_color(frame, i, w + 2));
        (*messages)++;
    }
    for (int i = 0; i < 16; i++) {
        int cx = 50 + (frame * 11 + i * 61 + w * 23) % (width - 100);
        int cy = 70 + (frame * 3 + i * 43) % (height - 120);
        gui_circle(gui, win, cx, cy, 18 + (i % 5) * 4, i & 1,
                   frame_color(frame, i, w + 9));
        (*messages)++;
    }
    for (int i = 0; i < 16; i++) {
        int x1 = (i * 47 + frame * 3) % width;
        int y1 = 40 + (i * 29) % (height - 70);
        int x2 = (x1 + 120 + frame) % width;
        int y2 = 40 + (y1 + 80) % (height - 70);
        gui_line(gui, win, x1, y1, x2, y2, frame_color(frame, i, w + 15));
        (*messages)++;
    }
    char line[64];
    snprintf(line, sizeof(line), "frame %d window %d", frame, w + 1);
    gui_text(gui, win, 16, height - 28, 1, GUI_WHITE, line);
    (*messages)++;
    gui_present(gui, win);
    (*messages)++;
}

static void drag_card_size(int width, int height, int *card_width,
                           int *card_height) {
    *card_width = width > 360 ? 280 : max_int(48, width - 40);
    *card_height = height > 260 ? 170 : max_int(36, height - 40);
}

static void drag_card_position(int width, int height, int frame, int *x,
                               int *y) {
    int card_width;
    int card_height;
    drag_card_size(width, height, &card_width, &card_height);
    int range_x = max_int(0, width - 48 - card_width);
    int range_y = max_int(0, height - 96 - card_height);
    *x = 24 + triangle_wave(frame * 6, range_x);
    *y = 56 + triangle_wave(frame * 3, range_y);
}

static void setup_drag(struct bench *bench, int win, int width, int height) {
    gui_t *gui = bench->gui;
    gui_clear(gui, win, GUI_RGB(232, 237, 244));
    gui_text(gui, win, 16, 14, 2, GUI_RGB(24, 32, 44), "drag");
    gui_text(gui, win, 110, 22, 1, GUI_RGB(90, 102, 118),
             "large window, small moving damage");
    int columns = max_int(1, (width - 32) / 150);
    int rows = max_int(1, (height - 96) / 92);
    for (int row = 0; row < rows; row++) {
        for (int col = 0; col < columns; col++) {
            int x = 16 + col * 150;
            int y = 56 + row * 92;
            int index = row * columns + col;
            gui_round_rect(gui, win, x, y, 134, 76, 8, GUI_WHITE,
                           GUI_RGB(196, 206, 219));
            gui_circle(gui, win, x + 24, y + 24, 12, 1,
                       frame_color(7, index, 21));
            char line[48];
            snprintf(line, sizeof(line), "card %d", index + 1);
            gui_text(gui, win, x + 46, y + 16, 1, GUI_RGB(24, 32, 44),
                     line);
            gui_fill_rect(gui, win, x + 16, y + 48, 102, 6,
                          GUI_RGB(214, 222, 233));
            gui_fill_rect(gui, win, x + 16, y + 60, 72, 6,
                          GUI_RGB(226, 232, 240));
        }
    }
    gui_text(gui, win, 16, height - 26, 1, GUI_RGB(90, 102, 118),
             "only the moving card area is redrawn each frame");
}

static void draw_drag(struct bench *bench, int win, int width, int height,
                      int frame, int w, long *messages) {
    gui_t *gui = bench->gui;
    int card_width;
    int card_height;
    int old_x;
    int old_y;
    int x;
    int y;
    drag_card_size(width, height, &card_width, &card_height);
    drag_card_position(width, height, frame > 0 ? frame - 1 : 0, &old_x,
                       &old_y);
    drag_card_position(width, height, frame, &x, &y);
    gui_fill_rect(gui, win, old_x, old_y, card_width, card_height,
                  GUI_RGB(232, 237, 244));
    (*messages)++;
    for (int gy = 56; gy < height - 40; gy += 92) {
        if (gy >= old_y && gy < old_y + card_height) {
            gui_line(gui, win, old_x, gy, old_x + card_width, gy,
                     GUI_RGB(214, 222, 233));
            (*messages)++;
        }
    }
    gui_round_rect(gui, win, x, y, card_width, card_height, 10, GUI_WHITE,
                   GUI_RGB(120, 140, 165));
    (*messages)++;
    gui_fill_rect(gui, win, x, y, card_width, 30, GUI_RGB(38, 92, 168));
    (*messages)++;
    char line[64];
    snprintf(line, sizeof(line), "dragging window %d", w + 1);
    gui_text(gui, win, x + 12, y + 8, 1, GUI_WHITE, line);
    (*messages)++;
    gui_circle(gui, win, x + card_width - 18, y + 15, 7, 1,
               GUI_RGB(230, 90, 80));
    (*messages)++;
    for (int i = 0; i < 5; i++) {
        int line_y = y + 48 + i * 20;
        if (line_y + 8 >= y + card_height) break;
        gui_fill_rect(gui, win, x + 16, line_y,
                      card_width - 32 - (i % 3) * 36, 8,
                      GUI_RGB(214, 222, 233));
        (*messages)++;
    }
    snprintf(line, sizeof(line), "frame %d at %d,%d", frame, x, y);
    if (card_height > 64)
        gui_text(gui, win, x + 16, y + card_height - 24, 1,
                 GUI_RGB(90, 102, 118), line);
    (*messages)++;
    gui_present(gui, win);
    (*messages)++;
}

static const char *const menu_items[] = {
    "New Window", "Open File", "Save", "Save As", "Close",
    "Cut", "Copy", "Paste", "Select All", "Find",
    "Preferences", "Quit"
};

static void setup_menu(struct bench *bench, int win, int width, int height) {
    gui_t *gui = bench->gui;
    gui_clear(gui, win, GUI_RGB(238, 242, 247));
    gui_button(gui, win, MENU_BUTTON_BASE, 16, 12, 88, 32, "File");
    gui_button(gui, win, MENU_BUTTON_BASE + 1, 112, 12, 88, 32, "Edit");
    gui_button(gui, win, MENU_BUTTON_BASE + 2, 208, 12, 88, 32, "View");
    gui_label(gui, win, MENU_STATUS_LABEL, 312, 20, GUI_RGB(90, 102, 118),
              "hover: -");
    if (width < 420)
        gui_label(gui, win, MENU_STATUS_LABEL, 16, height - 26,
                  GUI_RGB(90, 102, 118), "hover: -");
}

static void draw_menu(struct bench *bench, int win, int width, int height,
                      int frame, int w, long *messages) {
    gui_t *gui = bench->gui;
    int item_count = (int)(sizeof(menu_items) / sizeof(menu_items[0]));
    int row_height = 30;
    int visible = clamp_int((height - 112) / row_height, 1, item_count);
    int open = (frame / 30) % 2 == 0;
    int hover = frame % visible;
    gui_fill_rect(gui, win, 0, 52, width, max_int(0, height - 52),
                  GUI_RGB(238, 242, 247));
    (*messages)++;
    char line[64];
    if (!open) {
        gui_round_rect(gui, win, 16, 60, min_int(320, width - 32), 44, 8,
                       GUI_WHITE, GUI_RGB(196, 206, 219));
        (*messages)++;
        gui_text(gui, win, 32, 74, 1, GUI_RGB(90, 102, 118),
                 "menu closed");
        (*messages)++;
        snprintf(line, sizeof(line), "hover: - frame %d", frame);
    } else {
        int panel_width = min_int(320, width - 32);
        int panel_height = visible * row_height + 16;
        gui_round_rect(gui, win, 16, 60, panel_width, panel_height, 8,
                       GUI_WHITE, GUI_RGB(170, 184, 201));
        (*messages)++;
        for (int i = 0; i < visible; i++) {
            int y = 68 + i * row_height;
            if (i == hover) {
                gui_fill_rect(gui, win, 22, y, panel_width - 12,
                              row_height - 4, GUI_RGB(38, 92, 168));
                (*messages)++;
            }
            gui_text(gui, win, 36, y + 7, 1,
                     i == hover ? GUI_WHITE : GUI_RGB(24, 32, 44),
                     menu_items[i]);
            (*messages)++;
            snprintf(line, sizeof(line), "Ctrl+%c", 'A' + i);
            gui_text(gui, win, 16 + panel_width - 76, y + 7, 1,
                     i == hover ? GUI_WHITE : GUI_RGB(140, 152, 168), line);
            (*messages)++;
            if (i == 4 && i + 1 < visible) {
                gui_line(gui, win, 28, y + row_height - 2,
                         16 + panel_width - 12, y + row_height - 2,
                         GUI_RGB(220, 227, 236));
                (*messages)++;
            }
        }
        snprintf(line, sizeof(line), "hover: %s", menu_items[hover]);
    }
    gui_label(gui, win, MENU_STATUS_LABEL,
              width < 420 ? 16 : 312,
              width < 420 ? height - 26 : 20,
              GUI_RGB(90, 102, 118), line);
    (*messages)++;
    snprintf(line, sizeof(line), "menu window %d frame %d", w + 1, frame);
    gui_text(gui, win, 16, height - 26, 1, GUI_RGB(90, 102, 118), line);
    (*messages)++;
    gui_present(gui, win);
    (*messages)++;
}

static void typing_geometry(int width, int height, int *visible_lines,
                            int *chars_per_line) {
    *visible_lines = clamp_int((height - 150) / 22, 1, 24);
    *chars_per_line = clamp_int(((width - 96) / 8 / 4) * 4, 8, 72);
}

static void setup_typing(struct bench *bench, int win, int width, int height) {
    gui_t *gui = bench->gui;
    gui_clear(gui, win, GUI_RGB(250, 250, 248));
    gui_fill_rect(gui, win, 0, 0, width, 44, GUI_RGB(38, 44, 56));
    gui_text(gui, win, 16, 14, 1, GUI_WHITE, "typing - notes.txt");
    gui_textbox(gui, win, TYPING_TEXTBOX, 16, height - 52,
                max_int(80, width - 32), 36, "type here");
}

static void draw_typing(struct bench *bench, int win, int width, int height,
                        int frame, int w, long *messages) {
    static const char sample[] =
        "the quick brown fox jumps over the lazy dog 0123456789 "
        "pack my box with five dozen liquor jugs ";
    gui_t *gui = bench->gui;
    int visible_lines;
    int chars_per_line;
    typing_geometry(width, height, &visible_lines, &chars_per_line);
    int cycle = visible_lines * chars_per_line;
    int position = (frame * 4) % cycle;
    int current_line = position / chars_per_line;
    int shown = position % chars_per_line + 4;
    if (position < 4) {
        gui_fill_rect(gui, win, 0, 44, width, max_int(0, height - 110),
                      GUI_RGB(250, 250, 248));
        (*messages)++;
        for (int i = 0; i < visible_lines; i++) {
            char number[16];
            snprintf(number, sizeof(number), "%3d", i + 1);
            gui_text(gui, win, 12, 56 + i * 22, 1,
                     GUI_RGB(150, 158, 170), number);
            (*messages)++;
        }
    }
    int y = 56 + current_line * 22;
    gui_fill_rect(gui, win, 52, y - 2, max_int(0, width - 64), 20,
                  GUI_RGB(250, 250, 248));
    (*messages)++;
    char line[96];
    int sample_len = (int)strlen(sample);
    int offset = (current_line * 13 + w * 7) % sample_len;
    int count = min_int(shown, (int)sizeof(line) - 1);
    for (int i = 0; i < count; i++)
        line[i] = sample[(offset + i) % sample_len];
    line[count] = '\0';
    gui_text(gui, win, 56, y, 1, GUI_RGB(24, 32, 44), line);
    (*messages)++;
    if ((frame & 1) == 0) {
        gui_fill_rect(gui, win, 56 + shown * GUI_FONT_WIDTH, y, 2, 16,
                      GUI_RGB(38, 92, 168));
        (*messages)++;
    }
    gui_fill_rect(gui, win, 0, height - 66, width, 14,
                  GUI_RGB(238, 240, 243));
    (*messages)++;
    snprintf(line, sizeof(line), "window %d frame %d line %d col %d",
             w + 1, frame, current_line + 1, shown);
    gui_text(gui, win, 16, height - 66, 1, GUI_RGB(90, 102, 118), line);
    (*messages)++;
    gui_present(gui, win);
    (*messages)++;
}

static void draw_scroll(struct bench *bench, int win, int width, int height,
                        int frame, int w, long *messages) {
    gui_t *gui = bench->gui;
    int row_height = 28;
    int header = 48;
    int visible = max_int(1, (height - header - 32) / row_height + 2);
    int first_item = (frame * 4) / row_height;
    int offset = (frame * 4) % row_height;
    gui_clear(gui, win, GUI_WHITE);
    (*messages)++;
    gui_fill_rect(gui, win, 0, 0, width, header, GUI_RGB(38, 44, 56));
    (*messages)++;
    gui_text(gui, win, 16, 16, 1, GUI_WHITE, "scroll - item list");
    (*messages)++;
    for (int i = 0; i < visible; i++) {
        int item = first_item + i;
        int y = header + i * row_height - offset;
        if (y + row_height < header || y > height - 32) continue;
        if (item & 1) {
            gui_fill_rect(gui, win, 0, y, width - 18, row_height,
                          GUI_RGB(242, 245, 249));
            (*messages)++;
        }
        gui_circle(gui, win, 26, y + row_height / 2, 9, 1,
                   frame_color(3, item, w + 31));
        (*messages)++;
        char line[80];
        snprintf(line, sizeof(line), "item %04d", item);
        gui_text(gui, win, 48, y + 6, 1, GUI_RGB(24, 32, 44), line);
        (*messages)++;
        snprintf(line, sizeof(line), "row %d of a long list", item);
        gui_text(gui, win, 160, y + 6, 1, GUI_RGB(120, 132, 148), line);
        (*messages)++;
        gui_line(gui, win, 48, y + row_height - 1, width - 26,
                 y + row_height - 1, GUI_RGB(228, 233, 240));
        (*messages)++;
    }
    int track_height = max_int(24, height - header - 32);
    int thumb_height = max_int(24, track_height / 6);
    int thumb_y = header + triangle_wave(frame * 2,
                                         max_int(0, track_height -
                                                        thumb_height));
    gui_fill_rect(gui, win, width - 14, header, 8, track_height,
                  GUI_RGB(226, 232, 240));
    (*messages)++;
    gui_fill_rect(gui, win, width - 14, thumb_y, 8, thumb_height,
                  GUI_RGB(150, 164, 182));
    (*messages)++;
    char line[64];
    snprintf(line, sizeof(line), "scroll window %d frame %d first %d",
             w + 1, frame, first_item);
    gui_text(gui, win, 16, height - 24, 1, GUI_RGB(90, 102, 118), line);
    (*messages)++;
    gui_present(gui, win);
    (*messages)++;
}

static void image_dimensions(struct bench *bench, int width, int height) {
    bench->image_width = clamp_int(min_int(width - 32, 512), 16, 512);
    bench->image_height = clamp_int(min_int(height - 96, 320), 16, 320);
}

static int prepare_image(struct bench *bench, int width, int height) {
    image_dimensions(bench, width, height);
    bench->image = malloc((size_t)bench->image_width *
                          (size_t)bench->image_height * 4);
    if (!bench->image) return -1;
    for (int y = 0; y < bench->image_height; y++) {
        for (int x = 0; x < bench->image_width; x++) {
            uint8_t *pixel = bench->image +
                ((size_t)y * (size_t)bench->image_width + (size_t)x) * 4;
            int checker = ((x / 32) + (y / 32)) & 1;
            pixel[0] = (uint8_t)(x * 255 / max_int(1, bench->image_width - 1));
            pixel[1] = (uint8_t)(y * 255 /
                                 max_int(1, bench->image_height - 1));
            pixel[2] = (uint8_t)(checker ? 220 : 70);
            pixel[3] = 255;
        }
    }
    return 0;
}

static void draw_image(struct bench *bench, int win, int width, int height,
                       int frame, int w, long *messages) {
    gui_t *gui = bench->gui;
    gui_clear(gui, win, GUI_RGB(24, 28, 36));
    (*messages)++;
    gui_text(gui, win, 16, 14, 1, GUI_WHITE, "image - gui_draw_image_rgba");
    (*messages)++;
    int x = max_int(0, (width - bench->image_width) / 2) +
            triangle_wave(frame, 16) - 8;
    int y = 44 + triangle_wave(frame / 2, 12);
    if (gui_draw_image_rgba(gui, win, x, y, bench->image_width,
                            bench->image_height, bench->image) < 0) {
        gui_text(gui, win, 16, 48, 1, GUI_RED, "image draw failed");
    }
    (*messages)++;
    char line[80];
    snprintf(line, sizeof(line), "image window %d frame %d %dx%d",
             w + 1, frame, bench->image_width, bench->image_height);
    gui_text(gui, win, 16, height - 26, 1, GUI_RGB(180, 190, 204), line);
    (*messages)++;
    gui_present(gui, win);
    (*messages)++;
}

static void draw_surface(struct bench *bench, int win, int width, int height,
                         int frame, int w, long *messages) {
    gui_t *gui = bench->gui;
    int stride = 0;
    uint32_t *pixels = gui_window_pixels(gui, win, &stride);
    if (!pixels || stride <= 0) {
        gui_clear(gui, win, GUI_RGB(90, 30, 30));
        (*messages)++;
        gui_text(gui, win, 16, 16, 1, GUI_WHITE, "surface unavailable");
        (*messages)++;
        gui_present(gui, win);
        (*messages)++;
        return;
    }
    int rect_width = min_int(bench->image_width, width);
    int rect_height = min_int(bench->image_height, height);
    int x0 = max_int(0, (width - rect_width) / 2);
    int y0 = max_int(0, (height - rect_height) / 2);
    for (int y = 0; y < rect_height; y++) {
        uint32_t *row = pixels + (size_t)(y0 + y) * (size_t)stride + x0;
        for (int x = 0; x < rect_width; x++) {
            int checker = ((x / 32) + (y / 32)) & 1;
            row[x] = GUI_RGB((x + frame * 4) & 0xff, (y + frame * 2) & 0xff,
                             checker ? 220 : 70);
        }
    }
    gui_present_rect(gui, win, x0, y0, rect_width, rect_height);
    (*messages)++;
    (void)w;
}

static void setup_window(struct bench *bench, int win, int width, int height) {
    switch (bench->scenario) {
    case SCENARIO_DRAG:
        setup_drag(bench, win, width, height);
        break;
    case SCENARIO_MENU:
        setup_menu(bench, win, width, height);
        break;
    case SCENARIO_TYPING:
        setup_typing(bench, win, width, height);
        break;
    case SCENARIO_COMMANDS:
    case SCENARIO_SCROLL:
    case SCENARIO_IMAGE:
    case SCENARIO_SURFACE:
    default:
        gui_clear(bench->gui, win, GUI_RGB(238, 242, 247));
        gui_text(bench->gui, win, 16, 12, 2, GUI_BLACK, "guibench");
        break;
    }
    gui_present(bench->gui, win);
}

static void draw_scenario(struct bench *bench, int win, int width, int height,
                          int frame, int w, long *messages) {
    switch (bench->scenario) {
    case SCENARIO_DRAG:
        draw_drag(bench, win, width, height, frame, w, messages);
        break;
    case SCENARIO_MENU:
        draw_menu(bench, win, width, height, frame, w, messages);
        break;
    case SCENARIO_TYPING:
        draw_typing(bench, win, width, height, frame, w, messages);
        break;
    case SCENARIO_SCROLL:
        draw_scroll(bench, win, width, height, frame, w, messages);
        break;
    case SCENARIO_IMAGE:
        draw_image(bench, win, width, height, frame, w, messages);
        break;
    case SCENARIO_SURFACE:
        draw_surface(bench, win, width, height, frame, w, messages);
        break;
    case SCENARIO_COMMANDS:
    default:
        draw_commands(bench, win, width, height, frame, w, messages);
        break;
    }
}

int main(int argc, char **argv) {
    int frames = 120;
    int window_count = 4;
    int width = 640;
    int height = 400;
    int width_set = 0;
    int height_set = 0;
    int sync = 1;
    int scenario_given = 0;
    enum bench_scenario scenario = SCENARIO_COMMANDS;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        }
        if (strcmp(argv[i], "--no-sync") == 0) {
            sync = 0;
        } else if (strcmp(argv[i], "--scenario") == 0 && i + 1 < argc) {
            if (parse_scenario(argv[++i], &scenario) < 0) {
                usage();
                return 1;
            }
            scenario_given = 1;
        } else if (strncmp(argv[i], "--scenario=", 11) == 0) {
            if (parse_scenario(argv[i] + 11, &scenario) < 0) {
                usage();
                return 1;
            }
            scenario_given = 1;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--windows") == 0 && i + 1 < argc) {
            window_count = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            width = atoi(argv[++i]);
            width_set = 1;
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            height = atoi(argv[++i]);
            height_set = 1;
        } else {
            usage();
            return 1;
        }
    }
    if (scenario == SCENARIO_DRAG) {
        if (!width_set) width = 900;
        if (!height_set) height = 600;
    }
    if (frames < 1 || frames > 100000 || window_count < 1 ||
        window_count > MAX_BENCH_WINDOWS || width < 120 || width > 960 ||
        height < 80 || height > 660) {
        usage();
        return 1;
    }
    gui_t *gui = gui_connect("guibench");
    if (!gui) {
        fprintf(stderr, "guibench: start the window manager first (ui)\n");
        return 1;
    }
    struct bench bench;
    memset(&bench, 0, sizeof(bench));
    bench.gui = gui;
    bench.scenario = scenario;
    if (scenario == SCENARIO_SURFACE) image_dimensions(&bench, width, height);
    if (scenario == SCENARIO_IMAGE && prepare_image(&bench, width, height) < 0) {
        fprintf(stderr, "guibench: cannot allocate image buffer\n");
        gui_disconnect(gui);
        return 1;
    }
    int screen_width = 0;
    int screen_height = 0;
    gui_screen_size(gui, &screen_width, &screen_height);
    int windows[MAX_BENCH_WINDOWS];
    for (int i = 0; i < window_count; i++) {
        char title[64];
        snprintf(title, sizeof(title), "guibench %d", i + 1);
        windows[i] = gui_create_window(gui, title, width, height, "settings");
        if (windows[i] < 0) {
            fprintf(stderr, "guibench: cannot create window: %s\n", strerror(errno));
            free(bench.image);
            gui_disconnect(gui);
            return 1;
        }
        int actual_width = width;
        int actual_height = height;
        gui_window_size(gui, windows[i], &actual_width, &actual_height);
        setup_window(&bench, windows[i], actual_width, actual_height);
    }
    struct gui_event event;
    while (gui_poll_event(gui, &event, 0) == 1) {
    }
    long messages = 0;
    uint64_t start = now_ns();
    for (int frame = 0; frame < frames; frame++) {
        for (int w = 0; w < window_count; w++) {
            int win = windows[w];
            int actual_width = width;
            int actual_height = height;
            gui_window_size(gui, win, &actual_width, &actual_height);
            draw_scenario(&bench, win, actual_width, actual_height, frame, w,
                          &messages);
        }
        if (sync && gui_sync(gui) < 0) {
            fprintf(stderr, "guibench: gui_sync failed: %s\n", strerror(errno));
            free(bench.image);
            gui_disconnect(gui);
            return 1;
        }
        while (gui_poll_event(gui, &event, 0) == 1) {
            if (event.type == GUI_EV_CLOSE) {
                free(bench.image);
                gui_disconnect(gui);
                fprintf(stderr, "guibench: closed during benchmark\n");
                return 1;
            }
        }
    }
    int sync_window = gui_create_window(gui, "guibench sync", 160, 100, "settings");
    if (sync_window >= 0) gui_destroy_window(gui, sync_window);
    struct timespec delay = {0, 100000000L};
    nanosleep(&delay, NULL);
    uint64_t elapsed = now_ns() - start;
    double seconds = (double)elapsed / 1000000000.0;
    double fps = seconds > 0 ? (double)frames / seconds : 0;
    double ms_per_frame = frames > 0 ? (double)elapsed / 1000000.0 / (double)frames : 0;
    if (scenario_given) {
        printf("guibench: scenario=%s screen=%dx%d windows=%d size=%dx%d frames=%d "
               "sync=%d messages=%ld elapsed_ms=%llu fps=%.2f ms_per_frame=%.3f\n",
               scenario_name(scenario), screen_width, screen_height,
               window_count, width, height, frames, sync, messages,
               (unsigned long long)(elapsed / 1000000ULL), fps, ms_per_frame);
    } else {
        printf("guibench: screen=%dx%d windows=%d size=%dx%d frames=%d sync=%d messages=%ld "
               "elapsed_ms=%llu fps=%.2f ms_per_frame=%.3f\n",
               screen_width, screen_height, window_count, width, height, frames, sync,
               messages, (unsigned long long)(elapsed / 1000000ULL), fps, ms_per_frame);
    }
    free(bench.image);
    gui_disconnect(gui);
    return 0;
}
