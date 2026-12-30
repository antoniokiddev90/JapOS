#ifndef SYS_JAPOS_CONFIG_H
#define SYS_JAPOS_CONFIG_H

#include <stddef.h>

#define JAPOS_CONFIG_PATH "/etc/japos.conf"
#define JAPOS_CONFIG_KEY_MAX 64
#define JAPOS_CONFIG_VALUE_MAX 512
#define JAPOS_CONFIG_LINE_MAX 1024

struct japos_config {
    char hostname[64];
    char language[16];
    char keyboard[16];
    char shell[128];
    char default_user[33];
    int gui_boot;
    int live;
    int first_boot;
    char profile[16];
    char boot_modules[JAPOS_CONFIG_VALUE_MAX];
    char boot_module_blacklist[JAPOS_CONFIG_VALUE_MAX];
    int services_network;
    int services_dhcp;
    int services_ssh;
    int services_server;
    int services_audio;
    int audio_volume;
    int audio_muted;
    char network_interface[16];
    char network_mode[8];
    char network_address[16];
    char network_netmask[16];
    char network_gateway[16];
    char network_dns[16];
    char desktop_theme[8];
    char desktop_wallpaper[65];
    int desktop_font_scale;
    int desktop_icon_size;
    int users_allow_new;
    char users_autologin[33];
    int power_idle_minutes;
    char power_power_button[16];
};

struct japos_config_key_info {
    const char *key;
    const char *default_value;
    const char *allowed;
};

void japos_config_defaults(struct japos_config *out);
size_t japos_config_key_count(void);
int japos_config_key_info(size_t index, struct japos_config_key_info *out);
int japos_config_is_known_key(const char *key);
const char *japos_config_default(const char *key);
int japos_config_parse_bool(const char *value, int *out);
int japos_config_validate_value(const char *key, const char *value,
                                char *error, size_t cap);
int japos_config_load(const char *path, struct japos_config *out);
int japos_config_get(const char *path, const char *key, char *out, size_t cap);
int japos_config_set(const char *path, const char *key, const char *value);
int japos_config_validate_file(const char *path, char *error, size_t cap);
int japos_config_write_defaults(const char *path);

#endif
