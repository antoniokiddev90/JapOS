# JapOS GUI IPC and libgui

Graphical apps talk to the window manager (the `ui` command) over a named
IPC service. The app connects to the service named `ui`, creates one or
more windows, draws into a retained canvas, declares simple widgets,
receives mouse, keyboard and widget events, and can post notifications,
use the shared clipboard and start drag-and-drop transfers. Apps should
use the public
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
  as spaces, so all text is a single line. The one exception is
  `GUI_NOTIFY`, where the first `\n` separates title from body (below).
  Clipboard and drag payloads never travel in `text`; they travel in a
  memfd passed with the message.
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
| `GUI_SURFACE_ATTACH` | 21 | `window`, `a,b` = content w,h, `c` = stride in pixels (= w), `d` = w*h*4 bytes, `e` = 0 (XRGB8888); sent with `ipc_send_fd`, passing a memfd of exactly `d` bytes |
| `GUI_PRESENT_RECT` | 22 | `window`, `a,b` = x,y, `c,d` = w,h content rectangle to repaint |
| `GUI_NOTIFY` | 23 | `window` = 0, `a` = urgency (`GUI_NOTIFY_LOW` 0, `GUI_NOTIFY_NORMAL` 1, `GUI_NOTIFY_CRITICAL` 2), `b` = suggested timeout in ms (libgui sends `GUI_NOTIFY_TIMEOUT_MS` = 5000), `text` = `title\nbody` truncated to 127 bytes |
| `GUI_CLIPBOARD_SET` | 24 | `window` = 0, `a` = format, `b` = payload bytes; sent with `ipc_send_fd`, passing a memfd of exactly `b` bytes |
| `GUI_CLIPBOARD_GET` | 25 | `window` = 0, `a` = format; WM answers `GUI_CLIPBOARD_DATA` |
| `GUI_DRAG_START` | 26 | `window` = source window, `a` = format, `b` = payload bytes, `c` = action (`GUI_DRAG_COPY` 1 or `GUI_DRAG_MOVE` 2), `text` = drag label; sent with `ipc_send_fd`, passing a memfd of exactly `b` bytes |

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
window content. The WM tracks up to 16 damage rectangles per window
since the last present: a new rectangle merges with an existing one
only when the union inflates the total area by at most 25%, otherwise
it stays a separate region until the 16-region ceiling forces a merge
into the cheapest region. Present invalidates each region separately,
and screen-level dirty rectangles follow the same merge rule, so two
small changes at opposite corners no longer repaint everything between
them. Composition skips the taskbar, menu, toast and windows that do
not intersect a dirty rectangle; a dirty rectangle fully inside one
window's content, with no widget, frame, menu, toast or taskbar
overlap and nothing above it, is copied straight from the canvas to
the backbuffer, and window shadow/frame/title are only drawn when the
dirty rectangle touches the frame or the visible shadow. Widget
changes repaint their own old and new rectangles, but calling present
after them is harmless and keeps the pattern simple.

Shared surface: a client may attach a memfd as the window canvas with
`GUI_SURFACE_ATTACH` (see `gui_window_pixels` below). The WM checks
the message fields against the window content size, `fstat`s the
received fd and requires exactly `w*h*4` bytes, then `mmap`s it
`MAP_SHARED`, copies the current canvas into it so nothing already
drawn is lost, and uses it as the canvas from then on: primitive
commands, image chunks and composition all read and write the shared
pixels. It answers `GUI_SURFACE_ACK` either way; a failed attach
(wrong size, bad fd, `mmap` failure) keeps the previous canvas and
never drops the client. Re-attaching replaces the previous surface the
same way. The WM `munmap`s and closes its fd when the window is
destroyed, replaced or the client disconnects. Client-to-WM, only
`GUI_SURFACE_ATTACH`, `GUI_CLIPBOARD_SET` and `GUI_DRAG_START` may
carry an fd; none of them can appear inside `GUI_BATCH`, and an fd
attached to any other client message drops the connection, as does a
missing fd on one of those three. WM-to-client, only a successful
`GUI_CLIPBOARD_DATA` and `GUI_EVENT_DROP` may carry an fd; libgui
closes an fd attached to any other message and otherwise handles that
message exactly as it did before these types existed (known messages
are processed, unknown or unsolicited ones are ignored), so a stray fd
never leaks and never kills the client. `GUI_PRESENT_RECT` may be batched like `GUI_PRESENT`; it
adds its rectangle to the window damage regions and then presents all
pending regions, so primitive damage queued before it is repainted
too. The WM event loop sleeps in `poll` until the next timer (clock
minute, caret blink, toast expiry, close deadline, pending Escape,
launch pipes) instead of waking every 50 ms, with mouse-move
coalescing and hover invalidation only on actual hover changes.

Clipboard and drag payloads share two formats: `GUI_CLIPBOARD_TEXT`
(1) is UTF-8 text, which may contain newlines and tabs, and
`GUI_CLIPBOARD_FILES` (2) is one path per line, lines separated by a
single `\n` with no empty lines and no trailing newline on the wire
(paths are stored as given; absolute paths are the convention). A
payload is at most 1 MiB (`GUI_CLIPBOARD_MAX_BYTES` /
`GUI_DRAG_MAX_BYTES`, both 1048576) and contains no NUL byte; the
memfd size must equal the announced byte count exactly. The WM keeps
a single clipboard payload: `GUI_CLIPBOARD_SET` takes over the memfd
and replaces whatever was copied before, in either format (a
zero-byte payload is stored as empty and reads back as an empty
string), and `GUI_CLIPBOARD_GET` for the other format then fails with
`ENOENT` until something is copied in that format.
`GUI_NOTIFY` has no reply: the WM splits `text` at the first `\n` into
title and body (no `\n` means title only), and how urgency and the
suggested timeout map to presentation is the WM's choice.
`GUI_DRAG_START` begins a drag from the source window with the given
label for the drag preview; the WM owns the pointer until the drop or
a cancel (for example Escape, releasing outside any window, or the
source disconnecting), then reports the outcome as below. A second
`GUI_DRAG_START` while a drag is active cancels the previous drag
first (its source gets `GUI_EVENT_DRAG_DONE` with `a` = 0). An
out-of-range format or action, an oversized payload, or a memfd whose
`fstat` size
differs from the announced count is a protocol error and drops the
client, like other malformed messages. These three messages and
`GUI_CLIPBOARD_GET` are never batched: libgui flushes any queued batch
first, so ordering against drawing is preserved, then sends them
directly.

libgui batches drawing, widget, title, icon and present records into
one `GUI_BATCH` IPC message of up to 64 records automatically. The
batch is flushed when it fills, by `gui_present`, `gui_poll_event`,
`gui_create_window`, image drawing, `gui_destroy_window`,
`gui_disconnect`, `gui_flush` and `gui_end_batch`. A queued call
therefore reports argument errors immediately, while a transport error
can surface at the next flush instead. `gui_begin_batch` /
`gui_end_batch` nest: inside an explicit batch, `gui_present` queues
the present record without flushing, so several windows can be drawn
and presented in one IPC message. Handshake, image, sync, notify,
clipboard and drag messages are never batched. The WM validates the whole batch shape and each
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

Images: when the shared surface is available, `gui_draw_image_rgba`
copies only the part of the image clipped to the window content
straight into the shared pixels (converting RGBA to XRGB with the same
alpha blending the WM applies) and sends `GUI_PRESENT_RECT`, with no
pixel bytes on the IPC channel at all. Without a surface it falls
back to the chunk protocol: `GUI_IMAGE_BEGIN` announces an RGBA image (byte order R,G,B,A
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
| `GUI_SURFACE_ACK` | 111 | answer to `GUI_SURFACE_ATTACH`: `window`, `a` = 0 attached or -1 failed, `b` = errno when failed, `c,d` = content w,h |
| `GUI_CLIPBOARD_DATA` | 112 | answer to `GUI_CLIPBOARD_GET`: `window` = 0; on success `a` = format, `b` = payload bytes, sent with `ipc_send_fd` passing a memfd of exactly `b` bytes; on failure `a` = -1, `b` = errno, no fd |
| `GUI_EVENT_DROP` | 113 | `window` = destination window, `a` = format, `b` = payload bytes, `c` = action requested at drag start, `d,e` = content x,y of the drop, `text` empty; sent with `ipc_send_fd`, passing a memfd of exactly `b` bytes |
| `GUI_EVENT_DRAG_DONE` | 114 | `window` = source window, `a` = 1 if the drop was accepted, 0 if cancelled or rejected, `b` = action requested at drag start |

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

Clipboard and drag replies: `GUI_CLIPBOARD_DATA` is the only answer to
`GUI_CLIPBOARD_GET`; when the requested format has never been set (or
is otherwise unavailable) the WM answers the failure form with an
errno in `b` (`ENOENT` is the convention for "nothing copied in that
format") instead of dropping the client. libgui waits up to 5 seconds
for it, queueing normal events that arrive meanwhile exactly as
`gui_sync` and the surface attach wait do; there is no request id, so
an unsolicited or late `GUI_CLIPBOARD_DATA` is discarded (fd closed)
by the next poll or wait instead of being delivered as an event. A
drop delivers the payload to the destination window's client as
`GUI_EVENT_DROP` and the outcome to the source client as
`GUI_EVENT_DRAG_DONE`, both carrying the action requested at drag
start, and the source must only delete moved files when
`GUI_EVENT_DRAG_DONE` reports accepted with `b == GUI_DRAG_MOVE`. Dropping onto the source window
itself is allowed and produces both events on the same connection,
drop first. libgui reads the drop memfd into memory and closes the fd
before delivering the event; a malformed drop (unknown format or
action, size outside 0..1 MiB, missing fd, memfd size mismatch,
embedded NUL) is discarded rather than delivered or treated as a
disconnect.

## libgui API

`#include <gui.h>` and link `-lgui`. One connection per app is the
normal case; one window per connection is the common pattern, but
libgui tracks up to 16 windows per connection and every drawing/widget
call takes the window id returned by `gui_create_window`. All functions
return 0 on success and -1 on error with `errno` set, except
`gui_connect` (NULL on error), `gui_create_window` (window id > 0, or
-1), `gui_poll_event` (1 event, 0 timeout, -1 disconnected) and the
clipboard getters (a `malloc`'d string the caller frees, or NULL with
`errno` set).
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
uint32_t *gui_window_pixels(gui_t *gui, int window, int *stride_pixels);
int gui_present_rect(gui_t *gui, int window, int x, int y, int width, int height);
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
tests use it to measure presented frames instead of queued drawing. With `JAPOS_UI_STATS=1`
the WM also reports `surface_attaches`, `surface_failures`,
`present_rects`, `damage_regions`, `damage_regions_max` and
`compose_fast` counters alongside the compose/present totals.
Zero-size rectangles and zero-radius circles are no-ops returning 0.
Negative sizes, text scale outside 1..4, circle radius above 2000,
image size above 960x660 and unknown window ids fail locally with
`EINVAL` and send nothing. `gui_round_rect` with border
`GUI_TRANSPARENT` (0) draws no border.

`gui_window_pixels` returns a direct pointer to the window canvas as
XRGB8888 pixels (`0x00RRGGBB`, top byte ignored), with
`*stride_pixels` set to the content width when `stride_pixels` is
non-NULL. The first call creates a memfd of `width*height*4` bytes,
`ftruncate`s and `mmap`s it `MAP_SHARED`, flushes any queued drawing
first, attaches it with `GUI_SURFACE_ATTACH` via `ipc_send_fd`, and
waits (up to 5 seconds) for `GUI_SURFACE_ACK`; the WM copies the
existing canvas into the surface before acknowledging, so the pointer
starts out holding whatever was already drawn, and later primitive
commands draw into the same pixels. Later calls return the cached
pointer. The pointer stays valid until `gui_destroy_window` or
`gui_disconnect`, which `munmap` and close the libgui side; the app
must not free it. Write pixels, then call `gui_present_rect` for the
rectangle changed (clipped to the content by the WM; zero size is a
no-op, negative size is `EINVAL`): it also presents any primitive
damage still pending, and like `gui_present` it flushes unless an
explicit batch is open. Plain `gui_present` only repaints primitive
damage, so direct pixel writes need `gui_present_rect`. There is no
fence or double buffering: `gui_present_rect` orders the repaint after
the writes that precede it on the same connection, but writing again
immediately after presenting can race the WM composition and tear;
call `gui_sync` after `gui_present_rect` when the frame must be fully
presented before the pixels are touched again. If attaching fails,
`gui_window_pixels` returns NULL with `errno` set and the window keeps
working through the primitive/image-chunk path; the automatic users
(`gui_draw_image_rgba`, TinyGL swap) try once per window and then use
the fallback without retrying every frame, while an explicit
`gui_window_pixels` call retries the attach.

`gui_draw_image_rgba` uses the shared surface when possible, copying
only the clipped rectangle; otherwise it sends `width*height*4` RGBA
bytes in chunks;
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
    int drop_format;  /* GUI_EV_DROP: GUI_CLIPBOARD_TEXT/FILES */
    int drop_size;    /* GUI_EV_DROP: payload bytes, without the NUL */
    int drop_action;  /* GUI_EV_DROP / GUI_EV_DRAG_DONE: GUI_DRAG_* */
    char *drop_data;  /* GUI_EV_DROP: payload, owned by libgui */
    char text[128];
};

int gui_poll_event(gui_t *gui, struct gui_event *event, int timeout_ms);
int gui_wait_event(gui_t *gui, struct gui_event *event);
```

`GUI_EV_MOUSE`, `GUI_EV_KEY`, `GUI_EV_BUTTON`, `GUI_EV_TEXT`,
`GUI_EV_TEXT_ENTER`, `GUI_EV_CLOSE`, `GUI_EV_FOCUS`, `GUI_EV_DROP`
(113) and `GUI_EV_DRAG_DONE` (114) mirror the wire events above. For
`GUI_EV_DROP`, `window` is the destination window, `x,y` the drop
position in content coordinates, `drop_format`/`drop_size`/
`drop_action` describe the payload and
`drop_data` points to the payload as a NUL-terminated string of
`drop_size` bytes (a file list keeps its `\n` separators). libgui owns
`drop_data`: it stays valid until the next `gui_poll_event` /
`gui_wait_event` call or `gui_disconnect`, whichever comes first, and
the app must not free it; copy it if it must live longer. Drops that
arrive during a synchronous wait (`gui_sync`, clipboard get, surface
attach, window creation) are queued with their payload and delivered
by later polls in order, each with its own `drop_data`. For
`GUI_EV_DRAG_DONE`, `window` is the source window, `kind` is 1 when
the drop was accepted and 0 when it was cancelled or rejected, and
`drop_action` is the action requested at drag start (`GUI_DRAG_COPY` /
`GUI_DRAG_MOVE`). For every other event type
`drop_data` is NULL and the `drop_*` fields are 0. `gui_poll_event` with `timeout_ms` > 0 waits at most that
long, 0 returns immediately, and -1 (or `gui_wait_event`) waits
forever. On timeout it returns 0 with `event.type == GUI_EV_NONE`. On
disconnect or protocol error it returns -1 with
`event.type == GUI_EV_DISCONNECTED` and `errno` set (`ECONNRESET`,
`ENOTCONN`, `EPROTONOSUPPORT`); after that, drawing calls fail with
`ENOTCONN` and the app should exit. A close request is a normal event
(return 1, `GUI_EV_CLOSE`), not a disconnect.

Notifications, clipboard and drag and drop:

```c
int gui_notify(gui_t *gui, const char *title, const char *body, int urgency);
int gui_clipboard_set_text(gui_t *gui, const char *text);
int gui_clipboard_set_files(gui_t *gui, const char *paths);
char *gui_clipboard_get_text(gui_t *gui);
char *gui_clipboard_get_files(gui_t *gui);
int gui_drag_start_text(gui_t *gui, int window, const char *text, int action);
int gui_drag_start_files(gui_t *gui, int window, const char *paths,
                         int action);
```

`gui_notify` posts a desktop notification. `urgency` is
`GUI_NOTIFY_LOW`, `GUI_NOTIFY_NORMAL` or `GUI_NOTIFY_CRITICAL`;
anything else fails with `EINVAL` and sends nothing. NULL title or
body counts as empty, but both empty is `EINVAL`. Newlines in the
title become spaces; libgui joins title and body with a single `\n`
(omitted when one side is empty), truncates the result to 127 bytes,
suggests a 5000 ms timeout (`GUI_NOTIFY_TIMEOUT_MS`) and does not wait
for a reply, so a long title can crowd out the body: keep both short.

The clipboard setters copy the payload into a fresh memfd and hand it
to the WM, which keeps it as the single clipboard payload described
above, replacing any previous copy in either format;
the caller's string only needs to live for the call. `text` may
contain newlines and tabs; `paths` is one path per line separated by
`\n` (trailing newlines are stripped before sending; empty lines,
`\r` and other control characters are `EINVAL`). An empty string is
allowed and stores an empty payload. NULL is `EINVAL`, and a payload
over `GUI_CLIPBOARD_MAX_BYTES` (1 MiB) fails with `EMSGSIZE` before
anything is sent. The getters are synchronous: they flush, send
`GUI_CLIPBOARD_GET` and wait up to 5 seconds for `GUI_CLIPBOARD_DATA`,
queueing normal events (including drops, with payload) for the next
poll, then read the returned memfd, close it and return the payload
as a `malloc`'d NUL-terminated string the caller frees with `free`.
The file getter returns the stored lines exactly as set, `\n`
separators included and no trailing newline added. On failure they
return NULL with `errno` set: the WM's errno when it answers the
failure form (for example `ENOENT` when nothing was copied in that
format), `ETIMEDOUT` after 5 seconds, `EMSGSIZE` for an oversized
reply, or `EPROTONOSUPPORT` for a reply in the wrong format, without
an fd, with a memfd size that differs from the announced size, or
with an embedded NUL. Those reply errors do not disconnect the
client.

`gui_drag_start_text` / `gui_drag_start_files` start a drag from
`window` with the same payload rules as the clipboard setters, except
an empty payload is `EINVAL` (there is nothing to drag) and the limit
is `GUI_DRAG_MAX_BYTES` (also 1 MiB, `EMSGSIZE` above it). `action`
must be `GUI_DRAG_COPY` or `GUI_DRAG_MOVE`; the drag label sent to
the WM is the first line of the payload, truncated to 127 bytes with
control characters shown as spaces. The call returns as soon as the
WM has the request; the outcome arrives as `GUI_EV_DRAG_DONE` on the
source window, and the destination window (possibly in another app,
possibly the same window) receives `GUI_EV_DROP`. Starting a drag is
normally done from a mouse-down-plus-motion handler; libgui does not
track the pointer itself.

All seven calls flush any queued drawing batch first and are never
batched themselves, including inside an explicit
`gui_begin_batch`/`gui_end_batch` pair (the batch depth is unchanged,
later drawing simply starts a new batch).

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
- Notify/clipboard/drag argument errors (urgency or action out of
  range, NULL or empty-where-forbidden payload, malformed file list,
  unknown drag window): -1 with `EINVAL`, nothing sent. A payload over
  1 MiB: -1 (or NULL from a getter) with `EMSGSIZE`. Clipboard get
  with nothing copied in that format: NULL with the WM's errno
  (`ENOENT` by convention); no answer in 5 seconds: `ETIMEDOUT`.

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
converts only the damaged rectangle directly into the shared window
surface and presents it with `gui_present_rect` (falling back to the
image-chunk path when no surface can be attached), and `gui_gl_stats`
reports frames,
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
damaged regions of each window (up to 16, merged only when the union
barely inflates the area) and composes only dirty screen rectangles, on the VirtioGPU scanout when available and on the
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
scale 1..4, image at most 960x660 RGBA per draw, clipboard and drag
payloads at most 1 MiB each, notification title plus body at
most 127 bytes, and no resize event
(window size is fixed at creation; the user can move and minimize but
not resize). Copy/paste and drag and drop fit the same shapes:
`files` copies the selection with `gui_clipboard_set_files`, pastes
with `gui_clipboard_get_files` and starts drags with
`gui_drag_start_files`, handling `GUI_EV_DROP` (file lists) and
`GUI_EV_DRAG_DONE` (delete the originals only after an accepted move);
`notes` pastes with `gui_clipboard_get_text`, accepts text drops into
its buffer and posts `gui_notify` after saving.
