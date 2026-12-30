# Live session

Booting the install media with no installed system found opens the
live desktop: a graphical session that never switch-roots and never
writes to disk, so you can try JapOS, run the installer, or use a
terminal without touching the machine. Full specification:
[`docs/live.md`](../live.md).

![Live session welcome window](images/live-welcome.png)

## GRUB entries

GRUB waits 3 seconds and then boots the first entry.

| Entry | Behaviour |
| --- | --- |
| JapOS | Installed system if one is found on disk, otherwise the live desktop |
| JapOS Live | Live desktop, even when an installed system exists |
| JapOS Text | Text login; the installed system if present, otherwise a live text session where `jap-install` can be run as root |
| JapOS Installer | Live desktop with the welcome window opening the installer |

The entries pass `jap.mode` and `jap.gui` tokens on the kernel
command line; init reads them from `/proc/cmdline`. The JapOS Text
entry always forces text, and the Live and Installer entries always
open the live desktop even when `system.gui_boot=no`.

## The live account

The live session autologins the `live` account, whose home is
`/tmp/live-home` in memory (a `/home/live` skeleton also ships in
the initrd as a fallback). The account has an empty password and
administrator (uid 0) rights, because there is no sudo in JapOS and
the installer needs root; this is safe only because the session is
ephemeral and nothing persists. In text mode the same account can be
used at the login prompt: user `live`, empty password. The live
account does not exist on an installed system, and the installer
removes it from the target.

The desktop opens with the welcome app showing **Try JapOS**,
**Install JapOS** and **Terminal**:

- Try JapOS closes the welcome window and leaves the desktop.
- Install JapOS launches the graphical installer (or a terminal with
  `jap-install` instructions when no graphical installer is present).
- Terminal opens the terminal app.

Exiting the window manager returns to the text login prompt;
logging in as `live` again reopens the desktop and welcome. Nothing
is erased by exiting the desktop. If the graphical desktop cannot
start (no framebuffer, no mouse, window manager failure), init
prints a message and falls back to the text login.

## Boot flow and driver autodetect

1. Init mounts `/proc`, `/dev` and `/tmp`, reads the command line
   and `/etc/japos.conf`, and logs the boot mode.
2. Driver autodetect runs, so disk drivers for controllers the
   kernel does not drive itself are loaded before the
   installed-system probe.
3. Unless live or installer mode was forced, init probes the disks
   for an ext2 root with the install marker and switch-roots into
   it.
4. Init applies the hostname, configures networking, starts enabled
   services, and runs `/etc/rc`.
5. The session starts: live autologin, configured autologin, or the
   text login prompt.

With `boot.modules=auto` (the default), init probes the `.jmod`
manifests in `/usr/lib/modules` and `/lib/modules` and loads the
drivers whose hardware is present: disk, network, custom and
PCI/USB host drivers, then `usb-storage` when a USB host controller
loaded. A refusal (device absent, already claimed, owned by a
built-in driver) is treated as "not present", never as a boot
failure. Full output is appended to `/tmp/japos-autodetect.log`; the
console shows one summary line.

Auto mode deliberately does not load display drivers (the built-in
framebuffer/VirtioGPU path owns the screen), keyboard drivers (the
built-in PS/2 keyboard owns input), filesystem drivers (loaded on
demand by `mount`), `piix-ide` (the built-in ATA driver owns the
IDE controller), the watchdog (never armed implicitly) or
`pci-core` directly (it loads as a dependency). Any of those can
still be loaded explicitly with `modctl load`, or listed in
`boot.modules=<list>`. `boot.modules=none` loads no optional
drivers; built-in e1000 networking, ATA/AHCI disks, PS/2 input and
the framebuffer keep working. See [Drivers](07-drivers.md).

Networking is configured after autodetect. A module network driver
registers as `eth0` when the built-in e1000 is inactive, so DHCP
then runs once on that interface. When no interface is present,
network setup is skipped without waiting for DHCP timeouts. With
QEMU user networking, DHCP normally assigns 10.0.2.15/24, gateway
10.0.2.2 and DNS server 10.0.2.3.

## Installed system, briefly

- `system.gui_boot=yes` opens the graphical desktop after login;
  `no` boots to a text login and a shell.
- `users.autologin=<name>` logs that account in at boot without a
  password prompt (never root, and only once).
- `system.default_user` is offered at the login prompt; pressing
  Enter accepts it.
- `users.allow_new=no` removes the `new` account creation option
  from the login prompt.

These keys are covered in [Configuration](03-configuration.md).
