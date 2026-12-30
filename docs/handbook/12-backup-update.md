# Backup and updates

Two base commands keep a JapOS system safe to change: `jap-backup`
for user data and `jap-update` for package upgrades with rollback.
Both verify hashes before touching anything and refuse corrupt
input with the data untouched. Details:
[`docs/apps.md`](../apps.md).

## Backup: jap-backup

The Backup app and the `jap-backup` command create a `.jbak`
archive: an uncompressed ustar file whose first entry is a manifest
with a SHA-256 for every file. It covers the home directory and
selected configuration, and never password hashes.

```sh
jap-backup create
jap-backup list
jap-backup verify
jap-backup show
jap-backup restore
jap-backup restore-file
```

Restore verifies the whole archive before touching anything, keeps
a safety copy of the previous home, and asks for typed confirmation
before destructive steps. A corrupt archive is refused with the
data untouched. Copy the `.jbak` file somewhere off the JapOS disk
(a mounted pendrive, another machine over the network) — a backup
on the same disk does not survive that disk.

What is worth backing up by hand as well: `/etc/japos.conf`,
`/etc/pkg.conf`, `/etc/browser/browser.conf` and any edited
`/etc/<package>/` configuration. Note that `pkg` already preserves
edited configuration on upgrade and remove (the new default lands
next to it as `<file>.pkgnew`), and the installer preserves other
partitions in dual-boot mode — but neither replaces a backup before
a reinstall or a format.

## System updates: jap-update

`jap-update` wraps package upgrades with a snapshot:

```sh
jap-update check      # report available package upgrades
jap-update apply      # snapshot, upgrade, verify
jap-update rollback   # return to a snapshot by hand
jap-update snapshots
jap-update prune
jap-update history
jap-update status
```

`apply` snapshots configuration, the package index, installed
package records and every file those packages own before running
the upgrade, then verifies the result. A failed upgrade rolls back
automatically. Rollback verifies snapshot hashes before changing
anything and is safe to run again. State lives under
`/var/lib/jap-update`. `--simulate-failure` proves the rollback
path and is refused on the real root.

Plain `pkg upgrade` (see [Packages](06-packages.md)) still works
and is what the Software center runs; `jap-update apply` is the
safer path when several packages change at once, because the
snapshot is taken first and the rollback is automatic.

## Upgrading JapOS itself

There is no in-place base-system upgrade tool yet. The supported
path is: back up with `jap-backup`, boot the new ISO, and install
into the existing partition without formatting (files with the same
names are overwritten, everything else is kept), or install fresh
and restore. Configuration migrates by design: a missing
`/etc/japos.conf` key simply takes its default in the new release,
and unknown keys are preserved by `japconf set`. The package state
in `/var/lib/pkg` lives on the root filesystem and survives
installation and switch-root; after reinstalling, run
`pkg update` and `jap-update check` to see what the new index
offers.
