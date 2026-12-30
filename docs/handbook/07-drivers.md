# Drivers

JapOS drivers are loadable modules (`.jmod`) that run as isolated
user-space processes, in the spirit of Linux kernel modules but
without running driver code in the kernel. A module is loaded and
unloaded at runtime with `modctl`; no reboot is needed for a device
or interface to appear or disappear. Only root can load or unload a
module. Full specification: [`docs/drivers.md`](../drivers.md).

Built-in drivers cover the common virtual hardware: Intel e1000
Ethernet, AHCI SATA with ATA PIO fallback, PS/2 keyboard and mouse,
the Multiboot2 framebuffer and VirtioGPU 2D. Everything else is a
module. 30 modules ship in `/lib/modules`, and the `driver-base`
package installs the same 30 to `/usr/lib/modules`, which is
searched first — so a package module overrides the base copy, and
removing the package leaves the base modules working.

## modctl

```sh
modctl load rtl8139     # also: insmod; name or path
modctl list             # also: lsmod, loaded modules
modctl available        # installed modules, merged search path
modctl info rtl8139
modctl unload rtl8139   # also: rmmod
modctl verify file.jmod
modctl pack --name NAME --type TYPE --caps CAPS -o OUT.jmod DRIVER.elf
```

Loading resolves dependencies by name and loads them first.
Unloading is refused while a loaded module depends on the target.
Unload sends SIGTERM to the driver process, which shuts its
hardware down and exits; the kernel then deregisters the interface
and releases the PCI claim, IRQ, DMA buffers and MMIO mappings. If
the driver process is killed or crashes, the same cleanup happens
and the system keeps running. `/proc/modules` shows loaded modules.

Validation happens before anything runs: bad magic, bad layout,
SHA-256 mismatch, unknown type or capability, a capability the type
may not hold, a missing dependency, a dependency cycle, an
already-loaded name, or a PCI device that is absent, already
claimed or owned by a built-in driver all refuse the load with no
side effects. There is no module signing; root loading a module is
the trust decision, and the SHA-256 protects integrity of the file,
not origin.

At boot, `boot.modules=auto` loads the drivers whose hardware is
present (see [Live session](02-live-session.md)); an explicit list
loads exactly those modules, and `boot.module_blacklist` excludes
modules in every mode.

## The seven driver types

There are exactly seven types, and no others:

| Type | Registers | In-tree examples |
| --- | --- | --- |
| `network` | a network interface | `rtl8139`, `virtio-net`, `ne2k-pci`, `pcnet`, `e1000e`, `igb`, `r8169` |
| `disk` | a block device in `/dev` | `virtio-blk`, `nvme`, `piix-ide`, `lsi-scsi`, `virtio-scsi`, `usb-storage` |
| `filesystem` | a filesystem type for `mount -t` | `fat32`, `exfat`, `iso9660`, `ext4-ro` (all read-only) |
| `display` | a display mode | `bochs-vga`, `qxl`, `vmware-svga` |
| `keyboard` | an input source | `ps2-keyboard`, `usb-hid-keyboard` |
| `pci` | a PCI bus provider | `pci-core`, `uhci`, `ehci`, `xhci` |
| `custom` | a character device `/dev/<name>` | `virtio-rng` (`/dev/hwrng`), `serial16550` (`/dev/ttys1`), `ac97` (`/dev/ac97`), `i6300esb-watchdog` (`/dev/watchdog`) |

Capabilities are declared in the module manifest, checked against
the type by the kernel, and enforced on every call: PCI config of
the claimed device only, MMIO BAR mapping, port I/O inside the
claimed range, DMA buffers (4 MiB per module), IRQ waiting with the
line masked until the driver waits again, and one interface
capability per type. A PCI device can be claimed by exactly one
module; devices owned by built-in drivers (e1000, AHCI, VirtioGPU)
cannot be claimed. Requests time out after 5 seconds, so a hung
driver returns `ETIMEDOUT` instead of hanging the system; a dead
driver deregisters everything and pending requests fail with
`ENODEV`.

Filesystem modules are read-only and mount real block devices, for
example `modctl load fat32` then `mount -t fat32 /dev/usb0 /mnt` on
a pendrive, or `mount -t iso9660 /dev/vblk0 /mnt` on an ISO image
attached as a disk. Writes fail with `EROFS`. There is no ATAPI
support yet, so a QEMU CD-ROM does not appear in `/dev`.

Writing a driver: link against `libjmod` (`<sys/jmod.h>`,
`/usr/lib/libjmod.a`), implement `jmod_driver_main`, register the
interface, call `jmod_ready`, and pack with `modctl pack` (or
`tools/mkjmod.py` on the host). The full ABI, manifest format and a
complete example are in [`docs/drivers.md`](../drivers.md).

## GPU: VirtioGPU and /dev/gpu0

The VirtioGPU 2D driver (modern and transitional PCI transports,
control/cursor virtqueues, no virgl) sits behind a DRM-like
`/dev/gpu0` ioctl API (root:video 0660): dumb buffers, exclusive
modeset master, page flip with fences and hardware cursor. The
desktop, TinyGL and SDL2 all use it when present and fall back to
the CPU framebuffer with the same features when it is not.
`gpuinfo` reports the device and `gputest` exercises it. The driver
is 2D only with synchronous presentation, CPU composition and no
buffer mmap yet. See [`docs/gpu.md`](../gpu.md).

## USB hotplug

USB hotplug works on UHCI, EHCI and xHCI: one BOT pendrive and one
HID boot keyboard per controller can be removed and reinserted
without restarting, with generation checks so stale requests cannot
reach a replacement device. Removal fails filesystem I/O with
`ENODEV` instead of hanging — unmount before replugging. There is
no hub support. Hotplug events post desktop notifications when the
window manager is running. See
[`docs/usb-hotplug.md`](../usb-hotplug.md).

## Audio and power

`audiod` is an audio mixer over AC97 with per-client gain, master
volume/mute applied to the mixed samples, a documented
`<sys/audio.h>` client API, and a null-sink fallback without
hardware (the player says so and paces silently in real time).

```sh
volume                  # master percent, mute, output, clients
volume 60               # set master volume (also +N / -N, mute, unmute)
volume test             # test tone through the mixer
mixer                   # master state plus every client
aplay FILE.wav          # WAV through audiod (PCM 8/16/24/32, float32)
power status            # power.* config and supported actions
shutdown                # sync, confirm, request the action
```

`shutdown`, `poweroff`, `reboot` and `halt` sync filesystems first
and ask for confirmation (`--yes` skips it, `--dry-run` only
reports). The Sound and Power desktop app wraps the same controls.
Multicore SMP (ACPI MADT or MP-table discovery, per-CPU LAPIC
timers, load balancing, `/proc/cpuinfo`, `/proc/stat`, `/proc/smp`)
runs user work in parallel while kernel entry is serialized by a
big kernel lock; see [`docs/smp.md`](../smp.md) and
[`docs/audio-power.md`](../audio-power.md).
