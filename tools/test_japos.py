#!/usr/bin/env python3
import http.server
import os
import re
import select
import socket
import subprocess
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
DISK = os.path.join(BUILD, "test-disk.img")
SEED = os.path.join(BUILD, "seed.txt")
LOG = os.path.join(BUILD, "qemu-test.log")
MONITOR = os.path.join(BUILD, "monitor.sock")
SCREENSHOT_PPM = os.path.join(BUILD, "screenshot.ppm")
TCP_FORWARD_PORT = 18082
UDP_FORWARD_PORT = 18083


def prepare_disk():
    os.makedirs(BUILD, exist_ok=True)
    with open(SEED, "w") as handle:
        handle.write("seed-content-from-ext2\n")
    subprocess.run(["dd", "if=/dev/zero", "of=" + DISK, "bs=1M", "count=64", "status=none"], check=True)
    subprocess.run(["mke2fs", "-q", "-t", "ext2", "-b", "1024", "-F", DISK], check=True)
    subprocess.run(["debugfs", "-w", "-R", "write " + SEED + " seed.txt", DISK],
                   check=True, capture_output=True)


class HttpHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args):
        pass

    def do_GET(self):
        if self.path == "/redirect":
            self.send_response(302)
            self.send_header("Location", "/hello.txt")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if self.path == "/chunked.txt":
            body = b"chunked-http-works\n"
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            self.wfile.write(b"%x\r\n" % 8)
            self.wfile.write(body[:8])
            self.wfile.write(b"\r\n%x\r\n" % (len(body) - 8))
            self.wfile.write(body[8:])
            self.wfile.write(b"\r\n0\r\n\r\n")
            return
        bodies = {
            "/hello.txt": b"hello-over-tcp\n",
            "/dns.txt": b"dns-udp-works\n",
        }
        body = bodies.get(self.path)
        if body is None:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class HostServices:
    def __init__(self):
        self.http = http.server.ThreadingHTTPServer(("0.0.0.0", 0), HttpHandler)
        self.http_port = self.http.server_address[1]
        self.http_thread = threading.Thread(target=self.http.serve_forever, daemon=True)

    def start(self):
        self.http_thread.start()

    def close(self):
        self.http.shutdown()
        self.http.server_close()


class Session:
    def __init__(self, label):
        if os.path.exists(MONITOR):
            os.unlink(MONITOR)
        self.label = label
        self.process = subprocess.Popen(
            [
                "qemu-system-x86_64",
                "-m", "256M",
                "-cdrom", os.path.join(BUILD, "japos.iso"),
                "-serial", "stdio",
                "-display", "none",
                "-monitor", "unix:" + MONITOR + ",server,nowait",
                "-drive", "file=" + DISK + ",format=raw,if=none,id=disk0",
                "-device", "ahci,id=ahci0",
                "-device", "ide-hd,drive=disk0,bus=ahci0.0",
                "-netdev",
                "user,id=net0,hostfwd=tcp::%d-:8080,hostfwd=udp::%d-:18081" %
                (TCP_FORWARD_PORT, UDP_FORWARD_PORT),
                "-device", "e1000,netdev=net0,mac=52:54:00:12:34:56",
            ],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        self.buffer = b""
        self.log = open(LOG, "ab")

    def read_until(self, needle, timeout=30):
        deadline = time.time() + timeout
        encoded = needle.encode()
        while encoded not in self.buffer:
            remaining = deadline - time.time()
            if remaining <= 0:
                raise TimeoutError("waiting for %r, tail: %r" % (needle, self.buffer[-3000:]))
            ready, _, _ = select.select([self.process.stdout], [], [], min(remaining, 1))
            if not ready:
                if self.process.poll() is not None:
                    raise RuntimeError("qemu exited with %s, tail: %r" %
                                       (self.process.returncode, self.buffer[-3000:]))
                continue
            chunk = os.read(self.process.stdout.fileno(), 65536)
            if not chunk:
                raise RuntimeError("qemu output closed, tail: %r" % self.buffer[-3000:])
            self.buffer += chunk
            self.log.write(chunk)
            self.log.flush()
        index = self.buffer.index(encoded) + len(encoded)
        result = self.buffer[:index]
        self.buffer = self.buffer[index:]
        return result.decode(errors="replace")

    def send(self, text):
        self.process.stdin.write(text.encode())
        self.process.stdin.flush()
        time.sleep(0.15)

    def command(self, text, expect=None, timeout=30):
        self.send(text + "\n")
        output = self.read_until("japos> ", timeout=timeout)
        print("$ " + text)
        print(output, end="")
        if expect and expect not in output:
            raise AssertionError("command %r did not produce %r" % (text, expect))
        return output

    def login(self, username, password):
        self.send(username + "\n")
        self.read_until("password: ")
        self.send(password + "\n")
        self.read_until("japos> ")

    def screenshot(self):
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.connect(MONITOR)
        sock.recv(4096)
        sock.sendall(("screendump " + SCREENSHOT_PPM + "\n").encode())
        time.sleep(1)
        sock.close()

    def close(self):
        self.process.terminate()
        try:
            self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()
        self.log.close()


def background_pid(output):
    match = re.search(r"\[(\d+)\]", output)
    if not match:
        raise AssertionError("background pid missing from %r" % output)
    return int(match.group(1))


def first_boot(services):
    session = Session("first")
    try:
        boot = session.read_until("login: ", timeout=45)
        print(boot, end="")
        for needle in ["JapOS 1.0", "framebuffer:", "initrd:", "ahci:", "blkdev: sda",
                       "net: IPv4 stack ready", "e1000: Intel 100e",
                       "eth0: 10.0.2.15/24 gateway 10.0.2.2 dns 10.0.2.3",
                       "init: JapOS init started (pid 1)"]:
            if needle not in boot:
                raise AssertionError("boot log missing %r" % needle)
        session.login("root", "root")
        session.command("uname -a", "JapOS")
        session.command("ls /", "bin")
        session.command("ifconfig eth0", "inet 10.0.2.15 netmask 255.255.255.0")
        session.command("cat /etc/resolv.conf", "nameserver 10.0.2.3")
        session.command("ping -c 2 10.0.2.2", "2 packets transmitted, 2 received, 0% packet loss")
        session.command("ping -c 1 localhost", "1 packets transmitted, 1 received")
        session.command("cat /proc/net/arp", "10.0.2.2")
        session.command("wget -q -O /tmp/hello-http.txt http://10.0.2.2:%d/hello.txt" %
                        services.http_port)
        session.command("cat /tmp/hello-http.txt", "hello-over-tcp")
        session.command("wget -q -O /tmp/chunked.txt http://10.0.2.2:%d/chunked.txt" %
                        services.http_port)
        session.command("cat /tmp/chunked.txt", "chunked-http-works")
        session.command("wget -q -O /tmp/redirect.txt http://10.0.2.2:%d/redirect" %
                        services.http_port)
        session.command("cat /tmp/redirect.txt", "hello-over-tcp")
        output = session.command("dnsd 5353 japos.test=10.0.2.2 > /tmp/dnsd.log &")
        dns_pid = background_pid(output)
        session.command("sleep 1; echo nameserver 127.0.0.1:5353 > /etc/resolv.conf")
        session.command("wget -q -O /tmp/dns.txt http://japos.test:%d/dns.txt" %
                        services.http_port)
        session.command("cat /tmp/dns.txt", "dns-udp-works")
        session.command("kill %d; sleep 1; cat /tmp/dnsd.log" % dns_pid,
                        "dnsd: japos.test -> 10.0.2.2")
        session.command("udhcp eth0", "eth0: 10.0.2.15/24")
        output = session.command("nc -l 8080 > /tmp/tcp-server.txt < /dev/null &")
        tcp_pid = background_pid(output)
        session.command("sleep 1")
        deadline = time.time() + 10
        while True:
            try:
                with socket.create_connection(("127.0.0.1", TCP_FORWARD_PORT), timeout=2) as client:
                    client.sendall(b"tcp-server-works\n")
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.25)
        session.command("wait; cat /tmp/tcp-server.txt", "tcp-server-works")
        output = session.command("nc -u -l 18081 > /tmp/udp-server.txt < /dev/null &")
        udp_pid = background_pid(output)
        session.command("sleep 1; echo udp-server-works | nc -u -w 1 127.0.0.1 18081")
        session.command("kill %d; sleep 1; cat /tmp/udp-server.txt" % udp_pid,
                        "udp-server-works")
        session.command("echo hello-japos > /tmp/hello.txt")
        session.command("cat /tmp/hello.txt", "hello-japos")
        session.command("wc /tmp/hello.txt")
        session.command("echo abcdef | grep cde", "abcdef")
        session.command("ps", "shell")
        session.command("mkdir /tmp/dir && echo nested > /tmp/dir/file.txt && cat /tmp/dir/file.txt", "nested")
        session.command("cp /tmp/dir/file.txt /tmp/copy.txt && mv /tmp/copy.txt /tmp/moved.txt && cat /tmp/moved.txt", "nested")
        session.command("echo 'echo script-works' > /tmp/script.sh && sh /tmp/script.sh", "script-works")
        session.command("false || echo or-works", "or-works")
        session.command("true && echo and-works", "and-works")
        session.command("sleep 1 & jobs")
        session.command("wait; echo wait-done", "wait-done")
        session.send("edit /tmp/edit.txt\n")
        time.sleep(1)
        session.send("edited-text")
        time.sleep(0.5)
        session.send("\x13")
        time.sleep(0.5)
        session.send("\x11")
        session.read_until("japos> ")
        session.command("cat /tmp/edit.txt", "edited-text")
        session.command("mount -t ext2 /dev/sda /mnt && ls /mnt", "seed.txt")
        session.command("cat /mnt/seed.txt", "seed-content-from-ext2")
        session.command("echo ext2-write-works > /mnt/written.txt")
        session.command("mkdir /mnt/sub && echo deep-content > /mnt/sub/deep.txt && cat /mnt/sub/deep.txt", "deep-content")
        session.command("ln -s written.txt /mnt/link.txt && cat /mnt/link.txt", "ext2-write-works")
        session.command("ln /mnt/written.txt /mnt/hard.txt && cat /mnt/hard.txt", "ext2-write-works")
        session.command("chmod 600 /mnt/written.txt && ls -l /mnt")
        session.command("df; free", "Mem:")
        session.screenshot()
        session.command("umount /mnt && mount -t ext2 /dev/sda /mnt && echo remounted", "remounted")
        session.command("jap-install", "edited /mnt/etc/rc and /etc/rc for switch-root /dev/sda /mnt",
                        timeout=60)
        session.command("cat /mnt/etc/rc", "switch-root /dev/sda /mnt")
        session.command("cat /etc/rc", "switch-root /dev/sda /mnt")
        session.command("cat /mnt/etc/japos-installed", "root_device=/dev/sda")
        session.command("ls /mnt/bin", "jap-install")
        session.command("echo installed-root-works > /mnt/root/installed-only.txt")
        session.command("cat /mnt/root/installed-only.txt", "installed-root-works")
        session.send("exit\n")
        session.read_until("login: ")
        session.login("user", "user")
        session.command("whoami", "user")
        session.command("id", "uid=1000")
        session.send("exit\n")
        session.read_until("login: ")
        print("FIRST BOOT TESTS PASSED")
    finally:
        session.close()


def second_boot(services):
    session = Session("second")
    try:
        boot = session.read_until("login: ", timeout=45)
        print(boot, end="")
        for needle in ["init: installed JapOS found on /dev/sda",
                       "init: switching root to /mnt",
                       "vfs: root switched to /mnt (/dev/sda on /)",
                       "eth0: 10.0.2.15/24 gateway 10.0.2.2 dns 10.0.2.3"]:
            if needle not in boot:
                raise AssertionError("second boot log missing %r" % needle)
        session.login("root", "root")
        output = session.command("mount", "/dev/sda on / type ext2")
        if output.count("tmpfs on /tmp") != 1:
            raise AssertionError("duplicate tmpfs mount after switch-root")
        session.command("cat /root/installed-only.txt", "installed-root-works")
        session.command("cat /seed.txt", "seed-content-from-ext2")
        session.command("cat /etc/rc", "switch-root /dev/sda /mnt")
        session.command("ifconfig eth0", "inet 10.0.2.15")
        session.command("ping -c 1 10.0.2.2", "1 packets transmitted, 1 received")
        session.command("wget -q -O /tmp/after-switch-http.txt http://10.0.2.2:%d/hello.txt" %
                        services.http_port)
        session.command("cat /tmp/after-switch-http.txt", "hello-over-tcp")
        session.command("echo after-switch-works > /root/after-switch.txt")
        session.command("cat /root/after-switch.txt", "after-switch-works")
        session.send("exit\n")
        session.read_until("login: ")
        print("SECOND BOOT SWITCH-ROOT TESTS PASSED")
    finally:
        session.close()


def host_verification():
    checks = {
        "written.txt": "ext2-write-works",
        "sub/deep.txt": "deep-content",
        "root/installed-only.txt": "installed-root-works",
        "root/after-switch.txt": "after-switch-works",
        "etc/rc": "switch-root /dev/sda /mnt",
        "etc/japos-installed": "root_device=/dev/sda",
    }
    for path, expected in checks.items():
        result = subprocess.run(["debugfs", "-R", "cat " + path, DISK],
                                capture_output=True, text=True)
        print("debugfs %s: %s" % (path, result.stdout.strip().splitlines()[:2]))
        if expected not in result.stdout:
            raise AssertionError("host verification failed for %s" % path)
    result = subprocess.run(["e2fsck", "-fn", DISK], capture_output=True, text=True)
    print(result.stdout)
    if result.returncode != 0:
        raise AssertionError("e2fsck failed with %s" % result.returncode)
    print("EXT2 HOST VERIFICATION PASSED")


def main():
    if os.path.exists(LOG):
        os.unlink(LOG)
    prepare_disk()
    services = HostServices()
    services.start()
    try:
        first_boot(services)
        second_boot(services)
    finally:
        services.close()
    host_verification()
    print("ALL TESTS PASSED")


if __name__ == "__main__":
    main()
