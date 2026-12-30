# USB hotplug

USB mass storage (BOT) and HID boot keyboards can be plugged in and
removed while JapOS is running, on the UHCI, EHCI and xHCI host
controller drivers. No reboot and no module reload are needed for the
device to come back: the controller drivers watch their ports, the
`usb-storage` and `usb-hid-keyboard` clients stay resident and rebind
to the new device instance.

There is still one BOT device and one HID boot keyboard per
controller, one `/dev/usb0` in total, and no hub support. Devices
behind a hub are not enumerated.

## How it works

Each host controller driver (`uhci`, `ehci`, `xhci`) enumerates its
ports at load as before, then keeps scanning them from the IPC serve
loop in `userland/drivers/usb_ipc.h`. The scan runs at most every
100 ms and is driven by the `poll` callback in `struct usb_host_ops`.

Per port, the controller tracks a small state machine: empty,
settling (connected, waiting about 150 ms of stable connect status
before enumeration), claimed as storage, claimed as keyboard, or
ignored. A device that is unsupported (for example a hub or a mouse)
or that duplicates an already claimed class is ignored until it is
unplugged; if it was ignored only because the class slot was busy, it
is enumerated as soon as that slot frees. Enumeration failures are
retried with backoff up to five attempts, then the port is left alone
until the device is replugged, so a broken device cannot make the
driver reset a port forever.

Disconnect is detected two ways:

- The port scan sees the connect status drop and tears the device
  down: the class slot is freed, endpoint toggles are reset, the
  device generation is bumped (see below), and on xHCI the slot is
  disabled with a Disable Slot command and its DCBAA entry cleared so
  the slot and the driver-side device record can be reused by the
  next device.
- A transfer in flight watches its port's connect status while it
  waits. Pulling a pendrive mid-transfer aborts the transfer with
  `ENODEV` instead of running into the BOT timeout, and pulling a
  keyboard aborts the pending interrupt transfer the same way.

On xHCI, Port Status Change events are drained from the event ring
during the scan (transfer events are left in place for the transfer
that owns them), and the port registers are scanned as the source of
truth. A bulk or control transfer that times out without a
disconnect is cancelled with Stop Endpoint plus Set TR Dequeue
Pointer so the stale TRB cannot complete into a later transfer;
stalls still go through Reset Endpoint, and the interrupt endpoint
keeps its pending TRB across idle timeouts as before. On UHCI and
EHCI a timed-out transfer deactivates the queue head; data toggles
are reset by the client's BOT reset / clear-halt handling and on
every teardown and re-enumeration.

USB addresses are per port on UHCI/EHCI (`port + 1`) and assigned by
the controller on xHCI, so a returning device normally reuses the
same address or slot. Stale work cannot reach it anyway because of
the generation check below.

## IPC protocol version 2

The protocol in `userland/drivers/usb_ipc.h` is versioned internally
(`USB_IPC_PROTOCOL_VERSION 2`); all five drivers are rebuilt together
and there is no compatibility promise to out-of-tree clients.

- `struct usb_device_info` and `struct usb_hid_info` gained
  `generation` and `port` fields. The generation is a per-class,
  per-controller counter that changes on every claim and every
  teardown and is never zero.
- `struct usb_ipc_request` gained a `generation` field. Clients stamp
  every control, bulk and interrupt request with the generation they
  bound to; the host answers `ENODEV` if it no longer matches, so a
  request issued against a removed device can never be delivered to
  a different device that reused the address, slot or endpoints.
  Query requests stamp zero and always report the current state.
- `struct usb_ipc_response` reports the current generation and device
  info after the operation, including for a device that disappeared
  during the transfer (`present` cleared, generation bumped).
- Clients share `usb_client_call`, which discards late responses
  from earlier requests by id, so a response that arrives after a
  client-side timeout cannot desynchronise the connection.

## The resident clients

`usb-storage` and `usb-hid-keyboard` no longer exit when no device
is present. Both register their interface immediately (so `modctl
load` succeeds), connect to all three host services
(`usb-uhci`, `usb-ehci`, `usb-xhci`), reconnect if a controller
module is unloaded and reloaded, and poll the query operation:
storage every 250 ms while unbound and 500 ms while bound, the
keyboard every 250 ms while unbound and about once a second between
interrupt polls while bound. The first controller with a device of
the right class wins; the binding is kept until that device
disappears, then another controller's device may take over.

### Storage and `/dev/usb0`

The kernel registers a disk module exactly once, with the geometry
given at registration, and offers no unregister or geometry-update
call. `modctl load` also kills a driver that has not registered
within about five seconds. A resident hotplug client therefore
cannot wait for the first pendrive before registering, and cannot
change the registered geometry when a different pendrive arrives.

So `usb-storage` registers `/dev/usb0` once with a placeholder
capacity of `0xffffffff` 512-byte sectors (just under 2 TiB, the
READ10/WRITE10 addressing limit) and enforces the real capacity of
the bound device itself: reads and writes past the actual end fail
with `EIO`, and devices with 2048- or 4096-byte sectors are
translated to the 512-byte units the kernel asks for (with a
one-sector cache and read-modify-write). Consequences to be aware
of:

- `/dev/usb0` exists whenever the module is loaded, even with no
  pendrive. While no device is bound, every request completes
  immediately with `ENODEV`; mounting fails cleanly instead of
  hanging. The node does not disappear on removal, because the
  kernel cannot unregister it while the driver stays resident.
- Tools that report the size of `/dev/usb0` itself (not of a mounted
  filesystem) see the placeholder capacity, not the pendrive size.
  Partition and filesystem sizes come from the device and are exact.
- Removing a mounted pendrive makes further filesystem reads and
  writes fail with `ENODEV` (in-flight requests abort as described
  above, and the kernel's own 5 s module-request timeout bounds any
  wait). Dirty data that had not reached the device is lost, as on
  any system. Unmount, replug, and mount again; there is no
  automount and no attempt to revive a mount whose device vanished.
- A different pendrive, including one with a different size or
  sector size, can be plugged in afterwards and mounted without
  reloading anything.

Initialization (BOT reset, INQUIRY, TEST UNIT READY, READ CAPACITY)
runs when a new generation appears, outside disk-request handling,
and is retried every two seconds while the device stays connected
if it fails. SCSI commands that meet a disconnect return `ENODEV`
immediately without clear-halt or BOT-reset attempts against a
device that is gone.

### Keyboard

`usb-hid-keyboard` registers at load and waits. On bind it sets the
boot protocol and idle rate and syncs the LEDs, as before; on
removal it drops the pressed-key state so nothing sticks, and the
PS/2 keyboard keeps working throughout. A stall on the interrupt
endpoint is cleared with CLEAR_FEATURE instead of counting toward
giving up; the driver never exits on device errors, only on module
unload.

## Notifications and logs

Every claim and teardown is logged with a stable prefix, for
example:

```
usb-hotplug: connected service=usb-xhci class=storage port=1 generation=3 device=1234:5678
usb-hotplug: disconnected service=usb-xhci class=storage port=1 generation=4 device=1234:5678
```

The controller driver also posts a desktop notification through the
existing window-manager IPC (`GUI_HELLO` then `GUI_NOTIFY` on the
`ui` service, using `userland/gui/gui_protocol.h`), titled
`USB storage connected`, `USB storage removed`, `USB keyboard
connected` or `USB keyboard removed`, with the vendor/product, the
service and port, and `/dev/usb0` for storage. If the desktop is not
running the connect simply fails and only the log line remains; the
notification wait is bounded to 300 ms and only happens on
transitions.

## Controller notes

- UHCI (USB 1.1, two ports): connect status and change bits in
  PORTSC. Ignored devices have their port disabled until replug or
  until the class slot frees.
- EHCI (USB 2.0): high-speed devices are claimed directly.
  Full/low-speed devices are handed to the companion UHCI controller
  when one exists, exactly as at load, and the UHCI driver then owns
  hotplug for that port. A port handed to the companion stays
  companion-owned until the EHCI module is reloaded, so a high-speed
  pendrive plugged into that same port afterwards enumerates through
  UHCI at full speed instead of EHCI. Without a companion, the
  existing direct full/low-speed path is used and hotplugs the same
  way. Ignored devices have their port disabled.
- xHCI (USB 3.x): the first 64 ports are tracked. Slot ids, device
  contexts and transfer rings of removed devices are reused.
  SuperSpeed, high, full and low speed devices all go through the
  same path.

Enumeration runs inside the host serve loop, so while a device is
being enumerated (port reset, descriptor reads) the other class on
the same controller waits; on QEMU this is a few hundred
milliseconds. Clients treat the resulting IPC timeouts as transient
and re-query instead of dying.

## Validating with QEMU

Build the ISO as usual, create a pendrive image, and boot with a
monitor socket so devices can be added and removed at runtime. The
examples use xHCI; replace the controller line for the others.

```sh
dd if=/dev/zero of=/tmp/pendrive.img bs=1M count=64
mkfs.vfat -F 32 /tmp/pendrive.img

qemu-system-x86_64 -m 256M -cpu qemu64,+rdrand,+rdseed \
  -cdrom build/japos.iso -serial stdio -display none \
  -monitor unix:/tmp/japos-mon,server,nowait \
  -drive file=/tmp/pendrive.img,format=raw,if=none,id=pendrive \
  -device qemu-xhci,id=xhci0
```

Controller alternatives:

- UHCI: `-device piix3-usb-uhci,id=uhci0`, bus `uhci0.0`, ports 0-1.
- EHCI: `-device usb-ehci,id=ehci0`, bus `ehci0.0`. For the
  companion path use `-device ich9-usb-ehci1,id=ehci0` together with
  `-device ich9-usb-uhci1,id=uhci0`; a `usb-kbd` added on `ehci0.0`
  is full/low speed and should be claimed by the UHCI driver, while
  `usb-storage` stays on EHCI.
- xHCI: `-device qemu-xhci,id=xhci0` or `-device nec-usb-xhci,id=xhci0`,
  bus `xhci0.0`.

In JapOS, load the clients once (init already loads `usb-storage`
when a host controller is present; the keyboard is manual for now):

```
modctl load usb-storage
modctl load usb-hid-keyboard
modctl load fat32
```

Then drive the monitor from the host, for example with
`socat - UNIX-CONNECT:/tmp/japos-mon` or `nc -U /tmp/japos-mon`:

```
device_add usb-storage,drive=pendrive,id=pendrive0,bus=xhci0.0
device_add usb-kbd,id=kbd0,bus=xhci0.0,port=2
```

Expected: `usb-hotplug: connected ...` log lines, a desktop
notification if the UI is running, `/dev/usb0` mountable with
`mount -t fat32 /dev/usb0 /mnt`, and the USB keyboard typing into
the console (monitor `sendkey` targets the PS/2 keyboard; use the
QEMU display or VNC to type on the USB one, or check the ready log
line and removal behaviour).

Removal and return:

```
device_del pendrive0
device_del kbd0
device_add usb-storage,drive=pendrive,id=pendrive0,bus=xhci0.0
device_add usb-kbd,id=kbd0,bus=xhci0.0,port=2
```

Expected: `usb-hotplug: disconnected ...` lines with a bumped
generation, reads from a still-mounted `/mnt` failing with `ENODEV`
instead of hanging, `umount /mnt` succeeding, and after re-adding,
a fresh `mount -t fat32 /dev/usb0 /mnt` working with no module
reload. The keyboard should type again after re-adding.

Worth checking in the same session:

- Boot with the pendrive and keyboard already attached (add
  `-device usb-storage,drive=pendrive,bus=xhci0.0` and
  `-device usb-kbd,bus=xhci0.0` at launch), then remove and re-add.
- Boot with nothing attached, plug in afterwards (the resident
  clients must pick the devices up).
- Remove the pendrive in the middle of a large file copy; the copy
  must fail promptly, not after a long timeout.
- Swap in a second, different-sized image after removing the first;
  it must mount with its own capacity.
- Add a second pendrive while the first is claimed; it is ignored
  (logged) and enumerated when the first is removed.
- Repeat the add/remove cycle on UHCI and EHCI, including the EHCI
  companion keyboard case above.

## Limits and follow-ups

- No hub support; one BOT and one HID device per controller; one
  `/dev/usb0` across all controllers (first bound wins).
- `/dev/usb0` does not disappear and reports placeholder capacity
  while unbound, for the kernel reasons above. A kernel
  unregister/re-register (or geometry update) call for disk modules
  would let the node vanish on removal and report exact geometry;
  that is kernel work outside these drivers.
- No automount. Mounting after plug-in and unmounting after removal
  are manual; a mount whose device vanished must be unmounted
  before the returning device can be mounted again.
- init autoloads `usb-storage` but not `usb-hid-keyboard`; loading
  the keyboard client at boot when a host controller is present
  would make keyboard hotplug work without a manual `modctl load`.
  That is an init change, outside these drivers.
- The EHCI companion-owned port described above, and the 64-port
  tracking cap on xHCI.
