#include <errno.h>
#include <fcntl.h>
#include <gui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define WIN_W 680
#define WIN_H 460
#define WIDGET_TRY 1
#define WIDGET_INSTALL 2
#define WIDGET_TERMINAL 3

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static char mode[16] = "live";
static char status_text[192] = "";
static int installer_launched;

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);

static void copy_text(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    strncpy(dst, src ? src : "", cap - 1);
    dst[cap - 1] = 0;
}

static void set_status(const char *text) {
    copy_text(status_text, sizeof(status_text), text);
}

static int is_live_mode(void) {
    return strcmp(mode, "live") == 0 || strcmp(mode, "installer") == 0;
}

static void draw_all(void) {
    gui_clear(gui, win, COL_BG);
    gui_round_rect(gui, win, 24, 24, win_w - 48, win_h - 48, 16, COL_PANEL,
                   COL_BORDER);
    gui_fill_rect(gui, win, 24, 24, win_w - 48, 8, COL_ACCENT);
    if (strcmp(mode, "first-boot") == 0) {
        gui_text(gui, win, 56, 56, 3, COL_INK, "Welcome to JapOS");
        gui_text(gui, win, 56, 118, 1, COL_MUTED,
                 "First-boot setup is complete. Your desktop is ready.");
        gui_text(gui, win, 56, 146, 1, COL_INK,
                 "Open the Start menu to launch applications, change the");
        gui_text(gui, win, 56, 166, 1, COL_INK,
                 "wallpaper from the desktop menu, and use japconf in a");
        gui_text(gui, win, 56, 186, 1, COL_INK,
                 "terminal to review system settings in /etc/japos.conf.");
        gui_text(gui, win, 56, 222, 1, COL_MUTED,
                 "This window is shown once. Closing it finishes setup.");
    } else if (strcmp(mode, "installer") == 0) {
        gui_text(gui, win, 56, 56, 3, COL_INK, "Install JapOS");
        gui_text(gui, win, 56, 118, 1, COL_MUTED,
                 "You are running the live session from the install media.");
        gui_text(gui, win, 56, 146, 1, COL_INK,
                 "The installer opens from here. Nothing is written to");
        gui_text(gui, win, 56, 166, 1, COL_INK,
                 "disk until you confirm the target in the installer.");
        gui_text(gui, win, 56, 202, 1, COL_MUTED,
                 "You can also try the desktop first, or open a terminal");
        gui_text(gui, win, 56, 222, 1, COL_MUTED,
                 "and run jap-install as root for the text installer.");
    } else if (is_live_mode()) {
        gui_text(gui, win, 56, 56, 3, COL_INK, "Try JapOS");
        gui_text(gui, win, 56, 118, 1, COL_MUTED,
                 "You are running a live session. Nothing is saved to");
        gui_text(gui, win, 56, 138, 1, COL_MUTED,
                 "disk, and the home directory lives in memory.");
        gui_text(gui, win, 56, 174, 1, COL_INK,
                 "Try the desktop, install JapOS to a disk, or open a");
        gui_text(gui, win, 56, 194, 1, COL_INK,
                 "terminal. The live account is 'live' with an empty");
        gui_text(gui, win, 56, 214, 1, COL_INK,
                 "password, with administrator rights for installing.");
    } else {
        gui_text(gui, win, 56, 56, 3, COL_INK, "Welcome to JapOS");
        gui_text(gui, win, 56, 118, 1, COL_MUTED,
                 "Your desktop is ready. Open the Start menu to launch");
        gui_text(gui, win, 56, 138, 1, COL_MUTED,
                 "applications, or open a terminal to explore the system.");
    }
    if (status_text[0]) {
        gui_text(gui, win, 56, win_h - 118, 1, COL_ACCENT, status_text);
    }
    gui_present(gui, win);
}

static void create_widgets(void) {
    int y = win_h - 84;
    if (is_live_mode()) {
        gui_button(gui, win, WIDGET_TRY, 56, y, 160, 40, "Try JapOS");
        gui_button(gui, win, WIDGET_INSTALL, 232, y, 176, 40, "Install JapOS");
        gui_button(gui, win, WIDGET_TERMINAL, 424, y, 160, 40, "Terminal");
    } else {
        gui_button(gui, win, WIDGET_TRY, 56, y, 176, 40, "Get Started");
        gui_button(gui, win, WIDGET_TERMINAL, 248, y, 160, 40, "Terminal");
    }
}

static int launch_app(const char *path, const char *label) {
    if (access(path, X_OK) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int fd = gui_fd(gui);
        if (fd > 2) close(fd);
        char *argv[] = { (char *)path, NULL };
        execv(path, argv);
        _exit(127);
    }
    char line[192];
    snprintf(line, sizeof(line), "%s opened.", label);
    set_status(line);
    return 0;
}

static void open_terminal(void) {
    if (launch_app("/usr/apps/term", "Terminal") != 0) {
        set_status("Terminal app is not installed (/usr/apps/term).");
    }
    draw_all();
}

static void open_installer(void) {
    if (launch_app("/usr/apps/installer", "Installer") == 0) {
        installer_launched = 1;
        draw_all();
        return;
    }
    if (launch_app("/usr/apps/term", "Terminal") == 0) {
        set_status("No graphical installer. In the terminal run: jap-install");
    } else {
        set_status("No installer found. Run jap-install as root in a terminal.");
    }
    draw_all();
}

static void detect_mode(int argc, char **argv) {
    const char *env = getenv("JAPOS_WELCOME_MODE");
    if (env && env[0]) copy_text(mode, sizeof(mode), env);
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--live") == 0) copy_text(mode, sizeof(mode), "live");
        else if (strcmp(argv[i], "--installer") == 0) {
            copy_text(mode, sizeof(mode), "installer");
        } else if (strcmp(argv[i], "--first-boot") == 0) {
            copy_text(mode, sizeof(mode), "first-boot");
        } else if (strcmp(argv[i], "--installed") == 0) {
            copy_text(mode, sizeof(mode), "installed");
        }
    }
    if (argc <= 1 && !env) {
        struct stat st;
        const char *live_env = getenv("JAPOS_LIVE");
        if (live_env && strcmp(live_env, "1") == 0) {
            copy_text(mode, sizeof(mode), "live");
        } else if (stat("/etc/japos-installed", &st) == 0) {
            copy_text(mode, sizeof(mode), "installed");
        } else {
            copy_text(mode, sizeof(mode), "live");
        }
    }
}

int main(int argc, char **argv) {
    detect_mode(argc, argv);
    gui = NULL;
    int saved_stderr = dup(2);
    int null_fd = open("/dev/null", O_WRONLY);
    if (null_fd >= 0) dup2(null_fd, 2);
    for (int attempt = 0; attempt < 75 && !gui; attempt++) {
        gui = gui_connect("welcome");
        if (!gui) usleep(200000);
    }
    if (saved_stderr >= 0) {
        dup2(saved_stderr, 2);
        close(saved_stderr);
    }
    if (null_fd >= 0) close(null_fd);
    if (!gui) {
        fprintf(stderr, "welcome: cannot connect to the window manager: %s\n",
                strerror(errno));
        fprintf(stderr, "welcome: start the desktop with 'ui' first, or run jap-install as root to install\n");
        return 1;
    }
    const char *title = strcmp(mode, "installer") == 0 ? "Install JapOS" :
                        is_live_mode() ? "Try JapOS" : "Welcome to JapOS";
    win = gui_create_window(gui, title, WIN_W, WIN_H, "start");
    if (win < 0) {
        fprintf(stderr, "welcome: cannot create window: %s\n", strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    create_widgets();
    draw_all();
    if (strcmp(mode, "installer") == 0 && !installer_launched) {
        open_installer();
    }
    int result = 1;
    for (;;) {
        struct gui_event event;
        int event_result = gui_wait_event(gui, &event);
        if (event_result < 0) break;
        if (event.window != win && event.type != GUI_EV_DISCONNECTED) continue;
        if (event.type == GUI_EV_DISCONNECTED) break;
        if (event.type == GUI_EV_CLOSE) {
            result = 0;
            break;
        }
        if (event.type == GUI_EV_KEY && event.key == GUI_KEY_ESCAPE) {
            result = 0;
            break;
        }
        if (event.type == GUI_EV_BUTTON) {
            if (event.widget == WIDGET_TRY) {
                result = 0;
                break;
            }
            if (event.widget == WIDGET_INSTALL) open_installer();
            if (event.widget == WIDGET_TERMINAL) open_terminal();
        }
    }
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return result;
}
