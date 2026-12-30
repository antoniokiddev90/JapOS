#ifndef GUI_PROTOCOL_H
#define GUI_PROTOCOL_H
#include <stdint.h>

#define GUI_MAGIC 0x47554931u
#define GUI_PROTOCOL_VERSION 1

#define GUI_HELLO 1
#define GUI_CREATE_WINDOW 2
#define GUI_SET_ICON 3
#define GUI_DESTROY_WINDOW 4
#define GUI_SET_TITLE 5
#define GUI_CLEAR 6
#define GUI_FILL_RECT 7
#define GUI_ROUND_RECT 8
#define GUI_LINE 9
#define GUI_CIRCLE 10
#define GUI_TEXT 11
#define GUI_PRESENT 12
#define GUI_BUTTON 13
#define GUI_TEXTBOX 14
#define GUI_LABEL 15
#define GUI_WIDGET_REMOVE 16
#define GUI_IMAGE_BEGIN 17
#define GUI_IMAGE_DATA 18
#define GUI_BATCH 19
#define GUI_SYNC 20
#define GUI_SURFACE_ATTACH 21
#define GUI_PRESENT_RECT 22
#define GUI_NOTIFY 23
#define GUI_CLIPBOARD_SET 24
#define GUI_CLIPBOARD_GET 25
#define GUI_DRAG_START 26

#define GUI_WELCOME 100
#define GUI_WINDOW_CREATED 101
#define GUI_EVENT_MOUSE 102
#define GUI_EVENT_KEY 103
#define GUI_EVENT_BUTTON 104
#define GUI_EVENT_TEXT 105
#define GUI_EVENT_TEXT_ENTER 106
#define GUI_EVENT_CLOSE 107
#define GUI_EVENT_FOCUS 108
#define GUI_SYNC_ACK 110
#define GUI_SURFACE_ACK 111
#define GUI_CLIPBOARD_DATA 112
#define GUI_EVENT_DROP 113
#define GUI_EVENT_DRAG_DONE 114

#define GUI_SURFACE_FORMAT_XRGB8888 0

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

#define GUI_KEY_ENTER 10
#define GUI_KEY_BACKSPACE 8
#define GUI_KEY_TAB 9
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

struct gui_msg {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t window;
    int32_t a;
    int32_t b;
    int32_t c;
    int32_t d;
    int32_t e;
    int32_t f;
    uint32_t color;
    uint32_t color2;
    char text[128];
};

struct gui_image_chunk {
    struct gui_msg head;
    uint8_t data[16384 - sizeof(struct gui_msg)];
};

#define GUI_SERVICE_NAME "ui"
#define GUI_TEXT_MAX 127
#define GUI_FONT_WIDTH 8
#define GUI_FONT_HEIGHT 16
#define GUI_IMAGE_CHUNK_MAX ((int)sizeof(((struct gui_image_chunk *)0)->data))
#define GUI_BATCH_MAX_RECORDS 64

#define GUI_MOUSE_MOVE 0
#define GUI_MOUSE_DOWN 1
#define GUI_MOUSE_UP 2
#define GUI_MOUSE_LEFT 1
#define GUI_MOUSE_RIGHT 2
#define GUI_MOUSE_MIDDLE 4

#define GUI_COLOR_RGBA(r, g, b, a) \
    (((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | \
     ((uint32_t)(g) << 8) | (uint32_t)(b))
#define GUI_COLOR_RGB(r, g, b) GUI_COLOR_RGBA(r, g, b, 255)
#define GUI_COLOR_TRANSPARENT 0x00000000u
#define GUI_COLOR_BLACK 0xff000000u
#define GUI_COLOR_WHITE 0xffffffffu
#define GUI_COLOR_RED 0xffff0000u
#define GUI_COLOR_GREEN 0xff00c000u
#define GUI_COLOR_BLUE 0xff0060ffu
#define GUI_COLOR_YELLOW 0xffffff00u
#define GUI_COLOR_ORANGE 0xffff8000u
#define GUI_COLOR_PURPLE 0xff8000c0u
#define GUI_COLOR_CYAN 0xff00c0c0u
#define GUI_COLOR_GRAY 0xff808080u
#define GUI_COLOR_LIGHT_GRAY 0xffd0d0d0u
#define GUI_COLOR_DARK_GRAY 0xff404040u

#endif
