#ifndef GUI_H
#define GUI_H
#include <stdint.h>

typedef struct gui gui_t;
typedef struct gui_gl gui_gl_t;
typedef uint32_t gui_color_t;

#define GUI_RGBA(r, g, b, a) \
    (((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | \
     ((uint32_t)(g) << 8) | (uint32_t)(b))
#define GUI_RGB(r, g, b) GUI_RGBA(r, g, b, 255)
#define GUI_TRANSPARENT 0x00000000u
#define GUI_BLACK 0xff000000u
#define GUI_WHITE 0xffffffffu
#define GUI_RED 0xffff0000u
#define GUI_GREEN 0xff00c000u
#define GUI_BLUE 0xff0060ffu
#define GUI_YELLOW 0xffffff00u
#define GUI_ORANGE 0xffff8000u
#define GUI_PURPLE 0xff8000c0u
#define GUI_CYAN 0xff00c0c0u
#define GUI_GRAY 0xff808080u
#define GUI_LIGHT_GRAY 0xffd0d0d0u
#define GUI_DARK_GRAY 0xff404040u

#define GUI_FONT_WIDTH 8
#define GUI_FONT_HEIGHT 16
#define GUI_TEXT_MAX 127

#define GUI_EV_NONE 0
#define GUI_EV_MOUSE 102
#define GUI_EV_KEY 103
#define GUI_EV_BUTTON 104
#define GUI_EV_TEXT 105
#define GUI_EV_TEXT_ENTER 106
#define GUI_EV_CLOSE 107
#define GUI_EV_FOCUS 108
#define GUI_EV_DISCONNECTED 109
#define GUI_EV_DROP 113
#define GUI_EV_DRAG_DONE 114

#define GUI_NOTIFY_LOW 0
#define GUI_NOTIFY_NORMAL 1
#define GUI_NOTIFY_CRITICAL 2
#define GUI_NOTIFY_TIMEOUT_MS 5000

#define GUI_CLIPBOARD_TEXT 1
#define GUI_CLIPBOARD_FILES 2
#define GUI_CLIPBOARD_MAX_BYTES (1024 * 1024)

#define GUI_DRAG_COPY 1
#define GUI_DRAG_MOVE 2
#define GUI_DRAG_MAX_BYTES (1024 * 1024)

#define GUI_MOUSE_MOVE 0
#define GUI_MOUSE_DOWN 1
#define GUI_MOUSE_UP 2
#define GUI_MOUSE_LEFT 1
#define GUI_MOUSE_RIGHT 2
#define GUI_MOUSE_MIDDLE 4

#define GUI_KEY_BACKSPACE 8
#define GUI_KEY_TAB 9
#define GUI_KEY_ENTER 10
#define GUI_KEY_ESCAPE 27
#define GUI_KEY_UP 1001
#define GUI_KEY_DOWN 1002
#define GUI_KEY_LEFT 1003
#define GUI_KEY_RIGHT 1004
#define GUI_KEY_DELETE 1005
#define GUI_KEY_HOME 1006
#define GUI_KEY_END 1007
#define GUI_KEY_PAGE_UP 1008
#define GUI_KEY_PAGE_DOWN 1009

struct gui_event {
    int type;
    int window;
    int x;
    int y;
    int buttons;
    int wheel;
    int kind;
    int key;
    int widget;
    int drop_format;
    int drop_size;
    int drop_action;
    char *drop_data;
    char text[128];
};

gui_t *gui_connect(const char *app_name);
void gui_disconnect(gui_t *gui);
int gui_fd(gui_t *gui);
int gui_screen_size(gui_t *gui, int *width, int *height);

int gui_create_window(gui_t *gui, const char *title, int width, int height,
                      const char *icon_name);
int gui_destroy_window(gui_t *gui, int window);
int gui_window_size(gui_t *gui, int window, int *width, int *height);
int gui_set_title(gui_t *gui, int window, const char *title);
int gui_set_icon(gui_t *gui, int window, const char *icon_name);

int gui_clear(gui_t *gui, int window, gui_color_t color);
int gui_fill_rect(gui_t *gui, int window, int x, int y, int width, int height,
                  gui_color_t color);
int gui_round_rect(gui_t *gui, int window, int x, int y, int width, int height,
                   int radius, gui_color_t color, gui_color_t border);
int gui_line(gui_t *gui, int window, int x1, int y1, int x2, int y2,
             gui_color_t color);
int gui_circle(gui_t *gui, int window, int cx, int cy, int radius, int filled,
               gui_color_t color);
int gui_text(gui_t *gui, int window, int x, int y, int scale,
             gui_color_t color, const char *text);
int gui_text_width(const char *text, int scale);
int gui_text_height(int scale);
int gui_draw_image_rgba(gui_t *gui, int window, int x, int y, int width,
                        int height, const uint8_t *pixels);
int gui_draw_image_file(gui_t *gui, int window, const char *path, int x, int y,
                        int width, int height);
int gui_present(gui_t *gui, int window);
uint32_t *gui_window_pixels(gui_t *gui, int window, int *stride_pixels);
int gui_present_rect(gui_t *gui, int window, int x, int y, int width, int height);
int gui_flush(gui_t *gui);
int gui_begin_batch(gui_t *gui);
int gui_end_batch(gui_t *gui);
int gui_sync(gui_t *gui);

int gui_button(gui_t *gui, int window, int id, int x, int y, int width,
               int height, const char *label);
int gui_textbox(gui_t *gui, int window, int id, int x, int y, int width,
                int height, const char *initial);
int gui_label(gui_t *gui, int window, int id, int x, int y,
              gui_color_t color, const char *text);
int gui_widget_remove(gui_t *gui, int window, int id);

int gui_poll_event(gui_t *gui, struct gui_event *event, int timeout_ms);
int gui_wait_event(gui_t *gui, struct gui_event *event);

int gui_notify(gui_t *gui, const char *title, const char *body, int urgency);
int gui_clipboard_set_text(gui_t *gui, const char *text);
int gui_clipboard_set_files(gui_t *gui, const char *paths);
char *gui_clipboard_get_text(gui_t *gui);
char *gui_clipboard_get_files(gui_t *gui);
int gui_drag_start_text(gui_t *gui, int window, const char *text, int action);
int gui_drag_start_files(gui_t *gui, int window, const char *paths,
                         int action);

struct gui_gl_stats {
    uint64_t frames;
    uint64_t damage_pixels;
    uint64_t full_pixels;
    uint64_t convert_ns;
    uint64_t present_ns;
    int last_damage_width;
    int last_damage_height;
};

gui_gl_t *gui_gl_create(gui_t *gui, int window);
void gui_gl_destroy(gui_gl_t *gl);
int gui_gl_make_current(gui_gl_t *gl);
int gui_gl_swap_buffers(gui_gl_t *gl);
int gui_gl_size(gui_gl_t *gl, int *width, int *height);
int gui_gl_resize(gui_gl_t *gl, int width, int height);
int gui_gl_stats(gui_gl_t *gl, struct gui_gl_stats *stats);

#endif
