# JapOS 1.5 Handbook

JapOS 1.5 is a complete x86_64 operating system written from scratch in
C11 and NASM assembly. It boots through GRUB using the Multiboot2
protocol, runs a multi-user userland with its own static libc, init,
shell, graphical desktop, networking stack, native C toolchain and
package manager, and installs to a real ext2 disk partition.

This handbook is the user-facing guide. It summarizes the detailed
technical documents in [`docs/`](../) and links to them for the full
specifications; where this handbook and a technical document disagree,
the technical document wins. The handbook is also shipped inside the
system at `/usr/share/doc/handbook/` (Markdown only, without the
screenshots, to keep the initrd small), so it can be read offline with
`cat`, `edit` or any text tool.

![The JapOS desktop](images/desktop-menu.png)

## Chapters

1. [Installation](01-installation.md) — graphical wizard, text
   installer, dual boot, profiles and first boot.
2. [Live session](02-live-session.md) — trying JapOS without
   installing, GRUB entries and driver autodetect.
3. [Configuration](03-configuration.md) — `/etc/japos.conf`,
   `japconf`, users, passwords and services.
4. [Desktop](04-desktop.md) — window manager, workspaces,
   notifications, clipboard, Settings and Software center.
5. [Browser and JapSearch](05-browser-japsearch.md) — the graphical
   web browser, its start page and its honest limits.
6. [Packages](06-packages.md) — `pkg`, the repository and the full
   list of 20 packages in release 1.5.
7. [Drivers](07-drivers.md) — loadable `.jmod` drivers, `modctl`,
   GPU, USB hotplug, audio and power.
8. [Development](08-development.md) — native C toolchain, debugger
   and development packages.
9. [SDK: Lua and C](09-sdk-lua-c.md) — `jap-sdk`, `jap-lua`,
   `jap-new`, libgui, TinyGL and SDL2.
10. [Apps](10-apps.md) — documents, spreadsheet, calendar, contacts,
    music, PDF viewer, mail and the base desktop apps.
11. [Games](11-games.md) — base games, `term-games` and `jap-games`.
12. [Backup and updates](12-backup-update.md) — `jap-backup`,
    `jap-update`, snapshots and rollback.
13. [Command reference](13-command-reference.md) — every base
    command in one table.
14. [Honest limits](14-honest-limits.md) — what JapOS does not do
    yet, stated plainly.

## Quick start

Build on a Linux host (clang, ld.lld, llvm-ar, NASM, GRUB, xorriso,
tar, make; QEMU to run):

```sh
make            # produces build/japos.iso
make run        # QEMU, ISO as CD-ROM, e1000 user networking
```

Booting the ISO with no installed system opens the live desktop with
a welcome window: **Try JapOS**, **Install JapOS** or **Terminal**.
Default accounts on an installed system are `root`/`root` and
`user`/`user`; change them with `passwd` after installing (see
[Configuration](03-configuration.md)).

## Where things live

| Path | Contents |
| --- | --- |
| `/bin` | Base commands, init, shell, toolchain |
| `/usr/apps` | Graphical desktop apps |
| `/usr/bin` | Programs installed by `pkg` |
| `/usr/lib`, `/usr/include` | Libraries and headers |
| `/usr/share/doc/handbook` | This handbook (Markdown) |
| `/usr/share/licenses/<pkg>` | License texts of installed packages |
| `/etc/japos.conf` | Central system configuration |
| `/etc/pkg.conf` | Package repository configuration |
| `/var/lib/pkg` | Package manager state |
| `/lib/modules`, `/usr/lib/modules` | Loadable `.jmod` drivers |

## Credits and license

JapOS is released under the MIT License. Gabriel
(https://github.com/gabriel04112013gg-tech) contributed the
full-screen `japos-ui` control center and the shell `ui` builtin in
pull request #1, and helped with the design direction of the
graphical interface. Third-party components (Mbed TLS, chibicc,
TinyGL, SDL2, QuickJS, Lua and the other package ports) keep their
own licenses; see `NOTICE` in the source tree and
`/usr/share/licenses/` for installed packages.
