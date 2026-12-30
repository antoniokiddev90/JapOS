#include <errno.h>
#include <gui.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_BENCH_WINDOWS 8

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void usage(void) {
    printf("usage: guibench [--frames N] [--windows N] [--width N] [--height N] [--no-sync]\n");
    printf("       guibench --help\n");
}

static uint32_t frame_color(int frame, int index, int salt) {
    uint32_t value = (uint32_t)(frame * 1103515245 + index * 12345 + salt * 2654435761u);
    value ^= value >> 13;
    value *= 1274126177u;
    value ^= value >> 16;
    return GUI_RGB((value >> 16) & 0xff, (value >> 8) & 0xff, value & 0xff);
}

int main(int argc, char **argv) {
    int frames = 120;
    int window_count = 4;
    int width = 640;
    int height = 400;
    int sync = 1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        }
        if (strcmp(argv[i], "--no-sync") == 0) {
            sync = 0;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--windows") == 0 && i + 1 < argc) {
            window_count = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            width = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            height = atoi(argv[++i]);
        } else {
            usage();
            return 1;
        }
    }
    if (frames < 1 || frames > 100000 || window_count < 1 ||
        window_count > MAX_BENCH_WINDOWS || width < 120 || width > 960 ||
        height < 80 || height > 660) {
        usage();
        return 1;
    }
    gui_t *gui = gui_connect("guibench");
    if (!gui) {
        fprintf(stderr, "guibench: start the window manager first (ui)\n");
        return 1;
    }
    int screen_width = 0;
    int screen_height = 0;
    gui_screen_size(gui, &screen_width, &screen_height);
    int windows[MAX_BENCH_WINDOWS];
    for (int i = 0; i < window_count; i++) {
        char title[64];
        snprintf(title, sizeof(title), "guibench %d", i + 1);
        windows[i] = gui_create_window(gui, title, width, height, "settings");
        if (windows[i] < 0) {
            fprintf(stderr, "guibench: cannot create window: %s\n", strerror(errno));
            gui_disconnect(gui);
            return 1;
        }
        gui_clear(gui, windows[i], GUI_RGB(238, 242, 247));
        gui_text(gui, windows[i], 16, 12, 2, GUI_BLACK, "guibench");
        gui_present(gui, windows[i]);
    }
    struct gui_event event;
    while (gui_poll_event(gui, &event, 0) == 1) {
    }
    long messages = 0;
    uint64_t start = now_ns();
    for (int frame = 0; frame < frames; frame++) {
        for (int w = 0; w < window_count; w++) {
            int win = windows[w];
            int actual_width = width;
            int actual_height = height;
            gui_window_size(gui, win, &actual_width, &actual_height);
            gui_clear(gui, win, frame_color(frame, w, 1));
            messages++;
            for (int i = 0; i < 40; i++) {
                int x = (frame * 7 + i * 53 + w * 31) % (actual_width - 90);
                int y = 36 + (frame * 5 + i * 37 + w * 17) % (actual_height - 110);
                gui_fill_rect(gui, win, x, y, 72, 42, frame_color(frame, i, w + 2));
                messages++;
            }
            for (int i = 0; i < 16; i++) {
                int cx = 50 + (frame * 11 + i * 61 + w * 23) % (actual_width - 100);
                int cy = 70 + (frame * 3 + i * 43) % (actual_height - 120);
                gui_circle(gui, win, cx, cy, 18 + (i % 5) * 4, i & 1,
                           frame_color(frame, i, w + 9));
                messages++;
            }
            for (int i = 0; i < 16; i++) {
                int x1 = (i * 47 + frame * 3) % actual_width;
                int y1 = 40 + (i * 29) % (actual_height - 70);
                int x2 = (x1 + 120 + frame) % actual_width;
                int y2 = 40 + (y1 + 80) % (actual_height - 70);
                gui_line(gui, win, x1, y1, x2, y2, frame_color(frame, i, w + 15));
                messages++;
            }
            char line[64];
            snprintf(line, sizeof(line), "frame %d window %d", frame, w + 1);
            gui_text(gui, win, 16, actual_height - 28, 1, GUI_WHITE, line);
            messages++;
            gui_present(gui, win);
            messages++;
        }
        if (sync && gui_sync(gui) < 0) {
            fprintf(stderr, "guibench: gui_sync failed: %s\n", strerror(errno));
            gui_disconnect(gui);
            return 1;
        }
        while (gui_poll_event(gui, &event, 0) == 1) {
            if (event.type == GUI_EV_CLOSE) {
                gui_disconnect(gui);
                fprintf(stderr, "guibench: closed during benchmark\n");
                return 1;
            }
        }
    }
    int sync_window = gui_create_window(gui, "guibench sync", 160, 100, "settings");
    if (sync_window >= 0) gui_destroy_window(gui, sync_window);
    struct timespec delay = {0, 100000000L};
    nanosleep(&delay, NULL);
    uint64_t elapsed = now_ns() - start;
    double seconds = (double)elapsed / 1000000000.0;
    double fps = seconds > 0 ? (double)frames / seconds : 0;
    double ms_per_frame = frames > 0 ? (double)elapsed / 1000000.0 / (double)frames : 0;
    printf("guibench: screen=%dx%d windows=%d size=%dx%d frames=%d sync=%d messages=%ld "
           "elapsed_ms=%llu fps=%.2f ms_per_frame=%.3f\n",
           screen_width, screen_height, window_count, width, height, frames, sync,
           messages, (unsigned long long)(elapsed / 1000000ULL), fps, ms_per_frame);
    gui_disconnect(gui);
    return 0;
}
