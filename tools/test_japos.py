#!/usr/bin/env python3
import hashlib
import http.server
import io
import os
import re
import select
import socket
import ssl
import subprocess
import tarfile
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
TLS_FORWARD_PORT = 18084
TLS_DIR = os.path.join(BUILD, "test-tls")
PKG_DIR = os.path.join(BUILD, "test-pkg")
PKG_BAD_DIR = os.path.join(BUILD, "test-pkg-bad")


def prepare_tls_material():
    os.makedirs(TLS_DIR, exist_ok=True)
    ca_key = os.path.join(TLS_DIR, "ca-key.pem")
    ca_cert = os.path.join(TLS_DIR, "ca.pem")
    server_key = os.path.join(TLS_DIR, "key.pem")
    server_csr = os.path.join(TLS_DIR, "server.csr")
    server_cert = os.path.join(TLS_DIR, "cert.pem")
    extensions = os.path.join(TLS_DIR, "extensions.cnf")
    with open(extensions, "w") as handle:
        handle.write("subjectAltName=IP:10.0.2.2,DNS:localhost,DNS:japos.test\n")
        handle.write("extendedKeyUsage=serverAuth\n")
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                    "-keyout", ca_key, "-out", ca_cert, "-days", "2",
                    "-subj", "/CN=JapOS Test CA"], check=True, capture_output=True)
    subprocess.run(["openssl", "req", "-newkey", "rsa:2048", "-nodes",
                    "-keyout", server_key, "-out", server_csr,
                    "-subj", "/CN=localhost"], check=True, capture_output=True)
    subprocess.run(["openssl", "x509", "-req", "-in", server_csr, "-CA", ca_cert,
                    "-CAkey", ca_key, "-CAcreateserial", "-out", server_cert,
                    "-days", "2", "-extfile", extensions],
                   check=True, capture_output=True)
    return ca_cert, server_cert, server_key


def prepare_disk():
    os.makedirs(BUILD, exist_ok=True)
    with open(SEED, "w") as handle:
        handle.write("seed-content-from-ext2\n")
    subprocess.run(["dd", "if=/dev/zero", "of=" + DISK, "bs=1M", "count=64", "status=none"], check=True)
    subprocess.run(["mke2fs", "-q", "-t", "ext2", "-b", "1024", "-F", DISK], check=True)
    subprocess.run(["debugfs", "-w", "-R", "write " + SEED + " seed.txt", DISK],
                   check=True, capture_output=True)


def prepare_pkg_material():
    for directory in [PKG_DIR, PKG_BAD_DIR]:
        os.makedirs(os.path.join(directory, "packages"), exist_ok=True)
    entries = [
        ("bin/hello", open(os.path.join(BUILD, "bin", "echo"), "rb").read(), 0o755),
        ("cfg/hello.conf", b"greeting=Hello\n", 0o644),
        ("lib/hello.txt", b"hello library placeholder\n", 0o644),
        ("licenses/MIT.txt", b"MIT License test text\n", 0o644),
        ("package.txt", b"name=hello\nversion=1.0.0\ndescription=Hello package test\ndepends=-\n", 0o644),
        ("version.txt", b"1.0.0\n", 0o644),
    ]
    tar_path = os.path.join(PKG_DIR, "packages", "hello-1.0.0.tar")
    with tarfile.open(tar_path, "w", format=tarfile.USTAR_FORMAT) as archive:
        for name, body, mode in entries:
            info = tarfile.TarInfo(name)
            info.size = len(body)
            info.mode = mode
            info.mtime = 0
            info.uid = 0
            info.gid = 0
            info.uname = ""
            info.gname = ""
            archive.addfile(info, io.BytesIO(body))
    with open(tar_path, "rb") as handle:
        body = handle.read()
    digest = hashlib.sha256(body).hexdigest()
    index = "hello|1.0.0|hello-1.0.0.tar|%d|%s|-|Hello package test\n" % (len(body), digest)
    with open(os.path.join(PKG_DIR, "index.txt"), "w") as handle:
        handle.write("# test index\n" + index)
    with open(os.path.join(PKG_BAD_DIR, "packages", "hello-1.0.0.tar"), "wb") as handle:
        handle.write(body)
    bad_index = "hello|1.0.0|hello-1.0.0.tar|%d|%s|-|Hello package test\n" % (
        len(body), "0" * 64)
    with open(os.path.join(PKG_BAD_DIR, "index.txt"), "w") as handle:
        handle.write("# tampered test index\n" + bad_index)


class HttpHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args):
        pass

    def do_GET(self):
        if self.path.startswith("/pkg/") or self.path.startswith("/pkg-bad/"):
            base = PKG_BAD_DIR if self.path.startswith("/pkg-bad/") else PKG_DIR
            relative = self.path.split("/", 2)[2]
            target = os.path.normpath(os.path.join(base, relative))
            if not target.startswith(base) or not os.path.isfile(target):
                self.send_response(404)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            with open(target, "rb") as handle:
                body = handle.read()
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/redirect-secure":
            self.send_response(302)
            self.send_header("Location", "/secure.txt")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if self.path in ("/ca.pem", "/cert.pem", "/key.pem"):
            with open(os.path.join(TLS_DIR, self.path[1:]), "rb") as handle:
                body = handle.read()
            self.send_response(200)
            self.send_header("Content-Type", "application/x-pem-file")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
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
            "/secure.txt": b"https-works\n",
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
        self.ca_cert, self.server_cert, self.server_key = prepare_tls_material()
        self.http = http.server.ThreadingHTTPServer(("0.0.0.0", 0), HttpHandler)
        self.http_port = self.http.server_address[1]
        self.http_thread = threading.Thread(target=self.http.serve_forever, daemon=True)
        self.https = http.server.ThreadingHTTPServer(("0.0.0.0", 0), HttpHandler)
        self.https_port = self.https.server_address[1]
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(self.server_cert, self.server_key)
        self.https.socket = context.wrap_socket(self.https.socket, server_side=True)
        self.https_thread = threading.Thread(target=self.https.serve_forever, daemon=True)
        self.tls_echo_listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.tls_echo_listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.tls_echo_listener.bind(("0.0.0.0", 0))
        self.tls_echo_listener.listen(4)
        self.tls_echo_port = self.tls_echo_listener.getsockname()[1]
        self.tls_context = context
        self.tls_echo_thread = threading.Thread(target=self.tls_echo_loop, daemon=True)

    def tls_echo_loop(self):
        while True:
            try:
                connection, _ = self.tls_echo_listener.accept()
            except OSError:
                return
            try:
                with self.tls_context.wrap_socket(connection, server_side=True) as secure:
                    data = secure.recv(4096)
                    if data:
                        secure.sendall(b"tls-client-works\n")
            except (OSError, ssl.SSLError):
                pass

    def start(self):
        self.http_thread.start()
        self.https_thread.start()
        self.tls_echo_thread.start()

    def close(self):
        self.http.shutdown()
        self.http.server_close()
        self.https.shutdown()
        self.https.server_close()
        self.tls_echo_listener.close()


def ovmf_args():
    code = "/usr/share/OVMF/OVMF_CODE_4M.fd"
    vars_src = "/usr/share/OVMF/OVMF_VARS_4M.fd"
    if not os.path.exists(code) or not os.path.exists(vars_src):
        return []
    force = os.environ.get("JAPOS_UEFI") == "1"
    has_bios_grub = os.path.isdir("/usr/lib/grub/i386-pc")
    if not force and has_bios_grub:
        return []
    vars_copy = os.path.join(BUILD, "OVMF_VARS.fd")
    if not os.path.exists(vars_copy):
        with open(vars_src, "rb") as src, open(vars_copy, "wb") as dst:
            dst.write(src.read())
    return [
        "-drive", "if=pflash,format=raw,readonly=on,file=" + code,
        "-drive", "if=pflash,format=raw,file=" + vars_copy,
    ]


class Session:
    def __init__(self, label, extra_args=None, default_net=True, boot="text", disk=None):
        if os.path.exists(MONITOR):
            os.unlink(MONITOR)
        self.label = label
        cmd = [
            "qemu-system-x86_64",
            "-m", "256M",
            "-cpu", "qemu64,+rdrand,+rdseed",
        ] + ovmf_args() + [
            "-cdrom", os.path.join(BUILD, "japos.iso"),
            "-boot", "order=d",
            "-serial", "stdio",
            "-display", "none",
            "-monitor", "unix:" + MONITOR + ",server,nowait",
            "-drive", "file=" + (disk or DISK) + ",format=raw,if=none,id=disk0",
            "-device", "ahci,id=ahci0",
            "-device", "ide-hd,drive=disk0,bus=ahci0.0",
        ]
        if default_net:
            cmd += [
                "-netdev",
                "user,id=net0,hostfwd=tcp::%d-:8080,hostfwd=udp::%d-:18081,hostfwd=tcp::%d-:8443" %
                (TCP_FORWARD_PORT, UDP_FORWARD_PORT, TLS_FORWARD_PORT),
                "-device", "e1000,netdev=net0,mac=52:54:00:12:34:56",
                "-netdev", "user,id=net1",
                "-device", "rtl8139,netdev=net1,mac=52:54:00:aa:bb:cc",
            ]
        if extra_args:
            cmd += extra_args
        if os.environ.get("JAPOS_GPU") == "1":
            cmd += ["-device", "virtio-gpu-pci"]
        self.process = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        self.buffer = b""
        self.log = open(LOG, "ab")
        self.boot = boot
        if boot in ("text", "live", "installer"):
            threading.Thread(target=self.select_grub_entry, daemon=True).start()
    def select_grub_entry(self):
        downs = {"live": 1, "text": 2, "installer": 3}[self.boot]
        time.sleep(0.8)
        for _ in range(downs):
            self.monitor("sendkey down")
        self.monitor("sendkey ret")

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

    def monitor(self, command):
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.connect(MONITOR)
        sock.recv(4096)
        sock.sendall((command + "\n").encode())
        time.sleep(0.3)
        sock.close()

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


def guest_write(session, path, lines):
    for index, line in enumerate(lines):
        redirect = ">" if index == 0 else ">>"
        session.command("echo '%s' %s %s" % (line, redirect, path))


def toolchain_hello(session, directory, tag):
    source = directory + "/hello-" + tag + ".c"
    binary = directory + "/hello-" + tag
    guest_write(session, source, [
        "#include <stdio.h>",
        'int main(void) { printf("hello, JapOS %d\\n", 42); return 7; }',
    ])
    session.command("cc %s -o %s" % (source, binary), timeout=90)
    output = session.command("%s; echo hello-exit=$?" % binary)
    if "hello, JapOS 42" not in output or "hello-exit=7" not in output:
        raise AssertionError("toolchain hello failed: %r" % output)


def toolchain_tests(session):
    output = session.command("ls /bin")
    for name in ["cc", "chibicc", "as", "ld"]:
        if name not in output.split():
            raise AssertionError("/bin missing toolchain program %r" % name)
    session.command("as --version", "JapOS as 1.0")
    session.command("ld --version", "JapOS ld 1.0")
    output = session.command("ls /usr/lib")
    for name in ["crt0.o", "libc.a"]:
        if name not in output.split():
            raise AssertionError("/usr/lib missing %r" % name)
    session.command("ls /usr/include", "stdio.h")
    toolchain_hello(session, "/tmp", "first")
    guest_write(session, "/tmp/add.c", [
        "int add(int a, int b) { return a + b; }",
    ])
    guest_write(session, "/tmp/main.c", [
        "#include <stdio.h>",
        "int add(int a, int b);",
        'int main(void) { printf("multi-file %d\\n", add(20, 22)); return 0; }',
    ])
    session.command("cc /tmp/main.c /tmp/add.c -o /tmp/multi-prog", timeout=90)
    session.command("/tmp/multi-prog", "multi-file 42")
    session.command("cc -c /tmp/add.c -o /tmp/add-object.o", timeout=90)
    session.command("ls -l /tmp/add-object.o", "add-object.o")
    session.command("cc -S /tmp/hello-first.c -o /tmp/hello-first.s", timeout=90)
    session.command("grep main /tmp/hello-first.s", "main")
    guest_write(session, "/tmp/bad.c", [
        "int missing_fn(void);",
        "int main(void) { return missing_fn(); }",
    ])
    output = session.command("cc /tmp/bad.c -o /tmp/badprog; echo bad-cc-exit=$?",
                             timeout=90)
    if "undefined symbol missing_fn" not in output:
        raise AssertionError("undefined symbol error missing: %r" % output)
    if "bad-cc-exit=0" in output:
        raise AssertionError("cc succeeded despite undefined symbol: %r" % output)
    session.command("test -e /tmp/badprog || echo absent-$?", "absent-1")
    print("TOOLCHAIN TESTS PASSED")


def ipc_tests(session):
    session.command("ipctest", "ipctest: all tests passed", timeout=60)
    session.command("cat /proc/ipc", "name owner_uid owner_pid public pending")
    session.command("ls /dev", "mouse")
    session.command("ipctest mouse-denied", "mouse denied without video group")
    session.command("ipctest mouse > /tmp/mouse.txt 2>&1 &")
    time.sleep(1)
    session.monitor("mouse_move 40 25")
    session.monitor("mouse_button 1")
    time.sleep(0.5)
    session.monitor("mouse_button 0")
    session.monitor("mouse_move -10 -5")
    session.command("wait; cat /tmp/mouse.txt", "mouse-event", timeout=30)
    guest_write(session, "/tmp/egid.c", [
        "#include <stdio.h>",
        "#include <unistd.h>",
        'int main(void) { printf("egid=%d\\n", getegid()); return 0; }',
    ])
    session.command("cc /tmp/egid.c -o /tmp/egid", timeout=90)
    session.command("chown root:video /tmp/egid && chmod 2755 /tmp/egid && ls -l /tmp/egid")
    print("IPC MOUSE TESTS PASSED")


def gpu_tests(session):
    session.command("ls /dev", "gpu0")
    session.command("ls -l /dev/gpu0", "gpu0")
    session.command("ls /usr/include/sys", "gpu.h")
    output = session.command("gpuinfo")
    session.command("gputest --denied-test", "gpu0 denied without video group")
    if "present: 1" not in output:
        if "present: 0" not in output or "fallback: framebuffer" not in output:
            raise AssertionError("gpuinfo fallback missing: %r" % output)
        session.command("cat /proc/gpu", "fallback: framebuffer")
        output = session.command("gputest --frames 5; echo gputest-exit=$?")
        if "no VirtioGPU device" not in output or "gputest-exit=2" not in output:
            raise AssertionError("gputest fallback failed: %r" % output)
        print("GPU TESTS SKIPPED (no virtio-gpu-pci device, fallback verified)")
        return
    if "name: virtio-gpu" not in output:
        raise AssertionError("gpuinfo device missing: %r" % output)
    session.command("cat /proc/gpu", "name: virtio-gpu")
    session.command("gputest --frames 30", "gputest: all tests passed", timeout=60)
    output = session.command("gputest --frames 5 --hold-seconds 10 > /tmp/gputest-hold.log 2>&1 &")
    hold_pid = background_pid(output)
    time.sleep(2)
    session.screenshot()
    output = session.command("gputest --try-master; echo try-master-exit=$?")
    if "gpu master busy" not in output or "try-master-exit=4" not in output:
        raise AssertionError("second gpu master was not refused: %r" % output)
    session.command("kill %d; sleep 1; cat /tmp/gputest-hold.log" % hold_pid,
                    "presented 5 frames")
    session.command("gputest --try-master", "gpu master acquired")
    session.command("gputest --frames 10", "gputest: all tests passed", timeout=60)
    print("GPU TESTS PASSED")


def wm_tests(session):
    session.command("ls -l /bin/ui", "-rwxr-sr-x")
    session.command("ls /dev", "fb0")
    session.command("ls /usr/share/icons", "files.png")
    session.command("ls /usr/share/wallpapers", "default.jpg")
    session.command("ls /usr/share/applications", "files.desktop")
    session.command("ls /usr/share/applications", "settings.desktop")
    session.command("ls /usr/share/applications", "software.desktop")
    session.command("ls /usr/share/applications", "browser.desktop")
    session.command("ls /usr/share/icons", "browser.png")
    session.command("cat /usr/share/applications/browser.desktop",
                    "Exec=/usr/bin/browser")
    session.command("cat /usr/share/browser/japsearch.html", "JapSearch")
    session.command("ls /usr/share/icons", "software.png")
    for name in ["documents", "spreadsheet", "calendar", "contacts",
                 "music", "pdfviewer", "mail", "backup"]:
        session.command("ls /usr/share/applications", name + ".desktop")
        session.command("ls /usr/share/icons", name + ".png")
    session.command("ls /bin", "jap-backup")
    session.command("ls /bin", "jap-update")
    session.command("/usr/apps/documents --selftest", "PASS", timeout=60)
    session.command("/usr/apps/spreadsheet --selftest", "PASS", timeout=60)
    session.command("/usr/apps/calendar --selftest", "PASS", timeout=60)
    session.command("/usr/apps/contacts --selftest", "PASS", timeout=60)
    session.command("ls /usr/lib", "libgui.a")
    session.command("ls /usr/include", "gui.h")
    session.command("cat /etc/ui.conf", "wallpaper=default")
    output = session.command("guidemo; echo guidemo-exit=$?")
    if "start the window manager first" not in output or "guidemo-exit=1" not in output:
        raise AssertionError("guidemo without WM did not fail cleanly: %r" % output)
    guest_write(session, "/tmp/guihello.c", [
        "#include <gui.h>",
        "#include <stdio.h>",
        "int main(void) { gui_t *g = gui_connect(\"guihello\");",
        "if (!g) { printf(\"no-wm\\n\"); return 3; }",
        "int w = gui_create_window(g, \"Hello\", 320, 200, \"settings\");",
        "gui_clear(g, w, GUI_RGB(240, 244, 248));",
        "gui_text(g, w, 16, 16, 1, GUI_RGB(20, 30, 40), \"compiled with cc -lgui\");",
        "gui_present(g, w); gui_destroy_window(g, w); gui_disconnect(g);",
        "printf(\"guihello-ok\\n\"); return 0; }",
    ])
    session.command("cc /tmp/guihello.c -lgui -o /tmp/guihello", timeout=90)
    session.command("/tmp/guihello; echo guihello-exit=$?", "guihello-exit=3")
    output = session.command("ls /usr/apps")
    for name in ["files", "notes", "term", "tasks", "image_viewer",
                 "settings", "software", "documents", "spreadsheet",
                 "calendar", "contacts", "music", "pdfviewer", "mail",
                 "backup", "snake", "tetris", "pong"]:
        if name not in output.split():
            raise AssertionError("/usr/apps missing app %r" % name)
    output = session.command("/usr/apps/snake; echo snake-exit=$?")
    if "snake-exit=1" not in output:
        raise AssertionError("snake without WM did not fail cleanly: %r" % output)
    if os.environ.get("JAPOS_GPU") == "1":
        output = session.command(
            "gputest --frames 5 --hold-seconds 10 > /tmp/gputest-wm-hold.log 2>&1 &")
        hold_pid = background_pid(output)
        time.sleep(2)
        output = session.command("/bin/ui < /dev/null > /tmp/ui-busy.log 2>&1 &")
        busy_ui_pid = background_pid(output)
        time.sleep(4)
        output = session.command("cat /tmp/ui-busy.log")
        if "using framebuffer fallback" not in output or "GPU master unavailable" not in output:
            raise AssertionError("busy-master WM did not fall back: %r" % output)
        session.command("kill %d; sleep 1" % busy_ui_pid)
        session.command("kill %d; sleep 1" % hold_pid)
    output = session.command("/bin/ui < /dev/null > /tmp/ui.log 2>&1 &")
    ui_pid = background_pid(output)
    time.sleep(2)
    if os.environ.get("JAPOS_GPU") == "1":
        session.command("cat /tmp/ui.log", "using VirtioGPU")
    else:
        session.command("cat /tmp/ui.log", "using framebuffer fallback")
    session.command("cat /proc/ipc", "ui")
    session.command("/tmp/guihello", "guihello-ok")
    guest_write(session, "/tmp/clip.c", [
        "#include <gui.h>",
        "#include <stdio.h>",
        "#include <stdlib.h>",
        "#include <string.h>",
        "int main(int argc, char **argv) {",
        "gui_t *g = gui_connect(\"clip-test\"); if (!g) return 1;",
        "if (argc > 1 && strcmp(argv[1], \"set\") == 0)",
        "printf(\"clip-set=%d\\n\", gui_clipboard_set_text(g, \"suite-clipboard\"));",
        "else if (argc > 1 && strcmp(argv[1], \"notify\") == 0)",
        "printf(\"notify=%d\\n\", gui_notify(g, \"Suite\", \"Desktop services\", GUI_NOTIFY_LOW));",
        "else { char *p = gui_clipboard_get_text(g);",
        "printf(\"clip-get=%s\\n\", p ? p : \"(null)\"); free(p); }",
        "gui_disconnect(g); return 0; }",
    ])
    session.command("cc /tmp/clip.c -lgui -o /tmp/clip", timeout=90)
    session.command("/tmp/clip set", "clip-set=0")
    session.command("/tmp/clip get", "clip-get=suite-clipboard")
    session.command("/tmp/clip notify", "notify=0")
    session.command("guibench --frames 5 --windows 2", "guibench: screen=", timeout=60)
    session.command("guibench --scenario surface --frames 5 --windows 1",
                    "scenario=surface", timeout=60)
    session.command("guibench --scenario drag --frames 5 --windows 1",
                    "scenario=drag", timeout=60)
    output = session.command("guidemo > /tmp/guidemo.log 2>&1 &")
    demo_pid = background_pid(output)
    time.sleep(2)
    session.command("ps", "guidemo")
    session.screenshot()
    session.command("kill %d; sleep 1" % demo_pid)
    session.command("gldemo --frames 30 --bench", "backend=libgui-window",
                    timeout=60)
    session.command("gldemo --frames 30 --bench", "gldemo: all tests passed",
                    timeout=60)
    guest_write(session, "/tmp/app-note.txt", ["hello from notes app"])
    output = session.command("/usr/apps/notes /tmp/app-note.txt > /tmp/notes.log 2>&1 &")
    notes_pid = background_pid(output)
    output = session.command("/usr/apps/snake > /tmp/snake.log 2>&1 &")
    snake_pid = background_pid(output)
    time.sleep(2)
    output = session.command("ps")
    if "notes" not in output or "snake" not in output:
        raise AssertionError("apps not running: %r" % output)
    session.screenshot()
    session.command("kill %d %d; sleep 1; echo apps-stopped" % (notes_pid, snake_pid),
                    "apps-stopped")
    print("APPS TESTS PASSED")
    session.command("kill %d; sleep 1; echo wm-stopped" % ui_pid, "wm-stopped")
    session.command("cat /tmp/ui.log; echo ui-log-end", "ui-log-end")
    print("WM TESTS PASSED")


def gl_tests(session):
    session.command("ls /usr/lib", "libTinyGL.a")
    session.command("ls /usr/include/GL", "gl.h")
    session.command("ls /usr/include", "tgl_japos.h")
    guest_write(session, "/tmp/glhello.c", [
        "#include <GL/gl.h>",
        "#include <gui.h>",
        "#include <stdio.h>",
        "#include <tgl_japos.h>",
        "int main(void) {",
        "tgl_surface_t *s = tgl_surface_create(320, 240, TGL_SURFACE_OFFSCREEN);",
        "if (!s) return 2;",
        "glViewport(0, 0, 320, 240);",
        "glClearColor(0.1f, 0.2f, 0.4f, 1.0f);",
        "glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);",
        "glBegin(GL_TRIANGLES);",
        "glColor3f(1.0f, 0.5f, 0.2f);",
        "glVertex3f(-0.6f, -0.6f, 0.0f);",
        "glVertex3f(0.6f, -0.6f, 0.0f);",
        "glVertex3f(0.0f, 0.7f, 0.0f);",
        "glEnd();",
        "if (tgl_surface_swap_buffers(s) < 0) return 3;",
        "struct tgl_stats st; tgl_surface_stats(s, &st);",
        "printf(\"glhello-ok frames=%llu damage=%llu\\n\",",
        "(unsigned long long)st.frames,",
        "(unsigned long long)st.damage_pixels);",
        "tgl_surface_destroy(s); return 0; }",
    ])
    session.command("cc /tmp/glhello.c -lgui -lTinyGL -o /tmp/glhello",
                    timeout=90)
    session.command("/tmp/glhello", "glhello-ok frames=1")
    session.command("gldemo --offscreen --frames 30", "backend=cpu",
                    timeout=60)
    output = session.command("gldemo --fullscreen --frames 30", timeout=60)
    if os.environ.get("JAPOS_GPU") == "1":
        if "backend=virtio-gpu" not in output:
            raise AssertionError("gldemo fullscreen did not use GPU: %r" % output)
    else:
        if "backend=framebuffer" not in output:
            raise AssertionError("gldemo fullscreen did not fall back: %r" % output)
    if "gldemo: all tests passed" not in output:
        raise AssertionError("gldemo fullscreen failed: %r" % output)
    print("TINYGL TESTS PASSED")


def pkg_tests(session, services):
    session.command("pkg --version", "JapOS pkg")
    session.command("export PKG_REPOSITORY=http://10.0.2.2:%d/pkg/" % services.http_port)
    session.command("pkg update", "1 packages available")
    session.command("pkg list", "hello 1.0.0")
    session.command("pkg search hello", "Hello package test")
    session.command("pkg info hello", "SHA-256:")
    session.command("pkg install hello", "Installed hello 1.0.0", timeout=60)
    session.command("hello pkg-works", "pkg-works")
    session.command("cat /usr/share/licenses/hello/MIT.txt", "MIT License test text")
    session.command("cat /etc/hello/hello.conf", "greeting=Hello")
    session.command("ls /var/lib/pkg/installed", "hello.db")
    session.command("echo greeting=Edited > /etc/hello/hello.conf")
    session.command("pkg remove hello", "Preserved edited config")
    session.command("cat /etc/hello/hello.conf", "greeting=Edited")
    session.command("test ! -e /usr/bin/hello && echo hello-removed", "hello-removed")
    session.command("export PKG_REPOSITORY=http://10.0.2.2:%d/pkg-bad/" % services.http_port)
    session.command("pkg update", "1 packages available")
    session.command("pkg install hello; echo bad-install-exit=$?", "SHA-256 mismatch")
    session.command("test ! -e /usr/bin/hello && echo bad-not-installed", "bad-not-installed")
    session.command("export PKG_REPOSITORY=https://10.0.2.2:%d/pkg/" % services.https_port)
    session.command("export PKG_CA_FILE=/tmp/ca.pem")
    session.command("pkg update", "1 packages available")
    session.command("pkg install hello", "Installed hello 1.0.0", timeout=60)
    session.command("hello pkg-https-works", "pkg-https-works")
    session.command("cat /etc/hello/hello.conf", "greeting=Edited")
    session.command("cat /etc/hello/hello.conf.pkgnew", "greeting=Hello")
    print("PKG TESTS PASSED")


def module_tests(session):
    session.command("modctl unload rtl8139; modctl unload pci-core; echo autodetect-cleared", "autodetect-cleared")
    output = session.command("ls /lib/modules", "rtl8139.jmod")
    for name in ["pci-core", "virtio-net", "ne2k-pci", "pcnet", "e1000e",
                 "igb", "r8169", "virtio-blk", "nvme", "piix-ide",
                 "lsi-scsi", "virtio-scsi", "uhci", "ehci", "xhci",
                 "usb-storage", "fat32", "exfat", "iso9660", "ext4-ro",
                 "bochs-vga", "qxl", "vmware-svga", "ps2-keyboard",
                 "usb-hid-keyboard", "virtio-rng", "serial16550", "ac97",
                 "i6300esb-watchdog"]:
        if name + ".jmod" not in output:
            raise AssertionError("module missing from /lib/modules: %r" % name)
    session.command("modctl info usb-storage", "depends-any: uhci ehci xhci")
    session.command("modctl info fat32", "type: filesystem")
    session.command("modctl info bochs-vga", "type: display")
    session.command("modctl info ps2-keyboard", "type: keyboard")
    session.command("modctl info usb-hid-keyboard",
                    "depends-any: uhci ehci xhci")
    session.command("modctl info virtio-rng", "type: custom")
    for absent in ["qxl", "vmware-svga", "virtio-rng", "serial16550",
                   "ac97", "i6300esb-watchdog"]:
        session.command("modctl load %s; echo %s-exit=$?" % (absent, absent),
                        absent + "-exit=1")
    session.command("modctl load fat32", "loaded fat32")
    session.command("mkdir /tmp/mntfs")
    session.command("mount -t fat32 /dev/null /tmp/mntfs; echo badfs-exit=$?",
                    "badfs-exit=1")
    session.command("modctl unload fat32", "unloaded fat32")
    session.command("modctl load bochs-vga", "loaded bochs-vga")
    session.command("dispdraw; echo dispdraw-exit=$?", "dispdraw-exit=0")
    session.command("modctl unload bochs-vga", "unloaded bochs-vga")
    session.command("modctl load ps2-keyboard", "loaded ps2-keyboard")
    session.command("echo ps2-module-alive", "ps2-module-alive")
    session.command("modctl unload ps2-keyboard", "unloaded ps2-keyboard")
    session.command("echo builtin-keyboard-back", "builtin-keyboard-back")
    session.command("modctl load r8169; echo r8169-exit=$?", "r8169-exit=1")
    session.command("cat /lib/modules/modules.index", "pci-core")
    session.command("modctl info rtl8139", "type: network")
    session.command("modctl load rtl8139", "loaded rtl8139")
    output = session.command("modctl list", "pci-core")
    if "rtl8139" not in output or "network" not in output:
        raise AssertionError("lsmod missing rtl8139: %r" % output)
    session.command("cat /proc/modules", "rtl8139")
    session.command("modctl unload pci-core; echo unload-dep-exit=$?",
                    "unload-dep-exit=1")
    session.command("modctl unload rtl8139", "unloaded rtl8139")
    session.command("modctl unload pci-core", "unloaded pci-core")
    session.command("modctl load rtl8139", "loaded rtl8139")
    output = session.command("modctl info rtl8139", "pid:")
    pid = re.search(r"pid: (\d+)", output).group(1)
    session.command("kill -9 " + pid)
    session.command("sleep 1")
    output = session.command("modctl list")
    if "rtl8139" in output.split("DEPENDS", 1)[1]:
        raise AssertionError("killed module still listed: %r" % output)
    session.command("echo alive-after-module-kill", "alive-after-module-kill")
    session.command("modctl unload pci-core", "unloaded pci-core")
    session.command("cp /lib/modules/rtl8139.jmod /tmp/bad.jmod")
    session.command("echo x >> /tmp/bad.jmod")
    session.command("modctl verify /tmp/bad.jmod; echo verify-exit=$?",
                    "verify-exit=1")
    session.command("modctl load /tmp/bad.jmod; echo load-bad-exit=$?",
                    "load-bad-exit=1")
    session.command(
        "modctl pack --name bogus --type bogus --caps net-raw "
        "-o /tmp/bogus.jmod /bin/true; echo pack-exit=$?", "pack-exit=1")
    session.command(
        "modctl pack --name needdep --type custom --depends nosuchmod "
        "--caps chardev -o /tmp/needdep.jmod /bin/true")
    session.command("modctl load /tmp/needdep.jmod; echo dep-exit=$?",
                    "dep-exit=1")
    print("MODULE TESTS PASSED")


def prepare_driver_images():
    images = {}
    for name in ["vblk", "nvme", "ide", "lsi", "vscsi", "usb"]:
        path = os.path.join(BUILD, "driver-" + name + ".img")
        with open(path, "wb") as handle:
            handle.write(("JAPOS-%s-PATTERN-0123456789\n" % name.upper()).encode().ljust(512, b"\0"))
            handle.truncate(16 * 1024 * 1024)
        images[name] = path
    return images


def driver_boot():
    images = prepare_driver_images()
    extra = [
        "-netdev", "user,id=net0",
        "-device", "e1000e,netdev=net0,mac=52:54:00:12:34:56",
        "-drive", "file=%s,format=raw,if=none,id=vblk" % images["vblk"],
        "-device", "virtio-blk-pci,drive=vblk",
        "-drive", "file=%s,format=raw,if=none,id=nvme" % images["nvme"],
        "-device", "nvme,drive=nvme,serial=japosnvme",
        "-drive", "file=%s,format=raw,if=ide,index=3" % images["ide"],
        "-device", "lsi53c895a,id=lsi0",
        "-drive", "file=%s,format=raw,if=none,id=lsi" % images["lsi"],
        "-device", "scsi-hd,drive=lsi,bus=lsi0.0",
        "-device", "virtio-scsi-pci,id=vscsi0",
        "-drive", "file=%s,format=raw,if=none,id=vscsi" % images["vscsi"],
        "-device", "scsi-hd,drive=vscsi,bus=vscsi0.0",
        "-device", "usb-ehci,id=ehci0",
        "-drive", "file=%s,format=raw,if=none,id=usb" % images["usb"],
        "-device", "usb-storage,drive=usb,bus=ehci0.0",
    ]
    session = Session("drivers", extra_args=extra, default_net=False)
    try:
        session.read_until("create an account) [", timeout=45)
        session.login("root", "root")
        session.command("modctl list | grep e1000e || modctl load e1000e", "e1000e")
        session.command("udhcp eth0", "10.0.2.15")
        session.command("ping -c 3 10.0.2.2",
                        "3 packets transmitted, 3 received")
        for module, device, pattern in [
                ("virtio-blk", "vblk0", "JAPOS-VBLK-PATTERN"),
                ("nvme", "nvme0", "JAPOS-NVME-PATTERN"),
                ("piix-ide", "ide0", "JAPOS-IDE-PATTERN"),
                ("lsi-scsi", "lsiscsi0", "JAPOS-LSI-PATTERN"),
                ("virtio-scsi", "vscsi0", "JAPOS-VSCSI-PATTERN")]:
            session.command("modctl list | grep %s || modctl load %s" % (module, module), module)
            session.command("head /dev/" + device, pattern)
            session.command("echo JAPOS-%s-WRITE-OK > /dev/%s" %
                            (device.upper(), device))
            session.command("head /dev/" + device,
                            "JAPOS-%s-WRITE-OK" % device.upper())
        session.command("modctl list | grep usb-storage || modctl load usb-storage", "usb-storage")
        session.command("head /dev/usb0", "JAPOS-USB-PATTERN")
        session.command("echo JAPOS-USB0-WRITE-OK > /dev/usb0")
        session.command("head /dev/usb0", "JAPOS-USB0-WRITE-OK")
        session.command("modctl unload ehci; echo ehci-unload-exit=$?",
                        "ehci-unload-exit=1")
        session.command("modctl unload usb-storage", "unloaded usb-storage")
        session.command("modctl list | grep usb-storage || modctl load usb-storage", "usb-storage")
        session.command("head /dev/usb0", "JAPOS-USB0-WRITE-OK")
        session.command("modctl unload nvme", "unloaded nvme")
        session.command("modctl load nvme", "loaded nvme")
        session.command("head /dev/nvme0", "JAPOS-NVME0-WRITE-OK")
        session.command("modctl unload e1000e", "unloaded e1000e")
        session.command("modctl load e1000e", "loaded e1000e")
        session.command("udhcp eth0", "10.0.2.15")
        session.command("ping -c 2 10.0.2.2",
                        "2 packets transmitted, 2 received")
        print("DRIVER MATRIX TESTS PASSED")
    finally:
        session.close()
    for name, path in images.items():
        with open(path, "rb") as handle:
            head = handle.read(64)
        if b"WRITE-OK" not in head:
            raise AssertionError("driver image %s missing guest write: %r" %
                                 (name, head))


def config_installer_tests(session):
    session.command("cat /proc/cmdline", "jap.mode=text")
    session.command("japconf list", "system.gui_boot")
    session.command("japconf get system.profile", "desktop")
    session.command("japconf set system.profile bogus; echo bad-profile-exit=$?", "bad-profile-exit=1")
    session.command("japconf get system.profile", "desktop")
    session.command("japconf set desktop.theme light")
    session.command("japconf apply", "theme")
    session.command("grep theme /etc/ui.conf", "light")
    session.command("japconf set desktop.theme dark && japconf apply")
    session.command("japconf validate", "valid")
    session.command("jap-install --list-disks", "disk path=/dev/sda")
    session.command("jap-install --device /dev/sda --format ext2 --profile developer --packages lua-5.3,zepto --dry-run", "dry run")
    print("CONFIG AND INSTALLER PLAN TESTS PASSED")

def live_boot_test():
    session = Session("live", boot="live")
    try:
        boot = session.read_until("live session", timeout=45)
        if "autodetect" not in boot and "driver" not in boot:
            print(boot[-2000:])
        time.sleep(4)
        session.screenshot()
        if not os.path.exists(SCREENSHOT_PPM) or os.path.getsize(SCREENSHOT_PPM) < 10000:
            raise AssertionError("live screenshot missing or too small")
        print("LIVE BOOT TEST PASSED")
    finally:
        session.close()


def first_boot(services):
    session = Session("first")
    try:
        boot = session.read_until("create an account) [", timeout=45)
        print(boot, end="")
        for needle in ["JapOS 1.5", "framebuffer:", "initrd:", "ahci:", "blkdev: sda",
                       "net: IPv4 stack ready", "e1000: Intel 100e", "random: ChaCha20 CSPRNG seeded from RDSEED/RDRAND",
                       "eth0: 10.0.2.15/24 gateway 10.0.2.2 dns 10.0.2.3",
                       "i8042: status=", "config=", "dual=yes",
                       "keyboard: PS/2 keyboard ready on IRQ1",
                       "mouse: PS/2 mouse ready on IRQ12",
                       "init: JapOS init started (pid 1)"]:
            if needle not in boot:
                raise AssertionError("boot log missing %r" % needle)
        session.send("root\n")
        session.read_until("password: ")
        session.send("wrong-password\n")
        session.read_until("login incorrect")
        session.read_until("create an account) [")
        session.login("root", "root")
        session.command("uname -a", "JapOS")
        session.command("cat /etc/passwd", "sha256$10000$")
        session.command("grep -c sha256 /etc/passwd", "2")
        session.command("passwd --hash test-password", "sha256$10000$")
        session.command("adduser testuser testpass", "User 'testuser' created")
        session.command("grep testuser /etc/passwd", "testuser:sha256$10000$")
        session.command("ls /home/testuser")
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
        session.command("ls -l /etc/ssl/certs", "ca-certificates.crt")
        session.command("wget -q -O /tmp/ca.pem http://10.0.2.2:%d/ca.pem" % services.http_port)
        session.command("cp /tmp/ca.pem /root/ca.pem")
        session.command("wget -O /tmp/secure.txt --ca-certificate=/tmp/ca.pem https://10.0.2.2:%d/secure.txt" %
                        services.https_port, "TLS handshake succeeded: TLSv1.3")
        session.command("cat /tmp/secure.txt", "https-works")
        session.command("wget -q -O /tmp/secure-chunked.txt --ca-certificate=/tmp/ca.pem https://10.0.2.2:%d/chunked.txt" %
                        services.https_port)
        session.command("cat /tmp/secure-chunked.txt", "chunked-http-works")
        session.command("wget -q -O /tmp/secure-redirect.txt --ca-certificate=/tmp/ca.pem https://10.0.2.2:%d/redirect-secure" %
                        services.https_port)
        session.command("cat /tmp/secure-redirect.txt", "https-works")
        session.command("wget -O /tmp/untrusted.txt https://10.0.2.2:%d/secure.txt" %
                        services.https_port, "certificate verification failed")
        session.command("wget -q -O /tmp/insecure.txt --no-check-certificate https://10.0.2.2:%d/secure.txt" %
                        services.https_port)
        session.command("cat /tmp/insecure.txt", "https-works")
        session.command("echo hello-tls | nc --tls --cafile /tmp/ca.pem -w 5 10.0.2.2 %d" %
                        services.tls_echo_port, "tls-client-works")
        session.command("wget -q -O /tmp/cert.pem http://10.0.2.2:%d/cert.pem" % services.http_port)
        session.command("wget -q -O /tmp/key.pem http://10.0.2.2:%d/key.pem" % services.http_port)
        output = session.command("nc --tls -l --cert /tmp/cert.pem --key /tmp/key.pem -w 10 8443 > /tmp/tls-server.txt < /dev/null &")
        tls_server_pid = background_pid(output)
        session.command("sleep 1")

        def tls_client_handshake(host, port, ca_file, attempts=5, delay=0.5):
            last_error = None
            for attempt in range(1, attempts + 1):
                raw = None
                try:
                    raw = socket.create_connection((host, port), timeout=5.0)
                    client_context = ssl.create_default_context(cafile=ca_file)
                    with client_context.wrap_socket(raw, server_hostname="localhost") as secure:
                        secure.sendall(b"tls-server-works\n")
                    raw = None
                    return
                except (OSError, ssl.SSLError) as error:
                    last_error = error
                    if raw is not None:
                        try:
                            raw.close()
                        except OSError:
                            pass
                    if attempt < attempts:
                        time.sleep(delay)
            qemu_status = session.process.poll()
            qemu_tail = session.buffer[-2000:]
            print("DEBUG tls handshake failed: host=%s port=%s guest_port=8443 attempts=%s qemu_status=%s" %
                  (host, port, attempts, qemu_status))
            print("DEBUG qemu tail:\n%s" % qemu_tail.decode(errors="replace"))
            raise last_error

        tls_client_handshake("127.0.0.1", TLS_FORWARD_PORT, services.ca_cert)
        session.command("wait; cat /tmp/tls-server.txt", "tls-server-works", timeout=30)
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
        toolchain_tests(session)
        ipc_tests(session)
        gpu_tests(session)
        wm_tests(session)
        gl_tests(session)
        pkg_tests(session, services)
        module_tests(session)
        config_installer_tests(session)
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
        session.read_until("create an account) [")
        session.login("user", "user")
        session.command("whoami", "user")
        session.command("id", "uid=1000")
        session.command("id", "44(video)")
        session.command("test -r /dev/mouse && echo mouse-readable", "mouse-readable")
        session.command("ls -l /bin/japos-ui", "japos-ui")
        session.command("/tmp/egid", "egid=44")
        session.command("modctl load rtl8139; echo load-exit=$?", "root required")
        session.send("exit\n")
        session.read_until("create an account) [")
        print("FIRST BOOT TESTS PASSED")
    finally:
        session.close()


def second_boot(services):
    session = Session("second")
    try:
        boot = session.read_until("create an account) [", timeout=45)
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
        session.command("wget -q -O /tmp/after-switch-https.txt --ca-certificate=/root/ca.pem https://10.0.2.2:%d/secure.txt" %
                        services.https_port)
        session.command("cat /tmp/after-switch-https.txt", "https-works")
        session.command("ls -l /etc/ssl/certs", "ca-certificates.crt")
        toolchain_hello(session, "/root", "installed")
        print("INSTALLED TOOLCHAIN TESTS PASSED")
        session.command("ls /bin/ui /usr/lib/libgui.a /usr/include/gui.h", "gui.h")
        session.command("ls /usr/apps", "image_viewer")
        session.command("ls /usr/share/applications", "files.desktop")
        session.command("ls /usr/share/icons", "start.png")
        session.command("ls /usr/share/wallpapers", "default")
        print("INSTALLED DESKTOP TESTS PASSED")
        session.command("echo after-switch-works > /root/after-switch.txt")
        session.command("cat /root/after-switch.txt", "after-switch-works")
        session.send("exit\n")
        session.read_until("create an account) [")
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
        "root/hello-installed.c": "hello, JapOS",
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
    prepare_pkg_material()
    services = HostServices()
    services.start()
    try:
        live_boot_test()
        first_boot(services)
        driver_boot()
        second_boot(services)
    finally:
        services.close()
    host_verification()
    print("ALL TESTS PASSED")


if __name__ == "__main__":
    main()
