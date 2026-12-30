#!/usr/bin/env python3
import http.server
import os
import shutil
import struct
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_japos import BUILD, SCREENSHOT_PPM, Session

REPO = os.path.join(os.path.dirname(BUILD), "..", "japos-repo")
GUI_DISK = os.path.join(BUILD, "phase2-gui.img")
DUAL_DISK = os.path.join(BUILD, "phase2-dual.img")
PKG_PORT = 18090


def shot(session, name):
    session.screenshot()
    ppm = os.path.join(BUILD, name + ".ppm")
    shutil.copyfile(SCREENSHOT_PPM, ppm)
    png = os.path.join(BUILD, name + ".png")
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", ppm, png], check=True)
    print("screenshot", png, os.path.getsize(png))
    return png


def key(session, name):
    session.monitor("sendkey " + name)
    time.sleep(0.12)


CURSOR = [512, 384]


def click(session, x, y):
    session.monitor("mouse_move %d %d" % (x - CURSOR[0], y - CURSOR[1]))
    CURSOR[0] = x
    CURSOR[1] = y
    time.sleep(0.3)
    session.monitor("mouse_button 1")
    time.sleep(0.2)
    session.monitor("mouse_button 0")
    time.sleep(0.5)


def type_text(session, text):
    for char in text:
        if char.isupper():
            key(session, "shift-" + char.lower())
        elif char == "-":
            key(session, "minus")
        elif char == "_":
            key(session, "shift-minus")
        elif char == " ":
            key(session, "spc")
        else:
            key(session, char)


def make_blank(path, mib):
    with open(path, "wb") as handle:
        handle.truncate(mib * 1024 * 1024)


def partitions(path):
    with open(path, "rb") as handle:
        mbr = handle.read(512)
    result = []
    for index in range(4):
        entry = mbr[446 + index * 16:446 + (index + 1) * 16]
        kind = entry[4]
        lba, sectors = struct.unpack_from("<II", entry, 8)
        if kind and sectors:
            result.append((index + 1, kind, lba * 512, sectors * 512))
    return result


def extract_partition(path, number, out):
    for num, _kind, offset, size in partitions(path):
        if num == number:
            with open(path, "rb") as src, open(out, "wb") as dst:
                src.seek(offset)
                remaining = size
                while remaining:
                    chunk = src.read(min(1024 * 1024, remaining))
                    if not chunk:
                        break
                    dst.write(chunk)
                    remaining -= len(chunk)
            return out
    raise AssertionError("partition %d not found in %s: %r" %
                         (number, path, partitions(path)))


def debugfs_cat(image, path):
    result = subprocess.run(["debugfs", "-R", "cat " + path, image],
                            capture_output=True, text=True)
    return result.stdout


def check_contains(text, needle, label):
    if needle not in text:
        raise AssertionError("%s missing %r in %r" % (label, needle, text[:2000]))
    print("ok", label, needle)


def serve_repo():
    handler = lambda *args, **kwargs: http.server.SimpleHTTPRequestHandler(
        *args, directory=os.path.abspath(REPO), **kwargs)
    server = http.server.ThreadingHTTPServer(("0.0.0.0", PKG_PORT), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def graphical_install():
    make_blank(GUI_DISK, 128)
    session = Session("phase2-gui", boot="text", disk=GUI_DISK)
    try:
        session.read_until("create an account) [", timeout=45)
        session.login("live", "")
        session.command("whoami", "root")
        session.command(
            "echo repository=http://10.0.2.2:%d/ > /etc/pkg.conf" % PKG_PORT)
        session.command("cat /etc/pkg.conf", "10.0.2.2")
        session.command("ui > /tmp/ui.log 2>&1 &")
        time.sleep(3)
        session.command("/usr/apps/installer > /tmp/installer.log 2>&1 &")
        time.sleep(3)
        shot(session, "phase2-installer-welcome")
        session.send("sleep 600\n")
        time.sleep(1)
        click(session, 450, 300)
        key(session, "ret")
        time.sleep(1)
        shot(session, "phase2-installer-disk")
        key(session, "down")
        key(session, "ret")
        time.sleep(1)
        type_text(session, "antonio")
        key(session, "tab")
        type_text(session, "pass1234")
        key(session, "tab")
        type_text(session, "pass1234")
        key(session, "tab")
        for _ in range(5):
            key(session, "backspace")
        type_text(session, "japbox")
        shot(session, "phase2-installer-user")
        key(session, "ret")
        time.sleep(1)
        key(session, "ret")
        time.sleep(1)
        key(session, "down")
        shot(session, "phase2-installer-profile")
        key(session, "ret")
        time.sleep(1)
        shot(session, "phase2-installer-packages")
        key(session, "ret")
        time.sleep(1)
        type_text(session, "INSTALL")
        shot(session, "phase2-installer-summary")
        key(session, "ret")
        for attempt in range(18):
            time.sleep(5)
            shot(session, "phase2-installer-progress")
            parts = partitions(GUI_DISK)
            if parts:
                part = extract_partition(
                    GUI_DISK, parts[0][0],
                    os.path.join(BUILD, "phase2-gui-part.img"))
                marker = debugfs_cat(part, "etc/japos-installed")
                if "profile=developer" in marker:
                    print("installer marker after", (attempt + 1) * 5, "s")
                    break
        else:
            raise AssertionError("graphical install did not finish")
        time.sleep(3)
        shot(session, "phase2-installer-done")
    finally:
        session.close()
    part = extract_partition(GUI_DISK, 1,
                             os.path.join(BUILD, "phase2-gui-part.img"))
    config = debugfs_cat(part, "etc/japos.conf")
    for needle in ["system.hostname=japbox", "system.default_user=antonio",
                   "system.gui_boot=yes", "system.live=no",
                   "system.first_boot=yes", "system.profile=developer"]:
        check_contains(config, needle, "installed config")
    passwd = debugfs_cat(part, "etc/passwd")
    check_contains(passwd, "antonio:sha256$10000$", "installed passwd")
    if "pass1234" in passwd:
        raise AssertionError("plaintext password in installed passwd")
    packages = debugfs_cat(part, "etc/japos-packages.txt")
    check_contains(packages, "lua-5.3", "selected packages")
    check_contains(packages, "zepto", "selected packages")
    result = subprocess.run(["e2fsck", "-fn", part],
                            capture_output=True, text=True)
    print(result.stdout)
    if result.returncode != 0:
        raise AssertionError("installed partition e2fsck failed")
    print("GRAPHICAL INSTALL TEST PASSED")


def installed_gui_boot():
    session = Session("phase2-installed", boot="auto", disk=GUI_DISK)
    try:
        boot = session.read_until("create an account) [", timeout=90)
        for needle in ["installed JapOS found on /dev/sda1",
                       "hostname japbox", "package lua-5.3 installed",
                       "package zepto installed"]:
            check_contains(boot, needle, "installed boot log")
        session.send("antonio\n")
        session.read_until("password: ")
        session.send("pass1234\n")
        time.sleep(6)
        shot(session, "phase2-first-boot")
        print("INSTALLED GUI BOOT TEST PASSED")
    finally:
        session.close()


def installed_text_checks():
    session = Session("phase2-text", boot="text", disk=GUI_DISK)
    try:
        session.read_until("create an account) [", timeout=60)
        session.login("antonio", "pass1234")
        session.command("whoami", "antonio")
        session.command("cat /etc/hostname", "japbox")
        session.command("japconf get system.profile", "developer")
        session.command("cat /etc/japos-packages.txt", "lua-5.3 installed")
        session.command("cat /etc/japos-packages.txt", "zepto installed")
        session.command("ls /usr/bin", "lua")
        session.command("ls /usr/bin", "zepto")
        session.command("lua -v", "Lua 5.3")
    finally:
        session.close()
    print("INSTALLED TEXT CHECKS PASSED")


def japconf_effects():
    session = Session("phase2-japconf", boot="text", disk=GUI_DISK)
    try:
        session.read_until("create an account) [", timeout=60)
        session.login("root", "root")
        session.command("japconf set desktop.theme light")
        session.command("japconf apply", "desktop.theme=light")
        session.command("grep theme /etc/ui.conf", "theme=light")
        session.command("japconf set boot.modules rtl8139")
        session.command("japconf apply", "rtl8139")
        session.command("modctl list", "rtl8139")
        session.command("japconf set desktop.theme bogus; echo exit=$?",
                        "exit=1")
        session.command("japconf get desktop.theme", "light")
        session.command("japconf set desktop.theme dark")
        session.command("japconf set boot.modules auto")
        session.command("japconf apply")
        session.command("japconf validate", "valid")
    finally:
        session.close()
    print("JAPCONF EFFECTS TEST PASSED")


def make_dual_disk():
    make_blank(DUAL_DISK, 128)
    part = os.path.join(BUILD, "phase2-dual-part1.img")
    make_blank(part, 32)
    subprocess.run(["mke2fs", "-q", "-t", "ext2", "-b", "1024", "-F", part],
                   check=True)
    sentinel = os.path.join(BUILD, "sentinel.txt")
    with open(sentinel, "w") as handle:
        handle.write("other-system-data-preserved\n")
    subprocess.run(["debugfs", "-w", "-R", "write " + sentinel + " sentinel.txt",
                    part], check=True, capture_output=True)
    with open(DUAL_DISK, "r+b") as disk, open(part, "rb") as src:
        disk.seek(1024 * 1024)
        disk.write(src.read())
        mbr = bytearray(512)
        entry = bytearray(16)
        entry[0] = 0x80
        entry[4] = 0x83
        struct.pack_into("<II", entry, 8, 2048, 65536)
        mbr[446:462] = entry
        mbr[510] = 0x55
        mbr[511] = 0xaa
        disk.seek(0)
        disk.write(mbr)


def dual_boot_install():
    make_dual_disk()
    session = Session("phase2-dual", boot="text", disk=DUAL_DISK)
    try:
        session.read_until("create an account) [", timeout=45)
        session.login("live", "")
        session.command("jap-install --list-disks", "partition disk=/dev/sda number=1")
        session.command("jap-install --list-disks", "free disk=/dev/sda")
        session.command("echo dualpass > /tmp/pass")
        session.command(
            "jap-install --device /dev/sda --dual-boot --format ext2 "
            "--partition-size 64 --profile minimal --packages '' "
            "--username dual --password-file /tmp/pass "
            "--hostname dualbox --gui-boot no --yes",
            timeout=120)
        session.command("ls /dev", "sda2")
    finally:
        session.close()
    print("dual partitions", partitions(DUAL_DISK))
    part1 = extract_partition(DUAL_DISK, 1,
                              os.path.join(BUILD, "phase2-dual-check1.img"))
    check_contains(debugfs_cat(part1, "sentinel.txt"),
                   "other-system-data-preserved", "dual boot sentinel")
    part2 = extract_partition(DUAL_DISK, 2,
                              os.path.join(BUILD, "phase2-dual-check2.img"))
    config = debugfs_cat(part2, "etc/japos.conf")
    for needle in ["system.hostname=dualbox", "system.gui_boot=no",
                   "system.profile=minimal", "system.default_user=dual"]:
        check_contains(config, needle, "dual installed config")
    result = subprocess.run(["e2fsck", "-fn", part2],
                            capture_output=True, text=True)
    print(result.stdout)
    if result.returncode != 0:
        raise AssertionError("dual partition e2fsck failed")
    session = Session("phase2-dual-boot", boot="auto", disk=DUAL_DISK)
    try:
        boot = session.read_until("create an account) [", timeout=60)
        check_contains(boot, "installed JapOS found on /dev/sda2",
                       "dual boot log")
        check_contains(boot, "hostname dualbox", "dual boot log")
        session.login("dual", "dualpass")
        session.command("whoami", "dual")
        session.command("cat /etc/hostname", "dualbox")
        session.command("mount", "/dev/sda2 on / type ext2")
        session.command("mkdir /tmp/p1 && echo tmp-writable", "tmp-writable")
        session.send("exit\n")
        session.read_until("create an account) [")
        session.login("root", "root")
        session.command("mount -t ext2 /dev/sda1 /tmp/p1 && "
                        "cat /tmp/p1/sentinel.txt",
                        "other-system-data-preserved")
    finally:
        session.close()
    print("DUAL BOOT AND NO-GUI TEST PASSED")


def live_welcome():
    disk = os.path.join(BUILD, "phase2-live.img")
    make_blank(disk, 64)
    session = Session("phase2-live", boot="live", disk=disk)
    try:
        boot = session.read_until("live session", timeout=45)
        check_contains(boot, "driver autodetect: loaded rtl8139",
                       "live autodetect")
        time.sleep(5)
        shot(session, "phase2-live-welcome")
    finally:
        session.close()
    print("LIVE WELCOME TEST PASSED")


def main():
    server = serve_repo()
    try:
        live_welcome()
        graphical_install()
        installed_gui_boot()
        installed_text_checks()
        japconf_effects()
        dual_boot_install()
    finally:
        server.shutdown()
    print("PHASE2 ALL TESTS PASSED")


if __name__ == "__main__":
    main()
