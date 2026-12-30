# JapOS desktop

The graphical desktop is `/bin/ui`, started with the shell `ui` builtin or
automatically when `system.gui_boot=yes`. It uses VirtioGPU when available
and falls back to the framebuffer with the same features. Apps talk to it
through libgui; see `docs/gui-ipc.md` for the protocol and C API.

## Workspaces and overview

- Four workspaces are shown as `1` to `4` in the taskbar.
- Click a number, or press Alt+1 to Alt+4, to switch workspace.
- Alt+Shift+1 to Alt+Shift+4 moves the focused window and follows it.
- The taskbar `All` button, or Alt+O, opens the window overview. It shows
  live window thumbnails, titles, icons and workspace numbers across all
  workspaces. Click a card to switch to that window; Esc closes overview.
- Dragging a file or text over a taskbar workspace number switches to that
  workspace, so the drop can finish there.
- Window open, minimize, restore, menu, workspace and notification
  transitions are short fade/slide animations. The compositor invalidates
  only the affected rectangles; static windows are not recomposed.

## Notifications

Apps post notifications with `gui_notify(gui, title, body, urgency)`.
Urgency is `GUI_NOTIFY_LOW`, `GUI_NOTIFY_NORMAL` or `GUI_NOTIFY_CRITICAL`.
Notifications stack above the taskbar, show the app name, title and body,
expire automatically, and can be dismissed by clicking them. System events
such as launch failures and applied desktop settings use the same stack.

## Clipboard and drag and drop

The window manager owns one shared clipboard payload, transferred as a
memfd through IPC:

- `gui_clipboard_set_text` / `gui_clipboard_get_text` for UTF-8 text.
- `gui_clipboard_set_files` / `gui_clipboard_get_files` for newline-separated
  absolute paths.
- `gui_drag_start_text` / `gui_drag_start_files` starts a drag with a ghost
  label following the pointer. Supporting windows receive `GUI_EV_DROP`
  with `drop_format`, `drop_action` and `drop_data`; the source receives
  `GUI_EV_DRAG_DONE`.

Payloads are limited to 1 MiB. Setting one format replaces the other.
Files, Notes and Terminal support the common paths: copy/cut/paste files,
copy/paste a Notes line, drag a file into Terminal or another Files window,
and drop text or files into Notes.

## Appearance and Settings

`/usr/apps/settings` is the graphical editor for `/etc/japos.conf`. It only
writes through the libc configuration API and applies through
`japconf apply`; invalid values are refused with an in-window error.
Pages cover appearance, system, network, modules, users and power.

Desktop theme (`dark` or `light`), wallpaper, font scale and icon size are
read from `desktop.*` keys and applied live by the running window manager.
The WM watches `/etc/japos.conf` and `~/.config/ui.conf`; the newer file
wins for the desktop appearance, so the start-menu wallpaper switcher and
Settings do not fight each other. GUI-at-boot, profile, hostname, module
blacklist and similar boot-time choices still take effect at the next boot,
and Settings says so where relevant. Saving system settings needs root.

## Software center

`/usr/apps/software` is a graphical front end for `/bin/pkg`. It searches
the downloaded index, shows description, version, size, dependencies and
installed/available/upgrade state, and runs update, install, remove and
upgrade as child processes with status, progress indication and the last
pkg output lines. Remove and upgrade-all ask for confirmation first.
It uses the configured pkg repository, including `PKG_REPOSITORY` when set
in the environment that launched the desktop. Package changes need root;
pkg errors are shown in the window and as notifications.

## Files and Terminal

Files supports create folder/file, copy, cut, paste, rename, delete with
confirmation, overwrite confirmation, recursive search, clipboard paths,
dragging files out and dropping files or text in. Deleting a non-empty
directory requires typing DELETE as a second, explicit confirmation.

Terminal supports multiple independent shell tabs, persistent history in
`~/.term_history`, scrollback search, mouse selection copy to the shared
clipboard, paste, and dropping text or file paths into the input line.
It still runs the shell over pipes, so full-screen character-at-a-time
programs remain limited until a pty layer exists.

## Reuse for browser and SDK work

Browser and Lua/C SDK code should reuse these exact services instead of
inventing parallel ones:

- `gui_notify` for downloads, errors and background events.
- Clipboard text/files formats for copy, paste, address bars and downloads.
- Drag/drop events for links, images, files and text.
- `desktop.theme`, `desktop.wallpaper`, `desktop.font_scale` and
  `desktop.icon_size` from `/etc/japos.conf` for appearance. Apps should
  read the configuration API rather than parsing the file, and should not
  assume a dark-only palette.

## Sound, power, and idle blanking

The start menu includes Sound and Power, Restart, and Shut down.
Restart and Shut down change to a confirm label after the first click;
only the second click syncs filesystems and requests the action.
`/usr/apps/sound` controls audiod master volume and mute, plays a test
tone, shows hardware or null-sink status, and has confirmed Shut down
and Reboot buttons.

`power.idle_minutes` blanks the desktop after the configured keyboard
and mouse idle time. The next keyboard or mouse input wakes the screen
and is swallowed, so it does not also activate a control. Zero disables
blanking. USB storage and keyboard hotplug events post desktop
notifications when the window manager is running.
