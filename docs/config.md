# JapOS system configuration

`/etc/japos.conf` is the single system-wide configuration file for
JapOS 1.5. It is read through the libc API in
`<sys/japos_config.h>` and edited with the `japconf` command. The
shipped default file is `etc/japos.conf` in the source tree; the same
commented text is embedded in libc, so `japconf reset` and creating a
missing file with `japconf set` reproduce it exactly.

## File format

- Plain text, one `key=value` pair per line.
- Keys are dotted lowercase names, for example `desktop.theme`.
- Blank lines and lines whose first non-space character is `#` are
  ignored. There are no inline comments: a `#` inside a value is part
  of the value and makes known-key values invalid.
- Whitespace around the key, the `=` sign and the value is trimmed.
- The last occurrence of a duplicated key wins when loading, but
  `japconf validate` reports duplicates as an error.
- Unknown keys are ignored when loading (forward compatibility) and
  are preserved verbatim by `japconf set`, but `japconf validate`
  reports them as an error so typos are caught. The same applies to
  comments and malformed lines: `set` preserves them, `validate`
  reports them, `load` skips them.
- Limits: lines up to 1023 bytes, keys up to 63 bytes, values up to
  511 bytes, file up to 256 KiB, no NUL bytes.
- The file is world-readable (mode 0644). Never store passwords or
  other secrets in it; password hashes live in `/etc/passwd` (see
  `docs/passwords.md`).

## Defaults and migration

A missing file, or a file missing some keys, is not an error: the
built-in defaults below are used. This is the migration path for
upgrades — new keys added in a later release simply take their
default until set. `japconf set` on a missing file first creates the
full commented default file, then applies the change, so a partial
file grows into a documented one. An invalid value for a known key
is skipped by `japos_config_load` (the default is kept and the call
returns -1, but the filled struct is safe to use), and is refused by
`japconf set` without touching the file. Writes are atomic: the new
content goes to a temporary file in the same directory and is
renamed over the original, so a crash cannot leave a half-written
config.

## Keys

Boolean keys accept exactly `yes` or `no`.

| Key | Default | Allowed values | Used by |
| --- | --- | --- | --- |
| `system.hostname` | `japos` | hostname: letters, digits, hyphens, dot-separated labels, max 63 | init at boot |
| `system.language` | `en` | lowercase code, `en` or `pt-br` form | init, UI text (only `en` shipped; other codes fall back to English) |
| `system.keyboard` | `us` | `us`, `pt-br`, `abnt2` (non-`us` layouts may be partial) | console, WM |
| `system.shell` | `/bin/shell` | absolute path without spaces | login, new accounts |
| `system.default_user` | `user` | valid user name | login prompt |
| `system.gui_boot` | `yes` | `yes`, `no` | init: start the desktop or a text login |
| `system.live` | `no` | `yes`, `no` | live session marker; the kernel command line on install media overrides the file |
| `system.first_boot` | `yes` | `yes`, `no` | init/installer first-boot setup; set to `no` when setup completes |
| `system.profile` | `desktop` | `minimal`, `desktop`, `developer`, `full` | installer profile recorded for later tools |
| `boot.modules` | `auto` | `auto`, `none`, or comma-separated `.jmod` module names (suffix optional, max 31 chars each, no duplicates) | init driver loading |
| `boot.module_blacklist` | empty | empty, `none`, or comma-separated module names | init driver loading, also in `auto` mode |
| `services.network` | `yes` | `yes`, `no` | init master networking switch |
| `services.dhcp` | `yes` | `yes`, `no` | init DHCP client, only with `network.mode=dhcp` |
| `services.ssh` | `no` | `yes`, `no` | init SSH server (when the ssh package is installed) |
| `services.server` | `no` | `yes`, `no` | init bundled server service (when installed) |
| `services.audio` | `yes` | `yes`, `no` | init starts `audiod` |
| `audio.volume` | `80` | integer 0-100 | initial audiod master volume |
| `audio.muted` | `no` | `yes`, `no` | initial audiod mute state |
| `network.interface` | `eth0` | interface name, max 15 chars | init, `japconf apply` |
| `network.mode` | `dhcp` | `dhcp`, `static`, `off` | init, `japconf apply` |
| `network.address` | empty | empty or IPv4 address; required for `static` | static networking |
| `network.netmask` | empty | empty or contiguous IPv4 netmask; required for `static` | static networking |
| `network.gateway` | empty | empty or IPv4 address | static networking |
| `network.dns` | empty | empty or IPv4 address | static networking |
| `desktop.theme` | `dark` | `dark`, `light` | WM, mirrored to `/etc/ui.conf` as `theme` |
| `desktop.wallpaper` | `default` | base name without extension (`default`, `dark`, `light`, `nature`, `abstract`) | WM, mirrored to `/etc/ui.conf` as `wallpaper` |
| `desktop.font_scale` | `1` | `1`, `2`, `3` | WM, mirrored to `/etc/ui.conf` as `font_scale` |
| `desktop.icon_size` | `64` | `48`, `64`, `80` | WM, mirrored to `/etc/ui.conf` as `icon_size` |
| `users.allow_new` | `yes` | `yes`, `no` | account creation tools and desktop |
| `users.autologin` | `none` | `none` or a valid user name except `root` | init/login |
| `power.idle_minutes` | `15` | integer 0-1440; 0 disables blanking | WM idle screen blank and wake |
| `power.power_button` | `ask` | `ask`, `shutdown`, `reboot`, `none` | WM/init power handling |

Cross-key rules checked by validation: `network.mode=static`
requires `network.address` and `network.netmask`, and a module may
not appear in both `boot.modules` (explicit list) and
`boot.module_blacklist`. DHCP runs only when all three of
`services.network=yes`, `services.dhcp=yes` and
`network.mode=dhcp` hold; static addressing needs
`services.network=yes` and `network.mode=static`.

The shipped base file sets `system.gui_boot=yes`,
`system.live=no`, `boot.modules=auto`, `services.network=yes`,
`services.dhcp=yes`, `network.mode=dhcp`, and leaves the SSH and
server services off.

## japconf command

```
japconf [--file PATH] list       effective key=value for every key
japconf [--file PATH] get KEY    print one effective value
japconf [--file PATH] set KEY VALUE
japconf [--file PATH] validate
japconf [--file PATH] apply
japconf [--file PATH] reset
japconf defaults                 built-in defaults
```

`--file PATH` (or `--file=PATH`) may appear before or after the
command and selects a different file, mainly for testing. Writing
`/etc/japos.conf` (any path under `/etc/`), `apply` and `reset`
require root; `set`/`reset` on a non-`/etc` `--file` path do not.
`reset` restores the commented defaults with no prompt — being root
is the confirmation. Errors are printed in English on stderr and
the exit status is non-zero; `list` and `defaults` print plain
`key=value` lines suitable for scripts. `get` prints the stored
value even if it is invalid (`validate` is the checker), the
default if the key is absent, and also works for unknown keys
present in the file.

### japconf apply

`apply` first validates the file; if validation fails, nothing is
applied. Then it performs only the changes that are safe to make on
a running system:

- `boot.modules` as an explicit list: each module is loaded with
  `/bin/modctl load NAME` (the `.jmod` suffix is stripped).
  `auto` autoload and a non-empty blacklist cannot be replayed or
  undone live, so they are reported as `requires reboot`.
  Blacklisted modules are never unloaded by `japconf`.
- Networking: with `services.network=yes`, `services.dhcp=yes`
  and `network.mode=dhcp` it runs `/bin/udhcp INTERFACE`; with
  `network.mode=static` it runs `/bin/ifconfig` with the configured
  address, netmask and optional gateway/DNS. Disabled networking
  leaves the live interface untouched and is reported as
  `requires reboot`.
- Desktop: `desktop.theme`, `desktop.wallpaper`,
  `desktop.font_scale` and `desktop.icon_size` are mirrored into
  `/etc/ui.conf` as `theme=`, `wallpaper=`, `font_scale=` and
  `icon_size=`, preserving other lines in that file and writing
  atomically. With a custom `--file PATH`, `ui.conf` is written
  next to that file instead. The window manager reads `ui.conf` at
  start, so a WM restart or reboot shows the change.
- Everything else is init-managed and printed as `requires reboot`
  per key group: `services.ssh`, `services.server`, all
  `system.*` keys, `users.*` and `power.*`.

`apply` continues past individual failures (for example one module
that fails to load), reports each, and exits non-zero if anything
failed. The `requires reboot` notes do not affect the exit status.

## libc API

Declared in `<sys/japos_config.h>`. Passing `NULL` as the path uses
`/etc/japos.conf` everywhere. All functions return 0 on success and
-1 on failure with `errno` set (`EINVAL` for unknown keys and
invalid values, `ENOENT` for a `get` of an absent unknown key,
`ERANGE` for a too-small output buffer).

```c
#define JAPOS_CONFIG_PATH "/etc/japos.conf"

struct japos_config {
    char hostname[64];
    char language[16];
    char keyboard[16];
    char shell[128];
    char default_user[33];
    int gui_boot, live, first_boot;          /* booleans as 0/1 */
    char profile[16];
    char boot_modules[512];
    char boot_module_blacklist[512];
    int services_network, services_dhcp, services_ssh, services_server;
    char network_interface[16];
    char network_mode[8];
    char network_address[16], network_netmask[16];
    char network_gateway[16], network_dns[16];
    char desktop_theme[8];
    char desktop_wallpaper[65];
    int desktop_font_scale, desktop_icon_size;
    int users_allow_new;
    char users_autologin[33];
    int power_idle_minutes;
    char power_power_button[16];
};

void japos_config_defaults(struct japos_config *out);
int japos_config_load(const char *path, struct japos_config *out);
int japos_config_get(const char *path, const char *key, char *out, size_t cap);
int japos_config_set(const char *path, const char *key, const char *value);
int japos_config_validate_file(const char *path, char *error, size_t cap);
int japos_config_validate_value(const char *key, const char *value,
                                char *error, size_t cap);
const char *japos_config_default(const char *key);
int japos_config_is_known_key(const char *key);
size_t japos_config_key_count(void);
int japos_config_key_info(size_t index, struct japos_config_key_info *out);
int japos_config_parse_bool(const char *value, int *out);
int japos_config_write_defaults(const char *path);
```

Semantics:

- `japos_config_defaults` fills the struct with the built-in
  defaults. `japos_config_load` starts from the defaults, overlays
  valid known keys from the file (last duplicate wins), ignores
  unknown keys, skips malformed lines and invalid values, and
  returns -1 if anything was skipped — the struct is still fully
  usable, which is the safe fallback for early boot. A missing file
  is success with pure defaults.
- `japos_config_get` returns the stored raw value (last occurrence,
  even for unknown keys), else the default for a known key, else
  -1/`ENOENT`.
- `japos_config_set` validates the key and value before touching
  anything, preserves comments, unknown keys and malformed lines,
  replaces the first occurrence of the key and drops later
  duplicates, appends the key if absent, creates the commented
  default file first if the file is missing, and writes atomically
  (temporary file plus rename, mode 0644, `sync()` after rename).
  An invalid value leaves the file byte-identical.
- `japos_config_validate_file` is the strict checker: malformed
  lines, invalid keys, unknown keys, duplicates, invalid values
  and the cross-key rules above are errors, reported in `error`
  with a line number where applicable (first error only). A
  missing file is valid, because defaults apply.
- `japos_config_key_info` exposes each known key with its default
  and a human-readable allowed-values text; this table is the
  single source of truth behind `japconf list`/`defaults` and the
  defaults above. `japos_config_write_defaults` atomically writes
  the commented default file (used by `japconf reset`).

## Integration notes for init, the installer and the WM

- Build: `userland/libc/src/japos_config.c` and
  `userland/utils/japconf.c` are picked up by the existing Makefile
  wildcards, the header by the libc header list, and
  `etc/japos.conf` ships in the initrd through `mkinitrd.sh`.
- init reads the configuration early and honors the keys in
  `docs/live.md`. The guidance below is the contract for new code:
  call `japos_config_load(NULL, &cfg)` early, log a
  warning if it returns -1, and continue with the filled struct.
  Honor `system.gui_boot`, `system.hostname`, `system.keyboard`,
  `system.default_user`, `users.autologin` (never `root`; the
  validator already rejects it), `services.*` and `network.*`.
  The kernel command line decides live mode and must override
  `cfg.live`. After first-boot setup completes, persist
  `japos_config_set(NULL, "system.first_boot", "no")`. For
  `boot.modules=auto`, probe and load matching `.jmod` drivers
  while skipping `boot.module_blacklist`; for an explicit list,
  load exactly those (dependencies still resolved by `modctl`).
- The installer should write the chosen profile
  (`minimal`/`desktop`/`developer`/`full`) to `system.profile`,
  the created account to `system.default_user`, `system.live=no`
  and `system.first_boot=yes` (or `no` if setup ran in the
  installer) into the installed system's `/etc/japos.conf`, using
  `japos_config_set` on the target path so comments and other keys
  survive.
- The WM reads `desktop.wallpaper`, `desktop.theme` and
  `desktop.font_scale` from `/etc/japos.conf`, falling back to
  `/etc/ui.conf` and then `~/.config/ui.conf`, which keeps
  overriding the system wallpaper choice. `japconf apply` mirrors
  the desktop keys into `/etc/ui.conf` for tools that read it.
- Known limits: no file locking (concurrent `japconf set` runs are
  last-writer-wins, each write still atomic), ownership of a
  replaced file becomes the writer's (root for `/etc`), and
  validation reports only the first error.
