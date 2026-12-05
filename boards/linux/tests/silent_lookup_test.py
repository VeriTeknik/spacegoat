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
# Three name servers for the part that keeps lookups out for longer than it runs: the resolver tries each in turn.
SERVERS = ("127.0.0.77", "127.0.0.78", "127.0.0.79")
FLAG = "SG_SILENT_LOOKUP_PRIVATE"
# What the board's requests promise: the status request's connect limit (the name lookup is part of connecting) and
# the views request's whole-exchange limit (hub.c).
STATUS_CONNECT_S = 10.0
VIEWS_LIMIT_S = 5.0
# A loaded runner may be late in starting a thread or reading a clock: every bound below allows this much.
MARGIN_S = 2.0
# Threads seen beside the program's own while lookups are left behind, with the default resolver settings: a
# measurement, asserted so that a change is noticed; the hard ceiling is LEFTOVER_MAX.
THREAD_CEILING = 2
# The board's hard ceiling (hub.h, SG_RESOLVER_LEFTOVER_MAX): with this many left over, no request is made.
LEFTOVER_MAX = 4
# How fast a request refused for that returns: it sends nothing.
REFUSED_S = 0.05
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
        for address in SERVERS:
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            sock.bind((address, 53))
            threading.Thread(target=self._serve, args=(sock,), daemon=True).start()

    def asked(self, since, until):
        """How many queries for NAME came in between the two times."""
        return sum(1 for at, name, _ in list(self.queries) if name == NAME and since <= at <= until)

    def _serve(self, sock):
        while True:
            data, peer = sock.recvfrom(4096)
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
            sock.sendto(header + question + answer, peer)


def resolver(options, servers=(SERVER,)):
    return "".join("nameserver %s\n" % a for a in servers) + (("options %s\n" % options) if options else "")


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
    """hub_probe, one request at a time on command, with its threads and resident memory sampled ten times a second."""

    def __init__(self, build, origin, ca):
        self.proc = subprocess.Popen([os.path.join(build, "hub_probe"), origin, ca], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True)
        self.samples = []  # (time, threads, rss kB)
        self.done = []  # (start, end, kind, transport, http status, seconds)
        self.err = []
        threading.Thread(target=lambda: self.err.extend(self.proc.stderr), daemon=True).start()
        self.ready = self.proc.stdout.readline().strip() == "ready"
        time.sleep(0.3)
        self.base = self.sample()
        self.stop = threading.Event()
        threading.Thread(target=self._sampler, daemon=True).start()

    def sample(self):
        try:
            threads = len(os.listdir("/proc/%d/task" % self.proc.pid))
            with open("/proc/%d/status" % self.proc.pid) as f:
                rss = int(re.search(r"VmRSS:\s+(\d+)", f.read()).group(1))
        except (OSError, AttributeError):
            return None
        return threads, rss

    def _sampler(self):
        while not self.stop.is_set():
            s = self.sample()
            if s:
                self.samples.append((time.monotonic(),) + s)
            time.sleep(0.1)

    def ask(self, kind):
        start = time.monotonic()
        self.proc.stdin.write(kind + "\n")
        self.proc.stdin.flush()
        parts = self.proc.stdout.readline().split()
        record = (start, time.monotonic(), parts[0], int(parts[1]), int(parts[2]), float(parts[3])) if len(parts) == 4 else None
        if record:
            self.done.append(record)
        return record

    def most(self):
        return max([threads for _, threads, _ in self.samples] + [self.base[0]])

    def settle(self, seconds):
        """Waits until the threads are back to the count at rest; their count then."""
        rot.wait_for(lambda: (self.sample() or (0,))[0] == self.base[0], seconds)
        return (self.sample() or (-1,))[0]

    def rss_at(self, when):
        """The resident memory sampled nearest after `when`."""
        later = [rss for at, _, rss in self.samples if at >= when]
        return later[0] if later else None

    def close(self):
        self.stop.set()
        self.proc.stdin.close()
        self.proc.wait(timeout=10)


def part_bounds(build, files, origin, ca, dns):
    """1. Each request ends at its own limit, timed on the device's side, while the lookup is never answered."""
    files.write("/etc/resolv.conf", resolver("timeout:30 attempts:1"))
    dns.answering = False
    p = Probe(build, origin, ca)
    took = [p.ask(k) for k in "svsv"] if p.ready else []
    p.close()
    check("the probe ran", p.ready and None not in took)
    took = [r for r in took if r]
    status = [r[5] for r in took if r[2] == "s"]
    views = [r[5] for r in took if r[2] == "v"]
    check("the lookups went to the test's name server (%d queries)" % len(dns.queries), any(q[1] == NAME for q in dns.queries))
    check("a status request with a silent lookup ends at its connect limit of %.0f s, %.0f s margin (%s)" % (STATUS_CONNECT_S, MARGIN_S, status),
          len(status) == 2 and all(STATUS_CONNECT_S - 1.0 <= t <= STATUS_CONNECT_S + MARGIN_S for t in status))
    check("a views request with a silent lookup ends at its limit of %.0f s, %.0f s margin (%s)" % (VIEWS_LIMIT_S, MARGIN_S, views),
          len(views) == 2 and all(VIEWS_LIMIT_S - 1.0 <= t <= VIEWS_LIMIT_S + MARGIN_S for t in views))
    check("and each ends as no answer", all(r[3] != 0 and r[4] == 0 for r in took if r[2] == "s") and all(r[4] == 0 for r in took if r[2] == "v"))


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
    """3. With the resolver's defaults, the resolver threads left behind stay few and go; memory does not grow."""
    files.write("/etc/resolv.conf", resolver(""))  # the defaults: 5 s a try, 2 tries
    dns.answering = False
    p = Probe(build, origin, ca)
    took = [p.ask(k) for k in "sv" * 30] if p.ready else []
    end = p.settle(15)
    p.close()
    check("the probe ran 60 requests", p.ready and len(took) == 60 and None not in took)
    if not p.base or not p.samples or len(took) != 60 or None in took:
        return
    # Each of the 60 was a lookup that timed out: it asked the name server, and lasted its limit, not an instant.
    window = {"s": STATUS_CONNECT_S, "v": VIEWS_LIMIT_S}
    off = [(i, r[2], round(r[5], 2)) for i, r in enumerate(took) if not window[r[2]] - 1.0 <= r[5] <= window[r[2]] + MARGIN_S]
    check("every request lasted its own limit, within 1 s under and %.0f s over (off: %s)" % (MARGIN_S, off), not off)
    unasked = [i for i, r in enumerate(took) if dns.asked(r[0], r[1]) == 0]
    check("and every one asked the test's name server (none did not: %s)" % unasked, not unasked)
    base = p.base[0]
    check("at most %d threads beside the program's %d while lookups are left behind (most seen: %d)" % (THREAD_CEILING, base, p.most()),
          p.most() <= base + THREAD_CEILING)
    check("all gone once the resolver gives up (%d at the end)" % end, end == base)
    rss = [p.rss_at(took[i][1]) for i in (19, 39, 59)]
    check("resident memory after 20, 40 and 60 requests does not grow beyond %d kB of noise (%s kB)" % (RSS_SLACK_KB, rss),
          None not in rss and rss[2] <= rss[0] + RSS_SLACK_KB and rss[1] <= rss[0] + RSS_SLACK_KB)


def part_guard(build, home, files, dns, ca):
    """4. A resolver that keeps its lookups out for longer than the test runs: requests made at the device's pace
    leave lookups behind until SG_RESOLVER_LEFTOVER_MAX are out; then no request is made, each ends at once, and the
    threads never pass that ceiling. When the name is answered again the lookups end, and requests are made again."""
    # Each lookup tries three servers, 30 s each, five times: over seven minutes, longer than this part.
    files.write("/etc/resolv.conf", resolver("timeout:30 attempts:5", SERVERS))
    dns.answering = False
    hub = rot.Hub(home, pace=7)
    hub.public_key = rot.public_key_of(bytes([7]) * 32)  # hub_probe's key
    origin = "https://%s:%d" % (NAME, hub.server.server_address[1])
    p = Probe(build, origin, ca)
    try:
        if not p.ready:
            check("the probe ran", False)
            return
        base = p.base[0]
        # The status back-off after each failure (10, 20, 40 s) with a views request in one of its waits.
        made = []
        for kind, pause in (("s", 10), ("v", 0), ("s", 20), ("s", 40), ("s", 0), ("v", 0)):
            made.append(p.ask(kind))
            time.sleep(pause)
        refused = [r for r in made if r and r[5] < REFUSED_S]
        first = next((i for i, r in enumerate(made) if r and r[5] < REFUSED_S), None)
        check("lookups left behind until %d are out, then no request is made (the %s of %d requests)"
              % (LEFTOVER_MAX, "%s" % (first + 1 if first is not None else "none"), len(made)), first == LEFTOVER_MAX)
        check("a refused request ends within %.0f ms, as no answer (%s)" % (REFUSED_S * 1000, [round(r[5], 3) for r in refused]),
              refused and all(r[4] == 0 and (r[3] != 0 or r[2] == "v") for r in refused))
        check("and sends nothing: no lookup while it was made", refused and all(dns.asked(r[0], r[1]) == 0 for r in refused))
        check("threads never above %d beside the program's %d (most seen: %d)" % (LEFTOVER_MAX, base, p.most()), p.most() <= base + LEFTOVER_MAX)
        # The name is answered again: the lookups left behind get their answer at their next try and end.
        dns.answering = True
        resumed = None
        deadline = time.monotonic() + 75
        while time.monotonic() < deadline and resumed is None:
            r = p.ask("s")
            if r and r[4] == 200:
                resumed = r
            else:
                time.sleep(5)
        check("once the lookups end, requests are made again: a status read answered 200", resumed is not None)
        check("the threads are back to the program's own", p.settle(15) == base)
        said = [line.strip() for line in p.err if "name lookups" in line]
        check("said once when it began and once when it ended (%s)" % said,
              len(said) == 2 and "no request is made" in said[0] and "made again" in said[1])
    finally:
        p.close()
        hub.close()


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
        part_guard(build, home, files, dns, ca)
    finally:
        files.restore()
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
