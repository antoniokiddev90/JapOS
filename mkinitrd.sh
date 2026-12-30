#!/bin/sh
set -eu
stage=build/initrd-root
if [ ! -f share/icons/start.png ] && [ ! -f share/icons/start.jpg ]; then
    echo "mkinitrd: placeholder icons missing, generating them"
    python3 tools/make_placeholders.py || echo "mkinitrd: warning: could not generate placeholders, desktop will use fallback artwork"
fi
rm -rf "$stage"
mkdir -p "$stage/bin/include" "$stage/etc/ssl/certs" "$stage/dev" "$stage/proc" "$stage/tmp" "$stage/mnt" "$stage/root" "$stage/home/user/Desktop" "$stage/home/user/Downloads" "$stage/home/user/Documents" "$stage/home/user/Pictures" "$stage/home/user/Videos" "$stage/home/user/Music" "$stage/home/user/Public" "$stage/home/user/Templates" "$stage/usr/include" "$stage/usr/lib" "$stage/usr/share/icons" "$stage/usr/share/wallpapers" "$stage/usr/share/applications" "$stage/usr/apps" "$stage/usr/bin" "$stage/var/lib/pkg/installed" "$stage/var/lib/pkg/cache" "$stage/var/lib/pkg/staging"
cp build/bin/* "$stage/bin/"
if [ -d build/apps ]; then cp build/apps/* "$stage/usr/apps/"; fi
cp build/bin/shell "$stage/bin/sh"
cp build/bin/udhcp "$stage/bin/udhcpc"
cp userland/chibicc/include/*.h "$stage/bin/include/"
cp -R userland/libc/include/. "$stage/usr/include/"
cp build/crt0.o build/libc.a "$stage/usr/lib/"
if [ -f build/libgui.a ]; then cp build/libgui.a "$stage/usr/lib/"; fi
if [ -f userland/gui/gui_protocol.h ]; then cp userland/gui/gui_protocol.h "$stage/usr/include/"; fi
if [ -d share/icons ]; then cp -R share/icons/. "$stage/usr/share/icons/"; fi
if [ -d share/wallpapers ]; then cp -R share/wallpapers/. "$stage/usr/share/wallpapers/"; fi
if [ -d share/applications ]; then cp -R share/applications/. "$stage/usr/share/applications/"; fi
if [ -f etc/ui.conf ]; then cp etc/ui.conf "$stage/etc/"; fi
for asset in etc/lock.jpg etc/japos-logo.png etc/japos-logo-64.png; do
    if [ -f "$asset" ]; then cp "$asset" "$stage/etc/"; fi
done
cp etc/passwd etc/group etc/motd etc/issue etc/rc etc/resolv.conf etc/hosts etc/pkg.conf "$stage/etc/"
cp etc/ssl/certs/ca-certificates.crt "$stage/etc/ssl/certs/"
find "$stage/bin" -maxdepth 1 -type f -exec chmod 755 {} +
find "$stage/usr/apps" "$stage/usr/bin" -maxdepth 1 -type f -exec chmod 755 {} +
find "$stage/bin/include" -maxdepth 1 -type f -exec chmod 644 {} +
find "$stage/etc" -type f -exec chmod 644 {} +
find "$stage/usr/lib" -maxdepth 1 -type f -exec chmod 644 {} +
find "$stage/usr/include" -type d -exec chmod 755 {} +
find "$stage/usr/include" -type f -exec chmod 644 {} +
chmod 1777 "$stage/tmp"
find "$stage/usr/share" -type d -exec chmod 755 {} +
find "$stage/usr/share" -type f -exec chmod 644 {} +
chmod 755 "$stage/home/user/Desktop" "$stage/home/user/Downloads" "$stage/home/user/Documents" "$stage/home/user/Pictures" "$stage/home/user/Videos" "$stage/home/user/Music" "$stage/home/user/Public" "$stage/home/user/Templates"
chmod 755 "$stage" "$stage/bin" "$stage/bin/include" "$stage/etc" "$stage/etc/ssl" "$stage/etc/ssl/certs" "$stage/dev" "$stage/proc" "$stage/mnt" "$stage/root" "$stage/home" "$stage/home/user" "$stage/home/user/Desktop" "$stage/usr" "$stage/usr/include" "$stage/usr/lib" "$stage/usr/share" "$stage/usr/apps" "$stage/usr/bin" "$stage/var" "$stage/var/lib" "$stage/var/lib/pkg" "$stage/var/lib/pkg/installed" "$stage/var/lib/pkg/cache" "$stage/var/lib/pkg/staging" "$stage/usr/bin" "$stage/var/lib/pkg/installed" "$stage/var/lib/pkg/cache" "$stage/var/lib/pkg/staging"
python3 - "$stage" <<'PYEOF'
import os
import sys
import tarfile
stage = sys.argv[1]
with tarfile.open("build/initrd.tar", "w", format=tarfile.USTAR_FORMAT) as archive:
    for root, dirs, files in os.walk(stage):
        dirs.sort()
        for name in sorted(dirs + files):
            path = os.path.join(root, name)
            arcname = os.path.relpath(path, stage)
            info = archive.gettarinfo(path, arcname)
            info.uid = 0
            info.gid = 0
            info.uname = ""
            info.gname = ""
            info.mtime = 0
            if arcname in ("home/user", "home/user/Desktop", "home/user/Downloads",
                                   "home/user/Documents", "home/user/Pictures",
                                   "home/user/Videos", "home/user/Music",
                                   "home/user/Public", "home/user/Templates"):
                info.uid = 1000
                info.gid = 1000
            if arcname in ("bin/passwd", "bin/japos-power"):
                info.uid = 0
                info.gid = 0
                info.mode = 0o4755
            if arcname in ("bin/japos-ui", "bin/ui"):
                info.gid = 44
                info.mode = 0o2755
            if info.isfile():
                with open(path, "rb") as handle:
                    archive.addfile(info, handle)
            else:
                archive.addfile(info)
PYEOF
