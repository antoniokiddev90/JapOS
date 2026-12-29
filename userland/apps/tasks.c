#include <dirent.h>
#include <errno.h>
#include <gui.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WIN_W 640
#define WIN_H 460
#define MAX_PROCS 256
#define ROW_H 20
#define ROWS_Y 104
#define MAX_VISIBLE 32

#define WIDGET_REFRESH 1
#define WIDGET_KILL 2
#define WIDGET_FORCE_KILL 3

#define COL_BG GUI_RGB(238, 242, 247)
#define COL_INK GUI_RGB(24, 32, 48)
#define COL_MUTED GUI_RGB(96, 108, 128)
#define COL_ACCENT GUI_RGB(47, 111, 237)
#define COL_BORDER GUI_RGB(180, 192, 210)
#define COL_ROW_A GUI_WHITE
#define COL_ROW_B GUI_RGB(244, 247, 251)
#define COL_SELECTED GUI_RGB(220, 232, 250)
#define COL_WARN GUI_RGB(160, 90, 0)
#define COL_ERROR GUI_RGB(190, 40, 40)
#define COL_OK GUI_RGB(30, 130, 60)

enum {
    STATUS_NORMAL = 0,
    STATUS_WARN,
    STATUS_ERROR,
    STATUS_OK
};

struct proc_info {
    int pid;
    int ppid;
    int uid;
    int priority;
    char name[64];
    char state[24];
};

struct row_cache {
    char text[96];
    int selected;
    int zombie;
    int valid;
};

static gui_t *gui;
static int win;
static int win_w;
static int win_h;
static int visible_rows;

static struct proc_info procs[MAX_PROCS];
static struct proc_info scratch[MAX_PROCS];
static int proc_count;
static int selected_pid = -1;
static int scroll_offset;
static int armed_pid;
static int armed_sig;
static int buttons_armed_sig;

static char status_text[192];
static int status_kind;
static char count_text[96];

static struct row_cache row_caches[MAX_VISIBLE];
static char count_cache[96];
static char status_cache[192];
static int status_cache_kind = -1;
static int prev_scroll_count = -1;
static int prev_scroll_offset = -1;

static void set_status(int kind, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status_text, sizeof(status_text), fmt, ap);
    va_end(ap);
    status_kind = kind;
}

static void set_default_status(void) {
    set_status(STATUS_NORMAL,
               "Select a process, then Kill (or Delete). "
               "Killing asks for confirmation.");
}

static int selected_index(void) {
    for (int i = 0; i < proc_count; i++) {
        if (procs[i].pid == selected_pid) return i;
    }
    return -1;
}

static int pid_exists(int pid) {
    for (int i = 0; i < proc_count; i++) {
        if (procs[i].pid == pid) return 1;
    }
    return 0;
}

static void update_buttons(void) {
    if (buttons_armed_sig == armed_sig) return;
    buttons_armed_sig = armed_sig;
    int total_w = 104 * 3 + 8 * 2;
    int x = win_w - 20 - total_w;
    gui_button(gui, win, WIDGET_KILL, x + 112, 12, 104, 36,
               armed_sig == SIGTERM ? "Confirm" : "Kill");
    gui_button(gui, win, WIDGET_FORCE_KILL, x + 224, 12, 104, 36,
               armed_sig == SIGKILL ? "Confirm" : "Force Kill");
}

static void disarm(void) {
    armed_pid = 0;
    armed_sig = 0;
    update_buttons();
}

static void clamp_scroll(void) {
    int max_offset = proc_count > visible_rows
                         ? proc_count - visible_rows
                         : 0;
    if (scroll_offset > max_offset) scroll_offset = max_offset;
    if (scroll_offset < 0) scroll_offset = 0;
}

static void ensure_selected_visible(void) {
    int index = selected_index();
    if (index < 0) return;
    if (index < scroll_offset) scroll_offset = index;
    if (index >= scroll_offset + visible_rows)
        scroll_offset = index - visible_rows + 1;
    clamp_scroll();
}

static void copy_trimmed(char *dst, int dst_size, const char *src) {
    while (*src == ' ' || *src == '\t') src++;
    int len = (int)strlen(src);
    while (len > 0 && (src[len - 1] == '\n' || src[len - 1] == '\r' ||
                       src[len - 1] == ' ' || src[len - 1] == '\t'))
        len--;
    if (len >= dst_size) len = dst_size - 1;
    memcpy(dst, src, (size_t)len);
    dst[len] = 0;
}

static int read_proc(int pid, struct proc_info *out) {
    char path[128];
    snprintf(path, sizeof(path), "/proc/%d/status", pid);
    FILE *file = fopen(path, "r");
    if (!file) return 0;
    memset(out, 0, sizeof(*out));
    out->pid = pid;
    strcpy(out->name, "?");
    strcpy(out->state, "?");
    char line[256];
    while (fgets(line, sizeof(line), file)) {
        if (strncmp(line, "Name:", 5) == 0) {
            copy_trimmed(out->name, (int)sizeof(out->name), line + 5);
        } else if (strncmp(line, "State:", 6) == 0) {
            copy_trimmed(out->state, (int)sizeof(out->state), line + 6);
        } else if (strncmp(line, "PPid:", 5) == 0) {
            out->ppid = atoi(line + 5);
        } else if (strncmp(line, "Uid:", 4) == 0) {
            out->uid = atoi(line + 4);
        } else if (strncmp(line, "Priority:", 9) == 0) {
            out->priority = atoi(line + 9);
        }
    }
    fclose(file);
    return 1;
}

static void refresh(void) {
    int old_index = selected_index();
    memset(scratch, 0, sizeof(scratch));
    int count = 0;
    DIR *dir = opendir("/proc");
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL && count < MAX_PROCS) {
            int numeric = entry->d_name[0] != 0;
            for (int i = 0; entry->d_name[i]; i++) {
                if (entry->d_name[i] < '0' || entry->d_name[i] > '9')
                    numeric = 0;
            }
            if (!numeric) continue;
            int pid = atoi(entry->d_name);
            if (read_proc(pid, &scratch[count])) count++;
        }
        closedir(dir);
    }
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (scratch[j].pid < scratch[i].pid) {
                struct proc_info temp = scratch[i];
                scratch[i] = scratch[j];
                scratch[j] = temp;
            }
        }
    }
    if (count != proc_count ||
        memcmp(procs, scratch, sizeof(struct proc_info) * (size_t)count) !=
            0) {
        memcpy(procs, scratch, sizeof(struct proc_info) * (size_t)count);
        proc_count = count;
    }
    int running = 0;
    for (int i = 0; i < proc_count; i++) {
        if (procs[i].state[0] == 'R') running++;
    }
    snprintf(count_text, sizeof(count_text),
             "%d processes, %d running - refreshes every second",
             proc_count, running);
    if (armed_pid != 0 && !pid_exists(armed_pid)) {
        int gone = armed_pid;
        disarm();
        set_status(STATUS_OK, "Process %d already exited.", gone);
    }
    if (selected_pid >= 0 && !pid_exists(selected_pid)) {
        if (proc_count == 0) {
            selected_pid = -1;
        } else {
            int index = old_index;
            if (index < 0) index = 0;
            if (index >= proc_count) index = proc_count - 1;
            selected_pid = procs[index].pid;
        }
    }
    if (selected_pid < 0 && proc_count > 0) selected_pid = procs[0].pid;
    clamp_scroll();
}

static void select_index(int index) {
    if (proc_count == 0) return;
    if (index < 0) index = 0;
    if (index >= proc_count) index = proc_count - 1;
    if (procs[index].pid != selected_pid) {
        selected_pid = procs[index].pid;
        if (armed_pid != 0) {
            disarm();
            set_default_status();
        }
    }
    ensure_selected_visible();
}

static void request_kill(int sig) {
    int index = selected_index();
    if (index < 0) {
        set_status(STATUS_ERROR, "No process selected.");
        return;
    }
    struct proc_info *proc = &procs[index];
    if (proc->pid <= 1) {
        disarm();
        set_status(STATUS_ERROR,
                   "Refused: pid %d is the system init process.",
                   proc->pid);
        return;
    }
    if (proc->pid == (int)getpid()) {
        disarm();
        set_status(STATUS_ERROR, "Refused: pid %d is Tasks itself.",
                   proc->pid);
        return;
    }
    if (strcmp(proc->name, "ui") == 0) {
        disarm();
        set_status(STATUS_ERROR,
                   "Refused: pid %d is the window manager (ui).",
                   proc->pid);
        return;
    }
    const char *sig_name = sig == SIGKILL ? "SIGKILL" : "SIGTERM";
    const char *button_name = sig == SIGKILL ? "Force Kill" : "Kill";
    if (armed_pid == proc->pid && armed_sig == sig) {
        int pid = proc->pid;
        char name[64];
        strcpy(name, proc->name);
        disarm();
        if (kill((pid_t)pid, sig) == 0) {
            set_status(STATUS_OK, "Sent %s to pid %d (%.20s).", sig_name,
                       pid, name);
        } else {
            set_status(STATUS_ERROR, "kill pid %d (%.20s) failed: %s", pid,
                       name, strerror(errno));
        }
        refresh();
        return;
    }
    armed_pid = proc->pid;
    armed_sig = sig;
    update_buttons();
    set_status(STATUS_WARN,
               "Click %s again to confirm %s to pid %d (%.16s).",
               button_name, sig_name, proc->pid, proc->name);
}

static void draw_static(void) {
    gui_clear(gui, win, COL_BG);
    gui_text(gui, win, 20, 12, 2, COL_INK, "Tasks");
    char header[96];
    snprintf(header, sizeof(header), "%-7s %-30s %-15s %-7s %-6s %s", "PID",
             "NAME", "STATE", "PPID", "UID", "PRI");
    gui_text(gui, win, 20, 78, 1, COL_MUTED, header);
    gui_line(gui, win, 12, 98, win_w - 12, 98, COL_BORDER);
    gui_line(gui, win, 12, win_h - 36, win_w - 12, win_h - 36, COL_BORDER);
    int total_w = 104 * 3 + 8 * 2;
    int x = win_w - 20 - total_w;
    gui_button(gui, win, WIDGET_REFRESH, x, 12, 104, 36, "Refresh");
    gui_button(gui, win, WIDGET_KILL, x + 112, 12, 104, 36, "Kill");
    gui_button(gui, win, WIDGET_FORCE_KILL, x + 224, 12, 104, 36,
               "Force Kill");
    gui_present(gui, win);
}

static void render(void) {
    int drew = 0;
    if (strcmp(count_cache, count_text) != 0) {
        strcpy(count_cache, count_text);
        gui_fill_rect(gui, win, 20, 52, win_w - 40, 16, COL_BG);
        gui_text(gui, win, 20, 52, 1, COL_MUTED, count_text);
        drew = 1;
    }
    for (int r = 0; r < visible_rows; r++) {
        int index = scroll_offset + r;
        char text[96];
        int selected = 0;
        int zombie = 0;
        text[0] = 0;
        if (index < proc_count) {
            struct proc_info *proc = &procs[index];
            snprintf(text, sizeof(text), "%-7d %-30.30s %-15.15s %-7d %-6d %d",
                     proc->pid, proc->name, proc->state, proc->ppid,
                     proc->uid, proc->priority);
            selected = proc->pid == selected_pid;
            zombie = proc->state[0] == 'Z';
        }
        struct row_cache *cache = &row_caches[r];
        if (cache->valid && cache->selected == selected &&
            cache->zombie == zombie && strcmp(cache->text, text) == 0) {
            continue;
        }
        strcpy(cache->text, text);
        cache->selected = selected;
        cache->zombie = zombie;
        cache->valid = 1;
        int y = ROWS_Y + r * ROW_H;
        gui_color_t fill = COL_BG;
        if (index < proc_count)
            fill = selected ? COL_SELECTED
                            : (index % 2 == 0 ? COL_ROW_A : COL_ROW_B);
        gui_fill_rect(gui, win, 12, y - 2, win_w - 26, ROW_H, fill);
        if (selected)
            gui_fill_rect(gui, win, 12, y - 2, 4, ROW_H, COL_ACCENT);
        if (text[0])
            gui_text(gui, win, 20, y, 1, zombie ? COL_ERROR : COL_INK, text);
        drew = 1;
    }
    if (proc_count != prev_scroll_count ||
        scroll_offset != prev_scroll_offset) {
        int track_y = ROWS_Y - 2;
        int track_h = visible_rows * ROW_H;
        gui_fill_rect(gui, win, win_w - 10, track_y, 4, track_h, COL_BG);
        if (proc_count > visible_rows) {
            int thumb_h = track_h * visible_rows / proc_count;
            if (thumb_h < 16) thumb_h = 16;
            int max_offset = proc_count - visible_rows;
            int thumb_y = track_y +
                          (track_h - thumb_h) * scroll_offset / max_offset;
            gui_fill_rect(gui, win, win_w - 10, track_y, 4, track_h,
                          COL_BORDER);
            gui_fill_rect(gui, win, win_w - 10, thumb_y, 4, thumb_h,
                          COL_MUTED);
        }
        prev_scroll_count = proc_count;
        prev_scroll_offset = scroll_offset;
        drew = 1;
    }
    if (status_cache_kind != status_kind ||
        strcmp(status_cache, status_text) != 0) {
        strcpy(status_cache, status_text);
        status_cache_kind = status_kind;
        gui_color_t color = COL_MUTED;
        if (status_kind == STATUS_WARN) color = COL_WARN;
        if (status_kind == STATUS_ERROR) color = COL_ERROR;
        if (status_kind == STATUS_OK) color = COL_OK;
        gui_fill_rect(gui, win, 12, win_h - 34, win_w - 24, 24, COL_BG);
        gui_text(gui, win, 20, win_h - 30, 1, color, status_text);
        drew = 1;
    }
    if (drew) gui_present(gui, win);
}

static void handle_key(struct gui_event *event, int *done) {
    int key = event->key;
    int index = selected_index();
    if (key == GUI_KEY_ESCAPE) {
        *done = 1;
    } else if (key == GUI_KEY_UP) {
        select_index(index - 1);
    } else if (key == GUI_KEY_DOWN) {
        select_index(index + 1);
    } else if (key == GUI_KEY_PAGE_UP) {
        select_index(index - visible_rows);
    } else if (key == GUI_KEY_PAGE_DOWN) {
        select_index(index + visible_rows);
    } else if (key == GUI_KEY_HOME) {
        select_index(0);
    } else if (key == GUI_KEY_END) {
        select_index(proc_count - 1);
    } else if (key == GUI_KEY_DELETE) {
        request_kill(SIGTERM);
    } else if (event->kind == 1 && (key == 'r' || key == 'R')) {
        refresh();
    }
}

static void handle_mouse(struct gui_event *event) {
    if (event->wheel != 0) {
        scroll_offset += event->wheel > 0 ? -3 : 3;
        clamp_scroll();
        return;
    }
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (!(event->buttons & GUI_MOUSE_LEFT)) return;
    int top = ROWS_Y - 2;
    if (event->x < 12 || event->x >= win_w - 14) return;
    if (event->y < top || event->y >= top + visible_rows * ROW_H) return;
    int index = scroll_offset + (event->y - top) / ROW_H;
    if (index < proc_count) select_index(index);
}

int main(void) {
    gui = gui_connect("tasks");
    if (!gui) {
        fprintf(stderr, "tasks: start the window manager first (ui)\n");
        return 1;
    }
    win = gui_create_window(gui, "Tasks", WIN_W, WIN_H, "tasks");
    if (win < 0) {
        fprintf(stderr, "tasks: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    win_w = WIN_W;
    win_h = WIN_H;
    gui_window_size(gui, win, &win_w, &win_h);
    visible_rows = (win_h - 36 - ROWS_Y) / ROW_H;
    if (visible_rows < 1) visible_rows = 1;
    if (visible_rows > MAX_VISIBLE) visible_rows = MAX_VISIBLE;
    set_default_status();
    draw_static();
    refresh();
    render();

    int done = 0;
    int exit_code = 0;
    while (!done) {
        struct gui_event event;
        int result = gui_poll_event(gui, &event, 1000);
        if (result < 0) {
            exit_code = 1;
            break;
        }
        if (result == 0) {
            refresh();
            render();
            continue;
        }
        for (;;) {
            if (event.type == GUI_EV_CLOSE) {
                done = 1;
            } else if (event.type == GUI_EV_BUTTON) {
                if (event.widget == WIDGET_REFRESH) {
                    refresh();
                    if (armed_pid == 0) set_default_status();
                } else if (event.widget == WIDGET_KILL) {
                    request_kill(SIGTERM);
                } else if (event.widget == WIDGET_FORCE_KILL) {
                    request_kill(SIGKILL);
                }
            } else if (event.type == GUI_EV_KEY) {
                handle_key(&event, &done);
            } else if (event.type == GUI_EV_MOUSE) {
                handle_mouse(&event);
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
        render();
    }

    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return exit_code;
}
