# Configuration

`/etc/japos.conf` is the single system-wide configuration file for
JapOS 1.5. It is read through the libc API in `<sys/japos_config.h>`
and edited with the `japconf` command or the graphical Settings
app. Full key reference and API:
[`docs/config.md`](../config.md). Password storage:
[`docs/passwords.md`](../passwords.md).

![Settings app](images/settings-dark.png)

## File format

- Plain text, one `key=value` pair per line; keys are dotted
  lowercase names, for example `desktop.theme`.
- Blank lines and lines whose first non-space character is `#` are
  ignored. There are no inline comments.
- A missing file, or a file missing some keys, is not an error: the
  built-in defaults are used. This is the migration path for
  upgrades — new keys simply take their default until set.
- An invalid value is refused by `japconf set` without touching the
  file. Writes are atomic (temporary file plus rename), so a crash
  cannot leave a half-written config.
- The file is world-readable (mode 0644). Never store passwords or
  other secrets in it; password hashes live in `/etc/passwd`.

## japconf

```sh
japconf list            # effective key=value for every key
japconf get desktop.theme
japconf set desktop.theme light
japconf validate        # strict checker: typos, duplicates, bad values
japconf apply           # apply what is safe on a running system
japconf reset           # restore the commented defaults (root)
japconf defaults        # built-in defaults
```

Writing `/etc/japos.conf`, `apply` and `reset` require root.
`apply` first validates; then it loads explicitly listed boot
modules, reconfigures networking (DHCP or static) and mirrors the
desktop keys into `/etc/ui.conf`. Everything else is init-managed
and reported as `requires reboot` per key group. `apply` continues
past individual failures, reports each, and exits non-zero if
anything failed.

## Keys that matter most

Boolean keys accept exactly `yes` or `no`.

| Key | Default | Meaning |
| --- | --- | --- |
| `system.hostname` | `japos` | Host name, applied by init at boot |
| `system.language` | `en` | Language code; only `en` UI text ships, other codes fall back to English |
| `system.keyboard` | `us` | `us`, `pt-br` or `abnt2` (non-`us` layouts may be partial) |
| `system.shell` | `/bin/shell` | Login shell and fallback |
| `system.default_user` | `user` | Offered at the login prompt |
| `system.gui_boot` | `yes` | Start the desktop or a text login |
| `system.profile` | `desktop` | Installer profile recorded for later tools |
| `boot.modules` | `auto` | `auto`, `none`, or a comma-separated `.jmod` list |
| `boot.module_blacklist` | empty | Modules never loaded at boot |
| `services.network` / `services.dhcp` | `yes` / `yes` | Networking master switch and DHCP client |
| `services.ssh` / `services.server` | `no` / `no` | Start the SSH server / bundled server when installed |
| `services.audio` | `yes` | Init starts `audiod` |
| `audio.volume` / `audio.muted` | `80` / `no` | Initial master volume and mute |
| `network.mode` | `dhcp` | `dhcp`, `static` or `off` |
| `network.interface` | `eth0` | Interface to configure |
| `network.address`/`netmask`/`gateway`/`dns` | empty | Static IPv4 setup; address and netmask required for `static` |
| `desktop.theme` | `dark` | `dark` or `light`, applied live by the WM |
| `desktop.wallpaper` | `default` | Wallpaper base name (`default`, `dark`, `light`, `nature`, `abstract`) |
| `desktop.font_scale` | `1` | `1`, `2` or `3` |
| `desktop.icon_size` | `64` | `48`, `64` or `80` |
| `users.allow_new` | `yes` | Allow `new` at the login prompt |
| `users.autologin` | `none` | Account logged in at boot, never root |
| `power.idle_minutes` | `15` | Idle screen blank; 0 disables |
| `power.power_button` | `ask` | `ask`, `shutdown`, `reboot` or `none` |

Cross-key rules checked by validation: `network.mode=static`
requires `network.address` and `network.netmask`, and a module may
not appear in both `boot.modules` and `boot.module_blacklist`.

Desktop appearance has two more layers: `/etc/ui.conf` is the
fallback when a key is absent from `/etc/japos.conf`, and
`~/.config/ui.conf` overrides both — that is where the desktop
wallpaper cycler saves its choice. The window manager watches both
files and the newer one wins, so Settings and the wallpaper
switcher do not fight each other. Font scale above 1 doubles the
main chrome labels; the fixed chrome geometry does not grow, so
long labels are clipped. Application content is not scaled.

## Users and passwords

Two accounts are defined by default: `root`/`root` and
`user`/`user`. Passwords are stored in `/etc/passwd` as salted,
iterated SHA-256 hashes (`sha256$10000$<salt-hex>$<hash-hex>`),
verified in constant time at login; a legacy plaintext field from
an older install is still accepted so existing systems keep logging
in. The built-in accounts have fixed, documented salts because the
initrd is built ahead of time — change the passwords with `passwd`
after installing to get per-system random salts. `passwd --hash
<password>` prints a new hashed field with a random salt, for
creating accounts by hand. `adduser` creates accounts; there is no
sudo, so administration means logging in as root (or using the
live session, which is root by design and ephemeral).

After login the shell starts with the prompt `japos>`; type `help`
for the list of builtins and programs. When `system.gui_boot=yes`,
login opens the graphical desktop instead; the JapOS Text GRUB
entry always forces a text login.

## Services and rc

Init applies the hostname, configures networking, starts enabled
services (`services.*`), and runs `/etc/rc`. The `udhcp`/`udhcpc`
lines in rc are skipped because init owns network setup; other rc
lines run as before. The default rc starts with `udhcp eth0` and an
echo line. `/etc/pkg.conf` configures the package repository
(`repository=`, optional `ca_file=` and `insecure=`); see
[Packages](06-packages.md).
