# JapOS 1.5

JapOS 1.5 is a complete x86_64 operating system written from scratch in C11 and
NASM assembly. It boots through GRUB using the Multiboot2 protocol, renders a
graphical text console on a linear framebuffer with an embedded 8x16 font,
and runs a multi-user userland with its own static libc, init, shell, text
editor, networking stack, native C toolchain and 42 standalone
command-line utilities.

New here? Read the [JapOS Handbook](docs/handbook/README.md) — installation,
live session, configuration, desktop, browser and JapSearch, packages,
drivers, development, SDK, apps, games, backup and updates, a command
reference and the honest limits. The handbook also ships inside the system at
`/usr/share/doc/handbook/` (Markdown, without screenshots).

## Features

- Multiboot2 boot with framebuffer request, serial debug log on COM1
- GDT with kernel/user segments and TSS, 256-entry IDT, remapped 8259 PIC,
  1 kHz PIT, real-hardware i8042 initialization for PS/2 keyboard and
  touchpad with US keymap, boot diagnostics and polling fallback
- Bitmap physical memory manager fed by the Multiboot2 memory map
- Four-level paging, identity-mapped kernel, per-process address spaces,
  copy-on-write fork, demand-grown user stack
- Slab/bump kernel heap with double-free detection
- Preemptive priority scheduler with aging and an idle task
- ELF64 static executable loading with argv, envp and auxv
- POSIX-style signals with user handlers and sigreturn trampoline
- AHCI SATA driver and ATA PIO fallback behind a common block layer
- Intel e1000 Ethernet driver with DMA descriptor rings and link reporting
- IPv4 network stack with Ethernet, ARP, ICMP, UDP, TCP, loopback,
  fragmentation and reassembly, retransmission, out-of-order TCP segments,
  listen/accept, shutdown and TIME_WAIT handling
- Socket system calls with poll, select, sendmsg, recvmsg, socket options,
  nonblocking operation and network interface ioctls
- Network diagnostics in /proc/net/dev, /proc/net/route, /proc/net/arp,
  /proc/net/tcp and /proc/net/udp
- VFS with mount points and symlink resolution
- TAR initrd root filesystem, procfs, devfs, tmpfs and a read/write ext2
  implementation with direct, single, double and triple indirect blocks,
  hard links and fast/block symlinks
- 98 system calls through int 0x80, including getrandom, supplementary
  groups and a message-oriented IPC subsystem with named services, channel
  pairs, poll integration and per-direction bounded queues
- PS/2 mouse/touchpad driver on IRQ12 with Synaptics/Elantech detection,
  IntelliMouse wheel support, absolute
  position tracking and structured events on /dev/mouse (root:video 0660),
  plus setuid/setgid file bits and supplementary groups at login
- Kernel ChaCha20 CSPRNG behind getrandom, /dev/random and /dev/urandom,
  seeded from RDSEED/RDRAND when available and from timing jitter
- Mbed TLS 3.6.8 port with TLS 1.2 and TLS 1.3, X.509 verification, SNI and
  ALPN, used under the Apache License 2.0
- Static libc with stdio, printf/scanf families, malloc, string, ctype,
  stdlib, unistd, dirent, signal, termios, time, sockets and DNS resolution
- init with /etc/rc execution, zombie reaping, login against /etc/passwd,
  installed-system detection and switch-root support
- Shell with pipes, redirections, background jobs, sequencing, conditional
  execution, variables, quoting, builtins and script execution
- Full-screen ANSI text editor with Ctrl+S to save and Ctrl+Q to quit
- VirtioGPU 2D driver (modern and transitional PCI transports,
  control/cursor virtqueues, no virgl) behind a DRM-like `/dev/gpu0`
  ioctl API (root:video 0660): dumb buffers, exclusive modeset master,
  page flip with fences and hardware cursor, with CPU framebuffer
  fallback when no device is present; see `docs/gpu.md`, `gpuinfo`
  and `gputest`
- Graphical desktop and window manager (`ui` builtin, `/bin/ui`) with
  wallpaper, .desktop icons, taskbar, start menu, rounded windows and a
  client graphics API over kernel IPC (`libgui`), plus the legacy
  full-screen `japos-ui` control center
- Network utilities: udhcp, ping, wget, ifconfig, nc and dnsd
- Loadable user-space drivers (`.jmod` modules): root-only `modctl`
  load/unload without rebooting, seven driver types (network, disk,
  filesystem, display, keyboard, pci, custom), manifest with SHA-256,
  dependencies and per-type capabilities enforced by the kernel, PCI
  claim, MMIO, port I/O, DMA and IRQ waiting for the driver process;
  30 in-tree modules in `/lib/modules` (`pci-core`, network
  `rtl8139`/`virtio-net`/`ne2k-pci`/`pcnet`/`e1000e`/`igb`/`r8169`,
  disk `virtio-blk`/`nvme`/`piix-ide`/`lsi-scsi`/`virtio-scsi`, USB
  `uhci`/`ehci`/`xhci`/`usb-storage`, read-only filesystems
  `fat32`/`exfat`/`iso9660`/`ext4-ro`, display
  `bochs-vga`/`qxl`/`vmware-svga`, keyboard
  `ps2-keyboard`/`usb-hid-keyboard`, custom
  `virtio-rng`/`serial16550`/`ac97`/`i6300esb-watchdog`), see
  `docs/drivers.md`
- Package manager (`pkg`): installs uncompressed .tar packages over
  HTTPS from the JapOS-repo GitHub Pages repository, verifying SHA-256
  against the repository index before installing
- Native C toolchain: chibicc C11 compiler (vendored, MIT) behind a
  `cc` driver, plus from-scratch JapOS x86-64 assembler (`as`) and static
  linker (`ld`), so C programs compile, assemble, link and run entirely
  inside JapOS against the installed headers and libc
- Live session: the ISO boots to a graphical desktop with a welcome
  window (Try JapOS / Install JapOS / Terminal) when no installed system
  is found; GRUB also offers JapOS Live, JapOS Text and JapOS Installer
  entries. Hardware drivers are auto-detected at boot by PCI ID and
  loaded as `.jmod` modules; see `docs/live.md`
- Graphical installer (`/usr/apps/installer`) and text backend
  (`jap-install`): real disks and partitions with sizes, dual boot into
  an existing partition or free space without touching other systems,
  user with salted password hash, hostname, language/keyboard,
  Minimal/Desktop/Developer/Full profiles, per-package selection,
  GUI-at-boot choice, explicit type-INSTALL confirmation before any
  formatting, progress and a guided first boot that installs the
  selected packages; see `docs/installer.md`
- Multicore SMP: ACPI MADT or MP-table discovery, AP boot, per-CPU
  LAPIC timers, reschedule and TLB-shootdown IPIs, load balancing across
  cores, and `/proc/cpuinfo`, `/proc/stat`, and `/proc/smp`; user work
  runs in parallel while kernel entry is serialized by a big kernel
  lock. See `docs/smp.md`
- USB hotplug on UHCI, EHCI, and xHCI: one BOT pendrive and one HID
  boot keyboard per controller can be removed and reinserted without
  restarting; removal fails filesystem I/O with `ENODEV` instead of
  hanging. See `docs/usb-hotplug.md`
- Audio mixer (`audiod`) over AC97 with per-client gain, master
  volume/mute applied to the mixed samples, `volume`, `mixer`, `aplay`,
  a documented `<sys/audio.h>` client API, the Sound and Power desktop
  app, and a null-sink fallback without hardware. Clean shutdown,
  poweroff, halt, and reboot sync filesystems first; see
  `docs/audio-power.md`
- Central configuration in `/etc/japos.conf` (boot modules, services,
  network, desktop theme/wallpaper/font, shell, users, power, GUI at
  boot) with the `japconf` tool to list, get, set, validate and apply
  settings; invalid values are refused without touching the file; see
  `docs/config.md`

## Build

Requirements: clang, ld.lld, llvm-ar, NASM, GRUB (grub-mkrescue), xorriso,
tar and make. QEMU is required to run the system.

Build the bootable ISO:

    make

This produces build/japos.iso. Individual targets are also available:

    make kernel
    make userland
    make initrd
    make iso
    make clean

## Run with networking

    make run

This starts QEMU with the ISO as CD-ROM, the serial console attached to the
terminal and an Intel e1000 adapter connected to QEMU user networking. The
graphical console is shown in the QEMU window when a display is available;
keyboard input works in both the window and the serial terminal.

During boot, init runs /etc/rc. The default rc starts with:

    udhcp eth0
    echo JapOS services started
    true

With QEMU user networking, DHCP normally assigns 10.0.2.15/24, gateway
10.0.2.2 and DNS server 10.0.2.3. The DHCP client also writes
/etc/resolv.conf and /etc/network.conf. If no adapter is present or DHCP
does not answer, boot continues to the login prompt after bounded retries.

Useful network commands after login:

    ifconfig eth0
    ping -c 4 10.0.2.2
    ping -c 4 localhost
    wget http://10.0.2.2:8000/file.txt
    wget -O - https://example.com/
    wget --ca-certificate=/root/ca.pem https://10.0.2.2:8443/file.txt
    nc -l 8080
    nc 10.0.2.2 8000
    nc --tls example.com 443
    nc --tls -l --cert /root/cert.pem --key /root/key.pem 8443
    dnsd 5353 japos.test=10.0.2.2

wget implements HTTP/1.1 and HTTPS GET requests, Host headers, explicit
ports, Content-Length bodies, chunked transfer encoding and common redirects
between http and https URLs. HTTPS uses Mbed TLS 3.6.8 with TLS 1.2 or
TLS 1.3, SNI, ALPN http/1.1 and certificate verification against
/etc/ssl/certs/ca-certificates.crt by default. Use --ca-certificate=file for
a private CA and --no-check-certificate only for testing. nc --tls is a TLS
client, and nc --tls -l with --cert and --key is a TLS server.

## Live session and installation

Booting the ISO opens the live desktop with a welcome window when no
installed system is found on disk. Choose Install JapOS to run the
graphical installer, or boot the JapOS Text GRUB entry for a text login
(live account `live` with an empty password, or root/root) and run
`jap-install` there. The installer shows real disks and partitions,
supports dual boot into an existing partition or free space, creates
your user, and only formats after you type INSTALL on the summary
screen. See `docs/live.md` and `docs/installer.md`.

The classic text flow still works. Start JapOS with an AHCI ext2 disk
(the Makefile creates build/disk.img as a 64 MiB ext2 filesystem when
it does not already exist):

    make run-disk

Log in as root and run:

    jap-install

jap-install detects /dev/sda or /dev/hda, mounts it on /mnt when needed,
copies the live TAR/initrd root filesystem to /mnt, creates the proc, dev,
tmp and mnt mount points, verifies the installed init, shell, account file,
network tools and rc file, and writes /mnt/etc/japos-installed. Runtime
contents under /proc, /dev, /tmp and /mnt are not copied into the installed
system.

It then edits both the installed /mnt/etc/rc and the live /etc/rc so they
begin with:

    switch-root /dev/sda /mnt
    udhcp eth0

The live TAR root is not deleted during installation. Reboot with the same
ISO and disk attached. PID 1 probes the disk, finds the install marker,
switches the root filesystem to the ext2 system on /mnt, executes the
installed /bin/init, runs the installed rc, configures networking with
udhcp and presents the login prompt from the installed root.

Explicit forms are also available:

    jap-install --device /dev/sda --target /mnt
    jap-install --switch
    switch-root /dev/sda /mnt

The --switch form installs and immediately switches to the installed root.
Manual ext2 use remains available:

    mount -t ext2 /dev/sda /mnt
    ls /mnt
    echo hello > /mnt/hello.txt
    cat /mnt/hello.txt
    umount /mnt

## Login

Two accounts are defined in /etc/passwd:

- root / root
- user / user

Passwords are stored in /etc/passwd as salted, iterated SHA-256
hashes (`sha256$10000$<salt-hex>$<hash-hex>`), verified in constant
time at login; legacy plaintext fields from older installs are still
accepted so existing systems keep logging in. Change a password with
`passwd`, which draws a fresh random salt. The SHA-256 code lives in
the libc (`<sha256.h>`) and is shared with the pkg package manager.
See `docs/passwords.md`.

After login the JapOS shell starts with the prompt `japos>`. Type `help`
for the list of builtins and programs. The editor is started with
`edit <file>`. When `system.gui_boot=yes` in `/etc/japos.conf` (the
default for Desktop/Developer/Full installs), login opens the
graphical desktop instead; the JapOS Text GRUB entry always forces a
text login. System-wide settings live in `/etc/japos.conf` and are
managed with `japconf list|get|set|validate|apply`; see
`docs/config.md`.

## Graphical desktop and window manager (ui)

Type `ui` in the shell to open the graphical desktop. `/bin/ui` is a
window manager that owns the display, the PS/2 mouse (`/dev/mouse`)
and the keyboard, and serves graphical apps over the kernel IPC service
named `ui`. It ships root:video mode 2755; apps run with the user's own
credentials and never touch the display or mouse directly. At startup
it tries the VirtioGPU path first: when `/dev/gpu0` reports a device
and the DRM-like master is free, the desktop uses the preferred GPU
mode (1280x800 with QEMU's default virtio-gpu-pci), double-buffered
scanout buffers, dirty-rectangle writes, page flips and the hardware
cursor. With no device, a busy master, `JAPOS_UI_FORCE_CPU=1`, or any
GPU failure, it falls back to the Multiboot2 framebuffer (`/dev/fb0`,
root:video 0660, blit ioctls in `<sys/fb.h>`, normally 1024x768) with
the same desktop and a software cursor. The chosen path is logged to
stderr, for example `ui: using VirtioGPU 1280x800 with hardware
cursor` or `ui: using framebuffer fallback 1024x768 (...)`.
`JAPOS_UI_STATS=1` prints presentation statistics on exit, and
`guibench` measures synchronized frames through libgui, with named
scenarios selected by `--scenario`: `commands` (the default drawing
load), `drag`, `menu`, `typing`, `scroll`, `image` and `surface`.

- **Desktop**: wallpaper, theme, font scale and icon size from the
  `desktop.*` keys in `/etc/japos.conf`, applied live by the running WM;
  the start-menu wallpaper switcher persists to `~/.config/ui.conf`, and
  the newer of the two files wins for appearance. Icons come from
  `/usr/share/applications/*.desktop` and `~/Desktop/*.desktop`
  (Name, Exec, Icon, Comment), with transparent vivid icons from
  `/usr/share/icons/` (`.png` or `.jpg` by base name), click to select,
  double-click or Enter to launch. Graphical apps live in `/usr/apps/`.
- **Taskbar and start menu**: start button with the app list, wallpaper
  switcher and exit; four workspace buttons plus an `All` window
  overview; one button per open window on the current workspace with
  focus/minimize/restore; clock and date. Alt+1 to Alt+4 switches
  workspace, Alt+Shift+1 to Alt+Shift+4 moves the focused window, and
  Alt+O opens the overview.
- **Windows**: rounded corners, soft shadow, translucent taskbar, menu
  and notifications, short fade/slide animations for open, minimize,
  restore, menu, workspace and notifications, title bar with icon,
  minimize and close buttons, drag by the title bar, click to focus,
  Alt+Tab to cycle, Esc closes the start menu or overview.
- **Notifications, clipboard and drag and drop**: libgui exposes
  `gui_notify`, shared text/file clipboard payloads transferred by memfd,
  and drag-and-drop events between supporting apps. Files, Notes and
  Terminal use them for copy/paste and dragging files or text.
  `docs/desktop.md` describes the desktop behavior and shortcuts.
- **Graphics API**: apps link `libgui` (`/usr/include/gui.h`,
  `/usr/lib/libgui.a`) and compile inside JapOS with
  `cc app.c -lgui -o app`. The API creates windows, draws primitives
  (rectangles, rounded rectangles, lines, circles, text, JPG/PNG
  images), provides WM-drawn buttons, text boxes and labels, and
  delivers mouse, keyboard, widget, focus and close events with
  `gui_poll_event` timeouts for games. Drawing calls are batched into
  single IPC messages automatically and flushed by `gui_present`,
  `gui_poll_event`, `gui_flush` or `gui_end_batch`; `gui_sync` waits
  until the WM has presented. `docs/gui-ipc.md` documents the
  typed IPC protocol and the API with a complete example; `guidemo`
  is a runnable demonstration. `docs/kernel-ipc.md` documents the IPC
  subsystem, mouse and video group underneath.
- **Apps**: graphical programs in `/usr/apps/`, launched from the
  desktop, the start menu, or a shell while `ui` is running. `settings`
  edits `/etc/japos.conf` through the configuration API with live desktop
  appearance changes; `software` searches, installs, removes and upgrades
  pkg packages with confirmation for destructive actions; `files`
  browses directories with create/copy/move/rename/delete, search,
  clipboard and drag and drop, and opens text in `notes` and images in
  `image_viewer`; `notes` is a multi-line text editor with save,
  clipboard and drops; `term` runs `/bin/shell` in a window with tabs,
  persistent history, scrollback search, clipboard and drops; `tasks`
  lists processes from `/proc` and can terminate them (pid 1, the window manager and itself
  are protected); `image_viewer` shows JPG/PNG images and steps
  through the folder; `documents` and `spreadsheet` are an office pair
  with real saved files, `calendar` and `contacts` keep persistent
  personal data, `music` plays WAV playlists through the audio stack,
  `pdfviewer` reads PDF pages with zoom, `mail` reads POP3 and sends
  SMTP mail for local or trusted servers, and `backup` creates verified
  user backups; `snake`, `tetris` and `pong` are complete
  keyboard/mouse games with score, pause and restart. The larger games
  ship as the separate `jap-games` package: a three level platformer, a
  TinyGL 3D racer, a tower defense and a village RPG. `jap-backup` and
  `jap-update` provide verified backup, restore and system updates with
  rollback. `docs/apps.md` describes all of them. Sources live in
  `userland/apps/`.
- **Legacy**: `japos-ui` is the earlier full-screen control center from
  pull request #1, kept as a standalone binary.

The desktop icons (transparent 64x64 PNG, vivid symbols with no
background tile) and wallpapers are generated artwork; replacing
the files in `/usr/share/icons/` and `/usr/share/wallpapers/`
(same base names, PNG or JPG) is enough to use different art.
The binary icon and wallpaper assets are generated, not stored in git:
`make placeholders` (or `python3 tools/make_placeholders.py`)
regenerates `share/icons/` and `share/wallpapers/`, and the initrd
build generates them automatically when they are missing. Pillow
produces the nicer artwork; without it the script falls back to
simple transparent PNG icons and gradient wallpapers using only the
Python standard library, and
without Python the desktop still runs with a gradient wallpaper and
drawn fallback icons.

## C toolchain (cc, chibicc, as, ld)

JapOS ships a native C toolchain. `cc` is the JapOS driver; it runs the
vendored chibicc C11 compiler (`/bin/chibicc`, MIT, unmodified upstream),
which emits x86-64 assembly text, then the JapOS assembler (`/bin/as`),
written from scratch for JapOS, which emits ELF64 relocatable objects, and
finally the JapOS static linker (`/bin/ld`), also written from scratch,
which links the objects with `/usr/lib/crt0.o` and `/usr/lib/libc.a` into a
static executable. Headers live in `/usr/include` (JapOS libc) and
`/bin/include` (chibicc's own headers). The toolchain is part of the
initrd and survives `jap-install` and switch-root, so the installed system
can compile too.

Compile and run a program inside JapOS:

    edit hello.c
    cc hello.c -o hello
    ./hello

A minimal hello.c:

    #include <stdio.h>
    int main(void) {
        printf("hello, JapOS %d\n", 42);
        return 7;
    }

More forms:

    cc -c hello.c -o hello.o     compile and assemble only
    cc -S hello.c -o hello.s     stop at assembly text
    cc main.c add.c -o prog      multi-file program
    as -o prog.o prog.s          assemble by hand
    ld -o prog /usr/lib/crt0.o prog.o /usr/lib/libc.a
    as --version
    ld --version

Undefined symbols are reported by name and no output file is created.
`userland/toolchain/README.md` documents the assembler and linker in
detail, and `userland/chibicc/ASSEMBLY.md` inventories the assembly
language the assembler accepts.

Toolchain limits: thread-local storage (`__thread`) assembles but the
linker rejects it with a clear error, because JapOS has no TLS runtime;
`--gc-sections` is accepted but does not garbage-collect sections; inline
assembly must use AT&T syntax, Intel syntax is not supported; long double
is the x87 80-bit type chibicc emits, with the matching libc support.

## Package manager (pkg)

`pkg` installs software from the JapOS package repository, hosted on
GitHub Pages at https://antoniokiddev90.github.io/JapOS-repo/ and
configured in `/etc/pkg.conf`. Packages are uncompressed ustar files
named `<name>-<version>.tar` containing `licenses/*.txt`, `bin/*`,
`lib/*`, `cfg/*`, `package.txt` and `version.txt`. They install to
`/usr/bin`, `/usr/lib`, `/etc/<package>` and
`/usr/share/licenses/<package>`; edited configuration files are
preserved on upgrade and remove. The repository `index.txt` lists
name, version, file, size, SHA-256, dependencies and description, and
`pkg` refuses to install anything whose SHA-256 does not match.

```
pkg update
pkg list
pkg search hello
pkg info hello
pkg install hello
hello
pkg upgrade
pkg remove hello
```

Downloads use the Mbed TLS stack with certificate verification, the
same as `wget`. When a package `.tar` is not served directly, `pkg` falls
back to a base64-encoded `<name>-<version>.tar.b64` and verifies the
decoded tar against the same SHA-256. Package SHA-256 checks use the libc SHA-256
implementation shared with login password hashing. Installed state lives in `/var/lib/pkg/`. Packages are
built on the host with `tools/mkpkg.py`; see `docs/pkg.md` for the
full package and index format.

## TinyGL and OpenGL-style rendering

TinyGL 0.4.1 by Fabrice Bellard (MIT) is vendored unmodified in
`userland/tinygl` and built as `/usr/lib/libTinyGL.a` with headers in
`/usr/include/GL/`. Rendering is software (CPU rasterizer, RGB565
color buffer); the JapOS backend accelerates the 2D path around it:
damage-tracked conversion to RGBA/XRGB8888, VirtioGPU double-buffered
page-flip presentation of the damaged rectangle when the process owns
the GPU master, damage-only image updates inside libgui windows, and
an identical framebuffer/CPU fallback when there is no VirtioGPU.
`libgui` hosts a TinyGL context in a window through `gui_gl_create` /
`gui_gl_swap_buffers` (link `-lgui -lTinyGL`), and `<tgl_japos.h>`
exposes fullscreen and offscreen surfaces without the window manager.
Run `gldemo` for a rotating textured, lit cube in a window, or
`gldemo --fullscreen --frames 120` without `ui` for the direct GPU or
framebuffer path; every run prints backend, fps, damage and
convert/present timings. The same library is available as the
`tinygl` pkg package. See `docs/tinygl.md`.

## SDL2

SDL 2.32.10, the last release of the real SDL2 line, is pinned as
the fixed SDL2 version and available as the `sdl2-lib` pkg package
under the zlib license. The port is minimal and honest: upstream
core, events, surfaces and the software renderer unmodified, with
JapOS glue for video and timer. Windows open through libgui when
the desktop is running; fullscreen or no window manager presents
directly through VirtioGPU page flips with framebuffer fallback.
Audio is a silent dummy, threads, joystick, haptics and OpenGL
windows fail with clear errors. Install with `pkg install sdl2-lib`,
run `sdldemo`, and compile programs inside JapOS with
`cc -I/usr/share/sdl2-lib/include app.c -lSDL2 -lgui -o app`.
See `docs/sdl2.md` for the support matrix.

## Browser

The `browser` pkg package is a graphical web browser on libgui with
its own HTML/CSS engine and JavaScript by QuickJS 2026-06-04 (MIT,
vendored unmodified in the package source). Tabs, bookmarks,
history, downloads, forms, images and desktop notifications,
clipboard and drag and drop are supported. HTTP and HTTPS verify
certificates through Mbed TLS, with redirects, cookies and a small
cache. Scripts run with memory and time limits so a bad page cannot
freeze the desktop. It targets real simple sites and documentation,
not heavy modern web apps: no flexbox or grid layout, web fonts,
video or WebGL. Install with `pkg install browser`, run `browser`,
or use the desktop Browser icon. It opens on JapSearch, the local
start page at `/usr/share/browser/japsearch.html` in the base system,
whose search goes to English Wikipedia; bookmarks and history are on
`about:home`. See `docs/browser.md` for the supported HTML, CSS and
DOM subset.

## Development

Development packages in the repository: GNU Make 4.4.1, zlib 1.4,
SQLite 3.55.0, ncurses 6.6, libpng 1.6.59, FreeType 2.15.0 and
Git 2.56.1 (local, git and ssh transports; no HTTPS transport), plus
zepto 1.1.0 as a light IDE (project sidebar, Ctrl+B/F5 build, error
list with jump to file and line) and jap-sdk 1.5.0 with `jap-lua`
(Lua 5.3 with a desktop `jap` module: windows, widgets, notifications,
clipboard, files, network, packages), `jap-new` app templates and
Lua/C examples. The base system adds the `jdb` debugger (breakpoints
by symbol, single-step, registers and memory; see
`docs/debugger.md`). A multi-file Make+zlib+SQLite project builds and
runs inside JapOS. See `docs/development.md`.

## Tests

Build first, then run the QEMU integration suite:

    make
    python3 tools/test_japos.py

Set JAPOS_GPU=1 to add a virtio-gpu-pci device to the suite boots and
run the full /dev/gpu0 tests; without it the suite verifies the
framebuffer fallback and reports the GPU tests as skipped.

The suite boots the ISO with AHCI ext2 storage and e1000 user networking.
It verifies DHCP configuration from rc, ifconfig, ARP, ICMP ping, TCP HTTP
downloads with Content-Length, chunked encoding and redirects, DNS over UDP
through the local dnsd utility, TCP and UDP servers, shell and editor
behavior, ext2 file operations, the native C toolchain (cc/chibicc/as/ld
compiling and running hello and multi-file programs, `cc -c`, and clear
undefined-symbol errors), IPC and mouse, the window manager and libgui
(guidemo window over IPC, screenshot), jap-install, a second boot that switches
root to the installed ext2 system, networking and compiling after
switch-root, host-side debugfs checks and a clean e2fsck run.

## Layout

- kernel/arch/x86_64: GDT, IDT, PIC, PIT, interrupt entry points
- kernel/boot: Multiboot2 entry and long-mode transition
- kernel/mm: physical memory, virtual memory, heap
- kernel/sched: tasks, scheduler, signals, ELF loader
- kernel/fs: VFS, ramfs/TAR, procfs, devfs, pipes, ext2
- kernel/drivers: serial, i8042, keyboard, mouse, PCI, AHCI, ATA, e1000,
  VirtioGPU, block layer, loadable module subsystem
- userland/jmod: libjmod driver library and SDK
- userland/drivers: loadable driver sources and manifests
- kernel/net: Ethernet, ARP, IPv4, ICMP, UDP, TCP and socket layer
- kernel/syscall: system call dispatch
- kernel/lib: string functions, kernel printf, framebuffer console, ChaCha20 CSPRNG
- userland/libc: static C library, crt0, sockets and resolver
- userland/init: PID 1, login, rc execution and switch-root probing
- userland/shell: command shell
- userland/utils: standalone utilities, including network and install tools
- userland/editor: full-screen text editor
- userland/mbedtls: vendored Mbed TLS 3.6.8, unmodified upstream files
- userland/tls: JapOS socket and entropy glue for Mbed TLS
- userland/chibicc: vendored chibicc C11 compiler, unmodified upstream files
- userland/toolchain: JapOS assembler (`as`), static linker (`ld`) and
  toolchain documentation
- userland/ui: graphical desktop and window manager (`/bin/ui`)
- userland/gui: libgui client library and the GUI IPC protocol header
- userland/apps: graphical apps installed in /usr/apps (files, notes,
  term, tasks, image_viewer, documents, spreadsheet, calendar,
  contacts, music, pdfviewer, mail, backup, snake, tetris, pong)
- userland/stb: vendored stb_image.h, unmodified upstream file
- share: desktop icons, wallpapers and .desktop entries for the initrd
- docs: i8042 real-hardware input, kernel IPC/mouse/video group, GUI IPC/API, VirtioGPU
  /dev/gpu0 API, pkg package format and loadable driver documentation;
  docs/handbook is the user handbook, also installed to
  /usr/share/doc/handbook in the initrd (Markdown only)
- fonts: embedded 8x16 bitmap font
- etc: passwd, group, motd, issue, rc, resolv.conf, hosts and the Mozilla
  root CA bundle in ssl/certs, copied into the initrd
- tools: QEMU integration test suite, placeholder artwork generator
  and the mkpkg package builder

## Current limits

- IPv4 only, with one Ethernet interface named eth0 plus loopback
- Basic TCP implementation intended for local and QEMU networking tests
- No DTLS, no TLS client-certificate requirement on the nc server, and the
  CA bundle is a static snapshot that must be refreshed for new roots
- Built-in accounts use well-known default passwords (root/root,
  user/user) with fixed documented salts; change them with `passwd`
  after installing
- Graphical desktop: VirtioGPU preferred mode or the 1024x768
  framebuffer fallback, windows up to 960x660 content, no window
  resizing yet; VirtioGPU is 2D only with synchronous presentation,
  CPU composition and no buffer mmap yet
- C toolchain: no TLS runtime (`__thread` is rejected at link time),
  `--gc-sections` accepted without real section garbage collection, and
  inline assembly in AT&T syntax only (no Intel syntax)

## Credits

- Antonio ([antoniokiddev90](https://github.com/antoniokiddev90)) is the
  primary author of JapOS.
- [Gabriel](https://github.com/gabriel04112013gg-tech) contributed the
  full-screen `japos-ui` control center and the shell `ui` builtin in
  pull request #1, and helped with the design direction of the
  graphical interface.

## License

JapOS is released under the MIT License. See the LICENSE file for details.

chibicc in userland/chibicc is used under the MIT License. Its upstream
license text is preserved in userland/chibicc/LICENSE.

stb_image in userland/stb is used under the MIT License; its license
text is preserved in userland/stb/stb_image.h and the NOTICE file.

TinyGL 0.4.1 in userland/tinygl is used under the MIT License. Its
upstream license text is preserved in userland/tinygl/LICENSE.

SDL 2.32.10 in the sdl2-lib package is used under the zlib License.
Its upstream license text is preserved in the package as
licenses/SDL.txt. See the NOTICE file.

Mbed TLS 3.6.8 in userland/mbedtls is used under the Apache License,
Version 2.0. Its upstream license text is preserved in
userland/mbedtls/LICENSE. The Mozilla root CA bundle is licensed under the
Mozilla Public License, Version 2.0. See the NOTICE file for third-party
attribution.
