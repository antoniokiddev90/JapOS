# Desktop

The graphical desktop is `/bin/ui`, started with the shell `ui`
builtin or automatically when `system.gui_boot=yes`. It uses
VirtioGPU when available (preferred mode, 1280x800 with QEMU's
default virtio-gpu-pci, double-buffered scanout, page flips and
hardware cursor) and falls back to the Multiboot2 framebuffer
(normally 1024x768) with the same features and a software cursor.
The chosen path is logged to stderr. Apps talk to it through
libgui; see [`docs/desktop.md`](../desktop.md) and
[`docs/gui-ipc.md`](../gui-ipc.md).

![Desktop with the start menu open](images/desktop-menu.png)

## Layout

- **Desktop**: wallpaper, theme, font scale and icon size from the
  `desktop.*` keys in `/etc/japos.conf`, applied live. Icons come
  from `/usr/share/applications/*.desktop` and
  `~/Desktop/*.desktop`; click to select, double-click or Enter to
  launch. Graphical apps live in `/usr/apps/`.
- **Taskbar and start menu**: start button with the app list,
  wallpaper switcher, Sound and Power, Restart and Shut down (each
  changes to a confirm label after the first click; only the second
  click syncs filesystems and requests the action); four workspace
  buttons plus an `All` window overview; one button per open window
  on the current workspace; clock and date.
- **Windows**: rounded corners, soft shadow, translucent taskbar,
  menu and notifications, short fade/slide animations, title bar
  with icon, minimize and close buttons, drag by the title bar,
  click to focus. Windows are not resizable yet, and content is up
  to 960x660.

The desktop icons and wallpapers are generated artwork; replacing
the files in `/usr/share/icons/` and `/usr/share/wallpapers/` (same
base names, PNG or JPG) is enough to use different art.

## Workspaces and overview

![Window overview](images/desktop-overview.png)

- Four workspaces are shown as `1` to `4` in the taskbar.
- Click a number, or press Alt+1 to Alt+4, to switch workspace.
- Alt+Shift+1 to Alt+Shift+4 moves the focused window and follows
  it.
- The taskbar `All` button, or Alt+O, opens the window overview:
  live window thumbnails, titles, icons and workspace numbers
  across all workspaces. Click a card to switch to that window;
  Esc closes the overview.
- Dragging a file or text over a taskbar workspace number switches
  to that workspace, so the drop can finish there.
- Alt+Tab cycles windows; Esc closes the start menu or overview.

The compositor invalidates only the affected rectangles; static
windows are not recomposed.

## Notifications

Apps post notifications with `gui_notify` (low, normal or critical
urgency). Notifications stack above the taskbar, show the app name,
title and body, expire automatically, and can be dismissed by
clicking them. System events such as launch failures, applied
desktop settings, browser downloads and USB hotplug use the same
stack.

## Clipboard and drag and drop

The window manager owns one shared clipboard payload (up to 1 MiB;
setting one format replaces the other):

- Text (UTF-8) and file lists (newline-separated absolute paths).
- Drag and drop with a ghost label following the pointer;
  supporting windows receive the drop, the source is told when the
  drag ends.

Files, Notes and Terminal support the common paths: copy/cut/paste
files, copy/paste a Notes line, drag a file into Terminal or
another Files window, and drop text or files into Notes. The
browser copies links and text to the same clipboard and accepts
dropped links and files.

![Files and Terminal](images/files-terminal.png)

## Settings and Software center

`/usr/apps/settings` is the graphical editor for `/etc/japos.conf`.
It only writes through the libc configuration API and applies
through `japconf apply`; invalid values are refused with an
in-window error. Pages cover appearance, system, network, modules,
users and power. Appearance changes apply live; boot-time choices
(GUI at boot, profile, hostname, module blacklist) take effect at
the next boot, and Settings says so where relevant. Saving system
settings needs root. See [Configuration](03-configuration.md).

![Software center](images/software-center.png)

`/usr/apps/software` is a graphical front end for `/bin/pkg`. It
searches the downloaded index, shows description, version, size,
dependencies and installed/available/upgrade state, and runs
update, install, remove and upgrade as child processes with status,
progress indication and the last pkg output lines. Remove and
upgrade-all ask for confirmation first. Package changes need root;
pkg errors are shown in the window and as notifications. See
[Packages](06-packages.md).

## Files and Terminal

Files supports create folder/file, copy, cut, paste, rename, delete
with confirmation, overwrite confirmation, recursive search,
clipboard paths, dragging files out and dropping files or text in.
Deleting a non-empty directory requires typing DELETE as a second,
explicit confirmation. Text files open in Notes, images in the
image viewer.

Terminal runs `/bin/shell` in a window with multiple independent
tabs, persistent history in `~/.term_history`, scrollback search,
mouse selection copy to the shared clipboard, paste, and dropping
text or file paths into the input line. It runs the shell over
pipes, so full-screen character-at-a-time programs remain limited
until a pty layer exists.

## Sound, power and idle blanking

![Sound and Power app](images/sound-power.png)

The Sound and Power app (`/usr/apps/sound`) controls the `audiod`
master volume and mute, plays a test tone, shows hardware or
null-sink status, and has confirmed Shut down and Reboot buttons.
`power.idle_minutes` blanks the desktop after the configured
keyboard and mouse idle time; the next input wakes the screen and
is swallowed, so it does not also activate a control. Zero disables
blanking. See [Drivers](07-drivers.md) for the audio stack.

## Legacy control center

`japos-ui` is the earlier full-screen control center from pull
request #1 by Gabriel, kept as a standalone binary.
