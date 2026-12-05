#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Views turn on the display, tried from outside: `rotation_app_test.py path/to/build`.

It runs `sg-display-headless` from the build directory against a stand-in hub (HTTPS on 127.0.0.1, with a
certificate made for the run by `openssl`) and plays the card service on the display's card socket. The state
directory is written as a device that is paired and whose company was confirmed, so the status comes at once.
What is checked is what the program says it drew, frame by frame, on standard output: `view <id>` when it drew that
view, `screen <name>` when it drew one of its other screens (`status-critical`, `menu`, `offline`, ...).

The stand-in hub also answers the views path (spec/device.md, section 7.7) as each case asks: with a body from
spec/vectors/hub-views.json, an error, one too long, or nothing at all. Those cases run side by side, each with its
own stand-in and display, and read the status at a pace of 7 seconds: a views request starts only when the next
status read is 6 seconds away or more, so at the 5 seconds the first cases use the display never asks for views.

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
VIEWS_PATH = "/api/ops/devices/views/"
VECTORS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "spec", "vectors", "hub-views.json")
failures = 0


def check(what, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


def status_body(level, pace=5):
    if level == "critical":
        headline = {"level": "critical", "label": "unreachable", "count": 1, "revision": "00000000000000c1",
                    "items": [{"kind": "vps", "name": "web-1", "since": "2026-12-01T09:12:00.000Z"}]}
        reachable = 2
    elif level == "decision_pending":
        headline = {"level": "decision_pending", "label": "decisions_pending", "count": 1, "revision": "00000000000000d1", "items": []}
        reachable = 3
    else:
        headline = {"level": "calm", "label": "all_calm", "count": 3, "revision": "0000000000000001", "items": []}
        reachable = 3
    body = {"v": 1, "company": {"name": "Test Company"}, "headline": headline,
            "monitored": {"total": 3, "reachable": reachable, "notLive": 0}, "fresh": True, "showNames": True,
            "generatedAt": "2026-12-01T09:15:30.123Z", "nextPollSeconds": pace}
    return json.dumps(body, separators=(",", ":")).encode()


class Hub:
    """The hub service as the display sees it: a status, whatever the level is set to now, at `pace`; and, when
    `views` is set, answers on the views path: views(n) for the n-th views request (from 0) returns ("body", bytes),
    ("code", status), ("hang",) (the request is read and nothing is sent until the display closes the connection), or
    ("gate", event, bytes) (sent when the event is set)."""

    def __init__(self, home, pace=5, views=None):
        self.level = "calm"
        self.pace = pace
        self.views = views
        self.served = []  # (time, level) of every status answered
        self.status_asked = []  # (time, headers) of every status request, when it came in
        self.views_asked = []  # {"at", "path", "headers", "answered", "closed"} of every views request
        self.views_seen = threading.Event()  # set when a views request comes in
        hub = self
        ca_key, ca, key, cert = (os.path.join(home, n) for n in ("ca.key", "ca.pem", "hub.key", "hub.pem"))
        run = lambda *a: subprocess.run(["openssl"] + list(a), check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        # One certificate for every stand-in of the run.
        if not os.path.exists(cert):
            run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", ca_key, "-out", ca, "-days", "2", "-subj", "/CN=test ca")
            run("req", "-new", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", os.path.join(home, "hub.csr"), "-subj", "/CN=127.0.0.1")
            with open(os.path.join(home, "ext"), "w") as f:
                f.write("subjectAltName=IP:127.0.0.1\n")
            run("x509", "-req", "-in", os.path.join(home, "hub.csr"), "-CA", ca, "-CAkey", ca_key, "-CAcreateserial", "-out", cert,
                "-days", "2", "-extfile", os.path.join(home, "ext"))
        self.ca = ca

        class Handler(http.server.BaseHTTPRequestHandler):
            def answer(self, code, body=b""):
                self.send_response(code)
                if body:
                    self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_views(self):
                record = {"at": time.monotonic(), "path": self.path, "headers": dict(self.headers.items()), "answered": None, "closed": None}
                n = len(hub.views_asked)
                hub.views_asked.append(record)
                hub.views_seen.set()
                if hub.views is None or not self.path.startswith(VIEWS_PATH):
                    self.answer(404)
                    record["answered"] = time.monotonic()
                    return
                what = hub.views(n)
                if what[0] == "hang":
                    # Nothing is sent: the display has to give up by itself and close the connection.
                    self.close_connection = True
                    self.connection.settimeout(40)
                    try:
                        while self.connection.recv(1):
                            pass
                    except (OSError, ssl.SSLError):
                        pass
                    record["closed"] = time.monotonic()
                    return
                if what[0] == "gate":
                    what[1].wait(30)
                    what = ("body", what[2])
                if what[0] == "body":
                    self.answer(200, what[1])
                else:
                    self.answer(what[1])
                record["answered"] = time.monotonic()

            def do_GET(self):
                if self.path.startswith("/api/ops/devices/views"):
                    self.do_views()
                    return
                if self.path == "/api/ops/devices/status":
                    hub.status_asked.append((time.monotonic(), dict(self.headers.items())))
                if self.path != "/api/ops/devices/status":
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                level = hub.level
                body = status_body(level, hub.pace)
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

    def __init__(self, build, hub, home, views=None, lang="en"):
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
                "--size", "320x240", "--lang", lang]
        if views is not None:
            args += ["--views", views]
        self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.events = queue.Queue()  # (time, "view <id>" or "screen <name>")
        self.drawn = []  # the same, kept
        self.err = []
        self.err_at = []  # the same, with when each line came
        threading.Thread(target=self._out, daemon=True).start()
        threading.Thread(target=self._err, daemon=True).start()
        self.listener.settimeout(15)
        self.cards, _ = self.listener.accept()

    def _out(self):
        for raw in self.proc.stdout:
            line = raw.decode(errors="replace").strip()
            if line.startswith("view ") or line.startswith("screen "):
                at = time.monotonic()
                self.events.put((at, line))
                self.drawn.append((at, line))

    def _err(self):
        for raw in self.proc.stderr:
            text = raw.decode(errors="replace")
            self.err.append(text)
            self.err_at.append((time.monotonic(), text))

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


# ---- hub views (spec/device.md, section 7.7) ----


def vector_bodies():
    """The bodies the cases serve, from the vector file: three views, one view of each of two other ids, one of exactly
    4096 bytes, one of 4097, and one that is not JSON. The three views keep a pace of 30 seconds (the least a device
    keeps), so that they are held for 2 * 30 + 30 = 90 seconds after the last answer taken; the single views carry
    revisions of their own, so that a device cannot keep them for a revision it already holds."""
    with open(VECTORS) as f:
        vectors = json.load(f)
    valid = {c["name"]: c for c in vectors["valid"]}
    refused = {c["name"]: c for c in vectors["refused"]}
    three = valid["three views, one of each tone: bodies of 1, stream, horizon"]
    exact = valid["a body of exactly 4096 bytes, padded with a skipped field"]["body"]
    return {
        "three": three["body"].replace('"nextPollSeconds":60', '"nextPollSeconds":30').encode(),
        "three_ids": [v["id"] for v in three["views"]],
        "servers": valid["one view: ring, emphasis, more and figures"]["body"].replace("3f9a0c51d2e47b86", "00000000000000a1").encode(),
        "services": valid["constellation with 2 nodes, each with a tone"]["body"].replace("3f9a0c51d2e47b86", "00000000000000b2").encode(),
        "exact": exact.encode(),
        "long": exact.replace('"pad":"', '"pad":"x', 1).encode(),
        "bad": refused["not JSON"]["body"].encode(),
    }


class Case:
    """The checks of one case, said when every case is over: the cases run side by side."""

    def __init__(self, name):
        self.name = name
        self.results = []

    def check(self, what, ok):
        self.results.append((what, bool(ok)))


def wait_for(test, seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if test():
            return True
        time.sleep(0.05)
    return test()


def views_drawn(d, since=0.0, until=float("inf")):
    return [(at, line[5:]) for at, line in list(d.drawn) if line.startswith("view ") and since <= at <= until]


def screens_drawn(d):
    """Every other screen drawn since the status was first shown."""
    return [line for at, line in list(d.drawn) if line.startswith("screen ") and at >= d.shown_at]


def status_gaps(hub, since=0.0, until=None):
    """The time between two status requests from `since` on; with `until`, also from the last one to then, so that a
    read held up at the end is not missed."""
    times = [at for at, _ in list(hub.status_asked) if at >= since] + ([until] if until else [])
    return [b - a for a, b in zip(times, times[1:])]


def started(case, d):
    at, _ = d.until("status", 20)
    d.shown_at = at or 0.0
    case.check("the status is shown", at is not None)
    if at is None:
        case.check("".join(d.err[-20:]), False)
    return at is not None


def case_turn(case, build, home, b):
    """(a) Three hub views come after the status in the order sent, before the local views; under decision_pending the
    status comes between every two views. (f) The views path then fails: the views stay until 90 seconds after the
    last answer taken, and leave then."""
    good = []

    def views(n):
        if not failing.is_set():
            good.append(n)
            return ("body", b["three"])
        return ("code", 503)

    failing = threading.Event()
    hub = Hub(home, pace=7, views=views)
    d = Display(build, hub, home, views="status q:5")
    try:
        if not started(case, d):
            return
        d.card("set q 3600 " + QUOTA)
        case.check("the display asks the stand-in for its views", wait_for(lambda: any(r["answered"] for r in hub.views_asked), 15))
        d.until("status", 40)
        _, seen = d.until("status", 40)
        case.check("calm: the status, the hub views in the order sent, the local view, then the status again (%s)" % seen,
                   seen == b["three_ids"] + ["q", "status"])
        # The level becomes decision_pending, and every views request fails from now on.
        hub.level = "decision_pending"
        failing.set()
        mark = time.monotonic()
        time.sleep(1.0)  # a request that was out when the views began to fail has come back
        last_ok = max(hub.views_asked[n]["answered"] or 0 for n in good)
        wait_for(lambda: False, last_ok + 102 - time.monotonic())
        pending_at = min((at for at, level in hub.served if level == "decision_pending"), default=None)
        case.check("the stand-in served decision_pending", pending_at is not None)
        if pending_at is None:
            return
        held = [v for at, v in views_drawn(d, pending_at + 0.5, last_ok + 89)]
        others = [v for v in held if v != "status"]
        cycle = b["three_ids"] + ["q"]
        alternate = all(not (x != "status" and y != "status") for x, y in zip(held, held[1:]))
        in_order = all(cycle[(cycle.index(x) + 1) % len(cycle)] == y for x, y in zip(others, others[1:]) if x in cycle) and set(others) <= set(cycle)
        case.check("decision_pending: the status between every two views (%s)" % held, alternate and len(others) >= 4)
        case.check("and the others in their turn: the hub views in the order sent, then the local view", in_order)
        case.check("the views request failed while the views were held",
                   any(r["at"] > mark and r["answered"] and r["answered"] < last_ok + 89 for r in hub.views_asked))
        hubs = [at - last_ok for at, v in views_drawn(d, mark) if v.startswith("hub-")]
        case.check("the hub views stay until near the hold time, 90 s after the last answer taken (last shown at %.1f s)" % (max(hubs) if hubs else -1),
                   bool(hubs) and 75.0 <= max(hubs) <= 91.5)
        after = [v for at, v in views_drawn(d, last_ok + 91.5)]
        case.check("and are gone after it, the local view still turning (%s)" % after, "q" in after and not any(v.startswith("hub-") for v in after))
        case.check("no other screen was drawn (%s)" % screens_drawn(d), not screens_drawn(d))
    finally:
        d.close()
        hub.close()


def case_hang(case, build, home, b):
    """(c) The views path never answers: each request is given up within 5 seconds, the status keeps its pace and stays
    fresh. (h) The request names the display's language, and is signed as the status request is."""
    hub = Hub(home, pace=7, views=lambda n: ("hang",))
    d = Display(build, hub, home)
    try:
        if not started(case, d):
            return
        t0 = time.monotonic()
        two = wait_for(lambda: sum(1 for r in hub.views_asked if r["closed"]) >= 2, 120)
        wait_for(lambda: False, t0 + 90 - time.monotonic())
        asked = list(hub.views_asked)
        case.check("two views requests went out and were left unanswered (%d)" % len(asked), two)
        held = [round(r["closed"] - r["at"], 2) if r["closed"] else None for r in asked]
        case.check("each was given up by the display within 5 s of reaching the stand-in (%s)" % held,
                   asked and all(h is not None and h <= 5.5 for h in held))
        gaps = status_gaps(hub, 0.0, time.monotonic())
        case.check("the status kept its pace of 7 s, held up by 5 s at most (%s)" % [round(g, 1) for g in gaps],
                   len(gaps) >= 12 and all(6.4 <= g <= 13.0 for g in gaps[:-1]) and gaps[-1] <= 13.0)
        case.check("the status stayed fresh: no other screen (%s)" % screens_drawn(d), not screens_drawn(d))
        case.check("the request names the language: %s" % [r["path"] for r in asked], asked and all(r["path"] == VIEWS_PATH + "en" for r in asked))
        status_headers = hub.status_asked[-1][1]
        ok = bool(asked)
        for r in asked:
            h = r["headers"]
            ok = ok and h.get("X-VT-Principal") == status_headers.get("X-VT-Principal") and h.get("X-VT-Key-Id") == status_headers.get("X-VT-Key-Id")
            ok = ok and len(h.get("X-VT-Signature", "")) == len(status_headers.get("X-VT-Signature", "")) == 86 and h.get("X-VT-Timestamp", "").isdigit()
            ok = ok and "Content-Length" not in h and "Transfer-Encoding" not in h and "Content-Type" not in h
        case.check("signed as the status request is, with no body", ok)
    finally:
        d.close()
        hub.close()


def case_404(case, build, home, b):
    """(b) The views path answers 404: the display shows what it always showed, and reads the status at its pace."""
    hub = Hub(home, pace=7, views=lambda n: ("code", 404))
    d = Display(build, hub, home, lang="tr")
    try:
        if not started(case, d):
            return
        t0 = time.monotonic()
        wait_for(lambda: False, 22)
        case.check("the display asked for its views in its language (%s)" % [r["path"] for r in hub.views_asked],
                   hub.views_asked and all(r["path"] == VIEWS_PATH + "tr" for r in hub.views_asked))
        drawn = [line for at, line in d.drawn if at >= d.shown_at]
        case.check("only the status was drawn (%s)" % drawn, drawn == ["view status"])
        gaps = status_gaps(hub, t0)
        case.check("the status kept its pace (%s)" % [round(g, 1) for g in gaps], len(gaps) >= 2 and all(6.4 <= g <= 8.0 for g in gaps))
    finally:
        d.close()
        hub.close()


def case_401(case, build, home, b):
    """(d) Views held, then the views path answers 401: they leave, and the display is not refused."""
    hub = Hub(home, pace=7, views=lambda n: ("body", b["three"]) if n == 0 else ("code", 401))
    d = Display(build, hub, home, views="status:5")
    try:
        if not started(case, d):
            return
        at, _ = d.until(b["three_ids"][0], 20)
        case.check("the hub views are shown", at is not None)
        case.check("a second views request was answered 401", wait_for(lambda: len(hub.views_asked) >= 2 and hub.views_asked[1]["answered"], 45))
        refused_at = hub.views_asked[1]["answered"] if len(hub.views_asked) >= 2 else time.monotonic()
        wait_for(lambda: False, 16)
        after = [v for at, v in views_drawn(d, refused_at + 1.5)]
        last = views_drawn(d)[-1]
        case.check("the hub views are gone (%s; last %s)" % (after, last), at is not None and not after and last[1] == "status" and last[0] <= refused_at + 1.5)
        case.check("the display is not refused, nor any other screen (%s)" % screens_drawn(d), not screens_drawn(d))
        gaps = status_gaps(hub, refused_at)
        case.check("the status is still read at its pace (%s)" % [round(g, 1) for g in gaps], len(gaps) >= 1 and all(6.4 <= g <= 8.0 for g in gaps))
    finally:
        d.close()
        hub.close()


def case_body(case, build, home, body, shown):
    """(e) A body of exactly 4096 bytes is taken; one of 4097, and one that is not JSON, show nothing new."""
    hub = Hub(home, pace=7, views=lambda n: ("body", body))
    d = Display(build, hub, home, views="status:5")
    try:
        if not started(case, d):
            return
        t0 = time.monotonic()
        case.check("the stand-in answered a views request", wait_for(lambda: any(r["answered"] for r in hub.views_asked), 15))
        wait_for(lambda: False, t0 + 16 - time.monotonic())
        drawn = [line for at, line in d.drawn if at >= d.shown_at]
        case.check("%s (%s)" % ("its view is shown" if shown else "nothing new is shown", drawn), ("view hub-servers" in drawn) == shown)
        case.check("no other screen", not screens_drawn(d))
        gaps = status_gaps(hub, t0)
        case.check("the status kept its pace (%s)" % [round(g, 1) for g in gaps], len(gaps) >= 1 and all(6.4 <= g <= 8.0 for g in gaps))
    finally:
        d.close()
        hub.close()


def case_menu(case, build, home, b):
    """(g) The board's menu opens while a views request is out: its answer is not taken. The next one is."""
    gate = threading.Event()

    def views(n):
        if n == 0:
            return ("body", b["three"])
        if n == 1:
            return ("gate", gate, b["services"])
        return ("body", b["servers"])

    hub = Hub(home, pace=7, views=views)
    d = Display(build, hub, home, views="status:5")
    try:
        if not started(case, d):
            return
        at, _ = d.until(b["three_ids"][0], 20)
        case.check("the hub views are shown", at is not None)
        out = wait_for(lambda: len(hub.views_asked) >= 2, 45)
        case.check("a second views request is out", out)
        if not out:
            return
        d.say("hold")
        at, _ = d.until("screen menu", 3)
        case.check("the menu opens while it is out", at is not None and hub.views_asked[1]["answered"] is None)
        gate.set()
        case.check("its answer came back while the menu was open", wait_for(lambda: hub.views_asked[1]["answered"], 5))
        time.sleep(0.5)
        d.say("select")  # the focus starts on "close"
        closed_at = time.monotonic()
        _, what = d.next_drawn(3)
        case.check("the menu closes to the status", what == "view status")
        wait_for(lambda: False, 25)
        after = [v for at, v in views_drawn(d, closed_at)]
        case.check("the late answer's view is never shown (%s)" % after, "hub-services" not in [v for _, v in views_drawn(d)])
        case.check("and the next answer is taken", "hub-servers" in after)
        case.check("no screen but the menu", screens_drawn(d) == ["screen menu"])
    finally:
        d.close()
        hub.close()


def hub_views_cases(build, home):
    """Every hub views case, side by side; what each found is said when all are over."""
    b = vector_bodies()
    cases = [
        ("three hub views, in turn; then the views path fails", lambda c: case_turn(c, build, home, b)),
        ("the views path never answers", lambda c: case_hang(c, build, home, b)),
        ("the views path answers 404", lambda c: case_404(c, build, home, b)),
        ("the views path answers 401", lambda c: case_401(c, build, home, b)),
        ("a views body of exactly 4096 bytes", lambda c: case_body(c, build, home, b["exact"], True)),
        ("a views body of 4097 bytes", lambda c: case_body(c, build, home, b["long"], False)),
        ("a views body that is not JSON", lambda c: case_body(c, build, home, b["bad"], False)),
        ("the menu opens while a views request is out", lambda c: case_menu(c, build, home, b)),
    ]
    done = []

    def run(name, fn):
        c = Case(name)
        try:
            fn(c)
        except Exception as e:  # a case that breaks is a failed case, and the others go on
            c.check("the case ran to its end (%r)" % e, False)
        done.append(c)

    threads = [threading.Thread(target=run, args=case) for case in cases]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    for name, _ in cases:
        c = next(c for c in done if c.name == name)
        print("-- " + name)
        for what, ok in c.results:
            check(what, ok)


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
        hub_views_cases(build, home)
    finally:
        hub.close()
        shutil.rmtree(home, ignore_errors=True)
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main() or (1 if failures else 0))
