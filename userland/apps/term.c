#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <gui.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WIN_W 720
#define WIN_H 480
#define PAD_X 8
#define PAD_Y 6
#define CELL_W 8
#define CELL_H 16
#define SCROLLBACK 400
#define LINE_BYTES 512
#define INPUT_MAX 1024
#define HISTORY_MAX 128
#define OUTQ_SIZE 8192
#define PROMPT "japos$ "
#define PROMPT_CELLS 7
#define TAB_H 24
#define MAX_TABS 6
#define CLIP_MAX 16384
#ifdef GUI_EV_DROP
#define HAVE_GUI_EXTRAS 1
#else
#define HAVE_GUI_EXTRAS 0
#endif

#define COL_BG GUI_RGB(18, 24, 38)
#define COL_TEXT GUI_RGB(220, 230, 245)
#define COL_PROMPT GUI_RGB(110, 168, 255)
#define COL_MUTED GUI_RGB(140, 155, 180)
#define COL_CURSOR GUI_RGB(47, 111, 237)
#define COL_TRACK GUI_RGB(40, 52, 74)
#define COL_THUMB GUI_RGB(96, 120, 160)

struct term_line {
    char text[LINE_BYTES];
    int len;
    int prompt_cells;
    int muted;
};

struct screen_row {
    char text[LINE_BYTES];
    int len;
    int prompt_cells;
    int muted;
    int valid;
    int highlight;
    int sel_from;
    int sel_to;
};

struct session {
    struct term_line f_lines[SCROLLBACK];
    int f_line_head;
    int f_line_count;
    int f_current_open;
    int f_cursor_col;
    int f_saved_col;
    int f_view_offset;
    char f_input[INPUT_MAX];
    int f_input_len;
    int f_input_cursor;
    char f_history[HISTORY_MAX][INPUT_MAX];
    int f_history_count;
    int f_history_pos;
    char f_history_saved[INPUT_MAX];
    pid_t f_shell_pid;
    int f_shell_in;
    int f_shell_out;
    int f_shell_alive;
    int f_exited_shown;
    char f_outq[OUTQ_SIZE];
    int f_outq_head;
    int f_outq_len;
    int f_esc_state;
    char f_csi_params[32];
    int f_csi_len;
    unsigned char f_utf8_pending[4];
    int f_utf8_pending_len;
    int f_utf8_expected;
    int unseen;
    int f_search_active;
    char f_search_query[128];
    int f_search_match;
    int f_sel_active;
    int f_sel_anchor_line;
    int f_sel_anchor_cell;
    int f_sel_end_line;
    int f_sel_end_cell;
    int f_selecting;
};

static gui_t *gui;
static int win;
static int win_w;
static int win_h;
static int cols;
static int rows;
static int focused = 1;

static struct session sessions[MAX_TABS];
static int tab_count = 1;
static int active_tab;
static int ui_active_tab;
static int tabs_dirty = 1;
static int search_dirty;
static int quit_requested;
static char status_text[128];
static long status_until_ms;
static char local_clip[CLIP_MAX];

#define lines (sessions[active_tab].f_lines)
#define line_head (sessions[active_tab].f_line_head)
#define line_count (sessions[active_tab].f_line_count)
#define current_open (sessions[active_tab].f_current_open)
#define cursor_col (sessions[active_tab].f_cursor_col)
#define saved_col (sessions[active_tab].f_saved_col)
#define view_offset (sessions[active_tab].f_view_offset)
#define input (sessions[active_tab].f_input)
#define input_len (sessions[active_tab].f_input_len)
#define input_cursor (sessions[active_tab].f_input_cursor)
#define history (sessions[active_tab].f_history)
#define history_count (sessions[active_tab].f_history_count)
#define history_pos (sessions[active_tab].f_history_pos)
#define history_saved (sessions[active_tab].f_history_saved)
#define shell_pid (sessions[active_tab].f_shell_pid)
#define shell_in (sessions[active_tab].f_shell_in)
#define shell_out (sessions[active_tab].f_shell_out)
#define shell_alive (sessions[active_tab].f_shell_alive)
#define exited_shown (sessions[active_tab].f_exited_shown)
#define outq (sessions[active_tab].f_outq)
#define outq_head (sessions[active_tab].f_outq_head)
#define outq_len (sessions[active_tab].f_outq_len)
#define esc_state (sessions[active_tab].f_esc_state)
#define csi_params (sessions[active_tab].f_csi_params)
#define csi_len (sessions[active_tab].f_csi_len)
#define utf8_pending (sessions[active_tab].f_utf8_pending)
#define utf8_pending_len (sessions[active_tab].f_utf8_pending_len)
#define utf8_expected (sessions[active_tab].f_utf8_expected)
#define search_active (sessions[active_tab].f_search_active)
#define search_query (sessions[active_tab].f_search_query)
#define search_match (sessions[active_tab].f_search_match)
#define sel_active (sessions[active_tab].f_sel_active)
#define sel_anchor_line (sessions[active_tab].f_sel_anchor_line)
#define sel_anchor_cell (sessions[active_tab].f_sel_anchor_cell)
#define sel_end_line (sessions[active_tab].f_sel_end_line)
#define sel_end_cell (sessions[active_tab].f_sel_end_cell)
#define selecting (sessions[active_tab].f_selecting)

static struct screen_row screen_cache[48];
static int prev_cursor_row = -1;
static int prev_cursor_col = -1;
static int prev_scroll_total = -1;
static int prev_scroll_offset = -1;

static void set_status(const char *text);
static void switch_tab(int index);
static void new_tab(void);
static void close_tab(int index);
static int start_shell(void);
static void stop_shell(void);
static void load_history(void);

static int utf8_lead_len(unsigned char b) {
    if (b < 0x80) return 1;
    if (b >= 0xc2 && b <= 0xdf) return 2;
    if (b >= 0xe0 && b <= 0xef) return 3;
    if (b >= 0xf0 && b <= 0xf4) return 4;
    return 0;
}

static int utf8_encode(int cp, char *out) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
}

static int utf8_decode(const unsigned char *s, int len, int *cp_out) {
    int cp;
    if (len == 2) {
        cp = ((s[0] & 0x1f) << 6) | (s[1] & 0x3f);
        if (cp < 0x80) return 0;
    } else if (len == 3) {
        cp = ((s[0] & 0x0f) << 12) | ((s[1] & 0x3f) << 6) | (s[2] & 0x3f);
        if (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff)) return 0;
    } else if (len == 4) {
        cp = ((s[0] & 0x07) << 18) | ((s[1] & 0x3f) << 12) |
             ((s[2] & 0x3f) << 6) | (s[3] & 0x3f);
        if (cp < 0x10000 || cp > 0x10ffff) return 0;
    } else {
        return 0;
    }
    *cp_out = cp;
    return 1;
}

static int seq_len_at(const char *s, int len, int off) {
    int n = utf8_lead_len((unsigned char)s[off]);
    if (n <= 1) return 1;
    if (off + n > len) return 1;
    for (int i = 1; i < n; i++) {
        if (((unsigned char)s[off + i] & 0xc0) != 0x80) return 1;
    }
    return n;
}

static int cell_count(const char *s, int len) {
    int cells = 0;
    int off = 0;
    while (off < len) {
        off += seq_len_at(s, len, off);
        cells++;
    }
    return cells;
}

static int cell_offset(const char *s, int len, int cell) {
    int off = 0;
    int cur = 0;
    while (off < len && cur < cell) {
        off += seq_len_at(s, len, off);
        cur++;
    }
    return off;
}

static struct term_line *line_at(int index) {
    return &lines[(line_head + index) % SCROLLBACK];
}

static struct term_line *push_line(void) {
    if (line_count == SCROLLBACK) {
        line_head = (line_head + 1) % SCROLLBACK;
        line_count--;
    }
    struct term_line *line = line_at(line_count);
    memset(line, 0, sizeof(*line));
    line_count++;
    if (view_offset > 0) view_offset++;
    return line;
}

static void clear_all_lines(void) {
    line_head = 0;
    line_count = 0;
    current_open = 0;
    cursor_col = 0;
    view_offset = 0;
}

static void clear_screen(void) {
    current_open = 0;
    cursor_col = 0;
    view_offset = 0;
    for (int i = 0; i < rows - 1; i++) push_line();
    view_offset = 0;
}

static void push_wrapped(const char *text, int len, int prompt_cells,
                         int muted) {
    int off = 0;
    int first = 1;
    current_open = 0;
    cursor_col = 0;
    for (;;) {
        int cells = cell_count(text + off, len - off);
        int take_cells = cells > cols ? cols : cells;
        int take = cell_offset(text + off, len - off, take_cells);
        struct term_line *line = push_line();
        if (take > LINE_BYTES - 1) take = LINE_BYTES - 1;
        memcpy(line->text, text + off, (size_t)take);
        line->len = take;
        line->text[take] = 0;
        line->prompt_cells = first ? prompt_cells : 0;
        line->muted = muted;
        first = 0;
        off += take;
        if (off >= len) break;
    }
}

static void push_muted(const char *text) {
    push_wrapped(text, (int)strlen(text), 0, 1);
}

static struct term_line *ensure_current(void) {
    if (!current_open) {
        struct term_line *line = push_line();
        current_open = 1;
        cursor_col = 0;
        return line;
    }
    return line_at(line_count - 1);
}

static void output_newline(void) {
    if (current_open) {
        current_open = 0;
    } else {
        push_line();
    }
    cursor_col = 0;
}

static void put_cell(int cp) {
    char enc[4];
    int n = utf8_encode(cp, enc);
    struct term_line *line = ensure_current();
    if (cursor_col >= cols) {
        current_open = 0;
        line = ensure_current();
    }
    int off = cell_offset(line->text, line->len, cursor_col);
    if (off < line->len) {
        int old = seq_len_at(line->text, line->len, off);
        int delta = n - old;
        if (line->len + delta < LINE_BYTES) {
            memmove(line->text + off + n, line->text + off + old,
                    (size_t)(line->len - off - old));
            memcpy(line->text + off, enc, (size_t)n);
            line->len += delta;
            line->text[line->len] = 0;
        }
    } else if (line->len + n < LINE_BYTES) {
        memcpy(line->text + line->len, enc, (size_t)n);
        line->len += n;
        line->text[line->len] = 0;
    }
    cursor_col++;
}

static int csi_first_param(int fallback) {
    if (csi_len == 0 || csi_params[0] < '0' || csi_params[0] > '9')
        return fallback;
    int value = 0;
    for (int i = 0; i < csi_len && csi_params[i] >= '0' &&
                    csi_params[i] <= '9';
         i++) {
        value = value * 10 + (csi_params[i] - '0');
        if (value > 10000) value = 10000;
    }
    return value;
}

static void handle_csi(unsigned char final) {
    int param = csi_first_param(-1);
    int n = param < 0 ? 1 : param;
    if (final == 'J') {
        if (param == 2) {
            clear_screen();
        } else if (param == 3) {
            clear_all_lines();
        } else if (param <= 0 && current_open) {
            struct term_line *line = line_at(line_count - 1);
            line->len = cell_offset(line->text, line->len, cursor_col);
            line->text[line->len] = 0;
        }
    } else if (final == 'K') {
        if (!current_open) return;
        struct term_line *line = line_at(line_count - 1);
        if (param <= 0) {
            line->len = cell_offset(line->text, line->len, cursor_col);
        } else if (param == 1) {
            int off = cell_offset(line->text, line->len, cursor_col);
            int suffix = line->len - off;
            if (cursor_col + suffix < LINE_BYTES) {
                memmove(line->text + cursor_col, line->text + off,
                        (size_t)suffix);
                memset(line->text, ' ', (size_t)cursor_col);
                line->len = cursor_col + suffix;
            }
        } else if (param == 2) {
            line->len = 0;
        }
        line->text[line->len] = 0;
    } else if (final == 'H' || final == 'f') {
        cursor_col = 0;
    } else if (final == 'G') {
        cursor_col = n - 1;
        if (cursor_col < 0) cursor_col = 0;
        if (cursor_col > cols) cursor_col = cols;
    } else if (final == 'C') {
        cursor_col += n;
        if (cursor_col > cols) cursor_col = cols;
    } else if (final == 'D') {
        cursor_col -= n;
        if (cursor_col < 0) cursor_col = 0;
    } else if (final == 's') {
        saved_col = cursor_col;
    } else if (final == 'u') {
        cursor_col = saved_col;
    }
}

enum {
    ESC_GROUND = 0,
    ESC_GOT,
    ESC_CSI,
    ESC_STRING,
    ESC_STRING_ESC,
    ESC_CHARSET,
    ESC_INTERMEDIATE
};

static void flush_utf8_pending(void) {
    if (utf8_pending_len > 0) {
        put_cell('?');
        utf8_pending_len = 0;
        utf8_expected = 0;
    }
}

static void feed_byte(unsigned char b) {
    if (esc_state == ESC_GOT) {
        if (b == '[') {
            esc_state = ESC_CSI;
            csi_len = 0;
        } else if (b == ']' || b == 'P' || b == 'X' || b == '^' ||
                   b == '_') {
            esc_state = ESC_STRING;
        } else if (b == '(' || b == ')' || b == '*' || b == '+' ||
                   b == '-' || b == '.' || b == '/') {
            esc_state = ESC_CHARSET;
        } else if (b >= 0x20 && b <= 0x2f) {
            esc_state = ESC_INTERMEDIATE;
        } else {
            esc_state = ESC_GROUND;
            if (b == 'c') {
                clear_all_lines();
            } else if (b == 'D' || b == 'E') {
                output_newline();
            } else if (b == '7') {
                saved_col = cursor_col;
            } else if (b == '8') {
                cursor_col = saved_col;
            }
        }
        return;
    }
    if (esc_state == ESC_CSI) {
        if (b >= 0x40 && b <= 0x7e) {
            csi_params[csi_len] = 0;
            handle_csi(b);
            esc_state = ESC_GROUND;
        } else if (b >= 0x20 && b <= 0x3f) {
            if (csi_len < (int)sizeof(csi_params) - 1)
                csi_params[csi_len++] = (char)b;
        } else {
            esc_state = ESC_GROUND;
            feed_byte(b);
        }
        return;
    }
    if (esc_state == ESC_STRING) {
        if (b == 0x07) {
            esc_state = ESC_GROUND;
        } else if (b == 0x1b) {
            esc_state = ESC_STRING_ESC;
        }
        return;
    }
    if (esc_state == ESC_STRING_ESC) {
        esc_state = ESC_GROUND;
        if (b != '\\') {
            feed_byte(0x1b);
            feed_byte(b);
        }
        return;
    }
    if (esc_state == ESC_CHARSET) {
        esc_state = ESC_GROUND;
        return;
    }
    if (esc_state == ESC_INTERMEDIATE) {
        if (b >= 0x30 && b <= 0x7e) esc_state = ESC_GROUND;
        return;
    }
    if (utf8_pending_len > 0) {
        if ((b & 0xc0) == 0x80) {
            utf8_pending[utf8_pending_len++] = b;
            if (utf8_pending_len >= utf8_expected) {
                int cp = '?';
                if (!utf8_decode(utf8_pending, utf8_expected, &cp)) cp = '?';
                utf8_pending_len = 0;
                utf8_expected = 0;
                put_cell(cp);
            }
            return;
        }
        flush_utf8_pending();
    }
    if (b == 0x1b) {
        esc_state = ESC_GOT;
    } else if (b == '\n') {
        output_newline();
    } else if (b == '\r') {
        cursor_col = 0;
    } else if (b == '\t') {
        int spaces = 8 - (cursor_col % 8);
        for (int i = 0; i < spaces; i++) put_cell(' ');
    } else if (b == 0x08) {
        if (cursor_col > 0) cursor_col--;
    } else if (b < 0x20 || b == 0x7f) {
        return;
    } else if (b < 0x80) {
        put_cell(b);
    } else {
        int n = utf8_lead_len(b);
        if (n == 0) {
            put_cell('?');
        } else {
            utf8_pending[0] = b;
            utf8_pending_len = 1;
            utf8_expected = n;
        }
    }
}

static void feed_output(const unsigned char *data, int len) {
    for (int i = 0; i < len; i++) feed_byte(data[i]);
}

static int input_cells(void) {
    return cell_count(input, input_len);
}

static int input_cursor_cells(void) {
    return cell_count(input, input_cursor);
}

static int prev_cell_offset(int off) {
    if (off <= 0) return 0;
    off--;
    while (off > 0 && ((unsigned char)input[off] & 0xc0) == 0x80) off--;
    return off;
}

static int next_cell_offset(int off) {
    if (off >= input_len) return input_len;
    return off + seq_len_at(input, input_len, off);
}

static void input_delete_range(int from, int to) {
    if (from < 0) from = 0;
    if (to > input_len) to = input_len;
    if (to <= from) return;
    memmove(input + from, input + to, (size_t)(input_len - to));
    input_len -= to - from;
    input[input_len] = 0;
    if (input_cursor > from) {
        input_cursor -= to - from;
        if (input_cursor < from) input_cursor = from;
    }
}

static void input_insert_cp(int cp) {
    char enc[4];
    int n = utf8_encode(cp, enc);
    int max_cells = cols * (rows - 1) - PROMPT_CELLS - 1;
    if (max_cells < 8) max_cells = 8;
    if (input_len + n >= INPUT_MAX) return;
    if (input_cells() >= max_cells) return;
    memmove(input + input_cursor + n, input + input_cursor,
            (size_t)(input_len - input_cursor));
    memcpy(input + input_cursor, enc, (size_t)n);
    input_len += n;
    input_cursor += n;
    input[input_len] = 0;
}

static void input_set(const char *text) {
    int len = (int)strlen(text);
    if (len >= INPUT_MAX) len = INPUT_MAX - 1;
    memcpy(input, text, (size_t)len);
    input_len = len;
    input_cursor = len;
    input[len] = 0;
}

static int history_path(char *dst, size_t cap) {
    const char *home = getenv("HOME");
    int len;
    if (!home || !home[0]) return -1;
    len = snprintf(dst, cap, "%s/.term_history", home);
    return len > 0 && (size_t)len < cap ? 0 : -1;
}

static void load_history(void) {
    char path[512];
    FILE *file;
    char line[INPUT_MAX];
    if (history_path(path, sizeof(path)) < 0) return;
    file = fopen(path, "r");
    if (!file) return;
    while (fgets(line, sizeof(line), file)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        if (len == 0) continue;
        if (history_count > 0 &&
            strcmp(history[history_count - 1], line) == 0)
            continue;
        if (history_count == HISTORY_MAX) {
            memmove(history[0], history[1],
                    sizeof(history[0]) * (HISTORY_MAX - 1));
            history_count--;
        }
        strcpy(history[history_count], line);
        history_count++;
    }
    fclose(file);
}

static void append_history_file(const char *entry) {
    char path[512];
    struct stat st;
    FILE *file;
    if (history_path(path, sizeof(path)) < 0) return;
    if (stat(path, &st) == 0 && st.st_size > 65536) {
        file = fopen(path, "w");
        if (!file) return;
        for (int i = 0; i < history_count; i++)
            fprintf(file, "%s\n", history[i]);
        fclose(file);
        return;
    }
    file = fopen(path, "a");
    if (!file) return;
    fprintf(file, "%s\n", entry);
    fclose(file);
}

static void history_add(void) {
    if (input_len == 0) return;
    if (history_count > 0 &&
        strcmp(history[history_count - 1], input) == 0)
        return;
    if (history_count == HISTORY_MAX) {
        memmove(history[0], history[1],
                sizeof(history[0]) * (HISTORY_MAX - 1));
        history_count--;
    }
    strcpy(history[history_count], input);
    history_count++;
    append_history_file(input);
}

static void history_move(int dir) {
    if (history_count == 0) return;
    if (dir < 0) {
        if (history_pos == -1) {
            strcpy(history_saved, input);
            history_pos = history_count - 1;
        } else if (history_pos > 0) {
            history_pos--;
        } else {
            return;
        }
        input_set(history[history_pos]);
    } else {
        if (history_pos == -1) return;
        history_pos++;
        if (history_pos >= history_count) {
            history_pos = -1;
            input_set(history_saved);
        } else {
            input_set(history[history_pos]);
        }
    }
}

static void set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static int start_shell(void) {
    int in_pipe[2];
    int out_pipe[2];
    if (pipe(in_pipe) < 0) return -1;
    if (pipe(out_pipe) < 0) {
        close(in_pipe[0]);
        close(in_pipe[1]);
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        return -1;
    }
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        dup2(in_pipe[0], 0);
        dup2(out_pipe[1], 1);
        dup2(out_pipe[1], 2);
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        int gfd = gui_fd(gui);
        if (gfd > 2) close(gfd);
        for (int i = 0; i < MAX_TABS; i++) {
            if (sessions[i].f_shell_in > 2) close(sessions[i].f_shell_in);
            if (sessions[i].f_shell_out > 2) close(sessions[i].f_shell_out);
        }
        char *argv[2];
        argv[0] = "shell";
        argv[1] = NULL;
        execv("/bin/shell", argv);
        fprintf(stderr, "term: cannot exec /bin/shell: %s\n",
                strerror(errno));
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    shell_pid = pid;
    shell_in = in_pipe[1];
    shell_out = out_pipe[0];
    shell_alive = 1;
    exited_shown = 0;
    outq_head = 0;
    outq_len = 0;
    set_nonblocking(shell_in);
    set_nonblocking(shell_out);
    return 0;
}

static void queue_to_shell(const char *data, int len) {
    if (!shell_alive || shell_in < 0) return;
    int dropped = 0;
    for (int i = 0; i < len; i++) {
        if (outq_len >= OUTQ_SIZE) {
            dropped = 1;
            break;
        }
        outq[(outq_head + outq_len) % OUTQ_SIZE] = data[i];
        outq_len++;
    }
    if (dropped) push_muted("[input dropped: shell is not reading]");
}

static void flush_outq(void) {
    while (outq_len > 0 && shell_in >= 0) {
        int chunk = OUTQ_SIZE - outq_head;
        if (chunk > outq_len) chunk = outq_len;
        ssize_t written = write(shell_in, outq + outq_head, (size_t)chunk);
        if (written > 0) {
            outq_head = (outq_head + (int)written) % OUTQ_SIZE;
            outq_len -= (int)written;
            continue;
        }
        if (written < 0 && errno == EINTR) continue;
        if (written < 0 && errno == EAGAIN) return;
        outq_head = 0;
        outq_len = 0;
        return;
    }
}

static void shell_exited(int status, int have_status) {
    if (!shell_alive && exited_shown) return;
    shell_alive = 0;
    if (shell_in >= 0) close(shell_in);
    if (shell_out >= 0) close(shell_out);
    shell_in = -1;
    shell_out = -1;
    outq_head = 0;
    outq_len = 0;
    if (!exited_shown) {
        char text[160];
        if (have_status && WIFEXITED(status) && WEXITSTATUS(status) != 0) {
            snprintf(text, sizeof(text),
                     "[shell exited with status %d - press Enter to restart]",
                     WEXITSTATUS(status));
        } else if (have_status && WIFSIGNALED(status)) {
            snprintf(text, sizeof(text),
                     "[shell killed by signal %d - press Enter to restart]",
                     WTERMSIG(status));
        } else {
            snprintf(text, sizeof(text),
                     "[shell exited - press Enter to restart, "
                     "close the window to quit]");
        }
        flush_utf8_pending();
        push_muted(text);
        exited_shown = 1;
        view_offset = 0;
        tabs_dirty = 1;
        if (active_tab != ui_active_tab) {
            sessions[active_tab].unseen = 1;
#if HAVE_GUI_EXTRAS
            gui_notify(gui, "Terminal", text, GUI_NOTIFY_NORMAL);
#endif
        }
    }
}

static void reap_shell(void) {
    if (shell_pid <= 0) return;
    int status = 0;
    pid_t result = waitpid(shell_pid, &status, WNOHANG);
    if (result == shell_pid) {
        shell_pid = -1;
        shell_exited(status, 1);
    } else if (result < 0 && errno == ECHILD) {
        shell_pid = -1;
        shell_exited(0, 0);
    }
}

static int signal_shell_children(int sig) {
    if (shell_pid <= 0) return 0;
    DIR *dir = opendir("/proc");
    if (!dir) return 0;
    int sent = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        int numeric = entry->d_name[0] != 0;
        for (int i = 0; entry->d_name[i]; i++) {
            if (entry->d_name[i] < '0' || entry->d_name[i] > '9')
                numeric = 0;
        }
        if (!numeric) continue;
        int pid = atoi(entry->d_name);
        if (pid <= 0 || pid == (int)shell_pid) continue;
        char path[128];
        snprintf(path, sizeof(path), "/proc/%d/status", pid);
        FILE *file = fopen(path, "r");
        if (!file) continue;
        char line[256];
        int ppid = -1;
        while (fgets(line, sizeof(line), file)) {
            if (strncmp(line, "PPid:", 5) == 0) ppid = atoi(line + 5);
        }
        fclose(file);
        if (ppid == (int)shell_pid) {
            if (kill((pid_t)pid, sig) == 0) sent++;
        }
    }
    closedir(dir);
    return sent;
}

static void stop_shell(void) {
    if (shell_in >= 0) close(shell_in);
    shell_in = -1;
    if (shell_pid > 0) {
        signal_shell_children(SIGTERM);
        kill(shell_pid, SIGTERM);
        int status = 0;
        int waited = 0;
        for (;;) {
            pid_t result = waitpid(shell_pid, &status, WNOHANG);
            if (result == shell_pid || result < 0) break;
            if (waited >= 50) {
                signal_shell_children(SIGKILL);
                kill(shell_pid, SIGKILL);
                while (waitpid(shell_pid, &status, 0) < 0 && errno == EINTR) {
                }
                break;
            }
            usleep(10000);
            waited++;
        }
        shell_pid = -1;
    }
    if (shell_out >= 0) close(shell_out);
    shell_out = -1;
    shell_alive = 0;
}

static void commit_input_line(const char *suffix) {
    char full[INPUT_MAX + 16];
    int len = snprintf(full, sizeof(full), "%s%s%s", PROMPT, input, suffix);
    if (len >= (int)sizeof(full)) len = (int)sizeof(full) - 1;
    push_wrapped(full, len, PROMPT_CELLS, 0);
}

static void submit_input(void) {
    commit_input_line("");
    history_add();
    history_pos = -1;
    history_saved[0] = 0;
    queue_to_shell(input, input_len);
    queue_to_shell("\n", 1);
    flush_outq();
    input_len = 0;
    input_cursor = 0;
    input[0] = 0;
}

static void interrupt_input(void) {
    commit_input_line("^C");
    input_len = 0;
    input_cursor = 0;
    input[0] = 0;
    history_pos = -1;
    outq_head = 0;
    outq_len = 0;
    signal_shell_children(SIGINT);
}

static void restart_shell(void) {
    if (shell_pid > 0) {
        kill(shell_pid, SIGKILL);
        int status = 0;
        while (waitpid(shell_pid, &status, 0) < 0 && errno == EINTR) {
        }
        shell_pid = -1;
    }
    if (shell_in >= 0) close(shell_in);
    if (shell_out >= 0) close(shell_out);
    shell_in = -1;
    shell_out = -1;
    if (start_shell() < 0) {
        char text[160];
        snprintf(text, sizeof(text),
                 "[cannot start /bin/shell: %s - press Enter to retry]",
                 strerror(errno));
        shell_alive = 0;
        exited_shown = 1;
        push_muted(text);
    }
}

static void scroll_view(int delta) {
    view_offset += delta;
    if (view_offset < 0) view_offset = 0;
}


static long now_ms(void);

static void set_status(const char *text) {
    size_t i = 0;
    while (text[i] && i + 1 < sizeof(status_text)) {
        status_text[i] = text[i];
        i++;
    }
    status_text[i] = 0;
    status_until_ms = now_ms() + 4000;
    tabs_dirty = 1;
}

static void invalidate_screen(void) {
    for (int i = 0; i < 48; i++) screen_cache[i].valid = 0;
    prev_cursor_row = -1;
    prev_cursor_col = -1;
    prev_scroll_total = -1;
    prev_scroll_offset = -1;
    tabs_dirty = 1;
    search_dirty = 1;
}

static void init_session(int index) {
    memset(&sessions[index], 0, sizeof(sessions[index]));
    sessions[index].f_history_pos = -1;
    sessions[index].f_shell_pid = -1;
    sessions[index].f_shell_in = -1;
    sessions[index].f_shell_out = -1;
    sessions[index].f_search_match = -1;
    sessions[index].f_sel_anchor_line = -1;
    sessions[index].f_sel_end_line = -1;
}

static void switch_tab(int index) {
    if (index < 0 || index >= tab_count) return;
    active_tab = index;
    ui_active_tab = index;
    sessions[index].unseen = 0;
    invalidate_screen();
    gui_clear(gui, win, COL_BG);
}

static void new_tab(void) {
    int index;
    if (tab_count >= MAX_TABS) {
        set_status("Tab limit reached (6). Close a tab first.");
        return;
    }
    index = tab_count;
    init_session(index);
    tab_count++;
    active_tab = index;
    load_history();
    push_muted("JapOS Terminal - new tab, /bin/shell over pipes (no pty)");
    if (start_shell() < 0) {
        char text[160];
        snprintf(text, sizeof(text),
                 "[cannot start /bin/shell: %s - press Enter to retry]",
                 strerror(errno));
        shell_alive = 0;
        exited_shown = 1;
        push_muted(text);
    }
    switch_tab(index);
    set_status("New tab. Ctrl+N/Ctrl+P switch tabs.");
}

static void close_tab(int index) {
    int next_active;
    if (index < 0 || index >= tab_count) return;
    active_tab = index;
    stop_shell();
    for (int i = index; i + 1 < tab_count; i++)
        sessions[i] = sessions[i + 1];
    tab_count--;
    if (tab_count == 0) {
        quit_requested = 1;
        return;
    }
    next_active = ui_active_tab;
    if (index < ui_active_tab) next_active--;
    if (next_active >= tab_count) next_active = tab_count - 1;
    if (next_active < 0) next_active = 0;
    switch_tab(next_active);
    set_status("Tab closed.");
}

static int input_row_count_fwd(void) {
    if (!shell_alive) return 0;
    return (PROMPT_CELLS + input_cells()) / cols + 1;
}

static int view_start_line(void) {
    int total = line_count + input_row_count_fwd();
    int start = total - rows - view_offset;
    return start < 0 ? 0 : start;
}

static int contains_ci(const char *text, int len, const char *needle) {
    int nlen = (int)strlen(needle);
    if (nlen == 0) return 1;
    for (int i = 0; i + nlen <= len; i++) {
        int j = 0;
        while (j < nlen) {
            char a = text[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) break;
            j++;
        }
        if (j == nlen) return 1;
    }
    return 0;
}

static int count_matches(void) {
    int total = 0;
    if (!search_query[0]) return 0;
    for (int i = 0; i < line_count; i++) {
        struct term_line *line = line_at(i);
        if (contains_ci(line->text, line->len, search_query)) total++;
    }
    return total;
}

static void find_in_scrollback(int dir) {
    int start;
    if (!search_query[0] || line_count == 0) {
        search_match = -1;
        search_dirty = 1;
        return;
    }
    start = search_match;
    for (int step = 1; step <= line_count; step++) {
        int idx = start + dir * step;
        idx %= line_count;
        if (idx < 0) idx += line_count;
        struct term_line *line = line_at(idx);
        if (contains_ci(line->text, line->len, search_query)) {
            int total = line_count + input_row_count_fwd();
            search_match = idx;
            view_offset = total - rows - idx;
            if (view_offset < 0) view_offset = 0;
            invalidate_screen();
            return;
        }
    }
    search_match = -1;
    set_status("No match in scrollback.");
    search_dirty = 1;
}

static void insert_text_into_input(const char *text, int quote_paths) {
    int inserted = 0;
    const char *p = text;
    if (!shell_alive) {
        set_status("Shell is not running in this tab.");
        return;
    }
    view_offset = 0;
    if (quote_paths) {
        while (*p) {
            const char *end = strchr(p, '\n');
            int len = end ? (int)(end - p) : (int)strlen(p);
            while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' '))
                len--;
            if (len > 0) {
                if (inserted) input_insert_cp(' ');
                input_insert_cp('\'');
                for (int i = 0; i < len; i++) {
                    if (p[i] == '\'') {
                        const char *esc = "'\\''";
                        for (int j = 0; esc[j]; j++)
                            input_insert_cp((unsigned char)esc[j]);
                    } else {
                        input_insert_cp((unsigned char)p[i]);
                    }
                }
                input_insert_cp('\'');
                inserted = 1;
            }
            if (!end) break;
            p = end + 1;
        }
        return;
    }
    while (*p) {
        unsigned char b = (unsigned char)*p;
        if (b == '\n' || b == '\r' || b == '\t') {
            input_insert_cp(' ');
            p++;
        } else if (b < 0x20 || b == 0x7f) {
            p++;
        } else if (b < 0x80) {
            input_insert_cp(b);
            p++;
        } else {
            int n = seq_len_at(p, (int)strlen(p), 0);
            int cp = '?';
            if (n > 1 && utf8_decode((const unsigned char *)p, n, &cp))
                input_insert_cp(cp);
            else
                input_insert_cp('?');
            p += n;
        }
    }
}

static int text_is_path_list(const char *text) {
    const char *p = text;
    int any = 0;
    if (!text[0]) return 0;
    while (*p) {
        const char *end = strchr(p, '\n');
        int len = end ? (int)(end - p) : (int)strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' '))
            len--;
        if (len == 0 || p[0] != '/') return 0;
        any = 1;
        if (!end) break;
        p = end + 1;
    }
    return any;
}

static void paste_clipboard(void) {
#if HAVE_GUI_EXTRAS
    char *got = gui_clipboard_get_files(gui);
    if (got && got[0] && text_is_path_list(got)) {
        insert_text_into_input(got, 1);
        free(got);
        set_status("Pasted file path(s).");
        return;
    }
    free(got);
    got = gui_clipboard_get_text(gui);
    if (got && got[0]) {
        insert_text_into_input(got, text_is_path_list(got));
        free(got);
        set_status("Pasted. Newlines became spaces.");
        return;
    }
    free(got);
#endif
    if (local_clip[0]) {
        insert_text_into_input(local_clip, text_is_path_list(local_clip));
        set_status("Pasted. Newlines became spaces.");
        return;
    }
    set_status("Clipboard is empty.");
}

static void selection_range(int *first_line, int *first_cell,
                            int *last_line, int *last_cell) {
    *first_line = sel_anchor_line;
    *first_cell = sel_anchor_cell;
    *last_line = sel_end_line;
    *last_cell = sel_end_cell;
    if (*last_line < *first_line ||
        (*last_line == *first_line && *last_cell < *first_cell)) {
        int tl = *first_line;
        int tc = *first_cell;
        *first_line = *last_line;
        *first_cell = *last_cell;
        *last_line = tl;
        *last_cell = tc;
    }
}

static void copy_selection(void) {
    int first_line, first_cell, last_line, last_cell;
    int pos = 0;
    if (!sel_active) return;
    selection_range(&first_line, &first_cell, &last_line, &last_cell);
    for (int idx = first_line; idx <= last_line && idx < line_count; idx++) {
        struct term_line *line = line_at(idx);
        int cells = cell_count(line->text, line->len);
        int from = idx == first_line ? first_cell : 0;
        int to = idx == last_line ? last_cell : cells;
        int from_off;
        int to_off;
        if (from < 0) from = 0;
        if (to > cells) to = cells;
        if (to < from) to = from;
        from_off = cell_offset(line->text, line->len, from);
        to_off = cell_offset(line->text, line->len, to);
        while (to_off > from_off && line->text[to_off - 1] == ' ') to_off--;
        if (pos > 0 && pos + 1 < CLIP_MAX) local_clip[pos++] = '\n';
        for (int i = from_off; i < to_off && pos + 1 < CLIP_MAX; i++)
            local_clip[pos++] = line->text[i];
    }
    local_clip[pos] = 0;
    if (pos == 0) return;
#if HAVE_GUI_EXTRAS
    gui_clipboard_set_text(gui, local_clip);
#endif
    {
        char text[96];
        snprintf(text, sizeof(text), "Copied %d chars to clipboard.", pos);
        set_status(text);
    }
}

static int tab_width(void) {
    int avail = win_w - 96;
    int w = tab_count > 0 ? avail / tab_count : 88;
    if (w > 88) w = 88;
    if (w < 56) w = 56;
    return w;
}

static void handle_mouse(struct gui_event *event) {
    if (event->wheel != 0) {
        scroll_view(event->wheel * 3);
        return;
    }
    if (event->y < TAB_H) {
        if (event->kind != GUI_MOUSE_DOWN) return;
        if (!(event->buttons & GUI_MOUSE_LEFT)) return;
        {
            int w = tab_width();
            int plus_x = 6 + tab_count * (w + 4);
            if (event->x >= plus_x && event->x < plus_x + 32) {
                new_tab();
                return;
            }
            for (int i = 0; i < tab_count; i++) {
                int x = 6 + i * (w + 4);
                if (event->x >= x && event->x < x + w) {
                    if (tab_count > 1 && event->x >= x + w - 18)
                        close_tab(i);
                    else
                        switch_tab(i);
                    return;
                }
            }
        }
        return;
    }
    {
        int row = (event->y - TAB_H - PAD_Y) / CELL_H;
        int cell = (event->x - PAD_X) / CELL_W;
        int logical;
        if (row < 0) row = 0;
        if (row >= rows) row = rows - 1;
        if (cell < 0) cell = 0;
        if (cell > cols) cell = cols;
        logical = view_start_line() + row;
        if (event->kind == GUI_MOUSE_DOWN && logical >= line_count) return;
        if (logical >= line_count) logical = line_count - 1;
        if (logical < 0) return;
        if (event->kind == GUI_MOUSE_DOWN &&
            (event->buttons & GUI_MOUSE_LEFT)) {
            sel_anchor_line = logical;
            sel_anchor_cell = cell;
            sel_end_line = logical;
            sel_end_cell = cell;
            sel_active = 1;
            selecting = 1;
            invalidate_screen();
        } else if (event->kind == GUI_MOUSE_MOVE && selecting &&
                   (event->buttons & GUI_MOUSE_LEFT)) {
            sel_end_line = logical;
            sel_end_cell = cell;
            invalidate_screen();
        } else if (event->kind == GUI_MOUSE_UP && selecting) {
            sel_end_line = logical;
            sel_end_cell = cell;
            selecting = 0;
            if (sel_anchor_line == sel_end_line &&
                sel_anchor_cell == sel_end_cell) {
                sel_active = 0;
            } else {
                copy_selection();
            }
            invalidate_screen();
        }
    }
}

static void search_key(struct gui_event *event) {
    int key = event->key;
    size_t len = strlen(search_query);
    if (key == GUI_KEY_ESCAPE) {
        search_active = 0;
        search_match = -1;
        view_offset = 0;
        gui_clear(gui, win, COL_BG);
        invalidate_screen();
    } else if (key == GUI_KEY_ENTER || key == 6 ||
               key == GUI_KEY_DOWN) {
        find_in_scrollback(1);
    } else if (key == GUI_KEY_UP) {
        find_in_scrollback(-1);
    } else if (key == GUI_KEY_BACKSPACE) {
        if (len > 0) {
            len--;
            while (len > 0 && (search_query[len] & 0xc0) == 0x80) len--;
            search_query[len] = 0;
            search_match = -1;
            search_dirty = 1;
            invalidate_screen();
        }
    } else if (event->kind == 1 && key >= 32 && key != 127 &&
               len + 4 < sizeof(search_query)) {
        if (key < 0x80) {
            search_query[len] = (char)key;
            search_query[len + 1] = 0;
        } else if (key < 0x800) {
            search_query[len] = (char)(0xc0 | (key >> 6));
            search_query[len + 1] = (char)(0x80 | (key & 0x3f));
            search_query[len + 2] = 0;
        } else if (key < 0x10000) {
            search_query[len] = (char)(0xe0 | (key >> 12));
            search_query[len + 1] = (char)(0x80 | ((key >> 6) & 0x3f));
            search_query[len + 2] = (char)(0x80 | (key & 0x3f));
            search_query[len + 3] = 0;
        } else {
            search_query[len] = (char)(0xf0 | (key >> 18));
            search_query[len + 1] = (char)(0x80 | ((key >> 12) & 0x3f));
            search_query[len + 2] = (char)(0x80 | ((key >> 6) & 0x3f));
            search_query[len + 3] = (char)(0x80 | (key & 0x3f));
            search_query[len + 4] = 0;
        }
        search_match = -1;
        search_dirty = 1;
        invalidate_screen();
    }
}


static void handle_key(struct gui_event *event) {
    int key = event->key;
    if (search_active) {
        search_key(event);
        return;
    }
    if (key == 20) {
        new_tab();
        return;
    }
    if (key == 14) {
        switch_tab((ui_active_tab + 1) % tab_count);
        return;
    }
    if (key == 16) {
        switch_tab((ui_active_tab + tab_count - 1) % tab_count);
        return;
    }
    if (key == 6) {
        search_active = 1;
        search_match = -1;
        search_dirty = 1;
        invalidate_screen();
        return;
    }
    if (key == 22) {
        paste_clipboard();
        return;
    }
    if (key == GUI_KEY_PAGE_UP) {
        scroll_view(rows - 1 > 0 ? rows - 1 : 1);
        return;
    }
    if (key == GUI_KEY_PAGE_DOWN) {
        scroll_view(-(rows - 1 > 0 ? rows - 1 : 1));
        return;
    }
    if (!shell_alive) {
        if (key == GUI_KEY_ENTER) {
            view_offset = 0;
            restart_shell();
        }
        return;
    }
    if (key == GUI_KEY_ESCAPE) return;
    view_offset = 0;
    if (key == GUI_KEY_ENTER) {
        submit_input();
    } else if (key == GUI_KEY_BACKSPACE) {
        if (input_cursor > 0) {
            int from = prev_cell_offset(input_cursor);
            input_delete_range(from, input_cursor);
        }
    } else if (key == GUI_KEY_DELETE) {
        if (input_cursor < input_len)
            input_delete_range(input_cursor, next_cell_offset(input_cursor));
    } else if (key == GUI_KEY_LEFT) {
        input_cursor = prev_cell_offset(input_cursor);
    } else if (key == GUI_KEY_RIGHT) {
        input_cursor = next_cell_offset(input_cursor);
    } else if (key == GUI_KEY_HOME) {
        input_cursor = 0;
    } else if (key == GUI_KEY_END) {
        input_cursor = input_len;
    } else if (key == GUI_KEY_UP) {
        history_move(-1);
    } else if (key == GUI_KEY_DOWN) {
        history_move(1);
    } else if (key == GUI_KEY_TAB) {
        int cells = PROMPT_CELLS + input_cursor_cells();
        int spaces = 8 - (cells % 8);
        for (int i = 0; i < spaces; i++) input_insert_cp(' ');
    } else if (key == 3) {
        interrupt_input();
    } else if (key == 4) {
        if (input_len == 0) {
            if (shell_in >= 0) close(shell_in);
            shell_in = -1;
            outq_head = 0;
            outq_len = 0;
        } else if (input_cursor < input_len) {
            input_delete_range(input_cursor, next_cell_offset(input_cursor));
        }
    } else if (key == 1) {
        input_cursor = 0;
    } else if (key == 5) {
        input_cursor = input_len;
    } else if (key == 21) {
        input_delete_range(0, input_cursor);
        input_cursor = 0;
    } else if (key == 11) {
        input_delete_range(input_cursor, input_len);
    } else if (key == 23) {
        int end = input_cursor;
        int start = end;
        while (start > 0 && input[start - 1] == ' ') start--;
        while (start > 0 && input[start - 1] != ' ') start--;
        input_delete_range(start, end);
        input_cursor = start;
    } else if (key == 12) {
        clear_screen();
    } else if (event->kind == 1 && key >= 32 && key != 127) {
        input_insert_cp(key);
    }
}

static long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return 0;
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void draw_text_chunks(int x, int y, gui_color_t color,
                             const char *text, int len) {
    int off = 0;
    while (off < len) {
        int take = len - off;
        if (take > 127) {
            take = 127;
            while (take > 0 &&
                   ((unsigned char)text[off + take] & 0xc0) == 0x80)
                take--;
            if (take == 0) take = 127;
        }
        char chunk[128];
        memcpy(chunk, text + off, (size_t)take);
        chunk[take] = 0;
        gui_text(gui, win, x, y, 1, color, chunk);
        x += cell_count(text + off, take) * CELL_W;
        off += take;
    }
}

static int input_row_count(void) {
    if (!shell_alive) return 0;
    return (PROMPT_CELLS + input_cells()) / cols + 1;
}

static void render(void) {
    int input_rows = input_row_count();
    int total = line_count + input_rows;
    int max_offset = total > rows ? total - rows : 0;
    if (view_offset > max_offset) view_offset = max_offset;
    if (view_offset < 0) view_offset = 0;
    int start = total - rows - view_offset;
    if (start < 0) start = 0;

    char full_input[INPUT_MAX + 16];
    int full_len = 0;
    if (shell_alive) {
        full_len = snprintf(full_input, sizeof(full_input), "%s%s", PROMPT,
                            input);
        if (full_len >= (int)sizeof(full_input))
            full_len = (int)sizeof(full_input) - 1;
    }

    int cursor_row = -1;
    int cursor_cell = -1;
    if (shell_alive && focused && (now_ms() / 530) % 2 == 0) {
        int cells = PROMPT_CELLS + input_cursor_cells();
        int logical = line_count + cells / cols;
        int screen = logical - start;
        if (screen >= 0 && screen < rows) {
            cursor_row = screen;
            cursor_cell = cells % cols;
        }
    }
    if (cursor_row != prev_cursor_row || cursor_cell != prev_cursor_col) {
        if (prev_cursor_row >= 0 && prev_cursor_row < rows)
            screen_cache[prev_cursor_row].valid = 0;
        if (cursor_row >= 0) screen_cache[cursor_row].valid = 0;
        prev_cursor_row = cursor_row;
        prev_cursor_col = cursor_cell;
    }

    int drew = 0;
    int cursor_row_redrawn = 0;
    for (int r = 0; r < rows; r++) {
        struct screen_row desired;
        memset(&desired, 0, sizeof(desired));
        desired.valid = 1;
        int logical = start + r;
        if (logical < line_count) {
            struct term_line *line = line_at(logical);
            desired.len = line->len;
            memcpy(desired.text, line->text, (size_t)line->len + 1);
            desired.prompt_cells = line->prompt_cells;
            desired.muted = line->muted;
        } else if (logical < total) {
            int segment = logical - line_count;
            int from = cell_offset(full_input, full_len, segment * cols);
            int to = cell_offset(full_input, full_len, (segment + 1) * cols);
            desired.len = to - from;
            if (desired.len > LINE_BYTES - 1) desired.len = LINE_BYTES - 1;
            memcpy(desired.text, full_input + from, (size_t)desired.len);
            desired.text[desired.len] = 0;
            desired.prompt_cells = segment == 0 ? PROMPT_CELLS : 0;
        }
        desired.highlight =
            search_active && logical == search_match && logical < line_count;
        desired.sel_from = 0;
        desired.sel_to = 0;
        if (sel_active && logical < line_count) {
            int first_line, first_cell, last_line, last_cell;
            selection_range(&first_line, &first_cell, &last_line,
                            &last_cell);
            if (logical >= first_line && logical <= last_line) {
                desired.sel_from = logical == first_line ? first_cell : 0;
                desired.sel_to =
                    logical == last_line
                        ? last_cell
                        : cell_count(desired.text, desired.len);
            }
        }
        struct screen_row *cached = &screen_cache[r];
        if (cached->valid && cached->len == desired.len &&
            cached->prompt_cells == desired.prompt_cells &&
            cached->muted == desired.muted &&
            cached->highlight == desired.highlight &&
            cached->sel_from == desired.sel_from &&
            cached->sel_to == desired.sel_to &&
            memcmp(cached->text, desired.text, (size_t)desired.len) == 0) {
            continue;
        }
        int y = TAB_H + PAD_Y + r * CELL_H;
        gui_fill_rect(gui, win, 0, y, win_w - 8, CELL_H, COL_BG);
        if (desired.highlight)
            gui_fill_rect(gui, win, 0, y, win_w - 8, CELL_H,
                          GUI_RGB(96, 74, 24));
        if (desired.sel_to > desired.sel_from)
            gui_fill_rect(gui, win, PAD_X + desired.sel_from * CELL_W, y,
                          (desired.sel_to - desired.sel_from) * CELL_W,
                          CELL_H, GUI_RGB(47, 90, 160));
        if (desired.len > 0) {
            int prompt_bytes = cell_offset(desired.text, desired.len,
                                           desired.prompt_cells);
            gui_color_t color = desired.muted ? COL_MUTED : COL_TEXT;
            if (prompt_bytes > 0) {
                draw_text_chunks(PAD_X, y, COL_PROMPT, desired.text,
                                 prompt_bytes);
            }
            if (desired.len > prompt_bytes) {
                draw_text_chunks(PAD_X + desired.prompt_cells * CELL_W, y,
                                 color, desired.text + prompt_bytes,
                                 desired.len - prompt_bytes);
            }
        }
        *cached = desired;
        drew = 1;
        if (r == cursor_row) cursor_row_redrawn = 1;
    }

    if (cursor_row >= 0 && cursor_row_redrawn) {
        int x = PAD_X + cursor_cell * CELL_W;
        int y = TAB_H + PAD_Y + cursor_row * CELL_H;
        gui_fill_rect(gui, win, x, y, CELL_W, CELL_H, COL_CURSOR);
        if (input_cursor < input_len) {
            int n = seq_len_at(input, input_len, input_cursor);
            char ch[8];
            memcpy(ch, input + input_cursor, (size_t)n);
            ch[n] = 0;
            gui_text(gui, win, x, y, 1, COL_BG, ch);
        }
        drew = 1;
    }

    if (total != prev_scroll_total || view_offset != prev_scroll_offset) {
        int track_h = rows * CELL_H;
        gui_fill_rect(gui, win, win_w - 6, TAB_H + PAD_Y, 4, track_h,
                      COL_BG);
        if (total > rows) {
            int thumb_h = track_h * rows / total;
            if (thumb_h < 16) thumb_h = 16;
            int travel = track_h - thumb_h;
            int thumb_y = TAB_H + PAD_Y;
            if (max_offset > 0)
                thumb_y += travel * (max_offset - view_offset) / max_offset;
            gui_fill_rect(gui, win, win_w - 6, TAB_H + PAD_Y, 4, track_h,
                          COL_TRACK);
            gui_fill_rect(gui, win, win_w - 6, thumb_y, 4, thumb_h,
                          COL_THUMB);
        }
        prev_scroll_total = total;
        prev_scroll_offset = view_offset;
        drew = 1;
    }

    if (tabs_dirty || (status_text[0] && now_ms() > status_until_ms)) {
        int w = tab_width();
        gui_fill_rect(gui, win, 0, 0, win_w, TAB_H, GUI_RGB(24, 34, 54));
        for (int i = 0; i < tab_count; i++) {
            int x = 6 + i * (w + 4);
            char label[32];
            gui_round_rect(gui, win, x, 3, w, TAB_H - 6, 5,
                           i == ui_active_tab ? GUI_RGB(47, 90, 160)
                                              : GUI_RGB(36, 48, 70),
                           COL_TRACK);
            snprintf(label, sizeof(label), "%d%s%s", i + 1,
                     sessions[i].f_shell_alive ? "" : " exited",
                     sessions[i].unseen ? " *" : "");
            gui_text(gui, win, x + 8, 7, 1, COL_TEXT, label);
            if (tab_count > 1)
                gui_text(gui, win, x + w - 14, 7, 1, COL_MUTED, "x");
        }
        {
            int plus_x = 6 + tab_count * (w + 4);
            gui_round_rect(gui, win, plus_x, 3, 32, TAB_H - 6, 5,
                           GUI_RGB(36, 48, 70), COL_TRACK);
            gui_text(gui, win, plus_x + 12, 7, 1, COL_TEXT, "+");
            if (status_text[0] && now_ms() <= status_until_ms) {
                gui_text(gui, win, plus_x + 40, 7, 1, COL_MUTED,
                         status_text);
            } else {
                status_text[0] = 0;
                gui_text(gui, win, plus_x + 40, 7, 1, COL_MUTED,
                         "Ctrl+T tab  Ctrl+F find  drag to copy");
            }
        }
        tabs_dirty = 0;
        drew = 1;
    }
    if (search_active && search_dirty) {
        char bar[220];
        int y = win_h - 26;
        gui_fill_rect(gui, win, 0, y, win_w, 26, GUI_RGB(24, 34, 54));
        snprintf(bar, sizeof(bar),
                 "Find: %s_   %d match(es)  Enter next  Up prev  Esc close",
                 search_query, count_matches());
        gui_text(gui, win, PAD_X, y + 5, 1, COL_TEXT, bar);
        search_dirty = 0;
        drew = 1;
    }
    if (drew) gui_present(gui, win);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    gui = gui_connect("term");
    if (!gui) {
        fprintf(stderr, "term: start the window manager first (ui)\n");
        return 1;
    }
    win = gui_create_window(gui, "Terminal", WIN_W, WIN_H, "term");
    if (win < 0) {
        fprintf(stderr, "term: cannot create window: %s\n", strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    win_w = WIN_W;
    win_h = WIN_H;
    gui_window_size(gui, win, &win_w, &win_h);
    cols = (win_w - PAD_X - 8) / CELL_W;
    rows = (win_h - TAB_H - PAD_Y * 2) / CELL_H;
    if (cols < 10) cols = 10;
    if (rows < 3) rows = 3;
    if (rows > 48) rows = 48;
    init_session(0);
    gui_clear(gui, win, COL_BG);
    gui_present(gui, win);

    load_history();
    push_muted("JapOS Terminal - /bin/shell over pipes (no pty)");
    push_muted("Ctrl+T new tab, Ctrl+N/Ctrl+P switch, Ctrl+F find, "
               "Ctrl+V paste, drag text to copy");
    push_muted("Ctrl+C interrupts, Ctrl+D ends input, "
               "PageUp/PageDown or wheel scrolls");
    if (start_shell() < 0) {
        char text[160];
        snprintf(text, sizeof(text),
                 "[cannot start /bin/shell: %s - press Enter to retry]",
                 strerror(errno));
        shell_alive = 0;
        exited_shown = 1;
        push_muted(text);
    }
    render();

    int done = 0;
    int exit_code = 0;
    while (!done && !quit_requested) {
        struct pollfd fds[1 + MAX_TABS];
        int fd_session[1 + MAX_TABS];
        int nfds = 0;
        int gui_index = nfds;
        fds[nfds].fd = gui_fd(gui);
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        fd_session[nfds] = -1;
        nfds++;
        for (int i = 0; i < tab_count; i++) {
            if (sessions[i].f_shell_out < 0) continue;
            fds[nfds].fd = sessions[i].f_shell_out;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            fd_session[nfds] = i;
            nfds++;
        }
        active_tab = ui_active_tab;
        int tabs_before = tab_count;
        int ready = poll(fds, (nfds_t)nfds,
                         shell_alive && focused ? 50 : 250);
        if (ready < 0 && errno != EINTR) {
            exit_code = 1;
            break;
        }
        if (ready > 0 && (fds[gui_index].revents & (POLLIN | POLLHUP | POLLERR))) {
            for (;;) {
                struct gui_event event;
                int result = gui_poll_event(gui, &event, 0);
                if (result < 0) {
                    done = 1;
                    exit_code = 1;
                    break;
                }
                if (result == 0) break;
                active_tab = ui_active_tab;
                if (event.type == GUI_EV_CLOSE) {
                    done = 1;
                } else if (event.type == GUI_EV_KEY) {
                    handle_key(&event);
                } else if (event.type == GUI_EV_MOUSE) {
                    handle_mouse(&event);
                } else if (event.type == GUI_EV_FOCUS) {
                    focused = event.kind ? 1 : 0;
                }
#if HAVE_GUI_EXTRAS
                else if (event.type == GUI_EV_DROP) {
                    if (event.drop_data && event.drop_size > 0) {
                        if (event.drop_format == GUI_CLIPBOARD_FILES)
                            insert_text_into_input(event.drop_data, 1);
                        else
                            insert_text_into_input(
                                event.drop_data,
                                text_is_path_list(event.drop_data));
                        set_status("Dropped into input. Press Enter to run.");
                    }
                } else if (event.type == GUI_EV_DRAG_DONE) {
                    set_status("Drag finished.");
                }
#endif
                if (quit_requested) break;
            }
        }
        if (done || quit_requested) break;
        if (ready > 0 && tab_count == tabs_before) {
            for (int f = 1; f < nfds; f++) {
                int index = fd_session[f];
                if (index < 0 || index >= tab_count) continue;
                if (!(fds[f].revents & (POLLIN | POLLHUP | POLLERR)))
                    continue;
                active_tab = index;
                int budget = 65536;
                while (budget > 0 && shell_out >= 0) {
                    unsigned char buffer[8192];
                    ssize_t got = read(shell_out, buffer, sizeof(buffer));
                    if (got > 0) {
                        feed_output(buffer, (int)got);
                        if (index != ui_active_tab) {
                            sessions[index].unseen = 1;
                            tabs_dirty = 1;
                        }
                        budget -= (int)got;
                        if (got < (ssize_t)sizeof(buffer)) break;
                        continue;
                    }
                    if (got == 0) {
                        reap_shell();
                        if (shell_alive) shell_exited(0, 0);
                    }
                    break;
                }
            }
        }
        for (int i = 0; i < tab_count; i++) {
            active_tab = i;
            reap_shell();
            flush_outq();
        }
        active_tab = ui_active_tab;
        render();
    }



    for (int i = 0; i < tab_count; i++) {
        active_tab = i;
        stop_shell();
    }
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return exit_code;
}
