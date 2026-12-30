#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <gui.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define WIN_W 780
#define WIN_H 560
#define MAX_ENTRIES 48
#define MAX_HITS 160
#define LOG_LINES 220
#define LOG_WIDTH 96

#define COL_BG GUI_RGB(238, 242, 247)
#define COL_PANEL GUI_WHITE
#define COL_INK GUI_RGB(24, 32, 48)
#define COL_MUTED GUI_RGB(96, 108, 128)
#define COL_ACCENT GUI_RGB(47, 111, 237)
#define COL_ACCENT_DARK GUI_RGB(30, 84, 196)
#define COL_BORDER GUI_RGB(180, 192, 210)
#define COL_SELECTED GUI_RGB(220, 232, 250)
#define COL_HEADER GUI_RGB(24, 38, 66)
#define COL_WARN GUI_RGB(170, 90, 0)
#define COL_ERROR GUI_RGB(190, 40, 40)
#define COL_OK GUI_RGB(30, 130, 60)
#define COL_DISABLED GUI_RGB(170, 178, 190)

enum page_kind {
    PAGE_WELCOME,
    PAGE_DISK,
    PAGE_USER,
    PAGE_LOCALE,
    PAGE_PROFILE,
    PAGE_PACKAGES,
    PAGE_SUMMARY,
    PAGE_PROGRESS,
    PAGE_DONE
};

enum hit_kind {
    HIT_BACK,
    HIT_NEXT,
    HIT_CANCEL,
    HIT_INSTALL,
    HIT_CLOSE,
    HIT_REFRESH,
    HIT_ROW,
    HIT_CHECK,
    HIT_CYCLE,
    HIT_FIELD,
    HIT_TOGGLE_GUI,
    HIT_TOGGLE_FORMAT,
    HIT_PROFILE
};

enum entry_kind { ENTRY_WHOLE, ENTRY_PARTITION, ENTRY_FREE };

struct disk_entry {
    enum entry_kind kind;
    char disk[64];
    int number;
    unsigned long long size;
    char fs[24];
    char label[168];
    char detail[168];
};

struct hit_area {
    enum hit_kind kind;
    int arg;
    int x;
    int y;
    int width;
    int height;
};

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static enum page_kind page = PAGE_WELCOME;
static struct hit_area hits[MAX_HITS];
static int hit_count;
static char status_text[192];
static int status_is_error;
static int frame_count;

static struct disk_entry entries[MAX_ENTRIES];
static int entry_count;
static int selected_entry = -1;
static int format_selected;
static char disk_error[160];

static char username[64];
static char password[128];
static char password_confirm[128];
static char hostname[64] = "japos";
static char confirm_text[32];
static int focused_field = -1;

static const char *languages[] = { "en", "pt-br" };
static const char *keyboards[] = { "us", "pt-br", "abnt2" };
static const char *themes[] = { "dark", "light" };
static const char *wallpapers[] = { "default", "dark", "light", "nature", "abstract" };
static int language_index;
static int keyboard_index;
static int theme_index;
static int wallpaper_index;
static int gui_boot = 1;

static const char *profile_names[] = { "minimal", "desktop", "developer", "full" };
static const char *profile_details[] = {
    "Core system only: no desktop apps, no toolchain, text boot",
    "Graphical desktop, apps and toolchain (recommended)",
    "Desktop plus Lua and the zepto editor selected",
    "Desktop plus every known package selected"
};
static int profile_index = 1;

static const char *package_names[] = {
    "driver-base", "hello", "japbasic", "lua-5.3", "sdl2-lib",
    "server", "ssh", "term-games", "tinygl", "zepto"
};
static const char *package_details[] = {
    "30 loadable .jmod hardware drivers",
    "Hello world test package",
    "BASIC interpreter with examples",
    "Lua 5.3.6 interpreter and library",
    "SDL 2.32.10 minimal port",
    "Static HTTP/1.1 file server",
    "SSH-2 client",
    "20 fullscreen terminal games",
    "TinyGL software OpenGL subset",
    "Fullscreen text editor"
};
#define PACKAGE_COUNT 10
static int package_selected[PACKAGE_COUNT];

static pid_t child_pid = -1;
static int child_fd = -1;
static int child_status;
static int child_cancelled;
static char log_lines[LOG_LINES][LOG_WIDTH];
static int log_count;
static char log_partial[LOG_WIDTH];
static int log_partial_length;
static char password_file_path[128];

static void set_status(const char *text, int is_error) {
    snprintf(status_text, sizeof(status_text), "%s", text);
    status_is_error = is_error;
}

static void format_size(unsigned long long bytes, char *out, size_t size) {
    if (bytes >= 1024ULL * 1024 * 1024) {
        snprintf(out, size, "%llu.%llu GiB",
                 bytes / (1024ULL * 1024 * 1024),
                 (bytes % (1024ULL * 1024 * 1024)) * 10 /
                     (1024ULL * 1024 * 1024));
    } else if (bytes >= 1024ULL * 1024) {
        snprintf(out, size, "%llu.%llu MiB", bytes / (1024ULL * 1024),
                 (bytes % (1024ULL * 1024)) * 10 / (1024ULL * 1024));
    } else if (bytes >= 1024ULL) {
        snprintf(out, size, "%llu KiB", bytes / 1024ULL);
    } else {
        snprintf(out, size, "%llu B", bytes);
    }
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
    gui_line(gui, win, x, y + height - 1, x + width - 1, y + height - 1, border);
    gui_line(gui, win, x, y, x, y + height - 1, border);
    gui_line(gui, win, x + width - 1, y, x + width - 1, y + height - 1, border);
}

static void draw_button(enum hit_kind kind, int x, int y, int width,
                        const char *label, int primary, int enabled) {
    gui_color_t fill = enabled ? (primary ? COL_ACCENT : COL_PANEL) : COL_DISABLED;
    gui_color_t text_color = primary || !enabled ? GUI_WHITE : COL_INK;
    if (!primary && !enabled) text_color = GUI_WHITE;
    draw_rect_border(x, y, width, 34, fill,
                     enabled && primary ? COL_ACCENT_DARK : COL_BORDER);
    int text_width = gui_text_width(label, 1);
    draw_text(x + (width - text_width) / 2, y + 9, text_color, label);
    if (enabled) add_hit(kind, 0, x, y, width, 34);
}

static void draw_checkbox(enum hit_kind kind, int arg, int x, int y,
                          int checked, const char *label) {
    draw_rect_border(x, y, 18, 18, COL_PANEL, COL_BORDER);
    if (checked) {
        gui_line(gui, win, x + 3, y + 9, x + 7, y + 14, COL_ACCENT);
        gui_line(gui, win, x + 7, y + 14, x + 15, y + 4, COL_ACCENT);
        gui_line(gui, win, x + 3, y + 10, x + 7, y + 15, COL_ACCENT);
        gui_line(gui, win, x + 7, y + 15, x + 15, y + 5, COL_ACCENT);
    }
    draw_text(x + 28, y + 1, COL_INK, label);
    add_hit(kind, arg, x, y - 2, 28 + gui_text_width(label, 1), 24);
}

static char *field_buffer(int field, size_t *size) {
    switch (field) {
    case 0: *size = sizeof(username); return username;
    case 1: *size = sizeof(password); return password;
    case 2: *size = sizeof(password_confirm); return password_confirm;
    case 3: *size = sizeof(hostname); return hostname;
    case 4: *size = sizeof(confirm_text); return confirm_text;
    default: *size = 0; return NULL;
    }
}

static void draw_field(int field, int x, int y, int width, const char *label,
                       const char *hint, int masked) {
    size_t size = 0;
    char *buffer = field_buffer(field, &size);
    draw_text(x, y, COL_INK, label);
    int box_y = y + 20;
    draw_rect_border(x, box_y, width, 30, COL_PANEL,
                     focused_field == field ? COL_ACCENT : COL_BORDER);
    if (buffer[0]) {
        if (masked) {
            char stars[64];
            size_t length = strlen(buffer);
            if (length > sizeof(stars) - 1) length = sizeof(stars) - 1;
            memset(stars, '*', length);
            stars[length] = 0;
            draw_text(x + 8, box_y + 7, COL_INK, stars);
        } else {
            draw_text(x + 8, box_y + 7, COL_INK, buffer);
        }
    } else {
        draw_text(x + 8, box_y + 7, COL_MUTED, hint);
    }
    if (focused_field == field && (frame_count / 4) % 2 == 0) {
        int cursor_x = x + 8 + gui_text_width(buffer, 1);
        if (cursor_x > x + width - 10) cursor_x = x + width - 10;
        gui_fill_rect(gui, win, cursor_x, box_y + 6, 2, 18, COL_ACCENT);
    }
    add_hit(HIT_FIELD, field, x, box_y, width, 30);
}

static int get_value(const char *line, const char *key, char *out,
                     size_t out_size) {
    char pattern[40];
    snprintf(pattern, sizeof(pattern), "%s=", key);
    const char *found = strstr(line, pattern);
    if (!found) return 0;
    found += strlen(pattern);
    size_t length = strcspn(found, " \t\r\n");
    if (length >= out_size) length = out_size - 1;
    memcpy(out, found, length);
    out[length] = 0;
    return 1;
}

static void apply_profile_defaults(void) {
    for (int i = 0; i < PACKAGE_COUNT; i++) package_selected[i] = 0;
    if (profile_index == 2) {
        package_selected[3] = 1;
        package_selected[9] = 1;
    } else if (profile_index == 3) {
        for (int i = 0; i < PACKAGE_COUNT; i++) package_selected[i] = 1;
    }
    gui_boot = profile_index != 0;
}

static void load_disks(void) {
    entry_count = 0;
    selected_entry = -1;
    format_selected = 0;
    disk_error[0] = 0;
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        snprintf(disk_error, sizeof(disk_error), "cannot run jap-install --list-disks");
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pipefd[1], 1);
        dup2(pipefd[1], 2);
        close(pipefd[0]);
        close(pipefd[1]);
        char *argv[] = { "jap-install", "--list-disks", NULL };
        execve("/bin/jap-install", argv, environ);
        _exit(127);
    }
    close(pipefd[1]);
    if (pid < 0) {
        close(pipefd[0]);
        snprintf(disk_error, sizeof(disk_error), "cannot run jap-install --list-disks");
        return;
    }
    char buffer[16384];
    size_t used = 0;
    ssize_t count;
    while (used + 1 < sizeof(buffer) &&
           (count = read(pipefd[0], buffer + used, sizeof(buffer) - used - 1)) > 0) {
        used += (size_t)count;
    }
    buffer[used] = 0;
    close(pipefd[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    char *save = NULL;
    char *line = strtok_r(buffer, "\n", &save);
    while (line && entry_count < MAX_ENTRIES) {
        char path[64] = "";
        char disk[64] = "";
        char size_text[32] = "";
        char fs[24] = "unknown";
        char table[24] = "unknown";
        char type_name[64] = "";
        if (strncmp(line, "disk ", 5) == 0 &&
            get_value(line, "path", path, sizeof(path)) &&
            strcmp(path, "none") != 0) {
            get_value(line, "size", size_text, sizeof(size_text));
            get_value(line, "table", table, sizeof(table));
            get_value(line, "fs", fs, sizeof(fs));
            struct disk_entry *entry = &entries[entry_count++];
            memset(entry, 0, sizeof(*entry));
            entry->kind = ENTRY_WHOLE;
            snprintf(entry->disk, sizeof(entry->disk), "%s", path);
            entry->size = strtoull(size_text, NULL, 10);
            snprintf(entry->fs, sizeof(entry->fs), "%s", fs);
            char pretty[32];
            format_size(entry->size, pretty, sizeof(pretty));
            snprintf(entry->label, sizeof(entry->label),
                     "Whole disk %s - %s", path, pretty);
            snprintf(entry->detail, sizeof(entry->detail),
                     "Table %s, filesystem %s. Erases disk, new MBR partition, formats ext2.",
                     table, fs);
        } else if (strncmp(line, "partition ", 10) == 0 &&
                   get_value(line, "disk", disk, sizeof(disk)) &&
                   get_value(line, "path", path, sizeof(path))) {
            char number_text[16] = "0";
            get_value(line, "number", number_text, sizeof(number_text));
            get_value(line, "size", size_text, sizeof(size_text));
            get_value(line, "fs", fs, sizeof(fs));
            const char *type_at = strstr(line, "type_name=");
            if (type_at) {
                snprintf(type_name, sizeof(type_name), "%s", type_at + 10);
            }
            struct disk_entry *entry = &entries[entry_count++];
            memset(entry, 0, sizeof(*entry));
            entry->kind = ENTRY_PARTITION;
            snprintf(entry->disk, sizeof(entry->disk), "%s", disk);
            entry->number = atoi(number_text);
            entry->size = strtoull(size_text, NULL, 10);
            snprintf(entry->fs, sizeof(entry->fs), "%s", fs);
            char pretty[32];
            format_size(entry->size, pretty, sizeof(pretty));
            snprintf(entry->label, sizeof(entry->label), "%s - %s - %s - %s",
                     path, pretty, type_name[0] ? type_name : "partition", fs);
            snprintf(entry->detail, sizeof(entry->detail),
                     "Dual boot: other partitions are preserved.%s",
                     strcmp(fs, "ext2") == 0
                         ? " Installs into the existing ext2 filesystem."
                         : " Must be formatted ext2, which erases this partition.");
        } else if (strncmp(line, "free ", 5) == 0 &&
                   get_value(line, "disk", disk, sizeof(disk))) {
            char slot_text[16] = "0";
            get_value(line, "size", size_text, sizeof(size_text));
            get_value(line, "slot", slot_text, sizeof(slot_text));
            struct disk_entry *entry = &entries[entry_count++];
            memset(entry, 0, sizeof(*entry));
            entry->kind = ENTRY_FREE;
            snprintf(entry->disk, sizeof(entry->disk), "%s", disk);
            entry->number = atoi(slot_text);
            entry->size = strtoull(size_text, NULL, 10);
            snprintf(entry->fs, sizeof(entry->fs), "empty");
            char pretty[32];
            format_size(entry->size, pretty, sizeof(pretty));
            snprintf(entry->label, sizeof(entry->label),
                     "Free space on %s - %s", disk, pretty);
            snprintf(entry->detail, sizeof(entry->detail),
                     "Dual boot: creates partition %d in free space and formats it ext2.",
                     entry->number);
        }
        line = strtok_r(NULL, "\n", &save);
    }
    if (entry_count == 0) {
        snprintf(disk_error, sizeof(disk_error),
                 "No disks found. Attach a disk and press Refresh.");
    }
    for (int i = 0; i < entry_count; i++) {
        if (entries[i].kind == ENTRY_PARTITION &&
            strcmp(entries[i].fs, "ext2") == 0) {
            selected_entry = i;
            break;
        }
    }
}

static int entry_is_destructive(void) {
    if (selected_entry < 0) return 0;
    struct disk_entry *entry = &entries[selected_entry];
    if (entry->kind == ENTRY_WHOLE || entry->kind == ENTRY_FREE) return 1;
    return format_selected;
}

static void log_append_line(const char *line) {
    if (log_count >= LOG_LINES) {
        memmove(log_lines, log_lines + 1, (LOG_LINES - 1) * LOG_WIDTH);
        log_count = LOG_LINES - 1;
    }
    snprintf(log_lines[log_count], LOG_WIDTH, "%s", line);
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

static int write_password_file(void) {
    password_file_path[0] = 0;
    if (!username[0]) return 0;
    snprintf(password_file_path, sizeof(password_file_path),
             "/tmp/japos-installer-pass-%d", (int)getpid());
    unlink(password_file_path);
    int fd = open(password_file_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return -1;
    size_t length = strlen(password);
    ssize_t written = write(fd, password, length);
    if (written == (ssize_t)length) written = write(fd, "\n", 1);
    close(fd);
    if (written < 0) {
        unlink(password_file_path);
        password_file_path[0] = 0;
        return -1;
    }
    chmod(password_file_path, 0600);
    return 0;
}

static void start_install(void) {
    static char device_arg[80];
    static char partition_arg[24];
    static char packages_arg[1024];
    static char gui_boot_arg[8];
    struct disk_entry *entry = &entries[selected_entry];
    snprintf(device_arg, sizeof(device_arg), "%s", entry->disk);
    snprintf(partition_arg, sizeof(partition_arg), "%d", entry->number);
    packages_arg[0] = 0;
    for (int i = 0; i < PACKAGE_COUNT; i++) {
        if (!package_selected[i]) continue;
        size_t used = strlen(packages_arg);
        snprintf(packages_arg + used, sizeof(packages_arg) - used, "%s%s",
                 used ? "," : "", package_names[i]);
    }
    snprintf(gui_boot_arg, sizeof(gui_boot_arg), "%s", gui_boot ? "yes" : "no");
    if (write_password_file() != 0) {
        set_status("Cannot create the temporary password file.", 1);
        page = PAGE_SUMMARY;
        return;
    }
    char *argv[40];
    int argc = 0;
    argv[argc++] = "jap-install";
    argv[argc++] = "--device";
    argv[argc++] = device_arg;
    if (entry->kind == ENTRY_PARTITION) {
        argv[argc++] = "--partition";
        argv[argc++] = partition_arg;
        argv[argc++] = "--dual-boot";
    } else if (entry->kind == ENTRY_FREE) {
        argv[argc++] = "--dual-boot";
    }
    if (entry_is_destructive()) {
        argv[argc++] = "--format";
        argv[argc++] = "ext2";
    }
    argv[argc++] = "--profile";
    argv[argc++] = (char *)profile_names[profile_index];
    argv[argc++] = "--packages";
    argv[argc++] = packages_arg;
    argv[argc++] = "--hostname";
    argv[argc++] = hostname;
    argv[argc++] = "--language";
    argv[argc++] = (char *)languages[language_index];
    argv[argc++] = "--keyboard";
    argv[argc++] = (char *)keyboards[keyboard_index];
    argv[argc++] = "--gui-boot";
    argv[argc++] = gui_boot_arg;
    argv[argc++] = "--theme";
    argv[argc++] = (char *)themes[theme_index];
    argv[argc++] = "--wallpaper";
    argv[argc++] = (char *)wallpapers[wallpaper_index];
    if (username[0]) {
        argv[argc++] = "--username";
        argv[argc++] = username;
        argv[argc++] = "--password-file";
        argv[argc++] = password_file_path;
    }
    argv[argc++] = "--yes";
    argv[argc] = NULL;
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        set_status("Cannot start jap-install.", 1);
        if (password_file_path[0]) unlink(password_file_path);
        page = PAGE_SUMMARY;
        return;
    }
    log_count = 0;
    log_partial_length = 0;
    child_status = 1;
    child_cancelled = 0;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pipefd[1], 1);
        dup2(pipefd[1], 2);
        close(pipefd[0]);
        close(pipefd[1]);
        execve("/bin/jap-install", argv, environ);
        printf("installer: cannot exec /bin/jap-install: %s\n", strerror(errno));
        fflush(stdout);
        _exit(127);
    }
    close(pipefd[1]);
    if (pid < 0) {
        close(pipefd[0]);
        set_status("Cannot start jap-install.", 1);
        if (password_file_path[0]) unlink(password_file_path);
        page = PAGE_SUMMARY;
        return;
    }
    child_pid = pid;
    child_fd = pipefd[0];
    int flags = fcntl(child_fd, F_GETFL, 0);
    if (flags >= 0) fcntl(child_fd, F_SETFL, flags | O_NONBLOCK);
    page = PAGE_PROGRESS;
    focused_field = -1;
    set_status("Installing. Do not turn off the computer.", 0);
}

static void poll_child(void) {
    if (child_pid < 0) return;
    char buffer[4096];
    for (;;) {
        ssize_t count = read(child_fd, buffer, sizeof(buffer));
        if (count > 0) {
            log_feed(buffer, (size_t)count);
            continue;
        }
        break;
    }
    int status = 0;
    pid_t result = waitpid(child_pid, &status, WNOHANG);
    if (result == child_pid) {
        for (;;) {
            ssize_t count = read(child_fd, buffer, sizeof(buffer));
            if (count <= 0) break;
            log_feed(buffer, (size_t)count);
        }
        if (log_partial_length > 0) {
            log_partial[log_partial_length] = 0;
            log_append_line(log_partial);
            log_partial_length = 0;
        }
        close(child_fd);
        child_fd = -1;
        child_pid = -1;
        child_status = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        if (password_file_path[0]) unlink(password_file_path);
        password_file_path[0] = 0;
        page = PAGE_DONE;
        if (child_cancelled) {
            set_status("Installation cancelled. The target may be incomplete.", 1);
        } else if (child_status == 0) {
            set_status("Installation complete. Reboot to start the installed system.", 0);
        } else {
            set_status("Installation failed. Read the log, fix the problem and try again.", 1);
        }
    }
}

static const char *page_title(void) {
    switch (page) {
    case PAGE_WELCOME: return "Install JapOS 1.5";
    case PAGE_DISK: return "Disk and partitions";
    case PAGE_USER: return "User and computer name";
    case PAGE_LOCALE: return "Language and desktop";
    case PAGE_PROFILE: return "Installation profile";
    case PAGE_PACKAGES: return "Extra packages";
    case PAGE_SUMMARY: return "Summary and confirmation";
    case PAGE_PROGRESS: return "Installing";
    case PAGE_DONE: return child_status == 0 && !child_cancelled
                               ? "Installation complete"
                               : "Installation not completed";
    }
    return "Install JapOS 1.5";
}

static int page_step(void) {
    switch (page) {
    case PAGE_WELCOME: return 1;
    case PAGE_DISK: return 2;
    case PAGE_USER: return 3;
    case PAGE_LOCALE: return 4;
    case PAGE_PROFILE: return 5;
    case PAGE_PACKAGES: return 6;
    case PAGE_SUMMARY: return 7;
    case PAGE_PROGRESS: return 8;
    case PAGE_DONE: return 8;
    }
    return 1;
}

static void draw_lines(int x, int y, const char **lines, int count,
                       gui_color_t color) {
    for (int i = 0; i < count; i++) {
        draw_text(x, y + i * 22, color, lines[i]);
    }
}

static void draw_welcome(void) {
    static const char *lines[] = {
        "This wizard installs JapOS from the live system onto a disk.",
        "",
        "You will choose a disk or partition, a user, language and",
        "keyboard, an installation profile and extra packages.",
        "",
        "Dual boot is supported: install into an existing ext2",
        "partition, or create a new partition in free space while",
        "preserving the other partitions on the disk.",
        "",
        "Nothing is erased until the summary page, where you must",
        "type INSTALL to confirm. Formatting always says exactly",
        "which disk or partition will be erased."
    };
    draw_lines(36, 104, lines, 12, COL_INK);
    int y = 392;
    if (geteuid() != 0) {
        draw_text(36, y, COL_ERROR,
                  "Warning: not running as root. The backend will refuse to install.");
        draw_text(36, y + 22, COL_MUTED,
                  "Log in as root and start the desktop again, or run jap-install from a root shell.");
        y += 56;
    }
    char text[128];
    snprintf(text, sizeof(text), "Disks and partitions found: %d entries.",
             entry_count);
    draw_text(36, y, COL_MUTED, text);
}

static void draw_disk_page(void) {
    draw_text(36, 84, COL_MUTED,
              "Choose where JapOS will be installed. Other partitions are preserved in dual boot.");
    if (disk_error[0]) {
        draw_text(36, 120, COL_ERROR, disk_error);
    }
    int y = 112;
    int max_rows = 7;
    int start = 0;
    if (selected_entry >= max_rows) start = selected_entry - max_rows + 1;
    for (int i = start; i < entry_count && i < start + max_rows; i++) {
        int selected = i == selected_entry;
        draw_rect_border(36, y, win_w - 72, 42,
                         selected ? COL_SELECTED : COL_PANEL,
                         selected ? COL_ACCENT : COL_BORDER);
        gui_circle(gui, win, 58, y + 21, 8, 0, COL_MUTED);
        if (selected) gui_circle(gui, win, 58, y + 21, 4, 1, COL_ACCENT);
        draw_text(78, y + 4, COL_INK, entries[i].label);
        draw_text(78, y + 23, COL_MUTED, entries[i].detail);
        add_hit(HIT_ROW, i, 36, y, win_w - 72, 42);
        y += 48;
    }
    if (entry_count > max_rows) {
        char text[96];
        snprintf(text, sizeof(text), "Showing %d of %d entries. Use Up and Down keys.",
                 max_rows, entry_count);
        draw_text(36, y + 2, COL_MUTED, text);
        y += 24;
    }
    if (selected_entry >= 0 &&
        entries[selected_entry].kind == ENTRY_PARTITION) {
        int forced = strcmp(entries[selected_entry].fs, "ext2") != 0;
        draw_checkbox(HIT_TOGGLE_FORMAT, 0, 36, y + 6,
                      forced || format_selected,
                      forced ? "Format this partition as ext2 (required, erases it)"
                             : "Format this partition as ext2 (erases it)");
    }
    draw_button(HIT_REFRESH, win_w - 176, 448, 140, "Refresh disks", 0, 1);
}

static void draw_user_page(void) {
    draw_text(36, 84, COL_MUTED,
              "Leave the username empty to keep the default user account.");
    draw_field(0, 36, 118, 320, "Username", "for example antonio", 0);
    draw_field(1, 396, 118, 320, "Password", "at least 4 characters", 1);
    draw_field(2, 396, 196, 320, "Confirm password", "type it again", 1);
    draw_field(3, 36, 196, 320, "Computer name (hostname)", "japos", 0);
    static const char *lines[] = {
        "The password is stored only as a salted hash on the target.",
        "It is passed to the backend through a temporary 0600 file,",
        "never on the command line.",
        "",
        "The new user gets a home directory and, when the graphical",
        "desktop boots, membership in the video group."
    };
    draw_lines(36, 300, lines, 6, COL_MUTED);
}

static void draw_cycle(int arg, int x, int y, const char *label,
                       const char *value) {
    draw_text(x, y, COL_INK, label);
    draw_rect_border(x, y + 20, 320, 30, COL_PANEL, COL_BORDER);
    char text[80];
    snprintf(text, sizeof(text), "<  %s  >", value);
    int text_width = gui_text_width(text, 1);
    draw_text(x + (320 - text_width) / 2, y + 27, COL_INK, text);
    add_hit(HIT_CYCLE, arg, x, y + 20, 320, 30);
}

static void draw_locale_page(void) {
    draw_text(36, 84, COL_MUTED, "Click a value to change it. Right-click goes back.");
    draw_cycle(0, 36, 118, "Language", languages[language_index]);
    draw_cycle(1, 396, 118, "Keyboard layout", keyboards[keyboard_index]);
    draw_cycle(2, 36, 196, "Desktop theme", themes[theme_index]);
    draw_cycle(3, 396, 196, "Wallpaper", wallpapers[wallpaper_index]);
    draw_checkbox(HIT_TOGGLE_GUI, 0, 36, 286, gui_boot,
                  "Start the graphical desktop at boot");
    draw_text(36, 330, COL_MUTED,
              "These values are written to /etc/japos.conf on the target.");
}

static void draw_profile_page(void) {
    draw_text(36, 84, COL_MUTED,
              "Choosing a profile resets the package selection to its defaults.");
    int y = 116;
    for (int i = 0; i < 4; i++) {
        int selected = i == profile_index;
        draw_rect_border(36, y, win_w - 72, 58,
                         selected ? COL_SELECTED : COL_PANEL,
                         selected ? COL_ACCENT : COL_BORDER);
        gui_circle(gui, win, 60, y + 29, 9, 0, COL_MUTED);
        if (selected) gui_circle(gui, win, 60, y + 29, 5, 1, COL_ACCENT);
        draw_text(84, y + 8, COL_INK, profile_names[i]);
        draw_text(84, y + 31, COL_MUTED, profile_details[i]);
        add_hit(HIT_PROFILE, i, 36, y, win_w - 72, 58);
        y += 66;
    }
}

static void draw_packages_page(void) {
    draw_text(36, 84, COL_MUTED,
              "Selected packages are recorded on the target and installed on first boot.");
    draw_text(36, 106, COL_MUTED,
              "Cached packages install offline; the rest need network on first boot.");
    int y = 140;
    for (int i = 0; i < PACKAGE_COUNT; i++) {
        int x = i % 2 == 0 ? 36 : 408;
        if (i % 2 == 0 && i > 0) y += 52;
        draw_checkbox(HIT_CHECK, i, x, y, package_selected[i], package_names[i]);
        draw_text(x + 28, y + 22, COL_MUTED, package_details[i]);
    }
}

static void selected_packages_text(char *out, size_t size) {
    out[0] = 0;
    for (int i = 0; i < PACKAGE_COUNT; i++) {
        if (!package_selected[i]) continue;
        size_t used = strlen(out);
        snprintf(out + used, size - used, "%s%s", used ? ", " : "",
                 package_names[i]);
    }
    if (!out[0]) snprintf(out, size, "none");
}

static void draw_summary_page(void) {
    struct disk_entry *entry =
        selected_entry >= 0 ? &entries[selected_entry] : NULL;
    char line[256];
    int y = 88;
    if (entry) {
        snprintf(line, sizeof(line), "Install to: %s", entry->label);
        draw_text(36, y, COL_INK, line);
        y += 22;
        draw_text(36, y, COL_MUTED, entry->detail);
        y += 30;
    }
    snprintf(line, sizeof(line), "Profile: %s    GUI boot: %s    Theme: %s    Wallpaper: %s",
             profile_names[profile_index], gui_boot ? "yes" : "no",
             themes[theme_index], wallpapers[wallpaper_index]);
    draw_text(36, y, COL_INK, line);
    y += 22;
    char packages[512];
    selected_packages_text(packages, sizeof(packages));
    snprintf(line, sizeof(line), "Packages: %s", packages);
    draw_text(36, y, COL_INK, line);
    y += 22;
    if (username[0]) {
        snprintf(line, sizeof(line), "User: %s (new password, stored as salted hash)",
                 username);
    } else {
        snprintf(line, sizeof(line), "User: default user account kept");
    }
    draw_text(36, y, COL_INK, line);
    y += 22;
    snprintf(line, sizeof(line), "Hostname: %s    Language: %s    Keyboard: %s",
             hostname, languages[language_index], keyboards[keyboard_index]);
    draw_text(36, y, COL_INK, line);
    y += 34;
    if (entry_is_destructive()) {
        gui_color_t warning = COL_ERROR;
        if (entry && entry->kind == ENTRY_WHOLE) {
            snprintf(line, sizeof(line),
                     "WARNING: the whole disk %s will be ERASED.", entry->disk);
        } else if (entry && entry->kind == ENTRY_FREE) {
            snprintf(line, sizeof(line),
                     "A new partition will be created in free space on %s and formatted.",
                     entry->disk);
            warning = COL_WARN;
        } else if (entry) {
            snprintf(line, sizeof(line),
                     "WARNING: partition %s%d will be ERASED and formatted ext2.",
                     entry->disk, entry->number);
        }
        draw_text(36, y, warning, line);
        y += 22;
        draw_text(36, y, COL_MUTED,
                  "Other partitions are preserved in dual boot. Cannot be undone.");
        y += 34;
    } else {
        draw_text(36, y, COL_WARN,
                  "Same-name files will be overwritten; other files are kept.");
        y += 34;
    }
    draw_field(4, 36, y, 320, "Type INSTALL to confirm", "INSTALL", 0);
    int ready = strcmp(confirm_text, "INSTALL") == 0 && entry != NULL;
    draw_button(HIT_INSTALL, 396, y + 20, 220, "Install now", 1, ready);
    if (geteuid() != 0) {
        draw_text(36, y + 72, COL_ERROR,
                  "Not running as root: jap-install will refuse. Log in as root first.");
    }
}

static void draw_log(int x, int y, int width, int max_lines) {
    draw_rect_border(x, y, width, max_lines * 18 + 16, GUI_RGB(18, 24, 38),
                     COL_BORDER);
    int start = log_count > max_lines ? log_count - max_lines : 0;
    for (int i = start; i < log_count; i++) {
        char text[LOG_WIDTH];
        snprintf(text, sizeof(text), "%s", log_lines[i]);
        int max_chars = (width - 16) / 8;
        if ((int)strlen(text) > max_chars) text[max_chars] = 0;
        draw_text(x + 8, y + 8 + (i - start) * 18, GUI_RGB(220, 230, 245), text);
    }
}

static void draw_progress_page(void) {
    int blocks = (frame_count / 3) % 24;
    draw_rect_border(36, 88, win_w - 72, 22, COL_PANEL, COL_BORDER);
    gui_fill_rect(gui, win, 38, 90, (win_w - 76) * (blocks + 1) / 24, 18,
                  COL_ACCENT);
    draw_log(36, 126, win_w - 72, 16);
    draw_text(36, 438, COL_MUTED,
              "Backend plan and progress above. Cancelling may leave target incomplete.");
}

static void draw_done_page(void) {
    if (child_status == 0 && !child_cancelled) {
        static const char *lines[] = {
            "JapOS was installed successfully.",
            "",
            "Reboot with the JapOS ISO and choose the JapOS entry;",
            "it boots the installed system. First boot finishes packages",
            "and applies the configuration in /etc/japos.conf."
        };
        draw_lines(36, 92, lines, 5, COL_INK);
        draw_log(36, 222, win_w - 72, 11);
    } else {
        draw_text(36, 92, COL_ERROR,
                  child_cancelled ? "The installation was cancelled."
                                  : "The installation failed.");
        draw_text(36, 116, COL_MUTED,
                  "Nothing else was changed by the wizard. You can go back to the summary and retry,");
        draw_text(36, 138, COL_MUTED,
                  "but note that a format step that already ran cannot be undone.");
        draw_log(36, 172, win_w - 72, 13);
    }
}

static void draw(void) {
    hit_count = 0;
    gui_clear(gui, win, COL_BG);
    gui_fill_rect(gui, win, 0, 0, win_w, 64, COL_HEADER);
    gui_text(gui, win, 24, 14, 2, GUI_WHITE, page_title());
    char step[32];
    snprintf(step, sizeof(step), "Step %d of 8", page_step());
    draw_text(win_w - 24 - gui_text_width(step, 1), 24,
              GUI_RGB(170, 195, 235), step);
    switch (page) {
    case PAGE_WELCOME: draw_welcome(); break;
    case PAGE_DISK: draw_disk_page(); break;
    case PAGE_USER: draw_user_page(); break;
    case PAGE_LOCALE: draw_locale_page(); break;
    case PAGE_PROFILE: draw_profile_page(); break;
    case PAGE_PACKAGES: draw_packages_page(); break;
    case PAGE_SUMMARY: draw_summary_page(); break;
    case PAGE_PROGRESS: draw_progress_page(); break;
    case PAGE_DONE: draw_done_page(); break;
    }
    if (status_text[0]) {
        draw_text(36, win_h - 82, status_is_error ? COL_ERROR : COL_MUTED,
                  status_text);
    }
    gui_line(gui, win, 0, win_h - 60, win_w, win_h - 60, COL_BORDER);
    int button_y = win_h - 48;
    if (page == PAGE_WELCOME) {
        draw_button(HIT_CLOSE, 36, button_y, 130, "Cancel", 0, 1);
        draw_button(HIT_NEXT, win_w - 166, button_y, 130, "Next", 1, 1);
    } else if (page == PAGE_PROGRESS) {
        draw_button(HIT_CANCEL, 36, button_y, 170, "Cancel install", 0, 1);
    } else if (page == PAGE_DONE) {
        if (child_status != 0 || child_cancelled) {
            draw_button(HIT_BACK, 36, button_y, 190, "Back to summary", 0, 1);
        }
        draw_button(HIT_CLOSE, win_w - 166, button_y, 130, "Close", 1, 1);
    } else if (page == PAGE_SUMMARY) {
        draw_button(HIT_BACK, 36, button_y, 130, "Back", 0, 1);
        draw_button(HIT_CLOSE, win_w - 166, button_y, 130, "Cancel", 0, 1);
    } else {
        draw_button(HIT_BACK, 36, button_y, 130, "Back", 0, 1);
        int next_enabled = page != PAGE_DISK || selected_entry >= 0;
        draw_button(HIT_NEXT, win_w - 166, button_y, 130, "Next", 1,
                    next_enabled);
    }
    gui_present(gui, win);
}

static int valid_gui_username(const char *value) {
    size_t length = strlen(value);
    if (length == 0 || length > 32) return 0;
    if (strcmp(value, "root") == 0 || strcmp(value, "new") == 0 ||
        strcmp(value, "live") == 0) return 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)value[i];
        if (!isalnum(c) && c != '_' && c != '-') return 0;
    }
    return 1;
}

static int valid_gui_hostname(const char *value) {
    size_t length = strlen(value);
    if (length == 0 || length > 63) return 0;
    if (value[0] == '-' || value[length - 1] == '-') return 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)value[i];
        if (!isalnum(c) && c != '-') return 0;
    }
    return 1;
}

static int validate_page(void) {
    if (page == PAGE_DISK && selected_entry < 0) {
        set_status("Choose a disk, partition or free space first.", 1);
        return 0;
    }
    if (page == PAGE_USER) {
        if (!valid_gui_hostname(hostname)) {
            set_status("Hostname must use letters, numbers and dashes.", 1);
            focused_field = 3;
            return 0;
        }
        if (!username[0]) {
            if (password[0] || password_confirm[0]) {
                set_status("Enter a username, or clear the password fields.", 1);
                focused_field = 0;
                return 0;
            }
            return 1;
        }
        if (!valid_gui_username(username)) {
            set_status("Username must use letters, numbers, _ or -, max 32.", 1);
            focused_field = 0;
            return 0;
        }
        if (strlen(password) < 4) {
            set_status("Password needs at least 4 characters.", 1);
            focused_field = 1;
            return 0;
        }
        if (strcmp(password, password_confirm) != 0) {
            set_status("Passwords do not match.", 1);
            focused_field = 2;
            return 0;
        }
    }
    return 1;
}

static void go_next(void) {
    if (!validate_page()) return;
    set_status("", 0);
    focused_field = -1;
    switch (page) {
    case PAGE_WELCOME: page = PAGE_DISK; break;
    case PAGE_DISK:
        page = PAGE_USER;
        focused_field = 0;
        break;
    case PAGE_USER: page = PAGE_LOCALE; break;
    case PAGE_LOCALE: page = PAGE_PROFILE; break;
    case PAGE_PROFILE: page = PAGE_PACKAGES; break;
    case PAGE_PACKAGES:
        page = PAGE_SUMMARY;
        confirm_text[0] = 0;
        focused_field = 4;
        break;
    default: break;
    }
}

static void go_back(void) {
    set_status("", 0);
    focused_field = -1;
    switch (page) {
    case PAGE_DISK: page = PAGE_WELCOME; break;
    case PAGE_USER: page = PAGE_DISK; break;
    case PAGE_LOCALE: page = PAGE_USER; focused_field = 0; break;
    case PAGE_PROFILE: page = PAGE_LOCALE; break;
    case PAGE_PACKAGES: page = PAGE_PROFILE; break;
    case PAGE_SUMMARY: page = PAGE_PACKAGES; break;
    case PAGE_DONE: page = PAGE_SUMMARY; focused_field = 4; break;
    default: break;
    }
}

static void cycle_value(int arg, int direction) {
    int *index = NULL;
    int count = 0;
    switch (arg) {
    case 0:
        index = &language_index;
        count = (int)(sizeof(languages) / sizeof(languages[0]));
        break;
    case 1:
        index = &keyboard_index;
        count = (int)(sizeof(keyboards) / sizeof(keyboards[0]));
        break;
    case 2:
        index = &theme_index;
        count = (int)(sizeof(themes) / sizeof(themes[0]));
        break;
    case 3:
        index = &wallpaper_index;
        count = (int)(sizeof(wallpapers) / sizeof(wallpapers[0]));
        break;
    default: return;
    }
    *index = (*index + direction + count) % count;
}

static void handle_click(int x, int y, int buttons) {
    for (int i = hit_count - 1; i >= 0; i--) {
        struct hit_area *hit = &hits[i];
        if (x < hit->x || x >= hit->x + hit->width || y < hit->y ||
            y >= hit->y + hit->height) {
            continue;
        }
        switch (hit->kind) {
        case HIT_NEXT: go_next(); return;
        case HIT_BACK: go_back(); return;
        case HIT_REFRESH:
            load_disks();
            set_status(entry_count ? "Disk list refreshed." : disk_error,
                       entry_count == 0);
            return;
        case HIT_ROW:
            selected_entry = hit->arg;
            format_selected = 0;
            set_status("", 0);
            return;
        case HIT_CHECK:
            package_selected[hit->arg] = !package_selected[hit->arg];
            return;
        case HIT_CYCLE:
            cycle_value(hit->arg, buttons & GUI_MOUSE_RIGHT ? -1 : 1);
            return;
        case HIT_FIELD:
            focused_field = hit->arg;
            return;
        case HIT_TOGGLE_GUI:
            gui_boot = !gui_boot;
            return;
        case HIT_TOGGLE_FORMAT:
            if (selected_entry >= 0 &&
                strcmp(entries[selected_entry].fs, "ext2") == 0) {
                format_selected = !format_selected;
            }
            return;
        case HIT_PROFILE:
            profile_index = hit->arg;
            apply_profile_defaults();
            set_status("Package selection reset to the profile defaults.", 0);
            return;
        case HIT_INSTALL:
            if (strcmp(confirm_text, "INSTALL") == 0 && selected_entry >= 0) {
                start_install();
            }
            return;
        case HIT_CANCEL:
            if (child_pid > 0) {
                child_cancelled = 1;
                kill(child_pid, SIGTERM);
                set_status("Cancelling the installation...", 1);
            }
            return;
        case HIT_CLOSE:
            break;
        }
        return;
    }
}

static int handle_key(struct gui_event *event, int *done) {
    int key = event->key;
    if (page == PAGE_PROGRESS) return 0;
    if (key == GUI_KEY_ESCAPE) {
        if (page == PAGE_WELCOME || page == PAGE_DONE) *done = 1;
        else go_back();
        return 1;
    }
    if (key == GUI_KEY_UP || key == GUI_KEY_DOWN) {
        int delta = key == GUI_KEY_UP ? -1 : 1;
        if (page == PAGE_DISK && entry_count > 0) {
            if (selected_entry < 0) selected_entry = 0;
            else {
                selected_entry += delta;
                if (selected_entry < 0) selected_entry = 0;
                if (selected_entry >= entry_count) {
                    selected_entry = entry_count - 1;
                }
            }
            format_selected = 0;
            return 1;
        }
        if (page == PAGE_PROFILE) {
            profile_index += delta;
            if (profile_index < 0) profile_index = 0;
            if (profile_index > 3) profile_index = 3;
            apply_profile_defaults();
            return 1;
        }
        return 0;
    }
    if (focused_field < 0) {
        if (key == GUI_KEY_ENTER && page != PAGE_SUMMARY && page != PAGE_DONE) {
            go_next();
            return 1;
        }
        return 0;
    }
    size_t size = 0;
    char *buffer = field_buffer(focused_field, &size);
    if (!buffer) return 0;
    if (key == GUI_KEY_BACKSPACE) {
        size_t length = strlen(buffer);
        if (length > 0) buffer[length - 1] = 0;
        return 1;
    }
    if (key == GUI_KEY_TAB) {
        if (page == PAGE_USER) focused_field = (focused_field + 1) % 4;
        return 1;
    }
    if (key == GUI_KEY_ENTER) {
        if (page == PAGE_SUMMARY && focused_field == 4) {
            if (strcmp(confirm_text, "INSTALL") == 0 && selected_entry >= 0) {
                start_install();
            } else {
                set_status("Type INSTALL exactly to confirm.", 1);
            }
        } else {
            go_next();
        }
        return 1;
    }
    if (event->kind == 1 && key >= 32 && key < 127) {
        size_t length = strlen(buffer);
        if (length + 1 < size) {
            buffer[length] = (char)key;
            buffer[length + 1] = 0;
        }
        return 1;
    }
    return 0;
}

int main(void) {
    gui = gui_connect("installer");
    if (!gui) {
        fprintf(stderr, "installer: start the window manager first (ui)\n");
        fprintf(stderr, "installer: text fallback: jap-install --list-disks, then jap-install --help\n");
        return 1;
    }
    win = gui_create_window(gui, "Install JapOS", WIN_W, WIN_H, "settings");
    if (win < 0) {
        fprintf(stderr, "installer: cannot create window: %s\n", strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    if (win_w < 640) win_w = 640;
    if (win_h < 480) win_h = 480;
    apply_profile_defaults();
    load_disks();
    if (geteuid() != 0) {
        set_status("Not running as root: the wizard works, but installing will be refused.", 1);
    }
    draw();
    int done = 0;
    int exit_code = 0;
    while (!done) {
        struct gui_event event;
        int timeout = page == PAGE_PROGRESS ? 50 : 250;
        int result = gui_poll_event(gui, &event, timeout);
        frame_count++;
        if (result < 0) {
            exit_code = 1;
            break;
        }
        if (page == PAGE_PROGRESS) poll_child();
        if (result == 0) {
            draw();
            continue;
        }
        for (;;) {
            if (event.type == GUI_EV_CLOSE) {
                if (page == PAGE_PROGRESS) {
                    set_status("Installation is running. Use Cancel install to stop it.", 1);
                } else {
                    done = 1;
                }
            } else if (event.type == GUI_EV_MOUSE) {
                if (event.kind == GUI_MOUSE_DOWN &&
                    (event.buttons & (GUI_MOUSE_LEFT | GUI_MOUSE_RIGHT))) {
                    enum page_kind before_page = page;
                    handle_click(event.x, event.y, event.buttons);
                    for (int i = 0; i < hit_count; i++) {
                        if (hits[i].kind == HIT_CLOSE &&
                            event.x >= hits[i].x &&
                            event.x < hits[i].x + hits[i].width &&
                            event.y >= hits[i].y &&
                            event.y < hits[i].y + hits[i].height &&
                            page == before_page) {
                            done = 1;
                        }
                    }
                }
            } else if (event.type == GUI_EV_KEY) {
                handle_key(&event, &done);
            }
            if (done) break;
            result = gui_poll_event(gui, &event, 0);
            if (result < 0) {
                done = 1;
                exit_code = 1;
                break;
            }
            if (result == 0) break;
        }
        draw();
    }
    if (child_pid > 0) kill(child_pid, SIGTERM);
    if (password_file_path[0]) unlink(password_file_path);
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return exit_code;
}
