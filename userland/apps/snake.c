#include <errno.h>
#include <gui.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#define GRID 24
#define CELL 19
#define BOARD_SIZE (GRID * CELL)
#define MAX_LENGTH (GRID * GRID)
#define START_LENGTH 4
#define START_STEP_MS 160
#define MIN_STEP_MS 70
#define STEP_DROP_MS 4

#define STATE_READY 0
#define STATE_RUNNING 1
#define STATE_PAUSED 2
#define STATE_OVER 3

static gui_t *gui;
static int window_id;
static int win_w = 560;
static int win_h = 560;
static int snake_x[MAX_LENGTH];
static int snake_y[MAX_LENGTH];
static int length;
static int dir_x;
static int dir_y;
static int pending_x;
static int pending_y;
static int food_x;
static int food_y;
static int score;
static int best;
static int state;
static int step_ms;
static long next_step_ms;
static uint32_t rng_state;

static gui_color_t col_bg(void) { return GUI_RGB(18, 24, 38); }
static gui_color_t col_board_a(void) { return GUI_RGB(26, 34, 52); }
static gui_color_t col_board_b(void) { return GUI_RGB(22, 29, 45); }
static gui_color_t col_border(void) { return GUI_RGB(71, 85, 105); }
static gui_color_t col_text(void) { return GUI_RGB(226, 232, 240); }
static gui_color_t col_muted(void) { return GUI_RGB(148, 163, 184); }
static gui_color_t col_accent(void) { return GUI_RGB(47, 111, 237); }
static gui_color_t col_head(void) { return GUI_RGB(134, 239, 172); }
static gui_color_t col_body(void) { return GUI_RGB(34, 197, 94); }
static gui_color_t col_food(void) { return GUI_RGB(248, 113, 113); }

static int board_x(void) { return (win_w - BOARD_SIZE) / 2; }
static int board_y(void) { return 64; }
static int pause_btn_x(void) { return win_w - 204; }
static int restart_btn_x(void) { return win_w - 104; }
#define BTN_Y 10
#define BTN_W 92
#define BTN_H 36

static long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return 0;
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint32_t rng_next(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static void rng_seed(void) {
    uint32_t seed = 0;
    if (getrandom(&seed, sizeof(seed), 0) != (ssize_t)sizeof(seed) ||
        seed == 0) {
        seed = (uint32_t)now_ms() ^ ((uint32_t)getpid() << 16) ^ 0x9e3779b9u;
    }
    rng_state = seed ? seed : 0x1234567u;
}

static int on_snake(int x, int y, int count) {
    int i;
    for (i = 0; i < count; i++) {
        if (snake_x[i] == x && snake_y[i] == y) return 1;
    }
    return 0;
}

static void place_food(void) {
    int free_cells = GRID * GRID - length;
    int pick;
    int x;
    int y;
    if (free_cells <= 0) {
        food_x = -1;
        food_y = -1;
        return;
    }
    pick = (int)(rng_next() % (uint32_t)free_cells);
    for (y = 0; y < GRID; y++) {
        for (x = 0; x < GRID; x++) {
            if (on_snake(x, y, length)) continue;
            if (pick == 0) {
                food_x = x;
                food_y = y;
                return;
            }
            pick--;
        }
    }
}

static void draw_cell_background(int cx, int cy) {
    gui_fill_rect(gui, window_id, board_x() + cx * CELL,
                  board_y() + cy * CELL, CELL, CELL,
                  ((cx + cy) & 1) ? col_board_b() : col_board_a());
}

static void draw_segment(int index) {
    int x = board_x() + snake_x[index] * CELL;
    int y = board_y() + snake_y[index] * CELL;
    gui_round_rect(gui, window_id, x + 1, y + 1, CELL - 2, CELL - 2, 6,
                   index == 0 ? col_head() : col_body(), GUI_TRANSPARENT);
    if (index == 0) {
        int ex = x + CELL / 2 + dir_x * 4;
        int ey = y + CELL / 2 + dir_y * 4;
        int px = dir_y != 0 ? 4 : 0;
        int py = dir_x != 0 ? 4 : 0;
        gui_circle(gui, window_id, ex - px, ey - py, 2, 1, col_bg());
        gui_circle(gui, window_id, ex + px, ey + py, 2, 1, col_bg());
    }
}

static void draw_food(void) {
    int cx;
    int cy;
    if (food_x < 0) return;
    cx = board_x() + food_x * CELL + CELL / 2;
    cy = board_y() + food_y * CELL + CELL / 2;
    gui_circle(gui, window_id, cx, cy, 7, 1, col_food());
    gui_circle(gui, window_id, cx + 3, cy - 8, 3, 1, col_body());
    gui_circle(gui, window_id, cx - 2, cy - 2, 2, 1, GUI_WHITE);
}

static void draw_button(int x, const char *label, int primary) {
    int text_x = x + (BTN_W - gui_text_width(label, 1)) / 2;
    gui_round_rect(gui, window_id, x, BTN_Y, BTN_W, BTN_H, 8,
                   primary ? col_accent() : GUI_RGB(38, 48, 68),
                   col_border());
    gui_text(gui, window_id, text_x, BTN_Y + 10, 1, GUI_WHITE, label);
}

static void draw_header(void) {
    char line[96];
    const char *pause_label = "Start";
    gui_fill_rect(gui, window_id, 0, 0, win_w, board_y() - 8, col_bg());
    gui_text(gui, window_id, 16, 10, 2, col_text(), "Snake");
    snprintf(line, sizeof(line), "Score: %d", score);
    gui_text(gui, window_id, 112, 8, 1, col_text(), line);
    snprintf(line, sizeof(line), "Best: %d", best);
    gui_text(gui, window_id, 112, 28, 1, col_muted(), line);
    if (state == STATE_RUNNING) pause_label = "Pause";
    if (state == STATE_PAUSED) pause_label = "Resume";
    if (state == STATE_OVER) pause_label = "Restart";
    draw_button(pause_btn_x(), pause_label, state != STATE_RUNNING);
    draw_button(restart_btn_x(), "Restart", 0);
}

static void draw_footer(void) {
    const char *hint = "Arrows/WASD move   Space/P pause   R restart   Esc close";
    int y = board_y() + BOARD_SIZE + 10;
    gui_fill_rect(gui, window_id, 0, y - 4, win_w, win_h - y + 4, col_bg());
    gui_text(gui, window_id, (win_w - gui_text_width(hint, 1)) / 2, y, 1,
             col_muted(), hint);
}

static void draw_board(void) {
    uint8_t *pixels = malloc((size_t)BOARD_SIZE * BOARD_SIZE * 4);
    int x;
    int y;
    gui_round_rect(gui, window_id, board_x() - 4, board_y() - 4,
                   BOARD_SIZE + 8, BOARD_SIZE + 8, 10, col_bg(),
                   col_border());
    if (pixels) {
        for (y = 0; y < BOARD_SIZE; y++) {
            for (x = 0; x < BOARD_SIZE; x++) {
                uint8_t *p =
                    pixels + ((size_t)y * BOARD_SIZE + (size_t)x) * 4;
                gui_color_t color =
                    ((x / CELL + y / CELL) & 1) ? col_board_b()
                                                : col_board_a();
                p[0] = (uint8_t)(color >> 16);
                p[1] = (uint8_t)(color >> 8);
                p[2] = (uint8_t)color;
                p[3] = 255;
            }
        }
        gui_draw_image_rgba(gui, window_id, board_x(), board_y(),
                            BOARD_SIZE, BOARD_SIZE, pixels);
        free(pixels);
    } else {
        gui_fill_rect(gui, window_id, board_x(), board_y(), BOARD_SIZE,
                      BOARD_SIZE, col_board_a());
    }
    draw_food();
    for (x = length - 1; x >= 0; x--) draw_segment(x);
}

static void draw_overlay(const char *title, const char *line1,
                         const char *line2) {
    int w = 320;
    int h = 150;
    int x = (win_w - w) / 2;
    int y = board_y() + (BOARD_SIZE - h) / 2;
    gui_round_rect(gui, window_id, x, y, w, h, 14,
                   GUI_RGBA(10, 14, 24, 216), col_border());
    gui_text(gui, window_id, x + (w - gui_text_width(title, 2)) / 2, y + 22,
             2, col_text(), title);
    gui_text(gui, window_id, x + (w - gui_text_width(line1, 1)) / 2, y + 76,
             1, col_text(), line1);
    gui_text(gui, window_id, x + (w - gui_text_width(line2, 1)) / 2, y + 100,
             1, col_muted(), line2);
}

static void draw_all(void) {
    char line[96];
    gui_clear(gui, window_id, col_bg());
    draw_header();
    draw_board();
    draw_footer();
    if (state == STATE_READY) {
        draw_overlay("Snake", "Eat the apples, do not bite yourself",
                     "Space or Start to play");
    } else if (state == STATE_PAUSED) {
        draw_overlay("Paused", "Take a breath", "Space or Resume to continue");
    } else if (state == STATE_OVER) {
        snprintf(line, sizeof(line), "Score: %d   Best: %d", score, best);
        draw_overlay("Game Over", line, "Enter or Restart to play again");
    }
    gui_present(gui, window_id);
}

static void reset_game(int start_running) {
    int i;
    length = START_LENGTH;
    for (i = 0; i < length; i++) {
        snake_x[i] = GRID / 2 - i;
        snake_y[i] = GRID / 2;
    }
    dir_x = 1;
    dir_y = 0;
    pending_x = 1;
    pending_y = 0;
    score = 0;
    step_ms = START_STEP_MS;
    place_food();
    state = start_running ? STATE_RUNNING : STATE_READY;
    next_step_ms = now_ms() + step_ms;
    draw_all();
}

static void game_over(void) {
    state = STATE_OVER;
    if (score > best) best = score;
    draw_all();
}

static void step_game(void) {
    int new_x;
    int new_y;
    int eating;
    int tail_x = snake_x[length - 1];
    int tail_y = snake_y[length - 1];
    int i;
    dir_x = pending_x;
    dir_y = pending_y;
    new_x = snake_x[0] + dir_x;
    new_y = snake_y[0] + dir_y;
    if (new_x < 0 || new_x >= GRID || new_y < 0 || new_y >= GRID) {
        game_over();
        return;
    }
    eating = new_x == food_x && new_y == food_y;
    if (on_snake(new_x, new_y, eating ? length : length - 1)) {
        game_over();
        return;
    }
    if (eating && length < MAX_LENGTH) length++;
    for (i = length - 1; i > 0; i--) {
        snake_x[i] = snake_x[i - 1];
        snake_y[i] = snake_y[i - 1];
    }
    snake_x[0] = new_x;
    snake_y[0] = new_y;
    if (!eating) draw_cell_background(tail_x, tail_y);
    if (length > 1) draw_segment(1);
    draw_segment(0);
    if (eating) {
        score += 10;
        if (score > best) best = score;
        if (step_ms > MIN_STEP_MS) {
            step_ms -= STEP_DROP_MS;
            if (step_ms < MIN_STEP_MS) step_ms = MIN_STEP_MS;
        }
        place_food();
        draw_food();
        draw_header();
    }
    if (length >= MAX_LENGTH) {
        game_over();
        return;
    }
    gui_present(gui, window_id);
}

static void set_direction(int x, int y) {
    if (x == -dir_x && y == -dir_y) return;
    pending_x = x;
    pending_y = y;
}

static void toggle_pause(void) {
    if (state == STATE_READY) {
        state = STATE_RUNNING;
        next_step_ms = now_ms() + step_ms;
        draw_all();
    } else if (state == STATE_RUNNING) {
        state = STATE_PAUSED;
        draw_all();
    } else if (state == STATE_PAUSED) {
        state = STATE_RUNNING;
        next_step_ms = now_ms() + step_ms;
        draw_all();
    } else if (state == STATE_OVER) {
        reset_game(1);
    }
}

static int handle_key(int key) {
    if (key == GUI_KEY_ESCAPE) return 1;
    if (key == GUI_KEY_UP || key == 'w' || key == 'W') {
        if (state == STATE_READY) toggle_pause();
        set_direction(0, -1);
    } else if (key == GUI_KEY_DOWN || key == 's' || key == 'S') {
        if (state == STATE_READY) toggle_pause();
        set_direction(0, 1);
    } else if (key == GUI_KEY_LEFT || key == 'a' || key == 'A') {
        if (state == STATE_READY) toggle_pause();
        set_direction(-1, 0);
    } else if (key == GUI_KEY_RIGHT || key == 'd' || key == 'D') {
        if (state == STATE_READY) toggle_pause();
        set_direction(1, 0);
    } else if (key == ' ' || key == 'p' || key == 'P') {
        toggle_pause();
    } else if (key == GUI_KEY_ENTER) {
        if (state == STATE_READY || state == STATE_OVER) toggle_pause();
    } else if (key == 'r' || key == 'R') {
        reset_game(1);
    }
    return 0;
}

static int in_button(int x, int y, int button_x) {
    return x >= button_x && x < button_x + BTN_W && y >= BTN_Y &&
           y < BTN_Y + BTN_H;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        fprintf(stderr, "usage: snake\n");
        return 1;
    }
    (void)argv;
    rng_seed();
    gui = gui_connect("snake");
    if (!gui) {
        fprintf(stderr, "snake: start the window manager first (ui)\n");
        return 1;
    }
    window_id = gui_create_window(gui, "Snake", 560, 560, "snake");
    if (window_id < 0) {
        fprintf(stderr, "snake: cannot create window: %s\n", strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, window_id, &win_w, &win_h);
    reset_game(0);
    for (;;) {
        struct gui_event event;
        int timeout = -1;
        int result;
        int done = 0;
        if (state == STATE_RUNNING) {
            long remaining = next_step_ms - now_ms();
            timeout = remaining <= 0 ? 0 : (int)remaining;
        }
        result = gui_poll_event(gui, &event, timeout);
        if (result < 0) {
            fprintf(stderr, "snake: disconnected: %s\n", strerror(errno));
            gui_disconnect(gui);
            return 1;
        }
        if (result == 0) {
            step_game();
            next_step_ms += step_ms;
            if (next_step_ms <= now_ms()) next_step_ms = now_ms() + step_ms;
            continue;
        }
        for (;;) {
            if (event.type == GUI_EV_CLOSE) {
                done = 1;
            } else if (event.type == GUI_EV_KEY) {
                if (handle_key(event.key)) done = 1;
            } else if (event.type == GUI_EV_MOUSE &&
                       event.kind == GUI_MOUSE_DOWN &&
                       (event.buttons & GUI_MOUSE_LEFT)) {
                if (in_button(event.x, event.y, pause_btn_x())) {
                    toggle_pause();
                } else if (in_button(event.x, event.y, restart_btn_x())) {
                    reset_game(1);
                }
            } else if (event.type == GUI_EV_FOCUS && event.kind == 0 &&
                       state == STATE_RUNNING) {
                state = STATE_PAUSED;
                draw_all();
            }
            if (done) break;
            if (gui_poll_event(gui, &event, 0) != 1) break;
        }
        if (done) break;
        if (state == STATE_RUNNING && now_ms() >= next_step_ms) {
            step_game();
            next_step_ms += step_ms;
            if (next_step_ms <= now_ms()) next_step_ms = now_ms() + step_ms;
        }
    }
    gui_destroy_window(gui, window_id);
    gui_disconnect(gui);
    return 0;
}
