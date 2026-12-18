#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Enter chooses the button the person sees focused, tried from outside: `focus_presented_app_test.py path/to/build`.

It runs `sg-display-headless` with a fresh state directory and a hub nobody answers. On the reset question the focus
is moved to "Erase" while the frame showing it does not reach the glass ("stall": a page flip that does not come, as
on DRM). Enter then chooses nothing; once that frame is on the glass ("present"), Enter erases (spec/device.md 8.1).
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
            # A program that already ended (erased) takes nothing more: the checks say so, not a broken pipe.
            try:
                proc.stdin.write(command.encode() + b"\n")
                proc.stdin.flush()
            except BrokenPipeError:
                pass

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
            say("hold")
            check("a hold opens the menu", until(lambda line: line == "screen menu") is not None)
            say("focus")
            say("select")
            check("the menu's Reset asks the reset question", until(lambda line: line == "screen reset-confirm") is not None)
            time.sleep(1.2)  # past the guard of the question's committing button
            # The focus moves to "Erase", but the glass still shows it on "Cancel".
            say("stall")
            say("focus")
            time.sleep(0.3)
            say("select")
            moved = until(lambda line: line != "screen reset-confirm", seconds=2)
            check("Enter on a focus that is not on the glass erases nothing: " + str(moved),
                  moved is None and proc.poll() is None)
            # The frame comes: Enter now chooses what is shown, "Erase".
            say("present")
            time.sleep(0.3)
            say("select")
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                pass
            check("Enter on the focus once it is on the glass erases", proc.poll() is not None)
        finally:
            try:
                say("quit")
                proc.wait(timeout=5)
            except Exception:  # noqa: BLE001 - the process is ended either way
                proc.kill()
    print("focus_presented_app_test: %s" % ("all passed" if failures == 0 else "%d failed" % failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
