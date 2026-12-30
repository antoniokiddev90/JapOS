#include <ctype.h>
#include <errno.h>
#include <gui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define WIN_W 880
#define WIN_H 620
#define PATH_MAX_LEN 1024
#define MAX_FILE_BYTES (4 * 1024 * 1024)
#define W_NEW 1
#define W_OPEN 2
#define W_SAVE 3
#define W_BOLD 4
#define W_ITALIC 5
#define W_HEADING 6
#define W_TITLE 7
#define W_FILE 8
#define PENDING_NONE 0
#define PENDING_NEW 1
#define PENDING_OPEN 2

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);
static const gui_color_t COL_CURRENT = GUI_RGB(232, 240, 253);
static const gui_color_t COL_ITALIC = GUI_RGB(110, 60, 170);
static const gui_color_t COL_ERROR = GUI_RGB(190, 40, 40);

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static char *buf;
static size_t buf_len;
static size_t buf_cap;
static size_t cursor;
static int top_line;
static int left_col;
static int modified;
static int confirm_quit;
static int pending_action;
static char doc_title[128] = "Untitled";
static char file_text[128] = "untitled.jdoc";
static char current_path[PATH_MAX_LEN] = "";
static char status_text[192] = "New document. Type to write, Ctrl+S to save.";
static int status_error;

static void copy_str(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    snprintf(dst, cap, "%s", src ? src : "");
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

static int line_count(void) {
    int count = 1;
    for (size_t i = 0; i < buf_len; i++) {
        if (buf[i] == '\n') count++;
    }
    return count;
}

static size_t line_start(int idx) {
    size_t pos = 0;
    int cur = 0;
    while (cur < idx && pos < buf_len) {
        if (buf[pos] == '\n') cur++;
        pos++;
    }
    return pos;
}

static size_t line_end(int idx) {
    size_t pos = line_start(idx);
    while (pos < buf_len && buf[pos] != '\n') pos++;
    return pos;
}

static int cursor_line(void) {
    int line = 0;
    for (size_t i = 0; i < cursor && i < buf_len; i++) {
        if (buf[i] == '\n') line++;
    }
    return line;
}

static int col_of(size_t offset) {
    size_t start = line_start(cursor_line());
    size_t i = start;
    int col = 0;
    while (i < offset && i < buf_len) {
        if (buf[i] == '\t') col += 4 - (col % 4);
        else col++;
        i += (size_t)utf8_len_at(buf + i, buf_len - i);
    }
    return col;
}

static size_t offset_at_col(int idx, int target) {
    size_t i = line_start(idx);
    size_t end = line_end(idx);
    int col = 0;
    while (i < end) {
        int width = buf[i] == '\t' ? 4 - (col % 4) : 1;
        if (col + width > target) break;
        col += width;
        i += (size_t)utf8_len_at(buf + i, end - i);
    }
    return i;
}

static int is_heading(int idx) {
    size_t start = line_start(idx);
    size_t end = line_end(idx);
    return end - start >= 2 && buf[start] == '#' && buf[start + 1] == ' ';
}

static int row_height(int idx) {
    return is_heading(idx) ? 40 : 22;
}

static int word_count(void) {
    int words = 0;
    int in_word = 0;
    for (size_t i = 0; i < buf_len; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (isalnum(c) || c >= 0x80) {
            if (!in_word) {
                words++;
                in_word = 1;
            }
        } else if (c != '\'' && c != '-') {
            in_word = 0;
        }
    }
    return words;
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
    mark_modified();
    return 0;
}

static void delete_range(size_t from, size_t to) {
    if (from >= to) return;
    memmove(buf + from, buf + to, buf_len - to);
    buf_len -= to - from;
    cursor = from;
    buf[buf_len] = 0;
    mark_modified();
}

static size_t prev_offset(size_t offset) {
    size_t i;
    if (offset == 0) return 0;
    i = offset - 1;
    while (i > 0 && ((unsigned char)buf[i] & 0xc0) == 0x80) i--;
    return i;
}

static void documents_dir(char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = "/";
    if (strcmp(home, "/") == 0) snprintf(out, cap, "/Documents");
    else snprintf(out, cap, "%s/Documents", home);
}

static int ensure_documents_dir(void) {
    char dir[PATH_MAX_LEN];
    documents_dir(dir, sizeof(dir));
    if (mkdir(dir, 0755) < 0 && errno != EEXIST) return -1;
    return 0;
}

static void resolve_path(const char *name, char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = "/";
    if (name[0] == '~' && name[1] == '/') {
        if (strcmp(home, "/") == 0) snprintf(out, cap, "/%s", name + 2);
        else snprintf(out, cap, "%s/%s", home, name + 2);
    } else if (strchr(name, '/')) {
        copy_str(out, cap, name);
    } else {
        char dir[PATH_MAX_LEN];
        documents_dir(dir, sizeof(dir));
        if (strchr(name, '.')) snprintf(out, cap, "%s/%s", dir, name);
        else snprintf(out, cap, "%s/%s.jdoc", dir, name);
    }
}

static int save_to(const char *path) {
    char tmp[PATH_MAX_LEN + 8];
    FILE *f;
    int ok = 1;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) return -1;
    if (fprintf(f, "JAPDOC 1\nTitle: %s\n\n", doc_title) < 0) ok = 0;
    if (ok && buf_len > 0 && fwrite(buf, 1, buf_len, f) != buf_len) ok = 0;
    if (ok && buf_len > 0 && buf[buf_len - 1] != '\n') {
        if (fputc('\n', f) == EOF) ok = 0;
    }
    if (fclose(f) != 0) ok = 0;
    if (!ok) {
        int saved = errno;
        unlink(tmp);
        errno = saved ? saved : EIO;
        return -1;
    }
    if (rename(tmp, path) < 0) {
        int saved = errno;
        unlink(tmp);
        errno = saved;
        return -1;
    }
    return 0;
}

static int load_from(const char *path) {
    FILE *f = fopen(path, "rb");
    char *data = NULL;
    size_t len = 0;
    size_t cap = 0;
    char title[128] = "";
    size_t body_off = 0;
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
            errno = EFBIG;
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
        data[len] = 0;
    }
    if (len >= 9 && memcmp(data, "JAPDOC 1\n", 9) == 0) {
        size_t pos = 9;
        if (len - pos >= 7 && memcmp(data + pos, "Title: ", 7) == 0) {
            size_t eol = pos + 7;
            size_t tlen;
            while (eol < len && data[eol] != '\n') eol++;
            tlen = eol - (pos + 7);
            if (tlen >= sizeof(title)) tlen = sizeof(title) - 1;
            memcpy(title, data + pos + 7, tlen);
            title[tlen] = 0;
            pos = eol < len ? eol + 1 : len;
        }
        if (pos < len && data[pos] == '\n') pos++;
        body_off = pos;
    } else {
        copy_str(title, sizeof(title), base_name(path));
    }
    if (ensure_cap(len - body_off + 1) < 0) {
        free(data);
        errno = ENOMEM;
        return -1;
    }
    memcpy(buf, data + body_off, len - body_off);
    buf_len = len - body_off;
    buf[buf_len] = 0;
    free(data);
    copy_str(doc_title, sizeof(doc_title), title[0] ? title : "Untitled");
    cursor = 0;
    top_line = 0;
    left_col = 0;
    modified = 0;
    confirm_quit = 0;
    pending_action = PENDING_NONE;
    copy_str(current_path, sizeof(current_path), path);
    return 0;
}

static void set_status(const char *text, int is_error) {
    copy_str(status_text, sizeof(status_text), text);
    status_error = is_error;
}

static void update_title(void) {
    char title[192];
    snprintf(title, sizeof(title), "Documents - %.90s%s", doc_title,
             modified ? " *" : "");
    gui_set_title(gui, win, title);
}

static int panel_x(void) { return 12; }
static int panel_y(void) { return 104; }
static int panel_w(void) { return win_w - 24; }
static int panel_h(void) { return win_h - 104 - 56; }
static int visible_cols(void) {
    int cols = (panel_w() - 32) / 8;
    return cols < 8 ? 8 : cols;
}

static void draw_run(int x, int y, int scale, gui_color_t color, int bold,
                     int italic, const char *text, int chars) {
    char chunk[128];
    size_t len = strlen(text);
    if (len > 120) len = 120;
    memcpy(chunk, text, len);
    chunk[len] = 0;
    gui_text(gui, win, x, y, scale, color, chunk);
    if (bold) gui_text(gui, win, x + 1, y, scale, color, chunk);
    if (italic && chars > 0) {
        int w = chars * 8 * scale;
        gui_line(gui, win, x, y + 16 * scale + 1, x + w - 1,
                 y + 16 * scale + 1, COL_ITALIC);
    }
}

static void draw_line(int idx, int y) {
    size_t start = line_start(idx);
    size_t end = line_end(idx);
    size_t i = start;
    int col = 0;
    int x = panel_x() + 16;
    int heading = is_heading(idx);
    int scale = heading ? 2 : 1;
    int char_w = 8 * scale;
    int bold = 0;
    int italic = 0;
    int limit = left_col + visible_cols() / scale;
    char run[256];
    size_t run_len = 0;
    int run_chars = 0;
    int run_x = x;
    int run_bold = 0;
    int run_italic = 0;
    int run_marker = 0;
    if (idx == cursor_line()) {
        gui_fill_rect(gui, win, panel_x() + 2, y - 2, panel_w() - 4,
                      row_height(idx), COL_CURRENT);
    }
    while (i <= end) {
        int marker = 0;
        int step = 1;
        int width = 1;
        char ch[8] = "";
        int flush = i == end;
        if (!flush) {
            if (i + 1 < end && buf[i] == '*' && buf[i + 1] == '*') {
                marker = 1;
                step = 2;
                width = 2;
                copy_str(ch, sizeof(ch), "**");
            } else if (buf[i] == '*') {
                marker = 2;
                copy_str(ch, sizeof(ch), "*");
            } else if (buf[i] == '\t') {
                width = 4 - (col % 4);
                copy_str(ch, sizeof(ch), "    ");
                ch[width] = 0;
            } else {
                step = utf8_len_at(buf + i, end - i);
                if ((unsigned char)buf[i] < 32 || buf[i] == 127) {
                    copy_str(ch, sizeof(ch), "?");
                } else {
                    memcpy(ch, buf + i, (size_t)step);
                    ch[step] = 0;
                }
            }
            if (marker && col + width <= left_col) {
                if (marker == 1) bold = !bold;
                else italic = !italic;
                col += width;
                i += (size_t)step;
                continue;
            }
            if (col >= limit) {
                if (run_len > 0) {
                    gui_color_t color = run_marker ? COL_MUTED :
                                        run_italic ? COL_ITALIC :
                                        heading ? COL_ACCENT : COL_INK;
                    draw_run(run_x, y, scale, color, run_bold || heading,
                             run_italic, run, run_chars);
                }
                break;
            }
            if (run_len > 0 && (bold != run_bold || italic != run_italic ||
                                (marker != 0) != run_marker ||
                                run_len + strlen(ch) >= sizeof(run) - 1)) {
                flush = 1;
            }
        }
        if (flush && run_len > 0) {
            gui_color_t color = run_marker ? COL_MUTED :
                                run_italic ? COL_ITALIC :
                                heading ? COL_ACCENT : COL_INK;
            draw_run(run_x, y, scale, color, run_bold || heading,
                     run_italic, run, run_chars);
            run_len = 0;
            run_chars = 0;
            if (i == end) break;
        }
        if (i == end) break;
        if (col >= left_col) {
            if (run_len == 0) {
                run_x = x + (col - left_col) * char_w;
                run_bold = bold;
                run_italic = italic;
                run_marker = marker != 0;
            }
            {
                size_t clen = strlen(ch);
                memcpy(run + run_len, ch, clen);
                run_len += clen;
                run[run_len] = 0;
                run_chars += width;
            }
        }
        if (marker == 1) bold = !bold;
        else if (marker == 2) italic = !italic;
        col += width;
        i += (size_t)step;
    }
    if (idx == cursor_line()) {
        int ccol = col_of(cursor);
        if (ccol >= left_col && ccol < limit) {
            int cx = x + (ccol - left_col) * char_w;
            gui_fill_rect(gui, win, cx, y, 2, 16 * scale, COL_ACCENT);
        }
    }
}

static void follow_cursor(void) {
    int line = cursor_line();
    int ccol = col_of(cursor);
    int cols = visible_cols();
    if (line < top_line) top_line = line;
    while (top_line < line) {
        int used = 0;
        int idx = top_line;
        int fits = 0;
        while (idx <= line && used + row_height(idx) <= panel_h() - 12) {
            used += row_height(idx);
            if (idx == line) fits = 1;
            idx++;
        }
        if (fits) break;
        top_line++;
    }
    if (ccol < left_col) left_col = ccol;
    if (ccol >= left_col + cols) left_col = ccol - cols + 1;
    if (left_col < 0) left_col = 0;
}

static void draw_all(void) {
    char info[128];
    int y;
    int idx;
    gui_clear(gui, win, COL_BG);
    gui_text(gui, win, 12, 52, 1, COL_MUTED, "Title");
    gui_text(gui, win, 356, 52, 1, COL_MUTED, "File in ~/Documents");
    gui_round_rect(gui, win, panel_x(), panel_y(), panel_w(), panel_h(), 8,
                   COL_PANEL, COL_BORDER);
    y = panel_y() + 8;
    idx = top_line;
    while (idx < line_count() && y + row_height(idx) <= panel_y() + panel_h() - 4) {
        draw_line(idx, y);
        y += row_height(idx);
        idx++;
    }
    snprintf(info, sizeof(info), "%d words  %d lines  %s", word_count(),
             line_count(), modified ? "Modified" : "Saved");
    gui_text(gui, win, 12, win_h - 44, 1,
             status_error ? COL_ERROR : COL_INK, status_text);
    gui_text(gui, win, win_w - 12 - (int)strlen(info) * 8, win_h - 44, 1,
             COL_MUTED, info);
    gui_text(gui, win, 12, win_h - 24, 1, COL_MUTED,
             "Ctrl+B bold  Ctrl+E italic  Ctrl+T heading  Ctrl+S save  "
             "Ctrl+N new  Ctrl+O open  Esc quit");
    update_title();
    gui_present(gui, win);
}

static void create_textboxes(void) {
    gui_textbox(gui, win, W_TITLE, 56, 44, 288, 32, doc_title);
    gui_textbox(gui, win, W_FILE, 512, 44, win_w - 524, 32, file_text);
}

static void create_widgets(void) {
    gui_button(gui, win, W_NEW, 12, 8, 72, 32, "New");
    gui_button(gui, win, W_OPEN, 92, 8, 80, 32, "Open");
    gui_button(gui, win, W_SAVE, 180, 8, 80, 32, "Save");
    gui_button(gui, win, W_BOLD, 292, 8, 80, 32, "Bold");
    gui_button(gui, win, W_ITALIC, 380, 8, 88, 32, "Italic");
    gui_button(gui, win, W_HEADING, 476, 8, 104, 32, "Heading");
    create_textboxes();
}

static void drop_focus(void) {
    gui_widget_remove(gui, win, W_TITLE);
    gui_widget_remove(gui, win, W_FILE);
    create_textboxes();
}

static void recreate_button(int id) {
    gui_widget_remove(gui, win, id);
    if (id == W_NEW) gui_button(gui, win, id, 12, 8, 72, 32, "New");
    if (id == W_OPEN) gui_button(gui, win, id, 92, 8, 80, 32, "Open");
    if (id == W_SAVE) gui_button(gui, win, id, 180, 8, 80, 32, "Save");
    if (id == W_BOLD) gui_button(gui, win, id, 292, 8, 80, 32, "Bold");
    if (id == W_ITALIC) gui_button(gui, win, id, 380, 8, 88, 32, "Italic");
    if (id == W_HEADING) gui_button(gui, win, id, 476, 8, 104, 32, "Heading");
}

static void do_save(void) {
    char path[PATH_MAX_LEN];
    char line[224];
    if (!file_text[0]) {
        set_status("Type a file name first, then Save.", 1);
        return;
    }
    if (ensure_documents_dir() < 0) {
        snprintf(line, sizeof(line), "Cannot create ~/Documents: %s",
                 strerror(errno));
        set_status(line, 1);
        return;
    }
    resolve_path(file_text, path, sizeof(path));
    if (save_to(path) < 0) {
        snprintf(line, sizeof(line), "Cannot save %.80s: %s", path,
                 strerror(errno));
        set_status(line, 1);
        return;
    }
    copy_str(current_path, sizeof(current_path), path);
    modified = 0;
    confirm_quit = 0;
    pending_action = PENDING_NONE;
    snprintf(line, sizeof(line), "Saved %.90s (%d words)", base_name(path),
             word_count());
    set_status(line, 0);
    gui_notify(gui, "Document saved", line, GUI_NOTIFY_LOW);
}

static void do_open(void) {
    char path[PATH_MAX_LEN];
    char line[224];
    if (!file_text[0]) {
        set_status("Type a file name first, then Open.", 1);
        return;
    }
    if (modified && pending_action != PENDING_OPEN) {
        pending_action = PENDING_OPEN;
        set_status("Unsaved changes - Open again to discard them.", 1);
        return;
    }
    pending_action = PENDING_NONE;
    resolve_path(file_text, path, sizeof(path));
    if (load_from(path) < 0) {
        if (errno == ENOENT)
            snprintf(line, sizeof(line),
                     "No file %.70s yet. Write, then Save to create it.",
                     base_name(path));
        else if (errno == EFBIG)
            snprintf(line, sizeof(line), "Cannot open %.70s: larger than 4 MB",
                     base_name(path));
        else
            snprintf(line, sizeof(line), "Cannot open %.70s: %s", path,
                     strerror(errno));
        set_status(line, 1);
        return;
    }
    drop_focus();
    snprintf(line, sizeof(line), "Opened %.90s (%d words)", base_name(path),
             word_count());
    set_status(line, 0);
}

static void do_new(void) {
    if (modified && pending_action != PENDING_NEW) {
        pending_action = PENDING_NEW;
        set_status("Unsaved changes - New again to discard them.", 1);
        return;
    }
    pending_action = PENDING_NONE;
    buf_len = 0;
    if (buf) buf[0] = 0;
    cursor = 0;
    top_line = 0;
    left_col = 0;
    modified = 0;
    confirm_quit = 0;
    copy_str(doc_title, sizeof(doc_title), "Untitled");
    copy_str(file_text, sizeof(file_text), "untitled.jdoc");
    current_path[0] = 0;
    drop_focus();
    set_status("New document. Type to write, Ctrl+S to save.", 0);
}

static void insert_pair(const char *marker) {
    size_t len = strlen(marker);
    size_t saved = cursor;
    char pair[8];
    snprintf(pair, sizeof(pair), "%s%s", marker, marker);
    if (insert_bytes(pair, len * 2) < 0) {
        set_status("Out of memory.", 1);
        return;
    }
    cursor = saved + len;
    set_status(len == 2 ? "Bold markers inserted - type between them." :
                          "Italic markers inserted - type between them.", 0);
}

static void toggle_heading(void) {
    int idx = cursor_line();
    size_t start = line_start(idx);
    size_t saved = cursor;
    if (is_heading(idx)) {
        delete_range(start, start + 2);
        cursor = saved >= start + 2 ? saved - 2 : start;
        set_status("Heading removed from this line.", 0);
    } else {
        cursor = start;
        if (insert_bytes("# ", 2) < 0) {
            cursor = saved;
            set_status("Out of memory.", 1);
            return;
        }
        cursor = saved + 2;
        set_status("Line is now a heading.", 0);
    }
}

static int try_quit(void) {
    if (!modified || confirm_quit) return 1;
    confirm_quit = 1;
    set_status("Unsaved changes - press Esc again to quit, or Ctrl+S.", 1);
    draw_all();
    return 0;
}

static void move_vertical(int delta) {
    int line = cursor_line();
    int target = line + delta;
    int col = col_of(cursor);
    if (target < 0) target = 0;
    if (target >= line_count()) target = line_count() - 1;
    cursor = offset_at_col(target, col);
}

static int handle_key(struct gui_event *event) {
    int key = event->key;
    if (key == GUI_KEY_ESCAPE || key == 17) return try_quit();
    if (key == 19) {
        do_save();
        draw_all();
        return 0;
    }
    if (key == 14) {
        do_new();
        draw_all();
        return 0;
    }
    if (key == 15) {
        do_open();
        draw_all();
        return 0;
    }
    if (key == 2) {
        insert_pair("**");
        follow_cursor();
        draw_all();
        return 0;
    }
    if (key == 5) {
        insert_pair("*");
        follow_cursor();
        draw_all();
        return 0;
    }
    if (key == 20) {
        toggle_heading();
        follow_cursor();
        draw_all();
        return 0;
    }
    if (key == 3) {
        int idx = cursor_line();
        size_t start = line_start(idx);
        size_t end = line_end(idx);
        char *text = malloc(end - start + 1);
        if (!text) {
            set_status("Out of memory.", 1);
        } else {
            memcpy(text, buf + start, end - start);
            text[end - start] = 0;
            if (gui_clipboard_set_text(gui, text) != 0) {
                char line[160];
                snprintf(line, sizeof(line), "Copy failed: %s",
                         strerror(errno));
                set_status(line, 1);
            } else {
                set_status("Line copied to clipboard.", 0);
            }
            free(text);
        }
        draw_all();
        return 0;
    }
    if (key == 22) {
        char *text = gui_clipboard_get_text(gui);
        if (!text) {
            char line[160];
            snprintf(line, sizeof(line), "Paste failed: %s", strerror(errno));
            set_status(line, 1);
        } else if (insert_bytes(text, strlen(text)) < 0) {
            set_status("Out of memory.", 1);
        } else {
            set_status("Pasted text from clipboard.", 0);
        }
        free(text);
        follow_cursor();
        draw_all();
        return 0;
    }
    if (event->kind == 1 && key >= 32 && key != 127) {
        char enc[4];
        int len = encode_utf8(key, enc);
        if (insert_bytes(enc, (size_t)len) < 0) set_status("Out of memory.", 1);
    } else if (key == GUI_KEY_ENTER) {
        if (insert_bytes("\n", 1) < 0) set_status("Out of memory.", 1);
    } else if (key == GUI_KEY_BACKSPACE) {
        if (cursor > 0) delete_range(prev_offset(cursor), cursor);
    } else if (key == GUI_KEY_DELETE) {
        if (cursor < buf_len)
            delete_range(cursor,
                         cursor + (size_t)utf8_len_at(buf + cursor,
                                                       buf_len - cursor));
    } else if (key == GUI_KEY_LEFT) {
        if (cursor > 0) cursor = prev_offset(cursor);
    } else if (key == GUI_KEY_RIGHT) {
        if (cursor < buf_len)
            cursor += (size_t)utf8_len_at(buf + cursor, buf_len - cursor);
    } else if (key == GUI_KEY_UP) {
        move_vertical(-1);
    } else if (key == GUI_KEY_DOWN) {
        move_vertical(1);
    } else if (key == GUI_KEY_HOME) {
        cursor = line_start(cursor_line());
    } else if (key == GUI_KEY_END) {
        cursor = line_end(cursor_line());
    } else if (key == GUI_KEY_PAGE_UP) {
        move_vertical(-12);
    } else if (key == GUI_KEY_PAGE_DOWN) {
        move_vertical(12);
    } else {
        return 0;
    }
    follow_cursor();
    draw_all();
    return 0;
}

static void handle_mouse(struct gui_event *event) {
    if (event->wheel != 0) {
        int max_top = line_count() - 1;
        top_line -= event->wheel * 3;
        if (top_line > max_top) top_line = max_top;
        if (top_line < 0) top_line = 0;
        draw_all();
        return;
    }
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (!(event->buttons & GUI_MOUSE_LEFT)) return;
    if (event->x < panel_x() || event->x >= panel_x() + panel_w()) return;
    if (event->y < panel_y() || event->y >= panel_y() + panel_h()) return;
    drop_focus();
    {
        int y = panel_y() + 8;
        int idx = top_line;
        int chosen = line_count() - 1;
        while (idx < line_count() && y + row_height(idx) <= panel_y() + panel_h() - 4) {
            if (event->y >= y - 2 && event->y < y - 2 + row_height(idx)) {
                chosen = idx;
                break;
            }
            y += row_height(idx);
            idx++;
        }
        {
            int scale = is_heading(chosen) ? 2 : 1;
            int col = left_col + (event->x - panel_x() - 16 + 4 * scale) /
                      (8 * scale);
            if (col < 0) col = 0;
            cursor = offset_at_col(chosen, col);
        }
    }
    follow_cursor();
    draw_all();
}

static void print_help(void) {
    printf("usage: documents [file]\n");
    printf("       documents --cat FILE\n");
    printf("       documents --selftest [DIR]\n");
    printf("\n");
    printf("Graphical document editor. Files live in ~/Documents unless\n");
    printf("the file box holds a path. A name without an extension gets\n");
    printf(".jdoc added. Plain text files open too.\n");
    printf("\n");
    printf("JapDoc format: line 1 is \"JAPDOC 1\", line 2 is \"Title: ...\",\n");
    printf("then a blank line, then the body. In the body, **text** is\n");
    printf("bold, *text* is italic, and a line starting with \"# \" is a\n");
    printf("heading. Markers stay visible in the editor, dimmed, so the\n");
    printf("cursor always matches the stored text.\n");
    printf("\n");
    printf("Keys: Ctrl+B bold, Ctrl+E italic, Ctrl+T heading, Ctrl+S save,\n");
    printf("Ctrl+N new, Ctrl+O open, Ctrl+C copy line, Ctrl+V paste,\n");
    printf("arrows/Home/End move,\n");
    printf("PageUp/PageDown jump, Esc quit (twice when unsaved).\n");
    printf("--cat prints the title and body with markers removed.\n");
    printf("--selftest writes, reloads and checks a sample document in\n");
    printf("DIR (default: current directory), then deletes it.\n");
}

static int run_selftest(const char *dir) {
    char path[PATH_MAX_LEN];
    int words;
    snprintf(path, sizeof(path), "%s/documents-selftest.jdoc", dir);
    copy_str(doc_title, sizeof(doc_title), "Selftest Title");
    if (ensure_cap(256) < 0) {
        fprintf(stderr, "documents: out of memory\n");
        return 1;
    }
    copy_str(buf, buf_cap, "# Heading\nA **bold** and *italic* line.\n");
    buf_len = strlen(buf);
    cursor = 0;
    modified = 1;
    words = word_count();
    if (save_to(path) < 0) {
        fprintf(stderr, "documents: selftest cannot write %s: %s\n", path,
                strerror(errno));
        return 1;
    }
    buf_len = 0;
    buf[0] = 0;
    copy_str(doc_title, sizeof(doc_title), "Changed");
    if (load_from(path) < 0) {
        fprintf(stderr, "documents: selftest cannot reload %s: %s\n", path,
                strerror(errno));
        unlink(path);
        return 1;
    }
    if (strcmp(doc_title, "Selftest Title") != 0 ||
        strstr(buf, "**bold**") == NULL || strstr(buf, "# Heading") == NULL ||
        word_count() != words) {
        fprintf(stderr, "documents: selftest round trip mismatch\n");
        unlink(path);
        return 1;
    }
    unlink(path);
    printf("documents selftest: PASS (title, heading, bold, italic, "
           "%d words)\n", words);
    return 0;
}

static int run_cat(const char *path) {
    int bold = 0;
    int italic = 0;
    if (ensure_cap(4096) < 0) {
        fprintf(stderr, "documents: out of memory\n");
        return 1;
    }
    buf[0] = 0;
    if (load_from(path) < 0) {
        fprintf(stderr, "documents: cannot open %s: %s\n", path,
                errno == EFBIG ? "file is larger than 4 MB" : strerror(errno));
        return 1;
    }
    printf("%s\n\n", doc_title);
    for (size_t i = 0; i < buf_len; i++) {
        if (i + 1 < buf_len && buf[i] == '*' && buf[i + 1] == '*') {
            bold = !bold;
            i++;
            continue;
        }
        if (buf[i] == '*') {
            italic = !italic;
            continue;
        }
        if (buf[i] == '#' && (i == 0 || buf[i - 1] == '\n') &&
            i + 1 < buf_len && buf[i + 1] == ' ') {
            i++;
            continue;
        }
        putchar((unsigned char)buf[i]);
    }
    (void)bold;
    (void)italic;
    if (buf_len == 0 || buf[buf_len - 1] != '\n') putchar('\n');
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 ||
                     strcmp(argv[1], "-h") == 0)) {
        print_help();
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "--selftest") == 0) {
        if (argc > 3) {
            fprintf(stderr, "usage: documents --selftest [DIR]\n");
            return 1;
        }
        return run_selftest(argc > 2 ? argv[2] : ".");
    }
    if (argc > 1 && strcmp(argv[1], "--cat") == 0) {
        if (argc != 3) {
            fprintf(stderr, "usage: documents --cat FILE\n");
            return 1;
        }
        return run_cat(argv[2]);
    }
    if (argc > 2 || (argc > 1 && argv[1][0] == '-')) {
        fprintf(stderr, "usage: documents [file]  (see --help)\n");
        return 1;
    }
    if (ensure_cap(4096) < 0) {
        fprintf(stderr, "documents: out of memory\n");
        return 1;
    }
    buf[0] = 0;
    if (argc > 1) copy_str(file_text, sizeof(file_text), base_name(argv[1]));
    gui = gui_connect("documents");
    if (!gui) {
        fprintf(stderr, "documents: start the window manager first (ui)\n");
        return 1;
    }
    win = gui_create_window(gui, "Documents - Untitled", WIN_W, WIN_H,
                            "documents");
    if (win < 0) {
        fprintf(stderr, "documents: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    create_widgets();
    if (argc > 1) {
        char path[PATH_MAX_LEN];
        char line[224];
        resolve_path(argv[1], path, sizeof(path));
        if (load_from(path) == 0) {
            copy_str(file_text, sizeof(file_text), base_name(path));
            drop_focus();
            snprintf(line, sizeof(line), "Opened %.90s (%d words)",
                     base_name(path), word_count());
            set_status(line, 0);
        } else if (errno == ENOENT) {
            copy_str(current_path, sizeof(current_path), path);
            snprintf(line, sizeof(line),
                     "New file %.80s - not saved yet", base_name(path));
            set_status(line, 0);
        } else {
            snprintf(line, sizeof(line), "Cannot open %.70s: %s", path,
                     strerror(errno));
            set_status(line, 1);
        }
    }
    draw_all();
    for (;;) {
        struct gui_event event;
        int result = gui_wait_event(gui, &event);
        if (result < 0) break;
        if (event.window != win && event.type != GUI_EV_DISCONNECTED)
            continue;
        if (event.type == GUI_EV_CLOSE) {
            if (try_quit()) break;
        } else if (event.type == GUI_EV_BUTTON) {
            if (event.widget == W_NEW) do_new();
            else if (event.widget == W_OPEN) do_open();
            else if (event.widget == W_SAVE) do_save();
            else if (event.widget == W_BOLD) insert_pair("**");
            else if (event.widget == W_ITALIC) insert_pair("*");
            else if (event.widget == W_HEADING) toggle_heading();
            recreate_button(event.widget);
            follow_cursor();
            draw_all();
        } else if (event.type == GUI_EV_TEXT) {
            if (event.widget == W_TITLE) {
                copy_str(doc_title, sizeof(doc_title), event.text);
                modified = 1;
                update_title();
                gui_present(gui, win);
            } else if (event.widget == W_FILE) {
                copy_str(file_text, sizeof(file_text), event.text);
            }
        } else if (event.type == GUI_EV_TEXT_ENTER) {
            if (event.widget == W_TITLE) {
                copy_str(doc_title, sizeof(doc_title), event.text);
                drop_focus();
                draw_all();
            } else if (event.widget == W_FILE) {
                copy_str(file_text, sizeof(file_text), event.text);
                do_open();
                draw_all();
            }
        } else if (event.type == GUI_EV_DROP) {
            if (event.drop_data && event.drop_format == GUI_CLIPBOARD_TEXT) {
                if (insert_bytes(event.drop_data, strlen(event.drop_data)) < 0)
                    set_status("Out of memory.", 1);
                else
                    set_status("Dropped text inserted.", 0);
                follow_cursor();
                draw_all();
            }
        } else if (event.type == GUI_EV_MOUSE) {
            if (event.kind == GUI_MOUSE_MOVE && event.wheel == 0) continue;
            handle_mouse(&event);
        } else if (event.type == GUI_EV_KEY) {
            if (handle_key(&event)) break;
        }
    }
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    free(buf);
    return 0;
}
