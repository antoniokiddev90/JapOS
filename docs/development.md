# Development on JapOS

JapOS 1.5 ships a native C toolchain in the base system and development
packages in the package repository. Everything below runs inside JapOS.

## Base toolchain

- `cc` drives the vendored chibicc compiler, the JapOS assembler `as` and
  the JapOS linker `ld`. Headers live in `/usr/include`, libraries in
  `/usr/lib` (`libc.a`, `libgui.a`, `libTinyGL.a`, `libjmod.a`).
- `cc hello.c -o hello` builds a static executable.
- `cc app.c -o app -lgui` builds a desktop app against libgui.
- `jdb` is the debugger; see `docs/debugger.md`.

## Development packages

Install with `pkg install <name>` (root). Libraries land in `/usr/lib`,
headers in `/usr/share/<package>/include`, so compile with an explicit
include path, for example:

```sh
cc -I/usr/share/zlib/include -I/usr/share/sqlite/include \
   main.c helper.c -o app -lsqlite3 -lz
```

| Package | Version | Contents |
| --- | --- | --- |
| make | 4.4.1 | GNU Make |
| zlib | 1.4 | libz.a, headers, minigzip |
| sqlite | 3.55.0 | libsqlite3.a, headers, sqlite3 shell |
| ncurses | 6.6 | libncurses/panel/menu/form, headers, terminfo |
| libpng | 1.6.59 | libpng.a and headers (depends on zlib) |
| freetype | 2.15.0 | libfreetype.a, headers under include/freetype2 |
| git | 2.56.1 | Git, local/git/ssh transports (depends on zlib) |
| zepto | 1.1.0 | Editor and light IDE |
| jap-sdk | 1.5.0 | jap-lua, jap-new, Lua/C examples (depends on lua-5.3) |

Licenses ship in each package under `/usr/share/licenses/<package>/` and
upstream versions and hashes are recorded in `NOTICE` and in each package
source README.

A multi-file example using Make, zlib and SQLite lives in the package
repository at `source/devtest/`; inside JapOS:

```sh
pkg install make zlib sqlite
make && ./devtest
```

prints the zlib CRC/roundtrip line, the SQLite answer and `devtest: ok`.

## zepto IDE

`zepto <directory>` opens a project with a file sidebar. F2 lists files,
Ctrl+B or F5 builds (`make` when a Makefile exists, otherwise `cc` on the
current file), F6 shows build output, F8 jumps to the next parsed error
(`file:line[:column]: message`). Non-interactive modes: `zepto --list <dir>`
and `zepto --build [file|dir]`.

## jap-sdk

`jap-new lua <name>` and `jap-new c <name>` scaffold an app. `jap-lua`
runs Lua 5.3 with the built-in `jap` module: windows, drawing, widgets
with callbacks, events, notifications, clipboard, files, TCP/HTTP and
package listing. Examples and the full API reference install to
`/usr/share/jap-sdk/`.

```lua
local win = jap.window{title = "Hello", width = 400, height = 260}
win:clear("#eef2f7")
win:text(24, 24, "Hello from jap-lua", "#182030", 2)
win:button{x = 24, y = 80, width = 160, height = 38, label = "Click me",
  on_click = function() jap.notify("Hello", "Clicked", "normal") end}
win:present()
jap.run()
```

## Honest limits

- Git has no HTTPS transport (no curl/OpenSSL build), no Perl/Python
  helpers and no iconv/gettext. Local, `git://` and ssh transports work.
  Recommended in the guest: `GIT_PAGER=cat`, `EDITOR=edit`.
- SQLite is built without WAL (the kernel file mmap has no write-back);
  rollback journal mode is used. No loadable extensions, no threads.
- ncurses is narrow-char only (no ncursesw) with a small terminfo set.
- FreeType has no PNG/HarfBuzz/Brotli/bzip2 support compiled in.
  Compiling a guest program that includes the full FreeType headers with
  the native `cc` is slow under emulation; cross-compiling on the host
  with the package build scripts is the fast path.
- `jap-lua` HTTP is http only, and there is no dlopen for C modules.
- File timestamps have one-second resolution, which Make and Git see as
  racily-clean files right after a fast rebuild.
