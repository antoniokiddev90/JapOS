/* japos-ui - full-screen control center for the JapOS framebuffer console.
 * Uses only ANSI sequences supported by kernel/lib/console.c:
 * CSI H/f, A/B/C/D/G, J, K and SGR 0/1/30-37/40-47/90-97/100-107.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define MENU_ITEMS 7
#define KEY_NONE (-1)
#define KEY_EOF (-2)
#define KEY_UP 128
#define KEY_DOWN 129
#define KEY_RIGHT 130
#define KEY_LEFT 131
#define KEY_PGUP 132
#define KEY_PGDN 133
#define KEY_F1 134

/* Color indexes: 0-7 are standard ANSI colors, 8-15 are bright (SGR 90-97/100-107). */
enum {
    C_BLACK = 0, C_RED = 1, C_GREEN = 2, C_YELLOW = 3,
    C_BLUE = 4, C_MAGENTA = 5, C_CYAN = 6, C_WHITE = 7,
    C_BRED = 8 + C_RED, C_BGREEN = 8 + C_GREEN, C_BYELLOW = 8 + C_YELLOW,
    C_BCYAN = 8 + C_CYAN, C_BWHITE = 8 + C_WHITE
};

enum { VIEW_OVERVIEW = 0, VIEW_PROCESSES, VIEW_NETWORK, VIEW_FILESYSTEMS, VIEW_HELP, VIEW_WELCOME };

static const char *const view_names[VIEW_WELCOME + 1] = {
    "System Overview", "Processes", "Network", "Filesystems", "Help & Keys", "Welcome"
};

struct menu_item {
    const char *title;
    const char *hint;
    const char *program; /* NULL = built-in view */
    int view;
};

static const struct menu_item menu[MENU_ITEMS] = {
    { "Shell",           "Interactive shell",      "/bin/shell", -1 },
    { "Text Editor",     "ANSI text editor",       "/bin/edit",  -1 },
    { "System Overview", "Uptime, memory, CPU",    NULL, VIEW_OVERVIEW },
    { "Processes",       "Live /proc processes",   NULL, VIEW_PROCESSES },
    { "Network",         "Interfaces, routes",     NULL, VIEW_NETWORK },
    { "Filesystems",     "/proc/mounts entries",   NULL, VIEW_FILESYSTEMS },
    { "Help & Keys",     "Keys and builtins",      NULL, VIEW_HELP },
};

static const struct { const char *text; int color; } help_lines[] = {
    { "KEYBOARD SHORTCUTS", C_BYELLOW },
    { "  Up / Down / j / k   Move or scroll",       C_WHITE },
    { "  1 - 7               Jump to menu item",    C_WHITE },
    { "  Enter / Space       Open selection",       C_WHITE },
    { "  R                   Refresh /proc data",   C_WHITE },
    { "  ? or F1             Open or close help",   C_WHITE },
    { "  PgUp / PgDn         Scroll this help",     C_WHITE },
    { "  Q or Esc            Exit the control center", C_WHITE },
    { "", C_WHITE },
    { "SHELL COMMANDS", C_BYELLOW },
    { "  ui        Open this control center",       C_WHITE },
    { "  help      List shell builtins and programs", C_WHITE },
    { "  edit <f>  Open the ANSI text editor",      C_WHITE },
    { "  cat <f>   Read a /proc file directly",     C_WHITE },
    { "", C_WHITE },
    { "LIVE DATA SOURCES", C_BYELLOW },
    { "  /proc/meminfo, /proc/cpuinfo, /proc/uptime", C_BCYAN },
    { "  /proc/stat, /proc/net/*, /proc/mounts",    C_BCYAN },
    { "", C_WHITE },
    { "Status bar and views refresh every 2s.",     C_BGREEN },
};

static struct termios saved_term;
static int term_saved;
static int stdin_nonblock;
static int scr_rows = 25;
static int scr_cols = 80;
static int menu_offset;

struct sys_stats {
    int valid;
    int mem_total;
    int mem_used;
    int mem_pct;
    int heap;
    int procs;
    char uptime[40];
};
static struct sys_stats stats;

static void restore_term(void) {
    if (stdin_nonblock) {
        int flags = fcntl(0, F_GETFL, 0);
        if (flags >= 0) fcntl(0, F_SETFL, flags & ~O_NONBLOCK);
        stdin_nonblock = 0;
    }
    if (term_saved) {
        tcsetattr(0, TCSANOW, &saved_term);
        term_saved = 0;
    }
    fputs("\033[0m\033[2J\033[H", stdout);
    fflush(stdout);
}

static int enter_raw(void) {
    struct termios raw;
    if (tcgetattr(0, &saved_term) != 0) return -1;
    raw = saved_term;
    raw.c_lflag &= (unsigned int)~(ICANON | ECHO);
    if (tcsetattr(0, TCSANOW, &raw) != 0) return -1;
    int flags = fcntl(0, F_GETFL, 0);
    if (flags >= 0 && !(flags & O_NONBLOCK)) {
        if (fcntl(0, F_SETFL, flags | O_NONBLOCK) == 0) stdin_nonblock = 1;
    }
    term_saved = 1;
    atexit(restore_term);
    return 0;
}

static void detect_screen(void) {
    struct winsize ws;
    if (ioctl(0, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 4 && ws.ws_col > 20) {
        scr_rows = ws.ws_row;
        scr_cols = ws.ws_col;
    }
    if (scr_rows > 80) scr_rows = 80;
    if (scr_cols > 240) scr_cols = 240;
}

static void layout_metrics(int *menu_w, int *panel_col, int *panel_w, int *body_h, int *step) {
    int mw = scr_cols >= 60 ? 26 : (scr_cols >= 40 ? 20 : 14);
    int pc = mw + 3;
    int pw = scr_cols - pc - 1;
    int bh = scr_rows - 7;
    if (bh < 1) bh = 1;
    int st = (bh >= MENU_ITEMS * 2 + 2) ? 2 : 1;
    *menu_w = mw;
    *panel_col = pc;
    *panel_w = pw;
    *body_h = bh;
    *step = st;
}

static void put_at(int row, int col, int fg, int bg, const char *fmt, ...) {
    char text[512];
    va_list ap;
    if (row < 1 || row > scr_rows || col < 1 || col > scr_cols) return;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    int max_chars = scr_cols - col + 1;
    if (max_chars > (int)sizeof(text)) max_chars = (int)sizeof(text);
    if (max_chars < 1) return;
    text[max_chars - 1] = 0;

    int fg_code = (fg & 8) ? (90 + (fg & 7)) : (30 + (fg & 7));
    int bg_code = (bg & 8) ? (100 + (bg & 7)) : (40 + (bg & 7));
    printf("\033[%d;%dH\033[%d;%dm%s\033[0m", row, col, fg_code, bg_code, text);
}

static void hline(int row, int col, int width, int fg, int bg) {
    char bar[241];
    int n = width;
    if (n > (int)sizeof(bar) - 1) n = (int)sizeof(bar) - 1;
    if (n < 0) n = 0;
    memset(bar, ' ', (size_t)n);
    bar[n] = 0;
    put_at(row, col, fg, bg, "%s", bar);
}

static void box(int row, int col, int height, int width, const char *title) {
    if (height < 3 || width < 6) return;
    int last_row = row + height - 1;
    int last_col = col + width - 1;
    char line[241];
    int span = width;
    if (span > (int)sizeof(line) - 1) span = (int)sizeof(line) - 1;
    if (span < 2) return;
    memset(line, '-', (size_t)span);
    line[0] = '+';
    line[span - 1] = '+';
    line[span] = 0;
    put_at(row, col, C_CYAN, C_BLACK, "%s", line);
    put_at(last_row, col, C_CYAN, C_BLACK, "%s", line);
    for (int r = row + 1; r < last_row; r++) {
        put_at(r, col, C_CYAN, C_BLACK, "|");
        put_at(r, last_col, C_CYAN, C_BLACK, "|");
    }
    if (title && *title) {
        put_at(row, col + 2, C_BWHITE, C_BLUE, " %s ", title);
    }
}

static int read_text(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    buf[n] = 0;
    fclose(f);
    return (int)n;
}

static int find_kv_i(const char *text, const char *key) {
    size_t len = strlen(key);
    const char *line = text;
    while (*line) {
        const char *end = strchr(line, '\n');
        size_t line_len = end ? (size_t)(end - line) : strlen(line);
        if (line_len > len && strncmp(line, key, len) == 0) {
            return atoi(line + len);
        }
        if (!end) break;
        line = end + 1;
    }
    return -1;
}

static const char *find_kv_str(const char *text, const char *key, char *out, size_t cap) {
    size_t len = strlen(key);
    const char *line = text;
    while (*line) {
        const char *end = strchr(line, '\n');
        size_t line_len = end ? (size_t)(end - line) : strlen(line);
        if (line_len > len && strncmp(line, key, len) == 0) {
            const char *p = line + len;
            while (*p == ' ' || *p == '\t') p++;
            size_t out_len = 0;
            while (*p && *p != '\n' && out_len + 1 < cap) out[out_len++] = *p++;
            out[out_len] = 0;
            return out;
        }
        if (!end) break;
        line = end + 1;
    }
    out[0] = 0;
    return out;
}

static int count_processes(void) {
    DIR *d = opendir("/proc");
    if (!d) return 0;
    int count = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *p = e->d_name;
        if (!*p) continue;
        int numeric = 1;
        for (; *p; p++) {
            if (*p < '0' || *p > '9') { numeric = 0; break; }
        }
        if (numeric) count++;
    }
    closedir(d);
    return count;
}

static void refresh_stats(void) {
    char mem[8192], up[256];
    stats.valid = 0;
    stats.mem_total = stats.mem_used = stats.mem_pct = stats.heap = 0;
    if (read_text("/proc/meminfo", mem, sizeof(mem)) >= 0) {
        int total = find_kv_i(mem, "MemTotal:");
        int free_kb = find_kv_i(mem, "MemFree:");
        stats.heap = find_kv_i(mem, "HeapUsed:");
        if (total >= 0 && free_kb >= 0) {
            stats.mem_total = total;
            stats.mem_used = total - free_kb;
            stats.mem_pct = total > 0 ? (stats.mem_used * 100) / total : 0;
            stats.valid = 1;
        }
    }
    int secs = 0;
    if (read_text("/proc/uptime", up, sizeof(up)) >= 0) secs = atoi(up);
    if (secs < 0) secs = 0;
    snprintf(stats.uptime, sizeof(stats.uptime), "%dd %02d:%02d",
             secs / 86400, (secs / 3600) % 24, (secs / 60) % 60);
    stats.procs = count_processes();
}

static void draw_header(void) {
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char stamp[64];
    if (tm) {
        const char *fmt = scr_cols < 48 ? "%H:%M:%S" : "%Y-%m-%d %H:%M:%S";
        strftime(stamp, sizeof(stamp), fmt, tm);
    } else {
        snprintf(stamp, sizeof(stamp), "--:--:--");
    }
    hline(1, 1, scr_cols, C_BWHITE, C_BLUE);
    put_at(1, 2, C_BWHITE, C_BLUE, " JapOS Control Center ");
    int label_len = (int)strlen(stamp) + 2;
    int col = scr_cols - label_len;
    if (col > 24) put_at(1, col, C_BWHITE, C_RED, " %s ", stamp);
}

static void draw_status(int active_view) {
    hline(2, 1, scr_cols, C_WHITE, C_BLACK);
    int col = 2;
    if (stats.valid) {
        int bar_w = 10;
        int filled = (stats.mem_pct * bar_w + 50) / 100;
        if (filled > bar_w) filled = bar_w;
        char bar[16];
        for (int i = 0; i < bar_w; i++) bar[i] = i < filled ? '#' : '.';
        bar[bar_w] = 0;
        int bar_fg = stats.mem_pct >= 90 ? C_BRED : (stats.mem_pct >= 70 ? C_BYELLOW : C_BGREEN);
        put_at(2, col, C_BCYAN, C_BLACK, "MEM");
        col += 4;
        put_at(2, col, bar_fg, C_BLACK, "[%s]", bar);
        col += bar_w + 3;
        char pct[16];
        snprintf(pct, sizeof(pct), "%d%%", stats.mem_pct);
        put_at(2, col, C_BWHITE, C_BLACK, "%s", pct);
        col += (int)strlen(pct) + 2;
    } else {
        put_at(2, col, C_BRED, C_BLACK, "MEM n/a");
        col += 9;
    }
    char procs[24];
    snprintf(procs, sizeof(procs), "PROCS %d", stats.procs);
    if (col + (int)strlen(procs) + 2 <= scr_cols) {
        put_at(2, col, C_BCYAN, C_BLACK, "%s", procs);
        col += (int)strlen(procs) + 2;
    }
    char up[32];
    snprintf(up, sizeof(up), "UP %s", stats.uptime);
    if (col + (int)strlen(up) + 2 <= scr_cols) {
        put_at(2, col, C_BCYAN, C_BLACK, "%s", up);
        col += (int)strlen(up) + 2;
    }
    const char *name = view_names[active_view <= VIEW_WELCOME ? active_view : VIEW_WELCOME];
    int vcol = scr_cols - (int)strlen(name) - 4;
    if (vcol > col) put_at(2, vcol, C_BWHITE, C_MAGENTA, " %s ", name);
}

static void draw_frame(int selected, int active_view) {
    int menu_w, panel_col, panel_w, body_h, step;
    layout_metrics(&menu_w, &panel_col, &panel_w, &body_h, &step);

    fputs("\033[2J", stdout);
    draw_header();
    draw_status(active_view);

    int box_h = scr_rows - 3;
    box(3, 1, box_h, menu_w, "Menu");
    if (panel_w >= 8) box(3, panel_col, box_h, panel_w, view_names[active_view]);

    for (int i = menu_offset; i < MENU_ITEMS; i++) {
        int row = 4 + (i - menu_offset) * step;
        if (row > 4 + body_h - 1) break;
        int is_sel = (i == selected);
        char label[48];
        int label_w = menu_w - 4;
        if (label_w > (int)sizeof(label) - 1) label_w = (int)sizeof(label) - 1;
        if (label_w < 1) break;
        snprintf(label, (size_t)label_w + 1, " %d %s", i + 1, menu[i].title);
        put_at(row, 3, is_sel ? C_BLACK : C_BWHITE, is_sel ? C_BYELLOW : C_BLACK, "%s", label);
        if (is_sel && step == 2 && row + 1 <= 4 + body_h - 1) {
            char hint[40];
            int hint_w = menu_w - 6;
            if (hint_w > (int)sizeof(hint) - 1) hint_w = (int)sizeof(hint) - 1;
            if (hint_w > 0) {
                snprintf(hint, (size_t)hint_w + 1, "%s", menu[i].hint);
                put_at(row + 1, 5, C_BYELLOW, C_BLACK, "%s", hint);
            }
        }
    }

    int foot = scr_rows;
    hline(foot, 1, scr_cols, C_BWHITE, C_BLUE);
    if (active_view == VIEW_HELP) {
        put_at(foot, 2, C_BWHITE, C_BLUE,
               " Up/Dn or PgUp/PgDn: scroll   ?: close help   Q: exit ");
    } else {
        put_at(foot, 2, C_BWHITE, C_BLUE,
               " Up/Dn or 1-7: select   Enter: open   R: refresh   ?: help   Q: exit ");
    }
    fflush(stdout);
}

static void view_overview(int top, int height, int col, int width) {
    char cpu[4096];
    int row = top;
    if (read_text("/proc/cpuinfo", cpu, sizeof(cpu)) < 0) strcpy(cpu, "unavailable\n");

    char model[256];
    find_kv_str(cpu, "model name\t:", model, sizeof(model));
    if (!model[0]) snprintf(model, sizeof(model), "x86_64 Virtual CPU");

    put_at(row++, col, C_BGREEN, C_BLACK, "Kernel      : %s", "JapOS 1.5 x86_64");
    if (row < top + height) put_at(row++, col, C_WHITE, C_BLACK, "CPU         : %s", model);
    if (row < top + height) put_at(row++, col, C_WHITE, C_BLACK, "Processes   : %d", stats.procs);
    if (row < top + height) put_at(row++, col, C_WHITE, C_BLACK, "Uptime      : %s", stats.uptime);
    if (row < top + height) {
        put_at(row++, col, C_BCYAN, C_BLACK, "Memory      : %d / %d kB (%d%%)",
               stats.mem_used, stats.mem_total, stats.mem_pct);
    }
    if (row < top + height) put_at(row++, col, C_WHITE, C_BLACK, "Kernel heap : %d kB", stats.heap);
    if (row + 1 < top + height) {
        int bar_w = width - 12;
        if (bar_w > 40) bar_w = 40;
        if (bar_w < 4) bar_w = 4;
        int filled = (stats.mem_pct * bar_w + 50) / 100;
        if (filled > bar_w) filled = bar_w;
        int bar_fg = stats.mem_pct >= 90 ? C_BRED : (stats.mem_pct >= 70 ? C_BYELLOW : C_BGREEN);
        char bar[64];
        for (int i = 0; i < bar_w && i < (int)sizeof(bar) - 1; i++) {
            bar[i] = i < filled ? '#' : '.';
        }
        bar[bar_w] = 0;
        put_at(row++, col, bar_fg, C_BLACK, "  [%s]", bar);
    }
    if (row + 2 < top + height) {
        row += 2;
        if (width > 20) hline(row++, col, width - 2, C_CYAN, C_BLACK);
        put_at(row++, col, C_BYELLOW, C_BLACK, "Shortcuts");
        put_at(row++, col, C_WHITE, C_BLACK, "  ui      open this control center");
        if (row < top + height) put_at(row++, col, C_WHITE, C_BLACK, "  edit    edit a file with the ANSI editor");
        if (row < top + height) put_at(row++, col, C_WHITE, C_BLACK, "  help    list shell builtins and programs");
        if (row < top + height) put_at(row++, col, C_BCYAN, C_BLACK, "  ?       open the in-app help view");
    }
}

static int view_lines(int top, int height, int col, int width, const char *text, int max_lines) {
    int row = top;
    const char *p = text;
    int count = 0;
    if (!text || !*text) {
        if (row < top + height) put_at(row, col, C_BRED, C_BLACK, "No data available (/proc entry missing).");
        return row - top;
    }
    while (*p && row < top + height && count < max_lines) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        char line[256];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        if (width > 0 && len > (size_t)width) len = (size_t)width;
        memcpy(line, p, len);
        line[len] = 0;
        put_at(row++, col, C_WHITE, C_BLACK, "%s", line);
        count++;
        if (!end) break;
        p = end + 1;
    }
    return row - top;
}

static void view_processes(int top, int height, int col, int width) {
    char stat[16384];
    if (read_text("/proc/stat", stat, sizeof(stat)) < 0) {
        put_at(top, col, C_BRED, C_BLACK, "/proc/stat unavailable");
        return;
    }
    if (top < top + height) {
        put_at(top, col, C_BCYAN, C_BLACK, "Process table: %d active (/proc/stat)", stats.procs);
        view_lines(top + 1, height - 1, col, width, stat, height - 1);
    }
}

static void view_network(int top, int height, int col, int width) {
    char dev[8192], route[8192], arp[8192];
    int row = top;
    if (read_text("/proc/net/dev", dev, sizeof(dev)) >= 0) {
        put_at(row++, col, C_BCYAN, C_BLACK, "Interfaces (/proc/net/dev)");
        row += view_lines(row, top + height - row, col, width, dev, 6);
    }
    if (row < top + height && read_text("/proc/net/route", route, sizeof(route)) >= 0) {
        row++;
        if (row < top + height) put_at(row++, col, C_BCYAN, C_BLACK, "Routes (/proc/net/route)");
        row += view_lines(row, top + height - row, col, width, route, 5);
    }
    if (row < top + height && read_text("/proc/net/arp", arp, sizeof(arp)) >= 0) {
        row++;
        if (row < top + height) put_at(row++, col, C_BCYAN, C_BLACK, "ARP (/proc/net/arp)");
        view_lines(row, top + height - row, col, width, arp, 4);
    }
}

static void view_filesystems(int top, int height, int col, int width) {
    char mounts[16384];
    if (read_text("/proc/mounts", mounts, sizeof(mounts)) < 0) {
        put_at(top, col, C_BRED, C_BLACK, "/proc/mounts unavailable");
        return;
    }
    put_at(top, col, C_BCYAN, C_BLACK, "Mount points (/proc/mounts)");
    view_lines(top + 1, height - 1, col, width, mounts, height - 1);
}

static void view_help(int top, int height, int col, int width, int offset) {
    int total = (int)(sizeof(help_lines) / sizeof(help_lines[0]));
    if (offset < 0) offset = 0;
    if (offset > total) offset = total;
    int row = top;
    for (int i = offset; i < total && row < top + height; i++) {
        char line[256];
        size_t len = strlen(help_lines[i].text);
        if (width > 0 && len > (size_t)width) len = (size_t)width;
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, help_lines[i].text, len);
        line[len] = 0;
        put_at(row++, col, help_lines[i].color, C_BLACK, "%s", line);
    }
}

static void draw_view(int view, int top, int height, int col, int width, int help_offset) {
    switch (view) {
    case VIEW_OVERVIEW:   view_overview(top, height, col, width); break;
    case VIEW_PROCESSES:  view_processes(top, height, col, width); break;
    case VIEW_NETWORK:    view_network(top, height, col, width); break;
    case VIEW_FILESYSTEMS: view_filesystems(top, height, col, width); break;
    case VIEW_HELP:       view_help(top, height, col, width, help_offset); break;
    default:
        put_at(top, col, C_BGREEN, C_BLACK, "Welcome to JapOS 1.5");
        put_at(top + 2, col, C_WHITE, C_BLACK, "Select an item on the left and press Enter.");
        break;
    }
}

static void launch_program(const char *path) {
    char *argv[2];
    extern char **environ;
    argv[0] = (char *)path;
    argv[1] = NULL;
    restore_term();
    pid_t pid = fork();
    if (pid == 0) {
        execve(path, argv, environ);
        _exit(127);
    }
    if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
    }
    detect_screen();
    enter_raw();
}

static int read_byte(int tries) {
    unsigned char c;
    for (int i = 0; i < tries; i++) {
        ssize_t n = read(0, &c, 1);
        if (n == 1) return (int)c;
        if (n == 0) return KEY_EOF;
        if (errno != EAGAIN && errno != EINTR) return KEY_EOF;
        usleep(10000);
    }
    return KEY_NONE;
}

static int read_key(void) {
    int c = read_byte(1);
    if (c <= 0) return c;
    if (c != 27) return c;
    int s0 = read_byte(3);
    if (s0 == KEY_EOF) return KEY_EOF;
    if (s0 == KEY_NONE || s0 != '[') return 27;
    int s1 = read_byte(3);
    if (s1 == KEY_EOF) return KEY_EOF;
    if (s1 == KEY_NONE) return 27;
    if (s1 == 'A') return KEY_UP;
    if (s1 == 'B') return KEY_DOWN;
    if (s1 == 'C') return KEY_RIGHT;
    if (s1 == 'D') return KEY_LEFT;
    if (s1 == '5' || s1 == '6') {
        int tilde = read_byte(3);
        if (tilde == '~') return s1 == '5' ? KEY_PGUP : KEY_PGDN;
        return 27;
    }
    if (s1 == 'O') {
        if (read_byte(3) == 'P') return KEY_F1;
    }
    return 27;
}

static void clamp_menu(int selected) {
    int menu_w, panel_col, panel_w, body_h, step;
    layout_metrics(&menu_w, &panel_col, &panel_w, &body_h, &step);
    int slots = body_h / step;
    if (slots < 1) slots = 1;
    if (selected < menu_offset) menu_offset = selected;
    if (selected >= menu_offset + slots) menu_offset = selected - slots + 1;
    if (menu_offset < 0) menu_offset = 0;
}

int main(void) {
    int selected = 2;
    int active_view = VIEW_OVERVIEW;
    int help_offset = 0;
    int refresh_needed = 1;
    int body_h = scr_rows - 7;
    struct timespec last, now;

    detect_screen();
    if (enter_raw() != 0) {
        fprintf(stderr, "japos-ui: cannot set raw mode on stdin\n");
        return 1;
    }
    clock_gettime(CLOCK_MONOTONIC, &last);

    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec - last.tv_sec >= 2) {
            refresh_needed = 1;
            last = now;
        }
        if (refresh_needed) {
            int menu_w, panel_col, panel_w, step;
            layout_metrics(&menu_w, &panel_col, &panel_w, &body_h, &step);
            clamp_menu(selected);
            refresh_stats();
            draw_frame(selected, active_view);
            if (panel_w >= 8) {
                draw_view(active_view, 5, body_h, panel_col + 2, panel_w - 4, help_offset);
            }
            fflush(stdout);
            refresh_needed = 0;
        }
        int key = read_key();
        if (key == KEY_NONE) {
            usleep(50000);
            continue;
        }
        if (key == KEY_EOF || key == 'q' || key == 'Q' || key == 27) break;

        if (active_view == VIEW_HELP) {
            int help_page = body_h > 2 ? body_h - 2 : 1;
            if (key == KEY_DOWN || key == 'j' || key == 'J') {
                help_offset++;
                refresh_needed = 1;
            } else if (key == KEY_UP || key == 'k' || key == 'K') {
                if (help_offset > 0) help_offset--;
                refresh_needed = 1;
            } else if (key == KEY_PGDN) {
                help_offset += help_page;
                refresh_needed = 1;
            } else if (key == KEY_PGUP) {
                help_offset -= help_page;
                if (help_offset < 0) help_offset = 0;
                refresh_needed = 1;
            } else if (key == '?' || key == '/' || key == KEY_F1) {
                active_view = VIEW_OVERVIEW;
                help_offset = 0;
                refresh_needed = 1;
            } else if (key >= '1' && key <= '0' + MENU_ITEMS) {
                selected = key - '1';
                active_view = menu[selected].view;
                help_offset = 0;
                refresh_needed = 1;
            } else if (key == 'r' || key == 'R') {
                refresh_needed = 1;
            }
            continue;
        }

        if (key == KEY_UP || key == 'k' || key == 'K' || key == KEY_LEFT) {
            selected = (selected + MENU_ITEMS - 1) % MENU_ITEMS;
            refresh_needed = 1;
        } else if (key == KEY_DOWN || key == 'j' || key == 'J' || key == KEY_RIGHT) {
            selected = (selected + 1) % MENU_ITEMS;
            refresh_needed = 1;
        } else if (key >= '1' && key <= '0' + MENU_ITEMS) {
            selected = key - '1';
            refresh_needed = 1;
        } else if (key == '?' || key == '/' || key == KEY_F1) {
            active_view = VIEW_HELP;
            help_offset = 0;
            refresh_needed = 1;
        } else if (key == 'r' || key == 'R') {
            refresh_needed = 1;
        } else if (key == '\n' || key == '\r' || key == ' ') {
            if (menu[selected].program) {
                launch_program(menu[selected].program);
            } else {
                active_view = menu[selected].view;
                help_offset = 0;
            }
            refresh_needed = 1;
        }
    }
    restore_term();
    return 0;
}
