# JapOS live session, boot modes and driver autodetect

The install media boots through GRUB into one of four entries. The
chosen entry passes `jap.mode` and `jap.gui` tokens on the kernel
command line, and init reads them from `/proc/cmdline` (falling back
to the `JAPOS_BOOT_CMDLINE` environment variable and init argv, which
is how the tokens survive the switch-root re-exec). System settings
come from `/etc/japos.conf`; a missing file or a missing key means the
safe defaults described below.

## GRUB entries

GRUB waits 3 seconds and then boots the first entry.

| Entry | Command line | Behaviour |
| --- | --- | --- |
| JapOS | `jap.mode=auto jap.gui=yes` | Installed system if one is found on disk, otherwise the live desktop |
| JapOS Live | `jap.mode=live jap.gui=yes` | Live desktop, even when an installed system exists |
| JapOS Text | `jap.mode=text jap.gui=no` | Text login; the installed system if present, otherwise a live text session where `jap-install` can be run as root |
| JapOS Installer | `jap.mode=installer jap.gui=yes` | Live desktop with the welcome window opening the installer |

With no command-line tokens at all (for example a direct kernel boot
without GRUB, or a kernel that does not expose `/proc/cmdline` yet)
init probes for an installed system and then follows
`system.gui_boot` from `/etc/japos.conf`, which ships as `yes`, so
the live or installed desktop opens. With no configuration file and
no tokens the session is a text login, as before. The JapOS Text
entry and `jap.gui=no` always force text, and the Live and Installer
entries always open the live desktop even when `system.gui_boot=no`.

## Boot flow

1. Init mounts `/proc`, `/dev` and `/tmp`, reads the command line and
   `/etc/japos.conf`, and logs the boot mode.
2. Driver autodetect runs (see below), so disk drivers for
   controllers the kernel does not drive itself are loaded before the
   installed-system probe.
3. Unless live or installer mode was forced, init probes
   `/dev/sda`, `/dev/hda`, `/dev/sdb`, `/dev/hdb` (and module disks
   such as `/dev/usb0`, `/dev/nvme0`, `/dev/vda`) for an ext2 root
   with `/etc/japos-installed`, `/bin/init` and a switch-root rc
   line, and switch-roots into it. The new init re-reads the command
   line tokens and the installed `/etc/japos.conf`, and runs
   autodetect again for modules the installed configuration allows
   that were not already tried.
4. Init applies the hostname, configures networking, starts enabled
   services, and runs `/etc/rc`. The `udhcp`/`udhcpc` lines in rc are
   skipped because init owns network setup; other rc lines run as
   before, including the switch-root line handling.
5. The session starts: live autologin, configured autologin, or the
   text login prompt.

## Live session

The live session never switch-roots and never writes to disk. It
autologins the `live` account, whose home is `/tmp/live-home` in
memory (a `/home/live` skeleton also ships in the initrd as a
fallback). The account has an empty password and administrator
(uid 0) rights, because there is no sudo in JapOS and the installer
needs root; this is safe only because the session is ephemeral and
nothing persists. In text mode the same account can be used at the
login prompt: user `live`, empty password. The live account does not
exist on an installed system.

The desktop opens with the welcome app (`/usr/apps/welcome`) showing
Try JapOS, Install JapOS and Terminal:

- Try JapOS closes the welcome window and leaves the desktop.
- Install JapOS launches `/usr/apps/installer` when it is installed.
  Without a graphical installer it opens the terminal app and tells
  the user to run `jap-install` there.
- Terminal opens `/usr/apps/term`.

In installer mode the welcome window opens the installer
automatically. Exiting the window manager returns to the text login
prompt; logging in as `live` again reopens the desktop and welcome.
Nothing is erased by exiting the desktop. If the graphical desktop
cannot start (no framebuffer, no mouse, window manager failure),
init prints a message and falls back to the text login, and later
logins go to a shell instead of retrying the desktop.

## Installed system

- `system.gui_boot=yes` opens the graphical desktop after login.
  `system.gui_boot=no` boots to a text login and a shell. When the
  key or the whole file is absent, the command line decides:
  `jap.gui=yes` (the JapOS GRUB entry) means graphical,
  `jap.gui=no` (JapOS Text) always forces text, and no token means
  text.
- `users.autologin=<name>` logs that account in at boot without a
  password prompt; `none` asks. Autologin as root is refused.
  Autologin happens once: exiting the desktop returns to the login
  prompt instead of logging in again.
- `system.default_user` is offered at the login prompt; pressing
  Enter accepts it.
- `users.allow_new=no` removes the `new` account creation option
  from the login prompt.
- First boot: while `system.first_boot=yes` in `/etc/japos.conf` (or
  an `/etc/japos-first-boot` marker exists), the first graphical
  session opens the welcome app in first-boot mode. Closing it
  successfully rewrites the key to `system.first_boot=no` and
  removes the marker, so it is shown once. If the desktop exits
  before the welcome window is closed, first boot stays pending. A
  text boot does not consume first boot.

## Configuration keys read by init

| Key | Default when absent | Effect |
| --- | --- | --- |
| `system.hostname` | `japos` | Written to `/etc/hostname`, exported as `HOSTNAME` |
| `system.shell` | `/bin/shell` | Shell for the live account and fallback when an account shell fails |
| `system.default_user` | `user` | Login prompt default |
| `system.gui_boot` | command line | Graphical desktop after login |
| `system.live` | `no` | `yes` forces a live session from the initrd; the command line overrides it |
| `system.first_boot` | `no` | First-boot welcome, cleared after it closes |
| `boot.modules` | `auto` | `auto`, `none`, or a comma-separated module list |
| `boot.module_blacklist` | empty | Modules never loaded at boot |
| `services.network` | `yes` | Master networking switch |
| `services.dhcp` | `yes` | Run `udhcp` when `network.mode=dhcp` |
| `services.ssh` | `no` | Start `sshd`/`ssh-server` when installed |
| `services.server` | `no` | Start the `server` program when installed |
| `network.mode` | `dhcp` | `dhcp`, `static` or `off` |
| `network.interface` | `eth0` | Interface to configure; falls back to `eth0` when the named one is absent |
| `network.address`/`netmask`/`gateway`/`dns` | empty | Static IPv4 setup through interface ioctls |
| `users.autologin` | `none` | Account logged in at boot, never root |
| `users.allow_new` | `yes` | Allow `new` at the login prompt |

`power.*`, `system.language`, `system.keyboard`, `system.profile`
and `desktop.icon_size` are not applied by init or the window
manager yet.

## Driver autodetect

`boot.modules=auto` reads the `.jmod` manifests in
`/usr/lib/modules` and `/lib/modules` (the first directory wins for a
duplicate name). When a PCI device list is available from
`/proc/bus/pci/devices` or `/proc/pci`, only modules whose PCI IDs
are present are loaded. The current kernel does not expose that
list, so init probes instead: it asks `modctl load <name>` for each
candidate and the kernel refuses the load with no side effects when
the PCI device is absent, already claimed, or owned by a built-in
driver. A refusal is treated as "not present", never as a boot
failure. Full `modctl` output is appended to
`/tmp/japos-autodetect.log`; the console shows one summary line with
the loaded modules and the absent/failed counts.

Auto mode loads, in this order, disk, network, custom and
PCI/USB host drivers that declare PCI IDs, and then `usb-storage`
when a USB host controller loaded. Disk controllers go first
because a USB host driver sharing an IRQ line can otherwise keep
that line masked while a storage driver is still probing. It deliberately does not auto-load:

- display drivers (the built-in framebuffer/VirtioGPU path owns the
  screen),
- keyboard drivers (the built-in PS/2 keyboard owns input),
- filesystem drivers (loaded on demand by `mount`),
- `piix-ide` (the built-in ATA driver owns the IDE controller),
- `i6300esb-watchdog` (a watchdog must not be armed implicitly),
- `pci-core` directly (it loads as a dependency).

Any of those can still be loaded explicitly with `modctl load`, or
listed in `boot.modules=<list>`, which loads exactly the listed
modules in order (display and keyboard included) while still
respecting `boot.module_blacklist`. `boot.modules=none` loads no
optional drivers; built-in e1000 networking, ATA/AHCI disks, PS/2
input and the framebuffer keep working.

Networking is configured after autodetect. A module network driver
registers as `eth0` when the built-in e1000 is inactive, so the
configured interface name keeps working; DHCP then runs once on that
interface. When no interface is present, network setup is skipped
without waiting for DHCP timeouts.

## Desktop theme, wallpaper and font scale

The window manager reads `desktop.wallpaper`, `desktop.theme`
(`dark` or `light`) and `desktop.font_scale` (1, 2 or 3) from
`/etc/japos.conf`. `/etc/ui.conf` (`wallpaper=`, `theme=`,
`font_scale=`) is the fallback when a key is absent from
`/etc/japos.conf`, and `~/.config/ui.conf` overrides both, which is
where the desktop wallpaper cycler saves its choice. The light theme
recolours the taskbar, Start menu, window frames and title bars,
toast and the fallback gradient wallpaper. Font scale above 1
doubles the main chrome labels (desktop icons, taskbar, Start menu,
window titles, clock); the fixed chrome geometry does not grow, so
long labels are clipped and menu comments and the taskbar date are
hidden at the larger scale. Application content is not scaled.

## Testing

- Boot the ISO with no disk: GRUB counts down 3 seconds, the live
  desktop opens with the welcome window, and the serial log shows
  the autodetect summary, DHCP result and live session lines.
- Boot with an installed disk attached: the JapOS entry switch-roots
  and, with the shipped configuration, asks for login and then opens
  the desktop with the first-boot welcome once.
- Choose JapOS Live with an installed disk attached: the live
  desktop opens and the installed system is untouched.
- Choose JapOS Text: serial/graphical text login. Without a disk,
  log in as `live` with an empty password for a shell, or as root to
  run `jap-install`.
- Choose JapOS Installer: live desktop, welcome window, installer
  opens (or a terminal with `jap-install` instructions when no
  graphical installer is installed).
- Set `boot.modules=none`, a list such as `rtl8139`, and a blacklist
  entry in `/etc/japos.conf` and check the autodetect summary and
  `/tmp/japos-autodetect.log`.
- Set `desktop.theme=light` and `desktop.font_scale=2`, restart the
  desktop, and check the taskbar, menu and window titles.
