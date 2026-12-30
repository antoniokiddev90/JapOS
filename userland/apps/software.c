#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <gui.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define WIN_W 960
#define WIN_H 660
#define MAX_HITS 64
#define MAX_PACKAGES 1024
#define LOG_LINES 120
#define LOG_WIDTH 112
#define WIDGET_SEARCH 1
#define INDEX_PATH "/var/lib/pkg/index.txt"
#define INSTALLED_DIR "/var/lib/pkg/installed"
#define LIST_X 24
#define LIST_Y 176
#define LIST_W 560
#define LIST_H 300
#define ROW_H 44
#define VISIBLE_ROWS 6
#define DETAIL_X 600
#define DETAIL_W 336

#define COL_BG GUI_RGB(238, 242, 247)
#define COL_PANEL GUI_WHITE
#define COL_INK GUI_RGB(24, 32, 48)
#define COL_MUTED GUI_RGB(96, 108, 128)
#define COL_ACCENT GUI_RGB(47, 111, 237)
#define COL_ACCENT_DARK GUI_RGB(30, 84, 196)
#define COL_BORDER GUI_RGB(180, 192, 210)
#define COL_SELECTED GUI_RGB(220, 232, 250)
#define COL_ERROR GUI_RGB(190, 40, 40)
#define COL_OK GUI_RGB(30, 130, 60)
#define COL_WARN GUI_RGB(170, 90, 0)
#define COL_DISABLED GUI_RGB(170, 178, 190)
#define COL_LOG_BG GUI_RGB(20, 28, 44)
#define COL_LOG_TEXT GUI_RGB(220, 232, 248)

enum hit_kind {
    HIT_UPDATE,
    HIT_UPGRADE_ALL,
    HIT_REFRESH,
    HIT_INSTALL,
    HIT_REMOVE,
    HIT_ROW,
    HIT_SCROLL_UP,
    HIT_SCROLL_DOWN,
    HIT_SCROLLBAR,
    HIT_CANCEL,
    HIT_CONFIRM,
    HIT_CONFIRM_CANCEL
};

enum action_kind {
    ACTION_NONE,
    ACTION_UPDATE,
    ACTION_INSTALL,
    ACTION_REMOVE,
    ACTION_UPGRADE
};

struct hit_area {
    enum hit_kind kind;
    int arg;
    int x;
    int y;
    int width;
    int height;
};

struct package {
    char name[64];
    char version[64];
    char installed_version[64];
    char description[512];
    char depends[512];
    long long size;
    int in_index;
    int installed;
    int upgrade_available;
};

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static struct package *packages;
static int package_count;
static int package_capacity;
static int filtered[MAX_PACKAGES];
static int filtered_count;
static int selected_package = -1;
static int scroll_top;
static char search_text[128];
static struct hit_area hits[MAX_HITS];
static int hit_count;
static char status_text[384];
static int status_is_error;
static int index_missing;
static int index_skipped;
static enum action_kind confirm_action = ACTION_NONE;
static char confirm_package[64];
static pid_t child_pid = -1;
static int child_fd = -1;
static enum action_kind child_action = ACTION_NONE;
static char child_package[64];
static int child_cancelled;
static int progress_frame;
static char log_lines[LOG_LINES][LOG_WIDTH];
static int log_count;
static char log_partial[LOG_WIDTH];
static int log_partial_length;

static void copy_text(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    snprintf(dst, cap, "%s", src ? src : "");
}

static void set_status(const char *text, int is_error) {
    copy_text(status_text, sizeof(status_text), text);
    status_is_error = is_error;
}

static void add_hit(enum hit_kind kind, int arg, int x, int y, int width,
                    int height) {
    if (hit_count >= MAX_HITS) return;
    hits[hit_count].kind = kind;
    hits[hit_count].arg = arg;
    hits[hit_count].x = x;
    hits[hit_count].y = y;
    hits[hit_count].width = width;
    hits[hit_count].height = height;
    hit_count++;
}

static void draw_text(int x, int y, gui_color_t color, const char *text) {
    gui_text(gui, win, x, y, 1, color, text);
}

static void draw_rect_border(int x, int y, int width, int height,
                             gui_color_t fill, gui_color_t border) {
    gui_fill_rect(gui, win, x, y, width, height, fill);
    gui_line(gui, win, x, y, x + width - 1, y, border);
    gui_line(gui, win, x, y + height - 1, x + width - 1, y + height - 1,
             border);
    gui_line(gui, win, x, y, x, y + height - 1, border);
    gui_line(gui, win, x + width - 1, y, x + width - 1, y + height - 1,
             border);
}

static void draw_wrapped(int x, int y, int max_chars, int max_lines,
                         gui_color_t color, const char *text) {
    char line[128];
    int lines = 0;
    const char *cursor = text;
    if (max_chars > 120) max_chars = 120;
    while (*cursor && lines < max_lines) {
        while (*cursor == ' ') cursor++;
        if (!*cursor) break;
        int length = 0;
        int last_space = -1;
        while (cursor[length] && length < max_chars) {
            if (cursor[length] == ' ') last_space = length;
            length++;
        }
        if (cursor[length] && last_space > 0) length = last_space;
        memcpy(line, cursor, (size_t)length);
        line[length] = 0;
        draw_text(x, y + lines * 20, color, line);
        cursor += length;
        lines++;
    }
}

static void draw_button(enum hit_kind kind, int arg, int x, int y, int width,
                        int height, const char *label, int primary,
                        int enabled) {
    gui_color_t fill = enabled ? (primary ? COL_ACCENT : COL_PANEL)
                               : COL_DISABLED;
    gui_color_t text_color = primary || !enabled ? GUI_WHITE : COL_INK;
    if (!primary && enabled && kind == HIT_REMOVE) text_color = COL_ERROR;
    draw_rect_border(x, y, width, height, fill,
                     enabled && primary ? COL_ACCENT_DARK : COL_BORDER);
    int text_width = gui_text_width(label, 1);
    draw_text(x + (width - text_width) / 2, y + (height - 16) / 2,
              text_color, label);
    if (enabled) add_hit(kind, arg, x, y, width, height);
}

static void truncate_text(char *dst, size_t cap, const char *src,
                          size_t max_chars) {
    if (cap == 0) return;
    if (strlen(src) <= max_chars) {
        copy_text(dst, cap, src);
        return;
    }
    if (max_chars >= cap) max_chars = cap - 1;
    if (max_chars < 4) {
        copy_text(dst, cap, src);
        return;
    }
    memcpy(dst, src, max_chars - 3);
    memcpy(dst + max_chars - 3, "...", 4);
}

static void format_size(long long bytes, char *out, size_t cap) {
    if (bytes <= 0) {
        copy_text(out, cap, "unknown");
    } else if (bytes >= 1024LL * 1024 * 1024) {
        snprintf(out, cap, "%lld.%lld GiB", bytes / (1024LL * 1024 * 1024),
                 (bytes % (1024LL * 1024 * 1024)) * 10 /
                     (1024LL * 1024 * 1024));
    } else if (bytes >= 1024LL * 1024) {
        snprintf(out, cap, "%lld.%lld MiB", bytes / (1024LL * 1024),
                 (bytes % (1024LL * 1024)) * 10 / (1024LL * 1024));
    } else if (bytes >= 1024LL) {
        snprintf(out, cap, "%lld KiB", bytes / 1024LL);
    } else {
        snprintf(out, cap, "%lld B", bytes);
    }
}

static void trim(char *text) {
    size_t start = 0;
    while (text[start] == ' ' || text[start] == '\t') start++;
    if (start) memmove(text, text + start, strlen(text + start) + 1);
    size_t length = strlen(text);
    while (length && (text[length - 1] == ' ' || text[length - 1] == '\t' ||
                      text[length - 1] == '\r' || text[length - 1] == '\n'))
        text[--length] = 0;
}

static int valid_name(const char *name) {
    if (!name[0] || strlen(name) >= 64) return 0;
    for (size_t i = 0; name[i]; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!islower(c) && !isdigit(c) && c != '-' && c != '_' &&
            c != '+' && c != '.')
            return 0;
    }
    return isalnum((unsigned char)name[0]);
}

static int valid_version(const char *version) {
    if (!version[0] || strlen(version) >= 64) return 0;
    for (size_t i = 0; version[i]; i++) {
        unsigned char c = (unsigned char)version[i];
        if (!isalnum(c) && c != '.' && c != '-' && c != '_' && c != '+')
            return 0;
    }
    return isdigit((unsigned char)version[0]);
}

static int version_compare(const char *a, const char *b) {
    while (*a || *b) {
        long av = 0;
        long bv = 0;
        int a_digit = isdigit((unsigned char)*a);
        int b_digit = isdigit((unsigned char)*b);
        if (a_digit && b_digit) {
            while (isdigit((unsigned char)*a)) av = av * 10 + (*a++ - '0');
            while (isdigit((unsigned char)*b)) bv = bv * 10 + (*b++ - '0');
            if (av != bv) return av < bv ? -1 : 1;
            continue;
        }
        if (*a != *b) return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
        if (*a) a++;
        if (*b) b++;
    }
    return 0;
}

static int contains_ci(const char *haystack, const char *needle) {
    if (!needle[0]) return 1;
    size_t needle_length = strlen(needle);
    for (size_t i = 0; haystack[i]; i++) {
        size_t j = 0;
        while (j < needle_length && haystack[i + j] &&
               tolower((unsigned char)haystack[i + j]) ==
                   tolower((unsigned char)needle[j]))
            j++;
        if (j == needle_length) return 1;
    }
    return 0;
}

static int package_compare(const void *a, const void *b) {
    const struct package *pa = (const struct package *)a;
    const struct package *pb = (const struct package *)b;
    return strcmp(pa->name, pb->name);
}

static struct package *find_package(const char *name) {
    for (int i = 0; i < package_count; i++) {
        if (strcmp(packages[i].name, name) == 0) return &packages[i];
    }
    return NULL;
}

static struct package *add_package(const char *name) {
    struct package *existing = find_package(name);
    if (existing) return existing;
    if (package_count >= MAX_PACKAGES) return NULL;
    if (package_count == package_capacity) {
        int next = package_capacity ? package_capacity * 2 : 64;
        if (next > MAX_PACKAGES) next = MAX_PACKAGES;
        struct package *grown = realloc(
            packages, (size_t)next * sizeof(struct package));
        if (!grown) return NULL;
        packages = grown;
        package_capacity = next;
    }
    struct package *pkg = &packages[package_count++];
    memset(pkg, 0, sizeof(*pkg));
    copy_text(pkg->name, sizeof(pkg->name), name);
    copy_text(pkg->depends, sizeof(pkg->depends), "-");
    return pkg;
}

static void load_index(void) {
    index_missing = 0;
    index_skipped = 0;
    FILE *file = fopen(INDEX_PATH, "r");
    if (!file) {
        index_missing = 1;
        return;
    }
    char line[4096];
    while (fgets(line, sizeof(line), file)) {
        trim(line);
        if (!line[0] || line[0] == '#') continue;
        char *fields[7];
        int field_count = 0;
        fields[field_count++] = line;
        for (char *p = line; *p && field_count < 7; p++) {
            if (*p == '|') {
                *p = 0;
                fields[field_count++] = p + 1;
            }
        }
        if (field_count != 7) {
            index_skipped++;
            continue;
        }
        for (int i = 0; i < 7; i++) trim(fields[i]);
        char *end = NULL;
        long long size = strtoll(fields[3], &end, 10);
        if (!valid_name(fields[0]) || !valid_version(fields[1]) ||
            !end || *end != 0 || size <= 0) {
            index_skipped++;
            continue;
        }
        struct package *pkg = add_package(fields[0]);
        if (!pkg) {
            index_skipped++;
            continue;
        }
        if (pkg->in_index &&
            version_compare(fields[1], pkg->version) <= 0)
            continue;
        copy_text(pkg->version, sizeof(pkg->version), fields[1]);
        pkg->size = size;
        copy_text(pkg->depends, sizeof(pkg->depends),
                  fields[5][0] ? fields[5] : "-");
        copy_text(pkg->description, sizeof(pkg->description), fields[6]);
        pkg->in_index = 1;
    }
    fclose(file);
}

static void load_installed(void) {
    DIR *dir = opendir(INSTALLED_DIR);
    if (!dir) return;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        size_t length = strlen(entry->d_name);
        if (length <= 3 || strcmp(entry->d_name + length - 3, ".db") != 0)
            continue;
        char name[64];
        size_t name_length = length - 3;
        if (name_length >= sizeof(name)) continue;
        memcpy(name, entry->d_name, name_length);
        name[name_length] = 0;
        if (!valid_name(name)) continue;
        char path[256];
        snprintf(path, sizeof(path), "%s/%s", INSTALLED_DIR, entry->d_name);
        FILE *file = fopen(path, "r");
        if (!file) continue;
        char version[64] = "";
        char description[512] = "";
        char depends[512] = "";
        char line[4096];
        while (fgets(line, sizeof(line), file)) {
            trim(line);
            if (strncmp(line, "version=", 8) == 0)
                copy_text(version, sizeof(version), line + 8);
            else if (strncmp(line, "description=", 12) == 0)
                copy_text(description, sizeof(description), line + 12);
            else if (strncmp(line, "depends=", 8) == 0)
                copy_text(depends, sizeof(depends), line + 8);
        }
        fclose(file);
        struct package *pkg = add_package(name);
        if (!pkg) continue;
        pkg->installed = 1;
        copy_text(pkg->installed_version, sizeof(pkg->installed_version),
                  version[0] ? version : "unknown");
        if (!pkg->in_index) {
            copy_text(pkg->version, sizeof(pkg->version),
                      pkg->installed_version);
            if (description[0])
                copy_text(pkg->description, sizeof(pkg->description),
                          description);
            if (depends[0])
                copy_text(pkg->depends, sizeof(pkg->depends), depends);
        }
    }
    closedir(dir);
}

static void apply_filter(int keep_selection) {
    char keep_name[64] = "";
    if (keep_selection && selected_package >= 0 &&
        selected_package < package_count)
        copy_text(keep_name, sizeof(keep_name),
                  packages[selected_package].name);
    filtered_count = 0;
    for (int i = 0; i < package_count; i++) {
        if (contains_ci(packages[i].name, search_text) ||
            contains_ci(packages[i].description, search_text))
            filtered[filtered_count++] = i;
    }
    selected_package = -1;
    if (keep_name[0]) {
        for (int i = 0; i < filtered_count; i++) {
            if (strcmp(packages[filtered[i]].name, keep_name) == 0) {
                selected_package = filtered[i];
                break;
            }
        }
    }
    if (selected_package < 0 && filtered_count > 0)
        selected_package = filtered[0];
    int max_scroll = filtered_count - VISIBLE_ROWS;
    if (max_scroll < 0) max_scroll = 0;
    if (scroll_top > max_scroll) scroll_top = max_scroll;
    if (scroll_top < 0) scroll_top = 0;
    for (int i = 0; i < filtered_count; i++) {
        if (filtered[i] == selected_package) {
            if (i < scroll_top) scroll_top = i;
            if (i >= scroll_top + VISIBLE_ROWS)
                scroll_top = i - VISIBLE_ROWS + 1;
            break;
        }
    }
}

static void load_packages(const char *keep_name, int update_status) {
    package_count = 0;
    selected_package = -1;
    load_index();
    load_installed();
    if (package_count > 1)
        qsort(packages, (size_t)package_count, sizeof(struct package),
              package_compare);
    int installed_count = 0;
    int upgrade_count = 0;
    for (int i = 0; i < package_count; i++) {
        struct package *pkg = &packages[i];
        pkg->upgrade_available =
            pkg->installed && pkg->in_index &&
            version_compare(pkg->version, pkg->installed_version) > 0;
        if (pkg->installed) installed_count++;
        if (pkg->upgrade_available) upgrade_count++;
        if (keep_name && strcmp(pkg->name, keep_name) == 0)
            selected_package = i;
    }
    apply_filter(1);
    if (!update_status) return;
    char line[384];
    if (index_missing) {
        snprintf(line, sizeof(line),
                 "No package index yet (%s). Press Update to download "
                 "it. %d installed package(s) shown.",
                 INDEX_PATH, installed_count);
        set_status(line, 1);
    } else if (index_skipped > 0) {
        snprintf(line, sizeof(line),
                 "%d package(s), %d installed, %d upgrade(s) available. "
                 "%d invalid index line(s) were skipped.",
                 package_count, installed_count, upgrade_count,
                 index_skipped);
        set_status(line, 1);
    } else {
        snprintf(line, sizeof(line),
                 "%d package(s), %d installed, %d upgrade(s) available.",
                 package_count, installed_count, upgrade_count);
        set_status(line, 0);
    }
}

static void log_append_line(const char *line) {
    if (log_count >= LOG_LINES) {
        memmove(log_lines, log_lines + 1,
                (LOG_LINES - 1) * LOG_WIDTH);
        log_count = LOG_LINES - 1;
    }
    copy_text(log_lines[log_count], LOG_WIDTH, line);
    log_count++;
}

static void log_feed(const char *data, size_t length) {
    for (size_t i = 0; i < length; i++) {
        char c = data[i];
        if (c == '\r') continue;
        if (c == '\n') {
            log_partial[log_partial_length] = 0;
            log_append_line(log_partial);
            log_partial_length = 0;
        } else if (log_partial_length < LOG_WIDTH - 1) {
            log_partial[log_partial_length++] = c;
        } else {
            log_partial[log_partial_length] = 0;
            log_append_line(log_partial);
            log_partial_length = 0;
            log_partial[log_partial_length++] = c;
        }
    }
}

static const char *action_command(enum action_kind action) {
    switch (action) {
    case ACTION_UPDATE: return "update";
    case ACTION_INSTALL: return "install";
    case ACTION_REMOVE: return "remove";
    case ACTION_UPGRADE: return "upgrade";
    default: return "";
    }
}

static void create_search_widget(void) {
    gui_widget_remove(gui, win, WIDGET_SEARCH);
    if (confirm_action == ACTION_NONE)
        gui_textbox(gui, win, WIDGET_SEARCH, 24, 100, 520, 38, search_text);
}

static void start_pkg(enum action_kind action, const char *package_name) {
    char line[384];
    if (child_pid > 0) {
        set_status("pkg is already running. Wait for it to finish or "
                   "press Cancel.", 1);
        return;
    }
    if ((action == ACTION_INSTALL || action == ACTION_REMOVE) &&
        !valid_name(package_name)) {
        set_status("Invalid package name. Nothing was run.", 1);
        return;
    }
    confirm_action = ACTION_NONE;
    confirm_package[0] = 0;
    create_search_widget();
    log_count = 0;
    log_partial_length = 0;
    if (package_name && package_name[0])
        snprintf(line, sizeof(line), "pkg %s %s", action_command(action),
                 package_name);
    else
        snprintf(line, sizeof(line), "pkg %s", action_command(action));
    log_append_line(line);
    if (getuid() != 0)
        log_append_line("Note: not running as root; pkg will refuse "
                        "this command.");
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        snprintf(line, sizeof(line), "Cannot start /bin/pkg: %s",
                 strerror(errno));
        set_status(line, 1);
        log_append_line(line);
        return;
    }
    static char command_arg[16];
    static char package_arg[64];
    copy_text(command_arg, sizeof(command_arg), action_command(action));
    copy_text(package_arg, sizeof(package_arg),
              package_name ? package_name : "");
    pid_t pid = fork();
    if (pid == 0) {
        int fd = gui_fd(gui);
        if (fd > 2) close(fd);
        dup2(pipefd[1], 1);
        dup2(pipefd[1], 2);
        close(pipefd[0]);
        close(pipefd[1]);
        char *argv[4];
        argv[0] = "pkg";
        argv[1] = command_arg;
        argv[2] = package_arg[0] ? package_arg : NULL;
        argv[3] = NULL;
        execv("/bin/pkg", argv);
        fprintf(stderr, "software: cannot exec /bin/pkg: %s\n",
                strerror(errno));
        fflush(stderr);
        _exit(127);
    }
    close(pipefd[1]);
    if (pid < 0) {
        close(pipefd[0]);
        snprintf(line, sizeof(line), "Cannot start /bin/pkg: %s",
                 strerror(errno));
        set_status(line, 1);
        log_append_line(line);
        return;
    }
    child_pid = pid;
    child_fd = pipefd[0];
    child_action = action;
    child_cancelled = 0;
    progress_frame = 0;
    copy_text(child_package, sizeof(child_package),
              package_name ? package_name : "");
    int flags = fcntl(child_fd, F_GETFL, 0);
    if (flags >= 0) fcntl(child_fd, F_SETFL, flags | O_NONBLOCK);
    if (child_package[0])
        snprintf(line, sizeof(line), "Running pkg %s %s...",
                 action_command(action), child_package);
    else
        snprintf(line, sizeof(line), "Running pkg %s...",
                 action_command(action));
    set_status(line, 0);
}

static void finish_child(int status) {
    if (log_partial_length > 0) {
        log_partial[log_partial_length] = 0;
        log_append_line(log_partial);
        log_partial_length = 0;
    }
    int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    int signal_number = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    char keep_name[64];
    copy_text(keep_name, sizeof(keep_name),
              child_package[0] ? child_package :
              selected_package >= 0 ? packages[selected_package].name : "");
    char last_line[LOG_WIDTH] = "";
    if (log_count > 0)
        copy_text(last_line, sizeof(last_line), log_lines[log_count - 1]);
    enum action_kind action = child_action;
    char package_name[64];
    copy_text(package_name, sizeof(package_name), child_package);
    int cancelled = child_cancelled;
    child_pid = -1;
    child_action = ACTION_NONE;
    child_package[0] = 0;
    child_cancelled = 0;
    load_packages(keep_name[0] ? keep_name : NULL, 0);
    char line[384];
    if (cancelled) {
        snprintf(line, sizeof(line),
                 "Cancelled pkg %s%s%s. The package list was reloaded; "
                 "check the output below before retrying.",
                 action_command(action), package_name[0] ? " " : "",
                 package_name);
        set_status(line, 1);
    } else if (exit_code == 0 && !signal_number) {
        snprintf(line, sizeof(line), "pkg %s%s%s finished. %s",
                 action_command(action), package_name[0] ? " " : "",
                 package_name, last_line);
        set_status(line, 0);
        gui_notify(gui, "Software updated", line, GUI_NOTIFY_NORMAL);
    } else if (signal_number) {
        snprintf(line, sizeof(line),
                 "pkg %s%s%s was stopped by signal %d. %s",
                 action_command(action), package_name[0] ? " " : "",
                 package_name, signal_number, last_line);
        set_status(line, 1);
    } else {
        snprintf(line, sizeof(line),
                 "pkg %s%s%s failed (exit %d). %s",
                 action_command(action), package_name[0] ? " " : "",
                 package_name, exit_code, last_line);
        set_status(line, 1);
        gui_notify(gui, "Software action failed", line, GUI_NOTIFY_CRITICAL);
    }
}

static int check_child(void) {
    if (child_pid < 0) return 0;
    int status = 0;
    pid_t result = waitpid(child_pid, &status, WNOHANG);
    if (result != child_pid) return 0;
    if (child_fd >= 0) {
        char buffer[4096];
        for (;;) {
            ssize_t count = read(child_fd, buffer, sizeof(buffer));
            if (count <= 0) break;
            log_feed(buffer, (size_t)count);
        }
        close(child_fd);
        child_fd = -1;
    }
    finish_child(status);
    return 1;
}

static const char *package_state(const struct package *pkg,
                                 gui_color_t *color) {
    if (pkg->upgrade_available) {
        *color = COL_WARN;
        return "Upgrade";
    }
    if (pkg->installed && pkg->in_index) {
        *color = COL_OK;
        return "Installed";
    }
    if (pkg->installed) {
        *color = COL_OK;
        return "Installed only";
    }
    *color = COL_MUTED;
    return "Available";
}

static void draw_header(void) {
    gui_text(gui, win, 24, 16, 2, COL_INK, "Software");
    draw_text(24, 54, COL_MUTED,
              "Install and remove JapOS packages with pkg.");
    draw_text(24, 80, COL_INK, "Search packages");
    int running = child_pid > 0;
    draw_button(HIT_UPDATE, 0, 560, 100, 116, 38, "Update", 1, !running);
    draw_button(HIT_UPGRADE_ALL, 0, 686, 100, 116, 38, "Upgrade", 0,
                !running);
    draw_button(HIT_REFRESH, 0, 812, 100, 124, 38, "Refresh list", 0,
                !running);
    if (getuid() != 0) {
        draw_text(24, 148, COL_ERROR,
                  "Not running as root: Update, Install, Remove and "
                  "Upgrade will be refused by pkg.");
    } else if (index_missing) {
        draw_text(24, 148, COL_WARN,
                  "No package index yet. Press Update to download it.");
    } else {
        char line[128];
        snprintf(line, sizeof(line),
                 "Index: %s    Installed: %s", INDEX_PATH, INSTALLED_DIR);
        draw_text(24, 148, COL_MUTED, line);
    }
}

static void draw_list(void) {
    draw_rect_border(LIST_X, LIST_Y, LIST_W, LIST_H, COL_PANEL, COL_BORDER);
    char line[128];
    snprintf(line, sizeof(line), "Packages (%d shown of %d)",
             filtered_count, package_count);
    draw_text(LIST_X + 14, LIST_Y + 8, COL_INK, line);
    draw_button(HIT_SCROLL_UP, 0, LIST_X + LIST_W - 86, LIST_Y + 4, 36, 24,
                "Up", 0, scroll_top > 0);
    draw_button(HIT_SCROLL_DOWN, 0, LIST_X + LIST_W - 44, LIST_Y + 4, 36,
                24, "Down", 0,
                scroll_top + VISIBLE_ROWS < filtered_count);
    gui_line(gui, win, LIST_X, LIST_Y + 34, LIST_X + LIST_W - 1,
             LIST_Y + 34, COL_BORDER);
    if (filtered_count == 0) {
        draw_wrapped(LIST_X + 14, LIST_Y + 56, 64, 4, COL_MUTED,
                     package_count == 0
                         ? "No packages to show. Press Update to download "
                           "the package index."
                         : "No packages match the search. Clear the "
                           "search box to see everything.");
        return;
    }
    for (int row = 0; row < VISIBLE_ROWS; row++) {
        int position = scroll_top + row;
        if (position >= filtered_count) break;
        int index = filtered[position];
        const struct package *pkg = &packages[index];
        int y = LIST_Y + 36 + row * ROW_H;
        if (index == selected_package)
            gui_fill_rect(gui, win, LIST_X + 1, y, LIST_W - 18, ROW_H,
                          COL_SELECTED);
        gui_line(gui, win, LIST_X, y + ROW_H - 1, LIST_X + LIST_W - 18,
                 y + ROW_H - 1, COL_BORDER);
        char name_line[160];
        char short_name[64];
        snprintf(name_line, sizeof(name_line), "%s  %s", pkg->name,
                 pkg->in_index ? pkg->version : pkg->installed_version);
        truncate_text(short_name, sizeof(short_name), name_line, 50);
        draw_text(LIST_X + 14, y + 5, COL_INK, short_name);
        gui_color_t state_color;
        const char *state = package_state(pkg, &state_color);
        draw_text(LIST_X + LIST_W - 130, y + 5, state_color, state);
        char description[80];
        truncate_text(description, sizeof(description),
                      pkg->description[0] ? pkg->description
                                          : "No description.",
                      50);
        draw_text(LIST_X + 14, y + 25, COL_MUTED, description);
        char size_text[32];
        format_size(pkg->size, size_text, sizeof(size_text));
        draw_text(LIST_X + LIST_W - 130, y + 25, COL_MUTED, size_text);
        add_hit(HIT_ROW, index, LIST_X, y, LIST_W - 18, ROW_H);
    }
    if (filtered_count > VISIBLE_ROWS) {
        int track_x = LIST_X + LIST_W - 12;
        int track_y = LIST_Y + 42;
        int track_h = LIST_H - 50;
        int thumb_h = track_h * VISIBLE_ROWS / filtered_count;
        if (thumb_h < 28) thumb_h = 28;
        int max_scroll = filtered_count - VISIBLE_ROWS;
        int thumb_y = track_y +
                      (track_h - thumb_h) * scroll_top / max_scroll;
        gui_round_rect(gui, win, track_x, track_y, 6, track_h, 3,
                       GUI_RGB(226, 232, 242), GUI_TRANSPARENT);
        gui_round_rect(gui, win, track_x, thumb_y, 6, thumb_h, 3,
                       GUI_RGB(150, 166, 190), GUI_TRANSPARENT);
        add_hit(HIT_SCROLLBAR, 0, track_x - 4, track_y, 14, track_h);
    }
}

static void draw_detail(void) {
    draw_rect_border(DETAIL_X, LIST_Y, DETAIL_W, LIST_H, COL_PANEL,
                     COL_BORDER);
    int x = DETAIL_X + 16;
    int width = DETAIL_W - 32;
    if (selected_package < 0 || selected_package >= package_count) {
        draw_text(x, LIST_Y + 14, COL_INK, "No package selected");
        draw_wrapped(x, LIST_Y + 44, 38, 5, COL_MUTED,
                     "Select a package on the left to see its version, "
                     "size, dependencies and description.");
        return;
    }
    const struct package *pkg = &packages[selected_package];
    char line[160];
    char short_line[64];
    truncate_text(short_line, sizeof(short_line), pkg->name, 19);
    gui_text(gui, win, x, LIST_Y + 12, 2, COL_INK, short_line);
    gui_color_t state_color;
    const char *state = package_state(pkg, &state_color);
    draw_text(x, LIST_Y + 52, state_color, state);
    int y = LIST_Y + 74;
    if (pkg->in_index) {
        snprintf(line, sizeof(line), "Available: %s", pkg->version);
        truncate_text(short_line, sizeof(short_line), line, 38);
        draw_text(x, y, COL_INK, short_line);
        y += 20;
    }
    if (pkg->installed) {
        snprintf(line, sizeof(line), "Installed: %s",
                 pkg->installed_version);
        truncate_text(short_line, sizeof(short_line), line, 38);
        draw_text(x, y, COL_INK, short_line);
        y += 20;
    }
    char size_text[32];
    format_size(pkg->size, size_text, sizeof(size_text));
    snprintf(line, sizeof(line), "Download size: %s", size_text);
    draw_text(x, y, COL_INK, line);
    y += 20;
    snprintf(line, sizeof(line), "Depends: %s",
             pkg->depends[0] ? pkg->depends : "-");
    draw_wrapped(x, y, 38, 2, COL_MUTED, line);
    y += 42;
    draw_wrapped(x, y, 38, 4, COL_INK,
                 pkg->description[0] ? pkg->description
                                     : "No description.");
    int running = child_pid > 0;
    const char *install_label = "Install";
    int install_enabled = pkg->in_index && !running;
    if (pkg->upgrade_available) install_label = "Upgrade";
    else if (pkg->installed && pkg->in_index) {
        install_label = "Installed";
        install_enabled = 0;
    } else if (!pkg->in_index) {
        install_label = "Not in index";
        install_enabled = 0;
    }
    draw_button(HIT_INSTALL, selected_package, x, LIST_Y + LIST_H - 52,
                (width - 12) / 2, 38, install_label, 1, install_enabled);
    draw_button(HIT_REMOVE, selected_package,
                x + (width - 12) / 2 + 12, LIST_Y + LIST_H - 52,
                (width - 12) / 2, 38, "Remove", 0,
                pkg->installed && !running);
}

static void draw_status_and_log(void) {
    int running = child_pid > 0;
    gui_color_t color = status_is_error ? COL_ERROR : COL_OK;
    if (running) color = COL_ACCENT;
    draw_wrapped(24, 486, running ? 92 : 112, 2, color,
                 status_text[0] ? status_text : "Ready.");
    if (running) {
        draw_button(HIT_CANCEL, 0, 812, 486, 124, 36, "Cancel", 0, 1);
        int bar_x = 24;
        int bar_w = win_w - 48;
        draw_rect_border(bar_x, 530, bar_w, 12, COL_PANEL, COL_BORDER);
        int segment = 180;
        int travel = bar_w - segment - 4;
        int offset = travel > 0 ? (progress_frame * 24) % (travel * 2) : 0;
        if (offset > travel) offset = travel * 2 - offset;
        gui_fill_rect(gui, win, bar_x + 2 + offset, 532, segment, 8,
                      COL_ACCENT);
    }
    draw_text(24, 550, COL_INK, "pkg output");
    draw_rect_border(24, 572, win_w - 48, 72, COL_LOG_BG, COL_BORDER);
    int first = log_count > 4 ? log_count - 4 : 0;
    if (log_count == 0) {
        draw_text(36, 580, COL_MUTED,
                  "Output from pkg will appear here.");
    }
    for (int i = first; i < log_count; i++) {
        draw_text(36, 580 + (i - first) * 16, COL_LOG_TEXT, log_lines[i]);
    }
}

static void draw_confirm(void) {
    if (confirm_action == ACTION_NONE) return;
    hit_count = 0;
    gui_fill_rect(gui, win, 0, 0, win_w, win_h, GUI_RGBA(0, 0, 0, 120));
    int x = (win_w - 520) / 2;
    int y = (win_h - 240) / 2;
    draw_rect_border(x, y, 520, 240, COL_PANEL, COL_BORDER);
    gui_fill_rect(gui, win, x, y, 520, 8, COL_WARN);
    char title[128];
    char body[320];
    if (confirm_action == ACTION_REMOVE) {
        snprintf(title, sizeof(title), "Remove %s?", confirm_package);
        snprintf(body, sizeof(body),
                 "pkg remove %s will delete its installed files. Edited "
                 "configuration files are preserved by pkg. This needs "
                 "root.", confirm_package);
    } else {
        copy_text(title, sizeof(title), "Upgrade all packages?");
        copy_text(body, sizeof(body),
                  "pkg upgrade will install every newer version from "
                  "the current index. Press Update first if the index "
                  "may be old. This needs root and may download "
                  "several packages.");
    }
    char short_title[64];
    truncate_text(short_title, sizeof(short_title), title, 29);
    gui_text(gui, win, x + 28, y + 28, 2, COL_INK, short_title);
    draw_wrapped(x + 28, y + 80, 58, 4, COL_INK, body);
    draw_button(HIT_CONFIRM_CANCEL, 0, x + 28, y + 176, 160, 40,
                "Cancel", 0, 1);
    draw_button(HIT_CONFIRM, 0, x + 332, y + 176, 160, 40,
                confirm_action == ACTION_REMOVE ? "Remove" : "Upgrade",
                1, 1);
}

static void draw_all(void) {
    hit_count = 0;
    gui_clear(gui, win, COL_BG);
    draw_header();
    draw_list();
    draw_detail();
    draw_status_and_log();
    draw_confirm();
    gui_present(gui, win);
}

static void ask_confirm(enum action_kind action, const char *package_name) {
    confirm_action = action;
    copy_text(confirm_package, sizeof(confirm_package),
              package_name ? package_name : "");
    create_search_widget();
    draw_all();
}

static void close_confirm(void) {
    confirm_action = ACTION_NONE;
    confirm_package[0] = 0;
    create_search_widget();
    draw_all();
}

static void move_selection(int delta) {
    if (filtered_count == 0) return;
    int position = 0;
    for (int i = 0; i < filtered_count; i++) {
        if (filtered[i] == selected_package) {
            position = i;
            break;
        }
    }
    position += delta;
    if (position < 0) position = 0;
    if (position >= filtered_count) position = filtered_count - 1;
    selected_package = filtered[position];
    if (position < scroll_top) scroll_top = position;
    if (position >= scroll_top + VISIBLE_ROWS)
        scroll_top = position - VISIBLE_ROWS + 1;
    draw_all();
}

static void handle_hit(const struct hit_area *hit, int mouse_y) {
    char keep_name[64] = "";
    if (selected_package >= 0 && selected_package < package_count)
        copy_text(keep_name, sizeof(keep_name),
                  packages[selected_package].name);
    switch (hit->kind) {
    case HIT_UPDATE:
        start_pkg(ACTION_UPDATE, NULL);
        break;
    case HIT_UPGRADE_ALL:
        ask_confirm(ACTION_UPGRADE, NULL);
        return;
    case HIT_REFRESH:
        load_packages(keep_name[0] ? keep_name : NULL, 1);
        break;
    case HIT_INSTALL:
        if (hit->arg >= 0 && hit->arg < package_count)
            start_pkg(ACTION_INSTALL, packages[hit->arg].name);
        break;
    case HIT_REMOVE:
        if (hit->arg >= 0 && hit->arg < package_count)
            ask_confirm(ACTION_REMOVE, packages[hit->arg].name);
        return;
    case HIT_ROW:
        selected_package = hit->arg;
        break;
    case HIT_SCROLL_UP:
        scroll_top -= VISIBLE_ROWS;
        if (scroll_top < 0) scroll_top = 0;
        break;
    case HIT_SCROLL_DOWN:
        scroll_top += VISIBLE_ROWS;
        if (scroll_top > filtered_count - VISIBLE_ROWS)
            scroll_top = filtered_count - VISIBLE_ROWS;
        if (scroll_top < 0) scroll_top = 0;
        break;
    case HIT_SCROLLBAR: {
        int track_y = LIST_Y + 42;
        int track_h = LIST_H - 50;
        int max_scroll = filtered_count - VISIBLE_ROWS;
        if (max_scroll > 0 && track_h > 0) {
            scroll_top = (mouse_y - track_y) * max_scroll / track_h;
            if (scroll_top < 0) scroll_top = 0;
            if (scroll_top > max_scroll) scroll_top = max_scroll;
        }
        break;
    }
    case HIT_CANCEL:
        if (child_pid > 0) {
            child_cancelled = 1;
            kill(child_pid, SIGTERM);
            set_status("Cancelling pkg...", 1);
        }
        break;
    case HIT_CONFIRM: {
        enum action_kind action = confirm_action;
        char package_name[64];
        copy_text(package_name, sizeof(package_name), confirm_package);
        start_pkg(action, package_name[0] ? package_name : NULL);
        break;
    }
    case HIT_CONFIRM_CANCEL:
        close_confirm();
        return;
    }
    draw_all();
}

static void handle_mouse(const struct gui_event *event) {
    if (event->wheel != 0 && confirm_action == ACTION_NONE &&
        event->x >= LIST_X && event->x < LIST_X + LIST_W &&
        event->y >= LIST_Y && event->y < LIST_Y + LIST_H) {
        scroll_top -= event->wheel;
        int max_scroll = filtered_count - VISIBLE_ROWS;
        if (max_scroll < 0) max_scroll = 0;
        if (scroll_top > max_scroll) scroll_top = max_scroll;
        if (scroll_top < 0) scroll_top = 0;
        draw_all();
        return;
    }
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (!(event->buttons & GUI_MOUSE_LEFT)) return;
    for (int i = hit_count - 1; i >= 0; i--) {
        const struct hit_area *hit = &hits[i];
        if (event->x >= hit->x && event->x < hit->x + hit->width &&
            event->y >= hit->y && event->y < hit->y + hit->height) {
            struct hit_area copy = *hit;
            handle_hit(&copy, event->y);
            return;
        }
    }
}

static int handle_gui_event(const struct gui_event *event) {
    if (event->type == GUI_EV_DISCONNECTED) return -1;
    if (event->window != win) return 0;
    if (event->type == GUI_EV_CLOSE) return 1;
    if (event->type == GUI_EV_MOUSE) {
        handle_mouse(event);
    } else if (event->type == GUI_EV_TEXT &&
               event->widget == WIDGET_SEARCH) {
        copy_text(search_text, sizeof(search_text), event->text);
        scroll_top = 0;
        apply_filter(0);
        draw_all();
    } else if (event->type == GUI_EV_TEXT_ENTER &&
               event->widget == WIDGET_SEARCH) {
        copy_text(search_text, sizeof(search_text), event->text);
        scroll_top = 0;
        apply_filter(0);
        draw_all();
    } else if (event->type == GUI_EV_KEY) {
        if (event->key == GUI_KEY_ESCAPE) {
            if (confirm_action != ACTION_NONE) {
                close_confirm();
                return 0;
            }
            return 1;
        }
        if (confirm_action != ACTION_NONE) return 0;
        if (event->key == GUI_KEY_DOWN) move_selection(1);
        else if (event->key == GUI_KEY_UP) move_selection(-1);
        else if (event->key == GUI_KEY_PAGE_DOWN)
            move_selection(VISIBLE_ROWS);
        else if (event->key == GUI_KEY_PAGE_UP)
            move_selection(-VISIBLE_ROWS);
    }
    return 0;
}

int main(void) {
    load_packages(NULL, 1);
    gui = gui_connect("software");
    if (!gui) {
        fprintf(stderr,
                "software: cannot connect to the window manager: %s\n",
                strerror(errno));
        fprintf(stderr, "software: start the desktop with 'ui' first\n");
        free(packages);
        return 1;
    }
    win = gui_create_window(gui, "Software", WIN_W, WIN_H, "software");
    if (win < 0) {
        fprintf(stderr, "software: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        free(packages);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    create_search_widget();
    draw_all();
    int result = 1;
    int done = 0;
    while (!done) {
        struct pollfd fds[2];
        fds[0].fd = gui_fd(gui);
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        int nfds = 1;
        if (child_pid > 0 && child_fd >= 0) {
            fds[1].fd = child_fd;
            fds[1].events = POLLIN;
            fds[1].revents = 0;
            nfds = 2;
        }
        int timeout = child_pid > 0 ? 200 : -1;
        int ready = poll(fds, (nfds_t)nfds, timeout);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (nfds == 2 && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            char buffer[4096];
            ssize_t count = read(child_fd, buffer, sizeof(buffer));
            if (count > 0) {
                log_feed(buffer, (size_t)count);
                draw_all();
            } else if (count == 0) {
                close(child_fd);
                child_fd = -1;
            }
        }
        if (child_pid > 0 && check_child()) draw_all();
        if (ready == 0 && child_pid > 0) {
            progress_frame++;
            draw_all();
        }
        if (fds[0].revents & POLLIN) {
            for (;;) {
                struct gui_event event;
                int event_result = gui_poll_event(gui, &event, 0);
                if (event_result < 0) {
                    done = 1;
                    break;
                }
                if (event_result == 0) break;
                int handled = handle_gui_event(&event);
                if (handled != 0) {
                    result = handled > 0 ? 0 : 1;
                    done = 1;
                    break;
                }
            }
        }
    }
    if (child_pid > 0) kill(child_pid, SIGTERM);
    if (child_fd >= 0) close(child_fd);
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    free(packages);
    return result;
}
