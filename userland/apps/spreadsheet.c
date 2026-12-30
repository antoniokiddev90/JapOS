#include <ctype.h>
#include <errno.h>
#include <gui.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define WIN_W 960
#define WIN_H 620
#define PATH_MAX_LEN 1024
#define MAX_COLS 26
#define MAX_ROWS 200
#define MAX_CELLS 4096
#define CELL_TEXT_MAX 160
#define COL_W 104
#define ROW_H 22
#define GRID_X 56
#define GRID_Y 118
#define W_NEW 1
#define W_OPEN 2
#define W_SAVE 3
#define W_FILE 4
#define PENDING_NONE 0
#define PENDING_NEW 1
#define PENDING_OPEN 2

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);
static const gui_color_t COL_HEADER = GUI_RGB(226, 233, 245);
static const gui_color_t COL_SEL = GUI_RGB(214, 228, 252);
static const gui_color_t COL_ERROR = GUI_RGB(190, 40, 40);
static const gui_color_t COL_FORMULA = GUI_RGB(30, 100, 60);

struct cell {
    int row;
    int col;
    char text[CELL_TEXT_MAX];
};

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static struct cell cells[MAX_CELLS];
static int cell_count;
static int sel_row;
static int sel_col;
static int top_row;
static int left_col;
static int editing;
static char edit_text[CELL_TEXT_MAX] = "";
static int modified;
static int confirm_quit;
static int pending_action;
static char file_text[128] = "sheet.csv";
static char current_path[PATH_MAX_LEN] = "";
static char status_text[224] =
    "Click a cell and type. Formulas start with =, for example =SUM(A1:A3).";
static int status_error;
static int eval_depth;
static int visiting[MAX_ROWS][MAX_COLS];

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

static struct cell *find_cell(int row, int col) {
    for (int i = 0; i < cell_count; i++) {
        if (cells[i].row == row && cells[i].col == col) return &cells[i];
    }
    return NULL;
}

static const char *cell_text(int row, int col) {
    struct cell *cell = find_cell(row, col);
    return cell ? cell->text : "";
}

static int set_cell(int row, int col, const char *text) {
    struct cell *cell;
    if (row < 0 || row >= MAX_ROWS || col < 0 || col >= MAX_COLS) {
        errno = EINVAL;
        return -1;
    }
    cell = find_cell(row, col);
    if (!text || !text[0]) {
        if (cell) {
            int idx = (int)(cell - cells);
            memmove(&cells[idx], &cells[idx + 1],
                    (size_t)(cell_count - idx - 1) * sizeof(struct cell));
            cell_count--;
        }
        return 0;
    }
    if (!cell) {
        if (cell_count >= MAX_CELLS) {
            errno = ENOSPC;
            return -1;
        }
        cell = &cells[cell_count++];
        cell->row = row;
        cell->col = col;
    }
    copy_str(cell->text, sizeof(cell->text), text);
    if (cell->text[0] == '=') {
        for (char *p = cell->text; *p; p++) {
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
        }
    }
    return 0;
}

static void cell_name(int row, int col, char *out, size_t cap) {
    snprintf(out, cap, "%c%d", 'A' + col, row + 1);
}

static int parse_ref(const char **cursor, int *row, int *col) {
    const char *p = *cursor;
    int value = 0;
    int digits = 0;
    if (*p < 'A' || *p > 'Z') return -1;
    *col = *p - 'A';
    p++;
    while (isdigit((unsigned char)*p)) {
        value = value * 10 + (*p - '0');
        digits++;
        p++;
    }
    if (!digits || value < 1 || value > MAX_ROWS) return -1;
    *row = value - 1;
    *cursor = p;
    return 0;
}

struct parser {
    const char *p;
    const char *error;
};

static double parse_expr(struct parser *parser);

static void skip_spaces(struct parser *parser) {
    while (*parser->p == ' ' || *parser->p == '\t') parser->p++;
}

static double cell_value(int row, int col, const char **error);

static double parse_function(struct parser *parser, const char *name) {
    int row1;
    int col1;
    int row2;
    int col2;
    double sum = 0;
    double best = 0;
    int count = 0;
    int is_sum = strcmp(name, "SUM") == 0;
    int is_avg = strcmp(name, "AVG") == 0 || strcmp(name, "AVERAGE") == 0;
    int is_min = strcmp(name, "MIN") == 0;
    int is_max = strcmp(name, "MAX") == 0;
    int is_count = strcmp(name, "COUNT") == 0;
    if (!is_sum && !is_avg && !is_min && !is_max && !is_count) {
        parser->error = "#NAME?";
        return 0;
    }
    skip_spaces(parser);
    if (*parser->p != '(') {
        parser->error = "#VALUE!";
        return 0;
    }
    parser->p++;
    skip_spaces(parser);
    if (parse_ref(&parser->p, &row1, &col1) < 0) {
        parser->error = "#REF!";
        return 0;
    }
    row2 = row1;
    col2 = col1;
    skip_spaces(parser);
    if (*parser->p == ':') {
        parser->p++;
        skip_spaces(parser);
        if (parse_ref(&parser->p, &row2, &col2) < 0) {
            parser->error = "#REF!";
            return 0;
        }
    }
    skip_spaces(parser);
    if (*parser->p != ')') {
        parser->error = "#VALUE!";
        return 0;
    }
    parser->p++;
    if (row2 < row1) {
        int tmp = row1;
        row1 = row2;
        row2 = tmp;
    }
    if (col2 < col1) {
        int tmp = col1;
        col1 = col2;
        col2 = tmp;
    }
    for (int r = row1; r <= row2; r++) {
        for (int c = col1; c <= col2; c++) {
            const char *text = cell_text(r, c);
            const char *error = NULL;
            double value;
            if (!text[0]) continue;
            value = cell_value(r, c, &error);
            if (error) {
                parser->error = error;
                return 0;
            }
            if (count == 0 || (is_min && value < best) ||
                (is_max && value > best))
                best = value;
            sum += value;
            count++;
        }
    }
    if (is_count) return count;
    if (count == 0) return 0;
    if (is_avg) return sum / count;
    if (is_min || is_max) return best;
    return sum;
}

static double parse_factor(struct parser *parser) {
    double value;
    skip_spaces(parser);
    if (parser->error) return 0;
    if (*parser->p == '-') {
        parser->p++;
        return -parse_factor(parser);
    }
    if (*parser->p == '+') {
        parser->p++;
        return parse_factor(parser);
    }
    if (*parser->p == '(') {
        parser->p++;
        value = parse_expr(parser);
        skip_spaces(parser);
        if (*parser->p != ')') {
            parser->error = "#VALUE!";
            return 0;
        }
        parser->p++;
        return value;
    }
    if (isdigit((unsigned char)*parser->p) || *parser->p == '.') {
        char *end = NULL;
        value = strtod(parser->p, &end);
        if (end == parser->p) {
            parser->error = "#VALUE!";
            return 0;
        }
        parser->p = end;
        return value;
    }
    if (*parser->p >= 'A' && *parser->p <= 'Z') {
        const char *save = parser->p;
        char name[16];
        int len = 0;
        while (parser->p[len] >= 'A' && parser->p[len] <= 'Z' && len < 15)
            len++;
        if (parser->p[len] == '(') {
            memcpy(name, parser->p, (size_t)len);
            name[len] = 0;
            parser->p += len;
            return parse_function(parser, name);
        }
        parser->p = save;
        {
            int row;
            int col;
            const char *error = NULL;
            if (parse_ref(&parser->p, &row, &col) < 0) {
                parser->error = "#REF!";
                return 0;
            }
            value = cell_value(row, col, &error);
            if (error) parser->error = error;
            return value;
        }
    }
    parser->error = "#VALUE!";
    return 0;
}

static double parse_term(struct parser *parser) {
    double value = parse_factor(parser);
    for (;;) {
        char op;
        double rhs;
        skip_spaces(parser);
        op = *parser->p;
        if (op != '*' && op != '/' && op != '%') break;
        parser->p++;
        rhs = parse_factor(parser);
        if (parser->error) return 0;
        if (op == '*') {
            value *= rhs;
        } else {
            if (rhs == 0) {
                parser->error = "#DIV/0!";
                return 0;
            }
            if (op == '/') value /= rhs;
            else value = value - (double)(long long)(value / rhs) * rhs;
        }
    }
    return value;
}

static double parse_expr(struct parser *parser) {
    double value = parse_term(parser);
    for (;;) {
        char op;
        double rhs;
        skip_spaces(parser);
        op = *parser->p;
        if (op != '+' && op != '-') break;
        parser->p++;
        rhs = parse_term(parser);
        if (parser->error) return 0;
        if (op == '+') value += rhs;
        else value -= rhs;
    }
    return value;
}

static double cell_value(int row, int col, const char **error) {
    const char *text = cell_text(row, col);
    char *end = NULL;
    double value;
    *error = NULL;
    if (!text[0]) return 0;
    if (text[0] != '=') {
        value = strtod(text, &end);
        if (end == text || *end != 0) {
            *error = "#VALUE!";
            return 0;
        }
        return value;
    }
    if (visiting[row][col]) {
        *error = "#CYCLE!";
        return 0;
    }
    if (eval_depth > 64) {
        *error = "#CYCLE!";
        return 0;
    }
    visiting[row][col] = 1;
    eval_depth++;
    {
        struct parser parser;
        parser.p = text + 1;
        parser.error = NULL;
        value = parse_expr(&parser);
        skip_spaces(&parser);
        if (!parser.error && *parser.p != 0) parser.error = "#VALUE!";
        if (parser.error) *error = parser.error;
    }
    eval_depth--;
    visiting[row][col] = 0;
    return *error ? 0 : value;
}

static void format_number(double value, char *out, size_t cap) {
    if (isnan(value) || isinf(value)) {
        copy_str(out, cap, "#VALUE!");
        return;
    }
    if (value == 0) value = 0;
    snprintf(out, cap, "%.10g", value);
}

static void cell_display(int row, int col, char *out, size_t cap,
                         int *is_error) {
    const char *text = cell_text(row, col);
    const char *error = NULL;
    double value;
    char *end = NULL;
    *is_error = 0;
    if (!text[0]) {
        out[0] = 0;
        return;
    }
    if (text[0] == '=') {
        value = cell_value(row, col, &error);
        if (error) {
            copy_str(out, cap, error);
            *is_error = 1;
        } else {
            format_number(value, out, cap);
        }
        return;
    }
    value = strtod(text, &end);
    if (end != text && *end == 0) format_number(value, out, cap);
    else copy_str(out, cap, text);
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
        else snprintf(out, cap, "%s/%s.csv", dir, name);
    }
}

static int used_rows(void) {
    int max = 0;
    for (int i = 0; i < cell_count; i++) {
        if (cells[i].row + 1 > max) max = cells[i].row + 1;
    }
    return max;
}

static int used_cols(void) {
    int max = 0;
    for (int i = 0; i < cell_count; i++) {
        if (cells[i].col + 1 > max) max = cells[i].col + 1;
    }
    return max;
}

static void write_csv_field(FILE *f, const char *text, int *ok) {
    int quote = strchr(text, ',') || strchr(text, '"') ||
                strchr(text, '\n');
    if (!quote) {
        if (fputs(text, f) == EOF) *ok = 0;
        return;
    }
    if (fputc('"', f) == EOF) *ok = 0;
    for (const char *p = text; *p; p++) {
        if (*p == '"' && fputc('"', f) == EOF) *ok = 0;
        if (fputc((unsigned char)*p, f) == EOF) *ok = 0;
    }
    if (fputc('"', f) == EOF) *ok = 0;
}

static int save_to(const char *path) {
    char tmp[PATH_MAX_LEN + 8];
    FILE *f;
    int ok = 1;
    int rows = used_rows();
    int cols = used_cols();
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) return -1;
    for (int r = 0; r < rows && ok; r++) {
        for (int c = 0; c < cols && ok; c++) {
            if (c > 0 && fputc(',', f) == EOF) ok = 0;
            write_csv_field(f, cell_text(r, c), &ok);
        }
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
    struct cell loaded[MAX_CELLS];
    int loaded_count = 0;
    int row = 0;
    int col = 0;
    char field[CELL_TEXT_MAX];
    int field_len = 0;
    int in_quotes = 0;
    int field_started = 0;
    int ch;
    if (!f) return -1;
    while ((ch = fgetc(f)) != EOF) {
        if (in_quotes) {
            if (ch == '"') {
                int next = fgetc(f);
                if (next == '"') {
                    if (field_len < CELL_TEXT_MAX - 1)
                        field[field_len++] = '"';
                } else {
                    in_quotes = 0;
                    if (next != EOF) ungetc(next, f);
                }
            } else if (ch != '\n' && ch != '\r') {
                if (field_len < CELL_TEXT_MAX - 1)
                    field[field_len++] = (char)ch;
            }
            continue;
        }
        if (ch == '"' && field_len == 0 && !field_started) {
            in_quotes = 1;
            field_started = 1;
            continue;
        }
        if (ch == ',' || ch == '\n') {
            field[field_len] = 0;
            if (field[0]) {
                if (row >= MAX_ROWS || col >= MAX_COLS ||
                    loaded_count >= MAX_CELLS) {
                    fclose(f);
                    errno = EFBIG;
                    return -1;
                }
                loaded[loaded_count].row = row;
                loaded[loaded_count].col = col;
                copy_str(loaded[loaded_count].text, CELL_TEXT_MAX, field);
                loaded_count++;
            }
            field_len = 0;
            field_started = 0;
            if (ch == ',') {
                col++;
            } else {
                row++;
                col = 0;
            }
            continue;
        }
        if (ch == '\r') continue;
        field_started = 1;
        if (field_len < CELL_TEXT_MAX - 1) field[field_len++] = (char)ch;
    }
    if (ferror(f)) {
        int saved = errno;
        fclose(f);
        errno = saved ? saved : EIO;
        return -1;
    }
    fclose(f);
    if (in_quotes) {
        errno = EINVAL;
        return -1;
    }
    field[field_len] = 0;
    if (field[0]) {
        if (row >= MAX_ROWS || col >= MAX_COLS ||
            loaded_count >= MAX_CELLS) {
            errno = EFBIG;
            return -1;
        }
        loaded[loaded_count].row = row;
        loaded[loaded_count].col = col;
        copy_str(loaded[loaded_count].text, CELL_TEXT_MAX, field);
        loaded_count++;
    }
    memcpy(cells, loaded, (size_t)loaded_count * sizeof(struct cell));
    cell_count = loaded_count;
    for (int i = 0; i < cell_count; i++) {
        if (cells[i].text[0] == '=') {
            for (char *p = cells[i].text; *p; p++) {
                if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
            }
        }
    }
    sel_row = 0;
    sel_col = 0;
    top_row = 0;
    left_col = 0;
    editing = 0;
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

static int visible_cols(void) {
    int cols = (win_w - GRID_X - 12) / COL_W;
    if (cols < 1) cols = 1;
    if (cols > MAX_COLS) cols = MAX_COLS;
    return cols;
}

static int visible_rows(void) {
    int rows = (win_h - GRID_Y - 64) / ROW_H;
    if (rows < 1) rows = 1;
    if (rows > MAX_ROWS) rows = MAX_ROWS;
    return rows;
}

static void follow_selection(void) {
    if (sel_row < top_row) top_row = sel_row;
    if (sel_row >= top_row + visible_rows())
        top_row = sel_row - visible_rows() + 1;
    if (sel_col < left_col) left_col = sel_col;
    if (sel_col >= left_col + visible_cols())
        left_col = sel_col - visible_cols() + 1;
    if (top_row < 0) top_row = 0;
    if (left_col < 0) left_col = 0;
}

static void draw_all(void) {
    char name[16];
    char line[256];
    int cols = visible_cols();
    int rows = visible_rows();
    gui_clear(gui, win, COL_BG);
    gui_text(gui, win, 356, 20, 1, COL_MUTED, "File in ~/Documents");
    cell_name(sel_row, sel_col, name, sizeof(name));
    snprintf(line, sizeof(line), "%s   %s", name,
             editing ? edit_text : cell_text(sel_row, sel_col));
    gui_round_rect(gui, win, 12, 84, win_w - 24, 28, 6, COL_PANEL,
                   COL_BORDER);
    gui_text(gui, win, 20, 90, 1,
             editing ? COL_ACCENT : COL_FORMULA, line);
    if (editing) {
        int x = 20 + (int)strlen(line) * 8;
        gui_fill_rect(gui, win, x, 90, 2, 16, COL_ACCENT);
    }
    gui_fill_rect(gui, win, 12, GRID_Y, GRID_X - 12, ROW_H, COL_HEADER);
    for (int c = 0; c < cols; c++) {
        int col = left_col + c;
        int x = GRID_X + c * COL_W;
        char label[4];
        if (col >= MAX_COLS) break;
        gui_fill_rect(gui, win, x, GRID_Y, COL_W, ROW_H,
                      col == sel_col ? COL_SEL : COL_HEADER);
        gui_line(gui, win, x, GRID_Y, x, GRID_Y + ROW_H, COL_BORDER);
        snprintf(label, sizeof(label), "%c", 'A' + col);
        gui_text(gui, win, x + COL_W / 2 - 4, GRID_Y + 3, 1, COL_INK, label);
    }
    for (int r = 0; r < rows; r++) {
        int row = top_row + r;
        int y = GRID_Y + ROW_H + r * ROW_H;
        char label[16];
        if (row >= MAX_ROWS) break;
        gui_fill_rect(gui, win, 12, y, GRID_X - 12, ROW_H,
                      row == sel_row ? COL_SEL : COL_HEADER);
        snprintf(label, sizeof(label), "%d", row + 1);
        gui_text(gui, win, GRID_X - 12 - (int)strlen(label) * 8, y + 3, 1,
                 COL_INK, label);
        for (int c = 0; c < cols; c++) {
            int col = left_col + c;
            int x = GRID_X + c * COL_W;
            char display[CELL_TEXT_MAX];
            int is_error = 0;
            int selected = row == sel_row && col == sel_col;
            if (col >= MAX_COLS) break;
            gui_fill_rect(gui, win, x, y, COL_W, ROW_H,
                          selected ? COL_SEL : COL_PANEL);
            gui_line(gui, win, x, y + ROW_H - 1, x + COL_W - 1,
                     y + ROW_H - 1, COL_BORDER);
            gui_line(gui, win, x + COL_W - 1, y, x + COL_W - 1,
                     y + ROW_H - 1, COL_BORDER);
            if (selected && editing) {
                copy_str(display, sizeof(display), edit_text);
            } else {
                cell_display(row, col, display, sizeof(display), &is_error);
            }
            if (display[0]) {
                char shown[16];
                size_t len = strlen(display);
                if (len > 12) {
                    memcpy(shown, display, 11);
                    shown[11] = '>';
                    shown[12] = 0;
                } else {
                    copy_str(shown, sizeof(shown), display);
                }
                gui_text(gui, win, x + 6, y + 3, 1,
                         is_error ? COL_ERROR : COL_INK, shown);
            }
            if (selected) {
                gui_line(gui, win, x, y, x + COL_W - 1, y, COL_ACCENT);
                gui_line(gui, win, x, y + ROW_H - 1, x + COL_W - 1,
                         y + ROW_H - 1, COL_ACCENT);
                gui_line(gui, win, x, y, x, y + ROW_H - 1, COL_ACCENT);
                gui_line(gui, win, x + COL_W - 1, y, x + COL_W - 1,
                         y + ROW_H - 1, COL_ACCENT);
            }
        }
    }
    snprintf(line, sizeof(line), "%d cells  %s", cell_count,
             modified ? "Modified" : "Saved");
    gui_text(gui, win, 12, win_h - 44, 1,
             status_error ? COL_ERROR : COL_INK, status_text);
    gui_text(gui, win, win_w - 12 - (int)strlen(line) * 8, win_h - 44, 1,
             COL_MUTED, line);
    gui_text(gui, win, 12, win_h - 24, 1, COL_MUTED,
             "Type to edit, Enter commits  Arrows move  Delete clears  "
             "Ctrl+S save  Ctrl+O open  Esc quit");
    {
        char title[160];
        snprintf(title, sizeof(title), "Spreadsheet - %.80s%s",
                 file_text[0] ? file_text : "Untitled",
                 modified ? " *" : "");
        gui_set_title(gui, win, title);
    }
    gui_present(gui, win);
}

static void create_widgets(void) {
    gui_button(gui, win, W_NEW, 12, 8, 72, 32, "New");
    gui_button(gui, win, W_OPEN, 92, 8, 80, 32, "Open");
    gui_button(gui, win, W_SAVE, 180, 8, 80, 32, "Save");
    gui_textbox(gui, win, W_FILE, 512, 8, win_w - 524, 32, file_text);
}

static void drop_focus(void) {
    gui_widget_remove(gui, win, W_FILE);
    gui_textbox(gui, win, W_FILE, 512, 8, win_w - 524, 32, file_text);
}

static void recreate_button(int id) {
    gui_widget_remove(gui, win, id);
    if (id == W_NEW) gui_button(gui, win, id, 12, 8, 72, 32, "New");
    if (id == W_OPEN) gui_button(gui, win, id, 92, 8, 80, 32, "Open");
    if (id == W_SAVE) gui_button(gui, win, id, 180, 8, 80, 32, "Save");
}

static void commit_edit(void) {
    if (!editing) return;
    if (set_cell(sel_row, sel_col, edit_text) < 0) {
        set_status("Cannot store that cell: sheet is full.", 1);
    } else {
        modified = 1;
        confirm_quit = 0;
        pending_action = PENDING_NONE;
    }
    editing = 0;
}

static void start_edit(const char *initial) {
    copy_str(edit_text, sizeof(edit_text), initial);
    editing = 1;
}

static void do_save(void) {
    char path[PATH_MAX_LEN];
    char line[224];
    commit_edit();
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
    snprintf(line, sizeof(line), "Saved %.90s as CSV (%d cells)",
             base_name(path), cell_count);
    set_status(line, 0);
    gui_notify(gui, "Spreadsheet saved", line, GUI_NOTIFY_LOW);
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
                     "No file %.70s yet. Enter data, then Save.",
                     base_name(path));
        else if (errno == EFBIG)
            snprintf(line, sizeof(line),
                     "Cannot open %.70s: sheet larger than %d rows, %d "
                     "columns or %d cells",
                     base_name(path), MAX_ROWS, MAX_COLS, MAX_CELLS);
        else if (errno == EINVAL)
            snprintf(line, sizeof(line),
                     "Cannot open %.70s: malformed CSV (unclosed quote)",
                     base_name(path));
        else
            snprintf(line, sizeof(line), "Cannot open %.70s: %s", path,
                     strerror(errno));
        set_status(line, 1);
        return;
    }
    snprintf(line, sizeof(line), "Opened %.90s (%d cells)", base_name(path),
             cell_count);
    set_status(line, 0);
}

static void do_new(void) {
    if (modified && pending_action != PENDING_NEW) {
        pending_action = PENDING_NEW;
        set_status("Unsaved changes - New again to discard them.", 1);
        return;
    }
    pending_action = PENDING_NONE;
    cell_count = 0;
    sel_row = 0;
    sel_col = 0;
    top_row = 0;
    left_col = 0;
    editing = 0;
    modified = 0;
    confirm_quit = 0;
    copy_str(file_text, sizeof(file_text), "sheet.csv");
    current_path[0] = 0;
    drop_focus();
    set_status("New sheet. Click a cell and type.", 0);
}

static int try_quit(void) {
    if (editing) {
        editing = 0;
        set_status("Edit cancelled.", 0);
        draw_all();
        return 0;
    }
    if (!modified || confirm_quit) return 1;
    confirm_quit = 1;
    set_status("Unsaved changes - press Esc again to quit, or Ctrl+S.", 1);
    draw_all();
    return 0;
}

static void move_selection(int drow, int dcol) {
    commit_edit();
    sel_row += drow;
    sel_col += dcol;
    if (sel_row < 0) sel_row = 0;
    if (sel_row >= MAX_ROWS) sel_row = MAX_ROWS - 1;
    if (sel_col < 0) sel_col = 0;
    if (sel_col >= MAX_COLS) sel_col = MAX_COLS - 1;
    follow_selection();
}

static int handle_key(struct gui_event *event) {
    int key = event->key;
    if (key == 19) {
        do_save();
        draw_all();
        return 0;
    }
    if (key == 14) {
        commit_edit();
        do_new();
        draw_all();
        return 0;
    }
    if (key == 15) {
        commit_edit();
        do_open();
        draw_all();
        return 0;
    }
    if (key == GUI_KEY_ESCAPE || key == 17) return try_quit();
    if (key == GUI_KEY_UP) move_selection(-1, 0);
    else if (key == GUI_KEY_DOWN) move_selection(1, 0);
    else if (key == GUI_KEY_LEFT) move_selection(0, -1);
    else if (key == GUI_KEY_RIGHT) move_selection(0, 1);
    else if (key == GUI_KEY_PAGE_UP) move_selection(-visible_rows(), 0);
    else if (key == GUI_KEY_PAGE_DOWN) move_selection(visible_rows(), 0);
    else if (key == GUI_KEY_HOME) {
        commit_edit();
        sel_col = 0;
        follow_selection();
    } else if (key == GUI_KEY_END) {
        commit_edit();
        sel_col = used_cols() > 0 ? used_cols() - 1 : 0;
        follow_selection();
    } else if (key == GUI_KEY_ENTER) {
        if (editing) move_selection(1, 0);
        else start_edit(cell_text(sel_row, sel_col));
    } else if (key == GUI_KEY_BACKSPACE) {
        if (editing) {
            size_t len = strlen(edit_text);
            if (len > 0) edit_text[len - 1] = 0;
        } else if (cell_text(sel_row, sel_col)[0]) {
            set_cell(sel_row, sel_col, "");
            modified = 1;
            set_status("Cell cleared.", 0);
        }
    } else if (key == GUI_KEY_DELETE) {
        if (!editing && cell_text(sel_row, sel_col)[0]) {
            set_cell(sel_row, sel_col, "");
            modified = 1;
            set_status("Cell cleared.", 0);
        }
    } else if (event->kind == 1 && key >= 32 && key < 127) {
        if (!editing) start_edit("");
        {
            size_t len = strlen(edit_text);
            if (len + 1 < sizeof(edit_text)) {
                edit_text[len] = (char)key;
                edit_text[len + 1] = 0;
            } else {
                set_status("Cell text is limited to 159 characters.", 1);
            }
        }
    } else {
        return 0;
    }
    draw_all();
    return 0;
}

static void handle_mouse(struct gui_event *event) {
    if (event->wheel != 0) {
        commit_edit();
        top_row -= event->wheel * 3;
        if (top_row < 0) top_row = 0;
        if (top_row >= MAX_ROWS) top_row = MAX_ROWS - 1;
        draw_all();
        return;
    }
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (!(event->buttons & GUI_MOUSE_LEFT)) return;
    if (event->x < GRID_X || event->y < GRID_Y + ROW_H) return;
    {
        int col = left_col + (event->x - GRID_X) / COL_W;
        int row = top_row + (event->y - GRID_Y - ROW_H) / ROW_H;
        if (col >= MAX_COLS || row >= MAX_ROWS) return;
        commit_edit();
        drop_focus();
        sel_col = col;
        sel_row = row;
        follow_selection();
        draw_all();
    }
}

static void print_help(void) {
    printf("usage: spreadsheet [file.csv]\n");
    printf("       spreadsheet --eval FILE CELL\n");
    printf("       spreadsheet --selftest [DIR]\n");
    printf("\n");
    printf("Graphical spreadsheet, %d columns (A-Z) by %d rows. Files are\n",
           MAX_COLS, MAX_ROWS);
    printf("CSV in ~/Documents unless the file box holds a path; a name\n");
    printf("without an extension gets .csv added. Quoted CSV fields and\n");
    printf("embedded commas and quotes are supported.\n");
    printf("\n");
    printf("A cell holds text, a number, or a formula starting with =.\n");
    printf("Formulas support + - * / %% , parentheses, cell references\n");
    printf("such as B3, and SUM, AVG, MIN, MAX, COUNT over a cell or a\n");
    printf("range such as =SUM(A1:B4). Errors show as #DIV/0!, #REF!,\n");
    printf("#VALUE!, #NAME? or #CYCLE!.\n");
    printf("\n");
    printf("Keys: type to edit, Enter commits and moves down, arrows and\n");
    printf("PageUp/PageDown move, Home/End jump, Delete clears, Ctrl+S\n");
    printf("save, Ctrl+O open, Ctrl+N new, Esc cancels an edit or quits.\n");
    printf("--eval loads a CSV file and prints one cell value.\n");
    printf("--selftest checks formulas and CSV round trip in DIR\n");
    printf("(default: current directory), then deletes its file.\n");
}

static int check_value(int row, int col, double expected, const char *what) {
    const char *error = NULL;
    double value = cell_value(row, col, &error);
    double diff = value - expected;
    if (diff < 0) diff = -diff;
    if (error || diff > 0.000001) {
        fprintf(stderr, "spreadsheet: selftest %s failed: %s\n", what,
                error ? error : "wrong value");
        return -1;
    }
    return 0;
}

static int run_selftest(const char *dir) {
    char path[PATH_MAX_LEN];
    const char *error = NULL;
    snprintf(path, sizeof(path), "%s/spreadsheet-selftest.csv", dir);
    cell_count = 0;
    set_cell(0, 0, "10");
    set_cell(1, 0, "20");
    set_cell(2, 0, "30");
    set_cell(0, 1, "=SUM(A1:A3)");
    set_cell(1, 1, "=AVG(A1:A3)");
    set_cell(2, 1, "=(A1+A2)*2-A3/3");
    set_cell(3, 1, "=MAX(A1:A3)-MIN(A1:A3)");
    set_cell(4, 1, "=COUNT(A1:B4)");
    set_cell(0, 2, "hello, \"world\"");
    set_cell(1, 2, "=A1/0");
    if (check_value(0, 1, 60, "SUM") < 0) return 1;
    if (check_value(1, 1, 20, "AVG") < 0) return 1;
    if (check_value(2, 1, 50, "arithmetic") < 0) return 1;
    if (check_value(3, 1, 20, "MAX-MIN") < 0) return 1;
    if (check_value(4, 1, 7, "COUNT") < 0) return 1;
    cell_value(1, 2, &error);
    if (!error || strcmp(error, "#DIV/0!") != 0) {
        fprintf(stderr, "spreadsheet: selftest DIV/0 failed\n");
        return 1;
    }
    set_cell(5, 0, "=A6");
    cell_value(5, 0, &error);
    if (!error || strcmp(error, "#CYCLE!") != 0) {
        fprintf(stderr, "spreadsheet: selftest cycle failed\n");
        return 1;
    }
    set_cell(5, 0, "");
    if (save_to(path) < 0) {
        fprintf(stderr, "spreadsheet: selftest cannot write %s: %s\n", path,
                strerror(errno));
        return 1;
    }
    cell_count = 0;
    if (load_from(path) < 0) {
        fprintf(stderr, "spreadsheet: selftest cannot reload %s: %s\n", path,
                strerror(errno));
        unlink(path);
        return 1;
    }
    if (check_value(0, 1, 60, "reloaded SUM") < 0 ||
        strcmp(cell_text(0, 2), "hello, \"world\"") != 0) {
        fprintf(stderr, "spreadsheet: selftest CSV round trip mismatch\n");
        unlink(path);
        return 1;
    }
    unlink(path);
    printf("spreadsheet selftest: PASS (SUM, AVG, arithmetic, ranges, "
           "errors, CSV)\n");
    return 0;
}

static int run_eval(const char *path, const char *ref) {
    const char *cursor = ref;
    int row;
    int col;
    char display[CELL_TEXT_MAX];
    int is_error = 0;
    if (parse_ref(&cursor, &row, &col) < 0 || *cursor != 0) {
        fprintf(stderr, "spreadsheet: bad cell reference %s (use A1..Z%d)\n",
                ref, MAX_ROWS);
        return 1;
    }
    if (load_from(path) < 0) {
        fprintf(stderr, "spreadsheet: cannot open %s: %s\n", path,
                strerror(errno));
        return 1;
    }
    cell_display(row, col, display, sizeof(display), &is_error);
    printf("%s\n", display);
    return is_error ? 2 : 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 ||
                     strcmp(argv[1], "-h") == 0)) {
        print_help();
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "--selftest") == 0) {
        if (argc > 3) {
            fprintf(stderr, "usage: spreadsheet --selftest [DIR]\n");
            return 1;
        }
        return run_selftest(argc > 2 ? argv[2] : ".");
    }
    if (argc > 1 && strcmp(argv[1], "--eval") == 0) {
        if (argc != 4) {
            fprintf(stderr, "usage: spreadsheet --eval FILE CELL\n");
            return 1;
        }
        return run_eval(argv[2], argv[3]);
    }
    if (argc > 2 || (argc > 1 && argv[1][0] == '-')) {
        fprintf(stderr, "usage: spreadsheet [file.csv]  (see --help)\n");
        return 1;
    }
    if (argc > 1) copy_str(file_text, sizeof(file_text), base_name(argv[1]));
    gui = gui_connect("spreadsheet");
    if (!gui) {
        fprintf(stderr, "spreadsheet: start the window manager first (ui)\n");
        return 1;
    }
    win = gui_create_window(gui, "Spreadsheet - sheet.csv", WIN_W, WIN_H,
                            "spreadsheet");
    if (win < 0) {
        fprintf(stderr, "spreadsheet: cannot create window: %s\n",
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
            snprintf(line, sizeof(line), "Opened %.90s (%d cells)",
                     base_name(path), cell_count);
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
            if (event.widget == W_NEW) {
                commit_edit();
                do_new();
            } else if (event.widget == W_OPEN) {
                commit_edit();
                do_open();
            } else if (event.widget == W_SAVE) {
                do_save();
            }
            recreate_button(event.widget);
            draw_all();
        } else if (event.type == GUI_EV_TEXT &&
                   event.widget == W_FILE) {
            copy_str(file_text, sizeof(file_text), event.text);
        } else if (event.type == GUI_EV_TEXT_ENTER &&
                   event.widget == W_FILE) {
            copy_str(file_text, sizeof(file_text), event.text);
            commit_edit();
            do_open();
            draw_all();
        } else if (event.type == GUI_EV_MOUSE) {
            if (event.kind == GUI_MOUSE_MOVE && event.wheel == 0) continue;
            handle_mouse(&event);
        } else if (event.type == GUI_EV_KEY) {
            if (handle_key(&event)) break;
        }
    }
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return 0;
}
