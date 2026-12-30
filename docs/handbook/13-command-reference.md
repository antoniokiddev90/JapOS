# Command reference

Base commands live in `/bin` (plus `init`, `shell` and `edit`);
package programs install to `/usr/bin`. The default `PATH` is
`/bin:/usr/bin`. Type `help` in the shell for the builtin and
program list. Most commands accept `--help` or print usage on a
bad invocation.

## Shell

The JapOS shell supports pipes, redirections, background jobs,
sequencing, conditional execution, variables, quoting, builtins
and script execution. Builtins include `cd`, `help` and `ui`
(opens the graphical desktop). The full-screen ANSI text editor is
`edit <file>` (Ctrl+S save, Ctrl+Q quit).

## Files and text

| Command | What it does |
| --- | --- |
| `ls`, `cat`, `cp`, `mv`, `rm`, `mkdir`, `rmdir`, `ln`, `touch` | Everyday file operations |
| `find`, `grep`, `head`, `tail`, `wc` | Search and inspect files |
| `echo`, `true`, `false`, `clear`, `sleep`, `date` | Small utilities |
| `chmod`, `chown`, `id`, `whoami`, `pwd` | Permissions and identity |
| `df`, `free`, `ps`, `kill`, `uname`, `sync` | System state and process control |
| `mount`, `umount` | Mount filesystems (`mount -t fat32 /dev/usb0 /mnt` loads on demand; see [Drivers](07-drivers.md)) |
| `passwd`, `adduser` | Change passwords (salted hashes), create accounts |

## System

| Command | What it does |
| --- | --- |
| `japconf list\|get\|set\|validate\|apply\|reset\|defaults` | Central configuration; see [Configuration](03-configuration.md) |
| `jap-install` | Installer backend and text interface; see [Installation](01-installation.md) |
| `switch-root /dev/sda /mnt` | Switch root into an installed system |
| `modctl load\|unload\|list\|available\|info\|verify\|pack` | Loadable drivers; see [Drivers](07-drivers.md) |
| `pkg update\|list\|search\|info\|install\|remove\|upgrade` | Package manager; see [Packages](06-packages.md) |
| `jap-backup create\|list\|verify\|show\|restore\|restore-file` | Verified user backups |
| `jap-update check\|apply\|rollback\|snapshots\|prune\|history\|status` | Package updates with rollback |
| `power status\|button\|shutdown\|poweroff\|reboot\|halt` | Power actions (sync first, confirm unless `--yes`) |
| `shutdown`, `poweroff`, `reboot` | Standalone power commands |
| `audiod`, `volume`, `mixer`, `aplay` | Audio mixer and playback; see [Drivers](07-drivers.md) |
| `ui`, `japos-ui` | Graphical desktop; legacy full-screen control center |
| `gpuinfo`, `gputest`, `guidemo`, `guibench`, `gldemo`, `dispdraw`, `smpbench`, `ipctest` | GPU, GUI and subsystem demos and diagnostics |

## Network

| Command | What it does |
| --- | --- |
| `udhcp eth0` (also `udhcpc`) | DHCP client; writes `/etc/resolv.conf` and `/etc/network.conf` |
| `ifconfig eth0` | Interface state and addressing |
| `ping -c 4 10.0.2.2` | ICMP echo |
| `wget URL`, `wget -O - https://example.com/` | HTTP/1.1 and HTTPS GET with redirects, chunked encoding and certificate verification (`--ca-certificate=file`, `--no-check-certificate` for testing only) |
| `nc -l 8080`, `nc host port`, `nc --tls host 443` | TCP client/server; `--tls -l --cert/--key` is a TLS server |
| `dnsd 5353 japos.test=10.0.2.2` | Small DNS server for local names |

Diagnostics live in `/proc/net/dev`, `/proc/net/route`,
`/proc/net/arp`, `/proc/net/tcp` and `/proc/net/udp`; CPU and SMP
state in `/proc/cpuinfo`, `/proc/stat` and `/proc/smp`; loaded
modules in `/proc/modules`.

## Development

| Command | What it does |
| --- | --- |
| `cc hello.c -o hello` | Native C compiler driver (chibicc + JapOS `as` + `ld`) |
| `chibicc`, `as`, `ld` | Compiler, assembler and linker stages (`as --version`, `ld --version`) |
| `jdb ./hello` | Debugger: `break`, `run`, `continue`, `step`, `regs`, `mem` |
| `modctl pack ...` | Pack a `.jmod` driver inside JapOS |

Package commands: `make`, `git`, `sqlite3`, `minigzip`, `lua`,
`japbasic`, `zepto`, `jap-lua`, `jap-new`, `browser`, `ssh`,
`server`, `hello`, `sdldemo`, `term-games`, `jap-games` and the
individual `jap-platformer`, `jap-racer`, `jap-defense`, `jap-rpg`.
See [Packages](06-packages.md), [Development](08-development.md)
and [SDK: Lua and C](09-sdk-lua-c.md).

## Desktop apps

In `/usr/apps`: `welcome`, `installer`, `files`, `notes`, `term`,
`tasks`, `image_viewer`, `documents`, `spreadsheet`, `calendar`,
`contacts`, `music`, `pdfviewer`, `mail`, `backup`, `settings`,
`software`, `sound`, `snake`, `tetris`, `pong`. They launch from
the desktop, the start menu, or a shell while `ui` is running, and
several have headless modes (`--cat`, `--eval`, `--list`, `--dump`,
`--check`) documented in [Apps](10-apps.md).
