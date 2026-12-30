# Development

JapOS 1.5 ships a native C toolchain in the base system and
development packages in the package repository. Everything below
runs inside JapOS. Full details:
[`docs/development.md`](../development.md),
[`docs/debugger.md`](../debugger.md).

## Base toolchain

`cc` is the JapOS driver; it runs the vendored chibicc C11 compiler
(`/bin/chibicc`, MIT, unmodified upstream), which emits x86-64
assembly text, then the JapOS assembler (`/bin/as`), written from
scratch, which emits ELF64 relocatable objects, and finally the
JapOS static linker (`/bin/ld`), also written from scratch, which
links the objects with `/usr/lib/crt0.o` and `/usr/lib/libc.a` into
a static executable. Headers live in `/usr/include` (JapOS libc)
and `/bin/include` (chibicc's own headers); libraries in `/usr/lib`
(`libc.a`, `libgui.a`, `libTinyGL.a`, `libjmod.a`). The toolchain
is part of the initrd and survives installation and switch-root.

```sh
edit hello.c
cc hello.c -o hello
./hello
cc -c hello.c -o hello.o     # compile and assemble only
cc -S hello.c -o hello.s     # stop at assembly text
cc main.c add.c -o prog      # multi-file program
cc app.c -o app -lgui        # desktop app against libgui
as -o prog.o prog.s          # assemble by hand
ld -o prog /usr/lib/crt0.o prog.o /usr/lib/libc.a
```

Undefined symbols are reported by name and no output file is
created. Toolchain limits: thread-local storage (`__thread`)
assembles but the linker rejects it with a clear error, because
JapOS has no TLS runtime; `--gc-sections` is accepted but does not
garbage-collect sections; inline assembly must use AT&T syntax,
Intel syntax is not supported; long double is the x87 80-bit type
chibicc emits, with the matching libc support.

## Debugger

`jdb` debugs programs compiled with the native toolchain (its `ld`
keeps `.symtab`) by symbol name: breakpoints, single-step,
registers and memory.

```text
$ cc hello.c -o hello
$ jdb ./hello
(jdb) break main
(jdb) run
(jdb) continue
(jdb) regs
(jdb) mem main 32
(jdb) step
```

`jdb -x script program` runs a command script. The debug syscall's
security model and limits are in
[`docs/debugger.md`](../debugger.md).

## Development packages

Install with `pkg install <name>` (root). Libraries land in
`/usr/lib`, headers in `/usr/share/<package>/include`, so compile
with an explicit include path:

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
| lua-5.3 | 5.3.6 | Lua interpreter, compiler and static library |
| japbasic | 1.0.0 | BASIC interpreter with examples |

Licenses ship in each package under `/usr/share/licenses/<package>/`.
A multi-file example using Make, zlib and SQLite lives in the
package repository at `source/devtest/`; inside JapOS,
`pkg install make zlib sqlite`, then `make && ./devtest` prints the
zlib CRC/roundtrip line, the SQLite answer and `devtest: ok`.

## zepto IDE

`zepto <directory>` opens a project with a file sidebar. F2 lists
files, Ctrl+B or F5 builds (`make` when a Makefile exists,
otherwise `cc` on the current file), F6 shows build output, F8
jumps to the next parsed error (`file:line[:column]: message`).
Non-interactive modes: `zepto --list <dir>` and
`zepto --build [file|dir]`. The base system also has `edit`, a
full-screen ANSI text editor with Ctrl+S to save and Ctrl+Q to
quit.

## Building JapOS itself

On a Linux host with clang, ld.lld, llvm-ar, NASM, GRUB
(grub-mkrescue), xorriso, tar and make:

```sh
make            # build/japos.iso
make kernel     # individual targets: kernel, userland, initrd, iso
make run        # QEMU with e1000 user networking
make run-disk   # plus a 64 MiB ext2 disk image
make clean
```

The QEMU integration suite is `python3 tools/test_japos.py` after a
build; set `JAPOS_GPU=1` to add a virtio-gpu-pci device and run the
full `/dev/gpu0` tests, otherwise the suite verifies the
framebuffer fallback and reports the GPU tests as skipped.

## Honest limits

- Git has no HTTPS transport (no curl/OpenSSL build), no Perl/Python
  helpers and no iconv/gettext. Local, `git://` and ssh transports
  work. Recommended in the guest: `GIT_PAGER=cat`, `EDITOR=edit`.
- SQLite is built without WAL (the kernel file mmap has no
  write-back); rollback journal mode is used. No loadable
  extensions, no threads.
- ncurses is narrow-char only (no ncursesw) with a small terminfo
  set.
- FreeType has no PNG/HarfBuzz/Brotli/bzip2 support compiled in.
  Compiling a guest program that includes the full FreeType headers
  with the native `cc` is slow under emulation; cross-compiling on
  the host with the package build scripts is the fast path.
- File timestamps have one-second resolution, which Make and Git
  see as racily-clean files right after a fast rebuild.
