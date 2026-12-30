#include <errno.h>
#include <gui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WIN_W 640
#define WIN_H 480
#define LINE_H 18
#define APP_PATH_MAX 1024
#define MAX_FILE_BYTES (4 * 1024 * 1024)
#define WIDGET_NEW 1
#define WIDGET_OPEN 2
#define WIDGET_SAVE 3
#define WIDGET_PATH 4

#define PENDING_NONE 0
#define PENDING_NEW 1
#define PENDING_OPEN 2

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);
static const gui_color_t COL_GUTTER = GUI_RGB(246, 248, 252);
static const gui_color_t COL_CURRENT = GUI_RGB(232, 240, 253);

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static int panel_x = 12;
static int panel_y = 52;
static int panel_w = WIN_W - 24;
static int panel_h = WIN_H - 108;
static int gutter_w = 46;
static int visible_lines = 20;
static int visible_cols = 69;

static char *buf;
static size_t buf_len;
static size_t buf_cap;
static size_t cursor;
static size_t *line_starts;
static int line_count = 1;
static int line_cap;
static int top_line;
static int left_col;
static int goal_col = -1;
static int modified;
static int confirm_quit;
static int pending_action;
static char current_path[APP_PATH_MAX] = "";
static int has_path;
static char textbox_text[128] = "";
static char textbox_shown[128] = "";
static char status_text[160] = "Untitled";
static int drag_candidate_x = -1;
static int drag_candidate_y = -1;
static char title_text[160] = "";
static char load_error[64] = "";

static void copy_str(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (cap == 0) return;
    while (src && src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static const char *base_name(const char *path) {
    const char *slash = NULL;
    for (const char *p = path; *p; p++) {
        if (*p == '/') slash = p;
    }
    return slash ? slash + 1 : path;
}

static int utf8_len_at(const char *s, size_t avail) {
    unsigned char c;
    int len;
    if (avail == 0) return 0;
    c = (unsigned char)s[0];
    if (c < 0x80) return 1;
    if ((c & 0xe0) == 0xc0) len = 2;
    else if ((c & 0xf0) == 0xe0) len = 3;
    else if ((c & 0xf8) == 0xf0) len = 4;
    else return 1;
    if ((size_t)len > avail) return 1;
    for (int i = 1; i < len; i++) {
        if (((unsigned char)s[i] & 0xc0) != 0x80) return 1;
    }
    return len;
}

static int encode_utf8(int cp, char *out) {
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

static int ensure_cap(size_t need) {
    size_t ncap;
    char *grown;
    if (need <= buf_cap) return 0;
    ncap = buf_cap ? buf_cap : 4096;
    while (ncap < need) ncap *= 2;
    grown = realloc(buf, ncap);
    if (!grown) return -1;
    buf = grown;
    buf_cap = ncap;
    return 0;
}

static void rebuild_lines(void) {
    int count = 1;
    for (size_t i = 0; i < buf_len; i++) {
        if (buf[i] == '\n') count++;
    }
    if (count > line_cap) {
        int ncap = line_cap ? line_cap : 256;
        size_t *grown;
        while (ncap < count) ncap *= 2;
        grown = realloc(line_starts, (size_t)ncap * sizeof(*line_starts));
        if (!grown) return;
        line_starts = grown;
        line_cap = ncap;
    }
    line_count = count;
    line_starts[0] = 0;
    count = 1;
    for (size_t i = 0; i < buf_len; i++) {
        if (buf[i] == '\n') line_starts[count++] = i + 1;
    }
}

static size_t line_end(int idx) {
    if (idx + 1 < line_count) return line_starts[idx + 1] - 1;
    return buf_len;
}

static int cursor_line(void) {
    int lo = 0;
    int hi = line_count - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (line_starts[mid] <= cursor) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

static int display_col_of(size_t offset) {
    int idx = cursor_line();
    size_t i = line_starts[idx];
    int col = 0;
    while (i < offset && i < buf_len) {
        if (buf[i] == '\t') {
            col += 4 - (col % 4);
            i++;
        } else {
            i += (size_t)utf8_len_at(buf + i, buf_len - i);
            col++;
        }
    }
    return col;
}

static int char_col_of(size_t offset) {
    int idx = cursor_line();
    size_t i = line_starts[idx];
    int col = 0;
    while (i < offset && i < buf_len) {
        i += (size_t)utf8_len_at(buf + i, buf_len - i);
        col++;
    }
    return col;
}

static size_t offset_at_display_col(int idx, int target) {
    size_t i = line_starts[idx];
    size_t end = line_end(idx);
    int col = 0;
    while (i < end) {
        int width;
        int step;
        if (buf[i] == '\t') {
            width = 4 - (col % 4);
            step = 1;
        } else {
            width = 1;
            step = utf8_len_at(buf + i, end - i);
        }
        if (col + width > target) break;
        col += width;
        i += (size_t)step;
    }
    return i;
}

static void mark_modified(void) {
    modified = 1;
    confirm_quit = 0;
    pending_action = PENDING_NONE;
}

static int insert_bytes(const char *data, size_t len) {
    if (ensure_cap(buf_len + len + 1) < 0) return -1;
    memmove(buf + cursor + len, buf + cursor, buf_len - cursor);
    memcpy(buf + cursor, data, len);
    buf_len += len;
    cursor += len;
    buf[buf_len] = 0;
    rebuild_lines();
    mark_modified();
    goal_col = -1;
    return 0;
}

static void delete_range(size_t from, size_t to) {
    if (from >= to) return;
    memmove(buf + from, buf + to, buf_len - to);
    buf_len -= to - from;
    cursor = from;
    buf[buf_len] = 0;
    rebuild_lines();
    mark_modified();
    goal_col = -1;
}

static size_t prev_offset(size_t offset) {
    size_t i;
    if (offset == 0) return 0;
    i = offset - 1;
    while (i > 0 && ((unsigned char)buf[i] & 0xc0) == 0x80) i--;
    return i;
}

static void update_title(void) {
    char title[160];
    snprintf(title, sizeof(title), "Notes - %.100s%s",
             has_path ? base_name(current_path) : "Untitled",
             modified ? " *" : "");
    if (strcmp(title, title_text) != 0) {
        copy_str(title_text, sizeof(title_text), title);
        gui_set_title(gui, win, title);
    }
}

static void draw_status(void) {
    char info[96];
    int info_w;
    int msg_max;
    char msg[160];
    gui_fill_rect(gui, win, 0, win_h - 52, win_w, 24, COL_BG);
    snprintf(info, sizeof(info), "Ln %d, Col %d  %d lines  %s",
             cursor_line() + 1, char_col_of(cursor) + 1, line_count,
             modified ? "Modified" : "Saved");
    info_w = (int)strlen(info) * 8;
    msg_max = (win_w - 28 - info_w) / 8;
    if (msg_max < 8) msg_max = 8;
    if ((int)strlen(status_text) <= msg_max) {
        copy_str(msg, sizeof(msg), status_text);
    } else {
        size_t keep = (size_t)(msg_max - 3);
        memcpy(msg, status_text, keep);
        while (keep > 0 && (msg[keep - 1] & 0xc0) == 0x80) keep--;
        if (keep > 0 && (msg[keep - 1] & 0xe0) == 0xc0) keep--;
        memcpy(msg + keep, "...", 4);
    }
    gui_text(gui, win, 14, win_h - 48, 1, COL_INK, msg);
    gui_text(gui, win, win_w - 14 - info_w, win_h - 48, 1, COL_MUTED, info);
}

static void set_status(const char *text) {
    copy_str(status_text, sizeof(status_text), text);
    draw_status();
}

static int text_x(void) {
    return panel_x + gutter_w + 6;
}

static int has_scrollbar(void) {
    return line_count > visible_lines;
}

static void draw_row(int idx) {
    int slot = idx - top_line;
    int y;
    int row_w;
    int is_current;
    if (slot < 0 || slot >= visible_lines) return;
    y = panel_y + 4 + slot * LINE_H;
    row_w = panel_w - 4 - (has_scrollbar() ? 12 : 0);
    is_current = idx == cursor_line() && idx < line_count;
    gui_fill_rect(gui, win, panel_x + 2, y - 1, row_w, LINE_H,
                  is_current ? COL_CURRENT : COL_PANEL);
    gui_fill_rect(gui, win, panel_x + 2, y - 1, gutter_w - 2, LINE_H,
                  is_current ? GUI_RGB(214, 228, 252) : COL_GUTTER);
    gui_line(gui, win, panel_x + gutter_w, y - 1, panel_x + gutter_w,
             y + LINE_H - 2, COL_BORDER);
    if (idx >= line_count) return;
    {
        char num[16];
        int num_w;
        snprintf(num, sizeof(num), "%d", idx + 1);
        num_w = (int)strlen(num) * 8;
        gui_text(gui, win, panel_x + gutter_w - 6 - num_w, y, 1,
                 is_current ? COL_ACCENT : COL_MUTED, num);
    }
    {
        char out[512];
        size_t out_len = 0;
        size_t i = line_starts[idx];
        size_t end = line_end(idx);
        int col = 0;
        int limit = left_col + visible_cols;
        while (i < end && col < limit) {
            if (buf[i] == '\t') {
                int width = 4 - (col % 4);
                for (int k = 0; k < width; k++) {
                    if (col + k >= left_col && col + k < limit &&
                        out_len + 1 < sizeof(out))
                        out[out_len++] = ' ';
                }
                col += width;
                i++;
            } else {
                int step = utf8_len_at(buf + i, end - i);
                unsigned char c = (unsigned char)buf[i];
                if (col >= left_col) {
                    if (c < 32 || c == 127) {
                        if (out_len + 1 < sizeof(out)) out[out_len++] = '?';
                    } else if (out_len + (size_t)step < sizeof(out)) {
                        memcpy(out + out_len, buf + i, (size_t)step);
                        out_len += (size_t)step;
                    }
                }
                col++;
                i += (size_t)step;
            }
        }
        out[out_len] = 0;
        {
            size_t pos = 0;
            int x = text_x();
            while (pos < out_len) {
                char chunk[128];
                size_t chunk_len = 0;
                int chunk_chars = 0;
                while (pos + chunk_len < out_len) {
                    int step = utf8_len_at(out + pos + chunk_len,
                                           out_len - pos - chunk_len);
                    if (chunk_len + (size_t)step > 120) break;
                    chunk_len += (size_t)step;
                    chunk_chars++;
                }
                if (chunk_len == 0) break;
                memcpy(chunk, out + pos, chunk_len);
                chunk[chunk_len] = 0;
                gui_text(gui, win, x, y, 1, COL_INK, chunk);
                x += chunk_chars * 8;
                pos += chunk_len;
            }
        }
    }
    if (is_current) {
        int dcol = display_col_of(cursor);
        if (dcol >= left_col && dcol < left_col + visible_cols) {
            int cx = text_x() + (dcol - left_col) * 8;
            gui_fill_rect(gui, win, cx, y, 2, 16, COL_ACCENT);
            gui_fill_rect(gui, win, cx, y + 16, 8, 2, COL_ACCENT);
        }
    }
}

static void draw_editor(void) {
    gui_round_rect(gui, win, panel_x, panel_y, panel_w, panel_h, 8,
                   COL_PANEL, COL_BORDER);
    for (int slot = 0; slot < visible_lines; slot++)
        draw_row(top_line + slot);
    if (has_scrollbar()) {
        int track_x = panel_x + panel_w - 12;
        int track_y = panel_y + 6;
        int track_h = panel_h - 12;
        int thumb_h = track_h * visible_lines / line_count;
        int max_top = line_count - visible_lines;
        int thumb_y;
        if (thumb_h < 24) thumb_h = 24;
        thumb_y = track_y + (track_h - thumb_h) * top_line / max_top;
        gui_round_rect(gui, win, track_x, track_y, 6, track_h, 3,
                       GUI_RGB(226, 232, 242), GUI_TRANSPARENT);
        gui_round_rect(gui, win, track_x, thumb_y, 6, thumb_h, 3,
                       GUI_RGB(150, 166, 190), GUI_TRANSPARENT);
    }
}

static void draw_hint(void) {
    gui_text(gui, win, 14, win_h - 24, 1, COL_MUTED,
"Ctrl+S save   Ctrl+C/V copy/paste line   Drag line to another app   "
             "Esc quit");
}

static void draw_all(void) {
    gui_clear(gui, win, COL_BG);
    draw_editor();
    draw_status();
    draw_hint();
}

static void sync_textbox(void) {
    copy_str(textbox_text, sizeof(textbox_text),
             has_path ? current_path : "");
    copy_str(textbox_shown, sizeof(textbox_shown), textbox_text);
    gui_textbox(gui, win, WIDGET_PATH, 244, 10, win_w - 256, 32,
                textbox_text);
}

static void create_widgets(void) {
    gui_button(gui, win, WIDGET_NEW, 12, 10, 64, 32, "New");
    gui_button(gui, win, WIDGET_OPEN, 84, 10, 72, 32, "Open");
    gui_button(gui, win, WIDGET_SAVE, 164, 10, 72, 32, "Save");
    sync_textbox();
}

static void drop_widget_focus(int id) {
    gui_widget_remove(gui, win, id);
    if (id == WIDGET_NEW) gui_button(gui, win, id, 12, 10, 64, 32, "New");
    if (id == WIDGET_OPEN) gui_button(gui, win, id, 84, 10, 72, 32, "Open");
    if (id == WIDGET_SAVE) gui_button(gui, win, id, 164, 10, 72, 32, "Save");
    if (id == WIDGET_PATH) sync_textbox();
}

static int create_window(void) {
    char title[160];
    snprintf(title, sizeof(title), "Notes - %.100s%s",
             has_path ? base_name(current_path) : "Untitled",
             modified ? " *" : "");
    win = gui_create_window(gui, title, WIN_W, WIN_H, "notes");
    if (win < 0) return -1;
    copy_str(title_text, sizeof(title_text), title);
    gui_window_size(gui, win, &win_w, &win_h);
    panel_w = win_w - 24;
    panel_h = win_h - 108;
    visible_lines = (panel_h - 8) / LINE_H;
    if (visible_lines < 1) visible_lines = 1;
    visible_cols = (panel_w - gutter_w - 24) / 8;
    if (visible_cols < 8) visible_cols = 8;
    create_widgets();
    draw_all();
    return 0;
}

static void follow_cursor(void) {
    int line = cursor_line();
    int dcol = display_col_of(cursor);
    if (line < top_line) top_line = line;
    if (line >= top_line + visible_lines)
        top_line = line - visible_lines + 1;
    if (top_line < 0) top_line = 0;
    if (dcol < left_col) left_col = dcol;
    if (dcol >= left_col + visible_cols)
        left_col = dcol - visible_cols + 1;
    if (left_col < 0) left_col = 0;
}

struct view_state {
    int cursor_line;
    int top;
    int left;
    int lines;
    int scrollbar;
};

static struct view_state capture_view(void) {
    struct view_state v;
    v.cursor_line = cursor_line();
    v.top = top_line;
    v.left = left_col;
    v.lines = line_count;
    v.scrollbar = has_scrollbar();
    return v;
}

static void refresh(struct view_state before, int follow) {
    int now_line;
    if (follow) follow_cursor();
    now_line = cursor_line();
    if (top_line != before.top || left_col != before.left ||
        has_scrollbar() != before.scrollbar ||
        (line_count != before.lines && has_scrollbar())) {
        draw_editor();
    } else if (line_count != before.lines) {
        int from = before.cursor_line < now_line ? before.cursor_line
                                                 : now_line;
        for (int idx = from; idx < top_line + visible_lines; idx++)
            draw_row(idx);
    } else {
        draw_row(before.cursor_line);
        if (now_line != before.cursor_line) draw_row(now_line);
    }
    update_title();
    draw_status();
}

static int load_file(const char *path) {
    FILE *f = fopen(path, "rb");
    char *data = NULL;
    size_t len = 0;
    size_t cap = 0;
    load_error[0] = 0;
    if (!f) return -1;
    for (;;) {
        size_t got;
        if (len + 8192 + 1 > cap) {
            size_t ncap = cap ? cap * 2 : 16384;
            char *grown = realloc(data, ncap);
            if (!grown) {
                free(data);
                fclose(f);
                errno = ENOMEM;
                return -1;
            }
            data = grown;
            cap = ncap;
        }
        got = fread(data + len, 1, 8192, f);
        len += got;
        if (len > MAX_FILE_BYTES) {
            free(data);
            fclose(f);
            copy_str(load_error, sizeof(load_error),
                     "file is larger than 4 MB");
            errno = EINVAL;
            return -1;
        }
        if (got < 8192) break;
    }
    if (ferror(f)) {
        int saved = errno;
        free(data);
        fclose(f);
        errno = saved ? saved : EIO;
        return -1;
    }
    fclose(f);
    {
        size_t r = 0;
        size_t w = 0;
        while (r < len) {
            if (data[r] == '\r') {
                data[w++] = '\n';
                r++;
                if (r < len && data[r] == '\n') r++;
            } else {
                data[w++] = data[r++];
            }
        }
        len = w;
    }
    free(buf);
    buf = data;
    buf_len = len;
    buf_cap = cap;
    if (ensure_cap(buf_len + 1) < 0) return -1;
    buf[buf_len] = 0;
    cursor = 0;
    top_line = 0;
    left_col = 0;
    goal_col = -1;
    modified = 0;
    confirm_quit = 0;
    pending_action = PENDING_NONE;
    copy_str(current_path, sizeof(current_path), path);
    has_path = 1;
    rebuild_lines();
    return 0;
}

static const char *textbox_target(void) {
    if (textbox_text[0] == 0) return NULL;
    if (has_path && strcmp(textbox_text, textbox_shown) == 0)
        return current_path;
    return textbox_text;
}

static int do_open(void) {
    const char *target = textbox_target();
    char path[APP_PATH_MAX];
    char line[160];
    if (!target) {
        set_status("Type a file path in the box, then Open.");
        return 0;
    }
    copy_str(path, sizeof(path), target);
    if (modified && pending_action != PENDING_OPEN) {
        pending_action = PENDING_OPEN;
        set_status("Unsaved changes - Open again to discard them.");
        return 0;
    }
    pending_action = PENDING_NONE;
    if (load_file(path) < 0) {
        snprintf(line, sizeof(line), "Cannot open %.70s: %s", path,
                 load_error[0] ? load_error : strerror(errno));
        set_status(line);
        return 0;
    }
    sync_textbox();
    draw_editor();
    update_title();
    snprintf(line, sizeof(line), "Opened %.100s", base_name(current_path));
    set_status(line);
    return 1;
}

static void do_new(void) {
    if (modified && pending_action != PENDING_NEW) {
        pending_action = PENDING_NEW;
        set_status("Unsaved changes - New again to discard them.");
        return;
    }
    pending_action = PENDING_NONE;
    buf_len = 0;
    if (buf) buf[0] = 0;
    cursor = 0;
    top_line = 0;
    left_col = 0;
    goal_col = -1;
    modified = 0;
    confirm_quit = 0;
    current_path[0] = 0;
    has_path = 0;
    rebuild_lines();
    sync_textbox();
    draw_editor();
    update_title();
    set_status("Untitled");
}

static void do_save(int prefer_current) {
    const char *target = NULL;
    char path[APP_PATH_MAX];
    char line[160];
    FILE *f;
    if (prefer_current && has_path) target = current_path;
    if (!target) target = textbox_target();
    if (!target && has_path) target = current_path;
    if (!target) {
        set_status("Type a file path in the box, then Save.");
        return;
    }
    copy_str(path, sizeof(path), target);
    f = fopen(path, "wb");
    if (!f) {
        snprintf(line, sizeof(line), "Cannot save %.70s: %s", path,
                 strerror(errno));
        set_status(line);
        return;
    }
    if (buf_len > 0 && fwrite(buf, 1, buf_len, f) != buf_len) {
        snprintf(line, sizeof(line), "Cannot save %.70s: %s", path,
                 strerror(errno));
        fclose(f);
        set_status(line);
        return;
    }
    if (fclose(f) != 0) {
        snprintf(line, sizeof(line), "Cannot save %.70s: %s", path,
                 strerror(errno));
        set_status(line);
        return;
    }
    copy_str(current_path, sizeof(current_path), path);
    has_path = 1;
    modified = 0;
    confirm_quit = 0;
    pending_action = PENDING_NONE;
    if (strcmp(textbox_text, textbox_shown) != 0 ||
        strcmp(textbox_shown, current_path) != 0)
        sync_textbox();
    update_title();
    snprintf(line, sizeof(line), "Saved %.90s (%lu bytes)",
             base_name(current_path), (unsigned long)buf_len);
    set_status(line);
    gui_notify(gui, "Notes saved", line, GUI_NOTIFY_LOW);
}

static int try_quit(void) {
    if (!modified || confirm_quit) return 1;
    confirm_quit = 1;
    set_status("Unsaved changes - press Esc again to quit.");
    return 0;
}

static void move_vertical(int delta) {
    int line = cursor_line();
    int target_line = line + delta;
    if (goal_col < 0) goal_col = display_col_of(cursor);
    if (target_line < 0) target_line = 0;
    if (target_line >= line_count) target_line = line_count - 1;
    cursor = offset_at_display_col(target_line, goal_col);
}

static char *current_line_text(void) {
    int line = cursor_line();
    size_t start = line_starts[line];
    size_t end = line_end(line);
    char *text = malloc(end - start + 1);
    if (!text) return NULL;
    memcpy(text, buf + start, end - start);
    text[end - start] = 0;
    return text;
}

static void copy_current_line(int cut) {
    char *text = current_line_text();
    if (!text) {
        set_status("Out of memory.");
        return;
    }
    if (gui_clipboard_set_text(gui, text) != 0) {
        char line[160];
        snprintf(line, sizeof(line), "Copy failed: %s", strerror(errno));
        set_status(line);
    } else {
        set_status(cut ? "Line cut to clipboard." : "Line copied to clipboard.");
        if (cut) {
            int line = cursor_line();
            size_t start = line_starts[line];
            size_t end = line_end(line);
            if (end < buf_len && buf[end] == '\n') end++;
            delete_range(start, end);
        }
    }
    free(text);
}

static void paste_clipboard(void) {
    char *text = gui_clipboard_get_text(gui);
    if (!text) {
        char line[160];
        snprintf(line, sizeof(line), "Paste failed: %s", strerror(errno));
        set_status(line);
        return;
    }
    if (insert_bytes(text, strlen(text)) < 0) set_status("Out of memory.");
    else set_status("Pasted text from clipboard.");
    free(text);
}

static int handle_key(struct gui_event *event) {
    struct view_state before = capture_view();
    int key = event->key;
    if (key == GUI_KEY_ESCAPE || key == 17) {
        int quit = try_quit();
        gui_present(gui, win);
        return quit;
    }
    if (key == 19) {
        do_save(1);
        gui_present(gui, win);
        return 0;
    }
    if (key == 14) {
        do_new();
        gui_present(gui, win);
        return 0;
    }
    if (key == 3 || key == 24 || key == 22) {
        if (key == 22) paste_clipboard();
        else copy_current_line(key == 24);
        refresh(before, 1);
        gui_present(gui, win);
        return 0;
    }
    if (event->kind == 1 && key >= 32 && key != 127) {
        char enc[4];
        int len = encode_utf8(key, enc);
        if (insert_bytes(enc, (size_t)len) < 0)
            set_status("Out of memory.");
    } else if (key == GUI_KEY_ENTER) {
        if (insert_bytes("\n", 1) < 0) set_status("Out of memory.");
    } else if (key == GUI_KEY_BACKSPACE) {
        if (cursor > 0) delete_range(prev_offset(cursor), cursor);
    } else if (key == GUI_KEY_DELETE) {
        if (cursor < buf_len)
            delete_range(cursor,
                         cursor + (size_t)utf8_len_at(buf + cursor,
                                                       buf_len - cursor));
    } else if (key == GUI_KEY_LEFT) {
        if (cursor > 0) cursor = prev_offset(cursor);
        goal_col = -1;
    } else if (key == GUI_KEY_RIGHT) {
        if (cursor < buf_len)
            cursor += (size_t)utf8_len_at(buf + cursor, buf_len - cursor);
        goal_col = -1;
    } else if (key == GUI_KEY_UP) {
        move_vertical(-1);
    } else if (key == GUI_KEY_DOWN) {
        move_vertical(1);
    } else if (key == GUI_KEY_HOME) {
        cursor = line_starts[cursor_line()];
        goal_col = -1;
    } else if (key == GUI_KEY_END) {
        cursor = line_end(cursor_line());
        goal_col = -1;
    } else if (key == GUI_KEY_PAGE_UP) {
        move_vertical(-visible_lines);
    } else if (key == GUI_KEY_PAGE_DOWN) {
        move_vertical(visible_lines);
    } else {
        return 0;
    }
    refresh(before, 1);
    gui_present(gui, win);
    return 0;
}

static void handle_mouse(struct gui_event *event) {
    struct view_state before;
    if (event->wheel != 0) {
        int max_top = line_count - visible_lines;
        int old = top_line;
        if (max_top < 0) max_top = 0;
        top_line -= event->wheel * 3;
        if (top_line > max_top) top_line = max_top;
        if (top_line < 0) top_line = 0;
        if (top_line != old) {
            draw_editor();
            gui_present(gui, win);
        }
        return;
    }
    if (event->kind == GUI_MOUSE_MOVE && drag_candidate_x >= 0 &&
        (event->buttons & GUI_MOUSE_LEFT)) {
        int dx = event->x - drag_candidate_x;
        int dy = event->y - drag_candidate_y;
        if (dx * dx + dy * dy > 64) {
            char *text = current_line_text();
            if (text && text[0])
                gui_drag_start_text(gui, win, text, GUI_DRAG_COPY);
            free(text);
            drag_candidate_x = -1;
            drag_candidate_y = -1;
        }
        return;
    }
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (!(event->buttons & GUI_MOUSE_LEFT)) return;
    drag_candidate_x = event->x;
    drag_candidate_y = event->y;
    if (event->x < panel_x || event->x >= panel_x + panel_w) return;
    if (event->y < panel_y + 2 ||
        event->y >= panel_y + 2 + visible_lines * LINE_H)
        return;
    before = capture_view();
    {
        int slot = (event->y - panel_y - 2) / LINE_H;
        int idx = top_line + slot;
        int dcol;
        if (idx >= line_count) idx = line_count - 1;
        if (idx < 0) idx = 0;
        dcol = left_col + (event->x - text_x() + 4) / 8;
        if (event->x < text_x()) dcol = 0;
        if (dcol < 0) dcol = 0;
        cursor = offset_at_display_col(idx, dcol);
        goal_col = -1;
    }
    refresh(before, 0);
    gui_present(gui, win);
}

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "usage: notes [file]\n");
        return 1;
    }
    if (ensure_cap(4096) < 0) {
        fprintf(stderr, "notes: out of memory\n");
        return 1;
    }
    buf[0] = 0;
    rebuild_lines();
    if (argc > 1) {
        copy_str(current_path, sizeof(current_path), argv[1]);
        has_path = 1;
    }
    gui = gui_connect("notes");
    if (!gui) {
        fprintf(stderr, "notes: start the window manager first (ui)\n");
        return 1;
    }
    if (create_window() < 0) {
        fprintf(stderr, "notes: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    if (argc > 1) {
        char path[APP_PATH_MAX];
        char line[160];
        copy_str(path, sizeof(path), argv[1]);
        if (load_file(path) == 0) {
            sync_textbox();
            draw_editor();
            update_title();
            snprintf(line, sizeof(line), "Opened %.100s",
                     base_name(current_path));
            set_status(line);
        } else if (errno == ENOENT) {
            copy_str(current_path, sizeof(current_path), path);
            has_path = 1;
            sync_textbox();
            update_title();
            snprintf(line, sizeof(line),
                     "New file %.90s - not saved yet", base_name(path));
            set_status(line);
        } else {
            snprintf(line, sizeof(line), "Cannot open %.70s: %s", path,
                     load_error[0] ? load_error : strerror(errno));
            current_path[0] = 0;
            has_path = 0;
            sync_textbox();
            update_title();
            set_status(line);
        }
    }
    gui_present(gui, win);
    for (;;) {
        struct gui_event event;
        int result = gui_wait_event(gui, &event);
        if (result < 0) break;
        if (event.window != win && event.type != GUI_EV_DISCONNECTED)
            continue;
        if (event.type == GUI_EV_CLOSE) {
            if (!modified || confirm_quit) break;
            confirm_quit = 1;
            gui_destroy_window(gui, win);
            if (create_window() < 0) {
                fprintf(stderr, "notes: cannot recreate window: %s\n",
                        strerror(errno));
                gui_disconnect(gui);
                return 1;
            }
            set_status("Unsaved changes - Esc again to quit, or Save.");
            gui_present(gui, win);
        } else if (event.type == GUI_EV_BUTTON) {
            if (event.widget == WIDGET_NEW) do_new();
            else if (event.widget == WIDGET_OPEN) do_open();
            else if (event.widget == WIDGET_SAVE) do_save(0);
            drop_widget_focus(event.widget);
            gui_present(gui, win);
        } else if (event.type == GUI_EV_TEXT &&
                   event.widget == WIDGET_PATH) {
            copy_str(textbox_text, sizeof(textbox_text), event.text);
        } else if (event.type == GUI_EV_TEXT_ENTER &&
                   event.widget == WIDGET_PATH) {
            copy_str(textbox_text, sizeof(textbox_text), event.text);
            if (do_open()) drop_widget_focus(WIDGET_PATH);
            gui_present(gui, win);
        } else if (event.type == GUI_EV_DROP) {
            if (event.drop_data && event.drop_format == GUI_CLIPBOARD_TEXT) {
                if (insert_bytes(event.drop_data, strlen(event.drop_data)) < 0)
                    set_status("Out of memory.");
                else
                    set_status("Dropped text inserted.");
                draw_editor();
            } else if (event.drop_data && event.drop_format == GUI_CLIPBOARD_FILES) {
                char path[APP_PATH_MAX];
                copy_str(path, sizeof(path), event.drop_data);
                char *split = strchr(path, '\n');
                if (split) *split = 0;
                if (!modified && load_file(path) == 0) {
                    sync_textbox();
                    draw_editor();
                    update_title();
                    set_status("Opened dropped file.");
                } else if (insert_bytes(event.drop_data,
                                        strlen(event.drop_data)) < 0) {
                    set_status("Out of memory.");
                } else {
                    set_status("Dropped file path inserted.");
                    draw_editor();
                }
            }
            gui_present(gui, win);
        } else if (event.type == GUI_EV_DRAG_DONE) {
            set_status(event.kind ? "Drag accepted by target app." :
                                    "Drag cancelled.");
            gui_present(gui, win);
        } else if (event.type == GUI_EV_MOUSE) {
            if (event.kind == GUI_MOUSE_MOVE && event.wheel == 0 &&
                !(event.buttons & GUI_MOUSE_LEFT)) continue;
            handle_mouse(&event);
        } else if (event.type == GUI_EV_KEY) {
            if (handle_key(&event)) break;
        }
    }
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    free(line_starts);
    free(buf);
    return 0;
}
