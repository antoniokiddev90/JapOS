#!/bin/sh
set -eu
stage=build/initrd-root
rm -rf "$stage"
mkdir -p "$stage/bin" "$stage/etc/ssl/certs" "$stage/dev" "$stage/proc" "$stage/tmp" "$stage/mnt" "$stage/root" "$stage/home/user"
cp build/bin/* "$stage/bin/"
cp build/bin/shell "$stage/bin/sh"
cp build/bin/udhcp "$stage/bin/udhcpc"
cp etc/passwd etc/group etc/motd etc/issue etc/rc etc/resolv.conf etc/hosts "$stage/etc/"
cp etc/ssl/certs/ca-certificates.crt "$stage/etc/ssl/certs/"
chmod 755 "$stage/bin/"*
chmod 644 "$stage/etc/"* "$stage/etc/ssl/certs/ca-certificates.crt"
chmod 1777 "$stage/tmp"
chmod 755 "$stage" "$stage/bin" "$stage/etc" "$stage/etc/ssl" "$stage/etc/ssl/certs" "$stage/dev" "$stage/proc" "$stage/mnt" "$stage/root" "$stage/home" "$stage/home/user"
tar --format=ustar --owner=0 --group=0 --numeric-owner -cf build/initrd.tar -C "$stage" .
