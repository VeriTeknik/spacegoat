#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The menu in front of the reset question ends it, tried from outside: `menu_reset_app_test.py path/to/build`.

It runs `sg-display-headless` from the build directory with a fresh state directory and a hub nobody answers, and
plays the keyboard on its standard input. The menu's "Reset" asks the reset question; a hold opens the menu in front
of it; closing the menu brings back the device's own screen, never the question with its "erase" under the spot
where "Close" was (spec/device.md 8.2). What is checked is what the program says it drew, on standard output.
"""
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time

failures = 0


def check(what, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


def main():
    build = sys.argv[1]
    with tempfile.TemporaryDirectory() as home:
        state = os.path.join(home, "state")
        # Port 9 on this machine: nothing answers, the device stays unpaired and shows its own screen.
        args = [os.path.join(build, "sg-display-headless"), "--state", state, "--hub", "https://127.0.0.1:9", "--lang", "en"]
        proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        events = queue.Queue()

        def read():
            for raw in proc.stdout:
                line = raw.decode(errors="replace").strip()
                if line.startswith("screen ") or line.startswith("view "):
                    events.put(line)

        threading.Thread(target=read, daemon=True).start()

        def say(command):
            proc.stdin.write(command.encode() + b"\n")
            proc.stdin.flush()

        def until(want, seconds=10):
            """The first drawn screen that `want` accepts, within `seconds`; None if none came."""
            end = time.monotonic() + seconds
            while time.monotonic() < end:
                try:
                    line = events.get(timeout=max(0.0, end - time.monotonic()))
                except queue.Empty:
                    return None
                if want(line):
                    return line
            return None

        try:
            first = until(lambda line: line != "screen starting")
            check("the device draws its own screen: " + str(first), first is not None and first != "screen menu")
            own = first
            # The menu: its items are "Reset" and "Close", the focus on "Close". Focus moves on to "Reset".
            say("hold")
            check("a hold opens the menu", until(lambda line: line == "screen menu") is not None)
            say("focus")
            say("select")
            check("the menu's Reset asks the reset question", until(lambda line: line == "screen reset-confirm") is not None)
            # The menu in front of the question, and closed again ("select" on "Close", where the focus starts).
            say("hold")
            check("a hold on the reset question opens the menu", until(lambda line: line == "screen menu") is not None)
            say("select")
            back = until(lambda line: line != "screen menu")
            check("closing the menu brings back the device's own screen, not the reset question: " + str(back),
                  back is not None and back != "screen reset-confirm" and back == own)
            # Nothing brings the question back by itself.
            again = until(lambda line: line == "screen reset-confirm", seconds=2)
            check("the reset question does not come back by itself", again is None)
        finally:
            try:
                say("quit")
                proc.wait(timeout=5)
            except Exception:  # noqa: BLE001 - the process is ended either way
                proc.kill()
    print("menu_reset_app_test: %s" % ("all passed" if failures == 0 else "%d failed" % failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
