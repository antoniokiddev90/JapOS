#include <ctype.h>
#include <errno.h>
#include <gui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WIN_W 880
#define WIN_H 620
#define PATH_MAX_LEN 1024
#define MAX_CONTACTS 512
#define FIELD_MAX 96
#define W_NEW 1
#define W_SAVE 2
#define W_DELETE 3
#define W_SEARCH 4
#define W_NAME 5
#define W_EMAIL 6
#define W_PHONE 7
#define W_NOTES 8

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);
static const gui_color_t COL_SEL = GUI_RGB(214, 228, 252);
static const gui_color_t COL_ERROR = GUI_RGB(190, 40, 40);
static const gui_color_t COL_OK = GUI_RGB(30, 130, 60);

struct contact {
    char name[FIELD_MAX];
    char email[FIELD_MAX];
    char phone[FIELD_MAX];
    char notes[FIELD_MAX];
};

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static struct contact contacts[MAX_CONTACTS];
static int contact_count;
static int selected = -1;
static int confirm_delete;
static int list_top;
static char search_text[128] = "";
static char name_text[128] = "";
static char email_text[128] = "";
static char phone_text[128] = "";
static char notes_text[128] = "";
static char store_path[PATH_MAX_LEN] = "";
static char status_text[224] =
    "Search, click a contact, or fill the fields and press Save.";
static int status_error;

static void copy_str(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    snprintf(dst, cap, "%s", src ? src : "");
}

static int contains_ci(const char *haystack, const char *needle) {
    size_t hlen = strlen(haystack);
    size_t nlen = strlen(needle);
    if (nlen == 0) return 1;
    if (nlen > hlen) return 0;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0;
        while (j < nlen &&
               tolower((unsigned char)haystack[i + j]) ==
                   tolower((unsigned char)needle[j]))
            j++;
        if (j == nlen) return 1;
    }
    return 0;
}

static int matches(const struct contact *contact, const char *query) {
    return contains_ci(contact->name, query) ||
           contains_ci(contact->email, query) ||
           contains_ci(contact->phone, query) ||
           contains_ci(contact->notes, query);
}

static int contact_cmp(const struct contact *a, const struct contact *b) {
    int by_name = 0;
    const char *pa = a->name;
    const char *pb = b->name;
    while (*pa && *pb) {
        int ca = tolower((unsigned char)*pa);
        int cb = tolower((unsigned char)*pb);
        if (ca != cb) {
            by_name = ca - cb;
            break;
        }
        pa++;
        pb++;
    }
    if (by_name == 0) by_name = (int)strlen(a->name) - (int)strlen(b->name);
    if (by_name != 0) return by_name;
    return strcmp(a->email, b->email);
}

static void sort_contacts(void) {
    for (int i = 1; i < contact_count; i++) {
        struct contact item = contacts[i];
        int j = i - 1;
        while (j >= 0 && contact_cmp(&contacts[j], &item) > 0) {
            contacts[j + 1] = contacts[j];
            j--;
        }
        contacts[j + 1] = item;
    }
}

static void default_store_path(char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = "/";
    if (strcmp(home, "/") == 0) snprintf(out, cap, "/.contacts");
    else snprintf(out, cap, "%s/.contacts", home);
}

static void write_escaped(FILE *f, const char *text, int *ok) {
    for (const char *p = text; *p; p++) {
        if (*p == '\\') {
            if (fputs("\\\\", f) == EOF) *ok = 0;
        } else if (*p == '\t') {
            if (fputs("\\t", f) == EOF) *ok = 0;
        } else if (*p == '\n') {
            if (fputs("\\n", f) == EOF) *ok = 0;
        } else if (fputc((unsigned char)*p, f) == EOF) {
            *ok = 0;
        }
    }
}

static int save_contacts(const char *path) {
    char tmp[PATH_MAX_LEN + 8];
    FILE *f;
    int ok = 1;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) return -1;
    if (fprintf(f, "JAPCONTACTS 1\n") < 0) ok = 0;
    for (int i = 0; i < contact_count && ok; i++) {
        write_escaped(f, contacts[i].name, &ok);
        if (fputc('\t', f) == EOF) ok = 0;
        write_escaped(f, contacts[i].email, &ok);
        if (fputc('\t', f) == EOF) ok = 0;
        write_escaped(f, contacts[i].phone, &ok);
        if (fputc('\t', f) == EOF) ok = 0;
        write_escaped(f, contacts[i].notes, &ok);
        if (fputc('\n', f) == EOF) ok = 0;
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

static void unescape_into(char *dst, size_t cap, const char *src) {
    size_t w = 0;
    for (size_t i = 0; src[i] && w + 1 < cap; i++) {
        if (src[i] == '\\' && src[i + 1]) {
            i++;
            if (src[i] == 't') dst[w++] = '\t';
            else if (src[i] == 'n') dst[w++] = '\n';
            else dst[w++] = src[i];
        } else {
            dst[w++] = src[i];
        }
    }
    dst[w] = 0;
}

static int load_contacts(const char *path, int *skipped) {
    FILE *f = fopen(path, "rb");
    char line[512];
    *skipped = 0;
    if (!f) return -1;
    contact_count = 0;
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        char *fields[4];
        int field_count = 1;
        struct contact item;
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        if (!line[0] || strcmp(line, "JAPCONTACTS 1") == 0) continue;
        fields[0] = line;
        for (char *p = line; *p && field_count < 4; p++) {
            if (*p == '\t') {
                *p = 0;
                fields[field_count++] = p + 1;
            }
        }
        if (field_count != 4 || !fields[0][0]) {
            (*skipped)++;
            continue;
        }
        if (contact_count >= MAX_CONTACTS) {
            (*skipped)++;
            continue;
        }
        unescape_into(item.name, sizeof(item.name), fields[0]);
        unescape_into(item.email, sizeof(item.email), fields[1]);
        unescape_into(item.phone, sizeof(item.phone), fields[2]);
        unescape_into(item.notes, sizeof(item.notes), fields[3]);
        contacts[contact_count++] = item;
    }
    if (ferror(f)) {
        int saved = errno;
        fclose(f);
        errno = saved ? saved : EIO;
        return -1;
    }
    fclose(f);
    sort_contacts();
    return 0;
}

static const char *validate(const char *name, const char *email) {
    const char *at;
    const char *dot;
    if (!name[0]) return "A name is required.";
    if (strlen(name) >= FIELD_MAX || strlen(email) >= FIELD_MAX)
        return "Fields are limited to 95 characters.";
    if (email[0]) {
        at = strchr(email, '@');
        if (!at || at == email || strchr(at + 1, '@')) {
            return "Email must look like name@example.com.";
        }
        dot = strchr(at + 1, '.');
        if (!dot || dot == at + 1 || !dot[1] || strchr(email, ' ')) {
            return "Email must look like name@example.com.";
        }
    }
    return NULL;
}

static void trim_into(char *dst, size_t cap, const char *src) {
    while (*src == ' ' || *src == '\t') src++;
    copy_str(dst, cap, src);
    {
        size_t len = strlen(dst);
        while (len > 0 && (dst[len - 1] == ' ' || dst[len - 1] == '\t'))
            dst[--len] = 0;
    }
}

static int upsert_contact(int idx, const char *name, const char *email,
                          const char *phone, const char *notes,
                          char *error, size_t error_cap) {
    struct contact item;
    const char *problem;
    trim_into(item.name, sizeof(item.name), name);
    trim_into(item.email, sizeof(item.email), email);
    trim_into(item.phone, sizeof(item.phone), phone);
    trim_into(item.notes, sizeof(item.notes), notes);
    problem = validate(item.name, item.email);
    if (!problem && (strlen(phone) >= FIELD_MAX ||
                     strlen(notes) >= FIELD_MAX))
        problem = "Fields are limited to 95 characters.";
    if (problem) {
        copy_str(error, error_cap, problem);
        return -1;
    }
    if (idx >= 0 && idx < contact_count) {
        contacts[idx] = item;
    } else {
        if (contact_count >= MAX_CONTACTS) {
            copy_str(error, error_cap, "Contacts is full (512 contacts).");
            return -1;
        }
        contacts[contact_count++] = item;
    }
    sort_contacts();
    for (int i = 0; i < contact_count; i++) {
        if (contact_cmp(&contacts[i], &item) == 0 &&
            strcmp(contacts[i].phone, item.phone) == 0 &&
            strcmp(contacts[i].notes, item.notes) == 0)
            return i;
    }
    return -1;
}

static void remove_contact(int idx) {
    if (idx < 0 || idx >= contact_count) return;
    memmove(&contacts[idx], &contacts[idx + 1],
            (size_t)(contact_count - idx - 1) * sizeof(struct contact));
    contact_count--;
    selected = -1;
    confirm_delete = 0;
}

static void set_status(const char *text, int is_error) {
    copy_str(status_text, sizeof(status_text), text);
    status_error = is_error;
}

static int list_x(void) { return 12; }
static int list_y(void) { return 108; }
static int list_w(void) { return 400; }
static int list_h(void) { return win_h - list_y() - 64; }
static int row_h(void) { return 44; }
static int visible_rows(void) { return list_h() / row_h(); }
static int form_x(void) { return 436; }

static int filtered_count(void) {
    int count = 0;
    for (int i = 0; i < contact_count; i++) {
        if (matches(&contacts[i], search_text)) count++;
    }
    return count;
}

static void draw_all(void) {
    char line[224];
    int shown = 0;
    int skipped = 0;
    int total = filtered_count();
    gui_clear(gui, win, COL_BG);
    gui_text(gui, win, 12, 64, 1, COL_MUTED, "Search");
    snprintf(line, sizeof(line), "%d of %d contacts", total, contact_count);
    gui_text(gui, win, 12, 88, 1, COL_INK, line);
    gui_round_rect(gui, win, list_x(), list_y(), list_w(), list_h(), 8,
                   COL_PANEL, COL_BORDER);
    for (int i = 0; i < contact_count; i++) {
        int y;
        if (!matches(&contacts[i], search_text)) continue;
        if (skipped < list_top) {
            skipped++;
            continue;
        }
        if (shown >= visible_rows()) break;
        y = list_y() + 6 + shown * row_h();
        if (i == selected) {
            gui_round_rect(gui, win, list_x() + 6, y, list_w() - 12,
                           row_h() - 6, 6, COL_SEL, COL_ACCENT);
        }
        snprintf(line, sizeof(line), "%.42s", contacts[i].name);
        gui_text(gui, win, list_x() + 16, y + 4, 1, COL_INK, line);
        snprintf(line, sizeof(line), "%.30s  %.18s", contacts[i].email,
                 contacts[i].phone);
        gui_text(gui, win, list_x() + 16, y + 22, 1, COL_MUTED, line);
        shown++;
    }
    if (total == 0) {
        gui_text(gui, win, list_x() + 16, list_y() + 16, 1, COL_MUTED,
                 contact_count == 0 ? "No contacts yet." :
                                      "No contact matches the search.");
    }
    gui_text(gui, win, form_x(), 88, 1, COL_MUTED, "Name");
    gui_text(gui, win, form_x(), 152, 1, COL_MUTED, "Email");
    gui_text(gui, win, form_x(), 216, 1, COL_MUTED, "Phone");
    gui_text(gui, win, form_x(), 280, 1, COL_MUTED, "Notes");
    gui_text(gui, win, form_x(), 356, 1, COL_MUTED,
             selected >= 0 ? "Save updates the selected contact." :
                             "Save adds a new contact.");
    gui_text(gui, win, 12, win_h - 44, 1,
             status_error ? COL_ERROR : COL_OK, status_text);
    gui_text(gui, win, 12, win_h - 24, 1, COL_MUTED,
             "Click to select  Arrows move  Wheel scrolls  Ctrl+N new  "
             "Esc quit");
    gui_present(gui, win);
}

static void create_textboxes(void) {
    gui_textbox(gui, win, W_SEARCH, 72, 56, 340, 32, search_text);
    gui_textbox(gui, win, W_NAME, form_x(), 108, win_w - form_x() - 12, 32,
                name_text);
    gui_textbox(gui, win, W_EMAIL, form_x(), 172, win_w - form_x() - 12, 32,
                email_text);
    gui_textbox(gui, win, W_PHONE, form_x(), 236, win_w - form_x() - 12, 32,
                phone_text);
    gui_textbox(gui, win, W_NOTES, form_x(), 300, win_w - form_x() - 12, 32,
                notes_text);
}

static void create_widgets(void) {
    gui_button(gui, win, W_NEW, form_x(), 8, 88, 32, "New");
    gui_button(gui, win, W_SAVE, form_x() + 96, 8, 88, 32, "Save");
    gui_button(gui, win, W_DELETE, form_x() + 192, 8, 104, 32, "Delete");
    create_textboxes();
}

static void drop_focus(void) {
    gui_widget_remove(gui, win, W_SEARCH);
    gui_widget_remove(gui, win, W_NAME);
    gui_widget_remove(gui, win, W_EMAIL);
    gui_widget_remove(gui, win, W_PHONE);
    gui_widget_remove(gui, win, W_NOTES);
    create_textboxes();
}

static void recreate_button(int id) {
    gui_widget_remove(gui, win, id);
    if (id == W_NEW) gui_button(gui, win, id, form_x(), 8, 88, 32, "New");
    if (id == W_SAVE)
        gui_button(gui, win, id, form_x() + 96, 8, 88, 32, "Save");
    if (id == W_DELETE)
        gui_button(gui, win, id, form_x() + 192, 8, 104, 32, "Delete");
}

static void load_into_form(int idx) {
    selected = idx;
    confirm_delete = 0;
    if (idx >= 0 && idx < contact_count) {
        copy_str(name_text, sizeof(name_text), contacts[idx].name);
        copy_str(email_text, sizeof(email_text), contacts[idx].email);
        copy_str(phone_text, sizeof(phone_text), contacts[idx].phone);
        copy_str(notes_text, sizeof(notes_text), contacts[idx].notes);
    } else {
        name_text[0] = 0;
        email_text[0] = 0;
        phone_text[0] = 0;
        notes_text[0] = 0;
    }
    drop_focus();
}

static int persist_or_report(const char *done) {
    char line[224];
    if (save_contacts(store_path) < 0) {
        snprintf(line, sizeof(line),
                 "Cannot save contacts to %.70s: %s. Change kept in "
                 "memory only.",
                 store_path, strerror(errno));
        set_status(line, 1);
        return -1;
    }
    set_status(done, 0);
    return 0;
}

static void do_new(void) {
    load_into_form(-1);
    set_status("New contact. Fill the fields and press Save.", 0);
}

static void do_save(void) {
    char error[128];
    char line[224];
    int was_new = selected < 0;
    int idx = upsert_contact(selected, name_text, email_text, phone_text,
                             notes_text, error, sizeof(error));
    if (idx < 0) {
        set_status(error, 1);
        return;
    }
    selected = idx;
    confirm_delete = 0;
    snprintf(line, sizeof(line), "%s %.60s.", was_new ? "Added" : "Updated",
             contacts[idx].name);
    if (persist_or_report(line) == 0)
        gui_notify(gui, "Contact saved", line, GUI_NOTIFY_LOW);
    load_into_form(selected);
}

static void do_delete(void) {
    char line[224];
    if (selected < 0 || selected >= contact_count) {
        set_status("Click a contact first, then Delete.", 1);
        return;
    }
    if (!confirm_delete) {
        confirm_delete = 1;
        snprintf(line, sizeof(line),
                 "Delete %.50s? Press Delete again to confirm.",
                 contacts[selected].name);
        set_status(line, 1);
        return;
    }
    snprintf(line, sizeof(line), "Deleted %.60s.", contacts[selected].name);
    remove_contact(selected);
    load_into_form(-1);
    persist_or_report(line);
}

static void select_filtered(int delta) {
    int idx = selected;
    int step = delta > 0 ? 1 : -1;
    int remaining = delta > 0 ? delta : -delta;
    if (contact_count == 0) return;
    if (idx < 0) idx = step > 0 ? -1 : contact_count;
    while (remaining > 0) {
        int next = idx + step;
        while (next >= 0 && next < contact_count &&
               !matches(&contacts[next], search_text))
            next += step;
        if (next < 0 || next >= contact_count) break;
        idx = next;
        remaining--;
    }
    if (idx >= 0 && idx < contact_count && idx != selected) {
        load_into_form(idx);
        {
            int pos = 0;
            for (int i = 0; i < idx; i++) {
                if (matches(&contacts[i], search_text)) pos++;
            }
            if (pos < list_top) list_top = pos;
            if (pos >= list_top + visible_rows())
                list_top = pos - visible_rows() + 1;
        }
    }
}

static void handle_mouse(struct gui_event *event) {
    if (event->wheel != 0) {
        int max_top = filtered_count() - visible_rows();
        if (max_top < 0) max_top = 0;
        list_top -= event->wheel;
        if (list_top > max_top) list_top = max_top;
        if (list_top < 0) list_top = 0;
        draw_all();
        return;
    }
    if (event->kind != GUI_MOUSE_DOWN) return;
    if (!(event->buttons & GUI_MOUSE_LEFT)) return;
    if (event->x < list_x() || event->x >= list_x() + list_w()) return;
    if (event->y < list_y() + 6 || event->y >= list_y() + list_h()) return;
    {
        int slot = (event->y - list_y() - 6) / row_h();
        int skipped = 0;
        int shown = 0;
        for (int i = 0; i < contact_count; i++) {
            if (!matches(&contacts[i], search_text)) continue;
            if (skipped < list_top) {
                skipped++;
                continue;
            }
            if (shown == slot) {
                load_into_form(i);
                {
                    char line[160];
                    snprintf(line, sizeof(line), "Selected %.70s.",
                             contacts[i].name);
                    set_status(line, 0);
                }
                draw_all();
                return;
            }
            shown++;
            if (shown >= visible_rows()) break;
        }
    }
}

static int handle_key(struct gui_event *event) {
    int key = event->key;
    if (key == GUI_KEY_ESCAPE || key == 17) return 1;
    if (key == 14) {
        do_new();
        draw_all();
        return 0;
    }
    if (key == 19) {
        do_save();
        draw_all();
        return 0;
    }
    if (key == GUI_KEY_UP) select_filtered(-1);
    else if (key == GUI_KEY_DOWN) select_filtered(1);
    else if (key == GUI_KEY_PAGE_UP) select_filtered(-visible_rows());
    else if (key == GUI_KEY_PAGE_DOWN) select_filtered(visible_rows());
    else return 0;
    draw_all();
    return 0;
}

static void print_help(void) {
    printf("usage: contacts\n");
    printf("       contacts --list [QUERY]\n");
    printf("       contacts --add NAME EMAIL PHONE NOTES\n");
    printf("       contacts --selftest [FILE]\n");
    printf("\n");
    printf("Graphical address book. Search filters by name, email, phone\n");
    printf("or notes as you type. Click a contact to edit it; New clears\n");
    printf("the form so Save adds instead of updating. Delete asks for a\n");
    printf("second confirming press. Every change is saved at once.\n");
    printf("A name is required; an email, when given, must look like\n");
    printf("name@example.com. Fields hold up to 95 characters.\n");
    printf("\n");
    printf("Contacts persist in ~/.contacts, one per line after a\n");
    printf("\"JAPCONTACTS 1\" header, as tab-separated name, email,\n");
    printf("phone and notes with backslash escapes for tab, newline\n");
    printf("and backslash itself.\n");
    printf("Keys: arrows and PageUp/PageDown move, Ctrl+N new, Ctrl+S\n");
    printf("save, Esc quit.\n");
    printf("--list prints contacts matching QUERY. --add adds one\n");
    printf("without the window; use \"\" for an empty field. --selftest\n");
    printf("checks validation, search and save/load in FILE (default\n");
    printf("~/.contacts.selftest), then deletes it; your real contacts\n");
    printf("are not touched.\n");
}

static int load_store_for_cli(void) {
    int skipped = 0;
    default_store_path(store_path, sizeof(store_path));
    if (load_contacts(store_path, &skipped) < 0) {
        if (errno == ENOENT) {
            contact_count = 0;
            return 0;
        }
        fprintf(stderr, "contacts: cannot read %s: %s\n", store_path,
                strerror(errno));
        return -1;
    }
    if (skipped > 0)
        fprintf(stderr, "contacts: skipped %d invalid line%s in %s\n",
                skipped, skipped == 1 ? "" : "s", store_path);
    return 0;
}

static int run_list(const char *query) {
    int shown = 0;
    if (load_store_for_cli() < 0) return 1;
    for (int i = 0; i < contact_count; i++) {
        if (query && !matches(&contacts[i], query)) continue;
        printf("%s\t%s\t%s\t%s\n", contacts[i].name, contacts[i].email,
               contacts[i].phone, contacts[i].notes);
        shown++;
    }
    if (shown == 0) printf("No contacts.\n");
    return 0;
}

static int run_add(char **argv) {
    char error[128];
    int idx;
    if (load_store_for_cli() < 0) return 1;
    idx = upsert_contact(-1, argv[2], argv[3], argv[4], argv[5], error,
                         sizeof(error));
    if (idx < 0) {
        fprintf(stderr, "contacts: %s\n", error);
        return 1;
    }
    if (save_contacts(store_path) < 0) {
        fprintf(stderr, "contacts: cannot save %s: %s\n", store_path,
                strerror(errno));
        return 1;
    }
    printf("Added %s.\n", contacts[idx].name);
    return 0;
}

static int run_selftest(const char *path_arg) {
    char path[PATH_MAX_LEN];
    char error[128];
    int skipped = 0;
    if (path_arg) {
        copy_str(path, sizeof(path), path_arg);
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) home = "/";
        if (strcmp(home, "/") == 0)
            snprintf(path, sizeof(path), "/.contacts.selftest");
        else
            snprintf(path, sizeof(path), "%s/.contacts.selftest", home);
    }
    contact_count = 0;
    if (upsert_contact(-1, "Ana Example", "ana@example.com", "555-0100",
                       "Friend", error, sizeof(error)) < 0 ||
        upsert_contact(-1, "Bruno Test", "bruno@example.com", "",
                       "Tab\tnote", error, sizeof(error)) < 0) {
        fprintf(stderr, "contacts: selftest cannot add: %s\n", error);
        return 1;
    }
    if (upsert_contact(-1, "Bad Email", "not-an-email", "", "", error,
                       sizeof(error)) >= 0) {
        fprintf(stderr, "contacts: selftest accepted a bad email\n");
        return 1;
    }
    if (!matches(&contacts[0], "ANA@") || matches(&contacts[0], "bruno")) {
        fprintf(stderr, "contacts: selftest search failed\n");
        return 1;
    }
    if (save_contacts(path) < 0) {
        fprintf(stderr, "contacts: selftest cannot write %s: %s\n", path,
                strerror(errno));
        return 1;
    }
    contact_count = 0;
    if (load_contacts(path, &skipped) < 0 || contact_count != 2 ||
        skipped != 0 || strcmp(contacts[1].notes, "Tab\tnote") != 0) {
        fprintf(stderr, "contacts: selftest round trip mismatch\n");
        unlink(path);
        return 1;
    }
    unlink(path);
    printf("contacts selftest: PASS (validation, search, escapes, "
           "save/load)\n");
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
            fprintf(stderr, "usage: contacts --selftest [FILE]\n");
            return 1;
        }
        return run_selftest(argc > 2 ? argv[2] : NULL);
    }
    if (argc > 1 && strcmp(argv[1], "--list") == 0) {
        if (argc > 3) {
            fprintf(stderr, "usage: contacts --list [QUERY]\n");
            return 1;
        }
        return run_list(argc > 2 ? argv[2] : NULL);
    }
    if (argc > 1 && strcmp(argv[1], "--add") == 0) {
        if (argc != 6) {
            fprintf(stderr,
                    "usage: contacts --add NAME EMAIL PHONE NOTES\n");
            return 1;
        }
        return run_add(argv);
    }
    if (argc > 1) {
        fprintf(stderr, "usage: contacts  (see --help)\n");
        return 1;
    }
    default_store_path(store_path, sizeof(store_path));
    {
        int skipped = 0;
        if (load_contacts(store_path, &skipped) < 0) {
            if (errno == ENOENT) {
                contact_count = 0;
                set_status("No contacts yet. Fill the fields and press "
                           "Save.", 0);
            } else {
                char line[224];
                snprintf(line, sizeof(line), "Cannot read %.70s: %s",
                         store_path, strerror(errno));
                set_status(line, 1);
            }
        } else if (skipped > 0) {
            char line[224];
            snprintf(line, sizeof(line),
                     "Loaded %d contacts; skipped %d invalid line%s.",
                     contact_count, skipped, skipped == 1 ? "" : "s");
            set_status(line, 1);
        }
    }
    gui = gui_connect("contacts");
    if (!gui) {
        fprintf(stderr, "contacts: start the window manager first (ui)\n");
        return 1;
    }
    win = gui_create_window(gui, "Contacts", WIN_W, WIN_H, "contacts");
    if (win < 0) {
        fprintf(stderr, "contacts: cannot create window: %s\n",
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
            if (event.widget == W_NEW) do_new();
            else if (event.widget == W_SAVE) do_save();
            else if (event.widget == W_DELETE) do_delete();
            recreate_button(event.widget);
            draw_all();
        } else if (event.type == GUI_EV_TEXT) {
            if (event.widget == W_SEARCH) {
                copy_str(search_text, sizeof(search_text), event.text);
                list_top = 0;
                draw_all();
            } else if (event.widget == W_NAME) {
                copy_str(name_text, sizeof(name_text), event.text);
            } else if (event.widget == W_EMAIL) {
                copy_str(email_text, sizeof(email_text), event.text);
            } else if (event.widget == W_PHONE) {
                copy_str(phone_text, sizeof(phone_text), event.text);
            } else if (event.widget == W_NOTES) {
                copy_str(notes_text, sizeof(notes_text), event.text);
            }
        } else if (event.type == GUI_EV_TEXT_ENTER) {
            if (event.widget == W_SEARCH) {
                copy_str(search_text, sizeof(search_text), event.text);
                list_top = 0;
                drop_focus();
                draw_all();
            } else {
                if (event.widget == W_NAME)
                    copy_str(name_text, sizeof(name_text), event.text);
                else if (event.widget == W_EMAIL)
                    copy_str(email_text, sizeof(email_text), event.text);
                else if (event.widget == W_PHONE)
                    copy_str(phone_text, sizeof(phone_text), event.text);
                else if (event.widget == W_NOTES)
                    copy_str(notes_text, sizeof(notes_text), event.text);
                do_save();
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
