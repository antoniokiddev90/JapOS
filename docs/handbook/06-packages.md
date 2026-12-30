# Packages

`pkg` is the JapOS package manager. Packages are uncompressed ustar
archives hosted over HTTPS on GitHub Pages at
https://antoniokiddev90.github.io/JapOS-repo/ , configured in
`/etc/pkg.conf` (`repository=`, optional `ca_file=` and
`insecure=`). The environment variables `PKG_REPOSITORY` and
`PKG_CA_FILE` override the config file, which is how tests point
`pkg` at a local repository. Full specification:
[`docs/pkg.md`](../pkg.md).

![Software center, the graphical front end for pkg](images/software-center.png)

## Commands

```sh
pkg update            # download and validate the package index
pkg list              # list installed and available packages
pkg search <term>     # search names and descriptions
pkg info <package>    # show index and installed details
pkg install <package> # download, verify SHA-256 and install (with deps)
pkg remove <package>  # remove installed files, preserving edited config
pkg upgrade           # upgrade installed packages with newer index versions
```

`update`, `install`, `remove` and `upgrade` must run as root.
Downloads use Mbed TLS with certificate verification against
`/etc/ssl/certs/ca-certificates.crt` by default. The graphical
Software center (see [Desktop](04-desktop.md)) drives the same
commands.

## How installation stays safe

- The repository `index.txt` lists name, version, file, size,
  SHA-256, dependencies and description for every package. `pkg`
  refuses to install a package whose downloaded size or SHA-256
  does not match the index; a checksum mismatch installs nothing.
- Installation is staged: the tar is downloaded, verified, fully
  validated, extracted to staging, checked for conflicts with files
  owned by other packages, and only then moved into place with the
  database record written. Archives with absolute paths, `..`
  components, symlinks, hardlinks or device entries are rejected.
  Limits: 64 MiB per package, 32 MiB per file, 4096 files.
- If the `.tar` URL returns HTTP 404, `pkg` falls back to a
  base64-encoded `.tar.b64` (or numbered `.tar.b64.00`, `.01`, ...
  parts for large packages), decodes it, and applies exactly the
  same size and SHA-256 checks to the decoded tar. This lets the
  repository keep packages base64-encoded in git while the index
  always describes the real uncompressed tar.
- Configuration files are never silently overwritten: on upgrade or
  reinstall, an edited config is preserved and the new version is
  saved next to it as `<file>.pkgnew`. The same preservation
  applies on `pkg remove`.

Install locations: `bin/*` to `/usr/bin` (mode 755, on the default
`PATH`), `lib/*` to `/usr/lib`, `cfg/*` to `/etc/<package>`,
`licenses/*` to `/usr/share/licenses/<package>` and `share/*` to
`/usr/share/<package>`. Local state lives in `/var/lib/pkg/`
(index, cache, installed records, staging) on the root filesystem,
so it survives installation and switch-root.

## The 20 packages of release 1.5

| Package | Version | Description | License |
| --- | --- | --- | --- |
| browser | 1.5.0 | JapOS web browser with QuickJS JavaScript, HTML/CSS, tabs, bookmarks and downloads | MIT (browser and QuickJS) |
| driver-base | 1.0.0 | 30 loadable .jmod hardware drivers (network, disk, filesystem, display, keyboard, pci, custom) | MIT |
| freetype | 2.15.0 | FreeType font rendering library with headers | FreeType License (FTL) or GPLv2 |
| git | 2.56.1 | Git distributed version control system (depends on zlib) | GPLv2 (some parts LGPL-2.1) |
| hello | 1.0.0 | Hello world test package for the pkg manager | MIT |
| jap-games | 1.0.0 | Jap Games: platformer, TinyGL 3D racer, tower defense and village RPG with launcher | MIT (includes TinyGL, MIT) |
| jap-sdk | 1.5.0 | JapOS SDK: jap-lua interpreter with desktop API, jap-new templates and Lua/C examples (depends on lua-5.3) | MIT, Lua license for liblua |
| japbasic | 1.0.0 | Simple BASIC interpreter with interactive mode and examples | MIT |
| libpng | 1.6.59 | libpng PNG image library with headers (depends on zlib) | libpng license |
| lua-5.3 | 5.3.6 | Lua interpreter, compiler and static library | MIT (Lua.org, PUC-Rio) |
| make | 4.4.1 | GNU Make build automation tool | GPLv3 |
| ncurses | 6.6 | ncurses terminal UI libraries with headers and terminfo entries | MIT-like ncurses license |
| sdl2-lib | 2.32.10 | SDL minimal JapOS port with libgui window, VirtioGPU and framebuffer fallback, software renderer and sdldemo | zlib |
| server | 1.0.0 | Static HTTP/1.1 file server with a configuration file | MIT |
| sqlite | 3.55.0 | SQLite embedded database library and sqlite3 shell | Public domain |
| ssh | 1.0.0 | SSH-2 client with password and public key authentication | MIT, Mbed TLS Apache-2.0 |
| term-games | 1.0.0 | 20 fullscreen terminal games with a menu, scores and high scores | MIT |
| tinygl | 0.4.1 | TinyGL software OpenGL subset with JapOS GPU present backend and gldemo | MIT (Fabrice Bellard) |
| zepto | 1.1.0 | Fullscreen text editor and light IDE with project files, build output and configurable syntax highlighting | MIT |
| zlib | 1.4 | zlib compression library with libz.a, headers and minigzip | zlib license |

Every package carries its license texts in `licenses/` inside the
tar, installed to `/usr/share/licenses/<package>/`. Upstream
versions and hashes are recorded in `NOTICE` in the JapOS tree and
in each package source README in the repository.

A good first install:

```sh
pkg update
pkg install browser jap-games jap-sdk zepto
```

## Building packages

`tools/mkpkg.py` in the JapOS tree builds a package from a source
directory (`licenses/`, `bin/`, `lib/`, `cfg/`, `share/`,
`package.txt`, `version.txt`), validates licenses, metadata and
version, writes a deterministic ustar and prints the index line.
With `--repo` it writes the package into the repository and updates
`index.txt`, ready to publish on GitHub Pages.
