/* japos-ui - full-screen control center for the JapOS framebuffer console.
 * Uses only ANSI sequences supported by kernel/lib/console.c (CSI H, J, K, SGR)
 * and the existing userland libc, so it needs no kernel changes.
 */
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define MENU_ITEMS 6

struct menu_item {
    const char *title;
    const char *hint;
    const char *program; /* NULL = built-in view */
    int view;
};

static const struct menu_item menu[MENU_ITEMS] = {
    { "Shell",           "Interactive JapOS shell",          "/bin/shell", -1 },
    { "Text Editor",     "Full-screen ANSI editor",         "/bin/edit",  -1 },
    { "System Overview", "Uptime, memory and CPU",           NULL,          0 },
    { "Processes",       "Live /proc process table",        NULL,          1 },
    { "Network",         "Interfaces, routes and ARP",      NULL,          2 },
    { "Filesystems",     "Mount points from /proc/mounts",  NULL,          3 },
};

static struct termios saved_term;
static int term_saved;
static int scr_rows = 25;
static int scr_cols = 80;

static void restore_term(void) {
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

static void put_at(int row, int col, int fg, int bg, const char *fmt, ...) {
    char text[512];
    va_list ap;
    if (row < 1 || row > scr_rows || col < 1 || col > scr_cols) return;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    int max_chars = scr_cols - col + 1;
    if (max_chars < 1) return;
    text[max_chars - 1] = 0;
    printf("\033[%d;%dH\033[%d;%dm\033[%dm%s\033[0m",
           row, col, 30 + (fg & 7), 40 + (bg & 7), text);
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
    for (int r = row; r <= last_row; r++) {
        put_at(r, col, 6, 0, "|");
        put_at(r, last_col, 6, 0, "|");
    }
    for (int c = col + 1; c < last_col; c++) {
        put_at(row, c, 6, 0, "-");
        put_at(last_row, c, 6, 0, "-");
    }
    if (title && *title) {
        put_at(row, col + 2, 7, 0, " %s ", title);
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

static void draw_clock(void) {
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char stamp[64];
    if (tm) strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", tm);
    else snprintf(stamp, sizeof(stamp), "--:--:--");
    put_at(1, scr_cols - 22, 7, 3, " %s ", stamp);
}

static void draw_frame(int selected, int active_view) {
    int body_top = 4;
    int body_h = scr_rows - 5;
    int menu_w = 26;
    int panel_col = menu_w + 3;
    int panel_w = scr_cols - panel_col - 1;

    fputs("\033[2J", stdout);
    hline(1, 1, scr_cols, 7, 3);
    put_at(1, 2, 0, 3, " JapOS Control Center ");
    draw_clock();

    box(3, 1, body_h + 2, menu_w, " Menu ");
    box(3, panel_col, body_h + 2, panel_w,
        active_view == 0 ? " System Overview " :
        active_view == 1 ? " Processes " :
        active_view == 2 ? " Network " :
        active_view == 3 ? " Filesystems " : " Welcome ");

    for (int i = 0; i < MENU_ITEMS; i++) {
        int row = body_top + i * 2;
        if (row > body_top + body_h - 2) break;
        int is_sel = (i == selected);
        put_at(row, 3, is_sel ? 0 : 15, is_sel ? 3 : 0,
               " %d %-20s", i + 1, menu[i].title);
        if (is_sel && row + 1 <= body_top + body_h - 2) {
            put_at(row + 1, 5, 11, 0, "%s", menu[i].hint);
        }
    }

    int foot = scr_rows;
    hline(foot, 1, scr_cols, 7, 4);
    put_at(foot, 2, 0, 4,
           " Up/Down or 1-6: select   Enter: open   R: refresh   Q: exit ");
    fflush(stdout);
}

static void view_overview(int top, int height, int col, int width) {
    char mem[8192], cpu[4096], up[256];
    int row = top;
    if (read_text("/proc/meminfo", mem, sizeof(mem)) < 0) strcpy(mem, "unavailable\n");
    if (read_text("/proc/cpuinfo", cpu, sizeof(cpu)) < 0) strcpy(cpu, "unavailable\n");
    if (read_text("/proc/uptime", up, sizeof(up)) < 0) strcpy(up, "0.0 0.0\n");

    int total = find_kv_i(mem, "MemTotal:");
    int free_kb = find_kv_i(mem, "MemFree:");
    int heap = find_kv_i(mem, "HeapUsed:");
    int used = (total >= 0 && free_kb >= 0) ? total - free_kb : 0;
    int pct = total > 0 ? (used * 100) / total : 0;

    char model[256];
    find_kv_str(cpu, "model name\t:", model, sizeof(model));
    if (!model[0]) snprintf(model, sizeof(model), "x86_64 Virtual CPU");

    put_at(row++, col, 11, 0, "Kernel      : %s", "JapOS 1.0 x86_64");
    if (row < top + height) put_at(row++, col, 15, 0, "CPU         : %s", model);
    if (row < top + height) put_at(row++, col, 15, 0, "Processes   : %d", count_processes());
    if (row < top + height) put_at(row++, col, 15, 0, "Uptime      : %s", up);
    if (row < top + height) {
        put_at(row++, col, 11, 0, "Memory      : %d / %d kB (%d%%)", used, total, pct);
    }
    if (row < top + height) {
        put_at(row++, col, 15, 0, "Kernel heap : %d kB", heap);
    }
    if (row + 1 < top + height) {
        int bar_w = width - 12;
        if (bar_w > 40) bar_w = 40;
        if (bar_w < 4) bar_w = 4;
        int filled = (pct * bar_w) / 100;
        char bar[64];
        for (int i = 0; i < bar_w && i < (int)sizeof(bar) - 1; i++) {
            bar[i] = i < filled ? '#' : '.';
        }
        bar[bar_w] = 0;
        put_at(row++, col, 10, 0, "  [%s]", bar);
    }
    if (row + 2 < top + height) {
        row += 2;
        put_at(row++, col, 14, 0, "Shortcuts");
        put_at(row++, col, 7, 0, "  ui      open this control center from the shell");
        put_at(row++, col, 7, 0, "  edit    edit a file with the ANSI text editor");
        put_at(row++, col, 7, 0, "  help    list all shell builtins and programs");
    }
}

static void view_lines(int top, int height, int col, const char *title,
                       const char *text, int max_lines) {
    int row = top;
    const char *p = text;
    int count = 0;
    if (!text || !*text) {
        put_at(row, col, 12, 0, "No data available (/proc entry missing).");
        return;
    }
    while (*p && row < top + height && count < max_lines) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        char line[256];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = 0;
        put_at(row++, col, 7, 0, "%s", line);
        count++;
        if (!end) break;
        p = end + 1;
    }
    (void)title;
}

static void view_processes(int top, int height, int col, int width) {
    char stat[16384];
    if (read_text("/proc/stat", stat, sizeof(stat)) < 0) {
        put_at(top, col, 12, 0, "/proc/stat unavailable");
        return;
    }
    view_lines(top, height, col, "Processes", stat, height);
    (void)width;
}

static void view_network(int top, int height, int col, int width) {
    char dev[8192], route[8192], arp[8192];
    int row = top;
    (void)width;
    if (read_text("/proc/net/dev", dev, sizeof(dev)) >= 0) {
        put_at(row++, col, 11, 0, "Interfaces (/proc/net/dev)");
        row = row < top + height ? row : top + height;
        view_lines(row, height - (row - top), col, "dev", dev, 6);
        row += 7;
    }
    if (row < top + height && read_text("/proc/net/route", route, sizeof(route)) >= 0) {
        put_at(row++, col, 11, 0, "Routes (/proc/net/route)");
        view_lines(row, height - (row - top), col, "route", route, 5);
        row += 6;
    }
    if (row < top + height && read_text("/proc/net/arp", arp, sizeof(arp)) >= 0) {
        put_at(row++, col, 11, 0, "ARP (/proc/net/arp)");
        view_lines(row, height - (row - top), col, "arp", arp, 4);
    }
}

static void view_filesystems(int top, int height, int col, int width) {
    char mounts[16384];
    (void)width;
    if (read_text("/proc/mounts", mounts, sizeof(mounts)) < 0) {
        put_at(top, col, 12, 0, "/proc/mounts unavailable");
        return;
    }
    view_lines(top, height, col, "Mounts", mounts, height);
}

static void draw_view(int view, int top, int height, int col, int width) {
    switch (view) {
    case 0: view_overview(top, height, col, width); break;
    case 1: view_processes(top, height, col, width); break;
    case 2: view_network(top, height, col, width); break;
    case 3: view_filesystems(top, height, col, width); break;
    default:
        put_at(top, col, 11, 0, "Welcome to JapOS");
        put_at(top + 2, col, 7, 0, "Select an item on the left and press Enter.");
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

static int read_key(void) {
    unsigned char c;
    if (read(0, &c, 1) != 1) return -1;
    if (c != 27) return c;
    unsigned char seq[2];
    if (read(0, &seq[0], 1) != 1 || seq[0] != '[') return 27;
    if (read(0, &seq[1], 1) != 1) return 27;
    if (seq[1] == 'A') return 128; /* Up */
    if (seq[1] == 'B') return 129; /* Down */
    return 27;
}

int main(void) {
    int selected = 0;
    int active_view = 4;
    int refresh_needed = 1;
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
            int body_top = 5;
            int body_h = scr_rows - 7;
            int menu_w = 26;
            int panel_col = menu_w + 3;
            int panel_w = scr_cols - panel_col - 1;
            draw_frame(selected, active_view);
            draw_view(active_view, body_top, body_h, panel_col + 2, panel_w - 3);
            fflush(stdout);
            refresh_needed = 0;
        }
        int key = read_key();
        if (key < 0 || key == 'q' || key == 'Q') break;
        if (key == 128 || key == 'k' || key == 'K') {
            selected = (selected + MENU_ITEMS - 1) % MENU_ITEMS;
            refresh_needed = 1;
        } else if (key == 129 || key == 'j' || key == 'J') {
            selected = (selected + 1) % MENU_ITEMS;
            refresh_needed = 1;
        } else if (key >= '1' && key <= '0' + MENU_ITEMS) {
            selected = key - '1';
            refresh_needed = 1;
        } else if (key == 'r' || key == 'R') {
            refresh_needed = 1;
        } else if (key == '\n' || key == '\r' || key == ' ') {
            if (menu[selected].program) {
                launch_program(menu[selected].program);
            } else {
                active_view = menu[selected].view;
            }
            refresh_needed = 1;
        }
    }
    restore_term();
    return 0;
}
