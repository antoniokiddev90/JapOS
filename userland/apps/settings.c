#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <gui.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/japos_config.h>
#include <sys/wait.h>
#include <unistd.h>

#define WIN_W 960
#define WIN_H 660
#define MAX_HITS 128
#define SIDEBAR_W 192
#define CONTENT_X 216
#define WIDGET_FIELD_BASE 100

#define COL_BG GUI_RGB(238, 242, 247)
#define COL_PANEL GUI_WHITE
#define COL_SIDEBAR GUI_RGB(24, 38, 66)
#define COL_SIDEBAR_SEL GUI_RGB(47, 111, 237)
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
#define COL_TOGGLE_OFF GUI_RGB(150, 160, 178)

enum page_kind {
    PAGE_APPEARANCE,
    PAGE_SYSTEM,
    PAGE_NETWORK,
    PAGE_MODULES,
    PAGE_USERS,
    PAGE_POWER,
    PAGE_COUNT
};

enum field_kind {
    FIELD_HOSTNAME,
    FIELD_INTERFACE,
    FIELD_ADDRESS,
    FIELD_NETMASK,
    FIELD_GATEWAY,
    FIELD_DNS,
    FIELD_MODULES,
    FIELD_BLACKLIST,
    FIELD_AUTOLOGIN,
    FIELD_IDLE,
    FIELD_COUNT
};

enum hit_kind {
    HIT_PAGE,
    HIT_CHOICE,
    HIT_TOGGLE,
    HIT_SAVE_FIELD,
    HIT_APPLY,
    HIT_RELOAD
};

enum choice_group_kind {
    GROUP_THEME,
    GROUP_WALLPAPER,
    GROUP_FONT_SCALE,
    GROUP_ICON_SIZE,
    GROUP_PROFILE,
    GROUP_NETWORK_MODE,
    GROUP_POWER_BUTTON,
    GROUP_COUNT
};

enum toggle_kind {
    TOGGLE_GUI_BOOT,
    TOGGLE_ALLOW_NEW,
    TOGGLE_COUNT
};

struct hit_area {
    enum hit_kind kind;
    int arg;
    int x;
    int y;
    int width;
    int height;
};

struct field_def {
    enum page_kind page;
    const char *key;
    const char *label;
    const char *hint;
    int y;
    int width;
};

struct choice_group {
    const char *key;
    const char *label;
    const char *values[5];
    const char *labels[5];
    int count;
    int button_width;
};

static const char *page_names[PAGE_COUNT] = {
    "Appearance", "System", "Network", "Modules", "Users", "Power"
};

static const char *page_subtitles[PAGE_COUNT] = {
    "Theme, wallpaper, font scale and desktop icon size.",
    "Computer name, graphical boot and installation profile.",
    "Interface and IPv4 addressing. Static mode needs address and netmask.",
    "Kernel modules loaded at boot and modules never loaded.",
    "Who may create accounts and who logs in automatically.",
    "Idle time and what the power button does."
};

static const struct field_def field_defs[FIELD_COUNT] = {
    { PAGE_SYSTEM, "system.hostname", "Hostname",
      "Letters, digits and hyphens, for example japos-pc", 192, 420 },
    { PAGE_NETWORK, "network.interface", "Interface",
      "For example eth0", 270, 360 },
    { PAGE_NETWORK, "network.address", "Address (IPv4)",
      "Required for static mode, for example 192.168.1.50", 330, 360 },
    { PAGE_NETWORK, "network.netmask", "Netmask",
      "Required for static mode, for example 255.255.255.0", 390, 360 },
    { PAGE_NETWORK, "network.gateway", "Gateway (IPv4, optional)",
      "For example 192.168.1.1, or leave empty", 450, 360 },
    { PAGE_NETWORK, "network.dns", "DNS server (IPv4, optional)",
      "For example 1.1.1.1, or leave empty", 510, 360 },
    { PAGE_MODULES, "boot.modules", "Boot modules",
      "auto, none, or a comma-separated list such as e1000,virtio_gpu", 192, 520 },
    { PAGE_MODULES, "boot.module_blacklist", "Module blacklist",
      "Empty, none, or a comma-separated list of module names", 308, 520 },
    { PAGE_USERS, "users.autologin", "Autologin user",
      "A user name, or none to always ask. Root is not allowed.", 292, 360 },
    { PAGE_POWER, "power.idle_minutes", "Idle minutes",
      "0 to 1440. 0 disables idle blank or lock.", 192, 180 }
};

static const struct choice_group choice_groups[GROUP_COUNT] = {
    { "desktop.theme", "Theme",
      { "dark", "light", NULL, NULL, NULL },
      { "Dark", "Light", NULL, NULL, NULL }, 2, 150 },
    { "desktop.wallpaper", "Wallpaper",
      { "default", "dark", "light", "nature", "abstract" },
      { "Default", "Dark", "Light", "Nature", "Abstract" }, 5, 132 },
    { "desktop.font_scale", "Font scale",
      { "1", "2", "3", NULL, NULL },
      { "1x", "2x", "3x", NULL, NULL }, 3, 110 },
    { "desktop.icon_size", "Icon size",
      { "48", "64", "80", NULL, NULL },
      { "48 px", "64 px", "80 px", NULL, NULL }, 3, 110 },
    { "system.profile", "Profile",
      { "minimal", "desktop", "developer", "full", NULL },
      { "Minimal", "Desktop", "Developer", "Full", NULL }, 4, 150 },
    { "network.mode", "Mode",
      { "dhcp", "static", "off", NULL, NULL },
      { "DHCP", "Static", "Off", NULL, NULL }, 3, 150 },
    { "power.power_button", "Power button",
      { "ask", "shutdown", "reboot", "none", NULL },
      { "Ask", "Shutdown", "Reboot", "Do nothing", NULL }, 4, 150 }
};

static const char *toggle_keys[TOGGLE_COUNT] = {
    "system.gui_boot", "users.allow_new"
};

static const char *toggle_labels[TOGGLE_COUNT] = {
    "Start the graphical desktop at boot",
    "Allow creating new user accounts"
};

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static enum page_kind page = PAGE_APPEARANCE;
static struct japos_config cfg;
static char field_text[FIELD_COUNT][128];
static int field_truncated[FIELD_COUNT];
static struct hit_area hits[MAX_HITS];
static int hit_count;
static char status_text[320];
static int status_is_error;
static pid_t apply_pid = -1;
static int apply_fd = -1;
static int apply_pending;
static char apply_last_line[160];
static char apply_partial[160];
static int apply_partial_length;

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
    draw_rect_border(x, y, width, height, fill,
                     enabled && primary ? COL_ACCENT_DARK : COL_BORDER);
    int text_width = gui_text_width(label, 1);
    draw_text(x + (width - text_width) / 2, y + (height - 16) / 2,
              text_color, label);
    if (enabled) add_hit(kind, arg, x, y, width, height);
}

static void current_value(const char *key, char *out, size_t cap) {
    if (strcmp(key, "system.hostname") == 0) copy_text(out, cap, cfg.hostname);
    else if (strcmp(key, "system.gui_boot") == 0)
        copy_text(out, cap, cfg.gui_boot ? "yes" : "no");
    else if (strcmp(key, "system.profile") == 0) copy_text(out, cap, cfg.profile);
    else if (strcmp(key, "boot.modules") == 0) copy_text(out, cap, cfg.boot_modules);
    else if (strcmp(key, "boot.module_blacklist") == 0)
        copy_text(out, cap, cfg.boot_module_blacklist);
    else if (strcmp(key, "network.interface") == 0)
        copy_text(out, cap, cfg.network_interface);
    else if (strcmp(key, "network.mode") == 0) copy_text(out, cap, cfg.network_mode);
    else if (strcmp(key, "network.address") == 0)
        copy_text(out, cap, cfg.network_address);
    else if (strcmp(key, "network.netmask") == 0)
        copy_text(out, cap, cfg.network_netmask);
    else if (strcmp(key, "network.gateway") == 0)
        copy_text(out, cap, cfg.network_gateway);
    else if (strcmp(key, "network.dns") == 0) copy_text(out, cap, cfg.network_dns);
    else if (strcmp(key, "desktop.theme") == 0) copy_text(out, cap, cfg.desktop_theme);
    else if (strcmp(key, "desktop.wallpaper") == 0)
        copy_text(out, cap, cfg.desktop_wallpaper);
    else if (strcmp(key, "desktop.font_scale") == 0)
        snprintf(out, cap, "%d", cfg.desktop_font_scale);
    else if (strcmp(key, "desktop.icon_size") == 0)
        snprintf(out, cap, "%d", cfg.desktop_icon_size);
    else if (strcmp(key, "users.allow_new") == 0)
        copy_text(out, cap, cfg.users_allow_new ? "yes" : "no");
    else if (strcmp(key, "users.autologin") == 0)
        copy_text(out, cap, cfg.users_autologin);
    else if (strcmp(key, "power.idle_minutes") == 0)
        snprintf(out, cap, "%d", cfg.power_idle_minutes);
    else if (strcmp(key, "power.power_button") == 0)
        copy_text(out, cap, cfg.power_power_button);
    else copy_text(out, cap, "");
}

static void apply_local(const char *key, const char *value) {
    if (strcmp(key, "system.hostname") == 0)
        copy_text(cfg.hostname, sizeof(cfg.hostname), value);
    else if (strcmp(key, "system.gui_boot") == 0)
        cfg.gui_boot = strcmp(value, "yes") == 0;
    else if (strcmp(key, "system.profile") == 0)
        copy_text(cfg.profile, sizeof(cfg.profile), value);
    else if (strcmp(key, "boot.modules") == 0)
        copy_text(cfg.boot_modules, sizeof(cfg.boot_modules), value);
    else if (strcmp(key, "boot.module_blacklist") == 0)
        copy_text(cfg.boot_module_blacklist,
                  sizeof(cfg.boot_module_blacklist), value);
    else if (strcmp(key, "network.interface") == 0)
        copy_text(cfg.network_interface, sizeof(cfg.network_interface), value);
    else if (strcmp(key, "network.mode") == 0)
        copy_text(cfg.network_mode, sizeof(cfg.network_mode), value);
    else if (strcmp(key, "network.address") == 0)
        copy_text(cfg.network_address, sizeof(cfg.network_address), value);
    else if (strcmp(key, "network.netmask") == 0)
        copy_text(cfg.network_netmask, sizeof(cfg.network_netmask), value);
    else if (strcmp(key, "network.gateway") == 0)
        copy_text(cfg.network_gateway, sizeof(cfg.network_gateway), value);
    else if (strcmp(key, "network.dns") == 0)
        copy_text(cfg.network_dns, sizeof(cfg.network_dns), value);
    else if (strcmp(key, "desktop.theme") == 0)
        copy_text(cfg.desktop_theme, sizeof(cfg.desktop_theme), value);
    else if (strcmp(key, "desktop.wallpaper") == 0)
        copy_text(cfg.desktop_wallpaper, sizeof(cfg.desktop_wallpaper), value);
    else if (strcmp(key, "desktop.font_scale") == 0)
        cfg.desktop_font_scale = atoi(value);
    else if (strcmp(key, "desktop.icon_size") == 0)
        cfg.desktop_icon_size = atoi(value);
    else if (strcmp(key, "users.allow_new") == 0)
        cfg.users_allow_new = strcmp(value, "yes") == 0;
    else if (strcmp(key, "users.autologin") == 0)
        copy_text(cfg.users_autologin, sizeof(cfg.users_autologin), value);
    else if (strcmp(key, "power.idle_minutes") == 0)
        cfg.power_idle_minutes = atoi(value);
    else if (strcmp(key, "power.power_button") == 0)
        copy_text(cfg.power_power_button, sizeof(cfg.power_power_button), value);
}

static void sync_fields_from_cfg(void) {
    for (int i = 0; i < FIELD_COUNT; i++) {
        char value[JAPOS_CONFIG_VALUE_MAX];
        current_value(field_defs[i].key, value, sizeof(value));
        field_truncated[i] = strlen(value) > 127;
        copy_text(field_text[i], sizeof(field_text[i]), value);
    }
}

static int module_token_length(const char *start, size_t length) {
    while (length && (*start == ' ' || *start == '\t')) {
        start++;
        length--;
    }
    while (length && (start[length - 1] == ' ' || start[length - 1] == '\t'))
        length--;
    if (length > 5 && memcmp(start + length - 5, ".jmod", 5) == 0)
        length -= 5;
    return (int)length;
}

static const char *module_token_start(const char *start, size_t length) {
    (void)length;
    while (*start == ' ' || *start == '\t') start++;
    return start;
}

static int module_lists_overlap(const char *a, const char *b) {
    if (strcmp(a, "auto") == 0 || strcmp(a, "none") == 0 || !a[0]) return 0;
    if (strcmp(b, "auto") == 0 || strcmp(b, "none") == 0 || !b[0]) return 0;
    const char *cursor_a = a;
    for (;;) {
        const char *comma_a = strchr(cursor_a, ',');
        size_t raw_a = comma_a ? (size_t)(comma_a - cursor_a)
                               : strlen(cursor_a);
        const char *token_a = module_token_start(cursor_a, raw_a);
        int length_a = module_token_length(cursor_a, raw_a);
        const char *cursor_b = b;
        for (;;) {
            const char *comma_b = strchr(cursor_b, ',');
            size_t raw_b = comma_b ? (size_t)(comma_b - cursor_b)
                                   : strlen(cursor_b);
            const char *token_b = module_token_start(cursor_b, raw_b);
            int length_b = module_token_length(cursor_b, raw_b);
            if (length_a == length_b && length_a > 0 &&
                memcmp(token_a, token_b, (size_t)length_a) == 0)
                return 1;
            if (!comma_b) break;
            cursor_b = comma_b + 1;
        }
        if (!comma_a) break;
        cursor_a = comma_a + 1;
    }
    return 0;
}

static int cross_check(const char *key, const char *value, char *error,
                       size_t cap) {
    if (strcmp(key, "network.mode") == 0 && strcmp(value, "static") == 0 &&
        (!cfg.network_address[0] || !cfg.network_netmask[0])) {
        snprintf(error, cap,
                 "Static mode needs a saved address and netmask first. "
                 "Fill them in, save each one, then choose Static.");
        return -1;
    }
    if (strcmp(key, "network.address") == 0 && !value[0] &&
        strcmp(cfg.network_mode, "static") == 0) {
        snprintf(error, cap,
                 "Static mode needs an address. Choose DHCP or Off first, "
                 "or enter an address.");
        return -1;
    }
    if (strcmp(key, "network.netmask") == 0 && !value[0] &&
        strcmp(cfg.network_mode, "static") == 0) {
        snprintf(error, cap,
                 "Static mode needs a netmask. Choose DHCP or Off first, "
                 "or enter a netmask.");
        return -1;
    }
    if (strcmp(key, "boot.modules") == 0 &&
        module_lists_overlap(value, cfg.boot_module_blacklist)) {
        snprintf(error, cap,
                 "A module cannot be in both boot.modules and the "
                 "blacklist. Remove it from one list first.");
        return -1;
    }
    if (strcmp(key, "boot.module_blacklist") == 0 &&
        module_lists_overlap(cfg.boot_modules, value)) {
        snprintf(error, cap,
                 "A module cannot be in both boot.modules and the "
                 "blacklist. Remove it from one list first.");
        return -1;
    }
    return 0;
}

static void start_apply(int after_save);

static int save_value(const char *key, const char *value, int apply_after) {
    char error[224];
    char line[384];
    error[0] = 0;
    if (japos_config_validate_value(key, value, error, sizeof(error)) != 0) {
        snprintf(line, sizeof(line), "Invalid %s: %s Not saved.", key,
                 error[0] ? error : "value is not allowed for this key.");
        set_status(line, 1);
        return -1;
    }
    if (cross_check(key, value, error, sizeof(error)) != 0) {
        snprintf(line, sizeof(line), "%s Not saved.", error);
        set_status(line, 1);
        return -1;
    }
    if (japos_config_set(NULL, key, value) != 0) {
        int saved_errno = errno;
        if (saved_errno == EACCES || saved_errno == EPERM) {
            snprintf(line, sizeof(line),
                     "Cannot save %s: %s. Saving /etc/japos.conf needs "
                     "root. Log in as root and open Settings again.",
                     key, strerror(saved_errno));
        } else {
            snprintf(line, sizeof(line), "Cannot save %s: %s. Not saved.",
                     key, strerror(saved_errno));
        }
        set_status(line, 1);
        return -1;
    }
    apply_local(key, value);
    if (apply_after) {
        start_apply(1);
    } else if (page == PAGE_NETWORK || page == PAGE_MODULES) {
        snprintf(line, sizeof(line),
                 "Saved %s=%s. Press Apply now to use it on the running "
                 "system, or reboot.", key, value[0] ? value : "(empty)");
        set_status(line, 0);
    } else {
        snprintf(line, sizeof(line),
                 "Saved %s=%s. This takes effect at the next boot or "
                 "login.", key, value[0] ? value : "(empty)");
        set_status(line, 0);
    }
    return 0;
}

static void apply_log_feed(const char *data, size_t length) {
    for (size_t i = 0; i < length; i++) {
        char c = data[i];
        if (c == '\r') continue;
        if (c == '\n') {
            apply_partial[apply_partial_length] = 0;
            if (apply_partial[0])
                copy_text(apply_last_line, sizeof(apply_last_line),
                          apply_partial);
            apply_partial_length = 0;
        } else if (apply_partial_length < (int)sizeof(apply_partial) - 1) {
            apply_partial[apply_partial_length++] = c;
        }
    }
}

static void start_apply(int after_save) {
    char line[384];
    if (apply_pid > 0) {
        apply_pending = 1;
        set_status("Saved. Apply is already running; it will run again "
                   "when it finishes.", 0);
        return;
    }
    if (geteuid() != 0) {
        if (after_save) {
            set_status("Saved, but not applied: japconf apply needs root. "
                       "Log in as root, or run japconf apply in a root "
                       "terminal.", 1);
        } else {
            set_status("Cannot apply: japconf apply needs root. Log in as "
                       "root, or run japconf apply in a root terminal.", 1);
        }
        return;
    }
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        snprintf(line, sizeof(line),
                 "Saved, but cannot start /bin/japconf apply: %s",
                 strerror(errno));
        set_status(line, 1);
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        int fd = gui_fd(gui);
        if (fd > 2) close(fd);
        dup2(pipefd[1], 1);
        dup2(pipefd[1], 2);
        close(pipefd[0]);
        close(pipefd[1]);
        char *argv[] = { "japconf", "apply", NULL };
        execv("/bin/japconf", argv);
        fprintf(stderr, "settings: cannot exec /bin/japconf: %s\n",
                strerror(errno));
        fflush(stderr);
        _exit(127);
    }
    close(pipefd[1]);
    if (pid < 0) {
        close(pipefd[0]);
        snprintf(line, sizeof(line),
                 "Saved, but cannot start /bin/japconf apply: %s",
                 strerror(errno));
        set_status(line, 1);
        return;
    }
    apply_pid = pid;
    apply_fd = pipefd[0];
    int flags = fcntl(apply_fd, F_GETFL, 0);
    if (flags >= 0) fcntl(apply_fd, F_SETFL, flags | O_NONBLOCK);
    apply_last_line[0] = 0;
    apply_partial_length = 0;
    set_status("Applying with japconf apply...", 0);
}

static int poll_apply(void) {
    if (apply_pid < 0) return 0;
    char buffer[2048];
    for (;;) {
        ssize_t count = read(apply_fd, buffer, sizeof(buffer));
        if (count > 0) {
            apply_log_feed(buffer, (size_t)count);
            continue;
        }
        break;
    }
    int status = 0;
    pid_t result = waitpid(apply_pid, &status, WNOHANG);
    if (result != apply_pid) return 0;
    for (;;) {
        ssize_t count = read(apply_fd, buffer, sizeof(buffer));
        if (count <= 0) break;
        apply_log_feed(buffer, (size_t)count);
    }
    if (apply_partial_length > 0) {
        apply_partial[apply_partial_length] = 0;
        copy_text(apply_last_line, sizeof(apply_last_line), apply_partial);
        apply_partial_length = 0;
    }
    close(apply_fd);
    apply_fd = -1;
    apply_pid = -1;
    int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    char line[384];
    if (exit_code == 0) {
        snprintf(line, sizeof(line),
                 "Applied with japconf apply.%s%s Desktop theme, "
                 "wallpaper, font and icon changes apply live.",
                 apply_last_line[0] ? " Last step: " : "",
                 apply_last_line);
        set_status(line, 0);
    } else {
        snprintf(line, sizeof(line),
                 "japconf apply failed (exit %d).%s%s Fix the problem "
                 "and press Apply now again.",
                 exit_code, apply_last_line[0] ? " " : "", apply_last_line);
        set_status(line, 1);
    }
    if (apply_pending) {
        apply_pending = 0;
        start_apply(1);
    }
    return 1;
}

static void create_page_widgets(void) {
    for (int i = 0; i < FIELD_COUNT; i++)
        gui_widget_remove(gui, win, WIDGET_FIELD_BASE + i);
    for (int i = 0; i < FIELD_COUNT; i++) {
        if (field_defs[i].page != page) continue;
        gui_textbox(gui, win, WIDGET_FIELD_BASE + i, CONTENT_X,
                    field_defs[i].y, field_defs[i].width, 36, field_text[i]);
    }
}

static void draw_field(int field) {
    const struct field_def *def = &field_defs[field];
    char current[JAPOS_CONFIG_VALUE_MAX];
    current_value(def->key, current, sizeof(current));
    draw_text(CONTENT_X, def->y - 24, COL_INK, def->label);
    int save_x = CONTENT_X + def->width + 12;
    draw_button(HIT_SAVE_FIELD, field, save_x, def->y, 88, 36, "Save", 1, 1);
    if (strcmp(field_text[field], current) != 0)
        draw_text(save_x + 96, def->y + 10, COL_WARN, "Unsaved");
    if (def->page == PAGE_NETWORK) {
        draw_text(CONTENT_X + gui_text_width(def->label, 1) + 16,
                  def->y - 24, COL_MUTED, def->hint);
    } else {
        draw_wrapped(CONTENT_X, def->y + 42, 88, 1, COL_MUTED, def->hint);
    }
    if (field_truncated[field]) {
        draw_text(CONTENT_X, def->y + 60, COL_ERROR,
                  "Current value is longer than the 127-character textbox. "
                  "Saving here is blocked; use japconf in a terminal.");
    }
}

static void draw_choice_group(int group, int y) {
    const struct choice_group *def = &choice_groups[group];
    char current[128];
    current_value(def->key, current, sizeof(current));
    draw_text(CONTENT_X, y, COL_INK, def->label);
    int x = CONTENT_X;
    for (int i = 0; i < def->count; i++) {
        int selected = strcmp(current, def->values[i]) == 0;
        gui_color_t fill = selected ? COL_ACCENT : COL_PANEL;
        gui_color_t text_color = selected ? GUI_WHITE : COL_INK;
        draw_rect_border(x, y + 24, def->button_width, 38, fill,
                         selected ? COL_ACCENT_DARK : COL_BORDER);
        int text_width = gui_text_width(def->labels[i], 1);
        draw_text(x + (def->button_width - text_width) / 2, y + 35,
                  text_color, def->labels[i]);
        add_hit(HIT_CHOICE, group * 10 + i, x, y + 24, def->button_width, 38);
        x += def->button_width + 10;
    }
}

static void draw_toggle(int toggle, int y) {
    char current[16];
    current_value(toggle_keys[toggle], current, sizeof(current));
    int on = strcmp(current, "yes") == 0;
    draw_text(CONTENT_X, y, COL_INK, toggle_labels[toggle]);
    int pill_y = y + 24;
    gui_round_rect(gui, win, CONTENT_X, pill_y, 68, 34, 17,
                   on ? COL_ACCENT : COL_TOGGLE_OFF, COL_BORDER);
    int knob_x = on ? CONTENT_X + 48 : CONTENT_X + 18;
    gui_circle(gui, win, knob_x, pill_y + 17, 12, 1, GUI_WHITE);
    draw_text(CONTENT_X + 82, pill_y + 9, on ? COL_OK : COL_MUTED,
              on ? "On" : "Off");
    add_hit(HIT_TOGGLE, toggle, CONTENT_X, pill_y, 150, 34);
}

static void draw_sidebar(void) {
    gui_fill_rect(gui, win, 0, 0, SIDEBAR_W, win_h, COL_SIDEBAR);
    gui_text(gui, win, 20, 22, 2, GUI_WHITE, "Settings");
    draw_text(20, 62, GUI_RGB(170, 190, 220), "JapOS system");
    for (int i = 0; i < PAGE_COUNT; i++) {
        int y = 104 + i * 52;
        if (i == (int)page) {
            gui_round_rect(gui, win, 12, y, SIDEBAR_W - 24, 42, 8,
                           COL_SIDEBAR_SEL, GUI_TRANSPARENT);
        }
        draw_text(28, y + 13, GUI_WHITE, page_names[i]);
        add_hit(HIT_PAGE, i, 12, y, SIDEBAR_W - 24, 42);
    }
    int note_y = win_h - 118;
    if (geteuid() == 0) {
        draw_wrapped(20, note_y, 19, 4, GUI_RGB(150, 230, 170),
                     "Running as root. Changes can be saved and applied.");
    } else {
        draw_wrapped(20, note_y, 19, 5, GUI_RGB(255, 205, 130),
                     "Not root. Saving and Apply need root.");
    }
}

static void draw_page(void) {
    gui_text(gui, win, CONTENT_X, 24, 2, COL_INK, page_names[page]);
    draw_wrapped(CONTENT_X, 62, 62, 2, COL_MUTED, page_subtitles[page]);
    draw_button(HIT_RELOAD, 0, win_w - 268, 20, 104, 38, "Reload", 0, 1);
    draw_button(HIT_APPLY, 0, win_w - 152, 20, 128, 38,
                apply_pid > 0 ? "Applying" : "Apply now", 1,
                apply_pid < 0);
    gui_line(gui, win, CONTENT_X, 104, win_w - 24, 104, COL_BORDER);
    switch (page) {
    case PAGE_APPEARANCE:
        draw_choice_group(GROUP_THEME, 124);
        draw_choice_group(GROUP_WALLPAPER, 208);
        draw_choice_group(GROUP_FONT_SCALE, 292);
        draw_choice_group(GROUP_ICON_SIZE, 376);
        draw_wrapped(CONTENT_X, 462, 88, 3, COL_MUTED,
                     "Appearance changes are saved at once, applied "
                     "with japconf apply, and shown live by the window "
                     "manager.");
        break;
    case PAGE_SYSTEM:
        draw_field(FIELD_HOSTNAME);
        draw_toggle(TOGGLE_GUI_BOOT, 262);
        draw_choice_group(GROUP_PROFILE, 356);
        draw_wrapped(CONTENT_X, 442, 88, 3, COL_MUTED,
                     "Hostname, graphical boot and profile are read by "
                     "init and the installer at the next boot.");
        break;
    case PAGE_NETWORK:
        draw_choice_group(GROUP_NETWORK_MODE, 124);
        draw_field(FIELD_INTERFACE);
        draw_field(FIELD_ADDRESS);
        draw_field(FIELD_NETMASK);
        draw_field(FIELD_GATEWAY);
        draw_field(FIELD_DNS);
        break;
    case PAGE_MODULES:
        draw_field(FIELD_MODULES);
        draw_field(FIELD_BLACKLIST);
        draw_wrapped(CONTENT_X, 404, 88, 4, COL_MUTED,
                     "auto loads matching drivers at boot, none loads "
                     "only built-in drivers, and a list loads exactly "
                     "those modules. Apply now loads an explicit list on "
                     "the running system. Blacklist changes need a reboot "
                     "and never unload a running module.");
        break;
    case PAGE_USERS:
        draw_toggle(TOGGLE_ALLOW_NEW, 124);
        draw_field(FIELD_AUTOLOGIN);
        draw_wrapped(CONTENT_X, 376, 88, 3, COL_MUTED,
                     "Autologin applies at the next boot or login. Use "
                     "none to always ask for a user name and password.");
        break;
    case PAGE_POWER:
        draw_field(FIELD_IDLE);
        draw_choice_group(GROUP_POWER_BUTTON, 284);
        draw_wrapped(CONTENT_X, 370, 88, 3, COL_MUTED,
                     "Power settings are read by the window manager and "
                     "init. They take effect at the next boot or desktop "
                     "restart.");
        break;
    default:
        break;
    }
}

static void draw_status(void) {
    int y = win_h - 62;
    gui_line(gui, win, CONTENT_X, y - 10, win_w - 24, y - 10, COL_BORDER);
    gui_color_t color = status_is_error ? COL_ERROR : COL_OK;
    if (apply_pid > 0) color = COL_ACCENT;
    draw_wrapped(CONTENT_X, y, 88, 3, color,
                 status_text[0] ? status_text : "Ready.");
}

static void draw_all(void) {
    hit_count = 0;
    gui_clear(gui, win, COL_BG);
    draw_sidebar();
    draw_page();
    draw_status();
    gui_present(gui, win);
}

static void trim_copy(char *dst, size_t cap, const char *src) {
    while (*src && isspace((unsigned char)*src)) src++;
    size_t length = strlen(src);
    while (length && isspace((unsigned char)src[length - 1])) length--;
    if (length >= cap) length = cap - 1;
    memcpy(dst, src, length);
    dst[length] = 0;
}

static void save_field(int field) {
    if (field < 0 || field >= FIELD_COUNT) return;
    if (field_truncated[field]) {
        set_status("Not saved: the current value is longer than the "
                   "127-character textbox, so saving here would truncate "
                   "it. Edit it with japconf in a terminal.", 1);
        draw_all();
        return;
    }
    char value[128];
    trim_copy(value, sizeof(value), field_text[field]);
    int changed = strcmp(value, field_text[field]) != 0;
    if (save_value(field_defs[field].key, value, 0) == 0) {
        copy_text(field_text[field], sizeof(field_text[field]), value);
        if (changed) create_page_widgets();
    }
    draw_all();
}

static void handle_hit(const struct hit_area *hit) {
    char line[320];
    switch (hit->kind) {
    case HIT_PAGE:
        if (hit->arg >= 0 && hit->arg < PAGE_COUNT &&
            hit->arg != (int)page) {
            page = (enum page_kind)hit->arg;
            create_page_widgets();
            snprintf(line, sizeof(line), "%s settings.", page_names[page]);
            set_status(line, 0);
        }
        break;
    case HIT_CHOICE: {
        int group = hit->arg / 10;
        int index = hit->arg % 10;
        if (group < 0 || group >= GROUP_COUNT) break;
        const struct choice_group *def = &choice_groups[group];
        if (index < 0 || index >= def->count) break;
        char current[128];
        current_value(def->key, current, sizeof(current));
        if (strcmp(current, def->values[index]) == 0) {
            snprintf(line, sizeof(line), "%s is already %s.", def->label,
                     def->labels[index]);
            set_status(line, 0);
            break;
        }
        save_value(def->key, def->values[index],
                   page == PAGE_APPEARANCE);
        break;
    }
    case HIT_TOGGLE: {
        if (hit->arg < 0 || hit->arg >= TOGGLE_COUNT) break;
        char current[16];
        current_value(toggle_keys[hit->arg], current, sizeof(current));
        save_value(toggle_keys[hit->arg],
                   strcmp(current, "yes") == 0 ? "no" : "yes", 0);
        break;
    }
    case HIT_SAVE_FIELD:
        save_field(hit->arg);
        return;
    case HIT_APPLY:
        start_apply(0);
        break;
    case HIT_RELOAD: {
        int result = japos_config_load(NULL, &cfg);
        sync_fields_from_cfg();
        create_page_widgets();
        if (result != 0) {
            set_status("Reloaded /etc/japos.conf, but some values were "
                       "invalid and were ignored in favour of defaults. "
                       "Run japconf validate in a terminal.", 1);
        } else {
            set_status("Reloaded /etc/japos.conf. Unsaved textbox edits "
                       "were discarded.", 0);
        }
        break;
    }
    }
    draw_all();
}

static void handle_mouse(const struct gui_event *event) {
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (!(event->buttons & GUI_MOUSE_LEFT)) return;
    for (int i = hit_count - 1; i >= 0; i--) {
        const struct hit_area *hit = &hits[i];
        if (event->x >= hit->x && event->x < hit->x + hit->width &&
            event->y >= hit->y && event->y < hit->y + hit->height) {
            struct hit_area copy = *hit;
            handle_hit(&copy);
            return;
        }
    }
}

int main(void) {
    int load_result = japos_config_load(NULL, &cfg);
    sync_fields_from_cfg();
    if (load_result != 0) {
        set_status("Some values in /etc/japos.conf were invalid and were "
                   "ignored in favour of defaults. Run japconf validate "
                   "in a terminal.", 1);
    } else if (geteuid() != 0) {
        set_status("Not running as root. You can browse settings, but "
                   "saving and Apply need root.", 1);
    } else {
        set_status("Ready. Choices and toggles save at once; textboxes "
                   "save with Save or Enter.", 0);
    }
    gui = gui_connect("settings");
    if (!gui) {
        fprintf(stderr, "settings: cannot connect to the window manager: %s\n",
                strerror(errno));
        fprintf(stderr, "settings: start the desktop with 'ui' first\n");
        return 1;
    }
    win = gui_create_window(gui, "Settings", WIN_W, WIN_H, "settings");
    if (win < 0) {
        fprintf(stderr, "settings: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    create_page_widgets();
    draw_all();
    int result = 1;
    for (;;) {
        struct gui_event event;
        int timeout = apply_pid > 0 ? 100 : -1;
        int event_result = gui_poll_event(gui, &event, timeout);
        if (event_result < 0) break;
        if (poll_apply()) draw_all();
        if (event_result == 0) continue;
        if (event.type == GUI_EV_DISCONNECTED) break;
        if (event.window != win) continue;
        if (event.type == GUI_EV_CLOSE) {
            result = 0;
            break;
        }
        if (event.type == GUI_EV_MOUSE) {
            handle_mouse(&event);
        } else if (event.type == GUI_EV_TEXT) {
            int field = event.widget - WIDGET_FIELD_BASE;
            if (field >= 0 && field < FIELD_COUNT) {
                copy_text(field_text[field], sizeof(field_text[field]),
                          event.text);
                draw_all();
            }
        } else if (event.type == GUI_EV_TEXT_ENTER) {
            int field = event.widget - WIDGET_FIELD_BASE;
            if (field >= 0 && field < FIELD_COUNT) {
                copy_text(field_text[field], sizeof(field_text[field]),
                          event.text);
                save_field(field);
            }
        } else if (event.type == GUI_EV_KEY &&
                   event.key == GUI_KEY_ESCAPE) {
            result = 0;
            break;
        }
    }
    for (int attempt = 0; attempt < 100 && apply_pid > 0; attempt++) {
        if (poll_apply()) continue;
        usleep(100000);
    }
    if (apply_pid > 0) {
        kill(apply_pid, SIGTERM);
        int status = 0;
        while (waitpid(apply_pid, &status, 0) < 0 && errno == EINTR) {
        }
        apply_pid = -1;
    }
    if (apply_fd >= 0) close(apply_fd);
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return result;
}
