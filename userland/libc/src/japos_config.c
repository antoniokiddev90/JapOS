#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/japos_config.h>
#include <sys/stat.h>
#include <unistd.h>

#define CONFIG_FILE_MAX 262144
#define CONFIG_PATH_MAX 512

enum config_kind {
    KIND_HOSTNAME,
    KIND_LANGUAGE,
    KIND_SHELL_PATH,
    KIND_USERNAME,
    KIND_AUTOLOGIN,
    KIND_CHOICE,
    KIND_MODULES,
    KIND_MODULE_BLACKLIST,
    KIND_INTERFACE,
    KIND_IPV4_OPTIONAL,
    KIND_NETMASK_OPTIONAL,
    KIND_WALLPAPER,
    KIND_FONT_SCALE,
    KIND_ICON_SIZE,
    KIND_IDLE_MINUTES,
    KIND_VOLUME
};

enum config_id {
    ID_SYSTEM_HOSTNAME,
    ID_SYSTEM_LANGUAGE,
    ID_SYSTEM_KEYBOARD,
    ID_SYSTEM_SHELL,
    ID_SYSTEM_DEFAULT_USER,
    ID_SYSTEM_GUI_BOOT,
    ID_SYSTEM_LIVE,
    ID_SYSTEM_FIRST_BOOT,
    ID_SYSTEM_PROFILE,
    ID_BOOT_MODULES,
    ID_BOOT_MODULE_BLACKLIST,
    ID_SERVICES_NETWORK,
    ID_SERVICES_DHCP,
    ID_SERVICES_SSH,
    ID_SERVICES_SERVER,
    ID_SERVICES_AUDIO,
    ID_AUDIO_VOLUME,
    ID_AUDIO_MUTED,
    ID_NETWORK_INTERFACE,
    ID_NETWORK_MODE,
    ID_NETWORK_ADDRESS,
    ID_NETWORK_NETMASK,
    ID_NETWORK_GATEWAY,
    ID_NETWORK_DNS,
    ID_DESKTOP_THEME,
    ID_DESKTOP_WALLPAPER,
    ID_DESKTOP_FONT_SCALE,
    ID_DESKTOP_ICON_SIZE,
    ID_USERS_ALLOW_NEW,
    ID_USERS_AUTOLOGIN,
    ID_POWER_IDLE_MINUTES,
    ID_POWER_POWER_BUTTON,
    ID_COUNT
};

struct config_key {
    const char *key;
    const char *default_value;
    const char *allowed;
    enum config_kind kind;
    const char *const *choices;
};

static const char *const choice_yes_no[] = { "yes", "no", NULL };
static const char *const choice_keyboard[] = { "us", "pt-br", "abnt2", NULL };
static const char *const choice_profile[] = { "minimal", "desktop", "developer", "full", NULL };
static const char *const choice_network_mode[] = { "dhcp", "static", "off", NULL };
static const char *const choice_theme[] = { "dark", "light", NULL };
static const char *const choice_power_button[] = { "ask", "shutdown", "reboot", "none", NULL };

static const struct config_key config_keys[ID_COUNT] = {
    { "system.hostname", "japos", "valid hostname", KIND_HOSTNAME, NULL },
    { "system.language", "en", "language code such as en or pt-br", KIND_LANGUAGE, NULL },
    { "system.keyboard", "us", "us, pt-br or abnt2", KIND_CHOICE, choice_keyboard },
    { "system.shell", "/bin/shell", "absolute path", KIND_SHELL_PATH, NULL },
    { "system.default_user", "user", "valid user name", KIND_USERNAME, NULL },
    { "system.gui_boot", "yes", "yes or no", KIND_CHOICE, choice_yes_no },
    { "system.live", "no", "yes or no", KIND_CHOICE, choice_yes_no },
    { "system.first_boot", "yes", "yes or no", KIND_CHOICE, choice_yes_no },
    { "system.profile", "desktop", "minimal, desktop, developer or full", KIND_CHOICE, choice_profile },
    { "boot.modules", "auto", "auto, none or comma-separated module names", KIND_MODULES, NULL },
    { "boot.module_blacklist", "", "empty, none or comma-separated module names", KIND_MODULE_BLACKLIST, NULL },
    { "services.network", "yes", "yes or no", KIND_CHOICE, choice_yes_no },
    { "services.dhcp", "yes", "yes or no", KIND_CHOICE, choice_yes_no },
    { "services.ssh", "no", "yes or no", KIND_CHOICE, choice_yes_no },
    { "services.server", "no", "yes or no", KIND_CHOICE, choice_yes_no },
    { "services.audio", "yes", "yes or no", KIND_CHOICE, choice_yes_no },
    { "audio.volume", "80", "integer from 0 to 100", KIND_VOLUME, NULL },
    { "audio.muted", "no", "yes or no", KIND_CHOICE, choice_yes_no },
    { "network.interface", "eth0", "interface name such as eth0", KIND_INTERFACE, NULL },
    { "network.mode", "dhcp", "dhcp, static or off", KIND_CHOICE, choice_network_mode },
    { "network.address", "", "empty or IPv4 address", KIND_IPV4_OPTIONAL, NULL },
    { "network.netmask", "", "empty or IPv4 netmask", KIND_NETMASK_OPTIONAL, NULL },
    { "network.gateway", "", "empty or IPv4 address", KIND_IPV4_OPTIONAL, NULL },
    { "network.dns", "", "empty or IPv4 address", KIND_IPV4_OPTIONAL, NULL },
    { "desktop.theme", "dark", "dark or light", KIND_CHOICE, choice_theme },
    { "desktop.wallpaper", "default", "wallpaper base name without extension", KIND_WALLPAPER, NULL },
    { "desktop.font_scale", "1", "1, 2 or 3", KIND_FONT_SCALE, NULL },
    { "desktop.icon_size", "64", "48, 64 or 80", KIND_ICON_SIZE, NULL },
    { "users.allow_new", "yes", "yes or no", KIND_CHOICE, choice_yes_no },
    { "users.autologin", "none", "none or valid user name except root", KIND_AUTOLOGIN, NULL },
    { "power.idle_minutes", "15", "integer from 0 to 1440", KIND_IDLE_MINUTES, NULL },
    { "power.power_button", "ask", "ask, shutdown, reboot or none", KIND_CHOICE, choice_power_button }
};

static const char default_template[] =
    "# JapOS system configuration.\n"
    "#\n"
    "# One key=value pair per line. Blank lines and lines starting with #\n"
    "# are ignored. Keys are dotted lowercase names; whitespace around the\n"
    "# key, the = sign and the value is trimmed. There are no inline\n"
    "# comments: a # inside a value is part of the value. Unknown keys are\n"
    "# preserved when this file is edited with japconf, but\n"
    "# \"japconf validate\" reports them so typos are caught. A missing file\n"
    "# or a missing key means the documented default is used. Edit with\n"
    "# \"japconf set KEY VALUE\" (root) or by hand, then run\n"
    "# \"japconf validate\" and \"japconf apply\". See docs/config.md\n"
    "# in the source tree for the full reference.\n"
    "# Never store passwords or other secrets in this file: it is\n"
    "# world-readable (mode 0644).\n"
    "\n"
    "# Host name of this machine: letters, digits and hyphens, dot-separated\n"
    "# labels allowed. Applied by init at boot.\n"
    "system.hostname=japos\n"
    "# Interface language: a lowercase code such as en or pt-br. Only en is\n"
    "# shipped today; other valid codes fall back to English text.\n"
    "system.language=en\n"
    "# Keyboard layout: us, pt-br or abnt2. Layouts other than us may be\n"
    "# partial until their keymaps are complete.\n"
    "system.keyboard=us\n"
    "# Absolute path of the login shell for new accounts and consoles.\n"
    "system.shell=/bin/shell\n"
    "# Account offered by default at the login prompt.\n"
    "system.default_user=user\n"
    "# yes starts the graphical desktop at boot, no boots to a text login.\n"
    "system.gui_boot=yes\n"
    "# yes marks a live (non-installed) session. The base file ships no;\n"
    "# the kernel command line decides live mode on install media and\n"
    "# overrides this value.\n"
    "system.live=no\n"
    "# yes until first-boot setup has run; init or the installer sets it\n"
    "# to no when setup is complete.\n"
    "system.first_boot=yes\n"
    "# Installation profile: minimal, desktop, developer or full.\n"
    "system.profile=desktop\n"
    "\n"
    "# Driver modules to load at boot: auto lets init probe and load the\n"
    "# .jmod drivers that match the hardware, none loads no optional\n"
    "# drivers, or give a comma-separated list of module names (with or\n"
    "# without the .jmod suffix), for example e1000e,rtl8139.\n"
    "boot.modules=auto\n"
    "# Comma-separated module names that must never be loaded, even in\n"
    "# auto mode. Empty means no blacklist. A module cannot be listed in\n"
    "# both boot.modules and boot.module_blacklist.\n"
    "boot.module_blacklist=\n"
    "\n"
    "# Master switch for networking at boot.\n"
    "services.network=yes\n"
    "# yes runs the DHCP client at boot when network.mode=dhcp.\n"
    "services.dhcp=yes\n"
    "# yes starts the SSH server at boot (when the ssh package is\n"
    "# installed). Off by default for safety.\n"
    "services.ssh=no\n"
    "# yes starts the bundled server service at boot (when installed).\n"
    "# Off by default for safety.\n"
    "services.server=no\n"
    "# yes starts the audiod mixer service at boot.\n"
    "services.audio=yes\n"
    "# Initial master volume percent for audiod.\n"
    "audio.volume=80\n"
    "# yes starts audiod muted.\n"
    "audio.muted=no\n"
    "\n"
    "# Network interface name, for example eth0.\n"
    "network.interface=eth0\n"
    "# Address configuration: dhcp, static or off.\n"
    "network.mode=dhcp\n"
    "# Static IPv4 address. Required when network.mode=static, ignored\n"
    "# otherwise. Leave empty for dhcp and off.\n"
    "network.address=\n"
    "# Static IPv4 netmask, for example 255.255.255.0. Required when\n"
    "# network.mode=static.\n"
    "network.netmask=\n"
    "# Static IPv4 default gateway. Optional; empty means no gateway.\n"
    "network.gateway=\n"
    "# Static IPv4 DNS server. Optional; empty keeps the resolver default.\n"
    "network.dns=\n"
    "\n"
    "# Desktop colour theme: dark or light.\n"
    "desktop.theme=dark\n"
    "# Wallpaper base name without extension, loaded from\n"
    "# /usr/share/wallpapers/ (default, dark, light, nature, abstract).\n"
    "desktop.wallpaper=default\n"
    "# Desktop font scale factor: 1, 2 or 3.\n"
    "desktop.font_scale=1\n"
    "# Desktop icon size in pixels: 48, 64 or 80.\n"
    "desktop.icon_size=64\n"
    "\n"
    "# yes allows creating new user accounts from the desktop and tools.\n"
    "users.allow_new=yes\n"
    "# Account logged in automatically at boot, or none to always ask.\n"
    "# The root account cannot be used for autologin.\n"
    "users.autologin=none\n"
    "\n"
    "# Minutes of inactivity before the desktop idles (screen blank or\n"
    "# lock, as implemented by the window manager). 0 disables idling.\n"
    "power.idle_minutes=15\n"
    "# Power button action: ask, shutdown, reboot or none.\n"
    "power.power_button=ask\n";

static void set_error(char *error, size_t cap, const char *fmt, ...) {
    if (!error || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(error, cap, fmt, ap);
    va_end(ap);
}

static const char *resolve_path(const char *path) {
    return path ? path : JAPOS_CONFIG_PATH;
}

static int find_key(const char *key) {
    if (!key) return -1;
    for (int i = 0; i < ID_COUNT; i++) {
        if (strcmp(config_keys[i].key, key) == 0) return i;
    }
    return -1;
}

static int is_lower(char c) { return c >= 'a' && c <= 'z'; }
static int is_upper(char c) { return c >= 'A' && c <= 'Z'; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_alpha(char c) { return is_lower(c) || is_upper(c); }
static int is_alnum(char c) { return is_alpha(c) || is_digit(c); }

static int valid_key_syntax(const char *key) {
    if (!key || !is_lower(key[0])) return 0;
    int dots = 0;
    int segment = 0;
    for (size_t i = 0; key[i]; i++) {
        char c = key[i];
        if (c == '.') {
            if (segment == 0) return 0;
            dots++;
            segment = 0;
        } else if (is_lower(c) || is_digit(c) || c == '_') {
            if (segment == 0 && !is_lower(c)) return 0;
            segment++;
        } else {
            return 0;
        }
        if (i >= JAPOS_CONFIG_KEY_MAX - 1) return 0;
    }
    return dots >= 1 && segment > 0;
}

static int valid_hostname(const char *value) {
    size_t len = strlen(value);
    if (len == 0 || len > 63) return 0;
    size_t label = 0;
    for (size_t i = 0; i < len; i++) {
        char c = value[i];
        if (c == '.') {
            if (label == 0 || value[i - 1] == '-') return 0;
            label = 0;
        } else if (is_alnum(c) || c == '-') {
            if (label == 0 && c == '-') return 0;
            label++;
            if (label > 63) return 0;
        } else {
            return 0;
        }
    }
    return label > 0 && value[len - 1] != '-';
}

static int valid_language(const char *value) {
    size_t len = strlen(value);
    if (len == 2) return is_lower(value[0]) && is_lower(value[1]);
    if (len == 5) {
        return is_lower(value[0]) && is_lower(value[1]) && value[2] == '-' &&
               is_lower(value[3]) && is_lower(value[4]);
    }
    return 0;
}

static int valid_username(const char *value) {
    size_t len = strlen(value);
    if (len == 0 || len > 32) return 0;
    if (!is_lower(value[0]) && value[0] != '_') return 0;
    for (size_t i = 1; i < len; i++) {
        char c = value[i];
        if (!is_lower(c) && !is_digit(c) && c != '_' && c != '-') return 0;
    }
    return 1;
}

static int valid_shell_path(const char *value) {
    size_t len = strlen(value);
    if (len < 2 || len > 127 || value[0] != '/') return 0;
    if (value[len - 1] == '/') return 0;
    for (size_t i = 0; i < len; i++) {
        char c = value[i];
        if (!is_alnum(c) && c != '/' && c != '_' && c != '-' && c != '.' && c != '+')
            return 0;
        if (c == '.' && i + 1 < len && value[i + 1] == '.') return 0;
    }
    return 1;
}

static int valid_interface(const char *value) {
    size_t len = strlen(value);
    if (len == 0 || len > 15 || !is_alpha(value[0])) return 0;
    for (size_t i = 1; i < len; i++) {
        char c = value[i];
        if (!is_alnum(c) && c != '_' && c != '-' && c != '.') return 0;
    }
    return 1;
}

static int valid_wallpaper(const char *value) {
    size_t len = strlen(value);
    if (len == 0 || len > 64) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = value[i];
        if (!is_alnum(c) && c != '_' && c != '-') return 0;
    }
    return 1;
}

static int parse_ipv4(const char *value, unsigned int octets[4]) {
    const char *p = value;
    for (int part = 0; part < 4; part++) {
        if (!is_digit(*p)) return 0;
        if (p[0] == '0' && is_digit(p[1])) return 0;
        unsigned int number = 0;
        int digits = 0;
        while (is_digit(*p)) {
            number = number * 10 + (unsigned int)(*p - '0');
            if (number > 255 || ++digits > 3) return 0;
            p++;
        }
        octets[part] = number;
        if (part < 3) {
            if (*p != '.') return 0;
            p++;
        }
    }
    return *p == 0;
}

static int valid_ipv4_value(const char *value, int is_netmask) {
    unsigned int octets[4];
    if (!parse_ipv4(value, octets)) return 0;
    unsigned int bits = (octets[0] << 24) | (octets[1] << 16) |
                        (octets[2] << 8) | octets[3];
    if (is_netmask) {
        if (bits == 0) return 0;
        unsigned int inverted = ~bits;
        return (inverted & (inverted + 1)) == 0;
    }
    return bits != 0 && bits != 0xffffffffU;
}

static int valid_module_name(const char *name, size_t len) {
    if (len > 5 && memcmp(name + len - 5, ".jmod", 5) == 0) len -= 5;
    if (len == 0 || len > 31) return 0;
    if (!is_lower(name[0]) && !is_digit(name[0])) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if (!is_lower(c) && !is_digit(c) && c != '_' && c != '-') return 0;
    }
    return 1;
}

static int module_list_contains(const char *list, const char *name, size_t name_len) {
    if (name_len > 5 && memcmp(name + name_len - 5, ".jmod", 5) == 0) name_len -= 5;
    const char *p = list;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        while (len && (*p == ' ' || *p == '\t')) { p++; len--; }
        while (len && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        size_t item_len = len;
        if (item_len > 5 && memcmp(p + item_len - 5, ".jmod", 5) == 0) item_len -= 5;
        if (item_len == name_len && memcmp(p, name, name_len) == 0) return 1;
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

static int valid_module_list(const char *value, int allow_auto) {
    if (allow_auto && strcmp(value, "auto") == 0) return 1;
    if (value[0] == 0) return !allow_auto;
    if (strcmp(value, "none") == 0) return 1;
    const char *p = value;
    for (;;) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        const char *item = p;
        while (len && (*item == ' ' || *item == '\t')) { item++; len--; }
        while (len && (item[len - 1] == ' ' || item[len - 1] == '\t')) len--;
        if (!valid_module_name(item, len)) return 0;
        char name[64];
        if (len >= sizeof(name)) return 0;
        memcpy(name, item, len);
        name[len] = 0;
        if (comma && module_list_contains(comma + 1, name, len)) return 0;
        if (!comma) return 1;
        p = comma + 1;
    }
}

static int parse_bounded_int(const char *value, int low, int high, int *out) {
    if (!value[0]) return 0;
    long number = 0;
    for (const char *p = value; *p; p++) {
        if (!is_digit(*p)) return 0;
        number = number * 10 + (*p - '0');
        if (number > 100000) return 0;
    }
    if (number < low || number > high) return 0;
    if (out) *out = (int)number;
    return 1;
}

int japos_config_parse_bool(const char *value, int *out) {
    if (!value) return -1;
    if (strcmp(value, "yes") == 0) {
        if (out) *out = 1;
        return 0;
    }
    if (strcmp(value, "no") == 0) {
        if (out) *out = 0;
        return 0;
    }
    return -1;
}

int japos_config_validate_value(const char *key, const char *value,
                                char *error, size_t cap) {
    int id = find_key(key);
    if (id < 0) {
        set_error(error, cap, "unknown key '%s'", key ? key : "(null)");
        errno = EINVAL;
        return -1;
    }
    if (!value) {
        set_error(error, cap, "missing value for %s", key);
        errno = EINVAL;
        return -1;
    }
    if (strlen(value) >= JAPOS_CONFIG_VALUE_MAX) {
        set_error(error, cap, "value for %s is too long", key);
        errno = EINVAL;
        return -1;
    }
    for (const char *p = value; *p; p++) {
        if (*p == '\n' || *p == '\r' || *p == '#') {
            set_error(error, cap, "value for %s must not contain '#', CR or LF", key);
            errno = EINVAL;
            return -1;
        }
    }
    const struct config_key *entry = &config_keys[id];
    int ok = 0;
    switch (entry->kind) {
    case KIND_HOSTNAME: ok = valid_hostname(value); break;
    case KIND_LANGUAGE: ok = valid_language(value); break;
    case KIND_SHELL_PATH: ok = valid_shell_path(value); break;
    case KIND_USERNAME: ok = valid_username(value); break;
    case KIND_AUTOLOGIN:
        ok = strcmp(value, "none") == 0 ||
             (valid_username(value) && strcmp(value, "root") != 0);
        break;
    case KIND_CHOICE:
        for (int i = 0; entry->choices[i]; i++) {
            if (strcmp(value, entry->choices[i]) == 0) ok = 1;
        }
        break;
    case KIND_MODULES: ok = valid_module_list(value, 1); break;
    case KIND_MODULE_BLACKLIST: ok = valid_module_list(value, 0); break;
    case KIND_INTERFACE: ok = valid_interface(value); break;
    case KIND_IPV4_OPTIONAL: ok = value[0] == 0 || valid_ipv4_value(value, 0); break;
    case KIND_NETMASK_OPTIONAL: ok = value[0] == 0 || valid_ipv4_value(value, 1); break;
    case KIND_WALLPAPER: ok = valid_wallpaper(value); break;
    case KIND_FONT_SCALE: ok = parse_bounded_int(value, 1, 3, NULL); break;
    case KIND_ICON_SIZE:
        ok = strcmp(value, "48") == 0 || strcmp(value, "64") == 0 ||
             strcmp(value, "80") == 0;
        break;
    case KIND_IDLE_MINUTES: ok = parse_bounded_int(value, 0, 1440, NULL); break;
    case KIND_VOLUME: ok = parse_bounded_int(value, 0, 100, NULL); break;
    }
    if (!ok) {
        set_error(error, cap, "invalid value '%s' for %s (allowed: %s)",
                  value, key, entry->allowed);
        errno = EINVAL;
        return -1;
    }
    if (error && cap) error[0] = 0;
    return 0;
}

static void copy_field(char *dst, size_t cap, const char *value) {
    size_t len = strlen(value);
    if (len >= cap) len = cap - 1;
    memcpy(dst, value, len);
    dst[len] = 0;
}

static void apply_value(struct japos_config *cfg, int id, const char *value) {
    int number = 0;
    switch (id) {
    case ID_SYSTEM_HOSTNAME: copy_field(cfg->hostname, sizeof(cfg->hostname), value); break;
    case ID_SYSTEM_LANGUAGE: copy_field(cfg->language, sizeof(cfg->language), value); break;
    case ID_SYSTEM_KEYBOARD: copy_field(cfg->keyboard, sizeof(cfg->keyboard), value); break;
    case ID_SYSTEM_SHELL: copy_field(cfg->shell, sizeof(cfg->shell), value); break;
    case ID_SYSTEM_DEFAULT_USER: copy_field(cfg->default_user, sizeof(cfg->default_user), value); break;
    case ID_SYSTEM_GUI_BOOT: japos_config_parse_bool(value, &cfg->gui_boot); break;
    case ID_SYSTEM_LIVE: japos_config_parse_bool(value, &cfg->live); break;
    case ID_SYSTEM_FIRST_BOOT: japos_config_parse_bool(value, &cfg->first_boot); break;
    case ID_SYSTEM_PROFILE: copy_field(cfg->profile, sizeof(cfg->profile), value); break;
    case ID_BOOT_MODULES: copy_field(cfg->boot_modules, sizeof(cfg->boot_modules), value); break;
    case ID_BOOT_MODULE_BLACKLIST: copy_field(cfg->boot_module_blacklist, sizeof(cfg->boot_module_blacklist), value); break;
    case ID_SERVICES_NETWORK: japos_config_parse_bool(value, &cfg->services_network); break;
    case ID_SERVICES_DHCP: japos_config_parse_bool(value, &cfg->services_dhcp); break;
    case ID_SERVICES_SSH: japos_config_parse_bool(value, &cfg->services_ssh); break;
    case ID_SERVICES_SERVER: japos_config_parse_bool(value, &cfg->services_server); break;
    case ID_SERVICES_AUDIO: japos_config_parse_bool(value, &cfg->services_audio); break;
    case ID_AUDIO_VOLUME:
        if (parse_bounded_int(value, 0, 100, &number)) cfg->audio_volume = number;
        break;
    case ID_AUDIO_MUTED: japos_config_parse_bool(value, &cfg->audio_muted); break;
    case ID_NETWORK_INTERFACE: copy_field(cfg->network_interface, sizeof(cfg->network_interface), value); break;
    case ID_NETWORK_MODE: copy_field(cfg->network_mode, sizeof(cfg->network_mode), value); break;
    case ID_NETWORK_ADDRESS: copy_field(cfg->network_address, sizeof(cfg->network_address), value); break;
    case ID_NETWORK_NETMASK: copy_field(cfg->network_netmask, sizeof(cfg->network_netmask), value); break;
    case ID_NETWORK_GATEWAY: copy_field(cfg->network_gateway, sizeof(cfg->network_gateway), value); break;
    case ID_NETWORK_DNS: copy_field(cfg->network_dns, sizeof(cfg->network_dns), value); break;
    case ID_DESKTOP_THEME: copy_field(cfg->desktop_theme, sizeof(cfg->desktop_theme), value); break;
    case ID_DESKTOP_WALLPAPER: copy_field(cfg->desktop_wallpaper, sizeof(cfg->desktop_wallpaper), value); break;
    case ID_DESKTOP_FONT_SCALE:
        if (parse_bounded_int(value, 1, 3, &number)) cfg->desktop_font_scale = number;
        break;
    case ID_DESKTOP_ICON_SIZE:
        if (parse_bounded_int(value, 48, 80, &number)) cfg->desktop_icon_size = number;
        break;
    case ID_USERS_ALLOW_NEW: japos_config_parse_bool(value, &cfg->users_allow_new); break;
    case ID_USERS_AUTOLOGIN: copy_field(cfg->users_autologin, sizeof(cfg->users_autologin), value); break;
    case ID_POWER_IDLE_MINUTES:
        if (parse_bounded_int(value, 0, 1440, &number)) cfg->power_idle_minutes = number;
        break;
    case ID_POWER_POWER_BUTTON: copy_field(cfg->power_power_button, sizeof(cfg->power_power_button), value); break;
    default: break;
    }
}

void japos_config_defaults(struct japos_config *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < ID_COUNT; i++) apply_value(out, i, config_keys[i].default_value);
}

size_t japos_config_key_count(void) {
    return ID_COUNT;
}

int japos_config_key_info(size_t index, struct japos_config_key_info *out) {
    if (!out || index >= ID_COUNT) {
        errno = EINVAL;
        return -1;
    }
    out->key = config_keys[index].key;
    out->default_value = config_keys[index].default_value;
    out->allowed = config_keys[index].allowed;
    return 0;
}

int japos_config_is_known_key(const char *key) {
    return find_key(key) >= 0;
}

const char *japos_config_default(const char *key) {
    int id = find_key(key);
    return id >= 0 ? config_keys[id].default_value : NULL;
}

static int read_config_file(const char *path, char **out, size_t *out_len) {
    *out = NULL;
    *out_len = 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return errno == ENOENT ? 1 : -1;
    size_t cap = 8192;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        close(fd);
        errno = ENOMEM;
        return -1;
    }
    for (;;) {
        if (len + 4096 + 1 > cap) {
            if (cap > CONFIG_FILE_MAX) {
                free(buf);
                close(fd);
                errno = EINVAL;
                return -2;
            }
            size_t next = cap * 2;
            char *grown = realloc(buf, next);
            if (!grown) {
                free(buf);
                close(fd);
                errno = ENOMEM;
                return -1;
            }
            buf = grown;
            cap = next;
        }
        ssize_t got = read(fd, buf + len, 4096);
        if (got < 0) {
            int saved = errno;
            free(buf);
            close(fd);
            errno = saved;
            return -1;
        }
        if (got == 0) break;
        len += (size_t)got;
        if (len > CONFIG_FILE_MAX) {
            free(buf);
            close(fd);
            errno = EINVAL;
            return -2;
        }
    }
    close(fd);
    if (memchr(buf, 0, len) != NULL) {
        free(buf);
        errno = EINVAL;
        return -2;
    }
    buf[len] = 0;
    *out = buf;
    *out_len = len;
    return 0;
}

struct line_span {
    const char *start;
    size_t len;
    int number;
};

static int next_line(const char *buf, size_t len, size_t *pos, struct line_span *span) {
    if (*pos >= len) return 0;
    size_t start = *pos;
    size_t end = start;
    while (end < len && buf[end] != '\n') end++;
    span->start = buf + start;
    span->len = end - start;
    span->number++;
    *pos = end < len ? end + 1 : end;
    return 1;
}

static void trim_span(const char **start, size_t *len) {
    while (*len && (**start == ' ' || **start == '\t' || **start == '\r')) {
        (*start)++;
        (*len)--;
    }
    while (*len && ((*start)[*len - 1] == ' ' || (*start)[*len - 1] == '\t' ||
                    (*start)[*len - 1] == '\r')) {
        (*len)--;
    }
}

static int parse_line(const struct line_span *span, char *key, size_t key_cap,
                      char *value, size_t value_cap, char *error, size_t error_cap) {
    const char *start = span->start;
    size_t len = span->len;
    trim_span(&start, &len);
    if (len == 0 || start[0] == '#') return 0;
    if (span->len >= JAPOS_CONFIG_LINE_MAX) {
        set_error(error, error_cap, "line %d: line is too long", span->number);
        return -1;
    }
    const char *equals = memchr(start, '=', len);
    if (!equals) {
        set_error(error, error_cap, "line %d: expected key=value", span->number);
        return -1;
    }
    const char *key_start = start;
    size_t key_len = (size_t)(equals - start);
    trim_span(&key_start, &key_len);
    const char *value_start = equals + 1;
    size_t value_len = len - (size_t)(equals - start) - 1;
    trim_span(&value_start, &value_len);
    if (key_len == 0 || key_len >= key_cap) {
        set_error(error, error_cap, "line %d: invalid key", span->number);
        return -1;
    }
    if (value_len >= value_cap) {
        set_error(error, error_cap, "line %d: value is too long", span->number);
        return -1;
    }
    memcpy(key, key_start, key_len);
    key[key_len] = 0;
    memcpy(value, value_start, value_len);
    value[value_len] = 0;
    if (!valid_key_syntax(key)) {
        set_error(error, error_cap, "line %d: invalid key '%s'", span->number, key);
        return -1;
    }
    return 1;
}

int japos_config_load(const char *path, struct japos_config *out) {
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    japos_config_defaults(out);
    char *buf = NULL;
    size_t len = 0;
    int rc = read_config_file(resolve_path(path), &buf, &len);
    if (rc == 1) return 0;
    if (rc != 0) return -1;
    int bad = 0;
    size_t pos = 0;
    struct line_span span = { NULL, 0, 0 };
    char key[JAPOS_CONFIG_KEY_MAX];
    char value[JAPOS_CONFIG_VALUE_MAX];
    while (next_line(buf, len, &pos, &span)) {
        int parsed = parse_line(&span, key, sizeof(key), value, sizeof(value), NULL, 0);
        if (parsed < 0) {
            bad = 1;
            continue;
        }
        if (parsed == 0) continue;
        int id = find_key(key);
        if (id < 0) continue;
        if (japos_config_validate_value(key, value, NULL, 0) != 0) {
            bad = 1;
            continue;
        }
        apply_value(out, id, value);
    }
    free(buf);
    if (bad) errno = EINVAL;
    return bad ? -1 : 0;
}

int japos_config_get(const char *path, const char *key, char *out, size_t cap) {
    if (!key || !out || cap == 0) {
        errno = EINVAL;
        return -1;
    }
    out[0] = 0;
    if (!valid_key_syntax(key)) {
        errno = EINVAL;
        return -1;
    }
    char *buf = NULL;
    size_t len = 0;
    int rc = read_config_file(resolve_path(path), &buf, &len);
    if (rc < 0) return -1;
    int found = 0;
    char found_value[JAPOS_CONFIG_VALUE_MAX];
    found_value[0] = 0;
    if (rc == 0) {
        size_t pos = 0;
        struct line_span span = { NULL, 0, 0 };
        char line_key[JAPOS_CONFIG_KEY_MAX];
        char line_value[JAPOS_CONFIG_VALUE_MAX];
        while (next_line(buf, len, &pos, &span)) {
            if (parse_line(&span, line_key, sizeof(line_key), line_value,
                           sizeof(line_value), NULL, 0) != 1) continue;
            if (strcmp(line_key, key) == 0) {
                copy_field(found_value, sizeof(found_value), line_value);
                found = 1;
            }
        }
        free(buf);
    }
    const char *result = found ? found_value : japos_config_default(key);
    if (!result) {
        errno = ENOENT;
        return -1;
    }
    if (strlen(result) >= cap) {
        errno = ERANGE;
        return -1;
    }
    copy_field(out, cap, result);
    return 0;
}

static int write_all(int fd, const char *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t wrote = write(fd, buf + done, len - done);
        if (wrote <= 0) return -1;
        done += (size_t)wrote;
    }
    return 0;
}

static int atomic_write(const char *path, const char *buf, size_t len) {
    char temp[CONFIG_PATH_MAX];
    int fd = -1;
    for (int attempt = 0; attempt < 100; attempt++) {
        int written;
        if (attempt == 0) {
            written = snprintf(temp, sizeof(temp), "%s.tmp.%d", path, (int)getpid());
        } else {
            written = snprintf(temp, sizeof(temp), "%s.tmp.%d.%d", path,
                               (int)getpid(), attempt);
        }
        if (written < 0 || (size_t)written >= sizeof(temp)) {
            errno = ENAMETOOLONG;
            return -1;
        }
        fd = open(temp, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd >= 0) break;
        if (errno != EEXIST) return -1;
    }
    if (fd < 0) {
        errno = EEXIST;
        return -1;
    }
    if (write_all(fd, buf, len) != 0) {
        int saved = errno;
        close(fd);
        unlink(temp);
        errno = saved;
        return -1;
    }
    if (close(fd) != 0) {
        int saved = errno;
        unlink(temp);
        errno = saved;
        return -1;
    }
    chmod(temp, 0644);
    if (rename(temp, path) != 0) {
        int saved = errno;
        unlink(temp);
        errno = saved;
        return -1;
    }
    sync();
    return 0;
}

struct string_builder {
    char *buf;
    size_t len;
    size_t cap;
};

static int builder_append(struct string_builder *builder, const char *data, size_t len) {
    if (builder->len + len + 1 > builder->cap) {
        size_t next = builder->cap ? builder->cap : 8192;
        while (builder->len + len + 1 > next) next *= 2;
        char *grown = realloc(builder->buf, next);
        if (!grown) {
            errno = ENOMEM;
            return -1;
        }
        builder->buf = grown;
        builder->cap = next;
    }
    memcpy(builder->buf + builder->len, data, len);
    builder->len += len;
    builder->buf[builder->len] = 0;
    return 0;
}

static int builder_append_text(struct string_builder *builder, const char *text) {
    return builder_append(builder, text, strlen(text));
}

int japos_config_set(const char *path, const char *key, const char *value) {
    char error[256];
    if (japos_config_validate_value(key, value, error, sizeof(error)) != 0) return -1;
    const char *target = resolve_path(path);
    char *buf = NULL;
    size_t len = 0;
    int rc = read_config_file(target, &buf, &len);
    if (rc < 0) return -1;
    const char *source = buf;
    size_t source_len = len;
    if (rc == 1) {
        source = default_template;
        source_len = strlen(default_template);
    }
    struct string_builder out = { NULL, 0, 0 };
    int replaced = 0;
    int failed = 0;
    size_t pos = 0;
    struct line_span span = { NULL, 0, 0 };
    while (!failed && next_line(source, source_len, &pos, &span)) {
        char line_key[JAPOS_CONFIG_KEY_MAX];
        char line_value[JAPOS_CONFIG_VALUE_MAX];
        int parsed = parse_line(&span, line_key, sizeof(line_key), line_value,
                                sizeof(line_value), NULL, 0);
        if (parsed == 1 && strcmp(line_key, key) == 0) {
            if (!replaced) {
                if (builder_append_text(&out, key) != 0 ||
                    builder_append_text(&out, "=") != 0 ||
                    builder_append_text(&out, value) != 0 ||
                    builder_append_text(&out, "\n") != 0) failed = 1;
                replaced = 1;
            }
            continue;
        }
        if (builder_append(&out, span.start, span.len) != 0 ||
            builder_append_text(&out, "\n") != 0) failed = 1;
    }
    if (!failed && !replaced) {
        if (builder_append_text(&out, key) != 0 ||
            builder_append_text(&out, "=") != 0 ||
            builder_append_text(&out, value) != 0 ||
            builder_append_text(&out, "\n") != 0) failed = 1;
    }
    free(buf);
    if (failed) {
        free(out.buf);
        return -1;
    }
    rc = atomic_write(target, out.buf ? out.buf : "", out.len);
    int saved = errno;
    free(out.buf);
    if (rc != 0) errno = saved;
    return rc;
}

int japos_config_write_defaults(const char *path) {
    return atomic_write(resolve_path(path), default_template, strlen(default_template));
}

int japos_config_validate_file(const char *path, char *error, size_t cap) {
    const char *target = resolve_path(path);
    if (error && cap) error[0] = 0;
    char *buf = NULL;
    size_t len = 0;
    int rc = read_config_file(target, &buf, &len);
    if (rc == 1) return 0;
    if (rc == -2) {
        set_error(error, cap, "%s: file is too large or contains NUL bytes", target);
        errno = EINVAL;
        return -1;
    }
    if (rc != 0) {
        set_error(error, cap, "cannot read %s: %s", target, strerror(errno));
        return -1;
    }
    char values[ID_COUNT][JAPOS_CONFIG_VALUE_MAX];
    int seen[ID_COUNT];
    for (int i = 0; i < ID_COUNT; i++) {
        copy_field(values[i], sizeof(values[i]), config_keys[i].default_value);
        seen[i] = 0;
    }
    int result = 0;
    size_t pos = 0;
    struct line_span span = { NULL, 0, 0 };
    while (next_line(buf, len, &pos, &span)) {
        char key[JAPOS_CONFIG_KEY_MAX];
        char value[JAPOS_CONFIG_VALUE_MAX];
        int parsed = parse_line(&span, key, sizeof(key), value, sizeof(value),
                                error, cap);
        if (parsed < 0) {
            result = -1;
            break;
        }
        if (parsed == 0) continue;
        int id = find_key(key);
        if (id < 0) {
            set_error(error, cap, "line %d: unknown key '%s'", span.number, key);
            result = -1;
            break;
        }
        if (seen[id]) {
            set_error(error, cap, "line %d: duplicate key '%s'", span.number, key);
            result = -1;
            break;
        }
        seen[id] = 1;
        char value_error[320];
        if (japos_config_validate_value(key, value, value_error,
                                        sizeof(value_error)) != 0) {
            set_error(error, cap, "line %d: %s", span.number, value_error);
            result = -1;
            break;
        }
        copy_field(values[id], sizeof(values[id]), value);
    }
    if (result == 0 && strcmp(values[ID_NETWORK_MODE], "static") == 0) {
        if (values[ID_NETWORK_ADDRESS][0] == 0) {
            set_error(error, cap,
                      "network.address is required when network.mode=static");
            result = -1;
        } else if (values[ID_NETWORK_NETMASK][0] == 0) {
            set_error(error, cap,
                      "network.netmask is required when network.mode=static");
            result = -1;
        }
    }
    if (result == 0 && strcmp(values[ID_BOOT_MODULES], "auto") != 0 &&
        strcmp(values[ID_BOOT_MODULES], "none") != 0 &&
        values[ID_BOOT_MODULE_BLACKLIST][0] != 0 &&
        strcmp(values[ID_BOOT_MODULE_BLACKLIST], "none") != 0) {
        const char *p = values[ID_BOOT_MODULES];
        for (;;) {
            const char *comma = strchr(p, ',');
            size_t item_len = comma ? (size_t)(comma - p) : strlen(p);
            const char *item = p;
            while (item_len && (*item == ' ' || *item == '\t')) { item++; item_len--; }
            while (item_len && (item[item_len - 1] == ' ' ||
                                item[item_len - 1] == '\t')) item_len--;
            if (module_list_contains(values[ID_BOOT_MODULE_BLACKLIST], item, item_len)) {
                char name[64];
                size_t copy_len = item_len < sizeof(name) - 1 ? item_len : sizeof(name) - 1;
                memcpy(name, item, copy_len);
                name[copy_len] = 0;
                set_error(error, cap,
                          "module '%s' is in both boot.modules and boot.module_blacklist",
                          name);
                result = -1;
                break;
            }
            if (!comma) break;
            p = comma + 1;
        }
    }
    free(buf);
    if (result != 0) errno = EINVAL;
    return result;
}
