# JapOS pkg package format

`pkg` is the JapOS package manager. Packages are uncompressed ustar
archives hosted over HTTPS on GitHub Pages. The default repository is
`https://antoniokiddev90.github.io/JapOS-repo/`, configured in
`/etc/pkg.conf` (`repository=`, optional `ca_file=` and `insecure=`).
The environment variables `PKG_REPOSITORY` and `PKG_CA_FILE` override
the config file, which is how tests point `pkg` at a local repository.

## Repository layout

The repository root served by GitHub Pages contains:

- `index.txt` - the package index
- `packages/<name>-<version>.tar` - the package files

If the `.tar` URL returns HTTP 404, `pkg` falls back to
`packages/<name>-<version>.tar.b64`, or to numbered parts
`packages/<name>-<version>.tar.b64.00`, `.01`, ... for packages too
large to publish as one file, concatenates and base64-decodes them,
and then applies
exactly the same size and SHA-256 checks to the decoded tar. This lets the
repository keep packages base64-encoded in git, where binary uploads through
the GitHub API would corrupt them, while the index and checksums always
describe the real uncompressed tar.

`index.txt` has one package per line, fields separated by `|`:

```
# JapOS package index: name|version|file|size|sha256|depends|description
hello|1.0.0|hello-1.0.0.tar|71680|248aaef1...|-|Hello world test package
```

`depends` is a comma-separated list of package names, or `-` for none.
`size` is the tar size in bytes and `sha256` is the lowercase hex
SHA-256 of the tar file. `pkg` refuses to install a package whose
downloaded size or SHA-256 does not match the index.

## Package layout

A package file is named `<name>-<version>.tar` and contains, at the
root of the tar:

```
licenses/*.txt   required, at least one license text
bin/*            executables
lib/*            libraries and headers
cfg/*            default configuration files
share/*          package data files (optional)
package.txt      metadata: name=, version=, description=, depends=
version.txt      the version, must match package.txt and the index
```

Only regular files and directories are allowed. Absolute paths, `..`
components, symlinks, hardlinks, device files and entries outside the
directories above are rejected before anything is installed. Limits:
64 MiB per package, 32 MiB per file, 4096 files.

## Install locations

| Package path   | Installed to                     | Mode |
| -------------- | -------------------------------- | ---- |
| `bin/<file>`   | `/usr/bin/<file>`                | 755  |
| `lib/<file>`   | `/usr/lib/<file>`                | 644  |
| `cfg/<file>`   | `/etc/<package>/<file>`          | 644  |
| `licenses/<f>` | `/usr/share/licenses/<pkg>/<f>`  | 644  |
| `share/<file>` | `/usr/share/<package>/<file>`    | 644  |

`/usr/bin` is on the default `PATH` (`/bin:/usr/bin`).

Configuration files are never silently overwritten: on upgrade or
reinstall, a config file whose content differs from what the package
installed is preserved and the new version is saved next to it as
`<file>.pkgnew`. The same preservation applies on `pkg remove`.
Unmodified config files are replaced and removed normally.

## Local state

- `/var/lib/pkg/index.txt` - last downloaded index (`pkg update`)
- `/var/lib/pkg/cache/<file>.tar` - downloaded packages
- `/var/lib/pkg/installed/<name>.db` - installed version, description,
  dependencies and the list of installed files with their SHA-256
  (`file=` lines, `config=` lines for configuration files)
- `/var/lib/pkg/staging/` - extraction staging area

A file that already exists with byte-identical content but no package
owner (for example a library that ships in the base system and as a
package built from the same source) is adopted by the package instead
of being treated as a conflict; any different content is refused.

Installation is staged: the tar is downloaded, size and SHA-256 are
verified against the index, the whole tar is validated, files are
extracted to staging, conflicts with files owned by other packages are
rejected, and only then are files moved into place and the database
record written. A checksum or format failure installs nothing.

The state lives on the root filesystem, so it survives
`jap-install` and switch-root like the rest of the system.

## Commands

```
pkg update            download and validate the package index
pkg list              list installed and available packages
pkg search <term>     search names and descriptions
pkg info <package>    show index and installed details
pkg install <package> download, verify SHA-256 and install (with deps)
pkg remove <package>  remove installed files, preserving edited config
pkg upgrade           upgrade installed packages with newer index versions
```

`update`, `install`, `remove` and `upgrade` must run as root.
Downloads use the same Mbed TLS stack as `wget`, with certificate
verification against `/etc/ssl/certs/ca-certificates.crt` by default.
SHA-256 is computed with the JapOS libc implementation in
`<sha256.h>`, shared with login password hashing.

## Building packages

`tools/mkpkg.py` in the JapOS tree builds a package from a source
directory in the layout above, validates licenses, metadata and
version, writes a deterministic ustar (sorted entries, zero mtime,
uid/gid 0) and prints the index line:

```
python3 tools/mkpkg.py path/to/hello --repo ~/workspace/japos-repo
```

With `--repo` it writes `packages/<name>-<version>.tar` and updates
`index.txt` in the repository directory, ready to publish on
GitHub Pages.
