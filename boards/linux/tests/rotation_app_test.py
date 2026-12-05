#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Views turn on the display, tried from outside: `rotation_app_test.py path/to/build`.

It runs `sg-display-headless` from the build directory against a stand-in hub (HTTPS on 127.0.0.1, with a
certificate made for the run by `openssl`) and plays the card service on the display's card socket. The state
directory is written as a device that is paired and whose company was confirmed, so the status comes at once.
What is checked is what the program says it drew, frame by frame, on standard output: `view <id>` when it drew that
view, `screen <name>` when it drew one of its other screens (`status-critical`, `menu`, `offline`, ...).

On Linux the display asks for a status only when the system calls its clock synchronised; on a machine where it is
not, the status never comes and this test says so instead of passing.
"""
import http.server
import json
import os
import queue
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time

DEVICE_ID = "6f1c1f2e-3d4b-4a5c-8d7e-9f0a1b2c3d4e"
failures = 0


def check(what, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


def status_body(level):
    if level == "critical":
        headline = {"level": "critical", "label": "unreachable", "count": 1, "revision": "00000000000000c1",
                    "items": [{"kind": "vps", "name": "web-1", "since": "2026-12-01T09:12:00.000Z"}]}
        reachable = 2
    else:
        headline = {"level": "calm", "label": "all_calm", "count": 3, "revision": "0000000000000001", "items": []}
        reachable = 3
    body = {"v": 1, "company": {"name": "Test Company"}, "headline": headline,
            "monitored": {"total": 3, "reachable": reachable, "notLive": 0}, "fresh": True, "showNames": True,
            "generatedAt": "2026-12-01T09:15:30.123Z", "nextPollSeconds": 5}
    return json.dumps(body, separators=(",", ":")).encode()


class Hub:
    """The hub service as the display sees it: a status, whatever the level is set to now."""

    def __init__(self, home):
        self.level = "calm"
        self.served = []  # (time, level) of every status answered
        hub = self
        ca_key, ca, key, cert = (os.path.join(home, n) for n in ("ca.key", "ca.pem", "hub.key", "hub.pem"))
        run = lambda *a: subprocess.run(["openssl"] + list(a), check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", ca_key, "-out", ca, "-days", "2", "-subj", "/CN=test ca")
        run("req", "-new", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", os.path.join(home, "hub.csr"), "-subj", "/CN=127.0.0.1")
        with open(os.path.join(home, "ext"), "w") as f:
            f.write("subjectAltName=IP:127.0.0.1\n")
        run("x509", "-req", "-in", os.path.join(home, "hub.csr"), "-CA", ca, "-CAkey", ca_key, "-CAcreateserial", "-out", cert,
            "-days", "2", "-extfile", os.path.join(home, "ext"))
        self.ca = ca

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                if self.path != "/api/ops/devices/status":
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                level = hub.level
                body = status_body(level)
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                hub.served.append((time.monotonic(), level))

            def log_message(self, *args):
                pass

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        self.server.socket = context.wrap_socket(self.server.socket, server_side=True)
        self.origin = "https://127.0.0.1:%d" % self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def close(self):
        self.server.shutdown()


class Display:
    """sg-display-headless, the card service it connects to, and what it says."""

    def __init__(self, build, hub, home, views=None):
        self.home = tempfile.mkdtemp(dir=home)
        state = os.path.join(self.home, "state")
        os.mkdir(state, 0o700)
        # A key of its own (a device that makes its key forgets any pairing), the pairing, and its confirmation.
        for name, value in (("seed", os.urandom(32)), ("device_id", DEVICE_ID.encode()), ("confirmed", DEVICE_ID.encode())):
            with open(os.open(os.path.join(state, name), os.O_WRONLY | os.O_CREAT, 0o600), "wb") as f:
                f.write(value)
        sock = os.path.join(self.home, "c.sock")
        self.listener = socket.socket(socket.AF_UNIX)
        self.listener.bind(sock)
        self.listener.listen(1)
        args = [os.path.join(build, "sg-display-headless"), "--state", state, "--hub", hub.origin, "--ca", hub.ca, "--cards", sock,
                "--size", "320x240", "--lang", "en"]
        if views is not None:
            args += ["--views", views]
        self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.events = queue.Queue()  # (time, "view <id>" or "screen <name>")
        self.err = []
        threading.Thread(target=self._out, daemon=True).start()
        threading.Thread(target=self._err, daemon=True).start()
        self.listener.settimeout(15)
        self.cards, _ = self.listener.accept()

    def _out(self):
        for raw in self.proc.stdout:
            line = raw.decode(errors="replace").strip()
            if line.startswith("view ") or line.startswith("screen "):
                self.events.put((time.monotonic(), line))

    def _err(self):
        for raw in self.proc.stderr:
            self.err.append(raw.decode(errors="replace"))

    def card(self, line):
        self.cards.sendall(line.encode() + b"\n")

    def say(self, line):
        self.proc.stdin.write(line.encode() + b"\n")
        self.proc.stdin.flush()

    def next_drawn(self, seconds):
        """The next thing drawn in place of the last within `seconds`: (time, "view <id>" or "screen <name>")."""
        try:
            return self.events.get(timeout=seconds)
        except queue.Empty:
            return None, None

    def next_view(self, seconds):
        """The next thing drawn within `seconds` as (time, view id); the id is None when it was not a view, and both
        are None when nothing was drawn."""
        at, what = self.next_drawn(seconds)
        if what is None:
            return None, None
        return at, what[5:] if what.startswith("view ") else None

    def until(self, wanted, seconds):
        """Waits for view `wanted`; returns its time and the views seen on the way (other screens as "screen ...").
        `wanted` may also be "screen <name>"."""
        end, seen = time.monotonic() + seconds, []
        while time.monotonic() < end:
            at, what = self.next_drawn(end - time.monotonic())
            if what is None:
                break
            item = what[5:] if what.startswith("view ") else what
            seen.append(item)
            if item == wanted:
                return at, seen
        return None, seen

    def close(self):
        try:
            self.say("quit")
        except OSError:
            pass
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        self.cards.close()
        self.listener.close()


QUOTA = '{"eyebrow":"Quota","line":"*62%* of the week used","shape":{"kind":"ring","fill":62},"ttl_s":3600}'
BUILD = '{"title":"Build","value":"passed","ttl_s":3600}'


def first_status(d):
    at, seen = d.until("status", 20)
    if at is None:
        print("FAIL the display never showed the status (on Linux the system must call its clock synchronised)")
        print("".join(d.err[-20:]))
    return at


def main():
    build = sys.argv[1]
    home = tempfile.mkdtemp(prefix="sg-rot-", dir="/tmp")
    hub = Hub(home)
    try:
        # No line that the device reads (this one names a time the device does not take): the status, then every
        # card in the order of its id, nine seconds each. The refusal is said once, and the line is not repeated.
        d = Display(build, hub, home, views="a:3")
        try:
            if first_status(d) is None:
                return 1
            d.card("set b 3600 " + BUILD)
            d.card("set a 3600 " + QUOTA)
            at_a, seen = d.until("a", 14)
            check("with no line, the first card after the status is the first in the order of the ids", at_a is not None and seen == ["a"])
            at_b, seen = d.until("b", 12)
            check("then the next one, nine seconds later", at_b is not None and seen == ["b"] and 8.0 <= at_b - at_a <= 10.5)
            _, seen = d.until("status", 12)
            check("then the status again", seen == ["status"])
            d.say("swipe left")
            _, view = d.next_view(3)
            check("a swipe from right to left is the next view", view == "a")
            d.say("swipe right")
            _, view = d.next_view(3)
            check("a swipe from left to right is the previous one", view == "status")
            d.say("swipe right")
            _, view = d.next_view(3)
            check("and before the status, wrapping, the last", view == "b")
            d.say("select")
            _, view = d.next_view(3)
            check("a key that chooses is the next view", view == "status")
            d.say("focus")
            _, view = d.next_view(3)
            check("the key that moves the focus (Tab, the arrows) is the previous view", view == "b")
            d.say("select")
            _, view = d.next_view(3)
            check("and Enter the next again", view == "status")
            # The menu stands in front of the views: no view is drawn while it is open, the turn does not go on
            # behind it, and when it closes the status comes first.
            d.say("hold")
            _, what = d.next_drawn(3)
            check("a hold draws the menu, not a view", what == "screen menu")
            _, what = d.next_drawn(11)
            check("nothing else is drawn while the menu is open, for longer than a turn", what is None)
            d.say("select")  # the focus starts on "close"
            _, what = d.next_drawn(3)
            check("when the menu closes the first view drawn is the status", what == "view status")
            _, what = d.next_drawn(7)
            check("and it stands for its whole time", what is None)
        finally:
            d.close()
        said = [line for line in d.err if "views" in line]
        check("a line the device does not read is said once", len(said) == 1)
        check("and what it said is not repeated", not any("a:3" in line for line in d.err))

        # A line: its views in its order, the status first since it does not name it. Each stands 20 seconds here,
        # and the test turns them by hand.
        d = Display(build, hub, home, views="b a:20")
        try:
            if first_status(d) is None:
                return 1
            d.card("set a 3600 " + QUOTA)
            d.card("set b 3600 " + BUILD)
            time.sleep(1.0)
            d.say("select")
            _, first = d.next_view(3)
            d.say("select")
            _, second = d.next_view(3)
            check("with `views = b a`, b comes before a", (first, second) == ("b", "a"))
            # Critical while a card stands: the status on the frame that read it, and no card while it lasts.
            hub.level = "critical"
            end = time.monotonic() + 10
            while not any(level == "critical" for _, level in hub.served) and time.monotonic() < end:
                time.sleep(0.05)
            critical = [t for t, level in hub.served if level == "critical"]
            at, what = d.next_drawn(3)
            check("critical: the critical status screen is drawn at once", bool(critical) and what == "screen status-critical" and at - critical[0] < 1.0)
            d.say("select")
            d.say("swipe left")
            d.say("focus")
            at, what = d.next_drawn(12)
            check("and nothing else is drawn while it is critical, no view and no card, not even by hand", what is None)
            hub.level = "calm"
            served = len(hub.served)
            end = time.monotonic() + 10
            while not any(level == "calm" for _, level in hub.served[served:]) and time.monotonic() < end:
                time.sleep(0.05)
            _, what = d.next_drawn(3)
            check("calm again: the status is drawn as a view", what == "view status")
            d.say("select")
            _, view = d.next_view(3)
            check("and the views turn again, from the status", view == "b")
        finally:
            d.close()

        # A card whose time runs out: off the screen at once, and out of the order.
        d = Display(build, hub, home, views="status a c:5")
        try:
            if first_status(d) is None:
                return 1
            d.card("set a 3600 " + QUOTA)
            d.card("set c 13 " + BUILD)
            set_at = time.monotonic()
            at_c, seen = d.until("c", 14)
            check("the card with little time left takes its turn", at_c is not None and seen == ["a", "c"])
            at, view = d.next_view(6)
            check("when its time is over the status takes its place", view == "status" and at is not None and at - set_at < 14.5)
            _, seen = d.until("nothing", 16)
            check("and it is not shown again", "c" not in seen and "a" in seen)
        finally:
            d.close()
    finally:
        hub.close()
        shutil.rmtree(home, ignore_errors=True)
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main() or (1 if failures else 0))
