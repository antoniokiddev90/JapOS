# JapOS installer

JapOS 1.5 installs from the live system with two pieces that share
one backend:

- `/bin/jap-install` — the backend and text interface. It enumerates
  disks and partitions, prints an installation plan, optionally
  creates an MBR partition and formats ext2, copies the live system
  to the target, creates the user, and writes the installed
  configuration.
- `/usr/apps/installer` — the graphical wizard (desktop entry
  `share/applications/installer.desktop`, "Install JapOS"). It is a
  libgui app with pages for welcome, disk/partitions, user,
  language/desktop, profile, packages, summary with explicit
  confirmation, progress with the backend log, and a done/error
  page. It runs the backend as a child process; it never writes to
  a disk itself.

Both must run as root to install. In the live session that is the
`live` account (uid 0, see `docs/live.md`); on an installed system,
log in as root. The wizard still opens without root so the choices
can be reviewed, but it warns that the backend will refuse.

## Safety rules

- Nothing is formatted or erased without `--format ext2` **and** an
  explicit confirmation: typing `INSTALL` at the text prompt, typing
  `INSTALL` on the wizard summary page, or `--yes` for automation.
  The plan is always printed before anything is written, including
  with `--yes`.
- `--dry-run` (alias `--plan`) prints the same plan and writes
  nothing. It does not need root, although disk details may be
  unreadable without it.
- Dual boot preserves the other partitions: installing into an
  existing partition touches only that partition, and creating a
  partition uses only free space and a free MBR slot. The partition
  table entry write re-reads the MBR and refuses to overlap an
  existing partition or reuse a slot that is no longer free.
- Installing into an existing ext2 filesystem without formatting
  overwrites files with the same names and keeps everything else.
  This is the original `jap-install` behavior and is preserved for
  compatibility: a bare `jap-install` (optionally with `--device`,
  `--target`, `--switch`, `--force`) mounts an existing ext2 disk
  on `/mnt` and copies, with no prompt. Any new option switches to
  plan-plus-confirmation mode.
- The live account never reaches the installed system: a `live`
  entry in the copied `/etc/passwd` and `/etc/group` and a copied
  `/home/live` are removed from the target, and `live` is a
  reserved user name.
- Passwords are stored only as salted hashes (`docs/passwords.md`).
  `--password` is visible in the process list, so the wizard passes
  the password through a temporary file created with mode 0600 in
  `/tmp` and `--password-file`; the backend removes that file after
  reading it. Prefer `--password-file` in scripts too.

## Text interface

```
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

`--list-disks` prints one machine-readable line per disk,
partition and free-space region; the wizard parses exactly this
output, so the two interfaces cannot disagree about the hardware:

```
disk path=/dev/sda size=67108864 table=mbr fs=unknown
partition disk=/dev/sda number=1 path=/dev/sda1 size=66060288 offset=1048576 type=0x83 fs=ext2 bootable=yes type_name=Linux
free disk=/dev/sda size=33554432 offset=34603008 slot=2
```

Disks are enumerated from `/dev` (`sd*`, `hd*`, `vd*`, `nvme*`,
`mmcblk*`, including disks registered by loadable driver modules),
sizes come from `lseek` to the end of the device, and MBR and GPT
tables are parsed. The filesystem on each partition is detected by
magic: ext2/ext3/ext4, FAT, NTFS, ISO9660 and LUKS are recognized;
anything else is reported as `unknown` or `empty`.

### Disk actions

| Selection | Result |
| --- | --- |
| Existing ext2 disk or partition, no `--format` | Copy into it, keep other files |
| `--partition N --dual-boot` | Install into partition N, preserve the rest |
| `--partition N --dual-boot --format ext2` | Erase only partition N, format ext2 |
| `--dual-boot --format ext2` | Create a partition in the largest free gap (MBR), format ext2 |
| `--format ext2` on a whole disk | Erase the disk, write a new MBR with one Linux partition, format ext2 |
| Blank disk, `--format ext2` | Same: new MBR, one partition (the whole disk unless `--partition-size` is given) |

`--partition-size N` (MiB, at least 32) limits a created
partition; partitions are 1 MiB aligned. Creating GPT partitions
is not supported yet: on a GPT disk, select an existing partition
with `--partition N --dual-boot` (formatting it is allowed). The
kernel exposes partition devices `/dev/sda1` … `/dev/sda16` for
both MBR and GPT, with the correct offset and size, and `mount`
resolves the same names, so a second or later partition works as
the install target and as the `switch-root` device in `rc`.

Formatting is done by the backend itself in userland: a fresh
ext2 filesystem with 1 KiB blocks, 128-byte inodes, the filetype
feature, a `lost+found` directory and backup superblocks, sized
exactly to the partition. It is compatible with the JapOS ext2
driver and passes `e2fsck` on the host. The target must be at
least 32 MiB; a full desktop install wants 64 MiB or more.

### Profiles and packages

| Profile | System copied | Default packages | GUI boot default |
| --- | --- | --- | --- |
| `minimal` | Core system; desktop apps, GUI libraries/headers, icons, wallpapers and the toolchain are removed from the target | none | no |
| `desktop` | Full base system (default) | none | yes |
| `developer` | Full base system, toolchain and headers kept | `lua-5.3`, `zepto` | yes |
| `full` | Full base system | all 10 known packages | yes |

`--packages a,b,c` overrides the profile defaults (`--packages ""`
selects none). The known packages are `driver-base`, `hello`,
`japbasic`, `lua-5.3`, `sdl2-lib`, `server`, `ssh`, `term-games`,
`tinygl` and `zepto`; other valid names are accepted and recorded
for first boot. Selected packages are written to
`/etc/japos-packages.txt` on the target, one per line as
`name state`, where state is:

- `installed` — already installed in the live system, so it was
  copied with the rest of `/var/lib/pkg`;
- `cached` — a package tar was found in `/var/lib/pkg/cache` or
  `/usr/share/packages` and is present in the target cache;
- `pending` — not available locally; it needs network on first
  boot. The installer says so in the plan and in the final
  summary instead of pretending it was installed.

First boot (or any later session) installs the `cached` and
`pending` entries with `pkg install`, which verifies size and
SHA-256 against the index as usual. Note that `pkg install`
currently always downloads, so a cached tar still needs network
until `pkg` learns to install from its cache offline.

### User and configuration

`--username NAME` with `--password` or `--password-file` creates
the account on the target (or updates its password if it already
exists, for example `--username user`), with a home directory,
a `Desktop` folder when the graphical desktop boots, and `video`
group membership in that case. Without `--username`, the default
`user` account is kept. Passwordless accounts are never created.

The installed `/etc/japos.conf` is written key by key over the
copied file, preserving its comments (see `docs/config.md` for the
key reference and allowed values). The installer sets:

- `system.hostname`, `system.language` (lowercase code such as
  `en` or `pt-br`), `system.keyboard` (`us`, `pt-br` or `abnt2`),
  `system.shell=/bin/shell`, `system.default_user`,
  `system.gui_boot`, `system.live=no`, `system.first_boot=yes`,
  `system.profile`;
- `boot.modules=auto`, `boot.module_blacklist=`;
- `services.network=yes`, `services.dhcp=yes`,
  `services.ssh=no`, `services.server=no`,
  `network.interface=eth0`, `network.mode=dhcp` and empty static
  address fields;
- `desktop.theme` (`dark` or `light`), `desktop.wallpaper`,
  `desktop.font_scale` (1–3), `desktop.icon_size=64`, mirrored
  into `/etc/ui.conf` as `theme=`, `wallpaper=`, `font_scale=`
  and `icon_size=`;
- `users.allow_new`, `users.autologin` (`none`, or the default
  user with `--autologin yes`, or a named user);
- `power.idle_minutes=15`, `power.power_button=ask`.

It also writes `/etc/hostname`, puts the hostname on the
`127.0.0.1` line of `/etc/hosts`, the install marker
`/etc/japos-installed` (`root_device=`, `root_target=`,
`installed_from=`, `profile=`, `hostname=`, `default_user=`), the
first-boot marker `/etc/japos-first-boot`, and the `switch-root`
plus `udhcp eth0` lines at the top of both the target `etc/rc`
and the live `/etc/rc`, exactly as before. `--switch` switches
root into the installed system immediately.

## Graphical wizard

The wizard pages are: Welcome; Disk and partitions (whole disks,
existing partitions and free space with sizes, filesystem and a
dual-boot explanation, a format checkbox for partitions, and a
Refresh button); User and computer name (username, masked
password and confirmation, hostname); Language and desktop
(language, keyboard, theme and wallpaper pickers and the GUI-boot
toggle); Installation profile; Extra packages (checkboxes for
the 10 known packages); Summary with the destructive warning in
red and the type-`INSTALL` confirmation; Progress showing the
backend output live with a cancel button; and Done/Error, from
which a failed install can go back to the summary and retry
(noting that a format step that already ran cannot be undone).
Closing the window during installation is refused; cancel is the
explicit way to stop, and it warns the target may be incomplete.

Keyboard support: Tab moves between fields, Enter advances (and
confirms on the summary page), Esc goes back, and Up/Down change
the disk or profile selection.

If the window manager is not running, the app prints the text
fallback (`jap-install --list-disks`, then `jap-install --help`)
and exits.

## Integration notes

- Build: `userland/apps/installer.c` and the desktop entry are
  picked up by the existing Makefile and `mkinitrd.sh` wildcards;
  the app lands in `/usr/apps/installer`. No Makefile change is
  needed for this front.
- Kernel partition resolution: `/dev/sda1` through `/dev/sda16`
  resolve for both devfs open and `mount`, for MBR and GPT tables.
- Boot detection: init probes whole disks and partitions 1-16, so a
  dual-boot install on `/dev/sda2` is found at boot. This is covered
  by `tools/test_phase2.py`, including mounting the preserved first
  partition after booting the installed second partition.
- First boot: `system.first_boot=yes` and
  `/etc/japos-first-boot` mark the pending setup. Init installs the
  `cached`/`pending` entries from `/etc/japos-packages.txt` with
  `pkg install` once networking is up, and closing the first-boot
  welcome clears the key and removes the marker.
- `pkg` offline cache: teaching `pkg install` to reuse a
  verified tar already in `/var/lib/pkg/cache` would make
  `cached` packages installable without network on first boot.
