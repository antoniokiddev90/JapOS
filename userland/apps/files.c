#include <dirent.h>
#include <errno.h>
#include <ctype.h>
#include <fcntl.h>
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
#define WIDGET_NEW_FOLDER 4
#define WIDGET_NEW_FILE 5
#define WIDGET_COPY 6
#define WIDGET_CUT 7
#define WIDGET_PASTE 8
#define WIDGET_PATH 9
#define WIDGET_RENAME 10
#define WIDGET_DELETE 11
#define WIDGET_SEARCH 12
#define WIDGET_PROMPT_OK 20
#define WIDGET_PROMPT_CANCEL 21
#define PROMPT_NONE 0
#define PROMPT_DELETE 1
#define PROMPT_OVERWRITE 2
#define PROMPT_RENAME 3
#define PROMPT_NEW_FOLDER 4
#define PROMPT_NEW_FILE 5
#define PROMPT_SEARCH 6
#define MAX_TREE_DEPTH 32
#define MAX_TREE_ITEMS 10000
#define MAX_SEARCH_DEPTH 6
#define MAX_SEARCH_VISITED 20000
#define CLIP_MAX 8192
#define PASTE_MAX 64
#ifdef GUI_EV_DROP
#define HAVE_GUI_EXTRAS 1
#else
#define HAVE_GUI_EXTRAS 0
#endif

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
    char full[APP_PATH_MAX];
    int is_dir;
    int is_reg;
    int kind;
    unsigned long size;
};

struct button_def {
    int id;
    int x;
    int y;
    int w;
    const char *label;
};

static const struct button_def buttons[] = {
    {WIDGET_UP, 12, 10, 64, "Up"},
    {WIDGET_HOME, 84, 10, 72, "Home"},
    {WIDGET_REFRESH, 164, 10, 88, "Refresh"},
    {WIDGET_NEW_FOLDER, 12, 48, 76, "+ Folder"},
    {WIDGET_NEW_FILE, 94, 48, 60, "+ File"},
    {WIDGET_COPY, 160, 48, 52, "Copy"},
    {WIDGET_CUT, 218, 48, 44, "Cut"},
    {WIDGET_PASTE, 268, 48, 52, "Paste"},
    {WIDGET_PATH, 326, 48, 48, "Path"},
    {WIDGET_RENAME, 380, 48, 64, "Rename"},
    {WIDGET_DELETE, 450, 48, 64, "Delete"},
    {WIDGET_SEARCH, 520, 48, 64, "Search"},
};
#define BUTTON_COUNT ((int)(sizeof(buttons) / sizeof(buttons[0])))

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static int list_x = 12;
static int list_y = 92;
static int list_w = WIN_W - 24;
static int list_h = WIN_H - 130;
static int visible_rows = 11;

static char current_path[APP_PATH_MAX] = "/";
static struct entry *entries;
static int entry_count;
static int selected = -1;
static int scroll_top;
static char status_text[256] = "";
static int last_click_index = -1;
static long last_click_ms;
static int search_mode;
static char search_query[128];
static int prompt_kind;
static char prompt_title[64];
static char prompt_message[320];
static char prompt_input[256];
static char prompt_src[APP_PATH_MAX];
static char prompt_dst[APP_PATH_MAX];
static int prompt_move;
static int prompt_from_paste;
static char clip_files[CLIP_MAX];
static char clip_text[CLIP_MAX];
static int clip_cut;
static char paste_src[PASTE_MAX][APP_PATH_MAX];
static int paste_count;
static int paste_index;
static int paste_move;
static int paste_done;
static int press_index = -1;
static int press_x;
static int press_y;
static int drag_started;

static void draw_prompt(void);
static void refresh_view(void);
static void handle_button(int id);
static void process_paste_queue(void);
static int run_search(const char *query);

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
        parent_path(list[0].full, sizeof(list[0].full), path);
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
        if (join_path(e->full, sizeof(e->full), path, e->name) < 0)
            copy_str(e->full, sizeof(e->full), path);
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
    char line[256];
    if (search_mode) {
        int items = entry_count;
        if (items > 0 && strcmp(entries[0].name, "..") == 0) items--;
        snprintf(line, sizeof(line),
                 "%d result(s) for '%s' under %s - Esc exits search",
                 items, search_query, current_path);
        set_status(line);
        return;
    }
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
    gui_fill_rect(gui, win, 0, 0, win_w, 88, COL_BG);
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
    if (prompt_kind != PROMPT_NONE) draw_prompt();
}

static void create_buttons(void) {
    for (int i = 0; i < BUTTON_COUNT; i++)
        gui_button(gui, win, buttons[i].id, buttons[i].x, buttons[i].y,
                   buttons[i].w, 32, buttons[i].label);
}

static void drop_widget_focus(int id) {
    gui_widget_remove(gui, win, id);
    for (int i = 0; i < BUTTON_COUNT; i++) {
        if (buttons[i].id == id)
            gui_button(gui, win, id, buttons[i].x, buttons[i].y,
                       buttons[i].w, 32, buttons[i].label);
    }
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
    search_mode = 0;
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
        if (search_mode) {
            search_mode = 0;
            refresh();
        } else {
            go_up();
        }
        return;
    }
    copy_str(full, sizeof(full), e->full);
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


static void notify_user(const char *title, const char *body, int urgency) {
#if HAVE_GUI_EXTRAS
    gui_notify(gui, title, body, urgency);
#else
    (void)title;
    (void)body;
    (void)urgency;
#endif
}

static void error_status(const char *action, const char *path) {
    char line[256];
    snprintf(line, sizeof(line), "%s failed for %.80s: %s", action, path,
             strerror(errno));
    set_status(line);
    notify_user("Files", line, 2);
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int path_is_inside(const char *path, const char *dir) {
    size_t len = strlen(dir);
    if (strcmp(dir, "/") == 0) return path[0] == '/' && path[1] != 0;
    return strncmp(path, dir, len) == 0 && path[len] == '/';
}

static struct entry *selected_entry(void) {
    if (selected < 0 || selected >= entry_count) return NULL;
    if (strcmp(entries[selected].name, "..") == 0) return NULL;
    return &entries[selected];
}

static int valid_name(const char *name) {
    if (!name[0]) return 0;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 0;
    if (strchr(name, '/')) return 0;
    if (strlen(name) >= 255) return 0;
    return 1;
}

static void prompt_close(void) {
    if (prompt_kind == PROMPT_NONE) return;
    prompt_kind = PROMPT_NONE;
    gui_widget_remove(gui, win, WIDGET_PROMPT_OK);
    gui_widget_remove(gui, win, WIDGET_PROMPT_CANCEL);
    draw_all();
}

static void prompt_open(int kind, const char *title, const char *message,
                        const char *initial) {
    prompt_kind = kind;
    copy_str(prompt_title, sizeof(prompt_title), title);
    copy_str(prompt_message, sizeof(prompt_message), message);
    copy_str(prompt_input, sizeof(prompt_input), initial ? initial : "");
    gui_button(gui, win, WIDGET_PROMPT_OK, win_w / 2 - 116, win_h / 2 + 52,
               104, 32, "OK");
    gui_button(gui, win, WIDGET_PROMPT_CANCEL, win_w / 2 + 12,
               win_h / 2 + 52, 104, 32, "Cancel");
    draw_prompt();
}

static void draw_prompt(void) {
    int w = 460;
    int h = 196;
    int x = (win_w - w) / 2;
    int y = (win_h - h) / 2;
    char line[96];
    int pos = 0;
    int row = 0;
    if (w > win_w - 24) w = win_w - 24;
    gui_round_rect(gui, win, x, y, w, h, 10, COL_PANEL, COL_ACCENT);
    gui_text(gui, win, x + 18, y + 14, 1, COL_INK, prompt_title);
    while (prompt_message[pos] && row < 3) {
        int take = 0;
        int last_space = -1;
        while (prompt_message[pos + take] && take < 52) {
            if (prompt_message[pos + take] == ' ') last_space = take;
            take++;
        }
        if (prompt_message[pos + take] && last_space > 20) take = last_space;
        memcpy(line, prompt_message + pos, (size_t)take);
        line[take] = 0;
        gui_text(gui, win, x + 18, y + 40 + row * 18, 1, COL_MUTED, line);
        pos += take;
        while (prompt_message[pos] == ' ') pos++;
        row++;
    }
    if (prompt_kind == PROMPT_RENAME || prompt_kind == PROMPT_NEW_FOLDER ||
        prompt_kind == PROMPT_NEW_FILE || prompt_kind == PROMPT_SEARCH ||
        prompt_kind == PROMPT_DELETE) {
        char shown[64];
        size_t len = strlen(prompt_input);
        const char *tail = prompt_input;
        if (len > 48) tail = prompt_input + len - 48;
        snprintf(shown, sizeof(shown), "%s_", tail);
        gui_round_rect(gui, win, x + 18, y + 102, w - 36, 32, 6, COL_ALT,
                       COL_BORDER);
        gui_text(gui, win, x + 28, y + 110, 1, COL_INK, shown);
    }
}

static int copy_regular(const char *src, const char *dst, mode_t mode) {
    int in = open(src, O_RDONLY);
    int out;
    char buf[8192];
    if (in < 0) return -1;
    out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, mode & 0777);
    if (out < 0) {
        int saved = errno;
        close(in);
        errno = saved;
        return -1;
    }
    for (;;) {
        ssize_t got = read(in, buf, sizeof(buf));
        ssize_t done = 0;
        if (got < 0) {
            if (errno == EINTR) continue;
            goto fail;
        }
        if (got == 0) break;
        while (done < got) {
            ssize_t wrote = write(out, buf + done, (size_t)(got - done));
            if (wrote < 0) {
                if (errno == EINTR) continue;
                goto fail;
            }
            done += wrote;
        }
    }
    if (close(in) < 0) {
        int saved = errno;
        close(out);
        unlink(dst);
        errno = saved;
        return -1;
    }
    if (close(out) < 0) {
        int saved = errno;
        unlink(dst);
        errno = saved;
        return -1;
    }
    chmod(dst, mode & 0777);
    return 0;
fail:
    {
        int saved = errno;
        close(in);
        close(out);
        unlink(dst);
        errno = saved;
        return -1;
    }
}

static int copy_tree(const char *src, const char *dst, int depth,
                     int *budget) {
    struct stat st;
    if (depth > MAX_TREE_DEPTH) {
        errno = ELOOP;
        return -1;
    }
    if (--(*budget) < 0) {
        errno = ENOSPC;
        return -1;
    }
    if (lstat(src, &st) < 0) return -1;
    if (S_ISLNK(st.st_mode)) {
        char target[APP_PATH_MAX];
        ssize_t len = readlink(src, target, sizeof(target) - 1);
        if (len < 0) return -1;
        target[len] = 0;
        unlink(dst);
        return symlink(target, dst);
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *dir;
        struct dirent *de;
        if (mkdir(dst, st.st_mode & 0777) < 0 && errno != EEXIST) return -1;
        dir = opendir(src);
        if (!dir) return -1;
        while ((de = readdir(dir)) != NULL) {
            char child_src[APP_PATH_MAX];
            char child_dst[APP_PATH_MAX];
            if (strcmp(de->d_name, ".") == 0 ||
                strcmp(de->d_name, "..") == 0)
                continue;
            if (join_path(child_src, sizeof(child_src), src, de->d_name) < 0 ||
                join_path(child_dst, sizeof(child_dst), dst, de->d_name) < 0) {
                closedir(dir);
                errno = ENAMETOOLONG;
                return -1;
            }
            if (copy_tree(child_src, child_dst, depth + 1, budget) < 0) {
                int saved = errno;
                closedir(dir);
                errno = saved;
                return -1;
            }
        }
        closedir(dir);
        chmod(dst, st.st_mode & 0777);
        return 0;
    }
    if (S_ISREG(st.st_mode)) return copy_regular(src, dst, st.st_mode);
    errno = EINVAL;
    return -1;
}

static int delete_tree(const char *path, int depth, int *budget) {
    struct stat st;
    if (depth > MAX_TREE_DEPTH) {
        errno = ELOOP;
        return -1;
    }
    if (--(*budget) < 0) {
        errno = ENOSPC;
        return -1;
    }
    if (lstat(path, &st) < 0) return -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *dir = opendir(path);
        struct dirent *de;
        if (!dir) return -1;
        while ((de = readdir(dir)) != NULL) {
            char child[APP_PATH_MAX];
            if (strcmp(de->d_name, ".") == 0 ||
                strcmp(de->d_name, "..") == 0)
                continue;
            if (join_path(child, sizeof(child), path, de->d_name) < 0) {
                closedir(dir);
                errno = ENAMETOOLONG;
                return -1;
            }
            if (delete_tree(child, depth + 1, budget) < 0) {
                int saved = errno;
                closedir(dir);
                errno = saved;
                return -1;
            }
        }
        closedir(dir);
        return rmdir(path);
    }
    return unlink(path);
}

static int count_tree(const char *path, int depth, int limit) {
    struct stat st;
    int total = 1;
    if (depth > MAX_TREE_DEPTH || limit <= 0) return total;
    if (lstat(path, &st) < 0 || !S_ISDIR(st.st_mode)) return total;
    DIR *dir = opendir(path);
    struct dirent *de;
    if (!dir) return total;
    while ((de = readdir(dir)) != NULL && total < limit) {
        char child[APP_PATH_MAX];
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        if (join_path(child, sizeof(child), path, de->d_name) == 0)
            total += count_tree(child, depth + 1, limit - total);
    }
    closedir(dir);
    return total;
}

static int do_copy_or_move(const char *src, const char *dst, int move,
                           int overwrite_ok) {
    struct stat src_st;
    struct stat dst_st;
    int budget = MAX_TREE_ITEMS;
    if (strcmp(src, dst) == 0) {
        errno = EINVAL;
        return -1;
    }
    if (lstat(src, &src_st) < 0) return -1;
    if (S_ISDIR(src_st.st_mode) && path_is_inside(dst, src)) {
        errno = EINVAL;
        return -1;
    }
    if (lstat(dst, &dst_st) == 0) {
        if (!overwrite_ok) return 1;
        if (S_ISDIR(dst_st.st_mode) && !S_ISDIR(src_st.st_mode)) {
            errno = EISDIR;
            return -1;
        }
        if (!S_ISDIR(dst_st.st_mode) && S_ISDIR(src_st.st_mode)) {
            if (unlink(dst) < 0) return -1;
        }
        if (!S_ISDIR(dst_st.st_mode) && !S_ISDIR(src_st.st_mode) && move) {
            if (unlink(dst) < 0) return -1;
        }
    }
    if (move) {
        if (rename(src, dst) == 0) return 0;
        if (errno != EXDEV &&
            !(S_ISDIR(src_st.st_mode) && lstat(dst, &dst_st) == 0 &&
              S_ISDIR(dst_st.st_mode) &&
              (errno == EEXIST || errno == ENOTEMPTY)))
            return -1;
        if (copy_tree(src, dst, 0, &budget) < 0) return -1;
        budget = MAX_TREE_ITEMS;
        if (delete_tree(src, 0, &budget) < 0) return -1;
        return 0;
    }
    return copy_tree(src, dst, 0, &budget);
}

static void unique_dst(char *dst, size_t cap, const char *dir,
                       const char *name) {
    char candidate[320];
    struct stat st;
    const char *ext = extension_of(name);
    char stem[256];
    size_t stem_len;
    if (join_path(dst, cap, dir, name) < 0) return;
    if (lstat(dst, &st) < 0) return;
    stem_len = ext[0] ? (size_t)(ext - name - 1) : strlen(name);
    if (stem_len >= sizeof(stem)) stem_len = sizeof(stem) - 1;
    memcpy(stem, name, stem_len);
    stem[stem_len] = 0;
    for (int i = 1; i < 1000; i++) {
        if (i == 1) {
            if (ext[0])
                snprintf(candidate, sizeof(candidate), "%s copy.%s", stem,
                         ext);
            else
                snprintf(candidate, sizeof(candidate), "%s copy", stem);
        } else {
            if (ext[0])
                snprintf(candidate, sizeof(candidate), "%s copy %d.%s",
                         stem, i, ext);
            else
                snprintf(candidate, sizeof(candidate), "%s copy %d", stem,
                         i);
        }
        if (join_path(dst, cap, dir, candidate) < 0) return;
        if (lstat(dst, &st) < 0) return;
    }
}

static void finish_paste(void) {
    char line[160];
    paste_count = 0;
    paste_index = 0;
    if (paste_done > 0) {
        snprintf(line, sizeof(line), "%s %d item(s) into %s",
                 paste_move ? "Moved" : "Copied", paste_done, current_path);
        refresh_view();
        set_status(line);
        notify_user("Files", line, 1);
    } else {
        refresh_view();
    }
    paste_done = 0;
    paste_move = 0;
}

static void process_paste_queue(void) {
    while (paste_index < paste_count) {
        const char *src = paste_src[paste_index];
        char dst[APP_PATH_MAX];
        char parent[APP_PATH_MAX];
        int result;
        parent_path(parent, sizeof(parent), src);
        if (paste_move && strcmp(parent, current_path) == 0) {
            set_status("Item is already in this folder.");
            paste_index++;
            continue;
        }
        if (join_path(dst, sizeof(dst), current_path, base_name(src)) < 0) {
            set_status("Destination path is too long.");
            paste_index++;
            continue;
        }
        if (!paste_move && strcmp(src, dst) == 0)
            unique_dst(dst, sizeof(dst), current_path, base_name(src));
        result = do_copy_or_move(src, dst, paste_move, 0);
        if (result == 1) {
            char message[320];
            copy_str(prompt_src, sizeof(prompt_src), src);
            copy_str(prompt_dst, sizeof(prompt_dst), dst);
            prompt_move = paste_move;
            prompt_from_paste = 1;
            snprintf(message, sizeof(message),
                     "%.80s already exists here. Overwrite it? "
                     "Folders are merged and same-name files replaced.",
                     base_name(dst));
            prompt_open(PROMPT_OVERWRITE, "Overwrite?", message, "");
            return;
        }
        if (result < 0) {
            error_status(paste_move ? "Move" : "Copy", src);
        } else {
            paste_done++;
        }
        paste_index++;
    }
    finish_paste();
}

static void queue_paths(const char *paths, int move) {
    const char *p = paths;
    paste_count = 0;
    paste_index = 0;
    paste_done = 0;
    paste_move = move;
    while (*p && paste_count < PASTE_MAX) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' '))
            len--;
        if (len > 0 && len < APP_PATH_MAX) {
            memcpy(paste_src[paste_count], p, len);
            paste_src[paste_count][len] = 0;
            paste_count++;
        }
        if (!end) break;
        p = end + 1;
    }
    if (paste_count == 0) {
        set_status("Nothing to paste.");
        return;
    }
    process_paste_queue();
}

static int all_paths_exist(const char *text) {
    const char *p = text;
    int any = 0;
    if (!text[0]) return 0;
    while (*p) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        char path[APP_PATH_MAX];
        struct stat st;
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' '))
            len--;
        if (len == 0 || len >= sizeof(path) || p[0] != '/') return 0;
        memcpy(path, p, len);
        path[len] = 0;
        if (lstat(path, &st) < 0) return 0;
        any = 1;
        if (!end) break;
        p = end + 1;
    }
    return any;
}

static void create_text_file(const char *preferred, const char *text) {
    char dst[APP_PATH_MAX];
    int fd;
    size_t len = strlen(text);
    size_t done = 0;
    unique_dst(dst, sizeof(dst), current_path, preferred);
    fd = open(dst, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        error_status("Create file", dst);
        return;
    }
    while (done < len) {
        ssize_t wrote = write(fd, text + done, len - done);
        if (wrote < 0) {
            if (errno == EINTR) continue;
            break;
        }
        done += (size_t)wrote;
    }
    if (close(fd) < 0 || done < len) {
        error_status("Write file", dst);
        return;
    }
    refresh_view();
    {
        char line[256];
        snprintf(line, sizeof(line), "Created %.120s", dst);
        set_status(line);
        notify_user("Files", line, 1);
    }
}

static void clipboard_copy(int cut) {
    struct entry *e = selected_entry();
    char line[256];
    if (!e) {
        set_status("Select a file or folder first.");
        return;
    }
    copy_str(clip_files, sizeof(clip_files), e->full);
    clip_cut = cut;
#if HAVE_GUI_EXTRAS
    gui_clipboard_set_files(gui, e->full);
#endif
    snprintf(line, sizeof(line), "%s %.100s - paste with Ctrl+V",
             cut ? "Cut" : "Copied", e->name);
    set_status(line);
}

static void clipboard_copy_path(void) {
    struct entry *e = selected_entry();
    if (!e) {
        set_status("Select a file or folder first.");
        return;
    }
    copy_str(clip_text, sizeof(clip_text), e->full);
#if HAVE_GUI_EXTRAS
    gui_clipboard_set_text(gui, e->full);
#endif
    set_status("Copied path as text.");
}

static void clipboard_paste(void) {
#if HAVE_GUI_EXTRAS
    {
        char *got = gui_clipboard_get_files(gui);
        if (got && got[0] && all_paths_exist(got)) {
            int move = clip_cut && strcmp(got, clip_files) == 0;
            queue_paths(got, move);
            free(got);
            if (move) {
                clip_files[0] = 0;
                clip_cut = 0;
            }
            return;
        }
        free(got);
        got = gui_clipboard_get_text(gui);
        if (got && got[0]) {
            if (all_paths_exist(got))
                queue_paths(got, 0);
            else
                create_text_file("pasted.txt", got);
            free(got);
            return;
        }
        free(got);
    }
#endif
    if (clip_files[0]) {
        int move = clip_cut;
        queue_paths(clip_files, move);
        if (move) {
            clip_files[0] = 0;
            clip_cut = 0;
        }
        return;
    }
    if (clip_text[0]) {
        if (all_paths_exist(clip_text))
            queue_paths(clip_text, 0);
        else
            create_text_file("pasted.txt", clip_text);
        return;
    }
    set_status("Clipboard is empty.");
}

static void ask_delete(void) {
    struct entry *e = selected_entry();
    char message[320];
    int count;
    if (!e) {
        set_status("Select a file or folder first.");
        return;
    }
    if (strcmp(e->full, "/") == 0 || strcmp(e->full, current_path) == 0 ||
        path_is_inside(current_path, e->full)) {
        set_status("Refusing to delete this folder.");
        return;
    }
    copy_str(prompt_src, sizeof(prompt_src), e->full);
    count = e->is_dir ? count_tree(e->full, 0, MAX_TREE_ITEMS + 1) : 1;
    if (e->is_dir && count > 1) {
        snprintf(message, sizeof(message),
                 "Folder %.60s is not empty (%d items). Recursive delete "
                 "is permanent. Type DELETE below, then press OK.",
                 e->name, count);
    } else {
        snprintf(message, sizeof(message),
                 "Delete %.80s permanently? Press OK to confirm, "
                 "Cancel to keep it.",
                 e->name);
    }
    prompt_open(PROMPT_DELETE, "Delete?", message, "");
}

static void ask_rename(void) {
    struct entry *e = selected_entry();
    if (!e) {
        set_status("Select a file or folder first.");
        return;
    }
    copy_str(prompt_src, sizeof(prompt_src), e->full);
    prompt_open(PROMPT_RENAME, "Rename",
                "Type the new name. It must not contain a slash.",
                base_name(e->full));
}

static int contains_ci(const char *text, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return 1;
    for (const char *p = text; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) ==
                   tolower((unsigned char)needle[i]))
            i++;
        if (i == nlen) return 1;
    }
    return 0;
}

static void search_walk(const char *dir, const char *prefix,
                        const char *query, int depth, int *visited,
                        struct entry **list, int *count, int *cap) {
    DIR *handle;
    struct dirent *de;
    if (depth > MAX_SEARCH_DEPTH || *count >= MAX_ENTRIES) return;
    handle = opendir(dir);
    if (!handle) return;
    while ((de = readdir(handle)) != NULL) {
        char full[APP_PATH_MAX];
        char rel[APP_PATH_MAX];
        struct stat st;
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        if (++(*visited) > MAX_SEARCH_VISITED) break;
        if (join_path(full, sizeof(full), dir, de->d_name) < 0) continue;
        if (prefix[0])
            join_path(rel, sizeof(rel), prefix, de->d_name);
        else
            copy_str(rel, sizeof(rel), de->d_name);
        if (lstat(full, &st) < 0) continue;
        if (contains_ci(de->d_name, query) && *count < MAX_ENTRIES) {
            struct entry *e;
            if (*count >= *cap) {
                int ncap = *cap ? *cap * 2 : 64;
                struct entry *grown =
                    realloc(*list, (size_t)ncap * sizeof(*grown));
                if (!grown) break;
                *list = grown;
                *cap = ncap;
            }
            e = &(*list)[*count];
            memset(e, 0, sizeof(*e));
            copy_str(e->name, sizeof(e->name), rel);
            copy_str(e->full, sizeof(e->full), full);
            e->is_dir = S_ISDIR(st.st_mode);
            e->is_reg = S_ISREG(st.st_mode);
            e->size = (unsigned long)st.st_size;
            e->kind = classify(de->d_name, e->is_dir);
            (*count)++;
        }
        if (S_ISDIR(st.st_mode))
            search_walk(full, rel, query, depth + 1, visited, list, count,
                        cap);
        if (*count >= MAX_ENTRIES) break;
    }
    closedir(handle);
}

static int run_search(const char *query) {
    struct entry *list = NULL;
    int count = 0;
    int cap = 64;
    int visited = 0;
    list = malloc((size_t)cap * sizeof(*list));
    if (!list) {
        set_status("Search failed: out of memory.");
        return -1;
    }
    memset(&list[0], 0, sizeof(list[0]));
    copy_str(list[0].name, sizeof(list[0].name), "..");
    copy_str(list[0].full, sizeof(list[0].full), current_path);
    list[0].is_dir = 1;
    list[0].kind = KIND_FOLDER;
    count = 1;
    copy_str(search_query, sizeof(search_query), query);
    search_walk(current_path, "", query, 0, &visited, &list, &count, &cap);
    if (count > 2)
        qsort(list + 1, (size_t)(count - 1), sizeof(*list),
              compare_entries);
    free(entries);
    entries = list;
    entry_count = count;
    search_mode = 1;
    selected = count > 1 ? 1 : 0;
    scroll_top = 0;
    ensure_visible();
    draw_header();
    draw_list();
    default_status();
    if (visited > MAX_SEARCH_VISITED)
        set_status("Search stopped at the visit limit; results are partial.");
    return 0;
}

static void refresh_view(void) {
    if (search_mode)
        run_search(search_query);
    else
        refresh();
}

static void prompt_accept(void) {
    int kind = prompt_kind;
    char input[256];
    char src[APP_PATH_MAX];
    char dst[APP_PATH_MAX];
    copy_str(input, sizeof(input), prompt_input);
    copy_str(src, sizeof(src), prompt_src);
    copy_str(dst, sizeof(dst), prompt_dst);
    if (kind == PROMPT_DELETE) {
        struct stat st;
        int budget = MAX_TREE_ITEMS;
        int count = 1;
        if (lstat(src, &st) == 0 && S_ISDIR(st.st_mode))
            count = count_tree(src, 0, MAX_TREE_ITEMS + 1);
        if (count > 1 && strcmp(input, "DELETE") != 0) {
            set_status("Type DELETE to confirm recursive delete.");
            draw_prompt();
            return;
        }
        prompt_close();
        if (delete_tree(src, 0, &budget) < 0) {
            error_status("Delete", src);
            refresh_view();
            return;
        }
        refresh_view();
        {
            char line[256];
            snprintf(line, sizeof(line), "Deleted %.120s", src);
            set_status(line);
            notify_user("Files", line, 1);
        }
        return;
    }
    if (kind == PROMPT_OVERWRITE) {
        int move = prompt_move;
        int from_paste = prompt_from_paste;
        int result;
        prompt_close();
        result = do_copy_or_move(src, dst, move, 1);
        if (result < 0) {
            error_status(move ? "Move" : "Copy", src);
        } else if (from_paste) {
            paste_done++;
        }
        if (from_paste) {
            paste_index++;
            process_paste_queue();
        } else {
            refresh_view();
        }
        return;
    }
    if (kind == PROMPT_RENAME) {
        char parent[APP_PATH_MAX];
        struct stat st;
        if (!valid_name(input)) {
            set_status("Invalid name: use one name without a slash.");
            draw_prompt();
            return;
        }
        parent_path(parent, sizeof(parent), src);
        if (join_path(dst, sizeof(dst), parent, input) < 0) {
            set_status("New path is too long.");
            draw_prompt();
            return;
        }
        if (strcmp(src, dst) == 0) {
            prompt_close();
            return;
        }
        if (lstat(dst, &st) == 0) {
            struct stat src_st;
            if (S_ISDIR(st.st_mode) ||
                (lstat(src, &src_st) == 0 && S_ISDIR(src_st.st_mode))) {
                set_status("That name is taken by a folder or for a folder.");
                draw_prompt();
                return;
            }
            copy_str(prompt_src, sizeof(prompt_src), src);
            copy_str(prompt_dst, sizeof(prompt_dst), dst);
            prompt_move = 1;
            prompt_from_paste = 0;
            prompt_close();
            prompt_open(PROMPT_OVERWRITE, "Overwrite?",
                        "A file with that name already exists. "
                        "Overwrite it?",
                        "");
            return;
        }
        prompt_close();
        if (rename(src, dst) < 0) {
            error_status("Rename", src);
            refresh_view();
            return;
        }
        refresh_view();
        set_status("Renamed.");
        return;
    }
    if (kind == PROMPT_NEW_FOLDER || kind == PROMPT_NEW_FILE) {
        if (!valid_name(input)) {
            set_status("Invalid name: use one name without a slash.");
            draw_prompt();
            return;
        }
        if (join_path(dst, sizeof(dst), current_path, input) < 0) {
            set_status("Path is too long.");
            draw_prompt();
            return;
        }
        prompt_close();
        if (kind == PROMPT_NEW_FOLDER) {
            if (mkdir(dst, 0755) < 0) {
                error_status("Create folder", dst);
                return;
            }
        } else {
            int fd = open(dst, O_WRONLY | O_CREAT | O_EXCL, 0644);
            if (fd < 0) {
                error_status("Create file", dst);
                return;
            }
            close(fd);
        }
        refresh_view();
        set_status(kind == PROMPT_NEW_FOLDER ? "Folder created."
                                              : "File created.");
        return;
    }
    if (kind == PROMPT_SEARCH) {
        if (!input[0]) {
            set_status("Type something to search for.");
            draw_prompt();
            return;
        }
        prompt_close();
        run_search(input);
        return;
    }
    prompt_close();
}

static void prompt_cancel(void) {
    int kind = prompt_kind;
    prompt_close();
    if (kind == PROMPT_OVERWRITE && prompt_from_paste) {
        paste_index++;
        process_paste_queue();
    } else {
        set_status("Cancelled.");
    }
}

static void prompt_key(struct gui_event *event) {
    int key = event->key;
    size_t len = strlen(prompt_input);
    if (key == GUI_KEY_ENTER) {
        prompt_accept();
    } else if (key == GUI_KEY_ESCAPE) {
        prompt_cancel();
    } else if (key == GUI_KEY_BACKSPACE) {
        if (len > 0) {
            len--;
            while (len > 0 && (prompt_input[len] & 0xc0) == 0x80) len--;
            prompt_input[len] = 0;
            draw_prompt();
        }
    } else if (event->kind == 1 && key >= 32 && key != 127 &&
               len + 4 < sizeof(prompt_input)) {
        if (key < 0x80) {
            prompt_input[len] = (char)key;
            prompt_input[len + 1] = 0;
        } else if (key < 0x800) {
            prompt_input[len] = (char)(0xc0 | (key >> 6));
            prompt_input[len + 1] = (char)(0x80 | (key & 0x3f));
            prompt_input[len + 2] = 0;
        } else if (key < 0x10000) {
            prompt_input[len] = (char)(0xe0 | (key >> 12));
            prompt_input[len + 1] = (char)(0x80 | ((key >> 6) & 0x3f));
            prompt_input[len + 2] = (char)(0x80 | (key & 0x3f));
            prompt_input[len + 3] = 0;
        } else {
            prompt_input[len] = (char)(0xf0 | (key >> 18));
            prompt_input[len + 1] = (char)(0x80 | ((key >> 12) & 0x3f));
            prompt_input[len + 2] = (char)(0x80 | ((key >> 6) & 0x3f));
            prompt_input[len + 3] = (char)(0x80 | (key & 0x3f));
            prompt_input[len + 4] = 0;
        }
        draw_prompt();
    }
}

static void handle_button(int id) {
    if (id == WIDGET_PROMPT_OK) {
        prompt_accept();
        return;
    }
    if (id == WIDGET_PROMPT_CANCEL) {
        prompt_cancel();
        return;
    }
    if (prompt_kind != PROMPT_NONE) {
        drop_widget_focus(id);
        return;
    }
    if (id == WIDGET_UP) go_up();
    else if (id == WIDGET_HOME) go_home();
    else if (id == WIDGET_REFRESH) refresh_view();
    else if (id == WIDGET_NEW_FOLDER)
        prompt_open(PROMPT_NEW_FOLDER, "New folder",
                    "Type a name for the new folder.", "New Folder");
    else if (id == WIDGET_NEW_FILE)
        prompt_open(PROMPT_NEW_FILE, "New file",
                    "Type a name for the new empty file.", "untitled.txt");
    else if (id == WIDGET_COPY) clipboard_copy(0);
    else if (id == WIDGET_CUT) clipboard_copy(1);
    else if (id == WIDGET_PASTE) clipboard_paste();
    else if (id == WIDGET_PATH) clipboard_copy_path();
    else if (id == WIDGET_RENAME) ask_rename();
    else if (id == WIDGET_DELETE) ask_delete();
    else if (id == WIDGET_SEARCH)
        prompt_open(PROMPT_SEARCH, "Search",
                    "Find names under this folder, up to 6 levels deep.",
                    search_query);
    drop_widget_focus(id);
}

static void handle_drop_data(const char *data, int format, int action) {
    if (!data[0]) return;
#if HAVE_GUI_EXTRAS
    if (format == GUI_CLIPBOARD_FILES && all_paths_exist(data)) {
        queue_paths(data, action == GUI_DRAG_MOVE);
        return;
    }
#else
    (void)format;
    (void)action;
#endif
    create_text_file("dropped.txt", data);
}

static int handle_key(struct gui_event *event) {
    int key = event->key;
    if (prompt_kind != PROMPT_NONE) {
        prompt_key(event);
        return 0;
    }
    if (key == 17) return 1;
    if (key == GUI_KEY_ESCAPE) {
        if (search_mode) {
            search_mode = 0;
            refresh();
            return 0;
        }
        return 1;
    }
    if (key == 3) clipboard_copy(0);
    else if (key == 24) clipboard_copy(1);
    else if (key == 22) clipboard_paste();
    else if (key == 6)
        prompt_open(PROMPT_SEARCH, "Search",
                    "Find names under this folder, up to 6 levels deep.",
                    search_query);
    else if (key == 14)
        prompt_open(PROMPT_NEW_FOLDER, "New folder",
                    "Type a name for the new folder.", "New Folder");
    else if (key == 5) ask_rename();
    else if (key == GUI_KEY_DELETE) ask_delete();
#ifdef GUI_KEY_F2
    else if (key == GUI_KEY_F2) ask_rename();
#endif
    else if (key == GUI_KEY_UP) move_selection(selected - 1);
    else if (key == GUI_KEY_DOWN) move_selection(selected + 1);
    else if (key == GUI_KEY_PAGE_UP) move_selection(selected - visible_rows);
    else if (key == GUI_KEY_PAGE_DOWN)
        move_selection(selected + visible_rows);
    else if (key == GUI_KEY_HOME) move_selection(0);
    else if (key == GUI_KEY_END) move_selection(entry_count - 1);
    else if (key == GUI_KEY_ENTER || key == GUI_KEY_RIGHT)
        open_entry(selected);
    else if (key == GUI_KEY_BACKSPACE || key == GUI_KEY_LEFT) go_up();
    else if (key == 18) refresh_view();
    return 0;
}

static void handle_mouse(struct gui_event *event) {
    if (prompt_kind != PROMPT_NONE) return;
    if (event->wheel != 0) {
        int old = scroll_top;
        scroll_top -= event->wheel * 3;
        clamp_scroll();
        if (scroll_top != old) draw_list();
        return;
    }
    if (event->kind == GUI_MOUSE_MOVE) {
        int dx = event->x - press_x;
        int dy = event->y - press_y;
        if (press_index >= 0 && !drag_started &&
            (event->buttons & GUI_MOUSE_LEFT) &&
            (dx * dx + dy * dy > 64)) {
            struct entry *e = NULL;
            if (press_index < entry_count &&
                strcmp(entries[press_index].name, "..") != 0)
                e = &entries[press_index];
            if (e) {
                drag_started = 1;
                last_click_index = -1;
#if HAVE_GUI_EXTRAS
                if (gui_drag_start_files(gui, win, e->full,
                                         GUI_DRAG_COPY) < 0)
                    set_status("Could not start drag.");
                else
                    set_status("Dragging file. Drop it on a folder or app.");
#else
                set_status("Drag and drop needs the updated libgui.");
#endif
            }
        }
        return;
    }
    if (event->kind == GUI_MOUSE_UP) {
        press_index = -1;
        drag_started = 0;
        return;
    }
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (event->x < list_x || event->x >= list_x + list_w) return;
    if (event->y < list_y + 2 ||
        event->y >= list_y + 2 + visible_rows * ROW_H)
        return;
    {
        int slot = (event->y - list_y - 2) / ROW_H;
        int idx = scroll_top + slot;
        long now = now_ms();
        if (idx < 0 || idx >= entry_count) return;
        if (event->buttons & GUI_MOUSE_RIGHT) {
            move_selection(idx);
            set_status("Ctrl+C copy, Ctrl+X cut, Ctrl+V paste, "
                       "F2 rename, Delete removes.");
            return;
        }
        if (!(event->buttons & GUI_MOUSE_LEFT)) return;
        press_index = idx;
        press_x = event->x;
        press_y = event->y;
        drag_started = 0;
        if (idx == last_click_index && now - last_click_ms < 450) {
            last_click_index = -1;
            press_index = -1;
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
    list_h = win_h - 130;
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
            event.wheel == 0 && press_index < 0)
            continue;
        if (event.type == GUI_EV_BUTTON) {
            handle_button(event.widget);
        }
#if HAVE_GUI_EXTRAS
        else if (event.type == GUI_EV_DROP) {
            if (event.drop_data && event.drop_size > 0)
                handle_drop_data(event.drop_data, event.drop_format,
                                 event.drop_action);
        } else if (event.type == GUI_EV_DRAG_DONE) {
            press_index = -1;
            drag_started = 0;
            set_status("Drag finished.");
        }
#endif
        else if (event.type == GUI_EV_MOUSE) {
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
