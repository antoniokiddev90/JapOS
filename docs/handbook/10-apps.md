# Apps

JapOS 1.5 ships graphical everyday apps in `/usr/apps`, launched
from the desktop, the start menu, or a shell while `ui` is running.
Every app saves real user data; the command line modes exist so the
same behavior can be tested without a window. Full details:
[`docs/apps.md`](../apps.md).

## Office and personal data

- **Documents** (`documents`): editor with bold, italic and heading
  markers, word count, open and save under `~/Documents`. Files use
  the `.jdoc` format: a `JAPDOC 1` header, a `Title:` line, a blank
  line, then the body with `**bold**`, `*italic*` and `# heading`
  markers. Plain `.txt` files open too. `documents --cat FILE`
  prints a document without markers.
- **Spreadsheet** (`spreadsheet`): a 26 by 200 cell grid with an
  editable formula bar. Formulas support arithmetic, cell
  references and `SUM`, `AVG`, `MIN`, `MAX` and `COUNT` over cells
  or ranges such as `=SUM(A1:B4)`, with spreadsheet style errors
  including cycle detection. Sheets save and open as CSV under
  `~/Documents`. `spreadsheet --eval FILE CELL` evaluates one cell
  from a CSV file.
- **Calendar** (`calendar`): month view with today highlighted,
  events per day, add and remove with confirmation. Events persist
  in `~/.calendar` and save on every change.
  `calendar --list [YYYY-MM]` and `calendar --add DATE TIME TITLE`
  work without the desktop.
- **Contacts** (`contacts`): searchable address book with name,
  email, phone and notes, persisted in `~/.contacts`.
  `contacts --list [SEARCH]` and `contacts --add` work without the
  desktop.

## Media, documents and mail

- **Music** (`music`): playlist player for WAV files in `~/Music`
  or given as arguments. PCM 8, 16, 24 and 32 bit and float32, mono
  or stereo, are resampled to the audio stack rate. Play, pause,
  stop, next, previous, seek and volume are in the window; the last
  track and volume persist in `~/.config/music.conf`. Without audio
  hardware the player says so and paces silently in real time.
  `music --list` and `music --check FILE` validate files without
  playing them.
- **PDF Viewer** (`pdfviewer`): a JapOS PDF reader with page
  navigation, zoom and fit. It parses the page tree, raw and
  FlateDecode content streams with its own inflate, text with
  position and color, simple vector drawing, WinAnsi and ToUnicode
  maps. Encrypted files, object and xref streams, images and
  embedded font glyphs are not supported and the app says so
  instead of guessing. `pdfviewer --dump FILE` prints the text of
  each page.
- **Mail** (`mail`): multiple accounts stored in `~/.mail/config`
  with mode 0600 in a 0700 directory, messages kept as `.eml` files
  under `~/.mail/<account>/inbox` and `sent`. Reading uses POP3
  with UIDL deduplication and messages stay on the server; sending
  uses SMTP with optional AUTH LOGIN and keeps a clean copy in
  `sent`. Encoded word headers, multipart text bodies, base64 and
  quoted printable are decoded. There is no TLS in the mail app and
  the password is stored in the local 0600 config, so it is meant
  for a local or trusted server. `mail --accounts`, `--set`,
  `--fetch`, `--list`, `--show N` and
  `--send TO --subject S --body T` cover the same flows from a
  shell.

## Base desktop apps

- **Files** (`files`): browse directories with create/copy/move/
  rename/delete, recursive search, clipboard and drag and drop;
  opens text in Notes and images in the image viewer. See
  [Desktop](04-desktop.md).
- **Notes** (`notes`): multi-line text editor with save, clipboard
  and drops.
- **Terminal** (`term`): `/bin/shell` in a window with tabs,
  persistent history, scrollback search, clipboard and drops.
- **Tasks** (`tasks`): lists processes from `/proc` and can
  terminate them (pid 1, the window manager and itself are
  protected).
- **Image Viewer** (`image_viewer`): shows JPG/PNG images and steps
  through the folder.
- **Settings** (`settings`) and **Software** (`software`): the
  graphical front ends for `japconf` and `pkg`; see
  [Configuration](03-configuration.md) and
  [Packages](06-packages.md).
- **Sound and Power** (`sound`): audiod volume/mute, test tone,
  hardware or null-sink status, confirmed Shut down and Reboot.
- **Welcome** (`welcome`): the live-session and first-boot window.
- **Installer** (`installer`): the graphical install wizard; see
  [Installation](01-installation.md).
- **Backup** (`backup`): the graphical front end for `jap-backup`;
  see [Backup and updates](12-backup-update.md).
- **Browser**: not in the base system; install the `browser`
  package. See [Browser and JapSearch](05-browser-japsearch.md).
- **Legacy**: `japos-ui`, the full-screen control center from pull
  request #1.

Package apps worth knowing: `zepto` (editor/IDE), `japbasic`
(BASIC), `server` (static HTTP/1.1 file server with a configuration
file), `ssh` (SSH-2 client with password and public key
authentication) and `hello` (the pkg test package).
