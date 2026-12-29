#!/bin/sh
set -eu
stage=build/initrd-root
rm -rf "$stage"
mkdir -p "$stage/bin/include" "$stage/etc/ssl/certs" "$stage/dev" "$stage/proc" "$stage/tmp" "$stage/mnt" "$stage/root" "$stage/home/user" "$stage/usr/include" "$stage/usr/lib"
cp build/bin/* "$stage/bin/"
cp build/bin/shell "$stage/bin/sh"
cp build/bin/udhcp "$stage/bin/udhcpc"
cp userland/chibicc/include/*.h "$stage/bin/include/"
cp -R userland/libc/include/. "$stage/usr/include/"
cp build/crt0.o build/libc.a "$stage/usr/lib/"
cp etc/passwd etc/group etc/motd etc/issue etc/rc etc/resolv.conf etc/hosts "$stage/etc/"
cp etc/ssl/certs/ca-certificates.crt "$stage/etc/ssl/certs/"
find "$stage/bin" -maxdepth 1 -type f -exec chmod 755 {} +
chmod 644 "$stage/bin/include/"* "$stage/etc/"* "$stage/etc/ssl/certs/ca-certificates.crt" "$stage/usr/lib/"*
find "$stage/usr/include" -type d -exec chmod 755 {} +
find "$stage/usr/include" -type f -exec chmod 644 {} +
chmod 1777 "$stage/tmp"
chmod 755 "$stage" "$stage/bin" "$stage/bin/include" "$stage/etc" "$stage/etc/ssl" "$stage/etc/ssl/certs" "$stage/dev" "$stage/proc" "$stage/mnt" "$stage/root" "$stage/home" "$stage/home/user" "$stage/usr" "$stage/usr/include" "$stage/usr/lib"
tar --format=ustar --owner=0 --group=0 --numeric-owner -cf build/initrd.tar -C "$stage" .
