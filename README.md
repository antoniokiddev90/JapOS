# JapOS

JapOS is a complete x86_64 operating system written from scratch in C11 and
NASM assembly. It boots through GRUB using the Multiboot2 protocol, renders a
graphical text console on a linear framebuffer with an embedded 8x16 font,
and runs a multi-user userland with its own static libc, init, shell, text
editor, networking stack, native C toolchain and 42 standalone
command-line utilities.

## Features

- Multiboot2 boot with framebuffer request, serial debug log on COM1
- GDT with kernel/user segments and TSS, 256-entry IDT, remapped 8259 PIC,
  1 kHz PIT, PS/2 keyboard with US keymap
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
- 90 system calls through int 0x80, including getrandom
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
- Full-screen graphical control center (`japos-ui`) on the framebuffer with
  menu, live system/process/network/mount views and launcher (`ui` builtin)
- Network utilities: udhcp, ping, wget, ifconfig, nc and dnsd
- Native C toolchain: chibicc C11 compiler (vendored, MIT) behind a
  `cc` driver, plus from-scratch JapOS x86-64 assembler (`as`) and static
  linker (`ld`), so C programs compile, assemble, link and run entirely
  inside JapOS against the installed headers and libc
- jap-install copies the live TAR/initrd system to an ext2 disk mounted on
  /mnt, writes an install marker and edits /etc/rc for switch-root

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

## Install to an ext2 disk

Start JapOS with an AHCI ext2 disk. The Makefile creates build/disk.img as
a 64 MiB ext2 filesystem when it does not already exist:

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

After login the JapOS shell starts with the prompt `japos>`. Type `help`
for the list of builtins and programs. The editor is started with
`edit <file>`.

## Graphical interface (japos-ui)

Type `ui` (or `japos-ui`) in the shell to open a full-screen control center
rendered directly on the linear framebuffer console, using only the ANSI
sequences already implemented by the kernel (no kernel changes required).

- **Menu**: Shell, Text Editor, System Overview, Processes, Network,
  Filesystems and Help & Keys
- **Status bar**: always-visible clock, memory meter, process count, uptime
  and active view, refreshed automatically every 2 seconds
- **Navigation**: `Up`/`Down` (or `j`/`k`), digits `1`-`7`, `Enter` to open,
  `R` to refresh, `?`/`F1` for integrated help, `PgUp`/`PgDn` to scroll help,
  `Q` or `Esc` to exit
- **Live data**: `/proc/meminfo`, `/proc/cpuinfo`, `/proc/uptime`,
  `/proc/stat`, `/proc/net/*` and `/proc/mounts`

The interface restores the terminal mode on exit and before launching child
programs such as `shell` and `edit`.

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

## Tests

Build first, then run the QEMU integration suite:

    make
    python3 tools/test_japos.py

The suite boots the ISO with AHCI ext2 storage and e1000 user networking.
It verifies DHCP configuration from rc, ifconfig, ARP, ICMP ping, TCP HTTP
downloads with Content-Length, chunked encoding and redirects, DNS over UDP
through the local dnsd utility, TCP and UDP servers, shell and editor
behavior, ext2 file operations, the native C toolchain (cc/chibicc/as/ld
compiling and running hello and multi-file programs, `cc -c`, and clear
undefined-symbol errors), jap-install, a second boot that switches
root to the installed ext2 system, networking and compiling after
switch-root, host-side debugfs checks and a clean e2fsck run.

## Layout

- kernel/arch/x86_64: GDT, IDT, PIC, PIT, interrupt entry points
- kernel/boot: Multiboot2 entry and long-mode transition
- kernel/mm: physical memory, virtual memory, heap
- kernel/sched: tasks, scheduler, signals, ELF loader
- kernel/fs: VFS, ramfs/TAR, procfs, devfs, pipes, ext2
- kernel/drivers: serial, keyboard, PCI, AHCI, ATA, e1000, block layer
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
- fonts: embedded 8x16 bitmap font
- etc: passwd, group, motd, issue, rc, resolv.conf, hosts and the Mozilla
  root CA bundle in ssl/certs, copied into the initrd
- tools: QEMU integration test suite

## Current limits

- IPv4 only, with one Ethernet interface named eth0 plus loopback
- Basic TCP implementation intended for local and QEMU networking tests
- No DTLS, no TLS client-certificate requirement on the nc server, and the
  CA bundle is a static snapshot that must be refreshed for new roots
- Plaintext passwords in /etc/passwd for the test accounts
- C toolchain: no TLS runtime (`__thread` is rejected at link time),
  `--gc-sections` accepted without real section garbage collection, and
  inline assembly in AT&T syntax only (no Intel syntax)

## License

JapOS is released under the MIT License. See the LICENSE file for details.

chibicc in userland/chibicc is used under the MIT License. Its upstream
license text is preserved in userland/chibicc/LICENSE.

Mbed TLS 3.6.8 in userland/mbedtls is used under the Apache License,
Version 2.0. Its upstream license text is preserved in
userland/mbedtls/LICENSE. The Mozilla root CA bundle is licensed under the
Mozilla Public License, Version 2.0. See the NOTICE file for third-party
attribution.
