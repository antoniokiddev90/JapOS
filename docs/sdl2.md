# SDL2 on JapOS

JapOS has a minimal port of SDL 2.32.10, the last release of the
real SDL2 line before SDL2 entered maintenance mode. It is pinned
as the fixed SDL2 version for JapOS and shipped as the `sdl2-lib`
pkg package. SDL is copyright Sam Lantinga and contributors under
the zlib license; the JapOS glue is MIT.

Install and use it with:

```sh
pkg update
pkg install sdl2-lib
sdldemo
cc -I/usr/share/sdl2-lib/include app.c -lSDL2 -lgui -o app
```

Headers install under `/usr/share/sdl2-lib/include/SDL2`, so both
`<SDL.h>` with the `-I` flag above and `<SDL2/SDL.h>` work. The
`-lgui` link is required because the video driver uses libgui when
the desktop is running.

## How the port is built

The upstream SDL sources are unmodified. The package carries the
minimal-configuration subset: core, events, video core, the
upstream software renderer, surfaces and pixel conversion, stdlib,
libm, file/RWops, and the upstream dummy or disabled drivers for
audio, joystick, haptic, sensor, loadso, filesystem, locale, misc
and power. JapOS adds only its own files:

- `SDL_config.h` platform configuration and a small
  `SDL_endian.h` platform header, installed over the upstream
  dispatcher and endian headers because the JapOS chibicc has no
  inline assembly or builtin byte swap. The upstream files remain
  unmodified in the package source tree.
- A video driver that registers through the bootstrap slot the
  upstream video core reserves for the dummy driver and reports
  itself as `japos` from `SDL_GetCurrentVideoDriver`.
- A timer implementation on the monotonic clock.
- `sdldemo`, using only the public API.

The dynapi is disabled because JapOS has no dlopen, which is the
upstream-supported configuration for static platforms.

## Video, events and fallback

`SDL_CreateWindow` without `SDL_WINDOW_FULLSCREEN` opens a libgui
window when the window manager is running, clamped to the libgui
content limits of 960x660. With `SDL_WINDOW_FULLSCREEN`, or when
no window manager is running, the window is a direct surface:
`/dev/gpu0` VirtioGPU master with two scanout buffers, damage
rectangle writes, page flip and fence when the GPU is present, and
the `/dev/fb0` framebuffer blit path with software presentation
when it is not. Only one direct window can exist at a time, and a
busy GPU master with no framebuffer access fails with a clear
error instead of drawing over the desktop.

The window framebuffer is a 32-bit CPU surface, ABGR8888 in a libgui window so its bytes are the RGBA order libgui expects, and ARGB8888 in direct mode matching the GPU and framebuffer words. The upstream
software renderer draws into it, and `SDL_RenderPresent` sends only
the damaged rectangles: as image updates over libgui IPC in a
window, as GPU buffer writes plus page flip fullscreen, or as
framebuffer blits on the CPU fallback. Rendering is identical on
every path; only presentation changes.

Events come from libgui in a window and from the console keyboard
plus `/dev/mouse` in direct mode: keyboard presses with text
input, mouse motion, buttons and wheel, window close and focus,
and quit. The window manager and the console report key presses
only, so key-up is synthesized through SDL autorelease.

## Support matrix

Supported: `SDL_Init`/`SDL_Quit` with video, events and timer;
windows as above; the software renderer with clear, points, lines,
rectangles, filled rectangles, texture copy and copy-ex, render
targets and present; surfaces, blits, fills and pixel formats;
streaming and static textures with update and lock; events as
above; `SDL_GetTicks`, `SDL_GetTicks64`, `SDL_Delay`,
`SDL_GetPerformanceCounter` and `SDL_GetPerformanceFrequency`;
`SDL_GetError`, `SDL_Log`, hints, in-memory clipboard text, RWops
file access and the SDL standard library functions.

Not supported: audio is the upstream dummy driver and is silent;
joystick, game controller, haptic, sensor and HIDAPI are disabled;
threads are disabled because JapOS has no pthread yet, so
`SDL_CreateThread` and SDL_AddTimer callbacks fail with a clear error because they need a thread;
OpenGL, Vulkan and Metal windows fail in `SDL_CreateWindow` with
an explanatory error; `SDL_CreateRenderer` with
`SDL_RENDERER_ACCELERATED` or `SDL_RENDERER_PRESENTVSYNC` fails
because only the software renderer exists; shared library loading
is disabled; filesystem base and preference paths use the dummy
driver; direct fullscreen has no visible cursor, although mouse
events still arrive.

## Demo

`sdldemo` draws animated bars, a rotating checker texture, a
player square moved by arrows or mouse click, a mouse crosshair
and an fps counter in the window title. Space pauses, the wheel
resizes the square, q or Escape quits.

```sh
sdldemo
sdldemo --frames 120
sdldemo --fullscreen --frames 120
```

Every run prints one line with driver, window size, frames and
measured fps.

Compiling an SDL program inside JapOS with the native `cc` is the
intended command above, and the headers parse with chibicc, but in
the QEMU test environment `cc -c` on a program including
`<SDL2/SDL.h>` did not finish within 180 seconds, with or without
the window manager running. Cross-compiling on the host with the
package `build.sh` pattern is the supported path for now; the
native compile is a documented limit, not a silent failure.
