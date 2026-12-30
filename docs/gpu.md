# VirtioGPU and /dev/gpu0

JapOS has a from-scratch VirtioGPU 2D driver in
`kernel/drivers/virtio_gpu.c`, written from the VirtIO specification.
It exposes a small DRM-like ioctl API on `/dev/gpu0`. The public header
is `<sys/gpu.h>`, installed as `/usr/include/sys/gpu.h`. State is also
visible in `/proc/gpu`.

Run the test programs inside JapOS with:

    gpuinfo
    gputest --frames 120

With QEMU, add the device explicitly, for example:

    qemu-system-x86_64 -m 256M -cdrom build/japos.iso \
        -device virtio-gpu-pci

## Fallback rule

`/dev/gpu0` always exists, but the hardware is optional. When no
VirtioGPU device is present, or initialization fails, the kernel logs
that it is using the framebuffer fallback and the system boots exactly
as before on the Multiboot2 framebuffer. `GPU_IOC_GET_INFO` then
succeeds with `present = 0` and `name = "none"`; every other GPU ioctl
fails with `ENODEV`. Callers such as the window manager, libgui,
TinyGL and SDL2 must check `present` and fall back to the CPU
framebuffer path when it is zero. `gputest` prints the fallback message
and exits with status 2 in that case.

## Driver

- PCI scan for vendor `0x1af4`: modern device `0x1050`, and
  transitional devices (`0x1000`–`0x103f`) whose subsystem ID is 16,
  the VirtioGPU device type.
- Modern transport through the vendor PCI capabilities: common,
  notify, ISR and device configuration. Legacy/transitional transport
  through the I/O BAR, including the device-config offset difference
  when an MSI-X capability is present.
- Feature negotiation accepts only `VIRTIO_F_VERSION_1` on the modern
  transport. Virgl/3D, EDID, blob resources and context init are not
  negotiated in this phase, even when offered; `virgl=off` is reported
  in the boot log and `/proc/gpu`.
- Both virtqueues are set up: controlq (up to 64 entries) and cursorq
  (up to 32 entries), split rings, no indirect descriptors and no
  event index. Commands are synchronous: submit, notify, poll the used
  ring with a 2 second timeout. A timeout or an invalid completion
  marks the device broken, later ioctls fail with `EIO`, and the boot
  never hangs. The PCI interrupt line is unmasked and the ISR is
  acknowledged and counted, but completion is polled, which keeps the
  driver correct with shared IRQ lines.
- 2D commands used: `GET_DISPLAY_INFO`, `RESOURCE_CREATE_2D`,
  `RESOURCE_ATTACH_BACKING`, `RESOURCE_DETACH_BACKING`,
  `TRANSFER_TO_HOST_2D`, `SET_SCANOUT`, `RESOURCE_FLUSH`,
  `RESOURCE_UNREF`, `UPDATE_CURSOR` and `MOVE_CURSOR`. Display-change
  events from the device config are noticed on info/scanout ioctls and
  refresh the mode list.
- Buffer backing is ordinary guest RAM allocated page by page and
  attached as a scatter list with contiguous runs coalesced, so a
  framebuffer does not need one large contiguous allocation.

## Permissions and ownership

`/dev/gpu0` is `root:video` mode `0660`, like `/dev/fb0` and
`/dev/mouse`. Only root and members of the `video` group (gid 44) can
open it; everyone else gets `EACCES`. The window manager already runs
setgid `video`, so it can become the GPU owner without running as
root, and applications keep talking to it over IPC.

Each open file is a session with its own buffer handles. Handles are
meaningless in another session. `dup` and `fork` share the session of
the open file description, as with other JapOS devices.

Modeset ownership is exclusive, DRM-master style:

- `GPU_IOC_SET_MASTER` claims ownership. A second session claiming it
  gets `EBUSY`. Re-claiming from the owning session succeeds.
- `GPU_IOC_DROP_MASTER` releases ownership; dropping from a session
  that does not own it fails with `EPERM`.
- Creating, writing, reading and destroying buffers does not need
  master, so offscreen rendering clients can prepare frames.
  `GPU_IOC_SET_SCANOUT`, `GPU_IOC_PAGE_FLIP`, `GPU_IOC_SET_CURSOR` and
  `GPU_IOC_MOVE_CURSOR` require master and fail with `EPERM`
  otherwise.
- Closing the file, including process death, disables any scanout and
  cursor owned by the session, destroys its buffers, drops master and
  frees the session. A new owner can claim master immediately after.

## Buffers

`GPU_IOC_CREATE_BUFFER` creates a dumb/GEM-like buffer:

- Formats: `GPU_FORMAT_XRGB8888` and `GPU_FORMAT_ARGB8888`, both
  stored as `0xAARRGGBB`/`0x00RRGGBB` words, matching the framebuffer.
- `pitch` is always `width * 4`, because VirtioGPU backing has no
  separate stride. `size` is `pitch * height`.
- Flags: `GPU_BUFFER_SCANOUT` for buffers that will be presented and
  `GPU_BUFFER_CURSOR` for the hardware cursor, which must be 64x64.
- Limits: width and height up to 8192, one buffer up to 64 MiB, 64
  buffers and 128 MiB per session. Violations fail with `EINVAL` or
  `ENOMEM` and create nothing.
- The resource is created and its backing attached at creation time,
  so presentation never allocates.

There is deliberately no `mmap` of GPU buffers yet. The current VMM
clones writable user pages copy-on-write on `fork`, which would
silently detach a mapped buffer from its DMA backing, and `munmap`
frees pages without telling the driver. Until shared mappings exist,
pixels move through `GPU_IOC_WRITE_BUFFER` and `GPU_IOC_READ_BUFFER`
with an explicit rectangle and source/destination pitch. User pointers
are validated row by row before copying, and a bad pointer fails with
`EFAULT`. This is the same shape as the `/dev/fb0` blit ioctl, so
libgui, TinyGL and SDL2 can keep a CPU surface and present damage
rectangles, or write full frames, with identical code on the CPU
fallback path.

`GPU_IOC_DESTROY_BUFFER` detaches backing and unreferences the
resource. Destroying the buffer currently on a scanout or the cursor
disables that scanout/cursor first.

## Presentation

- `GPU_IOC_GET_INFO` reports API version, presence, scanout count,
  preferred mode, limits, cursor size and feature bits.
- `GPU_IOC_GET_SCANOUT` reports one scanout mode and, for the calling
  session, the handle currently presented there.
- `GPU_IOC_SET_SCANOUT` transfers a rectangle of a buffer, points the
  scanout at it and flushes. Handle 0 disables the scanout. Width or
  height 0 means the whole buffer. The rectangle must fit the buffer
  and the scanout mode.
- `GPU_IOC_PAGE_FLIP` is the presentation path for double buffering:
  transfer the damage rectangle with a fence, switch scanout only when
  the resource changes (always pointing the scanout at the whole
  buffer, never at the damage rectangle), flush the damage and return
  the fence number. Flipping the same buffer again is a damage update.
  `GPU_PAGE_FLIP_WAIT` is
  accepted; presentation is synchronous in this phase, so the fence is
  already complete when the ioctl returns.
- `GPU_IOC_WAIT_FENCE` returns immediately for a completed fence,
  waits up to `timeout_ms` (capped at 10000) for a fence another
  session may complete, fails with `EINVAL` for a fence that was never
  issued and with `ETIMEDOUT` on timeout.

## Hardware cursor

Create a 64x64 `GPU_BUFFER_CURSOR` buffer, write an ARGB image, then
`GPU_IOC_SET_CURSOR` with position and hotspot. The image is
transferred and `UPDATE_CURSOR` is sent on the cursor queue.
`GPU_IOC_MOVE_CURSOR` sends `MOVE_CURSOR` without re-uploading the
image, so pointer motion does not touch the control queue or the
framebuffer. Disabling is `enabled = 0` or handle 0. Negative
positions are clamped to 0; the hotspot must be inside 64x64.

## Guidance for the next phases

- Window manager/libgui: implemented in `/bin/ui`. The WM opens
  `/dev/gpu0`, checks `present`, claims master, creates two scanout
  buffers at the preferred mode, keeps CPU composition into a RAM
  backbuffer, writes only dirty rectangles with
  `GPU_IOC_WRITE_BUFFER`, presents with `GPU_IOC_PAGE_FLIP` plus
  `GPU_IOC_WAIT_FENCE`, and moves the pointer with the hardware
  cursor. Each scanout buffer accumulates the damage it missed while
  the other buffer was front, so a flip only writes the rectangles
  that buffer needs. On no device, busy master,
  `JAPOS_UI_FORCE_CPU=1`, or any GPU failure at startup or during
  presentation, the WM falls back to the `/dev/fb0` blit path at the
  framebuffer mode with a software cursor and logs the reason. Exit
  disables cursor and scanout, destroys buffers and drops master;
  process death is cleaned up by the kernel either way.
  `JAPOS_UI_STATS=1` reports presents, compose/present time, dirty
  pixels, GPU writes/flips/bytes and IPC batch counts on exit, and
  `guibench --frames 60 --windows 4` measures synchronized libgui
  frames on either path.
- TinyGL: render into its CPU color buffer as today, then present the
  rendered rectangle through a GPU buffer when available. The 2D
  operations that map directly are full-frame and damage-rectangle
  presentation, clear-by-fill on the CPU surface, and cursor overlay
  removal from the composed frame.
- SDL2: back the window surface with a CPU buffer, present with
  write-rectangle plus page flip, use the hardware cursor when
  available, and treat `present = 0` or `EBUSY` master as the signal
  to use the framebuffer/software renderer.

## Limits

- 2D only: no virgl, no 3D contexts, no blob resources, no EDID.
- One VirtioGPU device, up to 16 scanouts reported, synchronous
  commands only, no asynchronous flip queue or vblank events yet.
- No buffer mmap, no prime/dmabuf sharing between sessions, and no
  GPU-side scaling, rotation or blending; rectangles are presented
  1:1 and must fit the scanout mode.
- PCI BARs must be below 4 GiB, matching the kernel identity map;
  QEMU assigns them there.
- `read` and `write` on `/dev/gpu0` fail with `EINVAL`; everything is
  ioctls. `poll` reports writable.
