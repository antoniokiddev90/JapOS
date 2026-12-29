#include "kernel.h"

#define MAX_COLS 240
#define MAX_ROWS 80
static uint64_t fb_addr;
static uint32_t fb_pitch, fb_width, fb_height;
static uint8_t fb_bpp;
static int cols = 80, rows = 25;
static int cursor_x, cursor_y;
static uint32_t fg_color = 0x00c0c0c0;
static uint32_t bg_color = 0x00000000;
static char grid_char[MAX_ROWS][MAX_COLS];
static uint32_t grid_fg[MAX_ROWS][MAX_COLS];
static uint32_t grid_bg[MAX_ROWS][MAX_COLS];
static int ansi_state;
static int ansi_params[4];
static int ansi_param_count;
static int ansi_private;
volatile int console_fg_pid = -1;
static int raw_mode;
static int echo_enabled = 1;
static uint8_t input_queue[8192];
static size_t input_head, input_tail;
static char line_buffer[1024];
static size_t line_length;
static int eof_pending;
static struct task *reader_waiter;

static const uint32_t ansi_colors[8] = {
    0x00000000, 0x00aa0000, 0x0000aa00, 0x00aa5500,
    0x000000aa, 0x00aa00aa, 0x0000aaaa, 0x00aaaaaa
};
static const uint32_t ansi_bright[8] = {
    0x00555555, 0x00ff5555, 0x0055ff55, 0x00ffff55,
    0x005555ff, 0x00ff55ff, 0x0055ffff, 0x00ffffff
};

int console_cols(void) { return cols; }
int console_rows(void) { return rows; }
void console_set_raw(int raw) { raw_mode = raw; }
void console_set_echo(int echo) { echo_enabled = echo; }
int console_is_raw(void) { return raw_mode; }
int console_echo_enabled(void) { return echo_enabled; }

static void draw_cell(int x, int y) {
    if (!fb_addr || x < 0 || y < 0 || x >= cols || y >= rows) return;
    uint8_t ch = (uint8_t)grid_char[y][x];
    uint32_t fg = grid_fg[y][x];
    uint32_t bg = grid_bg[y][x];
    for (int row = 0; row < 16; row++) {
        uint8_t bits = font8x16[ch][row];
        uint32_t *pixels = (uint32_t *)(fb_addr + (uint64_t)(y * 16 + row) * fb_pitch + (uint64_t)x * 8 * 4);
        for (int col = 0; col < 8; col++) {
            pixels[col] = (bits & (0x80 >> col)) ? fg : bg;
        }
    }
}
static void draw_cursor(void) {
    if (!fb_addr) return;
    int x = cursor_x >= cols ? cols - 1 : cursor_x;
    int y = cursor_y >= rows ? rows - 1 : cursor_y;
    uint32_t *pixels = (uint32_t *)(fb_addr + (uint64_t)(y * 16 + 15) * fb_pitch + (uint64_t)x * 8 * 4);
    for (int col = 0; col < 8; col++) pixels[col] = fg_color;
}
static void redraw_all(void) {
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++) draw_cell(x, y);
    draw_cursor();
}
static void clear_grid(void) {
    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++) {
            grid_char[y][x] = ' ';
            grid_fg[y][x] = fg_color;
            grid_bg[y][x] = bg_color;
        }
    }
    cursor_x = 0;
    cursor_y = 0;
    if (fb_addr) {
        for (uint32_t y = 0; y < fb_height; y++) {
            uint32_t *pixels = (uint32_t *)(fb_addr + (uint64_t)y * fb_pitch);
            for (uint32_t x = 0; x < fb_width; x++) pixels[x] = bg_color;
        }
    }
    draw_cursor();
}
void console_init(uint64_t addr, uint32_t pitch, uint32_t width, uint32_t height, uint8_t bpp) {
    fb_addr = addr;
    fb_pitch = pitch;
    fb_width = width;
    fb_height = height;
    fb_bpp = bpp;
    if (fb_addr && fb_bpp == 32) {
        cols = (int)(width / 8);
        rows = (int)(height / 16);
        if (cols > MAX_COLS) cols = MAX_COLS;
        if (rows > MAX_ROWS) rows = MAX_ROWS;
    } else {
        fb_addr = 0;
        cols = 80;
        rows = 25;
    }
    clear_grid();
}
static void scroll_up(void) {
    for (int y = 1; y < rows; y++) {
        for (int x = 0; x < cols; x++) {
            grid_char[y - 1][x] = grid_char[y][x];
            grid_fg[y - 1][x] = grid_fg[y][x];
            grid_bg[y - 1][x] = grid_bg[y][x];
        }
    }
    for (int x = 0; x < cols; x++) {
        grid_char[rows - 1][x] = ' ';
        grid_fg[rows - 1][x] = fg_color;
        grid_bg[rows - 1][x] = bg_color;
    }
    cursor_y = rows - 1;
    redraw_all();
}
static void newline(void) {
    cursor_x = 0;
    cursor_y++;
    if (cursor_y >= rows) scroll_up();
}
static void apply_ansi(char final) {
    int p0 = ansi_param_count > 0 ? ansi_params[0] : 0;
    int p1 = ansi_param_count > 1 ? ansi_params[1] : 0;
    switch (final) {
    case 'H':
    case 'f':
        cursor_y = (p0 > 0 ? p0 - 1 : 0);
        cursor_x = (p1 > 0 ? p1 - 1 : 0);
        if (cursor_y >= rows) cursor_y = rows - 1;
        if (cursor_x >= cols) cursor_x = cols - 1;
        break;
    case 'A': cursor_y -= p0 > 0 ? p0 : 1; if (cursor_y < 0) cursor_y = 0; break;
    case 'B': cursor_y += p0 > 0 ? p0 : 1; if (cursor_y >= rows) cursor_y = rows - 1; break;
    case 'C': cursor_x += p0 > 0 ? p0 : 1; if (cursor_x >= cols) cursor_x = cols - 1; break;
    case 'D': cursor_x -= p0 > 0 ? p0 : 1; if (cursor_x < 0) cursor_x = 0; break;
    case 'G': cursor_x = p0 > 0 ? p0 - 1 : 0; if (cursor_x >= cols) cursor_x = cols - 1; break;
    case 'J':
        if (p0 == 2 || p0 == 3) clear_grid();
        else {
            /* Reset attributes on erased cells too, like CSI K does.
             * Otherwise a previous colored background stays on cleared rows. */
            for (int x = cursor_x; x < cols; x++) {
                grid_char[cursor_y][x] = ' ';
                grid_fg[cursor_y][x] = fg_color;
                grid_bg[cursor_y][x] = bg_color;
                draw_cell(x, cursor_y);
            }
            for (int y = cursor_y + 1; y < rows; y++)
                for (int x = 0; x < cols; x++) {
                    grid_char[y][x] = ' ';
                    grid_fg[y][x] = fg_color;
                    grid_bg[y][x] = bg_color;
                    draw_cell(x, y);
                }
        }
        break;
    case 'K':
        for (int x = cursor_x; x < cols; x++) {
            grid_char[cursor_y][x] = ' ';
            grid_fg[cursor_y][x] = fg_color;
            grid_bg[cursor_y][x] = bg_color;
            draw_cell(x, cursor_y);
        }
        break;
    case 'm':
        if (ansi_param_count == 0) {
            fg_color = 0x00c0c0c0;
            bg_color = 0x00000000;
        }
        for (int i = 0; i < ansi_param_count; i++) {
            int code = ansi_params[i];
            if (code == 0) { fg_color = 0x00c0c0c0; bg_color = 0; }
            else if (code == 1) fg_color = 0x00ffffff;
            else if (code >= 30 && code <= 37) fg_color = ansi_colors[code - 30];
            else if (code >= 40 && code <= 47) bg_color = ansi_colors[code - 40];
            else if (code >= 90 && code <= 97) fg_color = ansi_bright[code - 90];
            else if (code >= 100 && code <= 107) bg_color = ansi_bright[code - 100];
            else if (code == 39) fg_color = 0x00c0c0c0;
            else if (code == 49) bg_color = 0;
        }
        break;
    default:
        break;
    }
    draw_cursor();
}
void console_putc(char c) {
    if (ansi_state == 1) {
        if (c == '[') {
            ansi_state = 2;
            ansi_param_count = 0;
            ansi_params[0] = ansi_params[1] = ansi_params[2] = ansi_params[3] = 0;
            ansi_private = 0;
        } else {
            ansi_state = 0;
        }
        return;
    }
    if (ansi_state == 2) {
        if (c == '?') { ansi_private = 1; return; }
        if (c >= '0' && c <= '9') {
            if (ansi_param_count == 0) ansi_param_count = 1;
            ansi_params[ansi_param_count - 1] = ansi_params[ansi_param_count - 1] * 10 + (c - '0');
            return;
        }
        if (c == ';') {
            if (ansi_param_count < 4) ansi_param_count++;
            return;
        }
        ansi_state = 0;
        if (!ansi_private) apply_ansi(c);
        return;
    }
    if (c == 27) { ansi_state = 1; return; }
    if (c == '\n') { draw_cell(cursor_x, cursor_y); newline(); draw_cursor(); return; }
    if (c == '\r') { draw_cell(cursor_x, cursor_y); cursor_x = 0; draw_cursor(); return; }
    if (c == '\b' || c == 127) {
        draw_cell(cursor_x, cursor_y);
        if (cursor_x > 0) cursor_x--;
        draw_cursor();
        return;
    }
    if (c == '\t') {
        int spaces = 8 - (cursor_x % 8);
        for (int i = 0; i < spaces; i++) console_putc(' ');
        return;
    }
    if ((uint8_t)c < 32) return;
    if (cursor_x >= cols) newline();
    grid_char[cursor_y][cursor_x] = c;
    grid_fg[cursor_y][cursor_x] = fg_color;
    grid_bg[cursor_y][cursor_x] = bg_color;
    draw_cell(cursor_x, cursor_y);
    cursor_x++;
    if (cursor_x >= cols) {
        cursor_x = 0;
        cursor_y++;
        if (cursor_y >= rows) scroll_up();
    }
    draw_cursor();
}
void console_write(const char *s, size_t n) {
    serial_write(s, n);
    for (size_t i = 0; i < n; i++) console_putc(s[i]);
}
static void queue_byte(uint8_t c) {
    size_t next = (input_tail + 1) % sizeof(input_queue);
    if (next == input_head) return;
    input_queue[input_tail] = c;
    input_tail = next;
}
static int queue_available(void) {
    return input_head != input_tail;
}
static void wake_reader(void) {
    if (reader_waiter && reader_waiter->state == TASK_BLOCKED) {
        reader_waiter->state = TASK_READY;
    }
}
void console_input_byte(uint8_t c) {
    if (raw_mode) {
        queue_byte(c);
        wake_reader();
        return;
    }
    if (c == 3) {
        line_length = 0;
        console_write("^C\n", 3);
        if (console_fg_pid > 0) {
            struct task *target = task_find(console_fg_pid);
            if (target) signal_send(target, SIGINT);
        }
        wake_reader();
        return;
    }
    if (c == 4) {
        if (line_length == 0) {
            eof_pending++;
        } else {
            for (size_t i = 0; i < line_length; i++) queue_byte((uint8_t)line_buffer[i]);
            line_length = 0;
        }
        wake_reader();
        return;
    }
    if (c == '\b' || c == 127) {
        if (line_length > 0) {
            line_length--;
            if (echo_enabled) console_write("\b \b", 3);
        }
        return;
    }
    if (c == '\n' || c == '\r') {
        if (echo_enabled) console_write("\n", 1);
        for (size_t i = 0; i < line_length; i++) queue_byte((uint8_t)line_buffer[i]);
        queue_byte('\n');
        line_length = 0;
        wake_reader();
        return;
    }
    if (c == 27) {
        if (line_length + 2 < sizeof(line_buffer)) {
            line_buffer[line_length++] = (char)c;
        }
        return;
    }
    if (line_length + 1 < sizeof(line_buffer)) {
        line_buffer[line_length++] = (char)c;
        if (echo_enabled && c >= 32 && c < 127) {
            char ch = (char)c;
            console_write(&ch, 1);
        }
    }
}
int console_input_ready(void) {
    return queue_available() || eof_pending > 0;
}
int console_read(char *buf, size_t n, int nonblock) {
    if (n == 0) return 0;
    for (;;) {
        if (queue_available()) {
            size_t count = 0;
            while (count < n && queue_available()) {
                buf[count++] = (char)input_queue[input_head];
                input_head = (input_head + 1) % sizeof(input_queue);
                if (!raw_mode && buf[count - 1] == '\n') break;
            }
            return (int)count;
        }
        if (eof_pending > 0) {
            eof_pending--;
            return 0;
        }
        if (current_task && (current_task->pending & ~current_task->blocked)) return -EINTR;
        if (nonblock) return -EAGAIN;
        reader_waiter = current_task;
        current_task->state = TASK_BLOCKED;
        schedule();
        reader_waiter = NULL;
    }
}
