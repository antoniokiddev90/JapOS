#include <errno.h>
#include <gui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#define WIN_W 520
#define WIN_H 620
#define COLS 10
#define ROWS 20
#define CELL 26
#define BOARD_X 24
#define BOARD_Y 64
#define SIDE_X 308
#define SIDE_W 188
#define BTN_PAUSE_Y 470
#define BTN_RESTART_Y 522
#define BTN_H 40

#define STATE_PLAYING 0
#define STATE_PAUSED 1
#define STATE_OVER 2

static gui_t *gui;
static int win;

static const int shape_cells[7][4][2] = {
    {{0, 1}, {1, 1}, {2, 1}, {3, 1}},
    {{0, 0}, {1, 0}, {0, 1}, {1, 1}},
    {{1, 0}, {0, 1}, {1, 1}, {2, 1}},
    {{1, 0}, {2, 0}, {0, 1}, {1, 1}},
    {{0, 0}, {1, 0}, {1, 1}, {2, 1}},
    {{0, 0}, {0, 1}, {1, 1}, {2, 1}},
    {{2, 0}, {0, 1}, {1, 1}, {2, 1}}
};
static const int shape_size[7] = {4, 2, 3, 3, 3, 3, 3};

static int board[ROWS][COLS];
static int rendered[ROWS][COLS];
static int state;
static int auto_paused;
static int score;
static int lines_total;
static int level;
static int bag[7];
static int bag_pos;
static int cur_type;
static int cur_rot;
static int cur_x;
static int cur_y;
static int cur_valid;
static int next_type;
static long drop_deadline;
static long soft_until;
static long lock_deadline;
static int lock_resets;
static int panel_dirty;
static int overlay_shown;
static int frame_msgs;

static gui_color_t bg_color(void) { return GUI_RGB(18, 24, 38); }
static gui_color_t board_color(void) { return GUI_RGB(26, 34, 52); }
static gui_color_t panel_color(void) { return GUI_RGB(30, 40, 60); }
static gui_color_t ink_color(void) { return GUI_RGB(238, 242, 247); }
static gui_color_t muted_color(void) { return GUI_RGB(150, 163, 184); }
static gui_color_t accent_color(void) { return GUI_RGB(47, 111, 237); }
static gui_color_t border_color(void) { return GUI_RGB(70, 86, 112); }

static gui_color_t piece_color(int type) {
    static const gui_color_t colors[7] = {
        GUI_RGB(45, 200, 220), GUI_RGB(240, 200, 40), GUI_RGB(165, 90, 230),
        GUI_RGB(70, 200, 110), GUI_RGB(235, 75, 85), GUI_RGB(70, 120, 245),
        GUI_RGB(245, 140, 45)
    };
    return colors[type];
}

static gui_color_t piece_dim(int type) {
    static const gui_color_t colors[7] = {
        GUI_RGB(28, 105, 118), GUI_RGB(128, 106, 28), GUI_RGB(92, 52, 128),
        GUI_RGB(40, 108, 62), GUI_RGB(128, 44, 50), GUI_RGB(42, 68, 134),
        GUI_RGB(132, 78, 30)
    };
    return colors[type];
}

static long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return 0;
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void seed_random(void) {
    unsigned int seed = 0;
    if (getrandom(&seed, sizeof(seed), 0) != (ssize_t)sizeof(seed) ||
        seed == 0) {
        seed = (unsigned int)now_ms() ^ ((unsigned int)getpid() << 16) ^
               0x9e3779b9u;
    }
    srand(seed);
}

static void refill_bag(void) {
    int i;
    for (i = 0; i < 7; i++) bag[i] = i;
    for (i = 6; i > 0; i--) {
        int j = rand() % (i + 1);
        int tmp = bag[i];
        bag[i] = bag[j];
        bag[j] = tmp;
    }
    bag_pos = 0;
}

static int draw_from_bag(void) {
    if (bag_pos >= 7) refill_bag();
    return bag[bag_pos++];
}

static void piece_cell(int type, int rot, int index, int *cx, int *cy) {
    int x = shape_cells[type][index][0];
    int y = shape_cells[type][index][1];
    int n = shape_size[type];
    int r;
    for (r = 0; r < rot; r++) {
        int nx = n - 1 - y;
        int ny = x;
        x = nx;
        y = ny;
    }
    *cx = x;
    *cy = y;
}

static int collides(int type, int rot, int px, int py) {
    int i;
    for (i = 0; i < 4; i++) {
        int cx, cy, bx, by;
        piece_cell(type, rot, i, &cx, &cy);
        bx = px + cx;
        by = py + cy;
        if (bx < 0 || bx >= COLS || by >= ROWS) return 1;
        if (by >= 0 && board[by][bx] != 0) return 1;
    }
    return 0;
}

static int ghost_y(void) {
    int gy = cur_y;
    while (!collides(cur_type, cur_rot, cur_x, gy + 1)) gy++;
    return gy;
}

static int drop_interval(void) {
    int ms = 800 - (level - 1) * 70;
    if (ms < 60) ms = 60;
    return ms;
}

static void spawn_piece(void) {
    cur_type = next_type;
    next_type = draw_from_bag();
    cur_rot = 0;
    cur_x = (COLS - shape_size[cur_type]) / 2;
    cur_y = cur_type == 0 ? -1 : 0;
    cur_valid = 1;
    lock_deadline = 0;
    lock_resets = 0;
    drop_deadline = now_ms() + drop_interval();
    panel_dirty = 1;
    if (collides(cur_type, cur_rot, cur_x, cur_y)) {
        cur_valid = 0;
        state = STATE_OVER;
        panel_dirty = 1;
    }
}

static void reset_game(void) {
    memset(board, 0, sizeof(board));
    score = 0;
    lines_total = 0;
    level = 1;
    state = STATE_PLAYING;
    auto_paused = 0;
    soft_until = 0;
    refill_bag();
    next_type = draw_from_bag();
    spawn_piece();
    panel_dirty = 1;
}

static void lock_piece(void) {
    static const int line_points[5] = {0, 100, 300, 500, 800};
    int i, r, cleared = 0;
    int topped_out = 0;
    for (i = 0; i < 4; i++) {
        int cx, cy, bx, by;
        piece_cell(cur_type, cur_rot, i, &cx, &cy);
        bx = cur_x + cx;
        by = cur_y + cy;
        if (by < 0) {
            topped_out = 1;
        } else {
            board[by][bx] = cur_type + 1;
        }
    }
    cur_valid = 0;
    for (r = ROWS - 1; r >= 0; r--) {
        int full = 1;
        int c;
        for (c = 0; c < COLS; c++) {
            if (board[r][c] == 0) full = 0;
        }
        if (full) {
            int rr;
            cleared++;
            for (rr = r; rr > 0; rr--) {
                memcpy(board[rr], board[rr - 1], sizeof(board[rr]));
            }
            memset(board[0], 0, sizeof(board[0]));
            r++;
        }
    }
    if (cleared > 0) {
        score += line_points[cleared] * level;
        lines_total += cleared;
        level = lines_total / 10 + 1;
        panel_dirty = 1;
    }
    if (topped_out) {
        state = STATE_OVER;
        panel_dirty = 1;
        return;
    }
    spawn_piece();
}

static void touch_ground(void) {
    long now = now_ms();
    if (collides(cur_type, cur_rot, cur_x, cur_y + 1)) {
        if (lock_deadline == 0 || lock_resets < 10) {
            lock_deadline = now + 400;
            lock_resets++;
        }
    } else {
        lock_deadline = 0;
    }
}

static void try_move(int dx) {
    if (!cur_valid || state != STATE_PLAYING) return;
    if (!collides(cur_type, cur_rot, cur_x + dx, cur_y)) {
        cur_x += dx;
        touch_ground();
    }
}

static void try_rotate(void) {
    static const int kicks[5] = {0, -1, 1, -2, 2};
    int next_rot, i;
    if (!cur_valid || state != STATE_PLAYING) return;
    if (cur_type == 1) return;
    next_rot = (cur_rot + 1) % 4;
    for (i = 0; i < 5; i++) {
        if (!collides(cur_type, next_rot, cur_x + kicks[i], cur_y)) {
            cur_x += kicks[i];
            cur_rot = next_rot;
            touch_ground();
            return;
        }
    }
    for (i = 0; i < 5; i++) {
        if (!collides(cur_type, next_rot, cur_x + kicks[i], cur_y - 1)) {
            cur_x += kicks[i];
            cur_y -= 1;
            cur_rot = next_rot;
            touch_ground();
            return;
        }
    }
}

static void soft_step(void) {
    if (!cur_valid || state != STATE_PLAYING) return;
    soft_until = now_ms() + 250;
    if (!collides(cur_type, cur_rot, cur_x, cur_y + 1)) {
        cur_y++;
        score += 1;
        panel_dirty = 1;
        drop_deadline = now_ms() + 30;
        lock_deadline = 0;
    } else {
        touch_ground();
    }
}

static void hard_drop(void) {
    int gy;
    if (!cur_valid || state != STATE_PLAYING) return;
    gy = ghost_y();
    score += 2 * (gy - cur_y);
    cur_y = gy;
    panel_dirty = 1;
    lock_piece();
}

static void draw_cell(int col, int row, int code) {
    int x = BOARD_X + col * CELL;
    int y = BOARD_Y + row * CELL;
    frame_msgs++;
    if (code == 0) {
        gui_fill_rect(gui, win, x, y, CELL, CELL, board_color());
    } else if (code >= 10) {
        gui_round_rect(gui, win, x + 1, y + 1, CELL - 2, CELL - 2, 5,
                       board_color(), piece_dim(code - 10));
    } else {
        gui_round_rect(gui, win, x + 1, y + 1, CELL - 2, CELL - 2, 5,
                       piece_color(code - 1), GUI_RGB(10, 14, 24));
    }
    if (frame_msgs >= 24) {
        gui_present(gui, win);
        frame_msgs = 0;
    }
}

static void draw_board_diff(void) {
    int grid[ROWS][COLS];
    int r, c, i;
    memcpy(grid, board, sizeof(grid));
    if (cur_valid && state != STATE_OVER) {
        int gy = ghost_y();
        if (gy != cur_y) {
            for (i = 0; i < 4; i++) {
                int cx, cy, bx, by;
                piece_cell(cur_type, cur_rot, i, &cx, &cy);
                bx = cur_x + cx;
                by = gy + cy;
                if (by >= 0 && by < ROWS && bx >= 0 && bx < COLS &&
                    grid[by][bx] == 0) {
                    grid[by][bx] = 10 + cur_type;
                }
            }
        }
        for (i = 0; i < 4; i++) {
            int cx, cy, bx, by;
            piece_cell(cur_type, cur_rot, i, &cx, &cy);
            bx = cur_x + cx;
            by = cur_y + cy;
            if (by >= 0 && by < ROWS && bx >= 0 && bx < COLS) {
                grid[by][bx] = cur_type + 1;
            }
        }
    }
    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++) {
            if (grid[r][c] != rendered[r][c]) {
                draw_cell(c, r, grid[r][c]);
                rendered[r][c] = grid[r][c];
            }
        }
    }
}

static void draw_centered(int cx, int y, int scale, gui_color_t color,
                          const char *text) {
    int w = gui_text_width(text, scale);
    gui_text(gui, win, cx - w / 2, y, scale, color, text);
    frame_msgs++;
}

static void draw_button(int y, const char *label) {
    gui_round_rect(gui, win, SIDE_X, y, SIDE_W, BTN_H, 8, accent_color(),
                   border_color());
    draw_centered(SIDE_X + SIDE_W / 2, y + 12, 1, GUI_WHITE, label);
    frame_msgs++;
}

static void draw_panel(void) {
    char line[64];
    int i;
    gui_fill_rect(gui, win, SIDE_X, BOARD_Y, SIDE_W, ROWS * CELL,
                  bg_color());
    gui_text(gui, win, SIDE_X, BOARD_Y, 1, muted_color(), "NEXT");
    gui_round_rect(gui, win, SIDE_X, BOARD_Y + 24, SIDE_W, 84, 10,
                   panel_color(), border_color());
    {
        int n = shape_size[next_type];
        int cell = 18;
        int ox = SIDE_X + (SIDE_W - n * cell) / 2;
        int oy = BOARD_Y + 24 + (84 - n * cell) / 2;
        if (next_type == 0) oy += 9;
        if (next_type == 1) oy += 9;
        for (i = 0; i < 4; i++) {
            int cx, cy;
            piece_cell(next_type, 0, i, &cx, &cy);
            gui_round_rect(gui, win, ox + cx * cell + 1, oy + cy * cell + 1,
                           cell - 2, cell - 2, 4, piece_color(next_type),
                           GUI_RGB(10, 14, 24));
        }
    }
    gui_text(gui, win, SIDE_X, 190, 1, muted_color(), "SCORE");
    snprintf(line, sizeof(line), "%d", score);
    gui_text(gui, win, SIDE_X, 210, 2, ink_color(), line);
    gui_text(gui, win, SIDE_X, 252, 1, muted_color(), "LINES");
    snprintf(line, sizeof(line), "%d", lines_total);
    gui_text(gui, win, SIDE_X, 272, 2, ink_color(), line);
    gui_text(gui, win, SIDE_X, 314, 1, muted_color(), "LEVEL");
    snprintf(line, sizeof(line), "%d", level);
    gui_text(gui, win, SIDE_X, 334, 2, ink_color(), line);
    gui_text(gui, win, SIDE_X, 384, 1, muted_color(), "Arrows: move");
    gui_text(gui, win, SIDE_X, 404, 1, muted_color(), "Up or X: rotate");
    gui_text(gui, win, SIDE_X, 424, 1, muted_color(), "Space: hard drop");
    gui_text(gui, win, SIDE_X, 444, 1, muted_color(), "P: pause  Esc: quit");
    draw_button(BTN_PAUSE_Y, state == STATE_PAUSED ? "Resume" : "Pause");
    draw_button(BTN_RESTART_Y, "Restart");
    frame_msgs += 16;
    panel_dirty = 0;
}

static void invalidate_overlay_cells(void) {
    int r, c;
    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++) {
            int x = BOARD_X + c * CELL;
            int y = BOARD_Y + r * CELL;
            if (x + CELL > BOARD_X + 28 && x < BOARD_X + 232 &&
                y + CELL > BOARD_Y + 215 && y < BOARD_Y + 315) {
                rendered[r][c] = -1;
            }
        }
    }
}

static void draw_overlay(void) {
    char line[64];
    int cx = BOARD_X + COLS * CELL / 2;
    gui_round_rect(gui, win, BOARD_X + 28, BOARD_Y + 215, 204, 100, 12,
                   panel_color(), accent_color());
    if (state == STATE_OVER) {
        draw_centered(cx, BOARD_Y + 232, 2, ink_color(), "GAME OVER");
        snprintf(line, sizeof(line), "Score: %d", score);
        draw_centered(cx, BOARD_Y + 272, 1, muted_color(), line);
        draw_centered(cx, BOARD_Y + 292, 1, muted_color(),
                      "Enter: play again");
    } else {
        draw_centered(cx, BOARD_Y + 240, 2, ink_color(), "PAUSED");
        draw_centered(cx, BOARD_Y + 284, 1, muted_color(),
                      "Press P to resume");
    }
    frame_msgs++;
    overlay_shown = 1;
}

static void draw_static(void) {
    int r, c;
    gui_clear(gui, win, bg_color());
    gui_text(gui, win, BOARD_X, 18, 2, ink_color(), "Tetris");
    gui_text(gui, win, SIDE_X, 26, 1, muted_color(), "7-bag pieces");
    gui_round_rect(gui, win, BOARD_X - 4, BOARD_Y - 4, COLS * CELL + 8,
                   ROWS * CELL + 8, 8, board_color(), border_color());
    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++) rendered[r][c] = -1;
    }
    frame_msgs = 4;
    draw_board_diff();
    draw_panel();
    gui_present(gui, win);
    frame_msgs = 0;
}

static void set_paused(int paused, int automatic) {
    if (paused && state == STATE_PLAYING) {
        state = STATE_PAUSED;
        auto_paused = automatic;
        panel_dirty = 1;
    } else if (!paused && state == STATE_PAUSED) {
        state = STATE_PLAYING;
        auto_paused = 0;
        drop_deadline = now_ms() + drop_interval();
        if (lock_deadline != 0) lock_deadline = now_ms() + 400;
        panel_dirty = 1;
    }
}

static void update_game(void) {
    long now = now_ms();
    if (state != STATE_PLAYING || !cur_valid) return;
    if (lock_deadline != 0 && now >= lock_deadline &&
        collides(cur_type, cur_rot, cur_x, cur_y + 1)) {
        lock_piece();
        return;
    }
    if (now >= drop_deadline) {
        if (!collides(cur_type, cur_rot, cur_x, cur_y + 1)) {
            cur_y++;
            if (now < soft_until) {
                score += 1;
                panel_dirty = 1;
            }
            lock_deadline = 0;
            drop_deadline = now + (now < soft_until ? 30 : drop_interval());
        } else {
            touch_ground();
            drop_deadline = now + drop_interval();
        }
    }
}

static int handle_key(int key) {
    if (key == GUI_KEY_ESCAPE) return 0;
    if (state == STATE_OVER) {
        if (key == GUI_KEY_ENTER || key == 'r' || key == 'R') {
            invalidate_overlay_cells();
            overlay_shown = 0;
            reset_game();
        }
        return 1;
    }
    if (key == 'p' || key == 'P') {
        set_paused(state == STATE_PLAYING, 0);
        return 1;
    }
    if (key == 'r' || key == 'R') {
        if (overlay_shown) invalidate_overlay_cells();
        overlay_shown = 0;
        reset_game();
        return 1;
    }
    if (state != STATE_PLAYING) return 1;
    if (key == GUI_KEY_LEFT || key == 'a' || key == 'A') {
        try_move(-1);
    } else if (key == GUI_KEY_RIGHT || key == 'd' || key == 'D') {
        try_move(1);
    } else if (key == GUI_KEY_DOWN || key == 's' || key == 'S') {
        soft_step();
    } else if (key == GUI_KEY_UP || key == 'w' || key == 'W' ||
               key == 'x' || key == 'X') {
        try_rotate();
    } else if (key == ' ') {
        hard_drop();
    }
    return 1;
}

static void handle_mouse(struct gui_event *event) {
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (!(event->buttons & GUI_MOUSE_LEFT)) return;
    if (event->x < SIDE_X || event->x >= SIDE_X + SIDE_W) return;
    if (event->y >= BTN_PAUSE_Y && event->y < BTN_PAUSE_Y + BTN_H) {
        if (state == STATE_PLAYING) {
            set_paused(1, 0);
        } else if (state == STATE_PAUSED) {
            set_paused(0, 0);
        }
    } else if (event->y >= BTN_RESTART_Y &&
               event->y < BTN_RESTART_Y + BTN_H) {
        if (overlay_shown) invalidate_overlay_cells();
        overlay_shown = 0;
        reset_game();
    }
}

int main(void) {
    seed_random();
    gui = gui_connect("tetris");
    if (!gui) {
        fprintf(stderr, "tetris: start the window manager first (ui)\n");
        return 1;
    }
    win = gui_create_window(gui, "Tetris", WIN_W, WIN_H, "tetris");
    if (win < 0) {
        fprintf(stderr, "tetris: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    reset_game();
    draw_static();
    for (;;) {
        struct gui_event event;
        int result = gui_poll_event(gui, &event, 16);
        int drained;
        if (result < 0) break;
        for (drained = 0; result == 1 && drained < 64; drained++) {
            if (event.type == GUI_EV_CLOSE) {
                gui_destroy_window(gui, win);
                gui_disconnect(gui);
                return 0;
            }
            if (event.type == GUI_EV_KEY) {
                if (!handle_key(event.key)) {
                    gui_destroy_window(gui, win);
                    gui_disconnect(gui);
                    return 0;
                }
            } else if (event.type == GUI_EV_MOUSE) {
                handle_mouse(&event);
            } else if (event.type == GUI_EV_FOCUS) {
                if (event.kind == 0) {
                    set_paused(1, 1);
                } else if (auto_paused) {
                    set_paused(0, 0);
                }
            }
            result = gui_poll_event(gui, &event, 0);
        }
        update_game();
        frame_msgs = 0;
        if (state == STATE_PLAYING) {
            if (overlay_shown) {
                invalidate_overlay_cells();
                overlay_shown = 0;
            }
            draw_board_diff();
        } else if (!overlay_shown) {
            draw_board_diff();
            draw_overlay();
        }
        if (panel_dirty) draw_panel();
        if (frame_msgs > 0) gui_present(gui, win);
    }
    gui_disconnect(gui);
    return 1;
}
