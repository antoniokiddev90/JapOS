# Honest limits

JapOS 1.5 is a real, usable system, and it is also a from-scratch
hobby-scale operating system. This chapter states the limits
plainly so nobody discovers them the hard way. The technical
documents in [`docs/`](../) carry the per-subsystem details.

## System and networking

- IPv4 only, with one active Ethernet interface (`eth0`) plus
  loopback. Extra network modules register but do not route yet.
- The TCP implementation is basic, intended for local and QEMU
  networking; it handles retransmission, out-of-order segments,
  listen/accept, shutdown and TIME_WAIT, but it is not a
  high-performance stack.
- No DTLS, no TLS client-certificate requirement on the `nc`
  server, and the CA bundle is a static snapshot that must be
  refreshed for new roots.
- Built-in accounts use well-known default passwords (`root`/`root`,
  `user`/`user`) with fixed documented salts; change them with
  `passwd` after installing. There is no sudo.
- The live account is root with an empty password by design; it is
  safe only because the live session is ephemeral and never writes
  to disk. Do not expose a live session to a network you do not
  trust.
- File timestamps have one-second resolution.

## Desktop and graphics

- VirtioGPU is 2D only (no virgl/3D), with synchronous
  presentation, CPU composition and no buffer mmap yet. The
  framebuffer fallback is normally 1024x768.
- Windows are not resizable yet; content is up to 960x660. Font
  scale above 1 clips long chrome labels, and application content
  is not scaled.
- The Terminal runs the shell over pipes, not a pty, so full-screen
  character-at-a-time programs remain limited there; use the text
  console for those.
- Only English UI text ships; other `system.language` codes fall
  back to English, and non-`us` keyboard layouts may be partial.

## Browser

No CSS flexbox or grid layout, positioning, web fonts, canvas,
video, WebGL, service workers, most browser APIs or heavy modern
web applications. Fetches are synchronous, so a slow server pauses
the browser window. Scripts are capped (32 MiB memory, 512 KiB
stack, 2 second deadline). It targets real simple sites and
documentation. See [Browser and JapSearch](05-browser-japsearch.md).

## Drivers and hardware

- Filesystem modules are read-only, one active volume per module;
  writes fail with `EROFS`. No ATAPI, so a QEMU CD-ROM does not
  appear in `/dev`.
- Disk modules register one disk each and the kernel forwards one
  sector per request. DMA is capped at 4 MiB per module and MMIO
  BARs must be below 4 GiB.
- Display modules present synchronously in 4 KiB tiles at a fixed
  1024x768 mode. The `qxl` driver uses the VGA/Bochs dispi
  compatibility interface, not native QXL surfaces.
- USB: one BOT pendrive and one HID keyboard per controller, no hub
  support. Removing a mounted pendrive makes further filesystem
  I/O fail with `ENODEV`; unmount before replugging.
- No module signing; root loading a module is the trust decision.
- SMP runs user work in parallel while kernel entry is serialized
  by a big kernel lock, so kernel-heavy workloads do not scale
  linearly.
- Audio is AC97 or a silent null sink; there is no capture path for
  applications beyond mixer diagnostics.

## Installer and packages

- Creating GPT partitions is not supported; on a GPT disk, select
  an existing partition for dual boot. New partitions are MBR.
- `pkg install` always downloads, so a cached package tar still
  needs network on first boot until offline cache install exists.
- There is no in-place base-system upgrade tool; reinstall without
  formatting (or restore a backup) is the supported path. See
  [Backup and updates](12-backup-update.md).
- Package limits: 64 MiB per package, 32 MiB per file, 4096 files.

## Development

- The native toolchain has no TLS runtime (`__thread` is rejected
  at link time), `--gc-sections` does not garbage-collect, and
  inline assembly is AT&T syntax only.
- Git has no HTTPS transport, no Perl/Python helpers and no
  iconv/gettext. SQLite has no WAL, no loadable extensions and no
  threads. ncurses is narrow-char only. FreeType has no
  PNG/HarfBuzz/Brotli/bzip2 compiled in, and compiling against its
  full headers in the guest is slow under emulation.
- `jap-lua` HTTP is http only, with no dlopen for C modules.
- SDL2 audio is a silent dummy; threads, joystick, haptics and
  OpenGL windows fail with clear errors. Compiling SDL2 itself in
  the guest is not viable; cross-compile on the host.
- The mail app has no TLS and stores its password in a local 0600
  config; use it only with a local or trusted server. The PDF
  viewer does not support encrypted files, object/xref streams,
  images or embedded font glyphs, and says so instead of guessing.
