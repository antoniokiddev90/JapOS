# TinyGL on JapOS

JapOS includes TinyGL 0.4.1, the latest official release by Fabrice
Bellard (March 5, 2022, https://bellard.org/TinyGL/), vendored
in `userland/tinygl` under the MIT license, unmodified except one
Latin-1 comment character re-encoded as UTF-8 for publication. The release
archive SHA-256 is
`b314f019a778d583a3778cb14bcc2a57626a8f866cbed0693705bb1bb785b16f`.
The same source builds the `tinygl` pkg package, so the library in the
base system (`/usr/lib/libTinyGL.a`, headers in `/usr/include/GL/`) and
the package never diverge.

TinyGL is a software rasterizer: vertex transformation, lighting,
clipping, triangle/line/point rasterization, texture mapping and the
depth buffer all run on the CPU, in TinyGL's native 16-bit RGB565
color buffer. The VirtioGPU device in JapOS is a 2D device with no 3D
pipeline, so nothing here pretends to accelerate geometry. What the
JapOS backend accelerates is the 2D path around the renderer:

- **Damage-tracked conversion.** Each swap converts the RGB565 buffer
  to RGBA/XRGB8888 in one pass while diffing against the previous
  frame, producing the exact damaged rectangle. A rotating cube
  damages only part of the surface, so presentation moves only that
  rectangle instead of the full frame.
- **GPU present.** A fullscreen surface that owns the GPU master
  double-buffers through `/dev/gpu0`: the damaged rectangle (unioned
  with the damage the back buffer missed while it was front) is
  written with `GPU_IOC_WRITE_BUFFER`, presented with
  `GPU_IOC_PAGE_FLIP` and fenced with `GPU_IOC_WAIT_FENCE`. The
  hardware cursor stays with the device, out of the composed frame.
- **Window present.** Inside the window manager, only the damaged
  rectangle is sent over IPC as an image update and the WM repaints
  just that area, on the VirtioGPU scanout when available and on the
  framebuffer otherwise.
- **CPU/framebuffer fallback.** With `present = 0` or any GPU failure
  after creation, the same surface presents the damaged rectangle
  with the `/dev/fb0` blit ioctl, or stays offscreen in RAM. Every
  path renders identically; only presentation changes. A busy GPU
  master at creation time (the WM is running) fails with `EBUSY`
  instead of drawing over the desktop.

Clear, span fills and texture sampling remain CPU work inside TinyGL;
the backend's 2D acceleration is conversion, damage and present, which
is what a 2D VirtioGPU can honestly offer.

## libgui integration

`libgui` knows how to host a TinyGL context in a window. Include
`<gui.h>` and `<GL/gl.h>`, link `-lgui -lTinyGL`:

```c
gui_t *gui = gui_connect("myapp");
int win = gui_create_window(gui, "GL", 640, 480, "settings");
gui_gl_t *gl = gui_gl_create(gui, win);
setup_gl();                 /* glViewport, projection, lights */
for (;;) {
    struct gui_event event;
    if (gui_poll_event(gui, &event, 16) == 1 &&
        event.type == GUI_EV_CLOSE) break;
    draw_scene();
    gui_gl_swap_buffers(gl);
}
gui_gl_destroy(gl);
```

API (declared in `<gui.h>`, implemented in `userland/gui/gui_tgl.c`,
archived into `libgui.a`; the object is only pulled in when an app
uses it, so existing libgui apps are unaffected):

- `gui_gl_create(gui, window)` creates the TinyGL context sized to the
  window content and makes it current.
- `gui_gl_swap_buffers(gl)` converts, diffs and presents the damaged
  rectangle into the window.
- `gui_gl_size`, `gui_gl_resize` (the size must match the window;
  libgui windows do not resize, so this is for re-creating the surface
  after moving the context to another window), `gui_gl_make_current`,
  `gui_gl_destroy` and `gui_gl_stats` (frames, damage/full pixels,
  convert and present nanoseconds).

Mouse and keyboard arrive through the normal `gui_poll_event` path.
TinyGL has one global context, so a process can have one live
`gui_gl_t` (or one `tgl_surface_t`) at a time; creating a second one
fails with `EBUSY`.

## Fullscreen and offscreen surfaces

`<tgl_japos.h>` exposes the same backend without libgui:

```c
tgl_surface_t *surface =
    tgl_surface_create(640, 480, TGL_SURFACE_FULLSCREEN);
draw_scene();
tgl_surface_swap_buffers(surface);
tgl_surface_destroy(surface);
```

`TGL_SURFACE_FULLSCREEN` claims the GPU master and presents centered
on the scanout, falling back to the framebuffer blit when there is no
VirtioGPU; if the master is busy (the WM is running) creation fails
with `EBUSY` instead of drawing over the desktop.
`TGL_SURFACE_OFFSCREEN` renders to RAM only, and
`tgl_surface_pixels` exposes the converted RGBA frame.
`tgl_surface_backend` / `tgl_backend_name` report `virtio-gpu`,
`framebuffer`, `libgui-window` or `cpu`, and `tgl_surface_stats`
reports the same counters as `gui_gl_stats`.

## Demo and benchmark

`gldemo` renders a rotating textured, lit cube:

```sh
/bin/ui < /dev/null > /tmp/ui.log 2>&1 &   # window manager first
gldemo               # window, drag or arrows rotate, space pauses
gldemo --frames 120 --bench
gldemo --fullscreen --frames 120   # without ui; GPU or framebuffer
gldemo --offscreen --frames 120    # CPU render + conversion only
```

Every run prints one stats line with backend, fps, damage percentage
and convert/present milliseconds per frame, so GPU and CPU paths can
be compared with the same binary.

## Package

The `tinygl` package installs `lib/libTinyGL.a`, the GL headers under
`share/include/GL/` (compile with `-I/usr/share/tinygl/include`), the
`gldemo` binary and the MIT license text. Inside JapOS:

```sh
cc -I/usr/share/tinygl/include app.c -lgui -lTinyGL -o app
```

With the base-system headers in `/usr/include/GL` the `-I` flag is not
needed. The package source tree carries the complete upstream source,
the JapOS glue and `build.sh`, which rebuilds the library and demo
from the same files as the base system.

## Limits

- One TinyGL context per process; no context sharing.
- Internal rendering is RGB565 (TinyGL's fast path), so gradients show
  16-bit banding after conversion.
- No `glFinish` in TinyGL; `glFlush` is the synchronization point and
  the backend calls it before converting.
- Window size is fixed at creation, like every libgui window.
- Fullscreen surfaces are presented 1:1 and centered; no GPU scaling.
