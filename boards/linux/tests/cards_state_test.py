#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The card service when its state directory cannot be synced: `cards_state_test.py path/to/sg-cards path/to/libfail_dirsync.so`.

Linux only. The service runs with a library that makes every fsync of a directory fail. Each change the display asks
for (open and close the door, add and remove a sender) is then in effect for this run, but it is never reported as
saved: the journal says the new file is in place and not proven durable, and never that the change was made.
"""
import os
import pwd
import socket
import subprocess
import sys
import tempfile
import time

failures = 0


def check(what, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


class Display:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.settimeout(3.0)
        self.s.connect(path)
        self.kept = b""

    def say(self, line):
        self.s.sendall(line.encode() + b"\n")

    def line(self, start):
        end = time.time() + 3.0
        while time.time() < end:
            while b"\n" in self.kept:
                one, self.kept = self.kept.split(b"\n", 1)
                if one.decode().startswith(start):
                    return one.decode()
            try:
                got = self.s.recv(4096)
            except OSError:
                return None
            if not got:
                return None
            self.kept += got
        return None


def main():
    binary, shim = sys.argv[1], os.path.abspath(sys.argv[2])
    home = tempfile.mkdtemp(prefix="sg-cards-state-")
    run, state = os.path.join(home, "run"), os.path.join(home, "state")
    os.mkdir(run, 0o755)
    os.mkdir(state, 0o700)
    err = open(os.path.join(home, "err"), "w+")
    service = subprocess.Popen([binary, run, pwd.getpwuid(os.getuid()).pw_name, state], stderr=err,
                               env=dict(os.environ, LD_PRELOAD=shim))
    try:
        end = time.time() + 5
        while not os.path.exists(os.path.join(run, "display.sock")) and time.time() < end:
            time.sleep(0.1)
        display = Display(os.path.join(run, "display.sock"))
        display.line("state ")
        display.say("net on")
        told = display.line("state ") or ""
        check("a door opened while its setting is not proven saved is open for this run (%s)" % told, told.startswith("state on"))
        display.say("sender new")
        secret = display.line("secret ")
        check("a sender added while it is not proven saved is given its secret", secret is not None)
        sender = secret.split()[1] if secret else "none"
        display.line("state ")
        display.say("sender del " + sender)
        told = display.line("state ") or ""
        check("a sender removed while that is not proven saved is gone for this run (%s)" % told, sender not in told.split())
        display.say("net off")
        told = display.line("state ") or ""
        check("a door closed while that is not proven saved is closed (%s)" % told, told.startswith("state off"))
        time.sleep(0.3)
        err.seek(0)
        journal = err.read()
        check("the library that fails the syncs was loaded", "cannot be preloaded" not in journal)
        check("each of the four is said to be not proven saved", journal.count("for this run; not proven saved") == 4 and journal.count("could not be synced") == 4)
        # "are closed" once only: what the service says when it starts.
        check("none is said to have been made", "a sender was added" not in journal and "a sender was removed" not in journal
              and "cards from the network are open" not in journal and journal.count("cards from the network are closed") == 1)
        print(journal.strip())
    finally:
        service.terminate()
        service.wait()
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
