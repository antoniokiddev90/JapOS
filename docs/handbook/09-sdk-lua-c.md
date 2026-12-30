# SDK: Lua and C

The `jap-sdk` package (1.5.0, depends on `lua-5.3`) is the fastest
way to write a JapOS desktop app: `jap-lua` runs Lua 5.3 with a
built-in `jap` module, and `jap-new` scaffolds Lua and C apps.
Examples and the full API reference install to
`/usr/share/jap-sdk/`.

```sh
pkg install jap-sdk
jap-new lua hello
jap-new c hello-c
```

![A jap-lua app on the desktop](images/sdk-lua.png)

## jap-lua

The `jap` module provides windows, drawing, widgets with callbacks,
events, notifications, clipboard, files, TCP/HTTP and package
listing:

```lua
local win = jap.window{title = "Hello", width = 400, height = 260}
win:clear("#eef2f7")
win:text(24, 24, "Hello from jap-lua", "#182030", 2)
win:button{x = 24, y = 80, width = 160, height = 38, label = "Click me",
  on_click = function() jap.notify("Hello", "Clicked", "normal") end}
win:present()
jap.run()
```

Limits: `jap-lua` HTTP is http only, and there is no dlopen for C
modules. Plain Lua is also available as the `lua-5.3` package
(Lua 5.3.6 interpreter, compiler and static library, MIT), and
`japbasic` is a simple BASIC interpreter with interactive mode and
examples.

## C apps with libgui

Apps link `libgui` (`/usr/include/gui.h`, `/usr/lib/libgui.a`) and
compile inside JapOS with `cc app.c -lgui -o app`. The API creates
windows, draws primitives (rectangles, rounded rectangles, lines,
circles, text, JPG/PNG images), provides WM-drawn buttons, text
boxes and labels, and delivers mouse, keyboard, widget, focus and
close events with `gui_poll_event` timeouts for games. Drawing
calls are batched into single IPC messages automatically and
flushed by `gui_present`, `gui_poll_event`, `gui_flush` or
`gui_end_batch`; `gui_sync` waits until the WM has presented.
`guidemo` is a runnable demonstration and `guibench` measures
synchronized frames. The typed IPC protocol and the API, with a
complete example, are in [`docs/gui-ipc.md`](../gui-ipc.md); the
kernel IPC subsystem underneath is in
[`docs/kernel-ipc.md`](../kernel-ipc.md).

Reuse the desktop services instead of inventing parallel ones:
`gui_notify` for downloads, errors and background events; the
shared text/file clipboard; drag-and-drop events; and the
`desktop.*` configuration keys for appearance (read through the
configuration API, and do not assume a dark-only palette). See
[Desktop](04-desktop.md).

Other C APIs in the base system: `<sys/japos_config.h>` for
configuration, `<sys/jmod.h>` plus `libjmod.a` for drivers (see
[Drivers](07-drivers.md)), `<sys/audio.h>` for the audio mixer,
`<sha256.h>`, and the libc itself (stdio, printf/scanf families,
malloc, string, ctype, stdlib, unistd, dirent, signal, termios,
time, sockets and DNS resolution).

## TinyGL

TinyGL 0.4.1 by Fabrice Bellard (MIT) is vendored unmodified and
built as `/usr/lib/libTinyGL.a` with headers in `/usr/include/GL/`;
the same library is available as the `tinygl` pkg package.
Rendering is software (CPU rasterizer, RGB565 color buffer); the
JapOS backend accelerates the 2D path around it: damage-tracked
conversion, VirtioGPU double-buffered page-flip presentation of the
damaged rectangle when the process owns the GPU master,
damage-only image updates inside libgui windows, and an identical
framebuffer/CPU fallback with no VirtioGPU. `libgui` hosts a
TinyGL context in a window through `gui_gl_create` /
`gui_gl_swap_buffers` (link `-lgui -lTinyGL`), and `<tgl_japos.h>`
exposes fullscreen and offscreen surfaces without the window
manager. Run `gldemo` for a rotating textured, lit cube in a
window, or `gldemo --fullscreen --frames 120` without `ui`. See
[`docs/tinygl.md`](../tinygl.md).

## SDL2

SDL 2.32.10, the last release of the real SDL2 line, is pinned as
the fixed SDL2 version and available as the `sdl2-lib` pkg package
under the zlib license. The port is minimal and honest: upstream
core, events, surfaces and the software renderer unmodified, with
JapOS glue for video and timer. Windows open through libgui when
the desktop is running; fullscreen or no window manager presents
directly through VirtioGPU page flips with framebuffer fallback.
Audio is a silent dummy; threads, joystick, haptics and OpenGL
windows fail with clear errors. Install with `pkg install
sdl2-lib`, run `sdldemo`, and compile programs inside JapOS with
`cc -I/usr/share/sdl2-lib/include app.c -lSDL2 -lgui -o app`. See
[`docs/sdl2.md`](../sdl2.md) for the support matrix. Compiling SDL2
itself inside the guest is not viable; cross-compile on the host
with the package build scripts.
