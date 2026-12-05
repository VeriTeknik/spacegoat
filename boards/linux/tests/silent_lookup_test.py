#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""A name server that never answers: `silent_lookup_test.py path/to/build`.

The status request and the views request are each the worker's only job while they are out, so a name lookup that
hangs must not hold either past its limit (spec/device.md, sections 7.1 and 7.7). This test points the system's
resolver at a name server of its own on 127.0.0.77, which answers or stays silent as each part asks, and checks:

1. Each request, timed on the device's side around the board's own request functions (`hub_probe`), ends within its
   limit and a margin when the lookup gets no answer: the status request at its connect limit of 10 s, the views
   request at its 5 s. The resolver is told to wait 30 s for an answer, longer than either limit, so a request that
   waited for its lookup to end would take 30 s.
2. The display itself: the name stops being answered, a status read fails, the name is answered again, and the next
   status request comes when the status back-off says it must: the worker was not held.
3. A lookup that times out leaves its resolver thread behind until the system resolver gives up on its own. With the
   resolver's default settings (5 s a try, 2 tries), 30 timed-out requests of each kind, made back to back with no
   pause at all (denser than any pace the device keeps: its status back-off starts at 10 s and its views back-off
   at 60 s), never leave more than THREAD_CEILING threads beside the program's own, all of them gone once the
   resolver gives up, and the resident memory does not grow from one third of the run to the next.

Controlling name resolution needs root: the test writes its own resolv.conf and nsswitch.conf, only inside a
container (it checks for one) or inside a mount namespace of its own (`unshare -m`, through `sudo -n` when it is not
root). Where it can do neither, or on a system other than Linux, it says SKIPPED on one line and changes nothing;
with SG_SILENT_LOOKUP_REQUIRED=1 (CI) that line says FAIL and the test fails.
"""
import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rotation_app_test as rot  # noqa: E402  (the stand-in hub and the display under test)

NAME = "hub.example.com"
SERVER = "127.0.0.77"
FLAG = "SG_SILENT_LOOKUP_PRIVATE"
# What the board's requests promise: the status request's connect limit (the name lookup is part of connecting) and
# the views request's whole-exchange limit (hub.c).
STATUS_CONNECT_S = 10.0
VIEWS_LIMIT_S = 5.0
# A loaded runner may be late in starting a thread or reading a clock: every bound below allows this much.
MARGIN_S = 2.0
# Threads that may stand beside the program's own while lookups are left behind, with the default resolver settings.
THREAD_CEILING = 2
# How much the resident memory may differ from one third of the run to the next (allocator noise, not growth).
RSS_SLACK_KB = 256
failures = 0


def check(what, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


def skipped(why):
    """Said on one line. Where the test must run (SG_SILENT_LOOKUP_REQUIRED=1, as in CI), not running is a failure."""
    required = os.environ.get("SG_SILENT_LOOKUP_REQUIRED") == "1"
    print("%s silent_lookup_test.py: %s; the silent name lookup was NOT tested here" % ("FAIL" if required else "SKIPPED", why))
    sys.stdout.flush()
    return 1 if required else 0


class NameServer:
    """Answers NAME with 127.0.0.1 (A) or nothing (AAAA) while `answering`; otherwise reads and drops every query."""

    def __init__(self):
        self.answering = True
        self.queries = []  # (time, name, type)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind((SERVER, 53))
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self):
        while True:
            data, peer = self.sock.recvfrom(4096)
            try:
                labels, at = [], 12
                while data[at]:
                    labels.append(data[at + 1:at + 1 + data[at]].decode("ascii", "replace"))
                    at += 1 + data[at]
                qtype = struct.unpack(">H", data[at + 1:at + 3])[0]
                question = data[12:at + 5]
            except (IndexError, struct.error):
                continue
            name = ".".join(labels).lower()
            self.queries.append((time.monotonic(), name, qtype))
            if not self.answering:
                continue
            known = name == NAME
            answer = b""
            if known and qtype == 1:
                answer = b"\xc0\x0c" + struct.pack(">HHIH", 1, 1, 0, 4) + socket.inet_aton("127.0.0.1")
            flags = 0x8180 if known else 0x8183  # a response, recursion available; NXDOMAIN for any other name
            header = data[:2] + struct.pack(">HHHHH", flags, 1, 1 if answer else 0, 0, 0)
            self.sock.sendto(header + question + answer, peer)


def resolver(options):
    return "nameserver %s\n%s" % (SERVER, ("options %s\n" % options) if options else "")


class Files:
    """resolv.conf and nsswitch.conf of the test's own, written in place: a bind mount, or a container's own file."""

    def __init__(self, contained):
        self.contained = contained
        self.saved = {}
        self.dir = tempfile.mkdtemp(prefix="sg-dns-")
        self.paths = {"/etc/resolv.conf": os.path.join(self.dir, "resolv.conf"), "/etc/nsswitch.conf": os.path.join(self.dir, "nsswitch.conf")}
        for real, own in self.paths.items():
            with open(own, "w") as f:
                f.write("")
            if contained:
                with open(real) as f:
                    self.saved[real] = f.read()
            else:
                subprocess.run(["mount", "--bind", own, real], check=True)
        self.write("/etc/nsswitch.conf", "hosts: files dns\n")

    def write(self, real, text):
        for path in ([real] if self.contained else []) + [self.paths[real]]:
            with open(path, "w") as f:  # in place: the same file, so a bind mount shows it
                f.write(text)

    def restore(self):
        for real, text in self.saved.items():
            with open(real, "w") as f:
                f.write(text)


def certificates(home):
    """A certificate for NAME, made before the stand-in hub would make one for 127.0.0.1 only."""
    run = lambda *a: subprocess.run(["openssl"] + list(a), check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    ca_key, ca, key, cert = (os.path.join(home, n) for n in ("ca.key", "ca.pem", "hub.key", "hub.pem"))
    run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", ca_key, "-out", ca, "-days", "2", "-subj", "/CN=test ca")
    run("req", "-new", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", os.path.join(home, "hub.csr"), "-subj", "/CN=" + NAME)
    with open(os.path.join(home, "ext"), "w") as f:
        f.write("subjectAltName=DNS:%s,IP:127.0.0.1\n" % NAME)
    run("x509", "-req", "-in", os.path.join(home, "hub.csr"), "-CA", ca, "-CAkey", ca_key, "-CAcreateserial", "-out", cert,
        "-days", "2", "-extfile", os.path.join(home, "ext"))
    return ca


class Probe:
    """hub_probe, with its threads and resident memory sampled ten times a second."""

    def __init__(self, build, origin, ca, sequence, idle_s):
        self.proc = subprocess.Popen([os.path.join(build, "hub_probe"), origin, ca, sequence, str(idle_s)], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        self.samples = []  # (time, threads, rss kB)
        self.lines = []  # (time, line)
        self.base = None

    def _sample(self):
        try:
            threads = len(os.listdir("/proc/%d/task" % self.proc.pid))
            with open("/proc/%d/status" % self.proc.pid) as f:
                rss = int(re.search(r"VmRSS:\s+(\d+)", f.read()).group(1))
        except (OSError, AttributeError):
            return None
        return threads, rss

    def run(self):
        stop = threading.Event()

        def sampler():
            while not stop.is_set():
                s = self._sample()
                if s:
                    self.samples.append((time.monotonic(),) + s)
                time.sleep(0.1)

        if self.proc.stdout.readline().strip() != "ready":
            return False
        time.sleep(0.3)
        self.base = self._sample()
        threading.Thread(target=sampler, daemon=True).start()
        self.proc.stdin.write("go\n")
        self.proc.stdin.flush()
        for line in self.proc.stdout:
            self.lines.append((time.monotonic(), line.strip()))
            if line.strip() == "idle":
                break
        self.end = self._sample()
        stop.set()
        self.proc.stdin.close()
        self.proc.wait(timeout=10)
        return True

    def requests(self):
        out = []
        for at, line in self.lines:
            parts = line.split()
            if len(parts) == 4 and parts[0] in "sv":
                out.append((at, parts[0], int(parts[1]), int(parts[2]), float(parts[3])))
        return out

    def rss_at(self, when):
        """The resident memory sampled nearest after `when`."""
        later = [rss for at, _, rss in self.samples if at >= when]
        return later[0] if later else None


def part_bounds(build, files, origin, ca, dns):
    """1. Each request ends at its own limit, timed on the device's side, while the lookup is never answered."""
    files.write("/etc/resolv.conf", resolver("timeout:30 attempts:1"))
    dns.answering = False
    p = Probe(build, origin, ca, "svsv", 1)
    check("the probe ran", p.run())
    took = p.requests()
    status = [r[4] for r in took if r[1] == "s"]
    views = [r[4] for r in took if r[1] == "v"]
    check("the lookups went to the test's name server (%d queries)" % len(dns.queries), any(q[1] == NAME for q in dns.queries))
    check("a status request with a silent lookup ends at its connect limit of %.0f s, %.0f s margin (%s)" % (STATUS_CONNECT_S, MARGIN_S, status),
          len(status) == 2 and all(STATUS_CONNECT_S - 1.0 <= t <= STATUS_CONNECT_S + MARGIN_S for t in status))
    check("a views request with a silent lookup ends at its limit of %.0f s, %.0f s margin (%s)" % (VIEWS_LIMIT_S, MARGIN_S, views),
          len(views) == 2 and all(VIEWS_LIMIT_S - 1.0 <= t <= VIEWS_LIMIT_S + MARGIN_S for t in views))
    check("and each ends as no answer", all(r[2] != 0 and r[3] == 0 for r in took if r[1] == "s") and all(r[3] == 0 for r in took if r[1] == "v"))


def part_display(build, home, files, dns, ca, b):
    """2. The display: a status read whose lookup is never answered does not hold the next one up."""
    files.write("/etc/resolv.conf", resolver("timeout:30 attempts:1"))
    dns.answering = True
    hub = rot.Hub(home, pace=7, views=lambda n: ("body", b["three"]))
    hub.origin = "https://%s:%d" % (NAME, hub.server.server_address[1])
    d = rot.Display(build, hub, home)
    try:
        at, _ = d.until("status", 20)
        check("the display reads its status by name", at is not None)
        if at is None:
            print("".join(d.err[-20:]))
            return
        dns.answering = False
        silenced = time.monotonic()
        failed = lambda: [t for t, line in list(d.err_at) if t > silenced and "GET /api/ops/devices/status: network 0" in line]
        check("a status read fails while the name is not answered", rot.wait_for(lambda: failed(), 40))
        if not failed():
            return
        ended = failed()[0]
        dns.answering = True
        asked = lambda: [t for t, _ in list(hub.status_asked) if t > ended]
        # The status back-off after one failure is 10 s and up to a quarter more; a views request may stand first
        # for its 5 s.
        bound = 10.0 * 1.25 + VIEWS_LIMIT_S + MARGIN_S
        check("the next status request reaches the hub within %.1f s of the failed one's end (back-off, a views request, margin)" % bound,
              rot.wait_for(lambda: asked(), bound) and asked()[0] - ended <= bound)
    finally:
        d.close()
        hub.close()


def part_threads(build, files, origin, ca, dns):
    """3. Resolver threads left behind are bounded and go; memory does not grow."""
    files.write("/etc/resolv.conf", resolver(""))  # the defaults: 5 s a try, 2 tries
    dns.answering = False
    p = Probe(build, origin, ca, "sv" * 30, 13)
    check("the probe ran 60 requests", p.run() and len(p.requests()) == 60)
    if not p.base or not p.samples:
        check("threads could be read", False)
        return
    base = p.base[0]
    most = max(threads for _, threads, _ in p.samples)
    check("at most %d threads beside the program's %d while lookups are left behind (most seen: %d)" % (THREAD_CEILING, base, most),
          most <= base + THREAD_CEILING)
    check("all gone once the resolver gives up (%d at the end)" % p.end[0], p.end[0] == base)
    took = p.requests()
    thirds = [took[19][0], took[39][0], took[59][0]]
    rss = [p.rss_at(t) for t in thirds]
    check("resident memory after 20, 40 and 60 requests does not grow beyond %d kB of noise (%s kB)" % (RSS_SLACK_KB, rss),
          None not in rss and rss[2] <= rss[0] + RSS_SLACK_KB and rss[1] <= rss[0] + RSS_SLACK_KB)


def private_files():
    """Where this process may write the resolver's files: "container", "namespace", or None and why not."""
    if os.environ.get(FLAG) == "1":
        return "namespace", None
    if os.geteuid() == 0 and (os.path.exists("/.dockerenv") or os.path.exists("/run/.containerenv")):
        return "container", None
    return None, "needs root in a container, or a mount namespace of its own"


def main():
    if len(sys.argv) != 2:
        print("usage: silent_lookup_test.py path/to/build")
        return 2
    if not sys.platform.startswith("linux"):
        return skipped("the resolver it controls is the Linux C library's, and this is " + sys.platform)
    build = os.path.abspath(sys.argv[1])
    where, why = private_files()
    if where is None:
        # A mount namespace of its own, so that the files it writes are seen by nothing else on the machine.
        here = os.path.abspath(__file__)
        prefix = [] if os.geteuid() == 0 else ["sudo", "-n"]
        if prefix and subprocess.run(["sudo", "-n", "true"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode != 0:
            return skipped(why + "; sudo asks for a password")
        try:
            return subprocess.run(prefix + ["env", FLAG + "=1", "unshare", "-m", "--propagation", "private", sys.executable, here, build]).returncode
        except OSError as e:
            return skipped(why + "; unshare could not run (%s)" % e)
    files = Files(where == "container")
    home = tempfile.mkdtemp(prefix="sg-dns-", dir="/tmp")
    dns = None
    try:
        dns = NameServer()
        ca = certificates(home)
        origin = "https://%s:9" % NAME  # nothing is reached: the lookup never comes back
        b = rot.vector_bodies()
        part_bounds(build, files, origin, ca, dns)
        part_display(build, home, files, dns, ca, b)
        part_threads(build, files, origin, ca, dns)
    finally:
        files.restore()
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
