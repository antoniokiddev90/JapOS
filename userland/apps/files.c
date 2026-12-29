#include <dirent.h>
#include <errno.h>
#include <gui.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WIN_W 640
#define WIN_H 460
#define ROW_H 32
#define MAX_ENTRIES 4096
#define APP_PATH_MAX 1024
#define WIDGET_UP 1
#define WIDGET_HOME 2
#define WIDGET_REFRESH 3

#define KIND_FOLDER 0
#define KIND_FILE 1
#define KIND_TEXT 2
#define KIND_IMAGE 3

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);
static const gui_color_t COL_ALT = GUI_RGB(246, 248, 252);
static const gui_color_t COL_SEL = GUI_RGB(214, 228, 252);

struct entry {
    char name[256];
    int is_dir;
    int is_reg;
    int kind;
    unsigned long size;
};

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static int list_x = 12;
static int list_y = 60;
static int list_w = WIN_W - 24;
static int list_h = WIN_H - 96;
static int visible_rows = 11;

static char current_path[APP_PATH_MAX] = "/";
static struct entry *entries;
static int entry_count;
static int selected = -1;
static int scroll_top;
static char status_text[160] = "";
static int last_click_index = -1;
static long last_click_ms;

static long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return 0;
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void copy_str(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (cap == 0) return;
    while (src && src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static int join_path(char *dst, size_t cap, const char *dir,
                     const char *name) {
    size_t dl = strlen(dir);
    size_t nl = strlen(name);
    int slash = dl > 0 && dir[dl - 1] != '/';
    if (dl + (size_t)slash + nl + 1 > cap) return -1;
    memcpy(dst, dir, dl);
    if (slash) dst[dl++] = '/';
    memcpy(dst + dl, name, nl + 1);
    return 0;
}

static void parent_path(char *dst, size_t cap, const char *path) {
    copy_str(dst, cap, path);
    size_t len = strlen(dst);
    while (len > 1 && dst[len - 1] == '/') dst[--len] = 0;
    while (len > 1 && dst[len - 1] != '/') dst[--len] = 0;
    if (len > 1 && dst[len - 1] == '/') dst[len - 1] = 0;
    if (dst[0] == 0) copy_str(dst, cap, "/");
}

static const char *extension_of(const char *name) {
    const char *dot = NULL;
    for (const char *p = name; *p; p++) {
        if (*p == '.') dot = p;
    }
    if (!dot || dot == name) return "";
    return dot + 1;
}

static int ext_in(const char *ext, const char *const *list) {
    for (int i = 0; list[i]; i++) {
        if (strcasecmp(ext, list[i]) == 0) return 1;
    }
    return 0;
}

static int classify(const char *name, int is_dir) {
    static const char *const text_exts[] = {
        "txt", "md", "c", "h", "sh", "py", "js", "json", "html", "css",
        "xml", "ini", "cfg", "conf", "log", "csv", "desktop", "ld", "mk",
        "s", "asm", "java", "rs", "go", "toml", "yaml", "yml", NULL
    };
    static const char *const image_exts[] = {
        "jpg", "jpeg", "png", "gif", "bmp", NULL
    };
    const char *ext;
    if (is_dir) return KIND_FOLDER;
    ext = extension_of(name);
    if (ext_in(ext, image_exts)) return KIND_IMAGE;
    if (ext_in(ext, text_exts)) return KIND_TEXT;
    if (strcasecmp(name, "Makefile") == 0 ||
        strcasecmp(name, "README") == 0 ||
        strcasecmp(name, "LICENSE") == 0)
        return KIND_TEXT;
    return KIND_FILE;
}

static const char *icon_path(int kind) {
    if (kind == KIND_FOLDER) return "/usr/share/icons/folder.png";
    if (kind == KIND_TEXT) return "/usr/share/icons/file-text.png";
    if (kind == KIND_IMAGE) return "/usr/share/icons/file-image.png";
    return "/usr/share/icons/file.png";
}

static void format_size(char *dst, size_t cap, unsigned long size) {
    if (size < 1024) {
        snprintf(dst, cap, "%lu B", size);
    } else if (size < 1024UL * 1024UL) {
        unsigned long tenths = size * 10 / 1024;
        snprintf(dst, cap, "%lu.%lu KB", tenths / 10, tenths % 10);
    } else if (size < 1024UL * 1024UL * 1024UL) {
        unsigned long tenths = size * 10 / (1024UL * 1024UL);
        snprintf(dst, cap, "%lu.%lu MB", tenths / 10, tenths % 10);
    } else {
        unsigned long tenths = size / (1024UL * 1024UL * 1024UL / 10UL);
        snprintf(dst, cap, "%lu.%lu GB", tenths / 10, tenths % 10);
    }
}

static int compare_entries(const void *a, const void *b) {
    const struct entry *ea = a;
    const struct entry *eb = b;
    int r;
    if (ea->is_dir != eb->is_dir) return ea->is_dir ? -1 : 1;
    r = strcasecmp(ea->name, eb->name);
    if (r != 0) return r;
    return strcmp(ea->name, eb->name);
}

static int load_dir(const char *path, struct entry **out, int *out_count) {
    DIR *dir = opendir(path);
    struct entry *list = NULL;
    int count = 0;
    int cap = 0;
    int is_root = strcmp(path, "/") == 0;
    if (!dir) return -1;
    if (!is_root) {
        cap = 64;
        list = malloc((size_t)cap * sizeof(*list));
        if (!list) {
            closedir(dir);
            errno = ENOMEM;
            return -1;
        }
        memset(&list[0], 0, sizeof(list[0]));
        copy_str(list[0].name, sizeof(list[0].name), "..");
        list[0].is_dir = 1;
        list[0].kind = KIND_FOLDER;
        count = 1;
    }
    for (;;) {
        struct dirent *de = readdir(dir);
        struct entry *e;
        char full[APP_PATH_MAX];
        struct stat st;
        if (!de) break;
        if (strcmp(de->d_name, ".") == 0) continue;
        if (strcmp(de->d_name, "..") == 0) continue;
        if (count >= MAX_ENTRIES) continue;
        if (count >= cap) {
            int ncap = cap ? cap * 2 : 64;
            struct entry *grown = realloc(list, (size_t)ncap * sizeof(*list));
            if (!grown) break;
            list = grown;
            cap = ncap;
        }
        e = &list[count];
        memset(e, 0, sizeof(*e));
        copy_str(e->name, sizeof(e->name), de->d_name);
        e->is_dir = de->d_type == DT_DIR;
        e->is_reg = de->d_type == DT_REG;
        if (join_path(full, sizeof(full), path, de->d_name) == 0 &&
            stat(full, &st) == 0) {
            e->is_dir = S_ISDIR(st.st_mode);
            e->is_reg = S_ISREG(st.st_mode);
            e->size = (unsigned long)st.st_size;
        }
        e->kind = classify(e->name, e->is_dir);
        count++;
    }
    closedir(dir);
    if (count > 1) {
        int skip = is_root ? 0 : 1;
        if (count - skip > 1)
            qsort(list + skip, (size_t)(count - skip), sizeof(*list),
                  compare_entries);
    }
    *out = list;
    *out_count = count;
    return 0;
}

static int has_scrollbar(void) {
    return entry_count > visible_rows;
}

static int max_scroll(void) {
    int m = entry_count - visible_rows;
    return m > 0 ? m : 0;
}

static void clamp_scroll(void) {
    if (scroll_top > max_scroll()) scroll_top = max_scroll();
    if (scroll_top < 0) scroll_top = 0;
}

static void ensure_visible(void) {
    if (selected < 0) return;
    if (selected < scroll_top) scroll_top = selected;
    if (selected >= scroll_top + visible_rows)
        scroll_top = selected - visible_rows + 1;
    clamp_scroll();
}

static void draw_status(void) {
    gui_fill_rect(gui, win, 0, win_h - 34, win_w, 34, COL_BG);
    gui_text(gui, win, 14, win_h - 26, 1, COL_MUTED, status_text);
}

static void set_status(const char *text) {
    copy_str(status_text, sizeof(status_text), text);
    draw_status();
}

static void default_status(void) {
    char line[160];
    int items = entry_count;
    if (items > 0 && strcmp(entries[0].name, "..") == 0) items--;
    if (items == 1)
        snprintf(line, sizeof(line), "1 item in %s", current_path);
    else
        snprintf(line, sizeof(line), "%d items in %s", items, current_path);
    if (strlen(line) > 76) {
        char short_line[160];
        snprintf(short_line, sizeof(short_line), "%d items", items);
        set_status(short_line);
    } else {
        set_status(line);
    }
}

static void draw_header(void) {
    int px = 264;
    int pw = win_w - px - 12;
    int max_chars = (pw - 20) / 8;
    char shown[APP_PATH_MAX];
    gui_fill_rect(gui, win, 0, 0, win_w, 56, COL_BG);
    gui_round_rect(gui, win, px, 10, pw, 32, 8, COL_PANEL, COL_BORDER);
    if ((int)strlen(current_path) <= max_chars) {
        copy_str(shown, sizeof(shown), current_path);
    } else {
        const char *tail = current_path + strlen(current_path) -
                           (size_t)(max_chars - 3);
        while ((*tail & 0xc0) == 0x80) tail++;
        snprintf(shown, sizeof(shown), "...%s", tail);
    }
    gui_text(gui, win, px + 10, 18, 1, COL_INK, shown);
}

static void draw_row(int slot) {
    int idx = scroll_top + slot;
    int y = list_y + 2 + slot * ROW_H;
    int row_w = list_w - 4 - (has_scrollbar() ? 12 : 0);
    struct entry *e;
    char shown[300];
    gui_color_t bg;
    if (idx < 0 || idx >= entry_count) {
        gui_fill_rect(gui, win, list_x + 2, y, row_w, ROW_H, COL_PANEL);
        return;
    }
    e = &entries[idx];
    bg = idx == selected ? COL_SEL : (idx % 2 ? COL_ALT : COL_PANEL);
    gui_fill_rect(gui, win, list_x + 2, y, row_w, ROW_H, bg);
    if (idx == selected)
        gui_fill_rect(gui, win, list_x + 2, y, 4, ROW_H, COL_ACCENT);
    if (gui_draw_image_file(gui, win, icon_path(e->kind), list_x + 12,
                            y + 4, 24, 24) < 0) {
        char initial[2];
        gui_round_rect(gui, win, list_x + 12, y + 4, 24, 24, 5,
                       e->is_dir ? GUI_RGB(250, 199, 95) : COL_BORDER,
                       COL_BORDER);
        initial[0] = e->name[0] ? e->name[0] : '?';
        initial[1] = 0;
        gui_text(gui, win, list_x + 20, y + 8, 1, COL_INK, initial);
    }
    {
        int name_x = list_x + 48;
        int name_max = (list_x + list_w - 110 - name_x) / 8;
        if ((int)strlen(e->name) <= name_max) {
            copy_str(shown, sizeof(shown), e->name);
        } else {
            size_t keep = (size_t)(name_max - 3);
            memcpy(shown, e->name, keep);
            while (keep > 0 && (shown[keep - 1] & 0xc0) == 0x80) keep--;
            if (keep > 0 && (shown[keep - 1] & 0xe0) == 0xc0) keep--;
            memcpy(shown + keep, "...", 4);
        }
        gui_text(gui, win, name_x, y + 8, 1, COL_INK, shown);
    }
    if (!e->is_dir) {
        char size_text[32];
        int sx;
        format_size(size_text, sizeof(size_text), e->size);
        sx = list_x + list_w - 24 - (has_scrollbar() ? 12 : 0) -
             (int)strlen(size_text) * 8;
        gui_text(gui, win, sx, y + 8, 1, COL_MUTED, size_text);
    }
}

static void draw_list(void) {
    gui_round_rect(gui, win, list_x, list_y, list_w, list_h, 8, COL_PANEL,
                   COL_BORDER);
    if (entry_count == 0) {
        gui_text(gui, win, list_x + 20, list_y + 20, 1, COL_MUTED,
                 "This folder is empty.");
        return;
    }
    for (int slot = 0; slot < visible_rows; slot++) draw_row(slot);
    if (has_scrollbar()) {
        int track_x = list_x + list_w - 12;
        int track_y = list_y + 6;
        int track_h = list_h - 12;
        int thumb_h = track_h * visible_rows / entry_count;
        int thumb_y;
        if (thumb_h < 24) thumb_h = 24;
        thumb_y = track_y + (track_h - thumb_h) * scroll_top / max_scroll();
        gui_round_rect(gui, win, track_x, track_y, 6, track_h, 3,
                       GUI_RGB(226, 232, 242), GUI_TRANSPARENT);
        gui_round_rect(gui, win, track_x, thumb_y, 6, thumb_h, 3,
                       GUI_RGB(150, 166, 190), GUI_TRANSPARENT);
    }
}

static void draw_all(void) {
    gui_clear(gui, win, COL_BG);
    draw_header();
    draw_list();
    draw_status();
}

static void create_buttons(void) {
    gui_button(gui, win, WIDGET_UP, 12, 10, 64, 32, "Up");
    gui_button(gui, win, WIDGET_HOME, 84, 10, 72, 32, "Home");
    gui_button(gui, win, WIDGET_REFRESH, 164, 10, 88, 32, "Refresh");
}

static void drop_widget_focus(int id) {
    gui_widget_remove(gui, win, id);
    if (id == WIDGET_UP) gui_button(gui, win, id, 12, 10, 64, 32, "Up");
    if (id == WIDGET_HOME) gui_button(gui, win, id, 84, 10, 72, 32, "Home");
    if (id == WIDGET_REFRESH)
        gui_button(gui, win, id, 164, 10, 88, 32, "Refresh");
}

static int navigate(const char *path, const char *keep_name) {
    struct entry *list = NULL;
    int count = 0;
    char clean[APP_PATH_MAX];
    size_t len;
    copy_str(clean, sizeof(clean), path);
    len = strlen(clean);
    while (len > 1 && clean[len - 1] == '/') clean[--len] = 0;
    if (clean[0] == 0) copy_str(clean, sizeof(clean), "/");
    if (load_dir(clean, &list, &count) < 0) {
        char line[160];
        snprintf(line, sizeof(line), "Cannot open %.70s: %s", clean,
                 strerror(errno));
        set_status(line);
        return -1;
    }
    free(entries);
    entries = list;
    entry_count = count;
    copy_str(current_path, sizeof(current_path), clean);
    selected = count > 0 ? 0 : -1;
    scroll_top = 0;
    if (keep_name) {
        for (int i = 0; i < count; i++) {
            if (strcmp(entries[i].name, keep_name) == 0) {
                selected = i;
                break;
            }
        }
    }
    ensure_visible();
    last_click_index = -1;
    draw_header();
    draw_list();
    default_status();
    return 0;
}

static void go_up(void) {
    char parent[APP_PATH_MAX];
    if (strcmp(current_path, "/") == 0) {
        set_status("Already at the root folder.");
        return;
    }
    parent_path(parent, sizeof(parent), current_path);
    navigate(parent, NULL);
}

static void go_home(void) {
    const char *home = getenv("HOME");
    navigate(home && home[0] ? home : "/", NULL);
}

static void refresh(void) {
    char keep[256] = "";
    if (selected >= 0 && selected < entry_count)
        copy_str(keep, sizeof(keep), entries[selected].name);
    navigate(current_path, keep[0] ? keep : NULL);
}

static void launch(const char *app, const char *path, const char *name) {
    pid_t pid;
    if (access(app, X_OK) < 0) {
        char line[160];
        snprintf(line, sizeof(line), "App not installed: %s", app);
        set_status(line);
        return;
    }
    pid = fork();
    char line[160];
    if (pid < 0) {
        snprintf(line, sizeof(line), "Cannot start %s: %s", app,
                 strerror(errno));
        set_status(line);
        return;
    }
    if (pid == 0) {
        char *args[3];
        int fd = gui_fd(gui);
        if (fd >= 0) close(fd);
        args[0] = (char *)app;
        args[1] = (char *)path;
        args[2] = NULL;
        execv(app, args);
        _exit(127);
    }
    snprintf(line, sizeof(line), "Opened %.100s", name);
    set_status(line);
}

static int looks_like_text(const char *path) {
    FILE *f = fopen(path, "rb");
    unsigned char buf[512];
    size_t n;
    size_t bad = 0;
    if (!f) return 0;
    n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    if (n == 0) return 1;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = buf[i];
        if (c == 0) return 0;
        if ((c < 9 || (c > 13 && c < 32) || c == 127) && c != 27) bad++;
    }
    return bad * 10 <= n;
}

static void open_entry(int idx) {
    struct entry *e;
    char full[APP_PATH_MAX];
    const char *ext;
    if (idx < 0 || idx >= entry_count) return;
    e = &entries[idx];
    if (strcmp(e->name, "..") == 0) {
        go_up();
        return;
    }
    if (join_path(full, sizeof(full), current_path, e->name) < 0) {
        set_status("Path is too long to open.");
        return;
    }
    if (e->is_dir) {
        navigate(full, NULL);
        return;
    }
    if (!e->is_reg) {
        char line[160];
        snprintf(line, sizeof(line), "No app for this file: %.90s", e->name);
        set_status(line);
        return;
    }
    ext = extension_of(e->name);
    if (strcasecmp(ext, "jpg") == 0 || strcasecmp(ext, "jpeg") == 0 ||
        strcasecmp(ext, "png") == 0) {
        launch("/usr/apps/image_viewer", full, e->name);
    } else if (e->kind == KIND_TEXT || looks_like_text(full)) {
        launch("/usr/apps/notes", full, e->name);
    } else {
        char line[160];
        snprintf(line, sizeof(line), "No app for this file: %.90s", e->name);
        set_status(line);
    }
}

static void move_selection(int idx) {
    int old = selected;
    int old_scroll = scroll_top;
    if (entry_count == 0) return;
    if (idx < 0) idx = 0;
    if (idx >= entry_count) idx = entry_count - 1;
    selected = idx;
    ensure_visible();
    if (scroll_top != old_scroll) {
        draw_list();
        return;
    }
    if (old >= scroll_top && old < scroll_top + visible_rows)
        draw_row(old - scroll_top);
    if (selected != old) draw_row(selected - scroll_top);
}

static int handle_key(struct gui_event *event) {
    int key = event->key;
    if (key == GUI_KEY_ESCAPE || key == 17) return 1;
    if (key == GUI_KEY_UP) move_selection(selected - 1);
    else if (key == GUI_KEY_DOWN) move_selection(selected + 1);
    else if (key == GUI_KEY_PAGE_UP) move_selection(selected - visible_rows);
    else if (key == GUI_KEY_PAGE_DOWN)
        move_selection(selected + visible_rows);
    else if (key == GUI_KEY_HOME) move_selection(0);
    else if (key == GUI_KEY_END) move_selection(entry_count - 1);
    else if (key == GUI_KEY_ENTER || key == GUI_KEY_RIGHT)
        open_entry(selected);
    else if (key == GUI_KEY_BACKSPACE || key == GUI_KEY_LEFT) go_up();
    else if (key == 18) refresh();
    return 0;
}

static void handle_mouse(struct gui_event *event) {
    if (event->wheel != 0) {
        int old = scroll_top;
        scroll_top -= event->wheel * 3;
        clamp_scroll();
        if (scroll_top != old) draw_list();
        return;
    }
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (!(event->buttons & GUI_MOUSE_LEFT)) return;
    if (event->x < list_x || event->x >= list_x + list_w) return;
    if (event->y < list_y + 2 ||
        event->y >= list_y + 2 + visible_rows * ROW_H)
        return;
    {
        int slot = (event->y - list_y - 2) / ROW_H;
        int idx = scroll_top + slot;
        long now = now_ms();
        if (idx < 0 || idx >= entry_count) return;
        if (idx == last_click_index && now - last_click_ms < 450) {
            last_click_index = -1;
            selected = idx;
            open_entry(idx);
            return;
        }
        last_click_index = idx;
        last_click_ms = now;
        move_selection(idx);
    }
}

int main(int argc, char **argv) {
    const char *start;
    const char *home;
    if (argc > 2) {
        fprintf(stderr, "usage: files [directory]\n");
        return 1;
    }
    signal(SIGCHLD, SIG_IGN);
    home = getenv("HOME");
    start = argc > 1 ? argv[1] : (home && home[0] ? home : "/");
    gui = gui_connect("files");
    if (!gui) {
        fprintf(stderr, "files: start the window manager first (ui)\n");
        return 1;
    }
    win = gui_create_window(gui, "Files", WIN_W, WIN_H, "files");
    if (win < 0) {
        fprintf(stderr, "files: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    list_w = win_w - 24;
    list_h = win_h - 96;
    visible_rows = (list_h - 4) / ROW_H;
    if (visible_rows < 1) visible_rows = 1;
    create_buttons();
    draw_all();
    if (navigate(start, NULL) < 0 && strcmp(start, "/") != 0) {
        char line[160];
        copy_str(line, sizeof(line), status_text);
        if (navigate("/", NULL) == 0) set_status(line);
    }
    gui_present(gui, win);
    for (;;) {
        struct gui_event event;
        int result = gui_wait_event(gui, &event);
        while (waitpid(-1, NULL, WNOHANG) > 0) {
        }
        if (result < 0) break;
        if (event.type == GUI_EV_CLOSE) break;
        if (event.type == GUI_EV_MOUSE && event.kind == GUI_MOUSE_MOVE &&
            event.wheel == 0)
            continue;
        if (event.type == GUI_EV_BUTTON) {
            if (event.widget == WIDGET_UP) go_up();
            else if (event.widget == WIDGET_HOME) go_home();
            else if (event.widget == WIDGET_REFRESH) refresh();
            drop_widget_focus(event.widget);
        } else if (event.type == GUI_EV_MOUSE) {
            handle_mouse(&event);
        } else if (event.type == GUI_EV_KEY) {
            if (handle_key(&event)) break;
        }
        gui_present(gui, win);
    }
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    free(entries);
    return 0;
}
