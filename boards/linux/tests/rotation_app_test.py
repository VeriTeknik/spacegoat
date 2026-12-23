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
import base64
import hashlib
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
# The reference verifier's Ed25519 (verification only): the stand-in checks every request as the hub service would.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "spec", "verify"))
import spacegoat_verify as verifier  # noqa: E402

# What the timing checks allow beyond the contract: a runner busy with eight displays may be this late in drawing a
# frame, starting a request or reading a clock. Every bound below is the contract's number plus this, and no more.
MARGIN_S = 2.0
# The device's clock for its waits counts whole seconds: a wait may end up to this much early in real time.
TICK_S = 1.0
STATUS_PACE_S = 7  # the pace the views cases serve
VIEWS_LIMIT_S = 5  # the whole views exchange (spec/device.md, 7.7)
VIEWS_PACE_S = 30  # the pace of the three-view body the cases serve
HOLD_S = 2 * VIEWS_PACE_S + 30  # held views are dropped this long after the last answer taken
VIEW_TIME_S = 5  # how long each view stands in the cases' rotation lines
LVGL_ERROR = "lvgl-error "  # how the display starts a line LVGL said at error level (boards/common/lvgl/src/lvgl_log.h)
failures = 0
displays = []  # every display started, judged for what LVGL said when all are over


def check(what, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


def public_key_of(seed):
    """The Ed25519 public key of a 32-byte seed (RFC 8032, 5.1.5), with the reference verifier's arithmetic."""
    h = hashlib.sha512(seed).digest()
    a = (int.from_bytes(h[:32], "little") & ((1 << 254) - 8)) | (1 << 254)
    return verifier._encode_point(verifier._scalar_mult(a, verifier._base_point()))


KEY_ID = "device-key-1"  # spec/device.md, sections 3 and 7.1: the one key id a device sends
CLOCK_WINDOW_S = 300  # the timestamp must be within this of the service's clock


def why_refused(public, method, path, headers, key_id=KEY_ID, now=None):
    """None when a request without a body is what the hub service accepts (spec/device.md, sections 3 and 7.1): the
    device's principal, the key id, a timestamp within 300 s of the service's clock (`now`), and the key's signature
    over the five lines with the path exactly as received; else why not."""
    principal, kid, timestamp, signature = (headers.get(h, "") for h in ("X-VT-Principal", "X-VT-Key-Id", "X-VT-Timestamp", "X-VT-Signature"))
    if principal != "device:" + DEVICE_ID:
        return "principal"
    if kid != key_id:
        return "key id"
    if len(timestamp) != 10 or not timestamp.isdigit() or abs((time.time() if now is None else now) - int(timestamp)) > CLOCK_WINDOW_S:
        return "time"
    try:
        raw = base64.urlsafe_b64decode(signature + "==") if len(signature) == 86 else b""
    except ValueError:
        raw = b""
    message = "vt-machine/v1\n%s\n%s %s\n%s\n%s" % (principal, method, path, timestamp, hashlib.sha256(b"").hexdigest())
    return None if public and verifier.ed25519_verify(public, message.encode(), raw) else "signature"


def status_body(level, pace=5, update=None):
    if level in ("critical", "critical-more"):  # the second: the same alert, grown
        headline = {"level": "critical", "label": "unreachable", "count": 1 if level == "critical" else 2, "revision": "00000000000000c1" if level == "critical" else "00000000000000c2",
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
    text = json.dumps(body, separators=(",", ":"))
    # The update hint (spec/update.md section 6), as raw JSON so that a case can send one of the wrong form.
    if update is not None:
        text = text[:-1] + ',"update":' + update + "}"
    return text.encode()


class Hub:
    """The hub service as the display sees it: a status, whatever the level is set to now, at `pace`; and, when
    `views` is set, answers on the views path: views(n) for the n-th views request (from 0) returns ("body", bytes),
    ("code", status), ("hang",) (the request is read and nothing is sent until the display closes the connection), or
    ("gate", event, bytes) (sent when the event is set)."""

    def __init__(self, home, pace=5, views=None, clock_offset=0, key_id=KEY_ID):
        self.level = "calm"
        self.update = None  # the update hint's value as raw JSON, or None for none
        self.clock_offset = clock_offset  # the stand-in's clock is this far ahead of the machine's
        self.key_id = key_id  # the key id it takes for the device's
        self.pace = pace
        self.views = views
        self.served = []  # (time, level) of every status answered
        self.status_asked = []  # (time, headers) of every status request, when it came in
        self.views_asked = []  # {"at", "path", "headers", "answered", "closed"} of every views request
        self.views_seen = threading.Event()  # set when a views request comes in
        self.public_key = None  # the device's, set by the Display
        self.unsigned = []  # (path, why) of requests that did not verify, each answered 401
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
                # Every request is checked as the hub service checks it; one that does not verify is refused.
                why = why_refused(hub.public_key, "GET", self.path, self.headers, hub.key_id, time.time() + hub.clock_offset)
                if why:
                    hub.unsigned.append((self.path, why))
                    self.answer(401, b'{"error":"unauthorized"}')
                    return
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
                body = status_body(level, hub.pace, hub.update)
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

    def __init__(self, build, hub, home, views=None, lang="en", setup=False, update_hint=None, umask=-1):
        self.home = tempfile.mkdtemp(dir=home)
        state = os.path.join(self.home, "state")
        os.mkdir(state, 0o700)
        # A key of its own (a device that makes its key forgets any pairing), the pairing, and its confirmation. The
        # stand-in hub knows the key, as the hub service does once a device is paired.
        seed = os.urandom(32)
        hub.public_key = public_key_of(seed)
        for name, value in (("seed", seed), ("device_id", DEVICE_ID.encode()), ("confirmed", DEVICE_ID.encode())):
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
        if update_hint is not None:
            args += ["--update-hint", update_hint]
        self.setup = None
        self.setup_heard = []  # (time, line) the display said to the setup service
        if setup:
            # The display connects to the setup service as it does to the card service; this test plays the service.
            self.setup_listener = socket.socket(socket.AF_UNIX)
            self.setup_listener.bind(os.path.join(self.home, "s.sock"))
            self.setup_listener.listen(1)
            args += ["--setup", os.path.join(self.home, "s.sock")]
        self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, umask=umask)
        self.events = queue.Queue()  # (time, "view <id>" or "screen <name>")
        self.drawn = []  # the same, kept
        self.err = []
        self.err_at = []  # the same, with when each line came
        threading.Thread(target=self._out, daemon=True).start()
        self.err_reader = threading.Thread(target=self._err, daemon=True)
        self.err_reader.start()
        self.killed = False
        displays.append(self)
        self.listener.settimeout(15)
        self.cards, _ = self.listener.accept()
        if setup:
            self.setup_listener.settimeout(15)
            self.setup, _ = self.setup_listener.accept()
            threading.Thread(target=self._setup_read, daemon=True).start()

    def _setup_read(self):
        for raw in self.setup.makefile("rb"):
            self.setup_heard.append((time.monotonic(), raw.decode(errors="replace").strip()))

    def setup_say(self, line):
        self.setup.sendall(line.encode() + b"\n")

    def heard(self, word, since):
        """Whether the display said a line starting with `word` to the setup service after `since`."""
        return any(at > since and line.startswith(word) for at, line in list(self.setup_heard))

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
            self.killed = True
            self.proc.kill()
            self.proc.wait()
        self.err_reader.join(timeout=5)  # everything it said, to the end
        self.cards.close()
        self.listener.close()
        if self.setup:
            self.setup.close()
            self.setup_listener.close()


QUOTA = '{"eyebrow":"Quota","line":"*62%* of the week used","shape":{"kind":"ring","fill":62},"ttl_s":3600}'
BUILD = '{"title":"Build","value":"passed","ttl_s":3600}'


def judge_displays():
    """Every display, whichever case it was in and however the case went: LVGL said nothing at error level, and the
    display ended when it was told to, not by a signal."""
    for d in displays:
        if d.proc.poll() is None:
            d.close()
        said = [line.strip() for line in d.err if line.startswith(LVGL_ERROR)]
        check("display %s: LVGL said nothing at error level%s" % (os.path.basename(d.home), "" if not said else " (%d lines, first: %s)" % (len(said), said[0])),
              not said)
        check("display %s: it ended when told to (exit status %s%s)" % (os.path.basename(d.home), d.proc.returncode, ", killed by the test" if d.killed else ""),
              not d.killed and d.proc.returncode is not None and d.proc.returncode >= 0)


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


def signed(case, hub):
    case.check("every request the stand-in received verified with the device's key (refused: %s)" % hub.unsigned,
               not hub.unsigned and hub.status_asked)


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
        # Under decision_pending a hub view comes every second view, so the last one starts at most two view times
        # before the hold ends; the hold is counted on the device's whole seconds.
        early, late = HOLD_S - 2 * VIEW_TIME_S - TICK_S - MARGIN_S, HOLD_S + TICK_S + MARGIN_S
        case.check("the hub views stay until near the hold time, %d s after the last answer taken: the last starts within %.0f..%.0f s (%.1f s)"
                   % (HOLD_S, early, late, max(hubs) if hubs else -1), bool(hubs) and early <= max(hubs) <= late)
        after = [v for at, v in views_drawn(d, last_ok + late)]
        case.check("and are gone after it, the local view still turning (%s)" % after, "q" in after and not any(v.startswith("hub-") for v in after))
        case.check("no other screen was drawn (%s)" % screens_drawn(d), not screens_drawn(d))
        signed(case, hub)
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
        # Measured from when the stand-in had read the request, so it is the waiting for an answer only: the whole
        # exchange, the name lookup and connecting included, is timed on the device's side by silent_lookup_test.py.
        case.check("a server that reads the request and never answers: the display closes the connection within its %d s limit, %.0f s margin (%s)"
                   % (VIEWS_LIMIT_S, MARGIN_S, held), asked and all(h is not None and h <= VIEWS_LIMIT_S + MARGIN_S for h in held))
        gaps = status_gaps(hub, 0.0, time.monotonic())
        most = STATUS_PACE_S + VIEWS_LIMIT_S + MARGIN_S
        case.check("the status kept its pace of %d s, held up by %d s at most, %.0f s margin (%s)" % (STATUS_PACE_S, VIEWS_LIMIT_S, MARGIN_S, [round(g, 1) for g in gaps]),
                   len(gaps) >= 12 and all(STATUS_PACE_S - TICK_S <= g <= most for g in gaps[:-1]) and gaps[-1] <= most)
        case.check("the status stayed fresh: no other screen (%s)" % screens_drawn(d), not screens_drawn(d))
        case.check("the request names the language: %s" % [r["path"] for r in asked], asked and all(r["path"] == VIEWS_PATH + "en" for r in asked))
        status_headers = hub.status_asked[-1][1]
        ok = bool(asked)
        for r in asked:
            h = r["headers"]
            ok = ok and h.get("X-VT-Principal") == status_headers.get("X-VT-Principal") and h.get("X-VT-Key-Id") == status_headers.get("X-VT-Key-Id")
            ok = ok and len(h.get("X-VT-Signature", "")) == len(status_headers.get("X-VT-Signature", "")) == 86 and h.get("X-VT-Timestamp", "").isdigit()
            ok = ok and "Content-Length" not in h and "Transfer-Encoding" not in h and "Content-Type" not in h
        case.check("with the status request's headers, and no body", ok)
        signed(case, hub)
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
        case.check("the status kept its pace (%s)" % [round(g, 1) for g in gaps], len(gaps) >= 2 and all(STATUS_PACE_S - TICK_S <= g <= STATUS_PACE_S + MARGIN_S for g in gaps))
        signed(case, hub)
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
        after = [v for at, v in views_drawn(d, refused_at + MARGIN_S)]
        last = views_drawn(d)[-1]
        case.check("the hub views are gone at once, %.0f s margin (%s; last %s)" % (MARGIN_S, after, last),
                   at is not None and not after and last[1] == "status" and last[0] <= refused_at + MARGIN_S)
        case.check("the display is not refused, nor any other screen (%s)" % screens_drawn(d), not screens_drawn(d))
        gaps = status_gaps(hub, refused_at)
        case.check("the status is still read at its pace (%s)" % [round(g, 1) for g in gaps], len(gaps) >= 1 and all(STATUS_PACE_S - TICK_S <= g <= STATUS_PACE_S + MARGIN_S for g in gaps))
        signed(case, hub)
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
        case.check("the status kept its pace (%s)" % [round(g, 1) for g in gaps], len(gaps) >= 1 and all(STATUS_PACE_S - TICK_S <= g <= STATUS_PACE_S + MARGIN_S for g in gaps))
        signed(case, hub)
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
        signed(case, hub)
    finally:
        d.close()
        hub.close()


def case_setup(case, build, home, b):
    """The setup network covers the status screen, as the menu does: opened while the pace after an answer runs, the
    pace is waited out all the same and no request is made while it stands; opened while a request is out, that
    request's answer is not taken. The next one is."""
    gate = threading.Event()

    def views(n):
        if n == 0:
            return ("body", b["three"])
        if n == 1:
            return ("gate", gate, b["services"])
        return ("body", b["servers"])

    def open_setup(since):
        """Plays the setup service: when the display asks it to open, it opens."""
        if not wait_for(lambda: d.heard("open ", since), 10):
            return False
        d.setup_say("open SpaceGoat-1a2B wmw8wmw8wmw8 600 0")
        return True

    def close_setup():
        d.say("select")  # the setup screen's one item closes it
        since = time.monotonic() - 0.1
        ok = wait_for(lambda: d.heard("close", since), 5)
        d.setup_say("closed")
        return ok

    hub = Hub(home, pace=STATUS_PACE_S, views=views)
    d = Display(build, hub, home, views="status:%d" % VIEW_TIME_S, setup=True)
    try:
        if not started(case, d):
            return
        at, _ = d.until(b["three_ids"][0], 20)
        case.check("the hub views are shown", at is not None)
        taken = hub.views_asked[0]["answered"] if hub.views_asked else 0.0
        # 1. While the pace after that answer runs.
        covered = time.monotonic()
        d.setup_say("want")
        case.check("the setup network opens over the status", open_setup(covered) and d.until("screen setup", 5)[0] is not None)
        time.sleep(2.0)
        case.check("and closes", close_setup())
        _, what = d.next_drawn(3)
        uncovered = time.monotonic()
        case.check("to the status (%s)" % what, what == "view status")
        case.check("no views request was made while it stood", not [r for r in hub.views_asked if covered <= r["at"] <= uncovered])
        case.check("a second views request comes", wait_for(lambda: len(hub.views_asked) >= 2, VIEWS_PACE_S + 20))
        if len(hub.views_asked) < 2:
            return
        waited = hub.views_asked[1]["at"] - taken
        # No later either: once the pace is over a request waits only for a moment the next status read is 6 s away,
        # which comes within one status pace.
        latest = VIEWS_PACE_S + STATUS_PACE_S + MARGIN_S
        case.check("no earlier than the pace of %d s after the answer taken, a cover or not, and no later than %.0f s (%.1f s; the device's clock counts whole seconds)"
                   % (VIEWS_PACE_S, latest, waited), VIEWS_PACE_S - TICK_S <= waited <= latest)
        # 2. While that request is out.
        covered = time.monotonic()
        d.setup_say("want")
        at, _ = d.until("screen setup", 3)
        case.check("the setup network is asked for while the request is out", at is not None and hub.views_asked[1]["answered"] is None)
        gate.set()
        case.check("its answer came back while the setup network stood", wait_for(lambda: hub.views_asked[1]["answered"], 5))
        case.check("then the setup network opens", open_setup(covered))
        time.sleep(2.0)
        asked = len(hub.views_asked)
        case.check("and closes", close_setup())
        closed = time.monotonic()
        case.check("no views request was made while it stood", asked == 2)
        _, what = d.next_drawn(3)
        case.check("to the status (%s)" % what, what == "view status")
        wait_for(lambda: False, 25)
        after = [v for at, v in views_drawn(d, closed)]
        case.check("the late answer's view is never shown (%s)" % after, "hub-services" not in [v for _, v in views_drawn(d)])
        case.check("and the next answer is taken", "hub-servers" in after)
        case.check("no screen but the setup network", set(screens_drawn(d)) == {"screen setup"})
        signed(case, hub)
    finally:
        d.close()
        hub.close()


def case_refused(case, build, home, b, clock_offset, key_id, what):
    """A request the hub service does not accept is answered 401 by the stand-in; two in a row, and the device shows it
    is refused (spec/device.md, 7.2)."""
    hub = Hub(home, pace=STATUS_PACE_S, clock_offset=clock_offset, key_id=key_id)
    d = Display(build, hub, home)
    try:
        at, seen = d.until("screen refused", 40)
        case.check("the device shows it is refused (%s)" % seen, at is not None and "status" not in seen)
        whys = sorted(set(why for _, why in hub.unsigned))
        case.check("every request was answered 401 for %s (%s)" % (what, whys), len(hub.unsigned) >= 2 and whys == [what])
    finally:
        d.close()
        hub.close()


def case_window(case, build, home, b):
    """The window has room: a stand-in whose clock is 290 s off still takes the device's requests."""
    hub = Hub(home, pace=STATUS_PACE_S, clock_offset=-(CLOCK_WINDOW_S - 10))
    d = Display(build, hub, home)
    try:
        if started(case, d):
            signed(case, hub)
    finally:
        d.close()
        hub.close()


def case_update_hint(case, build, home, b):
    """The display hands the update hint of a status answer to the updater as a file (spec/update.md section 6): written
    whole when it changes, removed when a status carries none, and a hint of the wrong form is skipped while the body
    stays a status."""
    hub = Hub(home, pace=5)
    where = tempfile.mkdtemp(dir=home)
    hint = os.path.join(where, "counter")
    # As on an image: the directory carries the updater's group and passes it on (setgid), and the display runs with
    # the umask of its unit (UMask=0077). A group of this user's other than its own stands in for spacegoat-hint.
    others = [g for g in os.getgroups() if g != os.getegid()]
    group = others[0] if others else os.getegid()
    os.chown(where, -1, group)
    os.chmod(where, 0o2750)

    def content():
        try:
            with open(hint, "rb") as f:
                return f.read()
        except OSError:
            return None

    hub.update = '{"counter":13}'
    d = Display(build, hub, home, update_hint=hint, umask=0o077)
    try:
        if started(case, d):
            case.check("the hint's counter is written for the updater", wait_for(lambda: content() == b"13\n", 15))
            case.check("... as a plain file", os.path.isfile(hint) and not os.path.islink(hint))
            st = os.stat(hint)
            case.check("the hint is 0640 under the unit's umask 0077: the updater reads it by its group, no one else (mode %o)"
                       % (st.st_mode & 0o7777), st.st_mode & 0o7777 == 0o640)
            case.check("... and carries the directory's group (%d, want %d)" % (st.st_gid, group), st.st_gid == group)
            hub.update = '{"counter":14}'
            case.check("a new counter replaces it", wait_for(lambda: content() == b"14\n", 15))
            # A hint field of the wrong form, or there twice, says nothing: the counter already written stays.
            # Each body also changes the headline, and the display must show that change: proof that the body was taken
            # as a status, not thrown away whole.
            for bad, level in (('{"counter":"15"}', "critical"), ('{"counter":15},"update":{"counter":15}', "calm")):
                hub.update = bad
                hub.level = level
                since = time.monotonic()
                shown = wait_for(lambda: any(at >= since and (line == "screen status-critical") == (level == "critical")
                                             and (line.startswith("screen status") or line.startswith("view "))
                                             for at, line in list(d.drawn)), 20)
                case.check("a status with a malformed hint (%s) is taken: its %s headline is shown" % (bad, level), shown)
                case.check("... and the counter already written stays", content() == b"14\n")
            hub.update = None
            case.check("a status without a hint removes it", wait_for(lambda: not os.path.lexists(hint), 15))
            hub.update = '{"counter":"15"}'
            n = len(hub.served)
            served = wait_for(lambda: len(hub.served) >= n + 2, 15)
            case.check("a hint of the wrong form is not written", served and not os.path.lexists(hint))
            case.check("nothing is left in the hint's directory", os.listdir(where) == [])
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
        ("the setup network opens while the views wait, and while a request is out", lambda c: case_setup(c, build, home, b)),
        ("the stand-in's clock is 301 s ahead: a timestamp 301 s old", lambda c: case_refused(c, build, home, b, CLOCK_WINDOW_S + 1, KEY_ID, "time")),
        ("the stand-in takes another key id", lambda c: case_refused(c, build, home, b, 0, "device-key-2", "key id")),
        ("the stand-in's clock is 290 s behind", lambda c: case_window(c, build, home, b)),
        ("the update hint goes to the updater's file", lambda c: case_update_hint(c, build, home, b)),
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
            # Critical while a card stands: the status on the frame that read it, and a card only by hand while it lasts.
            hub.level = "critical"
            end = time.monotonic() + 10
            while not any(level == "critical" for _, level in hub.served) and time.monotonic() < end:
                time.sleep(0.05)
            critical = [t for t, level in hub.served if level == "critical"]
            at, what = d.next_drawn(3)
            check("critical: the critical status screen is drawn at once", bool(critical) and what == "screen status-critical" and at - critical[0] < 1.0)
            _, what = d.next_drawn(12)
            check("and nothing turns by itself while it is critical", what is None)
            d.say("swipe left")
            turned, what = d.next_drawn(3)
            check("critical: a swipe shows the next view (%s)" % what, what == "view b")
            back, what = d.next_drawn(18)
            check("and the critical status is back 15 s later (%s)" % what,
                  what == "screen status-critical" and turned is not None and back is not None and 14.0 <= back - turned <= 15.0 + MARGIN_S)
            d.say("select-begun 1500")  # it came down on the view, before the status was back
            _, what = d.next_drawn(2)
            check("a press that began on the view does not turn the alert away (%s)" % what, what is None)
            d.say("swipe right")
            _, what = d.next_drawn(3)
            check("critical: a swipe the other way shows the last view (%s)" % what, what == "view a")
            # Back by hand: the status is as new as when it comes back by itself, until its frame is on the glass.
            d.say("stall")
            d.say("swipe left")
            _, what = d.next_drawn(3)
            check("critical: past the last view the status is back (%s)" % what, what == "screen status-critical")
            d.say("select")
            _, what = d.next_drawn(1)
            check("a press before the status is on the glass turns nothing (%s)" % what, what is None)
            d.say("present")
            time.sleep(0.3)
            d.say("select-begun 100")
            _, what = d.next_drawn(3)
            check("one that begins right after it is taken (%s)" % what, what == "view b")
            hub.level = "critical-more"
            _, what = d.next_drawn(8)
            check("an alert that grows brings the critical status back at once (%s)" % what, what == "screen status-critical")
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
        check("every status request the stand-in received verified with the display's key (refused: %s)" % hub.unsigned,
              not hub.unsigned and hub.status_asked)
        hub_views_cases(build, home)
    finally:
        judge_displays()
        hub.close()
        shutil.rmtree(home, ignore_errors=True)
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main() or (1 if failures else 0))
