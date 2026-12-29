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
static int graphics_mode;
static int cursor_visible = 1;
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
    if (!fb_addr || graphics_mode || x < 0 || y < 0 || x >= cols || y >= rows) return;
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
    if (!fb_addr || graphics_mode || !cursor_visible) return;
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
    if (fb_addr && !graphics_mode) {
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
    if (final == 'H' || final == 'f' || final == 'A' || final == 'B' ||
        final == 'C' || final == 'D' || final == 'G')
        draw_cell(cursor_x >= cols ? cols - 1 : cursor_x,
                  cursor_y >= rows ? rows - 1 : cursor_y);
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
        if (ansi_private) {
            if (ansi_param_count > 0 && ansi_params[0] == 25 && (c == 'l' || c == 'h')) {
                cursor_visible = c == 'h';
                if (cursor_visible)
                    draw_cursor();
                else
                    draw_cell(cursor_x >= cols ? cols - 1 : cursor_x,
                              cursor_y >= rows ? rows - 1 : cursor_y);
            }
        } else {
            apply_ansi(c);
        }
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
int console_fb_info(struct fb_info *info) {
    if (!fb_addr) return -ENODEV;
    info->width = fb_width;
    info->height = fb_height;
    info->pitch = fb_pitch;
    info->bpp = fb_bpp;
    return 0;
}
uint64_t console_fb_size(void) {
    if (!fb_addr) return 0;
    return (uint64_t)fb_pitch * fb_height;
}
int console_fb_graphics(void) { return graphics_mode; }
int console_fb_set_graphics(int enabled) {
    if (enabled != 0 && enabled != 1) return -EINVAL;
    if (!fb_addr) return -ENODEV;
    if (enabled) {
        graphics_mode = 1;
        return 0;
    }
    graphics_mode = 0;
    input_head = input_tail;
    line_length = 0;
    eof_pending = 0;
    for (uint32_t y = 0; y < fb_height; y++) {
        uint32_t *pixels = (uint32_t *)(fb_addr + (uint64_t)y * fb_pitch);
        for (uint32_t x = 0; x < fb_width; x++) pixels[x] = bg_color;
    }
    redraw_all();
    return 0;
}
int console_fb_blit(const struct fb_blit *blit) {
    if (!fb_addr) return -ENODEV;
    if (blit->width == 0 || blit->height == 0) return 0;
    if (blit->width > 32768 || blit->height > 32768 || blit->src_pitch > 16777216)
        return -EINVAL;
    if ((uint64_t)blit->src_pitch < (uint64_t)blit->width * 4) return -EINVAL;
    int64_t dst_x0 = blit->x < 0 ? 0 : blit->x;
    int64_t dst_y0 = blit->y < 0 ? 0 : blit->y;
    int64_t dst_x1 = (int64_t)blit->x + blit->width;
    int64_t dst_y1 = (int64_t)blit->y + blit->height;
    if (dst_x1 > (int64_t)fb_width) dst_x1 = fb_width;
    if (dst_y1 > (int64_t)fb_height) dst_y1 = fb_height;
    if (dst_x1 <= dst_x0 || dst_y1 <= dst_y0) return 0;
    uint32_t clip_width = (uint32_t)(dst_x1 - dst_x0);
    uint32_t clip_height = (uint32_t)(dst_y1 - dst_y0);
    uint64_t src_x0 = (uint64_t)(dst_x0 - blit->x);
    uint64_t src_y0 = (uint64_t)(dst_y0 - blit->y);
    size_t row_bytes = (size_t)clip_width * 4;
    const uint8_t *src = (const uint8_t *)blit->pixels;
    for (uint32_t row = 0; row < clip_height; row++) {
        const uint8_t *src_row = src + (src_y0 + row) * blit->src_pitch + src_x0 * 4;
        if (!user_ptr_valid(src_row, row_bytes, 0)) return -EFAULT;
    }
    uint8_t *row_buffer = kmalloc(row_bytes);
    if (!row_buffer) return -ENOMEM;
    for (uint32_t row = 0; row < clip_height; row++) {
        const uint8_t *src_row = src + (src_y0 + row) * blit->src_pitch + src_x0 * 4;
        if (copy_from_user(row_buffer, src_row, row_bytes) != 0) {
            kfree(row_buffer);
            return -EFAULT;
        }
        uint8_t *dst_row = (uint8_t *)(fb_addr + (uint64_t)(dst_y0 + row) * fb_pitch +
                                       (uint64_t)dst_x0 * 4);
        memcpy(dst_row, row_buffer, row_bytes);
    }
    kfree(row_buffer);
    return 0;
}
int console_fb_read(uint64_t offset, void *buf, size_t len) {
    if (!fb_addr) return -ENODEV;
    uint64_t total = console_fb_size();
    if (offset >= total) return 0;
    if (len > total - offset) len = (size_t)(total - offset);
    if (copy_to_user(buf, (const void *)(fb_addr + offset), len) != 0) return -EFAULT;
    return (int)len;
}
int console_fb_write(uint64_t offset, const void *buf, size_t len) {
    if (!fb_addr) return -ENODEV;
    uint64_t total = console_fb_size();
    if (offset >= total) return -ENOSPC;
    if (len > total - offset) len = (size_t)(total - offset);
    if (copy_from_user((void *)(fb_addr + offset), buf, len) != 0) return -EFAULT;
    return (int)len;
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
