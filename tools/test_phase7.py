#!/usr/bin/env python3
"""Phase 7 validation: productivity apps, backup/update, jap-games, GUI shots.

Reuses test_japos.Session (serial + monitor screendump). Host side serves
the local package repo over HTTP (guest reaches it at 10.0.2.2), a WAV and
a PDF, and runs minimal POP3/SMTP servers for the mail app.
Screenshots land in ~/workspace/your_files/japos-1.5-fase7/ (PHASE7_OUT).
"""
import http.server
import io
import math
import os
import re
import socket
import struct
import subprocess
import threading
import time
import wave

import test_japos as base

ROOT = base.ROOT
BUILD = base.BUILD
REPO = os.path.join(os.path.dirname(ROOT), "japos-repo")
OUT = os.environ.get(
    "PHASE7_OUT",
    os.path.expanduser("~/workspace/your_files/japos-1.5-fase7"))
DISK = os.path.join(BUILD, "phase7-disk.img")

FAILURES = []
RESULTS = []


def check(label, fn):
    try:
        fn()
        RESULTS.append("PASS " + label)
        print("PASS", label)
    except Exception as exc:  # keep going to collect every failure
        FAILURES.append("%s: %s" % (label, exc))
        RESULTS.append("FAIL %s: %s" % (label, exc))
        print("FAIL", label, exc)


def make_wav():
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wav:
        wav.setnchannels(2)
        wav.setsampwidth(2)
        wav.setframerate(44100)
        frames = b"".join(
            struct.pack("<hh", int(12000 * math.sin(2 * math.pi * 440 * i / 44100)),
                        int(12000 * math.sin(2 * math.pi * 660 * i / 44100)))
            for i in range(44100))
        wav.writeframes(frames)
    return buf.getvalue()


def make_pdf():
    content = (b"BT /F1 24 Tf 72 720 Td (JapOS Phase7 PDF) Tj ET\n"
               b"BT /F1 12 Tf 72 690 Td (Hello from pdfviewer dump test) Tj ET\n"
               b"72 640 200 40 re S\n")
    objects = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
        b"/Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>",
        b"<< /Length %d >>\nstream\n%sendstream" % (len(content), content),
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
    ]
    out = bytearray(b"%PDF-1.4\n")
    offsets = []
    for i, body in enumerate(objects, 1):
        offsets.append(len(out))
        out += b"%d 0 obj\n%s\nendobj\n" % (i, body)
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
    for off in offsets:
        out += b"%010d 00000 n \n" % off
    out += (b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n"
            % (len(objects) + 1, xref))
    return bytes(out)


WAV_BYTES = make_wav()
PDF_BYTES = make_pdf()


class HttpHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path == "/files/tone.wav":
            body, ctype = WAV_BYTES, "audio/wav"
        elif self.path == "/files/test.pdf":
            body, ctype = PDF_BYTES, "application/pdf"
        elif self.path.startswith("/repo/"):
            rel = self.path[len("/repo/"):]
            target = os.path.normpath(os.path.join(REPO, rel))
            if not target.startswith(REPO) or not os.path.isfile(target):
                self.send_response(404)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            with open(target, "rb") as handle:
                body = handle.read()
            ctype = "application/octet-stream"
        else:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


POP3_MESSAGES = [
    ("uidl-phase7-001",
     "From: alice@example.com\r\nSubject: Phase7 hello\r\n"
     "Date: Wed, 30 Dec 2026 10:00:00 -0300\r\n\r\n"
     "Body of the first phase7 message.\r\n"),
    ("uidl-phase7-002",
     "From: bob@example.com\r\nSubject: Backup reminder\r\n"
     "Date: Wed, 30 Dec 2026 11:00:00 -0300\r\n\r\n"
     "Second message body, remember the backup.\r\n"),
]
SMTP_RECEIVED = []


class LineServer(threading.Thread):
    def __init__(self, handler):
        super().__init__(daemon=True)
        self.handler = handler
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("0.0.0.0", 0))
        self.sock.listen(8)
        self.port = self.sock.getsockname()[1]

    def run(self):
        while True:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            threading.Thread(target=self.handler, args=(conn,),
                             daemon=True).start()


def pop3_handler(conn):
    f = conn.makefile("rwb", buffering=0)

    def send(line):
        f.write((line + "\r\n").encode())

    send("+OK JapOS phase7 POP3 ready")
    while True:
        raw = f.readline()
        if not raw:
            break
        cmd = raw.decode(errors="replace").strip()
        upper = cmd.upper()
        if upper.startswith("USER") or upper.startswith("PASS"):
            send("+OK")
        elif upper == "STAT":
            total = sum(len(m[1]) for m in POP3_MESSAGES)
            send("+OK %d %d" % (len(POP3_MESSAGES), total))
        elif upper == "UIDL":
            send("+OK")
            for i, (uidl, _) in enumerate(POP3_MESSAGES, 1):
                send("%d %s" % (i, uidl))
            send(".")
        elif upper.startswith("RETR"):
            n = int(cmd.split()[1])
            body = POP3_MESSAGES[n - 1][1]
            send("+OK %d octets" % len(body))
            for line in body.split("\r\n"):
                if line.startswith("."):
                    line = "." + line
                send(line)
            send(".")
        elif upper == "QUIT":
            send("+OK bye")
            break
        else:
            send("-ERR unknown")
    conn.close()


def smtp_handler(conn):
    f = conn.makefile("rwb", buffering=0)

    def send(line):
        f.write((line + "\r\n").encode())

    send("220 phase7.local ESMTP ready")
    data_mode = False
    current = []
    auth_stage = 0
    while True:
        raw = f.readline()
        if not raw:
            break
        line = raw.decode(errors="replace").rstrip("\r\n")
        if data_mode:
            if line == ".":
                SMTP_RECEIVED.append("\n".join(current))
                current = []
                data_mode = False
                send("250 OK queued")
            else:
                current.append(line[1:] if line.startswith("..") else line)
            continue
        upper = line.upper()
        if auth_stage == 1:
            auth_stage = 2
            send("334 UGFzc3dvcmQ6")
        elif auth_stage == 2:
            auth_stage = 0
            send("235 Authentication successful")
        elif upper.startswith("EHLO") or upper.startswith("HELO"):
            send("250 phase7.local")
        elif upper.startswith("AUTH LOGIN"):
            auth_stage = 1
            send("334 VXNlcm5hbWU6")
        elif upper.startswith("MAIL FROM") or upper.startswith("RCPT TO"):
            send("250 OK")
        elif upper == "DATA":
            data_mode = True
            send("354 End data with <CR><LF>.<CR><LF>")
        elif upper == "QUIT":
            send("221 bye")
            break
        else:
            send("250 OK")
    conn.close()


def screenshot(session, name):
    os.makedirs(OUT, exist_ok=True)
    ppm = os.path.join(BUILD, "phase7-%s.ppm" % name)
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.connect(base.MONITOR)
    sock.recv(4096)
    sock.sendall(("screendump " + ppm + "\n").encode())
    time.sleep(1.0)
    sock.close()
    png = os.path.join(OUT, name + ".png")
    from PIL import Image
    img = Image.open(ppm).convert("RGB")
    img.save(png)
    colors = len(img.getcolors(maxcolors=1000000) or [])
    print("SHOT %s %dx%d colors=%d bytes=%d" %
          (png, img.width, img.height, colors, os.path.getsize(png)))
    if img.width < 640 or colors < 8:
        raise AssertionError("screenshot %s looks blank (%dx%d colors=%d)"
                             % (name, img.width, img.height, colors))
    return png


def expect(session, cmd, needle, timeout=60):
    out = session.command(cmd, timeout=timeout)
    if needle not in out:
        raise AssertionError("%r missing %r in output:\n%s" % (cmd, needle, out))
    return out


def guest_write(session, path, lines):
    for i, line in enumerate(lines):
        redirect = ">" if i == 0 else ">>"
        session.command("echo '%s' %s %s" % (line.replace("'", "'\\''"),
                                             redirect, path))


def cli_tests(session, http_port, pop3_port, smtp_port):
    out = session.command("ls /usr/apps")
    for app in ["documents", "spreadsheet", "calendar", "contacts",
                "music", "pdfviewer", "mail", "backup"]:
        if app not in out.split():
            raise AssertionError("/usr/apps missing %s" % app)
    out = session.command("ls /bin")
    for util in ["jap-backup", "jap-update"]:
        if util not in out.split():
            raise AssertionError("/bin missing %s" % util)
    out = session.command("ls /usr/share/icons")
    print("ICONS:", out)
    session.command("mkdir -p /tmp/p7 ~/Documents ~/Music")

    for app in ["documents", "spreadsheet", "calendar", "contacts"]:
        check(app + " --selftest", lambda a=app: expect(
            session, "/usr/apps/%s --selftest /tmp/p7; echo exit=$?" % a
            if a in ("documents", "spreadsheet") else
            "/usr/apps/%s --selftest /tmp/p7/%s.selftest; echo exit=$?" % (a, a),
            "exit=0"))

    def documents_roundtrip():
        guest_write(session, "/tmp/p7/note.jdoc", [
            "JAPDOC 1", "Title: Phase7 Note", "",
            "# Heading", "A **bold** phase7 document body."])
        expect(session, "/usr/apps/documents --cat /tmp/p7/note.jdoc",
               "Phase7 Note")
        expect(session, "/usr/apps/documents --cat /tmp/p7/note.jdoc",
               "A bold phase7 document body.")
    check("documents create+reopen --cat", documents_roundtrip)

    def spreadsheet_roundtrip():
        guest_write(session, "/tmp/p7/budget.csv", [
            "item,value", "apples,10", "pears,20", "total,=SUM(B2:B3)",
            "avg,=AVG(B2:B3)"])
        expect(session, "/usr/apps/spreadsheet --eval /tmp/p7/budget.csv B4",
               "30")
        expect(session, "/usr/apps/spreadsheet --eval /tmp/p7/budget.csv B5",
               "15")
        expect(session, "cat /tmp/p7/budget.csv", "=SUM(B2:B3)")
    check("spreadsheet create+reopen --eval", spreadsheet_roundtrip)

    def calendar_persist():
        expect(session,
               "/usr/apps/calendar --add 2027-01-15 09:30 Phase7 dentist",
               "Phase7")
        # new process = app restart; data must come from ~/.calendar
        expect(session, "/usr/apps/calendar --list 2027-01", "Phase7 dentist")
        expect(session, "cat ~/.calendar", "Phase7 dentist")
    check("calendar add + persist across processes", calendar_persist)

    def contacts_persist():
        expect(session,
               "/usr/apps/contacts --add 'Phase Seven' phase7@example.com "
               "555-0107 'validator contact'", "Phase Seven")
        expect(session, "/usr/apps/contacts --list phase7@example.com",
               "Phase Seven")
        expect(session, "cat ~/.contacts", "phase7@example.com")
    check("contacts add + persist across processes", contacts_persist)

    def music_check():
        expect(session,
               "wget -q -O /tmp/p7/tone.wav http://10.0.2.2:%d/files/tone.wav"
               " && ls -l /tmp/p7/tone.wav" % http_port, "tone.wav")
        expect(session, "/usr/apps/music --check /tmp/p7/tone.wav; echo exit=$?",
               "OK")
        expect(session, "/usr/apps/music --check /tmp/p7/tone.wav", "44100 Hz")
        expect(session, "/usr/apps/music --list /tmp/p7/tone.wav", "1 track(s)")
    check("music --check/--list WAV from host", music_check)

    def pdf_dump():
        expect(session,
               "wget -q -O /tmp/p7/test.pdf http://10.0.2.2:%d/files/test.pdf"
               % http_port, "test.pdf")
        out = expect(session, "/usr/apps/pdfviewer --dump /tmp/p7/test.pdf",
                     "1 page(s)")
        if "JapOS Phase7 PDF" not in out:
            raise AssertionError("pdf text missing:\n" + out)
    check("pdfviewer --dump simple PDF", pdf_dump)

    def mail_flow():
        expect(session,
               "/usr/apps/mail --account phase7 --set "
               "email=antonio@phase7.local from_name=Antonio "
               "pop3_host=10.0.2.2 pop3_port=%d pop3_user=antonio "
               "pop3_password=secret smtp_host=10.0.2.2 smtp_port=%d "
               "smtp_user=antonio smtp_password=secret" % (pop3_port, smtp_port),
               "saved account phase7")
        expect(session, "/usr/apps/mail --account phase7 --accounts", "phase7")
        expect(session, "/usr/apps/mail --account phase7 --fetch",
               "fetched 2 new message(s), 2 on server")
        expect(session, "/usr/apps/mail --account phase7 --fetch",
               "fetched 0 new message(s)")
        out = expect(session, "/usr/apps/mail --account phase7 --list",
                     "2 message(s) in inbox")
        if "Phase7 hello" not in out or "Backup reminder" not in out:
            raise AssertionError("mail list subjects missing:\n" + out)
        # show whichever index holds the first subject
        idx = 1
        for line in out.splitlines():
            if "Phase7 hello" in line:
                idx = int(line.split("\t")[0])
        expect(session, "/usr/apps/mail --account phase7 --show %d" % idx,
               "Body of the first phase7 message.")
        expect(session,
               "/usr/apps/mail --account phase7 --send friend@example.com "
               "--subject 'Phase7 outbound' --body 'Sent from JapOS mail'",
               "mail: sent to friend@example.com")
        deadline = time.time() + 10
        while time.time() < deadline and not SMTP_RECEIVED:
            time.sleep(0.2)
        if not SMTP_RECEIVED or "Phase7 outbound" not in SMTP_RECEIVED[-1] \
                or "Sent from JapOS mail" not in SMTP_RECEIVED[-1]:
            raise AssertionError("SMTP server did not receive mail: %r"
                                 % SMTP_RECEIVED)
        print("SMTP received:\n", SMTP_RECEIVED[-1])
    check("mail POP3 fetch/list/show + SMTP send", mail_flow)


def backup_update_tests(session, http_port):
    def backup_flow():
        session.command("mkdir -p ~/Documents")
        guest_write(session, "~/Documents/keepme.txt",
                    ["phase7-backup-content-42"])
        out = expect(session,
                     "jap-backup create --output /tmp/p7/home.jbak --force",
                     "result=ok")
        print(out)
        errors = []
        out = session.command("jap-backup verify /tmp/p7/home.jbak; echo exit=$?")
        print(out)
        if "Backup OK" not in out:
            errors.append("verify: " + out.strip())
            session.command("grep entry= /tmp/p7/home.jbak; echo grep-done")
            # isolate: minimal home, no config
            session.command("mkdir -p /tmp/p7/home1/Documents")
            guest_write(session, "/tmp/p7/home1/Documents/keepme.txt",
                        ["phase7-backup-content-42"])
            session.command("export JAP_BACKUP_HOME=/tmp/p7/home1")
            session.command("jap-backup create --no-config "
                            "--output /tmp/p7/min.jbak --force")
            out = session.command("jap-backup verify /tmp/p7/min.jbak; echo exit=$?")
            print("MINIMAL BACKUP VERIFY:", out)
            session.command("grep entry= /tmp/p7/min.jbak; echo grep-done")
            session.command("export JAP_BACKUP_HOME=/root")
        out = session.command("jap-backup show /tmp/p7/home.jbak; echo exit=$?")
        print(out)
        if "keepme.txt" not in out:
            errors.append("show: " + out.strip())
        session.command("rm ~/Documents/keepme.txt")
        expect(session, "test ! -e ~/Documents/keepme.txt && echo deleted-ok",
               "deleted-ok")
        out = session.command(
            "jap-backup restore-file /tmp/p7/home.jbak "
            "Documents/keepme.txt --yes; echo exit=$?")
        print(out)
        out = session.command("cat ~/Documents/keepme.txt; echo cat-exit=$?")
        print(out)
        if "phase7-backup-content-42" not in out:
            errors.append("restore-file did not restore content: " + out.strip())
        if errors:
            raise AssertionError(" | ".join(errors))
    check("jap-backup create/verify/delete/restore-file", backup_flow)

    def update_real_check():
        expect(session, "jap-update --help", "simulate-failure")
        out = session.command("jap-update check; echo exit=$?", timeout=90)
        print(out)
        if "exit=0" not in out and "exit=10" not in out:
            raise AssertionError("jap-update check unexpected exit:\n" + out)
        expect(session, "jap-update status", "snapshot")
    check("jap-update check/status vs local mirror index", update_real_check)

    def update_rollback():
        # Test root per --help: JAPOS_ROOT + JAP_UPDATE_PKG fake pkg (C, cc).
        session.command("mkdir -p /tmp/updroot/etc /tmp/updroot/bin "
                        "/tmp/updroot/var/lib/pkg/installed "
                        "/tmp/updroot/usr/bin /tmp/updroot/usr/share/demo")
        guest_write(session, "/tmp/updroot/var/lib/pkg/index.txt",
                    ["demo|2.0.0|demo-2.0.0.tar|1|" + "a" * 64 +
                     "|-|Demo package"])
        guest_write(session, "/tmp/updroot/var/lib/pkg/installed/demo.db", [
            "name=demo", "version=1.0.0", "description=Demo", "depends=-",
            "file=/usr/bin/demoapp " + "b" * 64])
        guest_write(session, "/tmp/updroot/usr/bin/demoapp", ["demo-v1"])
        guest_write(session, "/tmp/updroot/etc/hostname", ["phase7host"])
        guest_write(session, "/tmp/fakepkg.c", [
            "#include <stdio.h>",
            "#include <stdlib.h>",
            "#include <string.h>",
            "static void put(const char *root, const char *rel, const char *body) {",
            "  char path[512]; snprintf(path, sizeof(path), \"%s%s\", root, rel);",
            "  FILE *f = fopen(path, \"w\"); if (f) { fputs(body, f); fclose(f); } }",
            "int main(int argc, char **argv) {",
            "  const char *root = getenv(\"JAPOS_ROOT\");",
            "  if (!root) return 1;",
            "  if (argc > 1 && strcmp(argv[1], \"update\") == 0) {",
            "    printf(\"fake pkg update ok\\n\"); return 0; }",
            "  if (argc > 1 && strcmp(argv[1], \"upgrade\") == 0) {",
            "    char db[1024];",
            "    snprintf(db, sizeof(db), \"name=demo\\nversion=2.0.0\\n\"",
            "      \"description=Demo\\ndepends=-\\n\"",
            "      \"file=/usr/bin/demoapp %064d\\n\"",
            "      \"file=/usr/share/demo/new.txt %064d\\n\", 0, 0);",
            "    put(root, \"/usr/bin/demoapp\", \"demo-v2\\n\");",
            "    put(root, \"/usr/share/demo/new.txt\", \"added-in-v2\\n\");",
            "    put(root, \"/var/lib/pkg/installed/demo.db\", db);",
            "    printf(\"fake pkg upgrade ok\\n\"); return 0; }",
            "  return 1; }",
        ])
        expect(session, "cc /tmp/fakepkg.c -o /tmp/updroot/bin/pkg && echo cc-ok",
               "cc-ok", timeout=90)
        session.command("export JAPOS_ROOT=/tmp/updroot")
        env = ""
        out = session.command(env + "jap-update check; echo exit=$?")
        print(out)
        if "upgrade name=demo from=1.0.0 to=2.0.0" not in out:
            raise AssertionError("check did not report upgrade:\n" + out)
        out = session.command(
            env + "jap-update apply --yes --simulate-failure; echo exit=$?",
            timeout=90)
        print(out)
        if "exit=2" not in out or "rolling back" not in out:
            raise AssertionError("simulate-failure did not roll back:\n" + out)
        expect(session, "cat /tmp/updroot/usr/bin/demoapp", "demo-v1")
        expect(session, "grep version= /tmp/updroot/var/lib/pkg/installed/demo.db",
               "version=1.0.0")
        expect(session,
               "test ! -e /tmp/updroot/usr/share/demo/new.txt && echo added-removed",
               "added-removed")
        expect(session, env + "jap-update history", "rolled-back")
        expect(session, env + "jap-update snapshots", "snapshots=1")
        session.command("export JAPOS_ROOT=/")
    check("jap-update JAPOS_ROOT simulate-failure rollback", update_rollback)


def games_tests(session, http_port):
    def install():
        expect(session,
               "export PKG_REPOSITORY=http://10.0.2.2:%d/repo/" % http_port,
               "PKG_REPOSITORY")
        expect(session, "pkg update", "20 packages available", timeout=90)
        expect(session, "pkg list", "jap-games 1.0.0")
        expect(session, "pkg install jap-games", "Installed jap-games 1.0.0",
               timeout=120)
        out = session.command("ls /usr/bin")
        for name in ["jap-games", "jap-platformer", "jap-racer",
                     "jap-defense", "jap-rpg"]:
            if name not in out.split():
                raise AssertionError("/usr/bin missing %s" % name)
    check("pkg install jap-games from local HTTP mirror", install)

    for game in ["jap-platformer", "jap-racer", "jap-defense", "jap-rpg"]:
        def run(g=game):
            out = session.command("%s --selftest --mute; echo exit=$?" % g,
                                  timeout=180)
            print(out)
            if "result=win" not in out or "exit=0" not in out:
                raise AssertionError("%s selftest not a win:\n%s" % (g, out))
        check(game + " --selftest until victory", run)
    check("jap-games launcher --selftest", lambda: expect(
        session, "jap-games --selftest; echo exit=$?", "result=ok"))


def gui_tests(session):
    out = session.command("/bin/ui < /dev/null > /tmp/ui.log 2>&1 &")
    ui_pid = base.background_pid(out)
    time.sleep(3)
    session.command("cat /tmp/ui.log")
    check("gui desktop screenshot", lambda: screenshot(session, "00-desktop"))

    apps = [
        ("documents", "/usr/apps/documents /tmp/p7/note.jdoc"),
        ("spreadsheet", "/usr/apps/spreadsheet /tmp/p7/budget.csv"),
        ("calendar", "/usr/apps/calendar"),
        ("contacts", "/usr/apps/contacts"),
        ("music", "/usr/apps/music /tmp/p7/tone.wav"),
        ("pdfviewer", "/usr/apps/pdfviewer /tmp/p7/test.pdf"),
        ("mail", "/usr/apps/mail --account phase7"),
        ("backup", "/usr/apps/backup"),
    ]
    for i, (name, cmd) in enumerate(apps, 1):
        def run(n=name, c=cmd, i=i):
            out = session.command(
                "%s > /tmp/p7/%s.log 2>&1 &" % (c, n))
            pid = base.background_pid(out)
            time.sleep(2.5)
            ps = session.command("ps")
            log = session.command("cat /tmp/p7/%s.log; echo log-end" % n)
            screenshot(session, "%02d-%s" % (i, n))
            alive = n in ps
            session.command("kill %d; sleep 1; echo killed" % pid)
            if not alive:
                raise AssertionError("%s died in GUI, log:\n%s" % (n, log))
        check("gui app " + name, run)

    games = ["jap-games", "jap-platformer", "jap-racer", "jap-defense",
             "jap-rpg"]
    for i, game in enumerate(games):
        def run(g=game, i=i):
            out = session.command(
                "%s --frames 100000 --mute > /tmp/p7/%s.log 2>&1 &" % (g, g))
            pid = base.background_pid(out)
            time.sleep(3)
            ps = session.command("ps")
            log = session.command("cat /tmp/p7/%s.log; echo log-end" % g)
            screenshot(session, "%02d-%s" % (10 + i, g))
            alive = g in ps
            session.command("kill %d; sleep 1; echo killed" % pid)
            if not alive:
                raise AssertionError("%s died in GUI, log:\n%s" % (g, log))
        check("gui game frame " + game, run)

    def frames_exit():
        out = session.command("jap-platformer --frames 30 --mute; echo exit=$?",
                              timeout=60)
        print(out)
        if "exit=0" not in out:
            raise AssertionError("--frames 30 did not exit 0:\n" + out)
    check("jap-platformer --frames 30 exits", frames_exit)
    session.command("kill %d; sleep 1; echo wm-stopped" % ui_pid)


def main():
    os.makedirs(OUT, exist_ok=True)
    os.makedirs(BUILD, exist_ok=True)
    subprocess.run(["dd", "if=/dev/zero", "of=" + DISK, "bs=1M", "count=64",
                    "status=none"], check=True)
    subprocess.run(["mke2fs", "-q", "-t", "ext2", "-b", "1024", "-F", DISK],
                   check=True)
    httpd = http.server.ThreadingHTTPServer(("0.0.0.0", 0), HttpHandler)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    pop3 = LineServer(pop3_handler)
    pop3.start()
    smtp = LineServer(smtp_handler)
    smtp.start()
    print("host http=%d pop3=%d smtp=%d repo=%s out=%s" %
          (httpd.server_address[1], pop3.port, smtp.port, REPO, OUT))
    session = base.Session("phase7", disk=DISK)
    try:
        boot = session.read_until("create an account) [", timeout=60)
        print(boot[-1500:])
        session.login("root", "root")
        session.command("uname -a")
        cli_tests(session, httpd.server_address[1], pop3.port, smtp.port)
        games_tests(session, httpd.server_address[1])
        backup_update_tests(session, httpd.server_address[1])
        gui_tests(session)
    finally:
        session.close()
        httpd.shutdown()
    print("\n==== PHASE7 SUMMARY ====")
    for line in RESULTS:
        print(line)
    if FAILURES:
        print("PHASE7 FAILURES: %d" % len(FAILURES))
        for failure in FAILURES:
            print(" -", failure)
        raise SystemExit(1)
    print("PHASE7 TESTS PASSED")


if __name__ == "__main__":
    main()
