#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <gui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define WIN_W 760
#define WIN_H 560
#define WIDGET_CREATE 1
#define WIDGET_VERIFY 2
#define WIDGET_RESTORE 3
#define WIDGET_REFRESH 4
#define MAX_BACKUPS 64
#define LOG_LINES 9
#define LOG_WIDTH 96

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static char backup_dir[1024];
static char backup_names[MAX_BACKUPS][256];
static long long backup_sizes[MAX_BACKUPS];
static int backup_count;
static int confirm_restore;
static char status_text[256] = "";
static int status_error;
static char log_lines[LOG_LINES][LOG_WIDTH];
static int log_count;
static char log_partial[LOG_WIDTH];
static int log_partial_length;
static pid_t child_pid = -1;
static int child_fd = -1;
static char child_action[32] = "";

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_ERROR = GUI_RGB(190, 40, 40);
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);

static void copy_text(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    strncpy(dst, src ? src : "", cap - 1);
    dst[cap - 1] = 0;
}

static void set_status(const char *text, int error) {
    copy_text(status_text, sizeof(status_text), text);
    status_error = error;
}

static void log_append_line(const char *line) {
    if (log_count == LOG_LINES) {
        for (int i = 1; i < LOG_LINES; i++)
            copy_text(log_lines[i - 1], LOG_WIDTH, log_lines[i]);
        log_count--;
    }
    copy_text(log_lines[log_count++], LOG_WIDTH, line);
}

static void log_feed(const char *data, size_t length) {
    for (size_t i = 0; i < length; i++) {
        char c = data[i];
        if (c == '\n' || c == '\r') {
            if (log_partial_length > 0) {
                log_partial[log_partial_length] = 0;
                log_append_line(log_partial);
                log_partial_length = 0;
            }
        } else if (log_partial_length < LOG_WIDTH - 1) {
            log_partial[log_partial_length++] = c;
        }
    }
}

static void resolve_backup_dir(void) {
    const char *env = getenv("JAP_BACKUP_DIR");
    if (env && env[0]) {
        copy_text(backup_dir, sizeof(backup_dir), env);
        return;
    }
    const char *home = getenv("JAP_BACKUP_HOME");
    if (!home || !home[0]) home = getenv("HOME");
    if (!home || !home[0]) home = "/home/user";
    snprintf(backup_dir, sizeof(backup_dir), "%s/backups", home);
}

static void load_backups(void) {
    backup_count = 0;
    DIR *dir = opendir(backup_dir);
    if (!dir) return;
    struct dirent *item;
    while ((item = readdir(dir)) != NULL && backup_count < MAX_BACKUPS) {
        size_t length = strlen(item->d_name);
        if (length <= 5 || strcmp(item->d_name + length - 5, ".jbak") != 0)
            continue;
        copy_text(backup_names[backup_count], 256, item->d_name);
        char path[1280];
        snprintf(path, sizeof(path), "%s/%s", backup_dir, item->d_name);
        struct stat st;
        backup_sizes[backup_count] =
            stat(path, &st) == 0 ? (long long)st.st_size : 0;
        backup_count++;
    }
    closedir(dir);
    for (int i = 0; i < backup_count; i++) {
        for (int j = i + 1; j < backup_count; j++) {
            if (strcmp(backup_names[i], backup_names[j]) > 0) {
                char temp[256];
                copy_text(temp, sizeof(temp), backup_names[i]);
                copy_text(backup_names[i], 256, backup_names[j]);
                copy_text(backup_names[j], 256, temp);
                long long size = backup_sizes[i];
                backup_sizes[i] = backup_sizes[j];
                backup_sizes[j] = size;
            }
        }
    }
}

static const char *latest_backup_path(void) {
    static char path[1280];
    if (backup_count == 0) return NULL;
    snprintf(path, sizeof(path), "%s/%s", backup_dir,
             backup_names[backup_count - 1]);
    return path;
}

static void draw_all(void) {
    gui_clear(gui, win, COL_BG);
    gui_round_rect(gui, win, 24, 24, win_w - 48, win_h - 48, 16, COL_PANEL,
                   COL_BORDER);
    gui_fill_rect(gui, win, 24, 24, win_w - 48, 8, COL_ACCENT);
    gui_text(gui, win, 48, 48, 2, COL_INK, "Backup");
    gui_text(gui, win, 48, 84, 1, COL_MUTED,
             "Back up your home directory and restore it later.");
    char line[256];
    snprintf(line, sizeof(line), "Backup folder: %s", backup_dir);
    gui_text(gui, win, 48, 108, 1, COL_MUTED, line);
    int list_y = 140;
    gui_round_rect(gui, win, 48, list_y, win_w - 96, 168, 8, COL_BG,
                   COL_BORDER);
    if (backup_count == 0) {
        gui_text(gui, win, 64, list_y + 16, 1, COL_MUTED,
                 "No backups yet. Press Create Backup.");
    } else {
        int first = backup_count > 7 ? backup_count - 7 : 0;
        int y = list_y + 14;
        for (int i = first; i < backup_count; i++) {
            snprintf(line, sizeof(line), "%s  (%lld bytes)%s",
                     backup_names[i], backup_sizes[i],
                     i == backup_count - 1 ? "  [latest]" : "");
            gui_text(gui, win, 64, y, 1,
                     i == backup_count - 1 ? COL_INK : COL_MUTED, line);
            y += 22;
        }
    }
    int log_y = list_y + 184;
    for (int i = 0; i < log_count; i++)
        gui_text(gui, win, 48, log_y + i * 18, 1, COL_MUTED, log_lines[i]);
    if (confirm_restore) {
        gui_text(gui, win, 48, win_h - 118, 1, COL_ERROR,
                 "Restore replaces your home with the latest backup. The");
        gui_text(gui, win, 48, win_h - 100, 1, COL_ERROR,
                 "current home is kept next to it as a safety copy. Press");
        gui_text(gui, win, 48, win_h - 82, 1, COL_ERROR,
                 "Confirm Restore to continue, or Refresh to cancel.");
    } else if (status_text[0]) {
        gui_text(gui, win, 48, win_h - 100, 1,
                 status_error ? COL_ERROR : COL_ACCENT, status_text);
    }
    gui_present(gui, win);
}

static void create_widgets(void) {
    int y = win_h - 64;
    gui_button(gui, win, WIDGET_CREATE, 48, y, 160, 40, "Create Backup");
    gui_button(gui, win, WIDGET_VERIFY, 224, y, 160, 40, "Verify Latest");
    gui_button(gui, win, WIDGET_RESTORE, 400, y, 176, 40,
               confirm_restore ? "Confirm Restore" : "Restore Latest");
    gui_button(gui, win, WIDGET_REFRESH, 592, y, 120, 40, "Refresh");
}

static void refresh_widgets(void) {
    gui_widget_remove(gui, win, WIDGET_CREATE);
    gui_widget_remove(gui, win, WIDGET_VERIFY);
    gui_widget_remove(gui, win, WIDGET_RESTORE);
    gui_widget_remove(gui, win, WIDGET_REFRESH);
    create_widgets();
}

static void start_backup_tool(const char *action, const char *command,
                              const char *argument, int yes) {
    if (child_pid > 0) {
        set_status("jap-backup is already running. Wait for it to finish.", 1);
        draw_all();
        return;
    }
    log_count = 0;
    log_partial_length = 0;
    char line[320];
    snprintf(line, sizeof(line), "jap-backup %s%s%s", command,
             argument ? " " : "", argument ? argument : "");
    log_append_line(line);
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        snprintf(line, sizeof(line), "Cannot start /bin/jap-backup: %s",
                 strerror(errno));
        set_status(line, 1);
        draw_all();
        return;
    }
    static char command_arg[32];
    static char path_arg[1280];
    copy_text(command_arg, sizeof(command_arg), command);
    copy_text(path_arg, sizeof(path_arg), argument ? argument : "");
    pid_t pid = fork();
    if (pid == 0) {
        int fd = gui_fd(gui);
        if (fd > 2) close(fd);
        dup2(pipefd[1], 1);
        dup2(pipefd[1], 2);
        close(pipefd[0]);
        close(pipefd[1]);
        char *argv[5];
        argv[0] = "jap-backup";
        argv[1] = command_arg;
        argv[2] = path_arg[0] ? path_arg : NULL;
        argv[3] = yes ? "--yes" : NULL;
        argv[4] = NULL;
        execv("/bin/jap-backup", argv);
        fprintf(stderr, "backup: cannot exec /bin/jap-backup: %s\n",
                strerror(errno));
        fflush(stderr);
        _exit(127);
    }
    close(pipefd[1]);
    if (pid < 0) {
        close(pipefd[0]);
        snprintf(line, sizeof(line), "Cannot start /bin/jap-backup: %s",
                 strerror(errno));
        set_status(line, 1);
        draw_all();
        return;
    }
    child_pid = pid;
    child_fd = pipefd[0];
    copy_text(child_action, sizeof(child_action), action);
    int flags = fcntl(child_fd, F_GETFL, 0);
    if (flags >= 0) fcntl(child_fd, F_SETFL, flags | O_NONBLOCK);
    snprintf(line, sizeof(line), "Running jap-backup %s...", command);
    set_status(line, 0);
    draw_all();
}

static void finish_child(int status) {
    if (log_partial_length > 0) {
        log_partial[log_partial_length] = 0;
        log_append_line(log_partial);
        log_partial_length = 0;
    }
    int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    char line[256];
    if (exit_code == 0) {
        snprintf(line, sizeof(line), "%s finished successfully.",
                 child_action);
        set_status(line, 0);
        gui_notify(gui, "Backup", line, GUI_NOTIFY_NORMAL);
    } else {
        snprintf(line, sizeof(line),
                 "%s failed (exit %d). See the output above.",
                 child_action, exit_code);
        set_status(line, 1);
        gui_notify(gui, "Backup", line, GUI_NOTIFY_CRITICAL);
    }
    child_pid = -1;
    load_backups();
    draw_all();
}

static void check_child(void) {
    if (child_pid < 0) return;
    if (child_fd >= 0) {
        char buffer[4096];
        for (;;) {
            ssize_t count = read(child_fd, buffer, sizeof(buffer));
            if (count <= 0) break;
            log_feed(buffer, (size_t)count);
        }
    }
    int status = 0;
    pid_t result = waitpid(child_pid, &status, WNOHANG);
    if (result != child_pid) return;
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
}

static void handle_button(int widget) {
    if (widget == WIDGET_REFRESH) {
        confirm_restore = 0;
        load_backups();
        set_status("Backup list refreshed.", 0);
        refresh_widgets();
        draw_all();
        return;
    }
    if (widget == WIDGET_CREATE) {
        confirm_restore = 0;
        refresh_widgets();
        start_backup_tool("Create backup", "create", NULL, 0);
        return;
    }
    const char *latest = latest_backup_path();
    if (!latest) {
        set_status("No backup found. Create one first.", 1);
        draw_all();
        return;
    }
    if (widget == WIDGET_VERIFY) {
        confirm_restore = 0;
        refresh_widgets();
        start_backup_tool("Verify backup", "verify", latest, 0);
        return;
    }
    if (widget == WIDGET_RESTORE) {
        if (!confirm_restore) {
            confirm_restore = 1;
            refresh_widgets();
            draw_all();
            return;
        }
        confirm_restore = 0;
        refresh_widgets();
        start_backup_tool("Restore backup", "restore", latest, 1);
    }
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("JapOS Backup - graphical front end for jap-backup\n");
            printf("Create, verify and restore home directory backups.\n");
            printf("Text interface: jap-backup --help\n");
            return 0;
        }
    }
    resolve_backup_dir();
    load_backups();
    gui = NULL;
    int saved_stderr = dup(2);
    int null_fd = open("/dev/null", O_WRONLY);
    if (null_fd >= 0) dup2(null_fd, 2);
    for (int attempt = 0; attempt < 75 && !gui; attempt++) {
        gui = gui_connect("backup");
        if (!gui) usleep(200000);
    }
    if (saved_stderr >= 0) {
        dup2(saved_stderr, 2);
        close(saved_stderr);
    }
    if (null_fd >= 0) close(null_fd);
    if (!gui) {
        fprintf(stderr, "backup: cannot connect to the window manager: %s\n",
                strerror(errno));
        fprintf(stderr, "backup: start the desktop first, or use "
                        "jap-backup in a terminal (jap-backup --help)\n");
        return 1;
    }
    win = gui_create_window(gui, "Backup", WIN_W, WIN_H, "home");
    if (win < 0) {
        fprintf(stderr, "backup: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    create_widgets();
    draw_all();
    int result = 1;
    for (;;) {
        struct gui_event event;
        int event_result = gui_poll_event(gui, &event, 100);
        check_child();
        if (event_result < 0) break;
        if (event_result == 0) continue;
        if (event.window != win && event.type != GUI_EV_DISCONNECTED)
            continue;
        if (event.type == GUI_EV_DISCONNECTED) break;
        if (event.type == GUI_EV_CLOSE) {
            result = 0;
            break;
        }
        if (event.type == GUI_EV_KEY && event.key == GUI_KEY_ESCAPE) {
            result = 0;
            break;
        }
        if (event.type == GUI_EV_BUTTON) handle_button(event.widget);
    }
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return result;
}
