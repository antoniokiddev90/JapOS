#include <errno.h>
#include <gui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#define WIN_W 720
#define WIN_H 480
#define PADDLE_W 12
#define PADDLE_H 84
#define PLAYER_X 24
#define CPU_X (WIN_W - 24 - PADDLE_W)
#define BALL_R 9
#define WIN_SCORE 7
#define BALL_START_SPEED 320.0f
#define BALL_MAX_SPEED 760.0f
#define PLAYER_KEY_SPEED 470.0f
#define CPU_SPEED 335.0f
#define CPU_RETURN_SPEED 165.0f

#define STATE_SERVE 0
#define STATE_PLAY 1
#define STATE_PAUSED 2
#define STATE_OVER 3

static gui_t *gui;
static int win;
static int state;
static int paused_from;
static int auto_paused;
static int player_score;
static int cpu_score;
static int serve_dir;
static float player_y;
static float cpu_y;
static float ball_x;
static float ball_y;
static float ball_vx;
static float ball_vy;
static float ball_speed;
static float cpu_error;
static int cpu_error_armed;
static long serve_deadline;
static int key_dir;
static long key_until;
static int need_draw;
static float drawn_player_y;
static float drawn_cpu_y;
static float drawn_ball_x;
static float drawn_ball_y;
static int drawn_player_score;
static int drawn_cpu_score;

static gui_color_t bg_color(void) { return GUI_RGB(18, 24, 38); }
static gui_color_t panel_color(void) { return GUI_RGB(30, 40, 60); }
static gui_color_t ink_color(void) { return GUI_RGB(238, 242, 247); }
static gui_color_t muted_color(void) { return GUI_RGB(120, 134, 156); }
static gui_color_t accent_color(void) { return GUI_RGB(47, 111, 237); }
static gui_color_t border_color(void) { return GUI_RGB(70, 86, 112); }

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
               0x85ebca6bu;
    }
    srand(seed);
}

static float clampf(float value, float low, float high) {
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

static float absf(float value) {
    return value < 0.0f ? -value : value;
}

static float sqrtf_approx(float value) {
    float guess;
    int i;
    if (value <= 0.0f) return 0.0f;
    guess = value > 1.0f ? value * 0.5f : 1.0f;
    for (i = 0; i < 12; i++) {
        guess = 0.5f * (guess + value / guess);
    }
    return guess;
}

static float paddle_top(float center) {
    return clampf(center - PADDLE_H * 0.5f, 0.0f,
                  (float)(WIN_H - PADDLE_H));
}

static void roll_cpu_error(void) {
    cpu_error = (float)(rand() % 69) - 34.0f;
    cpu_error_armed = 1;
}

static void start_serve(void) {
    float fraction;
    ball_x = WIN_W * 0.5f;
    ball_y = WIN_H * 0.5f;
    ball_speed = BALL_START_SPEED;
    fraction = ((float)(rand() % 91) - 45.0f) / 100.0f;
    ball_vy = fraction * ball_speed;
    ball_vx = (float)serve_dir *
              sqrtf_approx(ball_speed * ball_speed - ball_vy * ball_vy);
    serve_dir = -serve_dir;
    cpu_error_armed = 0;
    state = STATE_SERVE;
    serve_deadline = now_ms() + 900;
    need_draw = 2;
}

static void reset_match(void) {
    player_score = 0;
    cpu_score = 0;
    serve_dir = -1;
    player_y = WIN_H * 0.5f;
    cpu_y = WIN_H * 0.5f;
    key_dir = 0;
    auto_paused = 0;
    start_serve();
}

static void bounce_off_paddle(int direction, float center) {
    float offset = clampf((ball_y - center) / (PADDLE_H * 0.5f), -1.0f,
                          1.0f);
    ball_speed *= 1.045f;
    if (ball_speed > BALL_MAX_SPEED) ball_speed = BALL_MAX_SPEED;
    ball_vy = offset * ball_speed * 0.78f;
    ball_vx = (float)direction *
              sqrtf_approx(ball_speed * ball_speed - ball_vy * ball_vy);
    if (direction > 0) {
        roll_cpu_error();
    } else {
        cpu_error_armed = 0;
    }
}

static void award_point(int player_point) {
    if (player_point) {
        player_score++;
    } else {
        cpu_score++;
    }
    if (player_score >= WIN_SCORE || cpu_score >= WIN_SCORE) {
        state = STATE_OVER;
        need_draw = 2;
        return;
    }
    start_serve();
}

static void move_cpu(float dt) {
    float target;
    float speed;
    float delta;
    float max_step;
    if (ball_vx > 0.0f) {
        if (!cpu_error_armed) roll_cpu_error();
        target = ball_y + cpu_error;
        speed = CPU_SPEED;
    } else {
        target = WIN_H * 0.5f;
        speed = CPU_RETURN_SPEED;
    }
    delta = target - cpu_y;
    if (absf(delta) < 5.0f) return;
    max_step = speed * dt;
    if (delta > max_step) delta = max_step;
    if (delta < -max_step) delta = -max_step;
    cpu_y = clampf(cpu_y + delta, PADDLE_H * 0.5f,
                   WIN_H - PADDLE_H * 0.5f);
}

static void update_game(float dt) {
    long now = now_ms();
    if (state == STATE_PAUSED || state == STATE_OVER) return;
    if (key_dir != 0 && now < key_until) {
        player_y = clampf(player_y + (float)key_dir * PLAYER_KEY_SPEED * dt,
                          PADDLE_H * 0.5f, WIN_H - PADDLE_H * 0.5f);
        need_draw = 1;
    }
    move_cpu(dt);
    if (state == STATE_SERVE) {
        need_draw = 1;
        if (now >= serve_deadline) { state = STATE_PLAY; need_draw = 2; }
        return;
    }
    ball_x += ball_vx * dt;
    ball_y += ball_vy * dt;
    if (ball_y < BALL_R) {
        ball_y = BALL_R;
        ball_vy = absf(ball_vy);
    } else if (ball_y > WIN_H - BALL_R) {
        ball_y = WIN_H - BALL_R;
        ball_vy = -absf(ball_vy);
    }
    if (ball_vx < 0.0f && ball_x - BALL_R <= PLAYER_X + PADDLE_W &&
        ball_x - BALL_R >= PLAYER_X + PADDLE_W - 20 &&
        ball_y >= paddle_top(player_y) - BALL_R &&
        ball_y <= paddle_top(player_y) + PADDLE_H + BALL_R) {
        ball_x = PLAYER_X + PADDLE_W + BALL_R;
        bounce_off_paddle(1, player_y);
    } else if (ball_vx > 0.0f && ball_x + BALL_R >= CPU_X &&
               ball_x + BALL_R <= CPU_X + 20 &&
               ball_y >= paddle_top(cpu_y) - BALL_R &&
               ball_y <= paddle_top(cpu_y) + PADDLE_H + BALL_R) {
        ball_x = CPU_X - BALL_R;
        bounce_off_paddle(-1, cpu_y);
    }
    if (ball_x < -BALL_R - 4) {
        award_point(0);
    } else if (ball_x > WIN_W + BALL_R + 4) {
        award_point(1);
    }
    need_draw = 1;
}

static void draw_centered(int cx, int y, int scale, gui_color_t color,
                          const char *text) {
    int w = gui_text_width(text, scale);
    gui_text(gui, win, cx - w / 2, y, scale, color, text);
}

static void draw_field(void) {
    char line[32];
    int y;
    gui_clear(gui, win, bg_color());
    for (y = 8; y < WIN_H - 8; y += 32) {
        gui_fill_rect(gui, win, WIN_W / 2 - 2, y, 4, 18,
                      GUI_RGB(62, 76, 100));
    }
    snprintf(line, sizeof(line), "%d", player_score);
    gui_text(gui, win, 330 - gui_text_width(line, 4), 22, 4,
             muted_color(), line);
    snprintf(line, sizeof(line), "%d", cpu_score);
    gui_text(gui, win, 390, 22, 4, muted_color(), line);
    gui_round_rect(gui, win, PLAYER_X, (int)paddle_top(player_y), PADDLE_W,
                   PADDLE_H, 6, accent_color(), border_color());
    gui_round_rect(gui, win, CPU_X, (int)paddle_top(cpu_y), PADDLE_W,
                   PADDLE_H, 6, GUI_RGB(235, 120, 70), border_color());
    gui_circle(gui, win, (int)ball_x, (int)ball_y, BALL_R, 1, ink_color());
    draw_centered(WIN_W / 2, WIN_H - 24, 1, muted_color(),
                  "Mouse or arrows move - P pause - Esc quit");
    if (state == STATE_SERVE) {
        draw_centered(WIN_W / 2, WIN_H / 2 + 36, 1, muted_color(),
                      "Get ready");
    }
    if (state == STATE_PAUSED) {
        gui_round_rect(gui, win, WIN_W / 2 - 130, WIN_H / 2 - 55, 260, 110,
                       12, panel_color(), accent_color());
        draw_centered(WIN_W / 2, WIN_H / 2 - 34, 2, ink_color(), "PAUSED");
        draw_centered(WIN_W / 2, WIN_H / 2 + 14, 1, muted_color(),
                      "Press P or Space to resume");
    }
    if (state == STATE_OVER) {
        gui_round_rect(gui, win, WIN_W / 2 - 160, WIN_H / 2 - 80, 320, 170,
                       12, panel_color(), accent_color());
        draw_centered(WIN_W / 2, WIN_H / 2 - 58, 3, ink_color(),
                      player_score > cpu_score ? "YOU WIN" : "CPU WINS");
        snprintf(line, sizeof(line), "%d - %d", player_score, cpu_score);
        draw_centered(WIN_W / 2, WIN_H / 2 - 2, 2, muted_color(), line);
        gui_round_rect(gui, win, WIN_W / 2 - 80, WIN_H / 2 + 34, 160, 38, 8,
                       accent_color(), border_color());
        draw_centered(WIN_W / 2, WIN_H / 2 + 45, 1, GUI_WHITE,
                      "Play again");
    }
    gui_present(gui, win);
    drawn_player_y = player_y;
    drawn_cpu_y = cpu_y;
    drawn_ball_x = ball_x;
    drawn_ball_y = ball_y;
    drawn_player_score = player_score;
    drawn_cpu_score = cpu_score;
    need_draw = 0;
}

static void draw_frame(void) {
    char line[32];
    int y;
    if (need_draw == 2 || state == STATE_PAUSED || state == STATE_OVER) {
        draw_field();
        return;
    }
    gui_fill_rect(gui, win, (int)drawn_ball_x - BALL_R - 1,
                  (int)drawn_ball_y - BALL_R - 1, BALL_R * 2 + 2,
                  BALL_R * 2 + 2, bg_color());
    gui_fill_rect(gui, win, PLAYER_X - 1, (int)paddle_top(drawn_player_y) - 1,
                  PADDLE_W + 2, PADDLE_H + 2, bg_color());
    gui_fill_rect(gui, win, CPU_X - 1, (int)paddle_top(drawn_cpu_y) - 1,
                  PADDLE_W + 2, PADDLE_H + 2, bg_color());
    if (drawn_ball_x > WIN_W / 2 - 24 && drawn_ball_x < WIN_W / 2 + 24) {
        for (y = 8; y < WIN_H - 8; y += 32) {
            if (y + 18 < (int)drawn_ball_y - BALL_R - 1 ||
                y > (int)drawn_ball_y + BALL_R + 1)
                continue;
            gui_fill_rect(gui, win, WIN_W / 2 - 2, y, 4, 18,
                          GUI_RGB(62, 76, 100));
        }
    }
    if (drawn_player_score != player_score ||
        drawn_cpu_score != cpu_score) {
        gui_fill_rect(gui, win, 250, 18, 220, 72, bg_color());
        for (y = 8; y < 96; y += 32) {
            gui_fill_rect(gui, win, WIN_W / 2 - 2, y, 4, 18,
                          GUI_RGB(62, 76, 100));
        }
        snprintf(line, sizeof(line), "%d", player_score);
        gui_text(gui, win, 330 - gui_text_width(line, 4), 22, 4,
                 muted_color(), line);
        snprintf(line, sizeof(line), "%d", cpu_score);
        gui_text(gui, win, 390, 22, 4, muted_color(), line);
    }
    gui_round_rect(gui, win, PLAYER_X, (int)paddle_top(player_y), PADDLE_W,
                   PADDLE_H, 6, accent_color(), border_color());
    gui_round_rect(gui, win, CPU_X, (int)paddle_top(cpu_y), PADDLE_W,
                   PADDLE_H, 6, GUI_RGB(235, 120, 70), border_color());
    gui_circle(gui, win, (int)ball_x, (int)ball_y, BALL_R, 1, ink_color());
    if (drawn_ball_y > WIN_H - 48 || ball_y > WIN_H - 48) {
        draw_centered(WIN_W / 2, WIN_H - 24, 1, muted_color(),
                      "Mouse or arrows move - P pause - Esc quit");
    }
    gui_present(gui, win);
    drawn_player_y = player_y;
    drawn_cpu_y = cpu_y;
    drawn_ball_x = ball_x;
    drawn_ball_y = ball_y;
    drawn_player_score = player_score;
    drawn_cpu_score = cpu_score;
    need_draw = 0;
}

static void set_paused(int paused, int automatic) {
    if (paused && (state == STATE_PLAY || state == STATE_SERVE)) {
        paused_from = state;
        state = STATE_PAUSED;
        auto_paused = automatic;
        need_draw = 2;
    } else if (!paused && state == STATE_PAUSED) {
        state = paused_from;
        auto_paused = 0;
        if (state == STATE_SERVE) serve_deadline = now_ms() + 500;
        need_draw = 2;
    }
}

static int handle_key(int key) {
    if (key == GUI_KEY_ESCAPE) return 0;
    if (state == STATE_OVER) {
        if (key == GUI_KEY_ENTER || key == ' ' || key == 'r' ||
            key == 'R') {
            reset_match();
        }
        return 1;
    }
    if (key == 'p' || key == 'P' || key == ' ') {
        set_paused(state != STATE_PAUSED, 0);
        return 1;
    }
    if (key == 'r' || key == 'R') {
        reset_match();
        return 1;
    }
    if (key == GUI_KEY_UP || key == 'w' || key == 'W') {
        key_dir = -1;
        key_until = now_ms() + 350;
    } else if (key == GUI_KEY_DOWN || key == 's' || key == 'S') {
        key_dir = 1;
        key_until = now_ms() + 350;
    }
    return 1;
}

static void handle_mouse(struct gui_event *event) {
    if (event->kind == GUI_MOUSE_MOVE || event->kind == GUI_MOUSE_DOWN) {
        if (state == STATE_PLAY || state == STATE_SERVE) {
            player_y = clampf((float)event->y, PADDLE_H * 0.5f,
                              WIN_H - PADDLE_H * 0.5f);
            key_dir = 0;
            need_draw = 1;
        }
    }
    if (state == STATE_OVER && event->kind == GUI_MOUSE_DOWN &&
        (event->buttons & GUI_MOUSE_LEFT) &&
        event->x >= WIN_W / 2 - 80 && event->x < WIN_W / 2 + 80 &&
        event->y >= WIN_H / 2 + 34 && event->y < WIN_H / 2 + 72) {
        reset_match();
    }
}

int main(void) {
    long last_ms;
    seed_random();
    gui = gui_connect("pong");
    if (!gui) {
        fprintf(stderr, "pong: start the window manager first (ui)\n");
        return 1;
    }
    win = gui_create_window(gui, "Pong", WIN_W, WIN_H, "pong");
    if (win < 0) {
        fprintf(stderr, "pong: cannot create window: %s\n", strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    reset_match();
    draw_field();
    last_ms = now_ms();
    for (;;) {
        struct gui_event event;
        int result = gui_poll_event(gui, &event, 16);
        int drained;
        long now;
        float dt;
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
        now = now_ms();
        dt = (float)(now - last_ms) / 1000.0f;
        last_ms = now;
        if (dt < 0.0f) dt = 0.0f;
        if (dt > 0.05f) dt = 0.05f;
        update_game(dt);
        if (need_draw) draw_frame();
    }
    gui_disconnect(gui);
    return 1;
}
