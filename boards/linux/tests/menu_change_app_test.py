#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""A menu whose items change under the person is new again, tried from outside: `menu_change_app_test.py path/to/build`.

It runs `sg-display-headless` from the build directory with a fresh state directory, a hub nobody answers, and a card
service played by this script on a Unix socket. The menu's first item turns the network for cards on or off. The menu
has stood for long, with the focus on that item, when the service says the network is now on: the same item now does
the opposite. A press right after the new words are on the glass does nothing; one after the guard of a committing
button does (spec/device.md 8.1). The second half: the card service comes while the menu stands, and its items move in
under the focus. What is checked is what the service is told.
"""
import os
import queue
import socket
import subprocess
import sys
import tempfile
import threading
import time

failures = 0
GUARD = 0.7


def check(what, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


class Service:
    """The card service: listens, takes the display's connection, and keeps what it is told."""

    def __init__(self, path, listen=True):
        self.path = path
        self.told = queue.Queue()
        self.conn = None
        self.srv = None
        if listen:
            self.listen()

    def listen(self):
        self.srv = socket.socket(socket.AF_UNIX)
        self.srv.bind(self.path)
        self.srv.listen(1)
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        self.conn, _ = self.srv.accept()
        kept = b""
        while True:
            try:
                got = self.conn.recv(4096)
            except OSError:
                return
            if not got:
                return
            kept += got
            while b"\n" in kept:
                one, kept = kept.split(b"\n", 1)
                self.told.put(one.decode())

    def connected(self, seconds=10):
        end = time.monotonic() + seconds
        while self.conn is None and time.monotonic() < end:
            time.sleep(0.02)
        return self.conn is not None

    def say(self, line):
        self.conn.sendall(line.encode() + b"\n")

    def heard(self, start, seconds):
        """The first line told that starts with `start`, within `seconds`; None if none came."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            try:
                line = self.told.get(timeout=max(0.0, end - time.monotonic()))
            except queue.Empty:
                return None
            if line.startswith(start):
                return line
        return None


def run(build, home, sock, part):
    state = os.path.join(home, "state-%d" % part)
    args = [os.path.join(build, "sg-display-headless"), "--state", state, "--hub", "https://127.0.0.1:9", "--lang", "en",
            "--cards", sock]
    proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    events = queue.Queue()

    def read():
        for raw in proc.stdout:
            events.put(raw.decode(errors="replace").strip())

    threading.Thread(target=read, daemon=True).start()

    def say(command):
        proc.stdin.write(command.encode() + b"\n")
        proc.stdin.flush()

    def until(want, seconds=10):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            try:
                line = events.get(timeout=max(0.0, end - time.monotonic()))
            except queue.Empty:
                return None
            if want(line):
                return line
        return None

    def drain():
        while not events.empty():
            events.get_nowait()

    return proc, say, until, drain


def main():
    build = sys.argv[1]
    with tempfile.TemporaryDirectory() as home:
        # One: the network's state changes under the focus.
        sock = os.path.join(home, "cards-1")
        service = Service(sock)
        proc, say, until, drain = run(build, home, sock, 1)
        try:
            check("the display connects to the card service", service.connected())
            service.say("state off")
            until(lambda line: line.startswith("screen ") and line != "screen starting")
            say("hold")
            check("a hold opens the menu", until(lambda line: line == "screen menu") is not None)
            # The focus starts on "Close", the last item; one step on is the first: the network, now off.
            say("focus")
            time.sleep(2 * GUARD)
            drain()
            service.say("state on")
            check("the item's new words are drawn", until(lambda line: line.startswith("frame ")) is not None)
            say("select")
            check("a press right after the item changed under the person does nothing",
                  service.heard("net ", 2 * GUARD) is None)
            time.sleep(GUARD)
            say("select")
            check("the same press after the guard turns the network off (the check can fail)",
                  service.heard("net ", 3) == "net off")
        finally:
            try:
                say("quit")
                proc.wait(timeout=5)
            except Exception:  # noqa: BLE001 - the process is ended either way
                proc.kill()

        # Two: the card service comes while the menu stands; its items come in under the focus.
        sock = os.path.join(home, "cards-2")
        service = Service(sock, listen=False)
        proc, say, until, drain = run(build, home, sock, 2)
        try:
            until(lambda line: line.startswith("screen ") and line != "screen starting")
            say("hold")
            check("a hold opens the menu without the card service", until(lambda line: line == "screen menu") is not None)
            # "Reset" and "Close", the focus on "Close"; one step on is "Reset", the first item.
            say("focus")
            time.sleep(GUARD)
            drain()
            service.listen()
            check("the display connects to the card service (it tries every 5 s)", service.connected(12))
            service.say("state off")
            check("the service's items are drawn", until(lambda line: line.startswith("frame ")) is not None)
            # The focus stays on the first item, which is now the network's.
            say("select")
            check("a press right after items came in under the focus does nothing",
                  service.heard("net ", 2 * GUARD) is None)
            time.sleep(GUARD)
            say("select")
            check("the same press after the guard turns the network on (the check can fail)",
                  service.heard("net ", 3) == "net on")
        finally:
            try:
                say("quit")
                proc.wait(timeout=5)
            except Exception:  # noqa: BLE001 - the process is ended either way
                proc.kill()
    print("menu_change_app_test: %s" % ("all passed" if failures == 0 else "%d failed" % failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
