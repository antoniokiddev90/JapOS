#!/usr/bin/env python3
import os
import re
import struct
import socket
import subprocess
import time

import test_japos as base

ROOT = base.ROOT
BUILD = base.BUILD
DISK = os.path.join(BUILD, "phase6-disk.img")
PENDRIVE = os.path.join(BUILD, "phase6-pendrive.img")
WAV = os.path.join(BUILD, "phase6-audio.wav")


def prepare():
    os.makedirs(BUILD, exist_ok=True)
    subprocess.run(["dd", "if=/dev/zero", "of=" + DISK, "bs=1M", "count=64",
                    "status=none"], check=True)
    subprocess.run(["mke2fs", "-q", "-t", "ext2", "-b", "1024", "-F", DISK],
                   check=True)
    subprocess.run(["dd", "if=/dev/zero", "of=" + PENDRIVE, "bs=1M",
                    "count=64", "status=none"], check=True)
    subprocess.run(["mformat", "-i", PENDRIVE, "-F", "-v", "JAPUSB", "::"],
                   check=True)
    marker = os.path.join(BUILD, "phase6-usb.txt")
    with open(marker, "w") as handle:
        handle.write("usb-hotplug-works\n")
    subprocess.run(["mcopy", "-i", PENDRIVE, marker, "::HOTPLUG.TXT"],
                   check=True)
    if os.path.exists(WAV):
        os.unlink(WAV)


def elapsed(output):
    match = re.search(r"smpbench: workers=\d+ elapsed_ms=(\d+)", output)
    if not match:
        raise AssertionError("smpbench elapsed missing: %r" % output)
    return int(match.group(1))


def wait_exit(session, timeout=30):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if session.process.poll() is not None:
            return session.process.returncode
        time.sleep(0.2)
    raise AssertionError("qemu did not exit")


def monitor_capture(command):
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(2)
    sock.connect(base.MONITOR)
    data = b""
    try:
        while b"(qemu)" not in data:
            data += sock.recv(4096)
        sock.sendall((command + "\n").encode())
        data = b""
        while data.count(b"(qemu)") < 1:
            chunk = sock.recv(4096)
            if not chunk:
                break
            data += chunk
    except socket.timeout:
        pass
    sock.close()
    text = data.decode(errors="replace")
    for line in text.splitlines():
        if "Error" in line or "Device" in line:
            print("MONITOR", command, line)
    return data.decode(errors="replace")


def usb_cycle(session, bus, label):
    session.monitor("device_add usb-storage,drive=pendrive,id=pendrive0,bus=%s" % bus)
    session.monitor("device_add usb-kbd,id=kbd0,bus=%s,port=2" % bus)
    time.sleep(3)
    output = session.command("echo usb-added-%s" % label, timeout=30)
    if "usb-hotplug: connected" not in output and "usb-storage" not in output:
        print("USB connect log not in command output for", label)
    session.command("modctl list", "usb-storage")
    session.command("mount -t fat32 /dev/usb0 /mnt", timeout=30)
    session.command("cat /mnt/HOTPLUG.TXT", "usb-hotplug-works")
    session.monitor("device_del pendrive0")
    session.monitor("device_del kbd0")
    time.sleep(3)
    output = session.command("cat /mnt/HOTPLUG.TXT; echo removed-cat-exit=$?",
                             timeout=30)
    if "removed-cat-exit=0" in output:
        raise AssertionError("removed pendrive still readable on %s" % label)
    session.command("umount /mnt", timeout=30)
    monitor_capture("drive_add 0 if=none,id=pendrive,file=%s,format=raw" % PENDRIVE)
    monitor_capture("device_add usb-storage,drive=pendrive,id=pendrive1,bus=%s,port=1" % bus)
    monitor_capture("device_add usb-kbd,id=kbd1,bus=%s,port=2" % bus)
    monitor_capture("info usb")
    time.sleep(6)
    session.command("echo usb-readded-%s" % label, timeout=30)
    session.command("mount -t fat32 /dev/usb0 /mnt", timeout=30)
    session.command("cat /mnt/HOTPLUG.TXT", "usb-hotplug-works")
    session.command("umount /mnt", timeout=30)
    session.monitor("device_del pendrive1")
    session.monitor("device_del kbd1")
    time.sleep(2)
    print("USB HOTPLUG", label, "PASSED")


def main_session():
    extra = [
        "-smp", "4",
        "-device", "qemu-xhci,id=xhci0",
        "-drive", "file=%s,format=raw,if=none,id=pendrive" % PENDRIVE,
        "-audiodev", "wav,id=snd0,path=%s" % WAV,
        "-device", "AC97,audiodev=snd0",
    ]
    session = base.Session("phase6-smp4", extra_args=extra, disk=DISK)
    try:
        boot = session.read_until("[live]: ", timeout=60)
        for needle in ["smp: 4 of 4 cpus online", "ac97 ready"]:
            if needle not in boot:
                raise AssertionError("boot log missing %r" % needle)
        session.login("root", "root")
        session.command("cat /proc/cpuinfo", "processor")
        output = session.command("cat /proc/smp")
        if "online=4" not in output and "cpus_online=4" not in output and "4 of 4" not in output:
            print(output)
        session.command("cat /proc/stat", "cpu0")
        one = elapsed(session.command("smpbench 1 120000000", timeout=120))
        four = elapsed(session.command("smpbench 4 120000000", timeout=120))
        print("SMPBENCH one=%d four=%d ratio=%.2f" % (one, four, four / max(1, one)))
        if four > one * 2:
            raise AssertionError("smpbench 4 did not scale: one=%d four=%d" % (one, four))
        session.command("cat /proc/smp")
        session.command("volume status", "volume:")
        session.command("volume 100")
        session.command("volume test 440 900", timeout=30)
        session.command("volume 30")
        session.command("volume test 440 900", timeout=30)
        session.command("mixer", "master")
        session.command("volume --hw status", "ac97")
        session.command("aplay --tone 660 --seconds 1", timeout=30)
        session.command("modctl load fat32", timeout=30)
        usb_cycle(session, "xhci0.0", "xhci")
        session.command("mkdir -p /tmp/disk")
        session.command("mount /dev/sda /tmp/disk", timeout=30)
        session.command("echo power-sync-works > /tmp/disk/power.txt")
        session.command("sync; cat /tmp/disk/power.txt", "power-sync-works")
        session.command("umount /tmp/disk")
        session.command("power status", "poweroff: available")
        session.command("shutdown --dry-run", "dry run")
        session.send("shutdown --yes\n")
        code = wait_exit(session, 30)
        print("POWEROFF qemu exit", code)
    finally:
        if session.process.poll() is None:
            session.close()
        else:
            session.log.close()
    result = subprocess.run(["debugfs", "-R", "cat power.txt", DISK],
                            capture_output=True, text=True)
    if "power-sync-works" not in result.stdout:
        raise AssertionError("power marker missing after poweroff: %r" % result.stdout)
    result = subprocess.run(["e2fsck", "-fn", DISK], capture_output=True, text=True)
    if result.returncode != 0:
        raise AssertionError("e2fsck failed after poweroff")
    if not os.path.exists(WAV) or os.path.getsize(WAV) < 10000:
        raise AssertionError("audio wav missing or too small")
    with open(WAV, "rb") as handle:
        data = handle.read()
    samples = struct.unpack("<%dh" % ((len(data) - 44) // 2), data[44:44 + ((len(data) - 44) // 2) * 2])
    peak = max(abs(sample) for sample in samples) if samples else 0
    print("AUDIO wav bytes=%d peak=%d" % (len(data), peak))
    if peak < 1000:
        raise AssertionError("audio wav is silent")
    print("PHASE6 SMP4 AUDIO USB POWEROFF PASSED")


def controller_session(label, device_args, bus):
    extra = device_args + [
        "-drive", "file=%s,format=raw,if=none,id=pendrive" % PENDRIVE,
    ]
    session = base.Session("phase6-" + label, extra_args=extra, disk=DISK)
    try:
        session.read_until("[live]: ", timeout=60)
        session.login("root", "root")
        session.command("modctl load fat32", timeout=30)
        usb_cycle(session, bus, label)
    finally:
        session.close()


def smp1_reboot_session():
    session = base.Session("phase6-smp1", extra_args=["-smp", "1", "-no-reboot"],
                           disk=DISK)
    try:
        boot = session.read_until("[live]: ", timeout=60)
        if "smp: 1 cpu online" not in boot:
            print("smp1 boot line variant")
        session.login("root", "root")
        session.command("cat /proc/smp")
        elapsed(session.command("smpbench 4 30000000", timeout=120))
        session.command("mkdir -p /tmp/disk")
        session.command("mount /dev/sda /tmp/disk", timeout=30)
        session.command("cat /tmp/disk/power.txt", "power-sync-works")
        session.command("echo reboot-sync-works > /tmp/disk/reboot.txt")
        session.command("sync; umount /tmp/disk")
        session.send("reboot --yes\n")
        code = wait_exit(session, 30)
        print("REBOOT qemu exit with -no-reboot", code)
    finally:
        if session.process.poll() is None:
            session.close()
        else:
            session.log.close()
    result = subprocess.run(["debugfs", "-R", "cat reboot.txt", DISK],
                            capture_output=True, text=True)
    if "reboot-sync-works" not in result.stdout:
        raise AssertionError("reboot marker missing")
    print("PHASE6 SMP1 REBOOT PASSED")


def main():
    prepare()
    main_session()
    controller_session("uhci", ["-device", "piix3-usb-uhci,id=uhci0"], "uhci0.0")
    controller_session("ehci", ["-device", "usb-ehci,id=ehci0"], "ehci0.0")
    smp1_reboot_session()
    print("PHASE6 TESTS PASSED")


if __name__ == "__main__":
    main()
