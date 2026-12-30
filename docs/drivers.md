# JapOS loadable drivers (.jmod)

JapOS drivers are loadable modules that run as isolated user-space
processes, in the spirit of Linux kernel modules but without running
driver code in the kernel. A module is loaded and unloaded at runtime
with `modctl`; no reboot is needed for a device or interface to appear
or disappear. Only root can load or unload a module.

There are exactly seven driver types, and no others:

| Type | Registers | Kernel integration |
| --- | --- | --- |
| `network` | a network interface | Ethernet frames to and from the IPv4 stack |
| `disk` | a block device | appears in `/dev`, sector reads and writes |
| `filesystem` | a filesystem type | `mount -t <name>` forwards lookup, readdir and read |
| `display` | a display mode | present requests with pixel rectangles |
| `keyboard` | an input source | injected bytes enter the console input queue |
| `pci` | a PCI bus provider | enumeration for dependent drivers |
| `custom` | a character device | appears as `/dev/<name>` |

## The .jmod file format

A `.jmod` file is a 56-byte header, a text manifest and a user-space
ELF driver linked against `libjmod`:

```text
offset  size  field
0       8     magic "JAPMOD1\0"
8       4     ABI version (1)
12      4     manifest length
16      4     ELF offset (56 + manifest length)
20      4     ELF length
24      32    SHA-256 of manifest bytes followed by ELF bytes
56      ...   manifest text, then the ELF payload
```

The manifest is `key=value` lines:

```ini
name=rtl8139
version=1.0.0
type=network
description=Realtek RTL8139 PCI Fast Ethernet driver
depends=pci-core
pci=10ec:8139
caps=pci-config,portio,dma,irq,net-raw
```

Fields: `name`, `version`, `type` (one of the seven types),
`description`, `depends` (comma-separated module names, or `-`),
optional `depends-any` (comma-separated alternatives, at most 8, of
which at least one must be loaded), `pci` (comma-separated
`vendor:device` IDs the driver claims, or `-`), `caps`
(comma-separated capabilities) and optional `io-ports=base:count`
for non-PCI port ranges such as PS/2 keyboard ports.

`depends-any` is for a driver that works with any one of several
providers, such as `usb-storage` over `uhci`, `ehci` or `xhci`. The
kernel refuses the load when no alternative is running, and refuses
to unload a provider while a loaded module depends on it through
`depends-any` and no other alternative is loaded; if another
alternative is loaded the unload proceeds and the dependent sees its
provider connection drop. `modctl load` tries the alternatives in
order, and if the dependent fails to start with one provider (for
example a USB controller with no pendrive) it loads the next
candidate and retries. `modctl pack --depends-any` writes the field.

Validation happens before anything runs: bad magic, bad layout,
SHA-256 mismatch, unknown type, unknown capability, a capability the
type may not hold, a missing dependency, a dependency cycle, an
already-loaded name, a PCI device that is absent, already claimed by
another module or owned by a built-in driver all refuse the load with
no side effects.

## Loading, unloading and dependencies

```sh
modctl load rtl8139        # also: insmod; name or path
modctl list                # also: lsmod, loaded modules
modctl available           # installed modules, merged search path
modctl info rtl8139
modctl unload rtl8139      # also: rmmod
modctl verify file.jmod
modctl pack --name NAME --type TYPE --caps CAPS -o OUT.jmod DRIVER.elf
```

Modules live in `/lib/modules` (base system) and `/usr/lib/modules`
(installed by the `driver-base` pkg package, which ships the same 30
drivers), each with a `modules.index`. The search path checks
`/usr/lib/modules` first, so a package module overrides the base copy
of the same name; `pkg remove driver-base` removes only the package
copies and the base modules keep working, with no reboot either way.
`modctl available` lists the merged, de-duplicated set with the path
each module resolves to. Loading resolves
dependencies by name and loads them first. Unloading is refused while
a loaded module depends on the target. Unload sends SIGTERM to the
driver process, which shuts its hardware down and exits; the kernel
then deregisters the interface and releases the PCI claim, IRQ, DMA
buffers and MMIO mappings. If the driver process is killed or crashes,
the same cleanup happens and the system keeps running. `/proc/modules`
shows loaded modules.

`modctl load` and `modctl unload` require root, and the kernel
enforces the same check on the load and unload syscalls, so a common
program cannot bypass the utility.

## Driver ABI and capabilities

A driver is a normal ELF process with one difference: it links
`libjmod`, which provides `main` and calls the driver's
`jmod_driver_main(argc, argv)`. The public header is `<sys/jmod.h>`
and the library is `/usr/lib/libjmod.a`. Driver syscalls (510-531)
only work for a process the kernel attached to a loaded module; a
common program calling them gets `EPERM`. The attachment is granted
by root at load time through a one-time token and is not inherited
across `fork`.

Capabilities are declared in the manifest, checked against the type
by the kernel, and enforced on every call:

| Capability | Grants |
| --- | --- |
| `pci-config` | PCI config space of the claimed device only; command register writes limited to I/O, memory and bus-master bits |
| `pci-scan` | enumerate PCI devices with BARs and sizes (pci type) |
| `mmio` | map a BAR of the claimed device into the driver |
| `portio` | port I/O inside the claimed device I/O BAR or the declared `io-ports` range |
| `dma` | contiguous DMA buffers with controlled physical addresses, 4 MiB per module |
| `irq` | wait for the claimed device IRQ; the kernel masks the line until the driver waits again, so a level-triggered device cannot storm |
| `net-raw` | exchange Ethernet frames with the IPv4 stack |
| `blkdev` | register a block device |
| `mount` | register a filesystem type |
| `display-present` | receive present rectangles |
| `input-inject` | inject console input bytes |
| `chardev` | register a `/dev` character device |

Allowed capabilities per type: network, disk, display, keyboard, pci
and custom may hold the hardware capabilities (`pci-config`, `mmio`,
`portio`, `dma`, `irq`) plus their own interface capability; pci also
holds `pci-scan`. Filesystem modules hold only `mount` and reach the
disk through the block layer like everyone else.

A PCI device can be claimed by exactly one module. Devices owned by
built-in drivers (e1000, AHCI, VirtioGPU) cannot be claimed.

## Interface registration by type

The driver calls `jmod_register_interface` once, then `jmod_ready`.
The module becomes usable immediately.

- Network: registers MAC and MTU. The first module network interface
  becomes `eth0` and carries the IPv4 stack when no built-in NIC is
  present; with a built-in NIC it registers as an additional
  interface. Transmit frames are queued by the kernel and fetched
  with `jmod_net_get_tx`; received frames are submitted with
  `jmod_net_put_rx`; link state with `jmod_net_set_link`.
- Disk: registers name, sectors and sector size. The device appears
  in `/dev` and kernel sector reads and writes are forwarded as
  requests the driver answers with `jmod_request_get` and
  `jmod_request_complete`.
- Filesystem: registers a type name. `mount source target type`
  forwards mount, lookup, readdir and read requests to the driver;
  the proxy is read-only in this ABI version.
- Display: registers a mode. `jmod_display_present` in the kernel
  forwards pixel rectangles as present requests.
- Keyboard: `jmod_input_inject` feeds bytes into the console input
  queue, exactly like the PS/2 driver.
- PCI: registers a bus provider such as `pci0`; dependent drivers
  declare `depends=` on it and enumerate with `jmod_pci_scan`.
- Custom: registers `/dev/<name>`. Writes from user programs arrive
  as requests; `jmod_custom_push` queues bytes for readers. Poll is
  supported.

Requests carry up to 4096 bytes of data and time out after 5 seconds,
so a hung driver returns `ETIMEDOUT` to the caller instead of hanging
the system. A dead driver deregisters everything and pending
requests fail with `ENODEV`.

## Writing a driver

```c
#include <string.h>
#include <sys/jmod.h>

int jmod_driver_main(int argc, char **argv) {
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_CUSTOM;
    strcpy(reg.name, "mydev");
    if (jmod_register_interface(&reg) != 0) return 1;
    jmod_ready();
    while (!jmod_should_stop()) {
        struct jmod_request request;
        if (jmod_request_get(&request, 1000) == 0) {
            request.result = 0;
            jmod_request_complete(&request);
        }
    }
    return 0;
}
```

Build inside JapOS with the native toolchain and pack with `modctl`:

```sh
cc mydev.c -ljmod -o mydev.elf
modctl pack --name mydev --version 1.0.0 --type custom \
    --description "My device" --depends - --pci - --caps chardev \
    -o /lib/modules/mydev.jmod mydev.elf
modctl load mydev
```

On the host, `tools/mkjmod.py MANIFEST.jmodinfo DRIVER.elf OUT.jmod`
packs the same format, which is how the in-tree drivers in
`userland/drivers` are built into `/lib/modules` by the Makefile.

SIGTERM and SIGINT set the stop flag checked with
`jmod_should_stop()`; a well-behaved driver shuts its hardware down
and returns from `jmod_driver_main`.

## In-tree modules

30 modules ship in `/lib/modules`. Hardware drivers depend on
`pci-core` except `usb-storage` and `usb-hid-keyboard`, which use
`depends-any`; filesystem modules and `ps2-keyboard` have no module
dependency. A driver
whose PCI device is absent is refused at load with `ENODEV`; USB
controllers load without a pendrive and report no device, while
`usb-storage` refuses to register a disk when no controller has a
mass-storage device.

| Module | Type | Hardware | Device |
| --- | --- | --- | --- |
| `pci-core` | pci | host bridge `8086:1237/29c0/1234` | `pci0` bus |
| `rtl8139` | network | Realtek RTL8139 `10ec:8139` | `eth0`/`eth1` |
| `virtio-net` | network | Virtio net `1af4:1000/1041`, legacy and modern | `eth0`/`eth1` |
| `ne2k-pci` | network | NE2000 PCI `10ec:8029` and clones | `eth0`/`eth1` |
| `pcnet` | network | AMD PCnet32 `1022:2000/2001` | `eth0`/`eth1` |
| `e1000e` | network | Intel 82574/82583 `8086:10d3` and variants | `eth0`/`eth1` |
| `igb` | network | Intel 82576/82580/I210 `8086:10c9` and variants | `eth0`/`eth1` |
| `r8169` | network | Realtek RTL8168/8111 `10ec:8168` and variants | `eth0`/`eth1` |
| `virtio-blk` | disk | Virtio block `1af4:1001/1042`, legacy and modern | `/dev/vblk0` |
| `nvme` | disk | NVMe `1b36:0010`, Intel and Samsung controllers | `/dev/nvme0` |
| `piix-ide` | disk | Intel PIIX IDE `8086:7010` and variants, ATA PIO | `/dev/ide0` |
| `lsi-scsi` | disk | LSI 53C8xx `1000:0012/0001` and variants, SCRIPTS | `/dev/lsiscsi0` |
| `virtio-scsi` | disk | Virtio SCSI `1af4:1004/1048`, legacy and modern | `/dev/vscsi0` |
| `uhci` | pci | UHCI USB 1.1 `8086:7020` and variants | `usb-uhci` IPC |
| `ehci` | pci | EHCI USB 2.0 `8086:24cd` and variants | `usb-ehci` IPC |
| `xhci` | pci | xHCI USB 3.x `1b36:000d`, `1033:0194`, Intel | `usb-xhci` IPC |
| `usb-storage` | disk | USB mass storage BOT over any USB controller | `/dev/usb0` |
| `fat32` | filesystem | FAT32 with LFN, MBR/GPT partition offset | `mount -t fat32` |
| `exfat` | filesystem | exFAT, UTF-16 names, NoFatChain and FAT chains | `mount -t exfat` |
| `iso9660` | filesystem | ISO9660 with Rock Ridge and Joliet | `mount -t iso9660` |
| `ext4-ro` | filesystem | ext4 extents and htree, also ext2/ext3 indirect | `mount -t ext4-ro` |
| `bochs-vga` | display | Bochs VBE `1234:1111/beef`, dispi MMIO or ports | 1024x768 present |
| `qxl` | display | QXL `1b36:0100`, VGA/Bochs dispi compatibility path | 1024x768 present |
| `vmware-svga` | display | VMware SVGA II `15ad:0405`, FIFO update | 1024x768 present |
| `ps2-keyboard` | keyboard | i8042 ports 0x60/0x64, scancode set 1 | console input |
| `usb-hid-keyboard` | keyboard | USB HID boot keyboard over any USB controller | console input |
| `virtio-rng` | custom | Virtio RNG `1af4:1005/1044`, legacy and modern | `/dev/hwrng` |
| `serial16550` | custom | PCI 16550 UART `1b36:0002`, 115200 8n1 | `/dev/ttys1` |
| `ac97` | custom | Intel AC97 `8086:2415`, BDL DMA playback | `/dev/ac97` |
| `i6300esb-watchdog` | custom | Intel i6300ESB `8086:25ab` watchdog | `/dev/watchdog` |

The built-in e1000 driver no longer claims the 82574L (`8086:10d3`);
that hardware is driven by loading the `e1000e` module.

USB controllers enumerate their ports at load, assign addresses, read
descriptors, configure the first mass-storage BOT device they find
and expose control and bulk transfers over a named kernel IPC
service (`usb-uhci`, `usb-ehci`, `usb-xhci`); the protocol is defined
in `userland/drivers/usb_ipc.h`. `usb-storage` connects to the first
controller with a device, speaks BOT/SCSI (INQUIRY, READ CAPACITY,
READ10/WRITE10, SYNCHRONIZE CACHE) and registers `/dev/usb0`, so
`modctl load usb-storage` alone brings up a pendrive. There is no hub support. Hotplug is supported as described below; the
device no longer has to be present when the
controller loads. UHCI, EHCI, and xHCI now watch ports for hotplug:
one BOT device and one HID boot keyboard per controller can be removed
and reinserted without restarting, with generation checks so stale
requests cannot reach a replacement device. See `docs/usb-hotplug.md`.
The USB
IPC also carries a HID boot keyboard per controller
(`QUERY_HID`/`CONTROL_HID`/`INTERRUPT_IN`), and the host serve loop
accepts several clients, so `usb-storage` and `usb-hid-keyboard`
run on the same controller at once.

Filesystem modules are read-only and mount real block devices, for
example `modctl load fat32` then `mount -t fat32 /dev/usb0 /mnt`
on a pendrive (MBR/GPT partition offset is detected) or
`mount -t iso9660 /dev/vblk0 /mnt` on an ISO image attached as a
disk; there is no ATAPI support yet, so a QEMU CD-ROM does not
appear in `/dev`. Writes fail with `EROFS`. Unloading a filesystem
module unmounts its mount; inodes still open keep the module record
alive until they close and fail requests with `ENODEV`.

Display modules modeset to 1024x768x32, the console geometry.
`FBIO_BLIT` on `/dev/fb0` updates the console as before and also
forwards the rectangle to a loaded display module in 4 KiB tiles,
so the WM fallback path presents through the module; with
VirtioGPU the WM uses `/dev/gpu0` and the display module only
claims its own PCI device. `dispdraw` draws a test pattern through
this path. The `qxl` driver uses the VGA/Bochs dispi compatibility
interface, not native QXL surfaces, and was not exercised against
a QXL device in the test environment, whose QEMU lacks the SPICE
module; it refuses to load when the device or the compatibility
interface is absent.

Loading `ps2-keyboard` transfers i8042 ownership from the built-in
driver: the kernel IRQ1 handler stops consuming scancodes while the
module owns ports 0x60-0x64, and unloading or crashing the module
restores the built-in driver. `usb-hid-keyboard` coexists with the
built-in PS/2 driver.

Custom devices: reading `/dev/hwrng` returns bytes from the virtio
RNG; `/dev/ttys1` exchanges bytes with the PCI serial port;
writing s16le stereo 48 kHz PCM to `/dev/ac97` plays it through
AC97 DMA; `/dev/watchdog` arms the i6300ESB at load with a 300
second timeout, writing a number re-arms with that timeout,
writing anything else feeds it, writing `V` or unloading disarms.

## Limits

One active IPv4 interface in the kernel stack, so extra network
modules register but do not route yet. Filesystem proxy is read-only
and carries no mount identity, so one filesystem module serves one
active volume; a second mount of the same type replaces the volume.
Disk modules register one disk each and the kernel forwards one
sector per request. DMA is capped at 4 MiB per module and MMIO BARs
must be below 4 GiB. Display present is synchronous in 4 KiB tiles
at a fixed 1024x768 mode. One BOT and one HID device per USB
controller, with no hub support. Removing a mounted pendrive makes
further filesystem I/O fail with `ENODEV`; unmount before replugging.
There is no module signing; root loading a module is the trust
decision, and the SHA-256 protects integrity of the file, not origin.
