#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <gui.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define WIN_W 880
#define WIN_H 600
#define PATH_LEN 512
#define MAX_ACCOUNTS 16
#define MAX_MESSAGES 512
#define MODE_READ 0
#define MODE_COMPOSE 1
#define MODE_SETTINGS 2

struct account {
    char name[64];
    char email[160];
    char from_name[120];
    char pop3_host[160];
    int pop3_port;
    char pop3_user[160];
    char pop3_password[160];
    char smtp_host[160];
    int smtp_port;
    char smtp_user[160];
    char smtp_password[160];
};

struct message_info {
    char path[PATH_LEN];
    char from[180];
    char subject[220];
    char date[90];
};

static struct account accounts[MAX_ACCOUNTS];
static int account_count;
static int current_account;
static char config_override[PATH_LEN];
static struct message_info messages[MAX_MESSAGES];
static int message_count;
static int selected_message = -1;
static char status_text[300] = "Ready";
static int status_is_error;

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static int mode = MODE_READ;
static int list_scroll;
static int read_scroll;
static char (*wrapped_lines)[160];
static int wrapped_count;
static int wrapped_cap;
static char compose_to[128];
static char compose_subject[128];
static char *compose_body;
static size_t compose_len;
static size_t compose_cap;
static char settings_values[10][128];

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);
static const gui_color_t COL_SEL = GUI_RGB(219, 231, 253);
static const gui_color_t COL_ERROR = GUI_RGB(190, 40, 40);

static const char *settings_keys[10] = {
    "account", "email", "pop3_host", "pop3_port", "pop3_user",
    "pop3_password", "smtp_host", "smtp_port", "smtp_user", "smtp_password"};
static const char *settings_labels[10] = {
    "Account name", "Email address", "POP3 host", "POP3 port", "POP3 user",
    "POP3 password", "SMTP host", "SMTP port", "SMTP user", "SMTP password"};

static void copy_str(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (cap == 0) return;
    while (src && src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static void set_status(const char *text, int is_error) {
    copy_str(status_text, sizeof(status_text), text);
    status_is_error = is_error;
}

static void trim(char *text) {
    size_t len = strlen(text);
    size_t start = 0;
    while (text[start] == ' ' || text[start] == '\t') start++;
    if (start > 0) memmove(text, text + start, len - start + 1);
    len = strlen(text);
    while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t' ||
                       text[len - 1] == '\r' || text[len - 1] == '\n'))
        text[--len] = 0;
}

static void store_root(char *out, size_t cap) {
    const char *home;
    if (config_override[0]) {
        const char *slash = strrchr(config_override, '/');
        if (slash && slash != config_override) {
            size_t len = (size_t)(slash - config_override);
            if (len >= cap) len = cap - 1;
            memcpy(out, config_override, len);
            out[len] = 0;
            return;
        }
        if (slash == config_override) {
            copy_str(out, cap, "/");
            return;
        }
        copy_str(out, cap, ".");
        return;
    }
    home = getenv("HOME");
    if (home && home[0])
        snprintf(out, cap, "%s/.mail", home);
    else
        copy_str(out, cap, "/.mail");
}

static void config_path(char *out, size_t cap) {
    if (config_override[0]) {
        copy_str(out, cap, config_override);
        return;
    }
    {
        char root[PATH_LEN];
        store_root(root, sizeof(root));
        snprintf(out, cap, "%s/config", root);
    }
}

static int make_dir(const char *path, int mode_bits) {
    if (mkdir(path, (mode_t)mode_bits) == 0) return 0;
    if (errno == EEXIST) return 0;
    return -1;
}

static int ensure_store_dirs(struct account *account, char *inbox,
                             size_t inbox_cap, char *sent, size_t sent_cap) {
    char root[PATH_LEN];
    char account_dir[PATH_LEN];
    char safe[64];
    size_t i;
    store_root(root, sizeof(root));
    if (make_dir(root, 0700) < 0) return -1;
    chmod(root, 0700);
    copy_str(safe, sizeof(safe), account->name[0] ? account->name : "default");
    for (i = 0; safe[i]; i++) {
        if (!isalnum((unsigned char)safe[i]) && safe[i] != '-' &&
            safe[i] != '_' && safe[i] != '.')
            safe[i] = '_';
    }
    snprintf(account_dir, sizeof(account_dir), "%s/%s", root, safe);
    if (make_dir(account_dir, 0700) < 0) return -1;
    if (inbox) {
        snprintf(inbox, inbox_cap, "%s/inbox", account_dir);
        if (make_dir(inbox, 0700) < 0) return -1;
    }
    if (sent) {
        snprintf(sent, sent_cap, "%s/sent", account_dir);
        if (make_dir(sent, 0700) < 0) return -1;
    }
    return 0;
}

static struct account *find_account(const char *name) {
    int i;
    for (i = 0; i < account_count; i++) {
        if (strcmp(accounts[i].name, name) == 0) return &accounts[i];
    }
    return NULL;
}

static struct account *new_account(const char *name) {
    struct account *account;
    if (account_count >= MAX_ACCOUNTS) return NULL;
    account = &accounts[account_count++];
    memset(account, 0, sizeof(*account));
    copy_str(account->name, sizeof(account->name),
             name && name[0] ? name : "default");
    account->pop3_port = 110;
    account->smtp_port = 25;
    return account;
}

static struct account *active_account(void) {
    if (account_count == 0) return NULL;
    if (current_account < 0 || current_account >= account_count)
        current_account = 0;
    return &accounts[current_account];
}

static int set_account_field(struct account *account, const char *key,
                             const char *value) {
    if (strcmp(key, "email") == 0)
        copy_str(account->email, sizeof(account->email), value);
    else if (strcmp(key, "from_name") == 0)
        copy_str(account->from_name, sizeof(account->from_name), value);
    else if (strcmp(key, "pop3_host") == 0)
        copy_str(account->pop3_host, sizeof(account->pop3_host), value);
    else if (strcmp(key, "pop3_port") == 0)
        account->pop3_port = atoi(value);
    else if (strcmp(key, "pop3_user") == 0)
        copy_str(account->pop3_user, sizeof(account->pop3_user), value);
    else if (strcmp(key, "pop3_password") == 0)
        copy_str(account->pop3_password, sizeof(account->pop3_password),
                 value);
    else if (strcmp(key, "smtp_host") == 0)
        copy_str(account->smtp_host, sizeof(account->smtp_host), value);
    else if (strcmp(key, "smtp_port") == 0)
        account->smtp_port = atoi(value);
    else if (strcmp(key, "smtp_user") == 0)
        copy_str(account->smtp_user, sizeof(account->smtp_user), value);
    else if (strcmp(key, "smtp_password") == 0)
        copy_str(account->smtp_password, sizeof(account->smtp_password),
                 value);
    else
        return -1;
    if (account->pop3_port < 1 || account->pop3_port > 65535)
        account->pop3_port = 110;
    if (account->smtp_port < 1 || account->smtp_port > 65535)
        account->smtp_port = 25;
    return 0;
}

static void load_config(void) {
    char path[PATH_LEN];
    FILE *file;
    char line[640];
    struct account *account = NULL;
    account_count = 0;
    current_account = 0;
    config_path(path, sizeof(path));
    file = fopen(path, "r");
    if (!file) return;
    while (fgets(line, sizeof(line), file)) {
        char *equals;
        char *key;
        char *value;
        trim(line);
        if (!line[0] || line[0] == '#') continue;
        if (line[0] == '[') {
            char *close = strchr(line, ']');
            char *name = line + 1;
            if (close) *close = 0;
            if (strncmp(name, "account:", 8) == 0) name += 8;
            trim(name);
            account = find_account(name);
            if (!account) account = new_account(name);
            continue;
        }
        equals = strchr(line, '=');
        if (!equals) continue;
        *equals = 0;
        key = line;
        value = equals + 1;
        trim(key);
        trim(value);
        if (!account) account = new_account("default");
        if (account) set_account_field(account, key, value);
    }
    fclose(file);
}

static int save_config(void) {
    char path[PATH_LEN];
    char temp[PATH_LEN + 16];
    char root[PATH_LEN];
    int fd;
    FILE *file;
    int i;
    store_root(root, sizeof(root));
    if (make_dir(root, 0700) < 0) return -1;
    chmod(root, 0700);
    config_path(path, sizeof(path));
    snprintf(temp, sizeof(temp), "%s.tmp", path);
    fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    fchmod(fd, 0600);
    file = fdopen(fd, "w");
    if (!file) {
        close(fd);
        return -1;
    }
    fprintf(file, "# JapOS Mail accounts. Passwords are stored in this file\n");
    fprintf(file, "# without encryption; it is kept with mode 0600 in a\n");
    fprintf(file, "# mode 0700 directory. Plain POP3/SMTP only, no TLS.\n");
    for (i = 0; i < account_count; i++) {
        struct account *account = &accounts[i];
        fprintf(file, "[account:%s]\n", account->name);
        fprintf(file, "email=%s\n", account->email);
        fprintf(file, "from_name=%s\n", account->from_name);
        fprintf(file, "pop3_host=%s\n", account->pop3_host);
        fprintf(file, "pop3_port=%d\n", account->pop3_port);
        fprintf(file, "pop3_user=%s\n", account->pop3_user);
        fprintf(file, "pop3_password=%s\n", account->pop3_password);
        fprintf(file, "smtp_host=%s\n", account->smtp_host);
        fprintf(file, "smtp_port=%d\n", account->smtp_port);
        fprintf(file, "smtp_user=%s\n", account->smtp_user);
        fprintf(file, "smtp_password=%s\n", account->smtp_password);
    }
    if (fclose(file) != 0) return -1;
    chmod(temp, 0600);
    if (rename(temp, path) < 0) return -1;
    chmod(path, 0600);
    return 0;
}

static const char base64_table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static char *base64_encode(const unsigned char *data, size_t len) {
    char *out = malloc(((len + 2) / 3) * 4 + 1);
    size_t i;
    size_t at = 0;
    if (!out) return NULL;
    for (i = 0; i < len; i += 3) {
        int remain = (int)(len - i);
        uint32_t value = (uint32_t)data[i] << 16;
        if (remain > 1) value |= (uint32_t)data[i + 1] << 8;
        if (remain > 2) value |= data[i + 2];
        out[at++] = base64_table[(value >> 18) & 63];
        out[at++] = base64_table[(value >> 12) & 63];
        out[at++] = remain > 1 ? base64_table[(value >> 6) & 63] : '=';
        out[at++] = remain > 2 ? base64_table[value & 63] : '=';
    }
    out[at] = 0;
    return out;
}

static int base64_value(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static unsigned char *base64_decode(const char *text, size_t len,
                                    size_t *out_len) {
    unsigned char *out = malloc(len + 1);
    size_t at = 0;
    int values[4];
    int count = 0;
    size_t i;
    *out_len = 0;
    if (!out) return NULL;
    for (i = 0; i < len; i++) {
        int value;
        if (text[i] == '=') break;
        value = base64_value((unsigned char)text[i]);
        if (value < 0) continue;
        values[count++] = value;
        if (count == 4) {
            out[at++] = (unsigned char)((values[0] << 2) | (values[1] >> 4));
            out[at++] =
                (unsigned char)(((values[1] & 15) << 4) | (values[2] >> 2));
            out[at++] = (unsigned char)(((values[2] & 3) << 6) | values[3]);
            count = 0;
        }
    }
    if (count >= 2)
        out[at++] = (unsigned char)((values[0] << 2) | (values[1] >> 4));
    if (count >= 3)
        out[at++] = (unsigned char)(((values[1] & 15) << 4) | (values[2] >> 2));
    out[at] = 0;
    *out_len = at;
    return out;
}

static unsigned char *quoted_printable_decode(const char *text, size_t len,
                                              int header_mode,
                                              size_t *out_len) {
    unsigned char *out = malloc(len + 1);
    size_t at = 0;
    size_t i;
    *out_len = 0;
    if (!out) return NULL;
    for (i = 0; i < len; i++) {
        if (header_mode && text[i] == '_') {
            out[at++] = ' ';
        } else if (text[i] == '=' && i + 2 < len &&
                   isxdigit((unsigned char)text[i + 1]) &&
                   isxdigit((unsigned char)text[i + 2])) {
            char hex[3] = {text[i + 1], text[i + 2], 0};
            out[at++] = (unsigned char)strtol(hex, NULL, 16);
            i += 2;
        } else if (text[i] == '=' && i + 1 < len &&
                   (text[i + 1] == '\n' || text[i + 1] == '\r')) {
            i++;
            if (text[i] == '\r' && i + 1 < len && text[i + 1] == '\n') i++;
        } else {
            out[at++] = (unsigned char)text[i];
        }
    }
    out[at] = 0;
    *out_len = at;
    return out;
}

static void append_utf8_latin1(char *out, size_t cap, size_t *len,
                               unsigned char byte) {
    if (byte < 0x80) {
        if (*len + 2 <= cap) {
            out[(*len)++] = (char)byte;
            out[*len] = 0;
        }
    } else if (*len + 3 <= cap) {
        out[(*len)++] = (char)(0xc0 | (byte >> 6));
        out[(*len)++] = (char)(0x80 | (byte & 0x3f));
        out[*len] = 0;
    }
}

static void decode_header_value(const char *input, char *out, size_t cap) {
    size_t at = 0;
    const char *p = input;
    if (cap == 0) return;
    out[0] = 0;
    while (*p) {
        if (p[0] == '=' && p[1] == '?') {
            const char *charset_end = strchr(p + 2, '?');
            const char *encoding_end;
            const char *word_end;
            if (charset_end && charset_end[1] && charset_end[2] == '?') {
                encoding_end = charset_end + 2;
                word_end = strstr(encoding_end + 1, "?=");
                if (word_end) {
                    char charset[32];
                    size_t charset_len = (size_t)(charset_end - (p + 2));
                    unsigned char *decoded = NULL;
                    size_t decoded_len = 0;
                    size_t i;
                    if (charset_len >= sizeof(charset))
                        charset_len = sizeof(charset) - 1;
                    memcpy(charset, p + 2, charset_len);
                    charset[charset_len] = 0;
                    if (charset_end[1] == 'B' || charset_end[1] == 'b')
                        decoded = base64_decode(
                            encoding_end + 1,
                            (size_t)(word_end - (encoding_end + 1)),
                            &decoded_len);
                    else if (charset_end[1] == 'Q' || charset_end[1] == 'q')
                        decoded = quoted_printable_decode(
                            encoding_end + 1,
                            (size_t)(word_end - (encoding_end + 1)), 1,
                            &decoded_len);
                    if (decoded) {
                        int latin = strcasestr(charset, "8859") != NULL ||
                                    strcasestr(charset, "1252") != NULL ||
                                    strcasestr(charset, "latin") != NULL;
                        for (i = 0; i < decoded_len; i++) {
                            if (latin) {
                                append_utf8_latin1(out, cap, &at, decoded[i]);
                            } else if (at + 2 <= cap) {
                                out[at++] = (char)decoded[i];
                                out[at] = 0;
                            }
                        }
                        free(decoded);
                        p = word_end + 2;
                        while (*p == ' ' || *p == '\t') {
                            if (p[1] == '=' && p[2] == '?') p++;
                            else break;
                        }
                        continue;
                    }
                }
            }
        }
        if (at + 2 <= cap) {
            out[at++] = *p;
            out[at] = 0;
        }
        p++;
    }
    trim(out);
}

static char *read_whole_file(const char *path, size_t *out_len) {
    FILE *file = fopen(path, "rb");
    struct stat st;
    char *data;
    *out_len = 0;
    if (!file) return NULL;
    if (fstat(fileno(file), &st) < 0 || st.st_size < 0 ||
        st.st_size > 8 * 1024 * 1024) {
        fclose(file);
        return NULL;
    }
    data = malloc((size_t)st.st_size + 1);
    if (!data) {
        fclose(file);
        return NULL;
    }
    if (st.st_size > 0 &&
        fread(data, 1, (size_t)st.st_size, file) != (size_t)st.st_size) {
        free(data);
        fclose(file);
        return NULL;
    }
    fclose(file);
    data[st.st_size] = 0;
    *out_len = (size_t)st.st_size;
    return data;
}

static int header_value(const char *data, const char *name, char *out,
                        size_t cap) {
    size_t name_len = strlen(name);
    const char *p = data;
    copy_str(out, cap, "");
    while (*p) {
        const char *line_end = strchr(p, '\n');
        size_t line_len = line_end ? (size_t)(line_end - p) : strlen(p);
        if (line_len == 0 || (line_len == 1 && p[0] == '\r')) break;
        if (line_len > name_len && p[name_len] == ':' &&
            strncasecmp(p, name, name_len) == 0) {
            char raw[1024];
            size_t at = 0;
            const char *value = p + name_len + 1;
            size_t value_len = line_len - name_len - 1;
            if (value_len >= sizeof(raw)) value_len = sizeof(raw) - 1;
            memcpy(raw, value, value_len);
            raw[value_len] = 0;
            at = strlen(raw);
            p = line_end ? line_end + 1 : p + line_len;
            while (*p == ' ' || *p == '\t') {
                const char *next_end = strchr(p, '\n');
                size_t next_len =
                    next_end ? (size_t)(next_end - p) : strlen(p);
                if (at + 2 < sizeof(raw)) raw[at++] = ' ';
                if (at + next_len >= sizeof(raw))
                    next_len = sizeof(raw) - at - 1;
                memcpy(raw + at, p, next_len);
                at += next_len;
                raw[at] = 0;
                if (!next_end) break;
                p = next_end + 1;
            }
            decode_header_value(raw, out, cap);
            return 0;
        }
        if (!line_end) break;
        p = line_end + 1;
    }
    return -1;
}

static const char *body_start(const char *data) {
    const char *at = strstr(data, "\r\n\r\n");
    if (at) return at + 4;
    at = strstr(data, "\n\n");
    if (at) return at + 2;
    at = strstr(data, "\r\n\n");
    if (at) return at + 3;
    return data + strlen(data);
}

static char *convert_charset(const unsigned char *data, size_t len,
                             const char *content_type) {
    int latin = content_type &&
                (strcasestr(content_type, "8859") ||
                 strcasestr(content_type, "1252") ||
                 strcasestr(content_type, "latin"));
    char *out = malloc(len * 2 + 1);
    size_t at = 0;
    size_t i;
    if (!out) return NULL;
    out[0] = 0;
    for (i = 0; i < len; i++) {
        if (latin)
            append_utf8_latin1(out, len * 2 + 1, &at, data[i]);
        else {
            out[at++] = (char)data[i];
            out[at] = 0;
        }
    }
    return out;
}

static char *decode_part(const char *headers, const char *body, size_t len) {
    char encoding[120];
    char content_type[300];
    unsigned char *decoded = NULL;
    size_t decoded_len = 0;
    char *result;
    header_value(headers, "Content-Transfer-Encoding", encoding,
                 sizeof(encoding));
    header_value(headers, "Content-Type", content_type, sizeof(content_type));
    if (strcasecmp(encoding, "base64") == 0) {
        decoded = base64_decode(body, len, &decoded_len);
    } else if (strcasecmp(encoding, "quoted-printable") == 0) {
        decoded = quoted_printable_decode(body, len, 0, &decoded_len);
    } else {
        decoded = malloc(len + 1);
        if (decoded) {
            memcpy(decoded, body, len);
            decoded[len] = 0;
            decoded_len = len;
        }
    }
    if (!decoded) return strdup("");
    result = convert_charset(decoded, decoded_len, content_type);
    free(decoded);
    if (!result) return strdup("");
    if (strcasestr(content_type, "text/html")) {
        char *plain = malloc(strlen(result) + 1);
        size_t at = 0;
        size_t i;
        int in_tag = 0;
        if (!plain) return result;
        for (i = 0; result[i]; i++) {
            if (result[i] == '<') in_tag = 1;
            else if (result[i] == '>') {
                in_tag = 0;
                plain[at++] = '\n';
            } else if (!in_tag) {
                plain[at++] = result[i];
            }
        }
        plain[at] = 0;
        free(result);
        return plain;
    }
    return result;
}

static char *message_body_text(const char *data) {
    char content_type[400];
    const char *body = body_start(data);
    const char *boundary_at;
    header_value(data, "Content-Type", content_type, sizeof(content_type));
    if (!strcasestr(content_type, "multipart/"))
        return decode_part(data, body, strlen(body));
    boundary_at = strcasestr(content_type, "boundary=");
    if (!boundary_at) return decode_part(data, body, strlen(body));
    {
        char boundary[160];
        char marker[180];
        const char *value = boundary_at + 9;
        size_t i = 0;
        const char *part;
        char *fallback = NULL;
        if (*value == '"') value++;
        while (value[i] && value[i] != '"' && value[i] != ';' &&
               value[i] != ' ' && i + 1 < sizeof(boundary)) {
            boundary[i] = value[i];
            i++;
        }
        boundary[i] = 0;
        snprintf(marker, sizeof(marker), "--%s", boundary);
        part = strstr(body, marker);
        while (part) {
            const char *part_headers = strchr(part, '\n');
            const char *next;
            const char *part_body;
            char part_type[300];
            if (!part_headers) break;
            part_headers++;
            if (strncmp(part_headers, "--", 2) == 0) break;
            next = strstr(part_headers, marker);
            part_body = body_start(part_headers);
            header_value(part_headers, "Content-Type", part_type,
                         sizeof(part_type));
            if (strcasestr(part_type, "text/plain") || !part_type[0]) {
                size_t len = next ? (size_t)(next - part_body)
                                  : strlen(part_body);
                char *text = decode_part(part_headers, part_body, len);
                free(fallback);
                return text;
            }
            if (!fallback && strcasestr(part_type, "text/html")) {
                size_t len = next ? (size_t)(next - part_body)
                                  : strlen(part_body);
                fallback = decode_part(part_headers, part_body, len);
            }
            part = next;
        }
        if (fallback) return fallback;
        return strdup("[multipart message with no text part]\n");
    }
}

static int compare_messages(const void *a, const void *b) {
    const struct message_info *ma = a;
    const struct message_info *mb = b;
    return strcmp(mb->path, ma->path);
}

static void refresh_messages(void) {
    struct account *account = active_account();
    char inbox[PATH_LEN];
    DIR *dir;
    struct dirent *entry;
    int i;
    message_count = 0;
    selected_message = -1;
    if (!account) return;
    if (ensure_store_dirs(account, inbox, sizeof(inbox), NULL, 0) < 0) return;
    dir = opendir(inbox);
    if (!dir) return;
    while ((entry = readdir(dir)) != NULL && message_count < MAX_MESSAGES) {
        size_t len = strlen(entry->d_name);
        struct message_info *info;
        size_t data_len = 0;
        char *data;
        if (len < 4 || strcasecmp(entry->d_name + len - 4, ".eml") != 0)
            continue;
        info = &messages[message_count];
        memset(info, 0, sizeof(*info));
        snprintf(info->path, sizeof(info->path), "%s/%s", inbox,
                 entry->d_name);
        data = read_whole_file(info->path, &data_len);
        if (data) {
            header_value(data, "From", info->from, sizeof(info->from));
            header_value(data, "Subject", info->subject,
                         sizeof(info->subject));
            header_value(data, "Date", info->date, sizeof(info->date));
            free(data);
        }
        if (!info->from[0]) copy_str(info->from, sizeof(info->from), "(unknown)");
        if (!info->subject[0])
            copy_str(info->subject, sizeof(info->subject), "(no subject)");
        message_count++;
    }
    closedir(dir);
    qsort(messages, (size_t)message_count, sizeof(messages[0]),
          compare_messages);
    if (message_count > 0) selected_message = 0;
    for (i = 0; i < message_count; i++) {
        if (!messages[i].date[0])
            copy_str(messages[i].date, sizeof(messages[i].date), "");
    }
}

struct connection {
    int fd;
    char buffer[8192];
    size_t start;
    size_t len;
};

static int connection_connect(struct connection *conn, const char *host,
                              int port, char *error, size_t error_cap) {
    struct hostent *entry;
    struct sockaddr_in address;
    memset(conn, 0, sizeof(*conn));
    conn->fd = -1;
    entry = gethostbyname(host);
    if (!entry || !entry->h_addr) {
        snprintf(error, error_cap, "cannot resolve %s", host);
        return -1;
    }
    conn->fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (conn->fd < 0) {
        snprintf(error, error_cap, "socket: %s", strerror(errno));
        return -1;
    }
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)port);
    memcpy(&address.sin_addr, entry->h_addr, sizeof(address.sin_addr));
    if (connect(conn->fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
        snprintf(error, error_cap, "connect %s:%d: %s", host, port,
                 strerror(errno));
        close(conn->fd);
        conn->fd = -1;
        return -1;
    }
    return 0;
}

static void connection_close(struct connection *conn) {
    if (conn->fd >= 0) close(conn->fd);
    conn->fd = -1;
}

static int connection_write(struct connection *conn, const char *data,
                            size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t sent = send(conn->fd, data + done, len - done, MSG_NOSIGNAL);
        if (sent <= 0) return -1;
        done += (size_t)sent;
    }
    return 0;
}

static int connection_write_line(struct connection *conn, const char *line) {
    if (connection_write(conn, line, strlen(line)) < 0) return -1;
    return connection_write(conn, "\r\n", 2);
}

static int connection_read_line(struct connection *conn, char *out,
                                size_t cap) {
    size_t at = 0;
    if (cap == 0) return -1;
    out[0] = 0;
    for (;;) {
        size_t i;
        for (i = conn->start; i < conn->len; i++) {
            if (conn->buffer[i] == '\n') {
                size_t line_len = i - conn->start;
                if (line_len >= cap) line_len = cap - 1;
                memcpy(out, conn->buffer + conn->start, line_len);
                out[line_len] = 0;
                while (line_len > 0 &&
                       (out[line_len - 1] == '\r' ||
                        out[line_len - 1] == '\n'))
                    out[--line_len] = 0;
                conn->start = i + 1;
                if (conn->start >= conn->len) {
                    conn->start = 0;
                    conn->len = 0;
                }
                return 0;
            }
        }
        if (conn->start > 0) {
            memmove(conn->buffer, conn->buffer + conn->start,
                    conn->len - conn->start);
            conn->len -= conn->start;
            conn->start = 0;
        }
        if (conn->len >= sizeof(conn->buffer)) {
            memcpy(out, conn->buffer, cap - 1);
            out[cap - 1] = 0;
            conn->len = 0;
            return 0;
        }
        {
            struct pollfd pfd;
            int ready;
            ssize_t got;
            pfd.fd = conn->fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            ready = poll(&pfd, 1, 15000);
            if (ready == 0) {
                errno = ETIMEDOUT;
                return -1;
            }
            if (ready < 0) {
                if (errno == EINTR) continue;
                return -1;
            }
            got = recv(conn->fd, conn->buffer + conn->len,
                       sizeof(conn->buffer) - conn->len, 0);
            if (got <= 0) return -1;
            conn->len += (size_t)got;
        }
        (void)at;
    }
}

static int smtp_read_reply(struct connection *conn, char *out, size_t cap) {
    char line[1024];
    int code = -1;
    copy_str(out, cap, "");
    for (;;) {
        if (connection_read_line(conn, line, sizeof(line)) < 0) return -1;
        copy_str(out, cap, line);
        if (isdigit((unsigned char)line[0]) &&
            isdigit((unsigned char)line[1]) &&
            isdigit((unsigned char)line[2])) {
            code = atoi(line);
            if (line[3] != '-') return code;
        } else {
            return -1;
        }
    }
}

static int pop3_expect_ok(struct connection *conn, char *out, size_t cap) {
    if (connection_read_line(conn, out, cap) < 0) return -1;
    return strncmp(out, "+OK", 3) == 0 ? 0 : -1;
}

static int write_file_mode(const char *path, const char *data, size_t len,
                           int mode_bits) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, (mode_t)mode_bits);
    size_t done = 0;
    if (fd < 0) return -1;
    fchmod(fd, (mode_t)mode_bits);
    while (done < len) {
        ssize_t written = write(fd, data + done, len - done);
        if (written <= 0) {
            close(fd);
            return -1;
        }
        done += (size_t)written;
    }
    return close(fd);
}

static int uidl_seen(const char *uidls_path, const char *uidl) {
    FILE *file = fopen(uidls_path, "r");
    char line[512];
    int found = 0;
    if (!file) return 0;
    while (fgets(line, sizeof(line), file)) {
        trim(line);
        if (strcmp(line, uidl) == 0) {
            found = 1;
            break;
        }
    }
    fclose(file);
    return found;
}

static void sanitize_filename(char *text) {
    size_t i;
    for (i = 0; text[i]; i++) {
        if (!isalnum((unsigned char)text[i]) && text[i] != '-' &&
            text[i] != '_' && text[i] != '.')
            text[i] = '_';
    }
    if (strlen(text) > 120) text[120] = 0;
}

static int fetch_mail(struct account *account, int *fetched, int *total,
                      char *error, size_t error_cap) {
    struct connection conn;
    char line[2048];
    char inbox[PATH_LEN];
    char uidls_path[PATH_LEN];
    char user_line[400];
    int count = 0;
    int new_count = 0;
    struct {
        int number;
        char uidl[256];
    } entries[512];
    int entry_count = 0;
    *fetched = 0;
    *total = 0;
    if (!account->pop3_host[0] || !account->pop3_user[0]) {
        copy_str(error, error_cap,
                 "POP3 host and user are not configured");
        return -1;
    }
    if (ensure_store_dirs(account, inbox, sizeof(inbox), NULL, 0) < 0) {
        snprintf(error, error_cap, "cannot create mail folders: %s",
                 strerror(errno));
        return -1;
    }
    snprintf(uidls_path, sizeof(uidls_path), "%s/../uidls.txt", inbox);
    if (connection_connect(&conn, account->pop3_host, account->pop3_port,
                           error, error_cap) < 0)
        return -1;
    if (pop3_expect_ok(&conn, line, sizeof(line)) < 0) {
        snprintf(error, error_cap, "POP3 greeting failed: %s", line);
        goto fail;
    }
    snprintf(user_line, sizeof(user_line), "USER %s", account->pop3_user);
    connection_write_line(&conn, user_line);
    if (pop3_expect_ok(&conn, line, sizeof(line)) < 0) {
        snprintf(error, error_cap, "POP3 USER rejected: %s", line);
        goto fail;
    }
    snprintf(user_line, sizeof(user_line), "PASS %s",
             account->pop3_password);
    connection_write_line(&conn, user_line);
    if (pop3_expect_ok(&conn, line, sizeof(line)) < 0) {
        snprintf(error, error_cap, "POP3 login rejected: %s", line);
        goto fail;
    }
    connection_write_line(&conn, "STAT");
    if (pop3_expect_ok(&conn, line, sizeof(line)) < 0) {
        snprintf(error, error_cap, "POP3 STAT failed: %s", line);
        goto fail;
    }
    sscanf(line + 3, "%d", &count);
    *total = count;
    connection_write_line(&conn, "UIDL");
    if (pop3_expect_ok(&conn, line, sizeof(line)) < 0) {
        snprintf(error, error_cap,
                 "POP3 server does not support UIDL, refusing to download "
                 "duplicates: %s",
                 line);
        goto fail;
    }
    for (;;) {
        int number;
        char uidl[256];
        if (connection_read_line(&conn, line, sizeof(line)) < 0) {
            copy_str(error, error_cap, "POP3 UIDL list was cut off");
            goto fail;
        }
        if (strcmp(line, ".") == 0) break;
        if (sscanf(line, "%d %255s", &number, uidl) == 2 &&
            entry_count < 512) {
            entries[entry_count].number = number;
            copy_str(entries[entry_count].uidl,
                     sizeof(entries[entry_count].uidl), uidl);
            entry_count++;
        }
    }
    {
        int i;
        for (i = 0; i < entry_count; i++) {
            char command[64];
            char safe[256];
            char path[PATH_LEN];
            char *message = NULL;
            size_t message_len = 0;
            size_t message_cap = 0;
            if (uidl_seen(uidls_path, entries[i].uidl)) continue;
            snprintf(command, sizeof(command), "RETR %d", entries[i].number);
            connection_write_line(&conn, command);
            if (pop3_expect_ok(&conn, line, sizeof(line)) < 0) {
                snprintf(error, error_cap, "POP3 RETR %d failed: %s",
                         entries[i].number, line);
                goto fail;
            }
            for (;;) {
                const char *text;
                size_t text_len;
                if (connection_read_line(&conn, line, sizeof(line)) < 0) {
                    free(message);
                    copy_str(error, error_cap,
                             "POP3 message download was cut off");
                    goto fail;
                }
                if (strcmp(line, ".") == 0) break;
                text = line;
                if (text[0] == '.' && text[1] == '.') text++;
                text_len = strlen(text);
                if (message_len + text_len + 2 > message_cap) {
                    size_t cap = message_cap ? message_cap * 2 : 8192;
                    char *grown;
                    while (cap < message_len + text_len + 2) cap *= 2;
                    grown = realloc(message, cap);
                    if (!grown) {
                        free(message);
                        copy_str(error, error_cap, "out of memory");
                        goto fail;
                    }
                    message = grown;
                    message_cap = cap;
                }
                memcpy(message + message_len, text, text_len);
                message_len += text_len;
                message[message_len++] = '\n';
                message[message_len] = 0;
            }
            copy_str(safe, sizeof(safe), entries[i].uidl);
            sanitize_filename(safe);
            snprintf(path, sizeof(path), "%s/%ld-%03d-uidl-%s.eml", inbox,
                     (long)time(NULL), entries[i].number, safe);
            if (access(path, F_OK) != 0) {
                if (write_file_mode(path, message ? message : "",
                                    message_len, 0600) < 0) {
                    free(message);
                    snprintf(error, error_cap, "cannot save message: %s",
                             strerror(errno));
                    goto fail;
                }
                new_count++;
            }
            free(message);
            {
                int fd = open(uidls_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
                if (fd >= 0) {
                    char uidl_line[300];
                    int uidl_len = snprintf(uidl_line, sizeof(uidl_line),
                                            "%s\n", entries[i].uidl);
                    fchmod(fd, 0600);
                    if (uidl_len > 0 &&
                        write(fd, uidl_line, (size_t)uidl_len) < 0) {
                        close(fd);
                        copy_str(error, error_cap,
                                 "cannot record downloaded message id");
                        goto fail;
                    }
                    close(fd);
                }
            }
        }
    }
    connection_write_line(&conn, "QUIT");
    connection_read_line(&conn, line, sizeof(line));
    connection_close(&conn);
    *fetched = new_count;
    return 0;
fail:
    connection_write_line(&conn, "QUIT");
    connection_close(&conn);
    return -1;
}

static int valid_address(const char *address) {
    const char *at;
    size_t i;
    if (!address || !address[0]) return 0;
    for (i = 0; address[i]; i++) {
        if (isspace((unsigned char)address[i]) || address[i] == '<' ||
            address[i] == '>' || address[i] == '\r' || address[i] == '\n')
            return 0;
    }
    at = strchr(address, '@');
    return at && at != address && at[1] != 0;
}

static void date_header(char *out, size_t cap) {
    static const char *days[] = {"Sun", "Mon", "Tue", "Wed",
                                 "Thu", "Fri", "Sat"};
    static const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    time_t now = time(NULL);
    struct tm tm_value;
    gmtime_r(&now, &tm_value);
    snprintf(out, cap, "%s, %02d %s %04d %02d:%02d:%02d +0000",
             days[tm_value.tm_wday % 7], tm_value.tm_mday,
             months[tm_value.tm_mon % 12], tm_value.tm_year + 1900,
             tm_value.tm_hour, tm_value.tm_min, tm_value.tm_sec);
}

static int send_mail(struct account *account, const char *to,
                     const char *subject, const char *body, char *error,
                     size_t error_cap) {
    struct connection conn;
    char line[2048];
    char command[1024];
    char date[80];
    char *message = NULL;
    size_t message_cap = 0;
    size_t message_len = 0;
    char recipients[1024];
    char *save = NULL;
    char *recipient;
    int code;
    if (!account->smtp_host[0] || !valid_address(account->email)) {
        copy_str(error, error_cap,
                 "SMTP host and a valid account email are not configured");
        return -1;
    }
    if (strchr(subject, '\r') || strchr(subject, '\n') || strchr(to, '\r') ||
        strchr(to, '\n')) {
        copy_str(error, error_cap, "recipient and subject must be one line");
        return -1;
    }
    copy_str(recipients, sizeof(recipients), to);
    for (recipient = strtok_r(recipients, ",", &save); recipient;
         recipient = strtok_r(NULL, ",", &save)) {
        trim(recipient);
        if (!valid_address(recipient)) {
            snprintf(error, error_cap, "invalid recipient: %s", recipient);
            return -1;
        }
    }
    date_header(date, sizeof(date));
    {
        char header[2048];
        int header_len;
        if (account->from_name[0] && !strchr(account->from_name, '\n'))
            header_len = snprintf(
                header, sizeof(header),
                "From: %s <%s>\r\nTo: %s\r\nSubject: %s\r\nDate: %s\r\n"
                "Message-ID: <%ld.%d@japos.local>\r\n"
                "MIME-Version: 1.0\r\n"
                "Content-Type: text/plain; charset=utf-8\r\n"
                "Content-Transfer-Encoding: 8bit\r\n\r\n",
                account->from_name, account->email, to,
                subject[0] ? subject : "(no subject)", date,
                (long)time(NULL), (int)getpid());
        else
            header_len = snprintf(
                header, sizeof(header),
                "From: %s\r\nTo: %s\r\nSubject: %s\r\nDate: %s\r\n"
                "Message-ID: <%ld.%d@japos.local>\r\n"
                "MIME-Version: 1.0\r\n"
                "Content-Type: text/plain; charset=utf-8\r\n"
                "Content-Transfer-Encoding: 8bit\r\n\r\n",
                account->email, to, subject[0] ? subject : "(no subject)",
                date, (long)time(NULL), (int)getpid());
        message_cap = (size_t)header_len + strlen(body) + 1024;
        message = malloc(message_cap);
        if (!message) {
            copy_str(error, error_cap, "out of memory");
            return -1;
        }
        memcpy(message, header, (size_t)header_len);
        message_len = (size_t)header_len;
    }
    {
        const char *p = body;
        while (*p) {
            if (message_len + 4 > message_cap) {
                char *grown;
                message_cap *= 2;
                grown = realloc(message, message_cap);
                if (!grown) {
                    free(message);
                    copy_str(error, error_cap, "out of memory");
                    return -1;
                }
                message = grown;
            }
            if (*p == '\n' &&
                (message_len == 0 || message[message_len - 1] != '\r'))
                message[message_len++] = '\r';
            message[message_len++] = *p;
            p++;
        }
        if (message_len < 2 || message[message_len - 2] != '\r' ||
            message[message_len - 1] != '\n') {
            if (message_len + 4 > message_cap) {
                message_cap += 16;
                message = realloc(message, message_cap);
                if (!message) {
                    copy_str(error, error_cap, "out of memory");
                    return -1;
                }
            }
            message[message_len++] = '\r';
            message[message_len++] = '\n';
        }
        message[message_len] = 0;
    }
    if (connection_connect(&conn, account->smtp_host, account->smtp_port,
                           error, error_cap) < 0) {
        free(message);
        return -1;
    }
    code = smtp_read_reply(&conn, line, sizeof(line));
    if (code != 220) {
        snprintf(error, error_cap, "SMTP greeting failed: %s", line);
        goto fail;
    }
    connection_write_line(&conn, "EHLO japos.local");
    code = smtp_read_reply(&conn, line, sizeof(line));
    if (code != 250) {
        connection_write_line(&conn, "HELO japos.local");
        code = smtp_read_reply(&conn, line, sizeof(line));
        if (code != 250) {
            snprintf(error, error_cap, "SMTP EHLO rejected: %s", line);
            goto fail;
        }
    }
    if (account->smtp_user[0]) {
        char *encoded;
        connection_write_line(&conn, "AUTH LOGIN");
        code = smtp_read_reply(&conn, line, sizeof(line));
        if (code != 334) {
            snprintf(error, error_cap, "SMTP AUTH LOGIN rejected: %s", line);
            goto fail;
        }
        encoded = base64_encode((const unsigned char *)account->smtp_user,
                                strlen(account->smtp_user));
        connection_write_line(&conn, encoded ? encoded : "");
        free(encoded);
        code = smtp_read_reply(&conn, line, sizeof(line));
        if (code != 334) {
            snprintf(error, error_cap, "SMTP AUTH user rejected: %s", line);
            goto fail;
        }
        encoded = base64_encode((const unsigned char *)account->smtp_password,
                                strlen(account->smtp_password));
        connection_write_line(&conn, encoded ? encoded : "");
        free(encoded);
        code = smtp_read_reply(&conn, line, sizeof(line));
        if (code != 235) {
            snprintf(error, error_cap, "SMTP login rejected: %s", line);
            goto fail;
        }
    }
    snprintf(command, sizeof(command), "MAIL FROM:<%s>", account->email);
    connection_write_line(&conn, command);
    code = smtp_read_reply(&conn, line, sizeof(line));
    if (code != 250) {
        snprintf(error, error_cap, "SMTP MAIL FROM rejected: %s", line);
        goto fail;
    }
    copy_str(recipients, sizeof(recipients), to);
    save = NULL;
    for (recipient = strtok_r(recipients, ",", &save); recipient;
         recipient = strtok_r(NULL, ",", &save)) {
        trim(recipient);
        snprintf(command, sizeof(command), "RCPT TO:<%s>", recipient);
        connection_write_line(&conn, command);
        code = smtp_read_reply(&conn, line, sizeof(line));
        if (code != 250 && code != 251) {
            snprintf(error, error_cap, "SMTP recipient %s rejected: %s",
                     recipient, line);
            goto fail;
        }
    }
    connection_write_line(&conn, "DATA");
    code = smtp_read_reply(&conn, line, sizeof(line));
    if (code != 354) {
        snprintf(error, error_cap, "SMTP DATA rejected: %s", line);
        goto fail;
    }
    {
        size_t at = 0;
        int write_failed = 0;
        while (at < message_len && !write_failed) {
            size_t line_end = at;
            while (line_end < message_len && message[line_end] != '\n')
                line_end++;
            if (line_end < message_len) line_end++;
            if (message[at] == '.' &&
                connection_write(&conn, ".", 1) < 0)
                write_failed = 1;
            if (!write_failed &&
                connection_write(&conn, message + at, line_end - at) < 0)
                write_failed = 1;
            at = line_end;
        }
        if (write_failed || connection_write(&conn, ".\r\n", 3) < 0) {
            copy_str(error, error_cap, "SMTP connection lost while sending");
            goto fail;
        }
    }
    code = smtp_read_reply(&conn, line, sizeof(line));
    if (code != 250) {
        snprintf(error, error_cap, "SMTP message rejected: %s", line);
        goto fail;
    }
    connection_write_line(&conn, "QUIT");
    smtp_read_reply(&conn, line, sizeof(line));
    connection_close(&conn);
    {
        char sent[PATH_LEN];
        char path[PATH_LEN];
        int attempt;
        if (ensure_store_dirs(account, NULL, 0, sent, sizeof(sent)) == 0) {
            for (attempt = 0; attempt < 100; attempt++) {
                snprintf(path, sizeof(path), "%s/%ld-%d-%d.eml", sent,
                         (long)time(NULL), (int)getpid(), attempt);
                if (access(path, F_OK) != 0) break;
            }
            write_file_mode(path, message, message_len, 0600);
        }
    }
    free(message);
    return 0;
fail:
    connection_write_line(&conn, "QUIT");
    connection_close(&conn);
    free(message);
    return -1;
}

static void usage(void) {
    printf("usage: mail [--config PATH] [--account NAME]\n");
    printf("       mail [--config PATH] [--account NAME] --accounts\n");
    printf("       mail [--config PATH] [--account NAME] --set key=value ...\n");
    printf("       mail [--config PATH] [--account NAME] --fetch\n");
    printf("       mail [--config PATH] [--account NAME] --list\n");
    printf("       mail [--config PATH] [--account NAME] --show N\n");
    printf("       mail [--config PATH] [--account NAME] --send TO "
           "--subject TEXT --body TEXT\n");
    printf("       mail [--config PATH] [--account NAME] --send TO "
           "--subject TEXT --body-file FILE\n");
    printf("Accounts live in ~/.mail/config (mode 0600, directory 0700) and\n");
    printf("messages in ~/.mail/<account>/inbox and sent. Keys: email,\n");
    printf("from_name, pop3_host, pop3_port, pop3_user, pop3_password,\n");
    printf("smtp_host, smtp_port, smtp_user, smtp_password.\n");
    printf("Reading is POP3 with UIDL (messages stay on the server) and\n");
    printf("sending is SMTP with AUTH LOGIN when smtp_user is set. There is\n");
    printf("no TLS in this app, and passwords are stored without encryption\n");
    printf("in the mode-0600 config file; use it on trusted local servers.\n");
}

static int select_account_by_name(const char *name) {
    int i;
    if (!name) return 0;
    for (i = 0; i < account_count; i++) {
        if (strcmp(accounts[i].name, name) == 0) {
            current_account = i;
            return 0;
        }
    }
    return -1;
}

static int cli_main(int argc, char **argv) {
    const char *account_name = NULL;
    const char *command = NULL;
    const char *send_to = NULL;
    const char *subject = "";
    const char *body = "";
    const char *body_file = NULL;
    int show_number = 0;
    int i;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            copy_str(config_override, sizeof(config_override), argv[++i]);
        } else if (strncmp(argv[i], "--config=", 9) == 0) {
            copy_str(config_override, sizeof(config_override), argv[i] + 9);
        } else if (strcmp(argv[i], "--account") == 0 && i + 1 < argc) {
            account_name = argv[++i];
        } else if (strncmp(argv[i], "--account=", 10) == 0) {
            account_name = argv[i] + 10;
        }
    }
    load_config();
    if (account_name && select_account_by_name(account_name) < 0) {
        int setting = 0;
        for (i = 1; i < argc; i++) {
            if (strcmp(argv[i], "--set") == 0 ||
                strcmp(argv[i], "--setup") == 0)
                setting = 1;
        }
        if (!setting) {
            fprintf(stderr, "mail: no account named %s\n", account_name);
            return 1;
        }
        if (!new_account(account_name)) {
            fprintf(stderr, "mail: too many accounts\n");
            return 1;
        }
        current_account = account_count - 1;
    }
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--config") == 0 ||
            strcmp(argv[i], "--account") == 0) {
            i++;
        } else if (strncmp(argv[i], "--config=", 9) == 0 ||
                   strncmp(argv[i], "--account=", 10) == 0) {
            continue;
        } else if (strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        } else if (strcmp(argv[i], "--accounts") == 0 ||
                   strcmp(argv[i], "--list") == 0 ||
                   strcmp(argv[i], "--fetch") == 0 ||
                   strcmp(argv[i], "--config-show") == 0) {
            command = argv[i];
        } else if (strcmp(argv[i], "--show") == 0 && i + 1 < argc) {
            command = argv[i];
            show_number = atoi(argv[++i]);
        } else if ((strcmp(argv[i], "--set") == 0 ||
                    strcmp(argv[i], "--setup") == 0)) {
            struct account *account = active_account();
            int applied = 0;
            if (!account) {
                account = new_account(account_name ? account_name : "default");
                current_account = 0;
            }
            if (!account) return 1;
            while (i + 1 < argc && argv[i + 1][0] != '-') {
                char pair[512];
                char *equals;
                i++;
                copy_str(pair, sizeof(pair), argv[i]);
                equals = strchr(pair, '=');
                if (!equals) {
                    fprintf(stderr, "mail: expected key=value, got %s\n",
                            argv[i]);
                    return 1;
                }
                *equals = 0;
                if (set_account_field(account, pair, equals + 1) < 0) {
                    fprintf(stderr, "mail: unknown account key %s\n", pair);
                    return 1;
                }
                applied++;
            }
            if (applied == 0) {
                usage();
                return 1;
            }
            if (save_config() < 0) {
                fprintf(stderr, "mail: cannot save config: %s\n",
                        strerror(errno));
                return 1;
            }
            {
                char path[PATH_LEN];
                config_path(path, sizeof(path));
                printf("mail: saved account %s in %s (mode 0600)\n",
                       account->name, path);
            }
            return 0;
        } else if (strcmp(argv[i], "--send") == 0 && i + 1 < argc) {
            command = argv[i];
            send_to = argv[++i];
        } else if (strcmp(argv[i], "--subject") == 0 && i + 1 < argc) {
            subject = argv[++i];
        } else if (strcmp(argv[i], "--body") == 0 && i + 1 < argc) {
            body = argv[++i];
        } else if (strcmp(argv[i], "--body-file") == 0 && i + 1 < argc) {
            body_file = argv[++i];
        } else {
            fprintf(stderr, "mail: unknown argument %s\n", argv[i]);
            usage();
            return 1;
        }
    }
    if (!command) return -2;
    if (strcmp(command, "--accounts") == 0) {
        if (account_count == 0) {
            printf("no accounts configured\n");
            return 1;
        }
        for (i = 0; i < account_count; i++) {
            printf("%s\t%s\tpop3 %s:%d\tsmtp %s:%d\n", accounts[i].name,
                   accounts[i].email, accounts[i].pop3_host,
                   accounts[i].pop3_port, accounts[i].smtp_host,
                   accounts[i].smtp_port);
        }
        return 0;
    }
    {
        struct account *account = active_account();
        if (!account) {
            fprintf(stderr,
                    "mail: no account configured; use mail --set "
                    "email=you@example.com pop3_host=... smtp_host=...\n");
            return 1;
        }
        if (strcmp(command, "--config-show") == 0) {
            printf("account=%s\nemail=%s\nfrom_name=%s\n", account->name,
                   account->email, account->from_name);
            printf("pop3_host=%s\npop3_port=%d\npop3_user=%s\n",
                   account->pop3_host, account->pop3_port,
                   account->pop3_user);
            printf("pop3_password=%s\n",
                   account->pop3_password[0] ? "(set)" : "(empty)");
            printf("smtp_host=%s\nsmtp_port=%d\nsmtp_user=%s\n",
                   account->smtp_host, account->smtp_port,
                   account->smtp_user);
            printf("smtp_password=%s\n",
                   account->smtp_password[0] ? "(set)" : "(empty)");
            return 0;
        }
        if (strcmp(command, "--fetch") == 0) {
            int fetched = 0;
            int total = 0;
            char error[300];
            if (fetch_mail(account, &fetched, &total, error,
                           sizeof(error)) < 0) {
                fprintf(stderr, "mail: fetch failed: %s\n", error);
                return 1;
            }
            printf("mail: fetched %d new message(s), %d on server\n", fetched,
                   total);
            return 0;
        }
        if (strcmp(command, "--list") == 0) {
            refresh_messages();
            for (i = 0; i < message_count; i++) {
                printf("%d\t%s\t%s\t%s\n", i + 1, messages[i].date,
                       messages[i].from, messages[i].subject);
            }
            printf("%d message(s) in inbox\n", message_count);
            return 0;
        }
        if (strcmp(command, "--show") == 0) {
            size_t len = 0;
            char *data;
            char *text;
            refresh_messages();
            if (show_number < 1 || show_number > message_count) {
                fprintf(stderr, "mail: no message %d (%d in inbox)\n",
                        show_number, message_count);
                return 1;
            }
            data = read_whole_file(messages[show_number - 1].path, &len);
            if (!data) {
                fprintf(stderr, "mail: cannot read message file\n");
                return 1;
            }
            printf("From: %s\nSubject: %s\nDate: %s\n\n",
                   messages[show_number - 1].from,
                   messages[show_number - 1].subject,
                   messages[show_number - 1].date);
            text = message_body_text(data);
            printf("%s", text ? text : "");
            if (text && text[0] && text[strlen(text) - 1] != '\n')
                printf("\n");
            free(text);
            free(data);
            return 0;
        }
        if (strcmp(command, "--send") == 0) {
            char error[300];
            char *file_body = NULL;
            const char *use_body = body;
            if (body_file) {
                size_t len = 0;
                file_body = read_whole_file(body_file, &len);
                if (!file_body) {
                    fprintf(stderr, "mail: cannot read body file %s\n",
                            body_file);
                    return 1;
                }
                use_body = file_body;
            }
            if (send_mail(account, send_to, subject, use_body, error,
                          sizeof(error)) < 0) {
                fprintf(stderr, "mail: send failed: %s\n", error);
                free(file_body);
                return 1;
            }
            printf("mail: sent to %s\n", send_to);
            free(file_body);
            return 0;
        }
    }
    return 1;
}

static void wrap_selected_message(void) {
    int i;
    size_t len = 0;
    char *data;
    char *text;
    int width;
    wrapped_count = 0;
    if (selected_message < 0 || selected_message >= message_count) return;
    data = read_whole_file(messages[selected_message].path, &len);
    if (!data) return;
    text = message_body_text(data);
    free(data);
    if (!text) return;
    width = (win_w - 340) / 8;
    if (width < 20) width = 20;
    if (width > 140) width = 140;
    {
        const char *p = text;
        while (*p) {
            const char *line_end = strchr(p, '\n');
            size_t line_len = line_end ? (size_t)(line_end - p) : strlen(p);
            size_t at = 0;
            if (line_len == 0) {
                if (wrapped_count == wrapped_cap) {
                    int cap = wrapped_cap ? wrapped_cap * 2 : 128;
                    char (*grown)[160] =
                        realloc(wrapped_lines, (size_t)cap * sizeof(*grown));
                    if (!grown) break;
                    wrapped_lines = grown;
                    wrapped_cap = cap;
                }
                wrapped_lines[wrapped_count++][0] = 0;
            }
            while (at < line_len) {
                size_t take = line_len - at;
                size_t cut;
                if (take > (size_t)width) {
                    take = (size_t)width;
                    cut = take;
                    while (cut > (size_t)(width / 2) && p[at + cut] != ' ')
                        cut--;
                    if (cut > (size_t)(width / 2)) take = cut;
                }
                if (wrapped_count == wrapped_cap) {
                    int cap = wrapped_cap ? wrapped_cap * 2 : 128;
                    char (*grown)[160] =
                        realloc(wrapped_lines, (size_t)cap * sizeof(*grown));
                    if (!grown) break;
                    wrapped_lines = grown;
                    wrapped_cap = cap;
                }
                if (take >= sizeof(wrapped_lines[0]))
                    take = sizeof(wrapped_lines[0]) - 1;
                memcpy(wrapped_lines[wrapped_count], p + at, take);
                wrapped_lines[wrapped_count][take] = 0;
                while (take > 0 &&
                       (wrapped_lines[wrapped_count][take - 1] & 0xc0) ==
                           0x80)
                    wrapped_lines[wrapped_count][--take] = 0;
                wrapped_count++;
                at += take;
                while (at < line_len && p[at] == ' ') at++;
                if (wrapped_count >= 4000) break;
            }
            if (!line_end || wrapped_count >= 4000) break;
            p = line_end + 1;
        }
    }
    free(text);
    read_scroll = 0;
    (void)i;
}

static void remove_all_widgets(void) {
    int id;
    for (id = 1; id <= 24; id++) gui_widget_remove(gui, win, id);
}

static void draw_read(void) {
    struct account *account = active_account();
    int list_w = 300;
    int list_y = 56;
    int list_h = win_h - 56 - 42;
    int visible = list_h / 42;
    int row;
    char line[360];
    gui_clear(gui, win, COL_BG);
    gui_button(gui, win, 1, 12, 10, 84, 34, "Fetch");
    gui_button(gui, win, 2, 104, 10, 96, 34, "Compose");
    gui_button(gui, win, 3, 208, 10, 96, 34, "Settings");
    gui_button(gui, win, 4, 312, 10, 110, 34, "Account >");
    if (account)
        snprintf(line, sizeof(line), "%s <%s>", account->name, account->email);
    else
        snprintf(line, sizeof(line), "No account configured");
    gui_text(gui, win, 436, 18, 1, COL_MUTED, line);
    gui_fill_rect(gui, win, 12, list_y, list_w, list_h, COL_PANEL);
    gui_line(gui, win, 12, list_y, 12 + list_w - 1, list_y, COL_BORDER);
    if (selected_message >= 0) {
        if (selected_message < list_scroll) list_scroll = selected_message;
        if (selected_message >= list_scroll + visible)
            list_scroll = selected_message - visible + 1;
    }
    if (message_count == 0) {
        gui_text(gui, win, 24, list_y + 14, 1, COL_MUTED, "Inbox is empty.");
        gui_text(gui, win, 24, list_y + 34, 1, COL_MUTED,
                 account ? "Press Fetch to download mail."
                         : "Open Settings to add an account.");
    }
    for (row = 0; row < visible; row++) {
        int index = list_scroll + row;
        int y = list_y + row * 42;
        if (index >= message_count) break;
        if (index == selected_message)
            gui_fill_rect(gui, win, 14, y + 2, list_w - 4, 38, COL_SEL);
        snprintf(line, sizeof(line), "%.34s", messages[index].subject);
        gui_text(gui, win, 20, y + 4, 1, COL_INK, line);
        snprintf(line, sizeof(line), "%.34s", messages[index].from);
        gui_text(gui, win, 20, y + 22, 1, COL_MUTED, line);
    }
    gui_fill_rect(gui, win, 324, list_y, win_w - 336, list_h, COL_PANEL);
    if (selected_message >= 0 && selected_message < message_count) {
        int y = list_y + 10;
        int i;
        snprintf(line, sizeof(line), "%.64s",
                 messages[selected_message].subject);
        gui_text(gui, win, 336, y, 1, COL_INK, line);
        y += 20;
        snprintf(line, sizeof(line), "From: %.58s",
                 messages[selected_message].from);
        gui_text(gui, win, 336, y, 1, COL_MUTED, line);
        y += 18;
        snprintf(line, sizeof(line), "Date: %.58s",
                 messages[selected_message].date);
        gui_text(gui, win, 336, y, 1, COL_MUTED, line);
        y += 26;
        for (i = read_scroll; i < wrapped_count && y < list_y + list_h - 18;
             i++) {
            gui_text(gui, win, 336, y, 1, COL_INK, wrapped_lines[i]);
            y += 17;
        }
    } else {
        gui_text(gui, win, 336, list_y + 16, 1, COL_MUTED,
                 "Select a message to read it here.");
        gui_text(gui, win, 336, list_y + 44, 1, COL_MUTED,
                 "POP3 downloads keep messages on the server.");
        gui_text(gui, win, 336, list_y + 64, 1, COL_MUTED,
                 "Plain POP3/SMTP only: this app has no TLS.");
    }
    snprintf(line, sizeof(line), "%.110s", status_text);
    gui_text(gui, win, 12, win_h - 30, 1,
             status_is_error ? COL_ERROR : COL_MUTED, line);
    gui_present(gui, win);
}

static void draw_compose(void) {
    char line[360];
    int body_y = 150;
    int body_h = win_h - body_y - 92;
    int visible = body_h / 17;
    int total_lines = 1;
    int start_line;
    size_t i;
    gui_clear(gui, win, COL_BG);
    gui_text(gui, win, 16, 16, 2, COL_INK, "Compose");
    gui_text(gui, win, 16, 58, 1, COL_MUTED, "To");
    gui_text(gui, win, 16, 102, 1, COL_MUTED, "Subject");
    gui_fill_rect(gui, win, 16, body_y, win_w - 32, body_h, COL_PANEL);
    gui_line(gui, win, 16, body_y, win_w - 17, body_y, COL_BORDER);
    for (i = 0; i < compose_len; i++) {
        if (compose_body[i] == '\n') total_lines++;
    }
    start_line = total_lines > visible ? total_lines - visible : 0;
    {
        int current_line = 0;
        int y = body_y + 8;
        size_t at = 0;
        while (at <= compose_len) {
            size_t line_start = at;
            size_t line_len;
            while (at < compose_len && compose_body[at] != '\n') at++;
            line_len = at - line_start;
            if (current_line >= start_line && y < body_y + body_h - 16) {
                char text[160];
                size_t take = line_len;
                if (take >= sizeof(text)) take = sizeof(text) - 1;
                memcpy(text, compose_body + line_start, take);
                text[take] = 0;
                gui_text(gui, win, 24, y, 1, COL_INK, text);
                y += 17;
            }
            current_line++;
            if (at >= compose_len) break;
            at++;
        }
        gui_fill_rect(gui, win, 24, y - 17, 8, 2, COL_ACCENT);
    }
    gui_button(gui, win, 1, 16, win_h - 82, 100, 34, "Send");
    gui_button(gui, win, 2, 124, win_h - 82, 100, 34, "Cancel");
    gui_text(gui, win, 240, win_h - 72, 1, COL_MUTED,
             "Click the body area, then type. Enter adds a line.");
    snprintf(line, sizeof(line), "%.110s", status_text);
    gui_text(gui, win, 16, win_h - 34, 1,
             status_is_error ? COL_ERROR : COL_MUTED, line);
    gui_present(gui, win);
}

static void draw_settings(void) {
    char line[360];
    int i;
    gui_clear(gui, win, COL_BG);
    gui_text(gui, win, 16, 14, 2, COL_INK, "Mail Settings");
    for (i = 0; i < 10; i++) {
        int y = 56 + i * 40;
        gui_text(gui, win, 16, y + 8, 1, COL_MUTED, settings_labels[i]);
    }
    gui_button(gui, win, 21, 16, win_h - 82, 110, 34, "Save");
    gui_button(gui, win, 22, 134, win_h - 82, 110, 34, "Cancel");
    gui_text(gui, win, 260, win_h - 96, 1, COL_ERROR,
             "No TLS. Passwords are stored unencrypted in");
    gui_text(gui, win, 260, win_h - 78, 1, COL_ERROR,
             "~/.mail/config with mode 0600 (folder 0700).");
    snprintf(line, sizeof(line), "%.110s", status_text);
    gui_text(gui, win, 16, win_h - 34, 1,
             status_is_error ? COL_ERROR : COL_MUTED, line);
    gui_present(gui, win);
}

static void draw_all(void) {
    if (mode == MODE_READ) draw_read();
    else if (mode == MODE_COMPOSE) draw_compose();
    else draw_settings();
}

static void enter_read(void) {
    mode = MODE_READ;
    remove_all_widgets();
    refresh_messages();
    wrap_selected_message();
    draw_all();
}

static void enter_compose(void) {
    mode = MODE_COMPOSE;
    remove_all_widgets();
    compose_to[0] = 0;
    compose_subject[0] = 0;
    compose_len = 0;
    if (compose_body) compose_body[0] = 0;
    gui_textbox(gui, win, 11, 110, 50, win_w - 126, 34, "");
    gui_textbox(gui, win, 12, 110, 94, win_w - 126, 34, "");
    draw_all();
}

static void enter_settings(void) {
    struct account *account = active_account();
    int i;
    mode = MODE_SETTINGS;
    remove_all_widgets();
    for (i = 0; i < 10; i++) settings_values[i][0] = 0;
    if (account) {
        copy_str(settings_values[0], 128, account->name);
        copy_str(settings_values[1], 128, account->email);
        copy_str(settings_values[2], 128, account->pop3_host);
        snprintf(settings_values[3], 128, "%d", account->pop3_port);
        copy_str(settings_values[4], 128, account->pop3_user);
        copy_str(settings_values[5], 128, account->pop3_password);
        copy_str(settings_values[6], 128, account->smtp_host);
        snprintf(settings_values[7], 128, "%d", account->smtp_port);
        copy_str(settings_values[8], 128, account->smtp_user);
        copy_str(settings_values[9], 128, account->smtp_password);
    } else {
        copy_str(settings_values[0], 128, "default");
        copy_str(settings_values[3], 128, "110");
        copy_str(settings_values[7], 128, "25");
    }
    for (i = 0; i < 10; i++)
        gui_textbox(gui, win, 11 + i, 190, 50 + i * 40, win_w - 206, 32,
                    settings_values[i]);
    draw_all();
}

static void compose_append(const char *text, size_t len) {
    if (compose_len + len + 1 > compose_cap) {
        size_t cap = compose_cap ? compose_cap * 2 : 1024;
        char *grown;
        while (cap < compose_len + len + 1) cap *= 2;
        grown = realloc(compose_body, cap);
        if (!grown) return;
        compose_body = grown;
        compose_cap = cap;
    }
    memcpy(compose_body + compose_len, text, len);
    compose_len += len;
    compose_body[compose_len] = 0;
}

static void do_fetch_gui(void) {
    struct account *account = active_account();
    int fetched = 0;
    int total = 0;
    char error[300];
    char message[300];
    if (!account) {
        set_status("No account configured. Open Settings first.", 1);
        draw_all();
        return;
    }
    set_status("Fetching mail...", 0);
    draw_all();
    gui_sync(gui);
    if (fetch_mail(account, &fetched, &total, error, sizeof(error)) < 0) {
        snprintf(message, sizeof(message), "Fetch failed: %s", error);
        set_status(message, 1);
    } else {
        snprintf(message, sizeof(message),
                 "Fetched %d new message(s), %d on server", fetched, total);
        set_status(message, 0);
        gui_notify(gui, "Mail", message, GUI_NOTIFY_NORMAL);
    }
    refresh_messages();
    wrap_selected_message();
    draw_all();
}

static void do_send_gui(void) {
    struct account *account = active_account();
    char error[300];
    char message[300];
    if (!account) {
        set_status("No account configured. Open Settings first.", 1);
        draw_all();
        return;
    }
    set_status("Sending mail...", 0);
    draw_all();
    gui_sync(gui);
    if (send_mail(account, compose_to, compose_subject,
                  compose_body ? compose_body : "", error,
                  sizeof(error)) < 0) {
        snprintf(message, sizeof(message), "Send failed: %s", error);
        set_status(message, 1);
        draw_all();
        return;
    }
    snprintf(message, sizeof(message), "Sent to %s", compose_to);
    set_status(message, 0);
    gui_notify(gui, "Mail", message, GUI_NOTIFY_NORMAL);
    enter_read();
}

static void save_settings_gui(void) {
    struct account *account = find_account(settings_values[0]);
    int i;
    if (!settings_values[0][0]) {
        set_status("Account name is empty", 1);
        draw_all();
        return;
    }
    if (!account) {
        account = new_account(settings_values[0]);
        if (!account) {
            set_status("Too many accounts", 1);
            draw_all();
            return;
        }
    }
    for (i = 1; i < 10; i++)
        set_account_field(account, settings_keys[i], settings_values[i]);
    current_account = (int)(account - accounts);
    if (save_config() < 0) {
        char message[300];
        snprintf(message, sizeof(message), "Cannot save config: %s",
                 strerror(errno));
        set_status(message, 1);
        draw_all();
        return;
    }
    ensure_store_dirs(account, NULL, 0, NULL, 0);
    set_status("Account saved to ~/.mail/config (mode 0600)", 0);
    enter_read();
}

int main(int argc, char **argv) {
    int cli_result;
    int i;
    int has_cli = 0;
    for (i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--", 2) == 0) has_cli = 1;
    }
    if (has_cli) {
        cli_result = cli_main(argc, argv);
        if (cli_result != -2) return cli_result;
    } else if (argc > 1) {
        usage();
        return 1;
    }
    if (!has_cli) {
        load_config();
    }
    if (account_count == 0)
        set_status("No account configured. Open Settings to add one.", 1);
    gui = gui_connect("mail");
    if (!gui) {
        fprintf(stderr, "mail: start the window manager first (ui)\n");
        fprintf(stderr, "mail: or use mail --fetch / --list / --send\n");
        return 1;
    }
    win = gui_create_window(gui, "Mail", WIN_W, WIN_H, "mail");
    if (win < 0) {
        fprintf(stderr, "mail: cannot create window: %s\n", strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    enter_read();
    for (;;) {
        struct gui_event event;
        int done = 0;
        if (gui_wait_event(gui, &event) < 0) break;
        if (event.type == GUI_EV_CLOSE) {
            done = 1;
        } else if (event.type == GUI_EV_BUTTON) {
            if (mode == MODE_READ) {
                if (event.widget == 1) do_fetch_gui();
                else if (event.widget == 2) enter_compose();
                else if (event.widget == 3) enter_settings();
                else if (event.widget == 4) {
                    if (account_count > 1) {
                        current_account =
                            (current_account + 1) % account_count;
                        refresh_messages();
                        wrap_selected_message();
                        set_status("Switched account", 0);
                    } else {
                        set_status("Only one account configured", 0);
                    }
                    draw_all();
                }
            } else if (mode == MODE_COMPOSE) {
                if (event.widget == 1) do_send_gui();
                else if (event.widget == 2) enter_read();
            } else if (mode == MODE_SETTINGS) {
                if (event.widget == 21) save_settings_gui();
                else if (event.widget == 22) enter_read();
            }
        } else if (event.type == GUI_EV_TEXT) {
            if (mode == MODE_COMPOSE && event.widget == 11)
                copy_str(compose_to, sizeof(compose_to), event.text);
            else if (mode == MODE_COMPOSE && event.widget == 12)
                copy_str(compose_subject, sizeof(compose_subject), event.text);
            else if (mode == MODE_SETTINGS && event.widget >= 11 &&
                     event.widget <= 20)
                copy_str(settings_values[event.widget - 11], 128, event.text);
        } else if (event.type == GUI_EV_TEXT_ENTER) {
            if (mode == MODE_COMPOSE && event.widget == 11)
                copy_str(compose_to, sizeof(compose_to), event.text);
            else if (mode == MODE_COMPOSE && event.widget == 12)
                copy_str(compose_subject, sizeof(compose_subject), event.text);
            else if (mode == MODE_SETTINGS && event.widget >= 11 &&
                     event.widget <= 20) {
                copy_str(settings_values[event.widget - 11], 128, event.text);
                save_settings_gui();
            }
        } else if (event.type == GUI_EV_MOUSE) {
            if (event.wheel != 0 && mode == MODE_READ) {
                if (event.x < 312) {
                    list_scroll -= event.wheel;
                    if (list_scroll < 0) list_scroll = 0;
                    if (list_scroll >= message_count && message_count > 0)
                        list_scroll = message_count - 1;
                } else {
                    read_scroll -= event.wheel * 3;
                    if (read_scroll < 0) read_scroll = 0;
                    if (read_scroll >= wrapped_count && wrapped_count > 0)
                        read_scroll = wrapped_count - 1;
                }
                draw_all();
            } else if (event.kind == GUI_MOUSE_DOWN &&
                       (event.buttons & GUI_MOUSE_LEFT) &&
                       mode == MODE_READ && event.x >= 12 && event.x < 312 &&
                       event.y >= 56) {
                int row = list_scroll + (event.y - 56) / 42;
                if (row >= 0 && row < message_count) {
                    selected_message = row;
                    wrap_selected_message();
                    draw_all();
                }
            }
        } else if (event.type == GUI_EV_KEY) {
            if (event.key == GUI_KEY_ESCAPE) {
                if (mode != MODE_READ) enter_read();
                else done = 1;
            } else if (mode == MODE_COMPOSE) {
                if (event.key == GUI_KEY_ENTER) {
                    compose_append("\n", 1);
                    draw_all();
                } else if (event.key == GUI_KEY_BACKSPACE) {
                    if (compose_len > 0) {
                        compose_len--;
                        while (compose_len > 0 &&
                               (compose_body[compose_len] & 0xc0) == 0x80)
                            compose_len--;
                        compose_body[compose_len] = 0;
                    }
                    draw_all();
                } else if (event.kind == 1 && event.key >= 32 &&
                           event.key < 0x110000) {
                    char encoded[4];
                    int count = 0;
                    int cp = event.key;
                    if (cp < 0x80) {
                        encoded[count++] = (char)cp;
                    } else if (cp < 0x800) {
                        encoded[count++] = (char)(0xc0 | (cp >> 6));
                        encoded[count++] = (char)(0x80 | (cp & 0x3f));
                    } else if (cp < 0x10000) {
                        encoded[count++] = (char)(0xe0 | (cp >> 12));
                        encoded[count++] = (char)(0x80 | ((cp >> 6) & 0x3f));
                        encoded[count++] = (char)(0x80 | (cp & 0x3f));
                    } else {
                        encoded[count++] = (char)(0xf0 | (cp >> 18));
                        encoded[count++] = (char)(0x80 | ((cp >> 12) & 0x3f));
                        encoded[count++] =
                            (char)(0x80 | ((cp >> 6) & 0x3f));
                        encoded[count++] = (char)(0x80 | (cp & 0x3f));
                    }
                    compose_append(encoded, (size_t)count);
                    draw_all();
                }
            } else if (mode == MODE_READ) {
                if (event.key == GUI_KEY_DOWN &&
                    selected_message + 1 < message_count) {
                    selected_message++;
                    wrap_selected_message();
                    draw_all();
                } else if (event.key == GUI_KEY_UP && selected_message > 0) {
                    selected_message--;
                    wrap_selected_message();
                    draw_all();
                } else if (event.key == GUI_KEY_PAGE_DOWN) {
                    read_scroll += 10;
                    draw_all();
                } else if (event.key == GUI_KEY_PAGE_UP) {
                    read_scroll -= 10;
                    if (read_scroll < 0) read_scroll = 0;
                    draw_all();
                }
            }
        }
        if (done) break;
    }
    free(compose_body);
    free(wrapped_lines);
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return 0;
}
