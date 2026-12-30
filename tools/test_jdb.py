#!/usr/bin/env python3
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_japos import Session, prepare_disk


def main():
    prepare_disk()
    session = Session("jdb")
    try:
        session.read_until("create an account) [", timeout=60)
        session.login("user", "user")
        session.command("jdb --help", "run, break")
        session.command("echo '#include <stdio.h>' > /tmp/target.c")
        session.command("echo 'int marker_value;' >> /tmp/target.c")
        session.command(
            "echo 'int compute(int x) { marker_value = x * 3; "
            "return marker_value + 1; }' >> /tmp/target.c")
        session.command(
            "echo 'int main(void) { int r = compute(14); "
            "if (r == 43) puts(\"jdb-target-ok\"); "
            "return r == 43 ? 0 : 1; }' >> /tmp/target.c")
        session.command("cat /tmp/target.c", "compute")
        session.command("cc /tmp/target.c -o /tmp/target && echo cc-ok",
                        "cc-ok", timeout=120)
        session.command("/tmp/target; echo target-exit=$?",
                        "jdb-target-ok", timeout=30)
        for line in ["break compute", "run", "continue", "regs",
                     "mem compute 16", "step", "regs", "continue", "quit"]:
            redirect = ">" if line == "break compute" else ">>"
            session.command("echo '%s' %s /tmp/jdb.txt" % (line, redirect))
        output = session.command("jdb -x /tmp/jdb.txt /tmp/target",
                                 "Program exited with code 0", timeout=60)
        for needle in ["Breakpoint 1 at compute",
                       "Stopped by signal 5 at",
                       "Breakpoint 1 hit at compute",
                       "rip 0x",
                       "compute (0x",
                       "jdb-target-ok"]:
            if needle not in output:
                raise AssertionError("jdb output missing %r:\n%s" % (needle, output))
        session.command("echo 'attach 1' > /tmp/attach.txt")
        session.command("echo 'quit' >> /tmp/attach.txt")
        session.command("jdb -x /tmp/attach.txt", "attach failed")
        print("JDB QEMU TESTS PASSED")
    finally:
        session.close()


if __name__ == "__main__":
    main()
