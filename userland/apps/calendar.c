#include <ctype.h>
#include <errno.h>
#include <gui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WIN_W 880
#define WIN_H 620
#define PATH_MAX_LEN 1024
#define MAX_EVENTS 1024
#define TITLE_MAX 96
#define W_PREV 1
#define W_TODAY 2
#define W_NEXT 3
#define W_ADD 4
#define W_DELETE 5
#define W_TIME 6
#define W_TITLE 7

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);
static const gui_color_t COL_SEL = GUI_RGB(214, 228, 252);
static const gui_color_t COL_TODAY = GUI_RGB(255, 236, 190);
static const gui_color_t COL_ERROR = GUI_RGB(190, 40, 40);
static const gui_color_t COL_OK = GUI_RGB(30, 130, 60);

static const char *month_names[12] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December"
};
static const char *day_names[7] = {
    "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};

struct event_item {
    int year;
    int month;
    int day;
    int hour;
    int minute;
    char title[TITLE_MAX];
};

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static struct event_item events[MAX_EVENTS];
static int event_count;
static int view_year;
static int view_month;
static int sel_year;
static int sel_month;
static int sel_day;
static int today_year;
static int today_month;
static int today_day;
static int selected_event = -1;
static int confirm_delete;
static char time_text[128] = "09:00";
static char title_text[128] = "";
static char store_path[PATH_MAX_LEN] = "";
static char status_text[224] = "Click a day, type a time and title, press Add.";
static int status_error;

static void copy_str(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    snprintf(dst, cap, "%s", src ? src : "");
}

static int is_leap(int year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

static int days_in_month(int year, int month) {
    static const int days[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    if (month < 1 || month > 12) return 0;
    if (month == 2 && is_leap(year)) return 29;
    return days[month - 1];
}

static int valid_date(int year, int month, int day) {
    return year >= 1970 && year <= 2100 && month >= 1 && month <= 12 &&
           day >= 1 && day <= days_in_month(year, month);
}

static long days_from_civil(int year, int month, int day) {
    long y = year;
    long m = month;
    long d = day;
    long era;
    long yoe;
    long doy;
    long doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int weekday_of(int year, int month, int day) {
    long days = days_from_civil(year, month, day);
    long wd = (days + 4) % 7;
    if (wd < 0) wd += 7;
    return (int)wd;
}

static void shift_month(int *year, int *month, int delta) {
    int total = (*year * 12 + (*month - 1)) + delta;
    *year = total / 12;
    *month = total % 12 + 1;
    if (*month < 1) {
        *month += 12;
        (*year)--;
    }
}

static void shift_day(int delta) {
    sel_day += delta;
    while (sel_day > days_in_month(sel_year, sel_month)) {
        sel_day -= days_in_month(sel_year, sel_month);
        shift_month(&sel_year, &sel_month, 1);
    }
    while (sel_day < 1) {
        shift_month(&sel_year, &sel_month, -1);
        sel_day += days_in_month(sel_year, sel_month);
    }
    view_year = sel_year;
    view_month = sel_month;
    selected_event = -1;
    confirm_delete = 0;
}

static int event_cmp(const struct event_item *a, const struct event_item *b) {
    if (a->year != b->year) return a->year - b->year;
    if (a->month != b->month) return a->month - b->month;
    if (a->day != b->day) return a->day - b->day;
    if (a->hour != b->hour) return a->hour - b->hour;
    if (a->minute != b->minute) return a->minute - b->minute;
    return strcmp(a->title, b->title);
}

static void sort_events(void) {
    for (int i = 1; i < event_count; i++) {
        struct event_item item = events[i];
        int j = i - 1;
        while (j >= 0 && event_cmp(&events[j], &item) > 0) {
            events[j + 1] = events[j];
            j--;
        }
        events[j + 1] = item;
    }
}

static void default_store_path(char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = "/";
    if (strcmp(home, "/") == 0) snprintf(out, cap, "/.calendar");
    else snprintf(out, cap, "%s/.calendar", home);
}

static int save_events(const char *path) {
    char tmp[PATH_MAX_LEN + 8];
    FILE *f;
    int ok = 1;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) return -1;
    if (fprintf(f, "JAPCAL 1\n") < 0) ok = 0;
    for (int i = 0; i < event_count && ok; i++) {
        if (fprintf(f, "%04d-%02d-%02d\t%02d:%02d\t%s\n", events[i].year,
                    events[i].month, events[i].day, events[i].hour,
                    events[i].minute, events[i].title) < 0)
            ok = 0;
    }
    if (fclose(f) != 0) ok = 0;
    if (!ok) {
        int saved = errno;
        unlink(tmp);
        errno = saved ? saved : EIO;
        return -1;
    }
    if (rename(tmp, path) < 0) {
        int saved = errno;
        unlink(tmp);
        errno = saved;
        return -1;
    }
    return 0;
}

static int parse_event_line(char *line, struct event_item *out) {
    char *tab1 = strchr(line, '\t');
    char *tab2;
    int year;
    int month;
    int day;
    int hour;
    int minute;
    if (!tab1) return -1;
    tab2 = strchr(tab1 + 1, '\t');
    if (!tab2) return -1;
    *tab1 = 0;
    *tab2 = 0;
    if (sscanf(line, "%d-%d-%d", &year, &month, &day) != 3) return -1;
    if (sscanf(tab1 + 1, "%d:%d", &hour, &minute) != 2) return -1;
    if (!valid_date(year, month, day) || hour < 0 || hour > 23 ||
        minute < 0 || minute > 59 || !tab2[1])
        return -1;
    out->year = year;
    out->month = month;
    out->day = day;
    out->hour = hour;
    out->minute = minute;
    copy_str(out->title, sizeof(out->title), tab2 + 1);
    return 0;
}

static int load_events(const char *path, int *skipped) {
    FILE *f = fopen(path, "rb");
    char line[256];
    *skipped = 0;
    if (!f) return -1;
    event_count = 0;
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        struct event_item item;
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        if (!line[0] || strcmp(line, "JAPCAL 1") == 0) continue;
        if (parse_event_line(line, &item) < 0) {
            (*skipped)++;
            continue;
        }
        if (event_count >= MAX_EVENTS) {
            (*skipped)++;
            continue;
        }
        events[event_count++] = item;
    }
    if (ferror(f)) {
        int saved = errno;
        fclose(f);
        errno = saved ? saved : EIO;
        return -1;
    }
    fclose(f);
    sort_events();
    return 0;
}

static int add_event(int year, int month, int day, int hour, int minute,
                     const char *title) {
    struct event_item *item;
    if (!valid_date(year, month, day) || hour < 0 || hour > 23 ||
        minute < 0 || minute > 59 || !title || !title[0]) {
        errno = EINVAL;
        return -1;
    }
    if (event_count >= MAX_EVENTS) {
        errno = ENOSPC;
        return -1;
    }
    item = &events[event_count++];
    item->year = year;
    item->month = month;
    item->day = day;
    item->hour = hour;
    item->minute = minute;
    copy_str(item->title, sizeof(item->title), title);
    for (char *p = item->title; *p; p++) {
        if (*p == '\t' || *p == '\n' || *p == '\r') *p = ' ';
    }
    sort_events();
    return 0;
}

static void remove_event(int idx) {
    if (idx < 0 || idx >= event_count) return;
    memmove(&events[idx], &events[idx + 1],
            (size_t)(event_count - idx - 1) * sizeof(struct event_item));
    event_count--;
    selected_event = -1;
    confirm_delete = 0;
}

static int events_on(int year, int month, int day) {
    int count = 0;
    for (int i = 0; i < event_count; i++) {
        if (events[i].year == year && events[i].month == month &&
            events[i].day == day)
            count++;
    }
    return count;
}

static void set_status(const char *text, int is_error) {
    copy_str(status_text, sizeof(status_text), text);
    status_error = is_error;
}

static int grid_x(void) { return 12; }
static int grid_y(void) { return 104; }
static int grid_w(void) { return 560; }
static int cell_w(void) { return grid_w() / 7; }
static int cell_h(void) { return 62; }
static int list_x(void) { return grid_x() + grid_w() + 16; }
static int list_w(void) { return win_w - list_x() - 12; }

static void draw_all(void) {
    char line[224];
    int first_wd = weekday_of(view_year, view_month, 1);
    int days = days_in_month(view_year, view_month);
    int list_y = grid_y() + 24;
    int shown = 0;
    gui_clear(gui, win, COL_BG);
    snprintf(line, sizeof(line), "%s %d", month_names[view_month - 1],
             view_year);
    gui_text(gui, win, 12, 56, 2, COL_INK, line);
    snprintf(line, sizeof(line), "Today: %04d-%02d-%02d", today_year,
             today_month, today_day);
    gui_text(gui, win, win_w - 12 - (int)strlen(line) * 8, 64, 1,
             COL_MUTED, line);
    for (int c = 0; c < 7; c++) {
        gui_text(gui, win, grid_x() + c * cell_w() + cell_w() / 2 - 12,
                 grid_y(), 1, COL_MUTED, day_names[c]);
    }
    for (int slot = 0; slot < 42; slot++) {
        int day = slot - first_wd + 1;
        int x = grid_x() + (slot % 7) * cell_w();
        int y = grid_y() + 24 + (slot / 7) * cell_h();
        gui_color_t fill = COL_PANEL;
        if (day < 1 || day > days) {
            gui_fill_rect(gui, win, x, y, cell_w() - 2, cell_h() - 2,
                          GUI_RGB(226, 232, 242));
            continue;
        }
        if (view_year == today_year && view_month == today_month &&
            day == today_day)
            fill = COL_TODAY;
        if (view_year == sel_year && view_month == sel_month &&
            day == sel_day)
            fill = COL_SEL;
        gui_round_rect(gui, win, x, y, cell_w() - 2, cell_h() - 2, 6, fill,
                       view_year == sel_year && view_month == sel_month &&
                               day == sel_day
                           ? COL_ACCENT
                           : COL_BORDER);
        snprintf(line, sizeof(line), "%d", day);
        gui_text(gui, win, x + 8, y + 6, 1,
                 view_year == today_year && view_month == today_month &&
                         day == today_day
                     ? COL_ACCENT
                     : COL_INK,
                 line);
        {
            int count = events_on(view_year, view_month, day);
            if (count > 0) {
                gui_circle(gui, win, x + cell_w() - 16, y + 14, 5, 1,
                           COL_ACCENT);
                snprintf(line, sizeof(line), "%d event%s", count,
                         count == 1 ? "" : "s");
                gui_text(gui, win, x + 8, y + 34, 1, COL_MUTED, line);
            }
        }
    }
    snprintf(line, sizeof(line), "%04d-%02d-%02d", sel_year, sel_month,
             sel_day);
    gui_text(gui, win, list_x(), grid_y(), 1, COL_INK, line);
    for (int i = 0; i < event_count; i++) {
        if (events[i].year != sel_year || events[i].month != sel_month ||
            events[i].day != sel_day)
            continue;
        if (list_y + 34 > win_h - 120) {
            gui_text(gui, win, list_x(), list_y, 1, COL_MUTED,
                     "More events this day...");
            break;
        }
        gui_round_rect(gui, win, list_x(), list_y, list_w(), 32, 6,
                       i == selected_event ? COL_SEL : COL_PANEL,
                       i == selected_event ? COL_ACCENT : COL_BORDER);
        snprintf(line, sizeof(line), "%02d:%02d %.24s", events[i].hour,
                 events[i].minute, events[i].title);
        gui_text(gui, win, list_x() + 8, list_y + 8, 1, COL_INK, line);
        list_y += 38;
        shown++;
    }
    if (shown == 0) {
        gui_text(gui, win, list_x(), list_y, 1, COL_MUTED,
                 "No events this day.");
    }
    gui_text(gui, win, 12, win_h - 96, 1, COL_MUTED, "Time");
    gui_text(gui, win, 128, win_h - 96, 1, COL_MUTED, "Event title");
    gui_text(gui, win, 12, win_h - 44, 1,
             status_error ? COL_ERROR : COL_OK, status_text);
    gui_text(gui, win, 12, win_h - 24, 1, COL_MUTED,
             "Arrows move day  PageUp/PageDown month  Enter in title adds  "
             "Esc quit");
    {
        char title[96];
        snprintf(title, sizeof(title), "Calendar - %s %d",
                 month_names[view_month - 1], view_year);
        gui_set_title(gui, win, title);
    }
    gui_present(gui, win);
}

static void create_textboxes(void) {
    gui_textbox(gui, win, W_TIME, 56, win_h - 104, 64, 32, time_text);
    gui_textbox(gui, win, W_TITLE, 208, win_h - 104, 360, 32, title_text);
}

static void create_widgets(void) {
    gui_button(gui, win, W_PREV, 12, 8, 88, 32, "< Prev");
    gui_button(gui, win, W_TODAY, 108, 8, 88, 32, "Today");
    gui_button(gui, win, W_NEXT, 204, 8, 88, 32, "Next >");
    gui_button(gui, win, W_ADD, 580, win_h - 104, 88, 32, "Add");
    gui_button(gui, win, W_DELETE, 676, win_h - 104, 104, 32, "Delete");
    create_textboxes();
}

static void drop_focus(void) {
    gui_widget_remove(gui, win, W_TIME);
    gui_widget_remove(gui, win, W_TITLE);
    create_textboxes();
}

static void recreate_button(int id) {
    gui_widget_remove(gui, win, id);
    if (id == W_PREV) gui_button(gui, win, id, 12, 8, 88, 32, "< Prev");
    if (id == W_TODAY) gui_button(gui, win, id, 108, 8, 88, 32, "Today");
    if (id == W_NEXT) gui_button(gui, win, id, 204, 8, 88, 32, "Next >");
    if (id == W_ADD)
        gui_button(gui, win, id, 580, win_h - 104, 88, 32, "Add");
    if (id == W_DELETE)
        gui_button(gui, win, id, 676, win_h - 104, 104, 32, "Delete");
}

static int parse_time(const char *text, int *hour, int *minute) {
    char extra;
    if (sscanf(text, "%d:%d%c", hour, minute, &extra) != 2) return -1;
    if (*hour < 0 || *hour > 23 || *minute < 0 || *minute > 59) return -1;
    return 0;
}

static int persist_or_report(const char *done) {
    char line[224];
    if (save_events(store_path) < 0) {
        snprintf(line, sizeof(line),
                 "Cannot save events to %.70s: %s. Change kept in memory "
                 "only.",
                 store_path, strerror(errno));
        set_status(line, 1);
        return -1;
    }
    set_status(done, 0);
    return 0;
}

static void do_add(void) {
    int hour;
    int minute;
    char line[224];
    const char *title = title_text;
    while (*title == ' ') title++;
    if (!title[0]) {
        set_status("Type an event title first, then Add.", 1);
        return;
    }
    if (strlen(title) >= TITLE_MAX) {
        set_status("Event titles are limited to 95 characters.", 1);
        return;
    }
    if (parse_time(time_text, &hour, &minute) < 0) {
        set_status("Time must be HH:MM between 00:00 and 23:59.", 1);
        return;
    }
    if (add_event(sel_year, sel_month, sel_day, hour, minute, title) < 0) {
        set_status(errno == ENOSPC ? "Calendar is full (1024 events)." :
                                      "That date or title is not valid.",
                   1);
        return;
    }
    snprintf(line, sizeof(line), "Added %04d-%02d-%02d %02d:%02d %.40s",
             sel_year, sel_month, sel_day, hour, minute, title);
    if (persist_or_report(line) == 0) {
        title_text[0] = 0;
        drop_focus();
        gui_notify(gui, "Calendar event added", line, GUI_NOTIFY_LOW);
    }
}

static void do_delete(void) {
    char line[224];
    if (selected_event < 0 || selected_event >= event_count) {
        set_status("Click an event in the day list first, then Delete.", 1);
        return;
    }
    if (!confirm_delete) {
        confirm_delete = 1;
        snprintf(line, sizeof(line),
                 "Delete %.50s? Press Delete again to confirm.",
                 events[selected_event].title);
        set_status(line, 1);
        return;
    }
    snprintf(line, sizeof(line), "Deleted %.60s",
             events[selected_event].title);
    remove_event(selected_event);
    persist_or_report(line);
}

static void go_today(void) {
    sel_year = today_year;
    sel_month = today_month;
    sel_day = today_day;
    view_year = today_year;
    view_month = today_month;
    selected_event = -1;
    confirm_delete = 0;
    set_status("Showing today.", 0);
}

static void handle_mouse(struct gui_event *event) {
    if (event->wheel != 0) {
        shift_month(&view_year, &view_month, event->wheel > 0 ? -1 : 1);
        draw_all();
        return;
    }
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (!(event->buttons & GUI_MOUSE_LEFT)) return;
    if (event->x >= grid_x() && event->x < grid_x() + grid_w() &&
        event->y >= grid_y() + 24 &&
        event->y < grid_y() + 24 + 6 * cell_h()) {
        int col = (event->x - grid_x()) / cell_w();
        int row = (event->y - grid_y() - 24) / cell_h();
        int slot = row * 7 + col;
        int day = slot - weekday_of(view_year, view_month, 1) + 1;
        if (day >= 1 && day <= days_in_month(view_year, view_month)) {
            sel_year = view_year;
            sel_month = view_month;
            sel_day = day;
            selected_event = -1;
            confirm_delete = 0;
            drop_focus();
            {
                char line[128];
                snprintf(line, sizeof(line), "Selected %04d-%02d-%02d (%d "
                         "event%s).", sel_year, sel_month, sel_day,
                         events_on(sel_year, sel_month, sel_day),
                         events_on(sel_year, sel_month, sel_day) == 1 ?
                             "" : "s");
                set_status(line, 0);
            }
            draw_all();
        }
        return;
    }
    if (event->x >= list_x() && event->x < list_x() + list_w() &&
        event->y >= grid_y() + 24) {
        int list_y = grid_y() + 24;
        for (int i = 0; i < event_count; i++) {
            if (events[i].year != sel_year || events[i].month != sel_month ||
                events[i].day != sel_day)
                continue;
            if (event->y >= list_y && event->y < list_y + 32) {
                selected_event = i;
                confirm_delete = 0;
                snprintf(time_text, sizeof(time_text), "%02d:%02d",
                         events[i].hour, events[i].minute);
                copy_str(title_text, sizeof(title_text), events[i].title);
                drop_focus();
                set_status("Event selected. Delete removes it.", 0);
                draw_all();
                return;
            }
            list_y += 38;
            if (list_y + 34 > win_h - 120) break;
        }
    }
}

static int handle_key(struct gui_event *event) {
    int key = event->key;
    if (key == GUI_KEY_ESCAPE || key == 17) return 1;
    if (key == GUI_KEY_LEFT) shift_day(-1);
    else if (key == GUI_KEY_RIGHT) shift_day(1);
    else if (key == GUI_KEY_UP) shift_day(-7);
    else if (key == GUI_KEY_DOWN) shift_day(7);
    else if (key == GUI_KEY_PAGE_UP) {
        shift_month(&view_year, &view_month, -1);
        sel_year = view_year;
        sel_month = view_month;
        if (sel_day > days_in_month(sel_year, sel_month))
            sel_day = days_in_month(sel_year, sel_month);
        selected_event = -1;
    } else if (key == GUI_KEY_PAGE_DOWN) {
        shift_month(&view_year, &view_month, 1);
        sel_year = view_year;
        sel_month = view_month;
        if (sel_day > days_in_month(sel_year, sel_month))
            sel_day = days_in_month(sel_year, sel_month);
        selected_event = -1;
    } else if (key == GUI_KEY_HOME) {
        go_today();
    } else {
        return 0;
    }
    draw_all();
    return 0;
}

static void init_today(void) {
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (tm) {
        today_year = tm->tm_year + 1900;
        today_month = tm->tm_mon + 1;
        today_day = tm->tm_mday;
    } else {
        today_year = 2026;
        today_month = 1;
        today_day = 1;
    }
    sel_year = view_year = today_year;
    sel_month = view_month = today_month;
    sel_day = today_day;
}

static void print_help(void) {
    printf("usage: calendar\n");
    printf("       calendar --list [YYYY-MM]\n");
    printf("       calendar --add YYYY-MM-DD HH:MM TITLE...\n");
    printf("       calendar --selftest [FILE]\n");
    printf("\n");
    printf("Graphical monthly calendar. Today is highlighted, days with\n");
    printf("events show a dot and count, and the selected day lists its\n");
    printf("events. Add uses the selected day with the time and title\n");
    printf("boxes; Delete removes the clicked event after a second\n");
    printf("confirming press. Every change is saved at once.\n");
    printf("\n");
    printf("Events persist in ~/.calendar, one per line after a\n");
    printf("\"JAPCAL 1\" header: YYYY-MM-DD, a tab, HH:MM, a tab, title.\n");
    printf("Keys: arrows move by day or week, PageUp/PageDown change\n");
    printf("month, Home goes to today, Esc quits.\n");
    printf("--list prints events, optionally for one month. --add adds\n");
    printf("an event without the window. --selftest checks date math\n");
    printf("and save/load in FILE (default ~/.calendar.selftest), then\n");
    printf("deletes that file; your real calendar is not touched.\n");
}

static int load_store_for_cli(void) {
    int skipped = 0;
    default_store_path(store_path, sizeof(store_path));
    if (load_events(store_path, &skipped) < 0) {
        if (errno == ENOENT) {
            event_count = 0;
            return 0;
        }
        fprintf(stderr, "calendar: cannot read %s: %s\n", store_path,
                strerror(errno));
        return -1;
    }
    if (skipped > 0)
        fprintf(stderr, "calendar: skipped %d invalid line%s in %s\n",
                skipped, skipped == 1 ? "" : "s", store_path);
    return 0;
}

static int run_list(const char *month_arg) {
    int year = 0;
    int month = 0;
    int shown = 0;
    if (month_arg) {
        char extra;
        if (sscanf(month_arg, "%d-%d%c", &year, &month, &extra) != 2 ||
            month < 1 || month > 12) {
            fprintf(stderr, "calendar: month must be YYYY-MM\n");
            return 1;
        }
    }
    if (load_store_for_cli() < 0) return 1;
    for (int i = 0; i < event_count; i++) {
        if (month_arg &&
            (events[i].year != year || events[i].month != month))
            continue;
        printf("%04d-%02d-%02d %02d:%02d %s\n", events[i].year,
               events[i].month, events[i].day, events[i].hour,
               events[i].minute, events[i].title);
        shown++;
    }
    if (shown == 0) printf("No events.\n");
    return 0;
}

static int run_add(int argc, char **argv) {
    int year;
    int month;
    int day;
    int hour;
    int minute;
    char extra;
    char title[TITLE_MAX] = "";
    if (sscanf(argv[2], "%d-%d-%d%c", &year, &month, &day, &extra) != 3 ||
        !valid_date(year, month, day)) {
        fprintf(stderr, "calendar: date must be a real YYYY-MM-DD\n");
        return 1;
    }
    if (parse_time(argv[3], &hour, &minute) < 0) {
        fprintf(stderr, "calendar: time must be HH:MM, 00:00 to 23:59\n");
        return 1;
    }
    for (int i = 4; i < argc; i++) {
        if (title[0]) strncat(title, " ", sizeof(title) - strlen(title) - 1);
        strncat(title, argv[i], sizeof(title) - strlen(title) - 1);
    }
    if (!title[0]) {
        fprintf(stderr, "calendar: an event title is required\n");
        return 1;
    }
    if (load_store_for_cli() < 0) return 1;
    if (add_event(year, month, day, hour, minute, title) < 0) {
        fprintf(stderr, "calendar: cannot add event: %s\n", strerror(errno));
        return 1;
    }
    if (save_events(store_path) < 0) {
        fprintf(stderr, "calendar: cannot save %s: %s\n", store_path,
                strerror(errno));
        return 1;
    }
    printf("Added %04d-%02d-%02d %02d:%02d %s\n", year, month, day, hour,
           minute, title);
    return 0;
}

static int run_selftest(const char *path_arg) {
    char path[PATH_MAX_LEN];
    int skipped = 0;
    if (path_arg) {
        copy_str(path, sizeof(path), path_arg);
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) home = "/";
        if (strcmp(home, "/") == 0)
            snprintf(path, sizeof(path), "/.calendar.selftest");
        else
            snprintf(path, sizeof(path), "%s/.calendar.selftest", home);
    }
    if (days_in_month(2024, 2) != 29 || days_in_month(2026, 2) != 28 ||
        weekday_of(2026, 12, 30) != 3 || !valid_date(2024, 2, 29) ||
        valid_date(2026, 2, 29)) {
        fprintf(stderr, "calendar: selftest date math failed\n");
        return 1;
    }
    event_count = 0;
    if (add_event(2026, 12, 30, 17, 0, "Selftest event") < 0 ||
        add_event(2024, 2, 29, 9, 30, "Leap day") < 0) {
        fprintf(stderr, "calendar: selftest cannot add events\n");
        return 1;
    }
    if (save_events(path) < 0) {
        fprintf(stderr, "calendar: selftest cannot write %s: %s\n", path,
                strerror(errno));
        return 1;
    }
    event_count = 0;
    if (load_events(path, &skipped) < 0 || event_count != 2 ||
        skipped != 0 || events[0].year != 2024 ||
        strcmp(events[1].title, "Selftest event") != 0) {
        fprintf(stderr, "calendar: selftest round trip mismatch\n");
        unlink(path);
        return 1;
    }
    unlink(path);
    printf("calendar selftest: PASS (leap years, weekday, save/load, "
           "sorting)\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 ||
                     strcmp(argv[1], "-h") == 0)) {
        print_help();
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "--selftest") == 0) {
        if (argc > 3) {
            fprintf(stderr, "usage: calendar --selftest [FILE]\n");
            return 1;
        }
        return run_selftest(argc > 2 ? argv[2] : NULL);
    }
    if (argc > 1 && strcmp(argv[1], "--list") == 0) {
        if (argc > 3) {
            fprintf(stderr, "usage: calendar --list [YYYY-MM]\n");
            return 1;
        }
        return run_list(argc > 2 ? argv[2] : NULL);
    }
    if (argc > 1 && strcmp(argv[1], "--add") == 0) {
        if (argc < 5) {
            fprintf(stderr,
                    "usage: calendar --add YYYY-MM-DD HH:MM TITLE...\n");
            return 1;
        }
        return run_add(argc, argv);
    }
    if (argc > 1) {
        fprintf(stderr, "usage: calendar  (see --help)\n");
        return 1;
    }
    init_today();
    default_store_path(store_path, sizeof(store_path));
    {
        int skipped = 0;
        if (load_events(store_path, &skipped) < 0) {
            if (errno == ENOENT) {
                event_count = 0;
                set_status("No events yet. Click a day, type a title, "
                           "press Add.", 0);
            } else {
                char line[224];
                snprintf(line, sizeof(line), "Cannot read %.70s: %s",
                         store_path, strerror(errno));
                set_status(line, 1);
            }
        } else if (skipped > 0) {
            char line[224];
            snprintf(line, sizeof(line),
                     "Loaded %d events; skipped %d invalid line%s.",
                     event_count, skipped, skipped == 1 ? "" : "s");
            set_status(line, 1);
        }
    }
    gui = gui_connect("calendar");
    if (!gui) {
        fprintf(stderr, "calendar: start the window manager first (ui)\n");
        return 1;
    }
    win = gui_create_window(gui, "Calendar", WIN_W, WIN_H, "calendar");
    if (win < 0) {
        fprintf(stderr, "calendar: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    create_widgets();
    draw_all();
    for (;;) {
        struct gui_event event;
        int result = gui_wait_event(gui, &event);
        if (result < 0) break;
        if (event.window != win && event.type != GUI_EV_DISCONNECTED)
            continue;
        if (event.type == GUI_EV_CLOSE) {
            break;
        } else if (event.type == GUI_EV_BUTTON) {
            if (event.widget == W_PREV) {
                shift_month(&view_year, &view_month, -1);
                sel_year = view_year;
                sel_month = view_month;
                if (sel_day > days_in_month(sel_year, sel_month))
                    sel_day = days_in_month(sel_year, sel_month);
                selected_event = -1;
            } else if (event.widget == W_NEXT) {
                shift_month(&view_year, &view_month, 1);
                sel_year = view_year;
                sel_month = view_month;
                if (sel_day > days_in_month(sel_year, sel_month))
                    sel_day = days_in_month(sel_year, sel_month);
                selected_event = -1;
            } else if (event.widget == W_TODAY) {
                go_today();
            } else if (event.widget == W_ADD) {
                do_add();
            } else if (event.widget == W_DELETE) {
                do_delete();
            }
            recreate_button(event.widget);
            draw_all();
        } else if (event.type == GUI_EV_TEXT) {
            if (event.widget == W_TIME)
                copy_str(time_text, sizeof(time_text), event.text);
            else if (event.widget == W_TITLE)
                copy_str(title_text, sizeof(title_text), event.text);
        } else if (event.type == GUI_EV_TEXT_ENTER) {
            if (event.widget == W_TIME) {
                copy_str(time_text, sizeof(time_text), event.text);
                drop_focus();
                draw_all();
            } else if (event.widget == W_TITLE) {
                copy_str(title_text, sizeof(title_text), event.text);
                do_add();
                draw_all();
            }
        } else if (event.type == GUI_EV_MOUSE) {
            if (event.kind == GUI_MOUSE_MOVE && event.wheel == 0) continue;
            handle_mouse(&event);
        } else if (event.type == GUI_EV_KEY) {
            if (handle_key(&event)) break;
        }
    }
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return 0;
}
