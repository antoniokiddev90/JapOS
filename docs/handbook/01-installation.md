# Installation

JapOS 1.5 installs from the live system. Two interfaces share one
backend, so they can never disagree about your hardware:

- `/usr/apps/installer` — the graphical wizard ("Install JapOS" on
  the desktop and in the welcome window).
- `/bin/jap-install` — the backend and text interface.

Both must run as root to install. In the live session that is the
`live` account (uid 0); on an installed system, log in as root. The
wizard still opens without root so the choices can be reviewed, but
it warns that the backend will refuse.

Full specification: [`docs/installer.md`](../installer.md).

## Graphical wizard

![Installer welcome page](images/installer-welcome.png)

The wizard pages are: Welcome; Disk and partitions (whole disks,
existing partitions and free space with sizes and filesystem, a
dual-boot explanation, a format checkbox for partitions, and a
Refresh button); User and computer name (username, masked password
and confirmation, hostname); Language and desktop (language,
keyboard, theme and wallpaper pickers and the GUI-boot toggle);
Installation profile; Extra packages (checkboxes); Summary with the
destructive warning in red and the type-`INSTALL` confirmation;
Progress showing the backend output live with a cancel button; and
Done/Error, from which a failed install can go back to the summary
and retry.

![Choosing a disk or partition](images/installer-disk.png)

Keyboard support: Tab moves between fields, Enter advances (and
confirms on the summary page), Esc goes back, and Up/Down change the
disk or profile selection. Closing the window during installation is
refused; cancel is the explicit way to stop, and it warns the target
may be incomplete. If the window manager is not running, the app
prints the text fallback and exits.

![Summary page with the type-INSTALL confirmation](images/installer-summary.png)

## Safety rules

- Nothing is formatted or erased without an explicit confirmation:
  typing `INSTALL` at the text prompt, typing `INSTALL` on the
  wizard summary page, or `--yes` for automation. The plan is always
  printed before anything is written, including with `--yes`.
- `--dry-run` (alias `--plan`) prints the same plan and writes
  nothing. It does not need root.
- Dual boot preserves the other partitions: installing into an
  existing partition touches only that partition, and creating a
  partition uses only free space and a free MBR slot. The partition
  table write re-reads the MBR and refuses to overlap an existing
  partition or reuse a slot that is no longer free.
- Installing into an existing ext2 filesystem without formatting
  overwrites files with the same names and keeps everything else.
- The live account never reaches the installed system, and `live` is
  a reserved user name.
- Passwords are stored only as salted hashes (see
  [Configuration](03-configuration.md)). The wizard passes the
  password through a temporary file with mode 0600, never on the
  command line; prefer `--password-file` in scripts too.

## Text interface

```sh
jap-install --list-disks
jap-install --device /dev/sda --format ext2 --profile desktop --yes
jap-install --device /dev/sda --partition 2 --dual-boot
jap-install --device /dev/sda --dual-boot --format ext2 --partition-size 512
jap-install --device /dev/sda2 --dual-boot --format ext2 --dry-run
jap-install --device /dev/sda --format ext2 \
    --username antonio --password-file /tmp/pass \
    --hostname japos --language pt-br --keyboard abnt2 \
    --profile developer --packages lua-5.3,zepto,tinygl
```

`--list-disks` prints one machine-readable line per disk, partition
and free-space region; the wizard parses exactly this output. Disks
are enumerated from `/dev` (`sd*`, `hd*`, `vd*`, `nvme*`, `mmcblk*`,
including disks registered by loadable driver modules), MBR and GPT
tables are parsed, and the filesystem on each partition is detected
by magic (ext2/ext3/ext4, FAT, NTFS, ISO9660 and LUKS are
recognized; anything else is `unknown` or `empty`).

| Selection | Result |
| --- | --- |
| Existing ext2 disk or partition, no `--format` | Copy into it, keep other files |
| `--partition N --dual-boot` | Install into partition N, preserve the rest |
| `--partition N --dual-boot --format ext2` | Erase only partition N, format ext2 |
| `--dual-boot --format ext2` | Create a partition in the largest free gap (MBR), format ext2 |
| `--format ext2` on a whole disk | Erase the disk, write a new MBR with one Linux partition, format ext2 |

`--partition-size N` (MiB, at least 32) limits a created partition;
partitions are 1 MiB aligned. Creating GPT partitions is not
supported yet: on a GPT disk, select an existing partition with
`--partition N --dual-boot` (formatting it is allowed). The target
must be at least 32 MiB; a full desktop install wants 64 MiB or more.
Formatting is done by the backend itself: a fresh ext2 filesystem
with 1 KiB blocks that passes `e2fsck` on the host.

The classic bare form still works for compatibility: a bare
`jap-install` (optionally with `--device`, `--target`, `--switch`,
`--force`) mounts an existing ext2 disk on `/mnt` and copies, with
no prompt. Any new option switches to plan-plus-confirmation mode.
`--switch` switches root into the installed system immediately.

## Profiles and packages

| Profile | System copied | Default packages | GUI boot default |
| --- | --- | --- | --- |
| `minimal` | Core system; desktop apps, GUI libraries/headers, icons, wallpapers and the toolchain are removed from the target | none | no |
| `desktop` | Full base system (default) | none | yes |
| `developer` | Full base system, toolchain and headers kept | `lua-5.3`, `zepto` | yes |
| `full` | Full base system | all known packages | yes |

`--packages a,b,c` overrides the profile defaults (`--packages ""`
selects none). Selected packages are written to
`/etc/japos-packages.txt` on the target with a state of `installed`
(already in the live system, copied), `cached` (a package tar was
found locally) or `pending` (needs network on first boot — the
installer says so instead of pretending it was installed). First
boot installs the `cached` and `pending` entries with `pkg install`,
which verifies size and SHA-256 as usual. Note that `pkg install`
currently always downloads, so a cached tar still needs network
until `pkg` learns to install from its cache offline.

## User, configuration and first boot

`--username NAME` with `--password` or `--password-file` creates the
account on the target (or updates its password if it already
exists), with a home directory, a `Desktop` folder when the
graphical desktop boots, and `video` group membership in that case.
Without `--username`, the default `user` account is kept.
Passwordless accounts are never created.

The installer writes the installed `/etc/japos.conf` key by key,
preserving its comments: hostname, language, keyboard, shell,
default user, GUI boot, profile, boot modules, services, network,
desktop theme/wallpaper/font scale/icon size (mirrored into
`/etc/ui.conf`), autologin and power settings. It also writes
`/etc/hostname`, the install marker `/etc/japos-installed`, the
first-boot marker `/etc/japos-first-boot`, and the `switch-root`
plus `udhcp eth0` lines at the top of the target `etc/rc`.

![First boot welcome](images/first-boot.png)

On first boot the graphical session opens the welcome app in
first-boot mode once; closing it clears `system.first_boot` and
removes the marker. Init installs any pending packages from
`/etc/japos-packages.txt` once networking is up. Reboot with the
same ISO and disk attached: PID 1 probes the disk, finds the install
marker (whole disks and partitions 1–16, so a dual-boot install on
`/dev/sda2` is found), switch-roots into the installed ext2 system
and presents the login prompt from the installed root.
