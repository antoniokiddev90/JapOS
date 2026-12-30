#!/bin/sh
set -eu
stage=build/initrd-root
if [ ! -f share/icons/start.png ] && [ ! -f share/icons/start.jpg ]; then
    echo "mkinitrd: placeholder icons missing, generating them"
    python3 tools/make_placeholders.py || echo "mkinitrd: warning: could not generate placeholders, desktop will use fallback artwork"
fi
rm -rf "$stage"
mkdir -p "$stage/bin/include" "$stage/etc/ssl/certs" "$stage/dev" "$stage/proc" "$stage/tmp" "$stage/mnt" "$stage/root" "$stage/home/user/Desktop" "$stage/home/live/Desktop" "$stage/usr/include" "$stage/usr/lib" "$stage/usr/share/icons" "$stage/usr/share/wallpapers" "$stage/usr/share/applications" "$stage/usr/share/browser" "$stage/usr/share/doc/handbook" "$stage/usr/apps" "$stage/usr/bin" "$stage/var/lib/pkg/installed" "$stage/var/lib/pkg/cache" "$stage/var/lib/pkg/staging" "$stage/lib/modules"
cp build/bin/* "$stage/bin/"
if [ -d build/apps ]; then cp build/apps/* "$stage/usr/apps/"; fi
cp build/bin/shell "$stage/bin/sh"
cp build/bin/udhcp "$stage/bin/udhcpc"
cp userland/chibicc/include/*.h "$stage/bin/include/"
cp -R userland/libc/include/. "$stage/usr/include/"
cp build/crt0.o build/libc.a "$stage/usr/lib/"
if [ -f build/libgui.a ]; then cp build/libgui.a "$stage/usr/lib/"; fi
if [ -f build/libTinyGL.a ]; then cp build/libTinyGL.a "$stage/usr/lib/"; fi
if [ -f build/libjmod.a ]; then cp build/libjmod.a "$stage/usr/lib/"; fi
if [ -d build/modules ]; then cp build/modules/*.jmod "$stage/lib/modules/"; fi
for module in build/modules/*.jmod; do
    [ -f "$module" ] || continue
    base=$(basename "$module" .jmod)
    printf '%s %s.jmod\n' "$base" "$base" >> "$stage/lib/modules/modules.index"
done
mkdir -p "$stage/usr/include/GL"
cp userland/tinygl/include/GL/gl.h userland/tinygl/include/GL/oscontext.h "$stage/usr/include/GL/"
if [ -f userland/gui/gui_protocol.h ]; then cp userland/gui/gui_protocol.h "$stage/usr/include/"; fi
if [ -d share/icons ]; then cp -R share/icons/. "$stage/usr/share/icons/"; fi
if [ -d share/wallpapers ]; then cp -R share/wallpapers/. "$stage/usr/share/wallpapers/"; fi
if [ -d share/applications ]; then cp -R share/applications/. "$stage/usr/share/applications/"; fi
if [ -d share/browser ]; then cp -R share/browser/. "$stage/usr/share/browser/"; fi
if [ -d docs/handbook ]; then cp docs/handbook/*.md "$stage/usr/share/doc/handbook/"; fi
if [ -f etc/ui.conf ]; then cp etc/ui.conf "$stage/etc/"; fi
if [ -f etc/japos.conf ]; then cp etc/japos.conf "$stage/etc/"; fi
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
chmod 755 "$stage/lib" "$stage/lib/modules"
find "$stage/lib/modules" -maxdepth 1 -type f -exec chmod 644 {} +
chmod 755 "$stage" "$stage/bin" "$stage/bin/include" "$stage/etc" "$stage/etc/ssl" "$stage/etc/ssl/certs" "$stage/dev" "$stage/proc" "$stage/mnt" "$stage/root" "$stage/home" "$stage/home/user" "$stage/home/user/Desktop" "$stage/home/live" "$stage/home/live/Desktop" "$stage/usr" "$stage/usr/include" "$stage/usr/lib" "$stage/usr/share" "$stage/usr/apps" "$stage/usr/bin" "$stage/var" "$stage/var/lib" "$stage/var/lib/pkg" "$stage/var/lib/pkg/installed" "$stage/var/lib/pkg/cache" "$stage/var/lib/pkg/staging" "$stage/lib/modules" "$stage/usr/bin" "$stage/var/lib/pkg/installed" "$stage/var/lib/pkg/cache" "$stage/var/lib/pkg/staging" "$stage/lib/modules"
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
            if arcname in ("home/user", "home/user/Desktop"):
                info.uid = 1000
                info.gid = 1000
            if arcname == "bin/passwd":
                info.mode = 0o4755
            if arcname in ("bin/japos-ui", "bin/ui", "usr/apps/sound"):
                info.gid = 44
                info.mode = 0o2755
            if info.isfile():
                with open(path, "rb") as handle:
                    archive.addfile(info, handle)
            else:
                archive.addfile(info)
PYEOF
