#include <errno.h>
#include <gui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/audio.h>
#include <sys/power.h>
#include <unistd.h>

#define WIN_W 520
#define WIN_H 420
#define WIDGET_DOWN 1
#define WIDGET_UP 2
#define WIDGET_MUTE 3
#define WIDGET_TEST 4
#define WIDGET_SHUTDOWN 5
#define WIDGET_REBOOT 6
#define WIDGET_CONFIRM 7
#define WIDGET_CANCEL 8

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static struct jap_audio_status status;
static int have_status;
static char status_text[256] = "Connecting to audiod...";
static int pending_action;

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);
static const gui_color_t COL_DANGER = GUI_RGB(190, 40, 40);

static void set_status(const char *text) {
    strncpy(status_text, text, sizeof(status_text) - 1);
    status_text[sizeof(status_text) - 1] = 0;
}

static jap_audio_t *open_control(void) {
    return jap_audio_open("sound", JAP_AUDIO_CONTROL, 100);
}

static void refresh(void) {
    jap_audio_t *audio = open_control();
    if (!audio) {
        have_status = 0;
        set_status("audiod is not running. Start it with: audiod --daemonize");
        return;
    }
    if (jap_audio_status(audio, &status) < 0) {
        have_status = 0;
        snprintf(status_text, sizeof(status_text), "audiod error: %s",
                 strerror(errno));
    } else {
        have_status = 1;
        snprintf(status_text, sizeof(status_text),
                 "%s, %u client(s), %u playing",
                 status.hardware ? "AC97 hardware" : "Null sink (no AC97)",
                 status.client_count, status.active_clients);
    }
    jap_audio_close(audio);
}

static void create_widgets(void) {
    gui_button(gui, win, WIDGET_DOWN, 40, 150, 90, 36, "Volume -");
    gui_button(gui, win, WIDGET_UP, 150, 150, 90, 36, "Volume +");
    gui_button(gui, win, WIDGET_MUTE, 260, 150, 90, 36, "Mute");
    gui_button(gui, win, WIDGET_TEST, 370, 150, 110, 36, "Test tone");
    gui_button(gui, win, WIDGET_SHUTDOWN, 40, 300, 140, 36, "Shut down");
    gui_button(gui, win, WIDGET_REBOOT, 200, 300, 140, 36, "Reboot");
    if (pending_action) {
        gui_button(gui, win, WIDGET_CONFIRM, 40, 348, 140, 36, "Confirm");
        gui_button(gui, win, WIDGET_CANCEL, 200, 348, 140, 36, "Cancel");
    } else {
        gui_widget_remove(gui, win, WIDGET_CONFIRM);
        gui_widget_remove(gui, win, WIDGET_CANCEL);
    }
}

static void draw_all(void) {
    gui_clear(gui, win, COL_BG);
    gui_round_rect(gui, win, 16, 16, win_w - 32, win_h - 32, 14, COL_PANEL,
                   COL_BORDER);
    gui_text(gui, win, 40, 36, 2, COL_INK, "Sound and Power");
    gui_text(gui, win, 40, 76, 1, COL_MUTED, status_text);
    char line[128];
    if (have_status) {
        snprintf(line, sizeof(line), "Master volume: %u%%%s",
                 status.master_percent, status.muted ? " (muted)" : "");
    } else {
        snprintf(line, sizeof(line), "Master volume: unavailable");
    }
    gui_text(gui, win, 40, 104, 1, COL_INK, line);
    int bar_x = 40;
    int bar_y = 126;
    int bar_w = win_w - 80;
    gui_fill_rect(gui, win, bar_x, bar_y, bar_w, 14, COL_BORDER);
    if (have_status) {
        int fill = bar_w * (int)status.master_percent / 100;
        gui_fill_rect(gui, win, bar_x, bar_y, fill, 14,
                      status.muted ? COL_MUTED : COL_ACCENT);
    }
    gui_text(gui, win, 40, 206, 1, COL_MUTED,
             "Volume scales the mixed samples in audiod. Clients and");
    gui_text(gui, win, 40, 224, 1, COL_MUTED,
             "per-client gains are in the mixer command.");
    gui_text(gui, win, 40, 262, 1, COL_INK, "Power");
    if (pending_action) {
        snprintf(line, sizeof(line), "Really %s now?",
                 jap_power_action_name(pending_action));
        gui_text(gui, win, 360, 308, 1, COL_DANGER, line);
    }
    create_widgets();
    gui_present(gui, win);
}

static void change_volume(int delta) {
    jap_audio_t *audio = open_control();
    if (!audio) {
        refresh();
        return;
    }
    struct jap_audio_status current;
    if (jap_audio_status(audio, &current) == 0) {
        int target = (int)current.master_percent + delta;
        if (target < 0) target = 0;
        if (target > 100) target = 100;
        jap_audio_set_master(audio, target);
        if (current.muted && delta > 0) jap_audio_set_mute(audio, 0);
    }
    jap_audio_close(audio);
    refresh();
}

static void toggle_mute(void) {
    jap_audio_t *audio = open_control();
    if (!audio) {
        refresh();
        return;
    }
    struct jap_audio_status current;
    if (jap_audio_status(audio, &current) == 0)
        jap_audio_set_mute(audio, !current.muted);
    jap_audio_close(audio);
    refresh();
}

static void play_test_tone(void) {
    jap_audio_t *audio = jap_audio_open("sound-test", 0, 100);
    if (!audio) {
        refresh();
        return;
    }
    if (jap_audio_tone(audio, 440.0, 600, 60) < 0)
        snprintf(status_text, sizeof(status_text), "Test tone failed: %s",
                 strerror(errno));
    jap_audio_close(audio);
    refresh();
}

static void confirm_power(void) {
    int action = pending_action;
    pending_action = 0;
    if (!action) return;
    if (geteuid() != 0 && getegid() != 44) {
        set_status("Power actions need root or the desktop sound helper.");
        return;
    }
    sync();
    if (jap_power_request(action) < 0) {
        if (errno == ENOSYS)
            set_status("This kernel has no poweroff syscall yet; "
                       "system left running.");
        else
            snprintf(status_text, sizeof(status_text), "%s failed: %s",
                     jap_power_action_name(action), strerror(errno));
        return;
    }
    set_status("Power request sent.");
}

int main(void) {
    gui = gui_connect("sound");
    if (!gui) {
        fprintf(stderr, "sound: start the window manager first (ui)\n");
        return 1;
    }
    win = gui_create_window(gui, "Sound and Power", WIN_W, WIN_H, "settings");
    if (win < 0) {
        fprintf(stderr, "sound: cannot create window: %s\n", strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    refresh();
    draw_all();
    int done = 0;
    while (!done) {
        struct gui_event event;
        int result = gui_poll_event(gui, &event, 1000);
        if (result < 0) break;
        if (result == 0) {
            refresh();
            draw_all();
            continue;
        }
        if (event.type == GUI_EV_CLOSE) {
            done = 1;
        } else if (event.type == GUI_EV_KEY && event.key == GUI_KEY_ESCAPE) {
            done = 1;
        } else if (event.type == GUI_EV_BUTTON) {
            if (event.widget == WIDGET_DOWN) change_volume(-5);
            else if (event.widget == WIDGET_UP) change_volume(5);
            else if (event.widget == WIDGET_MUTE) toggle_mute();
            else if (event.widget == WIDGET_TEST) play_test_tone();
            else if (event.widget == WIDGET_SHUTDOWN)
                pending_action = JAP_POWER_ACTION_POWEROFF;
            else if (event.widget == WIDGET_REBOOT)
                pending_action = JAP_POWER_ACTION_REBOOT;
            else if (event.widget == WIDGET_CONFIRM) confirm_power();
            else if (event.widget == WIDGET_CANCEL) pending_action = 0;
        }
        if (!done) draw_all();
    }
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return 0;
}
