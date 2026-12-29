#ifndef SYS_MOUSE_H
#define SYS_MOUSE_H
#include <stdint.h>

#define MOUSE_BUTTON_LEFT 1
#define MOUSE_BUTTON_RIGHT 2
#define MOUSE_BUTTON_MIDDLE 4
struct mouse_event {
    int32_t x;
    int32_t y;
    int32_t dx;
    int32_t dy;
    uint32_t buttons;
    int32_t wheel;
    uint64_t time_ms;
};
#endif
