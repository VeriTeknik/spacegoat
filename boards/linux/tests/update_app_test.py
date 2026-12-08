#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The updater tried from outside: `update_app_test.py path/to/build`.

It runs `sg-update-standin` from the build directory (the updater with a stand-in for RAUC that keeps the two slots as
files, tests/update_standin.c) against a stand-in hub service (HTTPS on 127.0.0.1, a certificate made for the run by
`openssl`) that checks every request's signature as the hub service does and serves the release `primary-rauc-12` of
spec/vectors/update.json with the file `exact` it describes. The test plays the device's starts: between two runs it
says which slot is running and what image that slot holds, and empties what lasts only until a start.

The stand-in build waits a hundredth of every wait of the contract; the waits themselves are checked in
update_flow_test.c.
"""
import base64
import hashlib
import http.server
import json
import os
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SPEC = os.path.join(HERE, "..", "..", "..", "spec")
sys.path.insert(0, os.path.join(SPEC, "verify"))
import spacegoat_verify as verifier  # noqa: E402

DEVICE_ID = "6f1c1f2e-3d4b-4a5c-8d7e-9f0a1b2c3d4e"
KEY_ID = "device-key-1"
VECTORS = json.load(open(os.path.join(SPEC, "vectors", "update.json"), encoding="utf-8"))
ENVELOPE = next(e["envelopeText"] for e in VECTORS["envelopes"] if e["name"] == "primary-rauc-12").encode()
ARTIFACT = bytes.fromhex(next(a["bytesHex"] for a in VECTORS["artifacts"] if a["name"] == "exact"))
SHA = hashlib.sha256(ARTIFACT).hexdigest()
assert json.loads(ENVELOPE)["manifest"]["artifact"]["sha256"] == SHA
ARTIFACT_PATH = "/api/ops/devices/artifact/" + SHA
failures = 0


def check(what, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


def public_key_of(seed):
    h = hashlib.sha512(seed).digest()
    a = (int.from_bytes(h[:32], "little") & ((1 << 254) - 8)) | (1 << 254)
    return verifier._encode_point(verifier._scalar_mult(a, verifier._base_point()))


def why_refused(public, method, path, headers, body):
    """None when the request is signed as spec/device.md section 7.1 says, with the SHA-256 of its exact body."""
    principal, kid, timestamp, signature = (headers.get(h, "") for h in ("X-VT-Principal", "X-VT-Key-Id", "X-VT-Timestamp", "X-VT-Signature"))
    if principal != "device:" + DEVICE_ID:
        return "principal"
    if kid != KEY_ID:
        return "key id"
    if len(timestamp) != 10 or not timestamp.isdigit() or abs(time.time() - int(timestamp)) > 300:
        return "time"
    try:
        raw = base64.urlsafe_b64decode(signature + "==") if len(signature) == 86 else b""
    except ValueError:
        raw = b""
    message = "vt-machine/v1\n%s\n%s %s\n%s\n%s" % (principal, method, path, timestamp, hashlib.sha256(body).hexdigest())
    return None if verifier.ed25519_verify(public, message.encode(), raw) else "signature"


STATUS = json.dumps({"v": 1, "company": {"name": "Test Company"},
                     "headline": {"level": "calm", "label": "all_calm", "count": 3, "revision": "0000000000000001", "items": []},
                     "monitored": {"total": 3, "reachable": 3, "notLive": 0}, "fresh": True, "showNames": True,
                     "generatedAt": "2026-12-01T09:15:30.123Z", "nextPollSeconds": 5}, separators=(",", ":")).encode()


class Hub:
    """The hub service as the updater sees it. `artifact_answers` is a list of what to do for each artifact request in
    turn: ("cut", n) sends a 200 for the whole file and n bytes of it, then drops the connection; ("206", range) sends
    the rest from the asked start with that Content-Range; ("whole",) sends the file. Past the list, ("whole",)."""

    def __init__(self, home, public_key):
        self.public_key = public_key
        self.unsigned = []
        self.asked = []  # (path, Range header or None) of every request
        self.reports = []
        self.artifact_answers = []
        self.release_body = None  # bytes to answer the release request with instead of the envelope
        self.release_sent = None  # how many of them were written before the device stopped reading
        self.release_done = threading.Event()  # set once release_sent is known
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
            protocol_version = "HTTP/1.1"

            def answer(self, code, body=b"", headers=()):
                self.send_response(code)
                if body:
                    self.send_header("Content-Type", "application/json")
                for k, v in headers:
                    self.send_header(k, v)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def refused(self, method, body):
                why = why_refused(hub.public_key, method, self.path, self.headers, body)
                if why:
                    hub.unsigned.append((self.path, why))
                    self.answer(401, b'{"error":"unauthorized"}')
                return why

            def do_GET(self):
                hub.asked.append((self.path, self.headers.get("Range")))
                if self.refused("GET", b""):
                    return
                if self.path == "/api/ops/devices/status":
                    self.answer(200, STATUS)
                elif self.path == "/api/ops/devices/release" and hub.release_body is not None:
                    body = hub.release_body
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    sent = 0
                    try:
                        while sent < len(body):
                            self.wfile.write(body[sent:sent + 65536])
                            sent += 65536
                    except OSError:
                        self.close_connection = True
                    hub.release_sent = min(sent, len(body))
                    hub.release_done.set()
                elif self.path == "/api/ops/devices/release":
                    self.answer(200, ENVELOPE)
                elif self.path == ARTIFACT_PATH:
                    self.artifact()
                else:
                    self.answer(404)

            def artifact(self):
                what = hub.artifact_answers.pop(0) if hub.artifact_answers else ("whole",)
                rng = self.headers.get("Range")
                if what[0] == "cut":
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(ARTIFACT)))
                    self.end_headers()
                    self.wfile.write(ARTIFACT[: what[1]])
                    self.wfile.flush()
                    self.close_connection = True
                    self.connection.shutdown(2)
                elif what[0] == "206":
                    start = int(rng[len("bytes="):-1]) if rng else 0
                    rest = ARTIFACT[start:]
                    self.send_response(206)
                    self.send_header("Content-Range", what[1] % start if "%" in what[1] else what[1])
                    self.send_header("Content-Length", str(len(rest)))
                    self.end_headers()
                    self.wfile.write(rest)
                else:
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(ARTIFACT)))
                    self.end_headers()
                    self.wfile.write(ARTIFACT)

            def do_POST(self):
                body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
                hub.asked.append((self.path, None))
                if self.refused("POST", body):
                    return
                if self.path != "/api/ops/devices/software" or self.headers.get("Content-Type") != "application/json" or len(body) > 512:
                    self.answer(400)
                    return
                hub.reports.append(json.loads(body))
                self.send_response(204)
                self.end_headers()

            def log_message(self, *args):
                pass

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        self.server.socket = context.wrap_socket(self.server.socket, server_side=True)
        self.origin = "https://127.0.0.1:%d" % self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def artifact_requests(self):
        return [r for p, r in self.asked if p == ARTIFACT_PATH]

    def close(self):
        self.server.shutdown()


class Device:
    """The updater's directories, the identity it is handed, and the stand-in's slots: image 11 in rootfs.0."""

    def __init__(self, build, home):
        self.build = build
        self.home = tempfile.mkdtemp(dir=home)
        self.state, self.run_dir, self.identity, self.platform = (os.path.join(self.home, n) for n in ("state", "run", "identity", "platform"))
        for d in (self.state, self.run_dir, self.identity, self.platform):
            os.mkdir(d, 0o700)
        seed = os.urandom(32)
        self.public_key = public_key_of(seed)
        self.put(os.path.join(self.identity, "seed"), seed)
        self.put(os.path.join(self.identity, "device_id"), DEVICE_ID.encode())
        self.hint = os.path.join(self.home, "hint")
        self.image = os.path.join(self.home, "image")
        self.start("rootfs.0", 11, "1.3.0")

    @staticmethod
    def put(path, data):
        with open(path, "wb") as f:
            f.write(data)

    def read(self, *parts):
        path = os.path.join(self.home, *parts)
        if not os.path.exists(path):
            return None
        with open(path, "rb") as f:
            return f.read()

    def start(self, slot, counter, version):
        """The device starts in `slot`, whose image is `counter`: what lasted until a start is gone."""
        self.put(os.path.join(self.platform, "running"), slot.encode())
        self.put(self.image, ("family=gosterge\nmodel=rpi-display\ncounter=%d\nversion=%s\n" % (counter, version)).encode())
        shutil.rmtree(self.run_dir)
        os.mkdir(self.run_dir, 0o700)
        for name in ("restart", "boot-target"):
            p = os.path.join(self.platform, name)
            if os.path.exists(p):
                os.unlink(p)

    def run(self, hub):
        args = [os.path.join(self.build, "sg-update-standin"), "--state", self.state, "--run", self.run_dir, "--hint", self.hint,
                "--identity", self.identity, "--image", self.image, "--hub", hub.origin, "--ca", hub.ca, "--platform", self.platform]
        done = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        self.last_stderr = done.stderr.decode(errors="replace")
        return done.returncode

    def calls(self):
        text = self.read("platform", "calls")
        return text.decode().splitlines() if text else []


def install_then_confirm(build, home):
    dev = Device(build, home)
    hub = Hub(dev.home, dev.public_key)
    dev.put(dev.hint, b"12\n")
    # The transfer is cut after 20 bytes; the updater continues it from byte 20 and gets a 206 for the rest.
    hub.artifact_answers = [("cut", 20), ("206", "bytes %d-63/64")]
    check("the first run ends with a restart asked for", dev.run(hub) == 0 and "restart" in dev.last_stderr)
    check("every request was signed by the device", hub.unsigned == [])
    check("the download was continued with Range from the first byte not held", hub.artifact_requests() == [None, "bytes=20-"])
    check("the stand-in RAUC was asked to install, then to switch the boot target, then to restart",
          dev.calls() == ["install rootfs.1 12", "boot-target rootfs.1", "restart"])
    check("the slot holds exactly the file the manifest describes", dev.read("platform", "slot-rootfs.1") == ARTIFACT)
    check("trying is stored", dev.read("state", "state") == b"11 12 -\n")
    check("the marker names the slot and the counter", dev.read("state", "marker") == b"switchedTo rootfs.1 12\n")
    check("no downloaded file is left", not [n for n in os.listdir(dev.state) if n.endswith(".part")])
    check("the first report followed the first status answer",
          hub.reports[:1] == [{"confirmed": 11, "family": "gosterge", "lastFailed": None, "lastResult": "none", "model": "rpi-display",
                               "trying": None, "version": "1.3.0"}])
    # The new image comes up: a status answer confirms it.
    dev.start("rootfs.1", 12, "1.4.0")
    check("the second run confirms", dev.run(hub) == 0)
    check("the running slot was marked good", dev.calls()[-1] == "mark-good rootfs.1")
    check("confirmed is 12, nothing on trial", dev.read("state", "state") == b"12 - -\n")
    check("the marker is gone", dev.read("state", "marker") is None)
    check("the report says installed",
          hub.reports[-1] == {"confirmed": 12, "family": "gosterge", "lastFailed": None, "lastResult": "installed", "model": "rpi-display",
                              "trying": None, "version": "1.4.0"})
    asked_release = sum(1 for p, _ in hub.asked if p == "/api/ops/devices/release")
    check("the hint at the confirmed counter asks for nothing more", asked_release == 1)
    hub.close()


def install_then_fall_back(build, home):
    dev = Device(build, home)
    hub = Hub(dev.home, dev.public_key)
    dev.put(dev.hint, b"12")
    dev.run(hub)
    # The new image does not come up: the platform starts the previous one.
    dev.start("rootfs.0", 11, "1.3.0")
    check("after a fall back the run ends", dev.run(hub) == 0)
    check("lastFailed is the release, trying is empty", dev.read("state", "state") == b"11 - 12\n")
    check("the marker is gone", dev.read("state", "marker") is None)
    check("the report says rolled_back", hub.reports[-1]["lastResult"] == "rolled_back" and hub.reports[-1]["lastFailed"] == 12)
    check("the failed release is not asked for again", sum(1 for p, _ in hub.asked if p == "/api/ops/devices/release") == 1)
    hub.close()


def wrong_total(build, home):
    dev = Device(build, home)
    hub = Hub(dev.home, dev.public_key)
    dev.put(dev.hint, b"12")
    hub.artifact_answers = [("cut", 20), ("206", "bytes %d-63/65")]
    check("a 206 with a wrong total ends the run", dev.run(hub) == 0)
    check("nothing was handed to the installer", dev.calls() == [])
    check("trying stays empty", dev.read("state", "state") == b"11 - -\n")
    check("the bytes that did not pass are gone", not [n for n in os.listdir(dev.state) if n.endswith(".part")])
    check("the report says bad_artifact", hub.reports[-1]["lastResult"] == "bad_artifact")
    hub.close()


def complete_local_file(build, home):
    # A file already as long as the manifest says is checked before any further request: the right bytes are installed
    # without asking, other bytes are bad_artifact without asking.
    for data, result in ((ARTIFACT, "installed"), (b"\x5b" * len(ARTIFACT), "bad_artifact")):
        dev = Device(build, home)
        hub = Hub(dev.home, dev.public_key)
        dev.put(dev.hint, b"12")
        part = os.path.join(dev.state, SHA + ".part")
        dev.put(part, data)
        os.chmod(part, 0o600)
        dev.run(hub)
        check("a whole local file (%s) is judged with no artifact request" % result, hub.artifact_requests() == [])
        if result == "installed":
            check("... and installed", dev.calls()[:2] == ["install rootfs.1 12", "boot-target rootfs.1"])
        else:
            check("... and refused", dev.calls() == [] and hub.reports[-1]["lastResult"] == "bad_artifact")
        hub.close()


def foreign_part(build, home):
    # A downloaded file left by an earlier run is continued only when it is this user's alone (mode 0600, one name):
    # one readable by others, or with a second name, is removed and the file is downloaded again.
    for what in ("mode 0644", "a second name"):
        dev = Device(build, home)
        hub = Hub(dev.home, dev.public_key)
        dev.put(dev.hint, b"12")
        part = os.path.join(dev.state, SHA + ".part")
        dev.put(part, ARTIFACT)
        if what == "mode 0644":
            os.chmod(part, 0o644)
        else:
            os.chmod(part, 0o600)
            os.link(part, os.path.join(dev.home, "other-name"))
        dev.run(hub)
        check("a downloaded file with %s is not used: it is downloaded again" % what, hub.artifact_requests() == [None])
        check("... and installed from the new download", dev.read("platform", "slot-rootfs.1") == ARTIFACT)
        if what == "a second name":
            check("... the other name is left as it was", dev.read("other-name") == ARTIFACT)
        hub.close()


def command_line(build, home):
    dev = Device(build, home)
    hub = Hub(dev.home, dev.public_key)
    for bad in ("600x", "", "59", "86401", "99999999999999999999"):
        args = [os.path.join(build, "sg-update-standin"), "--state", dev.state, "--run", dev.run_dir, "--hint", dev.hint, "--identity",
                dev.identity, "--image", dev.image, "--hub", hub.origin, "--ca", hub.ca, "--platform", dev.platform, "--trial-seconds", bad]
        check("--trial-seconds %r is refused" % bad, subprocess.run(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 2)
    # No identity: a hint starts nothing, and the run says why.
    shutil.rmtree(dev.identity)
    dev.put(dev.hint, b"12")
    dev.run(hub)
    check("without the device's identity a hint asks nothing", hub.asked == [] and "nothing is asked" in dev.last_stderr)
    check("the run says which release key set it carries", "release keys: the TEST set" in dev.last_stderr)
    hub.close()


def boot_target_fails(build, home):
    dev = Device(build, home)
    hub = Hub(dev.home, dev.public_key)
    dev.put(dev.hint, b"12")
    dev.put(os.path.join(dev.platform, "fail-boot-target"), b"")
    dev.run(hub)
    check("a failed boot-target call empties trying and asks for no restart",
          dev.read("state", "state") == b"11 - -\n" and dev.calls() == ["install rootfs.1 12", "boot-target rootfs.1"])
    check("... writes no marker and reports none", dev.read("state", "marker") is None and hub.reports[-1]["lastResult"] == "none")
    asked = sum(1 for p, _ in hub.asked if p == "/api/ops/devices/release")
    dev.run(hub)
    check("the same counter is not asked about again within 60 minutes", sum(1 for p, _ in hub.asked if p == "/api/ops/devices/release") == asked)
    hub.close()


def same_boot(build, home):
    dev = Device(build, home)
    hub = Hub(dev.home, dev.public_key)
    dev.put(dev.hint, b"12")
    dev.run(hub)
    # Run again before the device has started again (the restart is still on its way): nothing is inferred from the
    # marker it just wrote, and the restart is asked for again.
    check("a second run in the same boot ends", dev.run(hub) == 0)
    check("... records no failed trial", dev.read("state", "state") == b"11 12 -\n" and dev.read("state", "marker") == b"switchedTo rootfs.1 12\n")
    check("... and asks for the restart again", dev.calls()[-2:] == ["restart", "restart"])
    hub.close()
    # A session that cannot be kept stops the run before anything is decided. (Root writes through any mode.)
    if os.geteuid() == 0:
        print("skip a session that cannot be written: running as root")
        return
    dev = Device(build, home)
    hub = Hub(dev.home, dev.public_key)
    os.chmod(dev.run_dir, 0o500)
    try:
        check("a run whose session cannot be written stops with a fault", dev.run(hub) == 1 and dev.read("state", "state") is None)
    finally:
        os.chmod(dev.run_dir, 0o700)
    hub.close()


def oversized_release(build, home):
    # A release body far over the 2048 bytes of section 7: the device reads no more than it needs to know that (2049
    # bytes, and what the transport had already buffered), and judges it malformed; it is not a lost connection.
    dev = Device(build, home)
    hub = Hub(dev.home, dev.public_key)
    hub.release_body = b"{" + b" " * (64 * 1024 * 1024) + b"}"
    dev.put(dev.hint, b"12")
    check("an oversized release body ends the run", dev.run(hub) == 0)
    check("... reported as malformed", bool(hub.reports) and hub.reports[-1]["lastResult"] == "malformed")
    # The handler's thread may still be writing when the updater has ended: its count is waited for.
    hub.release_done.wait(30)
    check("... and its transfer was stopped long before its end (%s of %d bytes written)" % (hub.release_sent, len(hub.release_body)),
          hub.release_sent is not None and hub.release_sent < len(hub.release_body) // 2)
    hub.close()


def session_flags(build, home):
    # A session flag is 0 or 1, as the updater writes it: any other number is a session it cannot read, a fault, and
    # nothing is decided (start_done 2 would skip the start-up rule, restart_pending 2 would restart at every run).
    dev = Device(build, home)
    hub = Hub(dev.home, dev.public_key)
    dev.put(dev.hint, b"12")
    check("a first run writes a session", dev.run(hub) == 0 and dev.read("run", "session") is not None)
    good = dev.read("run", "session").decode()
    path = os.path.join(dev.run_dir, "session")
    for flag in ("start_done", "restart_pending", "status_seen"):
        for value in ("2", "-1"):
            lines = [("%s %s" % (flag, value)) if line.startswith(flag + " ") else line for line in good.split("\n")]
            dev.put(path, "\n".join(lines).encode())
            os.chmod(path, 0o600)
            calls = len(dev.calls())
            check("a session with %s %s is refused, and nothing is done" % (flag, value),
                  dev.run(hub) == 1 and "cannot be read" in dev.last_stderr and len(dev.calls()) == calls)
    # Cut short anywhere, even right after a whole line: never read as a session (the scan's end was not reached).
    head = good.split("\nwait", 1)[0]
    for cut in (head + "\n", head + "\nwait", head + "\nwait -1 0", good.split("\nclock_base", 1)[0] + "\n"):
        dev.put(path, cut.encode())
        os.chmod(path, 0o600)
        calls = len(dev.calls())
        check("a session cut short (%d bytes) is refused, and nothing is done" % len(cut),
              dev.run(hub) == 1 and "cannot be read" in dev.last_stderr and len(dev.calls()) == calls)
    hub.close()


def main():
    if len(sys.argv) != 2:
        print("usage: update_app_test.py path/to/build", file=sys.stderr)
        return 2
    build = os.path.abspath(sys.argv[1])
    home = tempfile.mkdtemp(prefix="sg-update-app-")
    try:
        install_then_confirm(build, home)
        install_then_fall_back(build, home)
        wrong_total(build, home)
        complete_local_file(build, home)
        boot_target_fails(build, home)
        same_boot(build, home)
        session_flags(build, home)
        oversized_release(build, home)
        foreign_part(build, home)
        command_line(build, home)
    finally:
        shutil.rmtree(home, ignore_errors=True)
    print("%d failed" % failures if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
