#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static char **lines;
static int line_count;
static int line_capacity;
static int cursor_row;
static int cursor_col;
static int row_offset;
static int col_offset;
static int modified;
static char filename[512];
static char status_message[256];

static void ensure_capacity(int needed) {
    if (needed <= line_capacity) return;
    int capacity = line_capacity ? line_capacity * 2 : 64;
    while (capacity < needed) capacity *= 2;
    lines = realloc(lines, sizeof(char *) * (size_t)capacity);
    line_capacity = capacity;
}
static void insert_line(int index, const char *text) {
    ensure_capacity(line_count + 1);
    for (int i = line_count; i > index; i--) lines[i] = lines[i - 1];
    lines[index] = strdup(text);
    line_count++;
}
static void delete_line(int index) {
    free(lines[index]);
    for (int i = index; i + 1 < line_count; i++) lines[i] = lines[i + 1];
    line_count--;
}
static void load_file(const char *path) {
    strncpy(filename, path, sizeof(filename) - 1);
    FILE *file = fopen(path, "r");
    if (!file) {
        insert_line(0, "");
        snprintf(status_message, sizeof(status_message), "New file: %s", path);
        return;
    }
    char buffer[4096];
    while (fgets(buffer, sizeof(buffer), file)) {
        buffer[strcspn(buffer, "\r\n")] = 0;
        insert_line(line_count, buffer);
    }
    fclose(file);
    if (line_count == 0) insert_line(0, "");
    snprintf(status_message, sizeof(status_message), "Opened %s (%d lines)", path, line_count);
}
static int save_file(void) {
    int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) {
        snprintf(status_message, sizeof(status_message), "Save failed: %s", strerror(errno));
        return -1;
    }
    for (int i = 0; i < line_count; i++) {
        write(fd, lines[i], strlen(lines[i]));
        write(fd, "\n", 1);
    }
    close(fd);
    modified = 0;
    snprintf(status_message, sizeof(status_message), "Saved %s (%d lines)", filename, line_count);
    return 0;
}
static void draw_screen(void) {
    struct winsize ws = { 25, 80, 0, 0 };
    ioctl(1, TIOCGWINSZ, &ws);
    int rows = ws.ws_row > 2 ? ws.ws_row : 25;
    int cols = ws.ws_col > 10 ? ws.ws_col : 80;
    if (cursor_row < row_offset) row_offset = cursor_row;
    if (cursor_row >= row_offset + rows - 1) row_offset = cursor_row - rows + 2;
    if (cursor_col < col_offset) col_offset = cursor_col;
    if (cursor_col >= col_offset + cols) col_offset = cursor_col - cols + 1;
    printf("\033[H");
    for (int screen_row = 0; screen_row < rows - 1; screen_row++) {
        int index = row_offset + screen_row;
        printf("\033[%d;1H\033[K", screen_row + 1);
        if (index < line_count) {
            const char *text = lines[index];
            int len = (int)strlen(text);
            if (col_offset < len) {
                int available = len - col_offset;
                if (available > cols) available = cols;
                fwrite(text + col_offset, 1, (size_t)available, stdout);
            }
        } else {
            printf("\033[90m~\033[0m");
        }
    }
    /* The kernel console does not implement SGR 7 (reverse video);
     * use supported bright-white-on-blue colors for the status bar. */
    printf("\033[%d;1H\033[97;44m", rows);
    char status[512];
    snprintf(status, sizeof(status), " JapOS edit  %s%s  line %d/%d col %d  Ctrl+S save  Ctrl+Q quit  %s",
             filename, modified ? " *" : "", cursor_row + 1, line_count, cursor_col + 1, status_message);
    int status_len = (int)strlen(status);
    if (status_len > cols) status_len = cols;
    fwrite(status, 1, (size_t)status_len, stdout);
    for (int i = status_len; i < cols; i++) putchar(' ');
    printf("\033[0m");
    printf("\033[%d;%dH", cursor_row - row_offset + 1, cursor_col - col_offset + 1);
    fflush(stdout);
}
static void insert_char(char c) {
    char *line = lines[cursor_row];
    int len = (int)strlen(line);
    char *next = malloc((size_t)len + 2);
    memcpy(next, line, (size_t)cursor_col);
    next[cursor_col] = c;
    memcpy(next + cursor_col + 1, line + cursor_col, (size_t)(len - cursor_col) + 1);
    free(line);
    lines[cursor_row] = next;
    cursor_col++;
    modified = 1;
}
static void insert_newline(void) {
    char *line = lines[cursor_row];
    char *tail = strdup(line + cursor_col);
    line[cursor_col] = 0;
    insert_line(cursor_row + 1, tail);
    free(tail);
    cursor_row++;
    cursor_col = 0;
    modified = 1;
}
static void backspace(void) {
    if (cursor_col > 0) {
        char *line = lines[cursor_row];
        memmove(line + cursor_col - 1, line + cursor_col, strlen(line + cursor_col) + 1);
        cursor_col--;
        modified = 1;
    } else if (cursor_row > 0) {
        int previous_len = (int)strlen(lines[cursor_row - 1]);
        char *joined = malloc((size_t)previous_len + strlen(lines[cursor_row]) + 1);
        strcpy(joined, lines[cursor_row - 1]);
        strcat(joined, lines[cursor_row]);
        free(lines[cursor_row - 1]);
        lines[cursor_row - 1] = joined;
        delete_line(cursor_row);
        cursor_row--;
        cursor_col = previous_len;
        modified = 1;
    }
}
static void delete_char(void) {
    char *line = lines[cursor_row];
    int len = (int)strlen(line);
    if (cursor_col < len) {
        memmove(line + cursor_col, line + cursor_col + 1, (size_t)(len - cursor_col));
        modified = 1;
    } else if (cursor_row + 1 < line_count) {
        char *joined = malloc((size_t)len + strlen(lines[cursor_row + 1]) + 1);
        strcpy(joined, line);
        strcat(joined, lines[cursor_row + 1]);
        free(line);
        lines[cursor_row] = joined;
        delete_line(cursor_row + 1);
        modified = 1;
    }
}
static void clamp_col(void) {
    int len = (int)strlen(lines[cursor_row]);
    if (cursor_col > len) cursor_col = len;
    if (cursor_col < 0) cursor_col = 0;
}
int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: edit <file>\n");
        return 1;
    }
    load_file(argv[1]);
    struct termios original;
    struct termios raw;
    int have_termios = tcgetattr(0, &original) == 0;
    if (have_termios) {
        raw = original;
        raw.c_lflag &= ~(ICANON | ECHO);
        tcsetattr(0, TCSANOW, &raw);
    }
    printf("\033[2J\033[H");
    int quit_armed = 0;
    for (;;) {
        draw_screen();
        unsigned char c;
        ssize_t count = read(0, &c, 1);
        if (count <= 0) break;
        if (c == 17 || c == 24) {
            if (modified && !quit_armed) {
                quit_armed = 1;
                snprintf(status_message, sizeof(status_message),
                         "Unsaved changes: press Ctrl+Q again to quit, Ctrl+S to save");
                continue;
            }
            break;
        }
        quit_armed = 0;
        if (c == 19) {
            save_file();
            continue;
        }
        if (c == 27) {
            unsigned char sequence[8];
            ssize_t first = read(0, &sequence[0], 1);
            if (first <= 0) continue;
            if (sequence[0] == '[') {
                ssize_t second = read(0, &sequence[1], 1);
                if (second <= 0) continue;
                if (sequence[1] == 'A') {
                    if (cursor_row > 0) cursor_row--;
                    clamp_col();
                } else if (sequence[1] == 'B') {
                    if (cursor_row + 1 < line_count) cursor_row++;
                    clamp_col();
                } else if (sequence[1] == 'C') {
                    if (cursor_col < (int)strlen(lines[cursor_row])) cursor_col++;
                    else if (cursor_row + 1 < line_count) {
                        cursor_row++;
                        cursor_col = 0;
                    }
                } else if (sequence[1] == 'D') {
                    if (cursor_col > 0) cursor_col--;
                    else if (cursor_row > 0) {
                        cursor_row--;
                        cursor_col = (int)strlen(lines[cursor_row]);
                    }
                } else if (sequence[1] == 'H') {
                    cursor_col = 0;
                } else if (sequence[1] == 'F') {
                    cursor_col = (int)strlen(lines[cursor_row]);
                } else if (sequence[1] >= '1' && sequence[1] <= '6') {
                    unsigned char tilde;
                    read(0, &tilde, 1);
                    if (sequence[1] == '3') delete_char();
                    else if (sequence[1] == '5') {
                        cursor_row -= 20;
                        if (cursor_row < 0) cursor_row = 0;
                        clamp_col();
                    } else if (sequence[1] == '6') {
                        cursor_row += 20;
                        if (cursor_row >= line_count) cursor_row = line_count - 1;
                        clamp_col();
                    } else if (sequence[1] == '1') cursor_col = 0;
                    else if (sequence[1] == '4') cursor_col = (int)strlen(lines[cursor_row]);
                }
            }
            continue;
        }
        if (c == '\r' || c == '\n') insert_newline();
        else if (c == 127 || c == 8) backspace();
        else if (c == '\t') {
            for (int i = 0; i < 4; i++) insert_char(' ');
        } else if (c >= 32 && c < 127) insert_char((char)c);
        status_message[0] = 0;
    }
    if (have_termios) tcsetattr(0, TCSANOW, &original);
    printf("\033[2J\033[H");
    fflush(stdout);
    return 0;
}
