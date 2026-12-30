# Everyday apps, backup, updates and games

JapOS 1.5 ships graphical everyday apps in `/usr/apps`, launched from the
desktop, the start menu, or a shell while `ui` is running. Every app saves
real user data; the command line modes exist so the same behavior can be
tested without a window.

## Office and personal data

- **Documents** (`documents`): editor with bold, italic and heading markers,
  word count, open and save under `~/Documents`. Files use the `.jdoc`
  format: a `JAPDOC 1` header, a `Title:` line, a blank line, then the body
  with `**bold**`, `*italic*` and `# heading` markers. Plain `.txt` files
  open too. `documents --cat FILE` prints a document without markers and
  `documents --selftest` checks the round trip.
- **Spreadsheet** (`spreadsheet`): a 26 by 200 cell grid with an editable
  formula bar. Formulas support arithmetic, cell references and
  `SUM`, `AVG`, `MIN`, `MAX` and `COUNT` over cells or ranges such as
  `=SUM(A1:B4)`, with spreadsheet style errors including cycle detection.
  Sheets save and open as CSV under `~/Documents`.
  `spreadsheet --eval FILE CELL` evaluates one cell from a CSV file.
- **Calendar** (`calendar`): month view with today highlighted, events per
  day, add and remove with confirmation. Events persist in `~/.calendar`
  and save on every change. `calendar --list [YYYY-MM]` and
  `calendar --add DATE TIME TITLE` work without the desktop.
- **Contacts** (`contacts`): searchable address book with name, email,
  phone and notes, persisted in `~/.contacts`.
  `contacts --list [SEARCH]` and `contacts --add` work without the desktop.

## Media, documents and mail

- **Music** (`music`): playlist player for WAV files in `~/Music` or given
  as arguments. PCM 8, 16, 24 and 32 bit and float32, mono or stereo, are
  resampled to the audio stack rate. Play, pause, stop, next, previous,
  seek and volume are in the window; the last track and volume persist in
  `~/.config/music.conf`. Without audio hardware the player says so and
  paces silently in real time. `music --list` and `music --check FILE`
  validate files without playing them.
- **PDF Viewer** (`pdfviewer`): a JapOS PDF reader with page navigation,
  zoom and fit. It parses the page tree, raw and FlateDecode content
  streams with its own inflate, text with position and color, simple vector
  drawing, WinAnsi and ToUnicode maps. Encrypted files, object and xref
  streams, images and embedded font glyphs are not supported and the app
  says so instead of guessing. `pdfviewer --dump FILE` prints the text of
  each page and `pdfviewer --check FILE` validates a file.
- **Mail** (`mail`): multiple accounts stored in `~/.mail/config` with
  mode 0600 in a 0700 directory, messages kept as `.eml` files under
  `~/.mail/<account>/inbox` and `sent`. Reading uses POP3 with UIDL
  deduplication and messages stay on the server; sending uses SMTP with
  optional AUTH LOGIN and keeps a clean copy in `sent`. Encoded word
  headers, multipart text bodies, base64 and quoted printable are decoded.
  There is no TLS in the mail app and the password is stored in the local
  0600 config, so it is meant for a local or trusted server.
  `mail --accounts`, `--set`, `--fetch`, `--list`, `--show N` and
  `--send TO --subject S --body T` cover the same flows from a shell.

## Backup and system updates

- **Backup** (`backup` app, `jap-backup` command): creates a `.jbak`
  archive, an uncompressed ustar file whose first entry is a manifest with
  a SHA-256 for every file. It covers the home directory and selected
  configuration, never password hashes. `jap-backup create`, `list`,
  `verify`, `show`, `restore` and `restore-file` are the commands; restore
  verifies the whole archive before touching anything, keeps a safety copy
  of the previous home, and asks for typed confirmation before destructive
  steps. A corrupt archive is refused with the data untouched.
- **System updates** (`jap-update`): `check` reports available package
  upgrades, `apply` snapshots configuration, the package index, installed
  package records and every file those packages own before running the
  upgrade, then verifies the result. A failed upgrade rolls back
  automatically; `rollback` returns to a snapshot by hand, `snapshots`,
  `prune`, `history` and `status` manage the record under
  `/var/lib/jap-update`. Rollback verifies snapshot hashes before changing
  anything and is safe to run again. `--simulate-failure` proves the
  rollback path and is refused on the real root.

## Games package

The larger games ship as the separate `jap-games` package so the base
system stays small. Install it with `pkg install jap-games` and start the
launcher with `jap-games`, or run a game directly:

- **Jap Jump** (`jap-platformer`): three platform levels with camera,
  enemies, spikes, coins, hearts and lives.
- **Jap Racer 3D** (`jap-racer`): a TinyGL circuit race against five
  rivals over three laps, with position, lap times and a podium finish.
- **Jap Defense** (`jap-defense`): tower defense with three tower types,
  upgrades, selling, ten waves and a boss.
- **Jap Quest** (`jap-rpg`): a village role playing game with NPC dialog,
  a five crystal main quest, side quests and sword combat.

Every game has score, win and lose screens, pause and restart, short
synthesized sound effects that stay silent without audio hardware, and a
headless `--selftest` mode that plays the real logic to a finish. The
smaller `snake`, `tetris` and `pong` games remain in the base desktop.
