#include <errno.h>
#include <gui.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define WIDGET_COUNT_BUTTON 1
#define WIDGET_COUNT_LABEL 2
#define WIDGET_INPUT 3
#define WIDGET_ECHO_LABEL 4
#define WIDGET_MOUSE_LABEL 5
#define WIDGET_KEY_LABEL 6
#define WIDGET_FOCUS_LABEL 7

static gui_t *gui;
static int window_id;
static int clicks;
static int last_mouse_x = -1000;
static int last_mouse_y = -1000;
static long last_mouse_ms;

static long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return 0;
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int draw_scene(const char *image_path) {
    gui_color_t bg = GUI_RGB(238, 242, 247);
    gui_color_t ink = GUI_RGB(24, 32, 48);
    gui_color_t muted = GUI_RGB(96, 108, 128);
    gui_color_t panel = GUI_WHITE;
    gui_color_t border = GUI_RGB(180, 192, 210);
    if (gui_clear(gui, window_id, bg) < 0) return -1;
    gui_text(gui, window_id, 24, 16, 2, ink, "JapOS GUI Demo");
    gui_text(gui, window_id, 24, 52, 1, muted,
             "libgui over IPC: drawing, widgets, mouse and keys");
    gui_round_rect(gui, window_id, 20, 80, 280, 150, 12, panel, border);
    gui_circle(gui, window_id, 72, 138, 30, 1, GUI_ORANGE);
    gui_circle(gui, window_id, 150, 138, 30, 0, GUI_BLUE);
    gui_circle(gui, window_id, 150, 138, 12, 1, GUI_BLUE);
    gui_line(gui, window_id, 200, 104, 276, 180, GUI_RED);
    gui_line(gui, window_id, 276, 104, 200, 180, GUI_GREEN);
    gui_fill_rect(gui, window_id, 36, 192, 40, 20, GUI_RED);
    gui_fill_rect(gui, window_id, 84, 192, 40, 20, GUI_GREEN);
    gui_fill_rect(gui, window_id, 132, 192, 40, 20, GUI_BLUE);
    gui_fill_rect(gui, window_id, 180, 192, 40, 20, GUI_PURPLE);
    gui_round_rect(gui, window_id, 320, 80, 300, 150, 12, panel, border);
    if (image_path) {
        if (gui_draw_image_file(gui, window_id, image_path, 340, 96, 260,
                                118) < 0) {
            char line[128];
            snprintf(line, sizeof(line), "cannot load image: %s",
                     strerror(errno));
            gui_text(gui, window_id, 340, 120, 1, GUI_RED, line);
            gui_text(gui, window_id, 340, 140, 1, muted, image_path);
        }
    } else {
        gui_text(gui, window_id, 340, 96, 1, ink, "No image given.");
        gui_text(gui, window_id, 340, 116, 1, muted,
                 "Run: guidemo photo.jpg");
        gui_text(gui, window_id, 340, 136, 1, muted,
                 "JPG and PNG are decoded");
        gui_text(gui, window_id, 340, 156, 1, muted,
                 "inside libgui with stb_image.");
        gui_round_rect(gui, window_id, 340, 184, 260, 28, 8,
                       GUI_RGB(220, 232, 250), border);
        gui_text(gui, window_id, 352, 190, 1, ink, "gui_draw_image_file()");
    }
    gui_round_rect(gui, window_id, 424, 304, 196, 20, 6, GUI_WHITE, border);
    gui_text(gui, window_id, 24, 432, 1, muted,
             "Close with the window button or Esc. Enter echoes the box.");
    return gui_present(gui, window_id);
}

static int create_widgets(void) {
    if (gui_button(gui, window_id, WIDGET_COUNT_BUTTON, 24, 248, 180, 38,
                   "Click me") < 0)
        return -1;
    gui_label(gui, window_id, WIDGET_COUNT_LABEL, 220, 258, GUI_BLACK,
              "Clicks: 0");
    gui_label(gui, window_id, WIDGET_FOCUS_LABEL, 424, 258, GUI_DARK_GRAY,
              "Focus: yes");
    gui_textbox(gui, window_id, WIDGET_INPUT, 24, 300, 376, 38,
                "type here and press Enter");
    gui_label(gui, window_id, WIDGET_ECHO_LABEL, 24, 350, GUI_BLACK,
              "Echo: (nothing yet)");
    gui_label(gui, window_id, WIDGET_MOUSE_LABEL, 24, 376, GUI_DARK_GRAY,
              "Mouse: move over the window");
    gui_label(gui, window_id, WIDGET_KEY_LABEL, 24, 400, GUI_DARK_GRAY,
              "Key: press a key");
    return gui_present(gui, window_id);
}

static void on_button(void) {
    char line[128];
    int width;
    clicks++;
    snprintf(line, sizeof(line), "Clicks: %d", clicks);
    gui_label(gui, window_id, WIDGET_COUNT_LABEL, 220, 258, GUI_BLACK, line);
    width = clicks * 8;
    if (width > 188) width = 188;
    gui_round_rect(gui, window_id, 424, 304, 196, 20, 6, GUI_WHITE,
                   GUI_RGB(180, 192, 210));
    if (width > 0)
        gui_fill_rect(gui, window_id, 428, 308, width, 12, GUI_BLUE);
    gui_present(gui, window_id);
}

static void on_mouse(struct gui_event *event) {
    char line[128];
    const char *kind = "move";
    long now = now_ms();
    if (event->kind == GUI_MOUSE_DOWN) kind = "down";
    if (event->kind == GUI_MOUSE_UP) kind = "up";
    if (event->kind == GUI_MOUSE_MOVE && event->wheel == 0) {
        int dx = event->x - last_mouse_x;
        int dy = event->y - last_mouse_y;
        if (dx < 0) dx = -dx;
        if (dy < 0) dy = -dy;
        if (dx < 8 && dy < 8 && now - last_mouse_ms < 120) return;
    }
    last_mouse_x = event->x;
    last_mouse_y = event->y;
    last_mouse_ms = now;
    snprintf(line, sizeof(line), "Mouse: x=%d y=%d buttons=%d wheel=%d %s",
             event->x, event->y, event->buttons, event->wheel, kind);
    gui_label(gui, window_id, WIDGET_MOUSE_LABEL, 24, 376, GUI_DARK_GRAY,
              line);
    gui_present(gui, window_id);
}

static void on_key(struct gui_event *event) {
    char line[128];
    if (event->kind && event->key >= 32 && event->key < 127) {
        snprintf(line, sizeof(line), "Key: %d '%c'", event->key,
                 event->key);
    } else {
        snprintf(line, sizeof(line), "Key: %d", event->key);
    }
    gui_label(gui, window_id, WIDGET_KEY_LABEL, 24, 400, GUI_DARK_GRAY, line);
    gui_present(gui, window_id);
}

int main(int argc, char **argv) {
    struct gui_event event;
    int screen_width = 0;
    int screen_height = 0;
    if (argc > 2) {
        fprintf(stderr, "usage: guidemo [image.jpg|image.png]\n");
        return 1;
    }
    gui = gui_connect("guidemo");
    if (!gui) {
        fprintf(stderr, "guidemo: start the window manager first (ui)\n");
        return 1;
    }
    gui_screen_size(gui, &screen_width, &screen_height);
    printf("guidemo: screen %dx%d\n", screen_width, screen_height);
    window_id = gui_create_window(gui, "GUI Demo", 640, 460, "guidemo");
    if (window_id < 0) {
        fprintf(stderr, "guidemo: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    if (draw_scene(argc > 1 ? argv[1] : NULL) < 0 ||
        create_widgets() < 0) {
        fprintf(stderr, "guidemo: drawing failed: %s\n", strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    for (;;) {
        int result = gui_wait_event(gui, &event);
        char line[128];
        if (result < 0) {
            fprintf(stderr, "guidemo: disconnected: %s\n", strerror(errno));
            gui_disconnect(gui);
            return 1;
        }
        if (event.type == GUI_EV_CLOSE) break;
        if (event.type == GUI_EV_BUTTON &&
            event.widget == WIDGET_COUNT_BUTTON) {
            on_button();
        } else if (event.type == GUI_EV_TEXT &&
                   event.widget == WIDGET_INPUT) {
            snprintf(line, sizeof(line), "Typing: %.100s", event.text);
            gui_label(gui, window_id, WIDGET_ECHO_LABEL, 24, 350, GUI_BLACK,
                      line);
            gui_present(gui, window_id);
        } else if (event.type == GUI_EV_TEXT_ENTER &&
                   event.widget == WIDGET_INPUT) {
            snprintf(line, sizeof(line), "Echo: %.110s", event.text);
            gui_label(gui, window_id, WIDGET_ECHO_LABEL, 24, 350, GUI_BLACK,
                      line);
            gui_present(gui, window_id);
        } else if (event.type == GUI_EV_MOUSE) {
            on_mouse(&event);
        } else if (event.type == GUI_EV_KEY) {
            if (event.key == GUI_KEY_ESCAPE) break;
            on_key(&event);
        } else if (event.type == GUI_EV_FOCUS) {
            gui_label(gui, window_id, WIDGET_FOCUS_LABEL, 424, 258,
                      GUI_DARK_GRAY, event.kind ? "Focus: yes" : "Focus: no");
            gui_present(gui, window_id);
        }
    }
    gui_destroy_window(gui, window_id);
    gui_disconnect(gui);
    printf("guidemo: bye after %d clicks\n", clicks);
    return 0;
}
