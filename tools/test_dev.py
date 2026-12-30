#!/usr/bin/env python3
import functools
import http.server
import os
import shutil
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_japos import Session, prepare_disk, background_pid, guest_write, BUILD

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO = os.path.join(os.path.dirname(ROOT), "japos-repo")


def main():
    prepare_disk()
    handler = functools.partial(http.server.SimpleHTTPRequestHandler,
                                directory=REPO)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    port = server.server_address[1]
    threading.Thread(target=server.serve_forever, daemon=True).start()
    session = Session("dev")
    try:
        session.read_until("create an account) [", timeout=60)
        session.login("root", "root")
        base = "http://10.0.2.2:%d/" % port
        session.command("export PKG_REPOSITORY=" + base)
        session.command("pkg update", "19 packages available", timeout=60)
        for pkg in ["make", "zlib", "sqlite", "git", "ncurses", "libpng",
                    "freetype", "jap-sdk", "zepto"]:
            session.command("pkg install " + pkg, "Installed " + pkg,
                            timeout=180)
        session.command("make --version", "GNU Make 4.4.1")
        session.command("git --version", "git version 2.56.1")
        session.command("sqlite3 --version", "3.55.0")
        session.command("jap-lua --version", "jap-lua 1.5.0")
        session.command("mkdir -p /tmp/devtest && cd /tmp/devtest")
        for name in ["main.c", "helper.c", "helper.h", "Makefile"]:
            session.command("wget -q -O %s %ssource/devtest/%s" %
                            (name, base, name), timeout=60)
        session.command("ls", "Makefile")
        session.command("make", "devtest", timeout=180)
        session.command("./devtest", "devtest: ok", timeout=60)
        session.command("make clean && make && ./devtest", "devtest: ok",
                        timeout=180)
        session.command("zepto --list /tmp/devtest", "main.c")
        session.command("make clean")
        session.command("zepto --build /tmp/devtest", "build exit 0",
                        timeout=180)
        session.command("./devtest", "devtest: ok", timeout=60)
        session.command("echo 'int main(void) { return missing; }'"
                        " > /tmp/broken.c")
        out = session.command("zepto --build /tmp/broken.c; echo zepto-exit=$?",
                              "parsed error", timeout=120)
        assert "broken.c:1" in out, out
        session.command("sqlite3 /tmp/t.db \"create table t(x);"
                        " insert into t values(42); select x from t;\"",
                        "42")
        session.command("echo hello-japos | minigzip > /tmp/h.gz &&"
                        " minigzip -d < /tmp/h.gz", "hello-japos")
        guest_write(session, "/tmp/pngft.c", [
            "#include <stdio.h>",
            "#include <png.h>",
            "int main(void) {",
            "printf(\"png %s\\n\", png_get_libpng_ver(NULL));",
            "return 0; }",
        ])
        session.command("cc -I/usr/share/libpng/include"
                        " /tmp/pngft.c -o /tmp/pngft -lpng -lz",
                        timeout=180)
        session.command("/tmp/pngft", "png 1.6.59")
        session.command("ls /usr/lib/libfreetype.a /usr/share/freetype/"
                        "include/freetype2/ft2build.h", "ft2build.h")
        guest_write(session, "/tmp/nc.c", [
            "#include <curses.h>",
            "#include <stdio.h>",
            "int main(void) { initscr(); printw(\"ncurses-window\");",
            "refresh(); endwin(); puts(\"ncurses-ok\"); return 0; }",
        ])
        session.command("cc -I/usr/share/ncurses/include /tmp/nc.c"
                        " -o /tmp/nc -lncurses", timeout=180)
        session.command("export TERM=xterm; /tmp/nc", "ncurses-ok", timeout=60)
        session.command("export GIT_PAGER=cat EDITOR=edit"
                        " GIT_AUTHOR_NAME=Antonio"
                        " GIT_AUTHOR_EMAIL=antonio@example.com"
                        " GIT_COMMITTER_NAME=Antonio"
                        " GIT_COMMITTER_EMAIL=antonio@example.com")
        session.command("mkdir -p /tmp/repo && cd /tmp/repo &&"
                        " git init -b main .", "Initialized empty Git",
                        timeout=60)
        session.command("echo hello-git > README.txt && git add README.txt"
                        " && git commit -m first", "first", timeout=60)
        session.command("git log --oneline", "first")
        session.command("cd /tmp && git clone /tmp/repo /tmp/repo2",
                        timeout=120)
        session.command("cat /tmp/repo2/README.txt", "hello-git")
        session.command("cd /tmp && jap-new lua demo-app", "demo-app")
        session.command("ls demo-app", "main.lua")
        session.command("jap-new c demo-c", "demo-c")
        session.command("ls demo-c", "main.c")
        session.command("jap-lua -e \"print('lua-sdk-ok', jap ~= nil)\"",
                        "lua-sdk-ok")
        session.command("jap-lua /usr/share/jap-sdk/examples/lua/"
                        "packages_files.lua", timeout=60)
        output = session.command("/bin/ui < /dev/null > /tmp/ui.log 2>&1 &")
        ui_pid = background_pid(output)
        time.sleep(3)
        output = session.command(
            "jap-lua /usr/share/jap-sdk/examples/lua/counter.lua"
            " > /tmp/counter.log 2>&1 &")
        counter_pid = background_pid(output)
        time.sleep(3)
        session.command("ps", "jap-lua")
        session.screenshot()
        time.sleep(1)
        shot = os.path.join(BUILD, "screenshot.ppm")
        dest = os.path.expanduser(
            "~/workspace/your_files/japos-1.5-sdk-lua.ppm")
        if os.path.exists(shot):
            shutil.copyfile(shot, dest)
        session.command("kill %d %d; sleep 1; echo desktop-stopped" %
                        (counter_pid, ui_pid), "desktop-stopped")
        print("DEV PHASE TESTS PASSED")
    finally:
        session.close()
        server.shutdown()


if __name__ == "__main__":
    main()
