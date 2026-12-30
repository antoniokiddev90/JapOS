# JapOS GUI IPC and libgui

Graphical apps talk to the window manager (the `ui` command) over a named
IPC service. The app connects to the service named `ui`, creates one or
more windows, draws into a retained canvas, declares simple widgets, and
receives mouse, keyboard and widget events. Apps should use the public
`libgui` API in `<gui.h>`; the wire protocol below is what `libgui` and
the window manager speak, and is documented for anyone implementing
another client or working on the window manager itself.

Files:

| File | Role |
| --- | --- |
| `userland/gui/gui_protocol.h` | Wire protocol shared by libgui and the WM |
| `userland/libc/include/gui.h` | Public API, installed as `/usr/include/gui.h` |
| `userland/gui/gui.c` | libgui implementation, installed as `/usr/lib/libgui.a` |
| `userland/utils/guidemo.c` | Demo/test client using only the public API |
| `userland/utils/guibench.c` | Synchronized frame benchmark using only the public API |
| `userland/ui/ui.c` | The window manager (server side) |

Inside JapOS an app is one C file linked against libgui:

```sh
cc app.c -lgui -o app
./app
```

This works because the JapOS `cc` driver forwards `-l`/`-L` to the JapOS
`ld`, always adds `-L/usr/lib`, and links `/usr/lib/libc.a` last; `ld`
collects every `-L` directory before resolving `-l` names, so `-lgui`
finds `/usr/lib/libgui.a` regardless of argument order. The window
manager must already be running: start `ui` first, then run the app from
another shell, or launch it from the desktop. If no WM is listening,
`gui_connect` fails immediately (see Errors).

## Wire protocol

Transport is the kernel IPC described in `docs/kernel-ipc.md`:
`ipc_connect("ui", 0)` gives a message-oriented endpoint, one send is
one receive, messages are at most 16384 bytes, each direction queues at
most 32 messages / 256 KiB, and endpoints work with `poll`. A blocking
send waits when the queue is full, so a client that draws faster than
the WM drains is throttled instead of losing messages.

Every message starts with this header (`struct gui_msg`, 172 bytes, all
fields native little-endian, no padding):

```c
#define GUI_MAGIC 0x47554931u
#define GUI_PROTOCOL_VERSION 1

struct gui_msg {
    uint32_t magic;    /* GUI_MAGIC */
    uint16_t version;  /* GUI_PROTOCOL_VERSION */
    uint16_t type;     /* GUI_* below */
    uint32_t window;   /* window id, 0 before a window exists */
    int32_t a, b, c, d, e, f;
    uint32_t color;
    uint32_t color2;
    char text[128];    /* NUL-terminated, at most 127 chars */
};

struct gui_image_chunk {
    struct gui_msg head;
    uint8_t data[16384 - sizeof(struct gui_msg)];  /* 16212 bytes */
};
```

Rules:

- The first message on a connection must be `GUI_HELLO`; the WM answers
  `GUI_WELCOME`. A second `GUI_HELLO`, a bad magic/version, an unknown
  type, a message for a window the client does not own, or an
  out-of-range field makes the WM drop the whole client connection.
  libgui validates the known limits locally so normal apps never trip
  this.
- Except for `GUI_IMAGE_DATA`, every message is exactly
  `sizeof(struct gui_msg)` bytes.
- `text` is UTF-8, truncated to 127 bytes; control characters are shown
  as spaces, so all text is a single line.
- Colors are `0xAARRGGBB`. Alpha 255 is opaque, 1..254 blends with the
  canvas, and alpha 0 in a drawing color is treated as opaque (the
  exception is `GUI_ROUND_RECT` border color 0, which means no border,
  and image pixels with alpha 0, which are skipped). Use
  `GUI_RGB(r,g,b)` / `GUI_RGBA(r,g,b,a)` or the `GUI_BLACK`-style
  constants from `<gui.h>`.
- Text uses an 8x16 font at scale 1 (`GUI_FONT_WIDTH` x
  `GUI_FONT_HEIGHT`), integer scales 1..4. Glyphs cover Latin-1, so
  Portuguese accents work when sent as UTF-8; anything else shows `?`.
  `gui_text_width` counts UTF-8 characters, 8*scale pixels each.
- Coordinates are content-relative: (0,0) is the top-left of the window
  content, below the title bar. Drawing is clipped to the content.

### Client to WM

| Type | Value | Fields |
| --- | --- | --- |
| `GUI_HELLO` | 1 | `text` = app name |
| `GUI_CREATE_WINDOW` | 2 | `a` = content width, `b` = content height, `text` = title |
| `GUI_SET_ICON` | 3 | `window`, `text` = icon name |
| `GUI_DESTROY_WINDOW` | 4 | `window` |
| `GUI_SET_TITLE` | 5 | `window`, `text` = title |
| `GUI_CLEAR` | 6 | `window`, `color` |
| `GUI_FILL_RECT` | 7 | `window`, `a,b` = x,y, `c,d` = w,h, `color` |
| `GUI_ROUND_RECT` | 8 | `window`, `a,b` = x,y, `c,d` = w,h, `e` = radius, `color` = fill, `color2` = border (0 = none) |
| `GUI_LINE` | 9 | `window`, `a,b` = x1,y1, `c,d` = x2,y2, `color` |
| `GUI_CIRCLE` | 10 | `window`, `a,b` = cx,cy, `c` = radius (max 2000), `d` = filled, `color` |
| `GUI_TEXT` | 11 | `window`, `a,b` = x,y, `c` = scale 1..4, `color`, `text` |
| `GUI_PRESENT` | 12 | `window` |
| `GUI_BUTTON` | 13 | `window`, `a` = widget id, `b,c` = x,y, `d,e` = w,h, `text` = label |
| `GUI_TEXTBOX` | 14 | `window`, `a` = widget id, `b,c` = x,y, `d,e` = w,h, `text` = initial content |
| `GUI_LABEL` | 15 | `window`, `a` = widget id, `b,c` = x,y, `color` (0 = black), `text` |
| `GUI_WIDGET_REMOVE` | 16 | `window`, `a` = widget id |
| `GUI_IMAGE_BEGIN` | 17 | `window`, `a,b` = x,y, `c,d` = w,h, `e` = w*h*4 bytes |
| `GUI_IMAGE_DATA` | 18 | `window`, `a` = byte offset, `b` = bytes in this chunk, then `b` RGBA bytes |
| `GUI_BATCH` | 19 | `a` = record count (1..64), then that many `gui_msg` records |
| `GUI_SYNC` | 20 | no fields; WM answers `GUI_SYNC_ACK` after presenting |

The icon name is a basename: the WM loads `/usr/share/icons/<name>.png`
(for example `notes`, `files`, `term`, `snake`) and falls back to a
generic icon when the file is missing. An empty title falls back to the
app name from `GUI_HELLO`; an empty icon name resets to the generic
icon.

Window content size is clamped by the WM to at least 120x80 and at most
960x660 (further limited by the screen: the VirtioGPU preferred mode,
1280x800 under QEMU, or the 1024x768 framebuffer fallback).
`GUI_WINDOW_CREATED` reports the actual size. The WM supports 16
clients, 16 windows in total and 32 widgets per window.

Drawing goes into a retained per-window canvas: it survives the window
being covered, moved or minimized, and there is no expose/redraw event.
Widgets are composited above the canvas. Drawing commands only change
the canvas; send `GUI_PRESENT` after a batch to make the WM repaint the
window content. The WM tracks the bounding box of drawing commands
since the last present per window, so present repaints only the damaged
rectangle, not the whole content. Widget changes repaint their own
old and new rectangles, but calling present after them is harmless and
keeps the pattern simple.

libgui batches drawing, widget, title, icon and present records into
one `GUI_BATCH` IPC message of up to 64 records automatically. The
batch is flushed when it fills, by `gui_present`, `gui_poll_event`,
`gui_create_window`, image drawing, `gui_destroy_window`,
`gui_disconnect`, `gui_flush` and `gui_end_batch`. A queued call
therefore reports argument errors immediately, while a transport error
can surface at the next flush instead. `gui_begin_batch` /
`gui_end_batch` nest: inside an explicit batch, `gui_present` queues
the present record without flushing, so several windows can be drawn
and presented in one IPC message. Handshake, image and sync messages
are never batched. The WM validates the whole batch shape and each
record with the same rules as single messages; a malformed record
drops the connection, exactly as a malformed single message does.

Re-sending a widget message with an existing id replaces that widget
(position, size, text and type). That is how a label is updated. Beware
that re-sending a textbox also resets its content and cursor to the
given initial text, so create textboxes once and only re-send them when
you really want to replace the content. Button and textbox sizes are
clamped to at least 16x16 and at most the content size; a label is one
16-pixel line sized to its text. Widget ids are chosen by the app,
must be >= 0 and unique within the window.

Images: `GUI_IMAGE_BEGIN` announces an RGBA image (byte order R,G,B,A
per pixel, row-major, no padding), then `GUI_IMAGE_DATA` messages carry
the pixels in order, at most 16212 bytes each; the chunk length is the
message size minus the header, and `a`/`b` repeat the offset and length
for checking. Width is at most 960 and height at most 660, and
`e` must equal w*h*4. The WM blits the image into the canvas, blending
per-pixel alpha, once the last chunk arrives; a following
`GUI_PRESENT` shows it. Send the whole image before any other message
on that window.

### WM to client

| Type | Value | Fields |
| --- | --- | --- |
| `GUI_WELCOME` | 100 | `a` = screen width, `b` = screen height |
| `GUI_WINDOW_CREATED` | 101 | `window` = new id, `a,b` = actual content w,h |
| `GUI_EVENT_MOUSE` | 102 | `window`, `a,b` = content x,y, `c` = buttons, `d` = wheel, `e` = kind |
| `GUI_EVENT_KEY` | 103 | `window`, `a` = keysym, `b` = 1 if a character |
| `GUI_EVENT_BUTTON` | 104 | `window`, `a` = widget id |
| `GUI_EVENT_TEXT` | 105 | `window`, `a` = widget id, `text` = current content |
| `GUI_EVENT_TEXT_ENTER` | 106 | `window`, `a` = widget id, `text` = current content |
| `GUI_EVENT_CLOSE` | 107 | `window` |
| `GUI_EVENT_FOCUS` | 108 | `window`, `a` = 1 focused, 0 unfocused |
| `GUI_SYNC_ACK` | 110 | answer to `GUI_SYNC`, sent after the WM presents |

Mouse: `c` is a button bitmask (`GUI_MOUSE_LEFT` 1, `GUI_MOUSE_RIGHT`
2, `GUI_MOUSE_MIDDLE` 4), `d` is wheel steps (positive up), and `e` is
`GUI_MOUSE_MOVE` 0, `GUI_MOUSE_DOWN` 1 or `GUI_MOUSE_UP` 2. Events go
to the focused window while the pointer is inside its content. A press
or release on a button/textbox widget is consumed by the widget and
does not also produce a mouse event; wheel events arrive as kind
`GUI_MOUSE_MOVE` with `wheel != 0`. Mouse-move events can arrive at a
high rate: coalesce them (only react to the latest position, or
throttle label updates) instead of doing heavy work per event.

Keyboard: events go to the focused window only. `a` is the Unicode
codepoint for character keys (`b` = 1), including accented letters, or
one of `GUI_KEY_BACKSPACE` 8, `GUI_KEY_TAB` 9, `GUI_KEY_ENTER` 10,
`GUI_KEY_ESCAPE` 27, `GUI_KEY_UP` 1001, `GUI_KEY_DOWN` 1002,
`GUI_KEY_LEFT` 1003, `GUI_KEY_RIGHT` 1004, `GUI_KEY_DELETE` 1005,
`GUI_KEY_HOME` 1006, `GUI_KEY_END` 1007, `GUI_KEY_PAGE_UP` 1008,
`GUI_KEY_PAGE_DOWN` 1009. Two keys are intercepted by the WM: Tab moves
widget focus within the window (and Alt+Tab cycles windows), and when a
textbox has widget focus, editing keys (characters, Backspace, Delete,
arrows, Home, End) are consumed by the textbox, Enter produces
`GUI_EVENT_TEXT_ENTER`, every content change produces
`GUI_EVENT_TEXT`, and Escape just removes widget focus. Other keys
still reach the app as `GUI_EVENT_KEY` even while a textbox is focused.
A focused button is activated by Enter or Space, producing
`GUI_EVENT_BUTTON`, as does releasing the mouse button inside it.

Focus and close: `GUI_EVENT_FOCUS` reports window focus changes; a new
window starts focused. Clicking the window close button sends
`GUI_EVENT_CLOSE`; the app should destroy the window and exit (or at
least destroy that window). If the app ignores it, the WM destroys the
window itself after about 1.5 seconds. Closing the IPC connection, for
any reason including process exit, destroys all of the client's
windows.

## libgui API

`#include <gui.h>` and link `-lgui`. One connection per app is the
normal case; one window per connection is the common pattern, but
libgui tracks up to 16 windows per connection and every drawing/widget
call takes the window id returned by `gui_create_window`. All functions
return 0 on success and -1 on error with `errno` set, except
`gui_connect` (NULL on error), `gui_create_window` (window id > 0, or
-1) and `gui_poll_event` (1 event, 0 timeout, -1 disconnected).
`gui_disconnect(NULL)` is a no-op. Text arguments longer than 127 bytes
are truncated; NULL text is treated as empty where that makes sense.

Connection and windows:

```c
gui_t *gui_connect(const char *app_name);
void gui_disconnect(gui_t *gui);
int gui_fd(gui_t *gui);
int gui_screen_size(gui_t *gui, int *width, int *height);
int gui_create_window(gui_t *gui, const char *title, int width, int height,
                      const char *icon_name);
int gui_destroy_window(gui_t *gui, int window);
int gui_window_size(gui_t *gui, int window, int *width, int *height);
int gui_set_title(gui_t *gui, int window, const char *title);
int gui_set_icon(gui_t *gui, int window, const char *icon_name);
```

`gui_connect` connects to the `ui` service, sends `GUI_HELLO` and waits
(up to 5 seconds) for `GUI_WELCOME`, so `gui_screen_size` is valid as
soon as it returns. `gui_create_window` likewise waits for
`GUI_WINDOW_CREATED` and then sends the icon if `icon_name` is non-NULL
and non-empty; events that arrive during either handshake are queued
inside libgui and delivered by the next `gui_poll_event`, in order.
`gui_window_size` reports the actual (clamped) content size; use it,
not the requested size, for layout. `gui_fd` exposes the IPC fd for
apps that multiplex with `poll` over other fds: when it is readable,
call `gui_poll_event(gui, &event, 0)`; never read the fd directly.
`gui_disconnect` destroys any remaining windows, closes the connection
and frees the handle.

Drawing (all take `gui` and `window` first):

```c
int gui_clear(gui_t *gui, int window, gui_color_t color);
int gui_fill_rect(gui_t *gui, int window, int x, int y, int width, int height,
                  gui_color_t color);
int gui_round_rect(gui_t *gui, int window, int x, int y, int width, int height,
                   int radius, gui_color_t color, gui_color_t border);
int gui_line(gui_t *gui, int window, int x1, int y1, int x2, int y2,
             gui_color_t color);
int gui_circle(gui_t *gui, int window, int cx, int cy, int radius, int filled,
               gui_color_t color);
int gui_text(gui_t *gui, int window, int x, int y, int scale,
             gui_color_t color, const char *text);
int gui_text_width(const char *text, int scale);
int gui_text_height(int scale);
int gui_draw_image_rgba(gui_t *gui, int window, int x, int y, int width,
                        int height, const uint8_t *pixels);
int gui_draw_image_file(gui_t *gui, int window, const char *path, int x, int y,
                        int width, int height);
int gui_present(gui_t *gui, int window);
int gui_flush(gui_t *gui);
int gui_begin_batch(gui_t *gui);
int gui_end_batch(gui_t *gui);
int gui_sync(gui_t *gui);
```

Drawing calls are queued into the automatic IPC batch described above;
`gui_present` queues the present record and flushes unless an explicit
`gui_begin_batch` is open. `gui_flush` sends any queued records now.
`gui_sync` flushes, asks the WM for a sync acknowledgement and waits
(up to 5 seconds) until the WM has composed and presented everything
sent so far, queueing any events that arrive meanwhile; benchmarks and
tests use it to measure presented frames instead of queued drawing.
Zero-size rectangles and zero-radius circles are no-ops returning 0.
Negative sizes, text scale outside 1..4, circle radius above 2000,
image size above 960x660 and unknown window ids fail locally with
`EINVAL` and send nothing. `gui_round_rect` with border
`GUI_TRANSPARENT` (0) draws no border.

`gui_draw_image_rgba` sends `width*height*4` RGBA bytes in chunks;
pixels are not copied after the call returns, so the buffer only needs
to live for the call. `gui_draw_image_file` decodes a JPEG or PNG file
with stb_image inside libgui (other formats are not compiled in),
preserves alpha, and scales with nearest-neighbor: both `width` and
`height` positive stretches to exactly that size; one of them <= 0
preserves the aspect ratio from the other; both <= 0 uses the natural
size, shrunk to fit 960x660 if needed. A missing file fails with the
`fopen` errno (for example `ENOENT`); an undecodable or oversized file
fails with `EINVAL`. Decoding happens on every call, so decode once by
drawing once into the retained canvas, not per frame.

Widgets:

```c
int gui_button(gui_t *gui, int window, int id, int x, int y, int width,
               int height, const char *label);
int gui_textbox(gui_t *gui, int window, int id, int x, int y, int width,
                int height, const char *initial);
int gui_label(gui_t *gui, int window, int id, int x, int y,
              gui_color_t color, const char *text);
int gui_widget_remove(gui_t *gui, int window, int id);
```

Events:

```c
struct gui_event {
    int type;     /* GUI_EV_* */
    int window;
    int x, y;     /* mouse content coordinates */
    int buttons;  /* GUI_MOUSE_LEFT/RIGHT/MIDDLE bitmask */
    int wheel;    /* wheel steps, positive up */
    int kind;     /* mouse: GUI_MOUSE_MOVE/DOWN/UP;
                     key: 1 if character; focus: 1 if focused */
    int key;      /* keysym / codepoint */
    int widget;   /* widget id for button/text events */
    char text[128];
};

int gui_poll_event(gui_t *gui, struct gui_event *event, int timeout_ms);
int gui_wait_event(gui_t *gui, struct gui_event *event);
```

`GUI_EV_MOUSE`, `GUI_EV_KEY`, `GUI_EV_BUTTON`, `GUI_EV_TEXT`,
`GUI_EV_TEXT_ENTER`, `GUI_EV_CLOSE` and `GUI_EV_FOCUS` mirror the wire
events above. `gui_poll_event` with `timeout_ms` > 0 waits at most that
long, 0 returns immediately, and -1 (or `gui_wait_event`) waits
forever. On timeout it returns 0 with `event.type == GUI_EV_NONE`. On
disconnect or protocol error it returns -1 with
`event.type == GUI_EV_DISCONNECTED` and `errno` set (`ECONNRESET`,
`ENOTCONN`, `EPROTONOSUPPORT`); after that, drawing calls fail with
`ENOTCONN` and the app should exit. A close request is a normal event
(return 1, `GUI_EV_CLOSE`), not a disconnect.

### Errors

- No WM running: `gui_connect` returns NULL with `errno ==
  ECONNREFUSED` and prints a message to stderr naming the `ui` service.
  Apps should add their own hint, for example "start ui first", and
  exit nonzero. Other connect failures (timeout `ETIMEDOUT` after 5
  seconds, disconnect during the handshake) also print and set `errno`.
- Invalid arguments (NULL handle, unknown window, negative widget id,
  out-of-range size/scale/radius): -1 with `EINVAL`, nothing sent.
- Too many windows on one connection (16): `gui_create_window` fails
  with `ENOSPC`. If the WM itself is out of windows, creation times out
  with `ETIMEDOUT` and a late `GUI_WINDOW_CREATED` is destroyed by
  libgui instead of leaking.
- Image file errors: see `gui_draw_image_file` above. A failure in the
  middle of sending image chunks marks the connection disconnected,
  because the WM would be left waiting for the rest of the image.

## Complete example

A counter window. Save as `app.c` inside JapOS, build with
`cc app.c -lgui -o app`, start `ui`, then run `./app`.

```c
#include <errno.h>
#include <gui.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    gui_t *gui = gui_connect("counter");
    if (!gui) {
        fprintf(stderr, "counter: start the window manager first (ui)\n");
        return 1;
    }
    int win = gui_create_window(gui, "Counter", 320, 200, "settings");
    if (win < 0) {
        fprintf(stderr, "counter: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_clear(gui, win, GUI_RGB(238, 242, 247));
    gui_text(gui, win, 20, 16, 2, GUI_BLACK, "Counter");
    gui_button(gui, win, 1, 20, 70, 140, 38, "Click me");
    gui_label(gui, win, 2, 180, 80, GUI_BLACK, "Clicks: 0");
    gui_present(gui, win);
    int clicks = 0;
    for (;;) {
        struct gui_event event;
        if (gui_wait_event(gui, &event) < 0) break;
        if (event.type == GUI_EV_CLOSE) break;
        if (event.type == GUI_EV_KEY && event.key == GUI_KEY_ESCAPE) break;
        if (event.type == GUI_EV_BUTTON && event.widget == 1) {
            char line[64];
            clicks++;
            snprintf(line, sizeof(line), "Clicks: %d", clicks);
            gui_label(gui, win, 2, 180, 80, GUI_BLACK, line);
            gui_present(gui, win);
        }
    }
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return 0;
}
```

`guibench` (source `userland/utils/guibench.c`) creates a fixed set of
windows, draws the same primitive mix every frame and calls `gui_sync`
per frame, printing fps and ms per frame; run it with the WM on the
GPU path and again with `JAPOS_UI_FORCE_CPU=1` for an A/B measurement,
and start the WM with `JAPOS_UI_STATS=1` for compose/present counters.

TinyGL contexts in windows: `gui_gl_create(gui, window)` creates a
TinyGL context sized to the window content, `gui_gl_swap_buffers(gl)`
presents only the damaged rectangle, and `gui_gl_stats` reports frames,
damage and convert/present time. Link `-lgui -lTinyGL` and include
`<GL/gl.h>`; see `docs/tinygl.md` for the full API, the fullscreen
`<tgl_japos.h>` surface and the CPU fallback rules. `gldemo` is the
reference app.

`guidemo` (source `userland/utils/guidemo.c`) is the larger reference:
drawing primitives, an optional JPG/PNG argument drawn with
`gui_draw_image_file`, a counter button, a textbox echoing on Enter,
and mouse/key/focus status labels. Run `guidemo` or
`guidemo photo.jpg` with the WM up.

## Timers and games

There is no timer event; use the poll timeout as the frame clock and
`clock_gettime(CLOCK_MONOTONIC, ...)` for pacing:

```c
for (;;) {
    struct gui_event event;
    int result = gui_poll_event(gui, &event, 16);
    if (result < 0) break;
    if (result == 1) {
        if (event.type == GUI_EV_CLOSE) break;
        handle_input(&event);
        continue;
    }
    step_game();
    draw_game();
    gui_present(gui, win);
}
```

Drain pending input before stepping (poll with 0 in a loop, or keep the
latest mouse position / key state) so a burst of mouse-move events does
not delay the frame. Drawing calls are batched by libgui into IPC
messages of up to 64 records, and the WM coalesces presents when a
client runs ahead, but a frame with hundreds of primitives still costs
WM drawing time: redraw only what changed (erase the old sprite with a
filled rect, draw the new one), batch static scenery once into the
retained canvas, and present once per frame. The WM repaints only the
damaged bounding box of each window and composes only dirty screen
rectangles, on the VirtioGPU scanout when available and on the
framebuffer otherwise, with identical visible behavior.

## Guide for the phase-3 apps

Desktop entries live in `share/applications/<name>.desktop` with
`Exec=/usr/apps/<name>` and `Icon=<name>`; use the same name as the
`gui_connect` app name, the window icon and the binary. Suggested
shapes:

- `files`: canvas or labels for the directory listing plus mouse
  hit-testing (or one button per entry, at most 32 widgets); wheel
  events scroll; double-click timing is the app's job (track
  `GUI_MOUSE_DOWN` times). Icons come from `gui_draw_image_file` on
  `/usr/share/icons/folder.png` / `file.png`, drawn once per listing.
- `notes`: a textbox only holds 127 chars, so a real editor keeps its
  own text buffer, draws lines with `gui_text` (split lines into
  <=127-byte calls), and edits from `GUI_EV_KEY` events (codepoints,
  Backspace, Delete, arrows, Home/End, Enter). Use textboxes only for
  short fields such as the file name.
- `term`: same pattern as notes: own line buffer, `gui_text` per line,
  keys forwarded to the shell; multiplex the shell output fd with
  `gui_fd(gui)` using `poll`, then `gui_poll_event(gui, &event, 0)`.
- `tasks`: textbox + Add button + one label/button pair per task
  (remember the 32-widget limit; paginate or draw rows on the canvas
  and hit-test mouse clicks for longer lists).
- `image_viewer`: `gui_draw_image_file` with one dimension <= 0 to
  preserve aspect, or both <= 0 for natural size fitted to 960x660;
  redraw only when the image or zoom changes. JPEG and PNG only.
- `snake`, `tetris`, `pong`: timer loop above; arrows/WASD from
  `GUI_EV_KEY` (note a focused textbox would eat arrows, so games use
  no textboxes), `GUI_EV_FOCUS` with `kind == 0` is a good auto-pause
  signal, Escape quits. Draw the board once, then only changed cells.

Limits to design around: content at most 960x660, 32 widgets per
window, 127-byte text per call/widget, textbox content 127 bytes, text
scale 1..4, image at most 960x660 RGBA per draw, and no resize event
(window size is fixed at creation; the user can move and minimize but
not resize).
