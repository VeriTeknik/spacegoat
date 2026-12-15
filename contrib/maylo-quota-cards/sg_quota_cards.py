#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""sg-quota-cards: model quotas from a Maylo quota feed, shown as SpaceGoat cards.

Reads the neutral feed of Maylo Quota Dial (GET /v1/quota, version 1, MIT,
https://github.com/ugurozer84/maylo-quota-dial, docs/protocol.md) and sends one card per provider, and one for the
server when the feed has it, to a display device (spec/device.md, sections 9 and 10.6). It takes no code from Maylo,
only the shape of the feed.

Cards go either to the card service on this machine (section 9.4, a local socket) or to a device's network door
(section 9.5, signed requests). Of the device only the `lang` line of its configuration is read, on the same machine;
nothing of its company or its status. The feed and the card service are the only two things this program talks to.

Python 3.10 or later, standard library only. Run it with `python3 -I`.
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import http.client
import json
import os
import re
import socket
import stat
import sys
import threading
import time
import urllib.parse
from contextlib import contextmanager
from dataclasses import dataclass

PROVIDERS = (("gemini", "Gemini"), ("claude", "Claude"), ("openai", "OpenAI"))
SERVER_ID = "quota-server"
FEED_MAX_BYTES = 2400
CARD_MAX_BYTES = 1024
DEFAULT_TTL_S = 120
DEFAULT_INTERVAL_S = 30
# The most one cycle can take, held by a deadline (`Deadline`): the feed's 10 s, then 5 s for each of the 4 cards. A card
# is sent again at most interval + this after the one before it, which must still be within its time.
FEED_DEADLINE_S = 10
CYCLE_MARGIN_S = FEED_DEADLINE_S + 5 * 4
CONFIG_MAX = 4096  # boards/linux/src/config.h SG_CONFIG_MAX: a larger file is not read at all
CONFIG_LINE_MAX = 1023  # boards/linux/src/config.c: a longer line is dropped whole
SERVER_MAX_AGE_S = 600
DEFAULT_SOCKET = "/run/spacegoat/cards.sock"
DEFAULT_PORT = 8765
DISPLAY_CONF = "/etc/spacegoat/display.conf"
DEFAULT_LANG = "tr"  # the display device's own default (boards/linux/src/config.c)

TEXT = {
    "en": {
        "used_line": "*{used}%* of {label} used",
        "left_label": "{label} left",
        "left_value": "{left}%",
        "resets": "Resets in {when}.",
        "demo": "Demo data.",
        "server": "Server",
        "server_status": {"ok": "Running", "degraded": "*Degraded*", "offline": "*Offline*", "unknown": "Unknown"},
        "site_down": "The site does not answer.",
        "uptime": "up",
        "days": "{n}d", "hours": "{n}h", "minutes": "{n}m",
    },
    "tr": {
        "used_line": "{label} kotasında *%{used}* kullanıldı",
        "left_label": "{label} kalan",
        "left_value": "%{left}",
        "resets": "{when} sonra sıfırlanır.",
        "demo": "Örnek veri.",
        "server": "Sunucu",
        "server_status": {"ok": "Çalışıyor", "degraded": "*Bozuk*", "offline": "*Kapalı*", "unknown": "Bilinmiyor"},
        "site_down": "Site cevap vermiyor.",
        "uptime": "açık",
        "days": "{n} gün", "hours": "{n} sa", "minutes": "{n} dk",
    },
}


class FeedError(Exception):
    """The feed could not be read, or is not a version 1 feed. Nothing is sent for it."""


class CardRefused(Exception):
    """A card body this program built breaks a rule of spec/device.md 9.1 or 10.6 (a bug here, never sent)."""


# --- The feed -------------------------------------------------------------------------------------------------

# Printable ASCII without `*`: an asterisk in a label would open an emphasis mark in the line (10.1).
LABEL_RE = re.compile(r"[\x21-\x29\x2b-\x7e]{1,11}")
EPOCH_MAX = 2**53  # a time past this is not one; bounding it keeps float arithmetic from overflowing


def _whole(value: object, low: int, high: int | None = None) -> bool:
    return type(value) is int and value >= low and (high is None or value <= high)


def read_window(raw: object) -> dict | None:
    """One quota window of the feed, or None when it is unknown or not as the feed says it is."""
    if not isinstance(raw, dict) or not raw:
        return None
    remaining, label, reset_in = raw.get("remaining"), raw.get("label"), raw.get("resetIn", 0)
    if not _whole(remaining, 0, 100) or not isinstance(label, str) or not LABEL_RE.fullmatch(label):
        return None
    if not _whole(reset_in, 0):
        reset_in = 0
    return {"remaining": remaining, "label": label, "reset_in": reset_in}


def parse_feed(body: bytes) -> dict:
    if len(body) > FEED_MAX_BYTES:
        raise FeedError("the feed is larger than 2400 bytes")
    try:
        feed = json.loads(body.decode("utf-8"))
    except (UnicodeDecodeError, ValueError) as exc:
        raise FeedError("the feed is not JSON") from exc
    if not isinstance(feed, dict) or feed.get("version") != 1 or type(feed.get("version")) is not int:
        raise FeedError("the feed is not version 1")
    return feed


# --- Cards ----------------------------------------------------------------------------------------------------

def _span(seconds: int, t: dict, parts: int = 2) -> str:
    """A time span in its largest one or two units, rounded up to the minute: "2h 10m", "3d 4h", "5m"."""
    minutes = max(1, (seconds + 59) // 60)
    days, rest = divmod(minutes, 24 * 60)
    hours, mins = divmod(rest, 60)
    if days:
        units = [("days", days), ("hours", hours)]
    elif hours:
        units = [("hours", hours), ("minutes", mins)]
    else:
        units = [("minutes", mins)]
    return " ".join(t[k].format(n=n) for k, n in units[:parts] if n)


def _fit(text: str, short: str, limit: int) -> str:
    """`text` when it fits in `limit` code points, else `short` (a feed label, at most 11)."""
    return text if len(text) <= limit else short


def provider_card(name: str, windows: list[dict], demo: bool, lang: str, ttl_s: int) -> dict | None:
    """The card of one provider: its first known window as a ring of the part used, both windows as figures."""
    if not windows:
        return None
    t = TEXT[lang]
    first = windows[0]
    used = 100 - first["remaining"]
    more = []
    if demo:
        more.append(t["demo"])
    if first["reset_in"]:
        more.append(t["resets"].format(when=_span(first["reset_in"], t)))
    body = {
        "eyebrow": name,
        "line": t["used_line"].format(used=used, label=first["label"]),
        "more": " ".join(more),
        "figures": [{"value": t["left_value"].format(left=w["remaining"]), "label": _fit(t["left_label"].format(label=w["label"]), w["label"], 12)}
                    for w in windows],
        "shape": {"kind": "ring", "fill": used},
        "ttl_s": ttl_s,
    }
    return body


def server_card(raw: object, now: float, demo: bool, lang: str, ttl_s: int) -> dict | None:
    """The server's card, or None when the feed has none or its reading is older than 10 minutes."""
    if not isinstance(raw, dict):
        return None
    status, updated_at = raw.get("status"), raw.get("updatedAt")
    if status not in ("ok", "degraded", "offline", "unknown") or not _whole(updated_at, 0, EPOCH_MAX):
        return None
    if now - updated_at > SERVER_MAX_AGE_S or updated_at - now > SERVER_MAX_AGE_S:
        return None
    t = TEXT[lang]
    bodies = [{"name": name, "fill": raw[key], "size": 1}
              for key, name in (("cpuPct", "CPU"), ("ramPct", "RAM"), ("diskPct", "Disk")) if _whole(raw.get(key), 0, 100)]
    more = []
    if demo:
        more.append(t["demo"])
    if raw.get("siteUp") is False:
        more.append(t["site_down"])
    figures = []
    if _whole(raw.get("uptimeSec"), 0):
        uptime = _span(raw["uptimeSec"], t, parts=1)
        if len(uptime) <= 8:
            figures.append({"value": uptime, "label": t["uptime"]})
    return {
        "eyebrow": t["server"],
        "line": t["server_status"][status],
        "more": " ".join(more),
        "figures": figures,
        "shape": {"kind": "bodies", "bodies": bodies} if bodies else {"kind": "horizon"},
        "ttl_s": ttl_s,
    }


def cards_from_feed(feed: dict, now: float, lang: str = DEFAULT_LANG, ttl_s: int = DEFAULT_TTL_S) -> dict[str, dict | None]:
    """Every card id this program owns, with its body, or None where the card is to be cleared."""
    demo = feed.get("demo") is True
    cards: dict[str, dict | None] = {}
    for key, name in PROVIDERS:
        raw = feed.get(key)
        windows = []
        if isinstance(raw, dict):
            windows = [w for w in (read_window(raw.get("first")), read_window(raw.get("second"))) if w]
        cards[f"quota-{key}"] = provider_card(name, windows, demo, lang, ttl_s)
    cards[SERVER_ID] = server_card(feed.get("server"), now, demo, lang, ttl_s)
    return cards


def encode_card(body: dict) -> bytes:
    data = json.dumps(body, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    problem = card_problem(data)
    if problem:
        raise CardRefused(problem)
    return data


# --- The rules of a card body (spec/device.md 9.1, 10.1, 10.2, 10.6) --------------------------------------------

FIRST = {"title", "value", "note", "bar"}
SECOND = {"eyebrow", "line", "more", "figures", "shape"}
SHAPE_FIELDS = {
    "bodies": {"bodies"}, "stream": {"fill", "peak"}, "ring": {"fill"}, "constellation": {"nodes"},
    "horizon": set(), "row": {"steps"},
}


def _text(value: object, low: int, high: int) -> bool:
    return isinstance(value, str) and low <= len(value) <= high and not any(ord(c) < 0x20 for c in value)


def _line_ok(line: object) -> bool:
    if not isinstance(line, str) or any(ord(c) < 0x20 for c in line):
        return False
    marks = line.count("*")
    if marks == 2:
        inner = line.split("*")[1]
        if not inner.strip(" "):
            return False
    elif marks != 0:
        return False
    return 1 <= len(line) - marks <= 48


def _no_dupes(pairs):
    keys = [k for k, _ in pairs]
    if len(keys) != len(set(keys)):
        raise ValueError("a field twice")
    return dict(pairs)


def _shape_problem(shape: object) -> str | None:
    if not isinstance(shape, dict) or "kind" not in shape:
        return "shape"
    kind = shape["kind"]
    if kind not in SHAPE_FIELDS:
        return "shape kind"
    if set(shape) - {"kind"} != SHAPE_FIELDS[kind]:
        return "shape fields"
    if kind in ("ring", "stream") and not _whole(shape["fill"], 0, 100):
        return "fill"
    if kind == "stream" and not _whole(shape["peak"], 0, 100):
        return "peak"
    if kind == "bodies":
        items = shape["bodies"]
        if not isinstance(items, list) or not 1 <= len(items) <= 6:
            return "bodies"
        for b in items:
            if not (isinstance(b, dict) and set(b) == {"name", "fill", "size"} and _text(b["name"], 1, 16)
                    and _whole(b["fill"], 0, 100) and _whole(b["size"], 1, 3)):
                return "a body"
    if kind == "constellation":
        nodes = shape["nodes"]
        if not isinstance(nodes, list) or not 2 <= len(nodes) <= 7:
            return "nodes"
        for n in nodes:
            if not (isinstance(n, dict) and set(n) == {"name", "count"} and _text(n["name"], 1, 12)
                    and _whole(n["count"], 0, 999)):
                return "a node"
    if kind == "row":
        steps = shape["steps"]
        if not isinstance(steps, list) or not 1 <= len(steps) <= 9:
            return "steps"
        if not all(isinstance(s, dict) and set(s) == {"ok"} and type(s["ok"]) is bool for s in steps):
            return "a step"
    return None


def card_problem(data: bytes) -> str | None:
    """None when `data` is a card body a device takes; otherwise what is wrong with it."""
    if len(data) > CARD_MAX_BYTES:
        return "over 1024 bytes"
    try:
        body = json.loads(data.decode("utf-8"), object_pairs_hook=_no_dupes)
    except (UnicodeDecodeError, ValueError):
        return "not one JSON object of unique fields"
    if not isinstance(body, dict):
        return "not an object"
    fields = set(body) - {"ttl_s"}
    if fields & FIRST and fields & SECOND:
        return "fields of both formats"
    if not fields & (FIRST | SECOND):
        return "fields of neither format"
    if not _whole(body.get("ttl_s"), 60, 86400):
        return "ttl_s"
    if fields & FIRST:
        if fields - FIRST:
            return "a field of no format"
        if not _text(body.get("title"), 1, 32) or not _text(body.get("value"), 1, 24):
            return "title or value"
        if "note" in body and not _text(body["note"], 0, 48):
            return "note"
        if body.get("bar") is not None and not _whole(body["bar"], 0, 100):
            return "bar"
        return None
    if fields - SECOND:
        return "a field of no format"
    if not _text(body.get("eyebrow"), 1, 32):
        return "eyebrow"
    if not _line_ok(body.get("line")):
        return "line"
    if "more" in body and not _text(body["more"], 0, 96):
        return "more"
    if "figures" in body:
        figures = body["figures"]
        if not isinstance(figures, list) or len(figures) > 3:
            return "figures"
        for f in figures:
            if not (isinstance(f, dict) and set(f) == {"value", "label"} and _text(f["value"], 1, 8)
                    and _text(f["label"], 1, 12)):
                return "a figure"
    if "shape" not in body:
        return "shape missing"
    return _shape_problem(body["shape"])


# --- The device's language -------------------------------------------------------------------------------------

def device_lang(path: str = DISPLAY_CONF) -> str:
    """The display's `lang`, read as the display reads it (boards/linux/src/config.c): `key = value` lines, spaces and
    tabs around both trimmed, `#` lines skipped, `en` or `tr` in any case, the last line wins, an unknown value leaves
    the line before standing, a line over 1023 bytes is dropped whole. Only that line is read. A file the display would
    not read (missing, over 4096 bytes, holding a byte 0) gives `tr`, the device's own default."""
    lang = DEFAULT_LANG
    try:
        with open(path, "rb") as f:
            data = f.read(CONFIG_MAX + 1)
    except OSError:
        return lang
    if len(data) > CONFIG_MAX or b"\0" in data:
        return lang
    for line in data.split(b"\n"):
        if len(line) > CONFIG_LINE_MAX:
            continue
        raw = line.decode("utf-8", "replace")
        if "=" not in raw or raw.strip(" \t\r").startswith("#"):
            continue
        key, _, value = raw.partition("=")
        if key.strip(" \t") == "lang":
            value = value.strip(" \t\r\n").lower()
            if value in TEXT:  # an unknown value is said by the display and changes nothing; the line before stands
                lang = value
    return lang


# --- The cycle's deadline ------------------------------------------------------------------------------------------

class Deadline:
    """One point in time a piece of work must end by. A socket timeout bounds one wait, not the work: an answer that
    comes a byte at a time never trips it. So each connection is cut when the deadline passes (`cut`), whatever it is
    waiting on, and the work fails like any other unreachable service."""

    def __init__(self, seconds: float, at: float | None = None):
        self.at = time.monotonic() + seconds if at is None else at
        self.passed = False

    def within(self, seconds: float) -> "Deadline":
        return Deadline(0, min(self.at, time.monotonic() + seconds))

    def over(self) -> bool:
        """Passed, by the timer or by the clock: a wait that ends on its own timeout may end just before the timer."""
        if time.monotonic() >= self.at - 0.05:
            self.passed = True
        return self.passed

    def remaining(self) -> float:
        left = self.at - time.monotonic()
        if left <= 0:
            self.passed = True
            raise TimeoutError("the deadline passed")
        return left

    @contextmanager
    def cut(self):
        """Gives `watch(sock)`: every socket watched is shut down when the deadline passes, whatever it waits on."""
        socks: list[socket.socket] = []
        lock = threading.Lock()

        def shut_one(sock: socket.socket) -> None:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

        def shut() -> None:
            with lock:
                self.passed = True
                for sock in socks:
                    shut_one(sock)

        def watch(sock: socket.socket) -> socket.socket:
            with lock:
                socks.append(sock)
                if self.passed:
                    shut_one(sock)
            return sock

        timer = threading.Timer(self.remaining(), shut)
        timer.daemon = True
        timer.start()
        try:
            yield watch
        finally:
            timer.cancel()


def _resolve(host: str, port: int, deadline: Deadline) -> list:
    """getaddrinfo cannot be stopped, so it runs aside and is waited on only until the deadline."""
    out: dict = {}

    def work() -> None:
        try:
            out["addrs"] = socket.getaddrinfo(host, port, type=socket.SOCK_STREAM)
        except OSError as exc:
            out["error"] = exc

    t = threading.Thread(target=work, daemon=True)
    t.start()
    t.join(deadline.remaining())
    if t.is_alive():
        deadline.passed = True
        raise TimeoutError(f"{host} was not resolved by the deadline")
    if "error" in out:
        raise out["error"]
    return out["addrs"]


def _connect_one(family: int, addr: tuple, timeout: float, watch) -> socket.socket:
    sock = watch(socket.socket(family, socket.SOCK_STREAM))
    try:
        sock.settimeout(timeout)
        sock.connect(addr)
        return sock
    except BaseException:
        sock.close()
        raise


def _open(host: str, port: int, per_try: float, deadline: Deadline, watch) -> socket.socket:
    """socket.create_connection with the deadline over all of it: the name, then each address for the time left."""
    last: OSError | None = None
    for family, _, _, _, addr in _resolve(host, port, deadline):
        try:
            return _connect_one(family, addr, min(per_try, deadline.remaining()), watch)
        except OSError as exc:
            last = exc
            if deadline.passed:
                break
    raise last or OSError(f"{host} has no address")


def _connect(conn: http.client.HTTPConnection, deadline: Deadline, watch) -> None:
    """Opens `conn` with every step under the deadline: the name, each address, and for https the TLS handshake. The TLS
    socket is made without its handshake and watched first: wrapping detaches the plain socket, which the deadline could
    then no longer cut."""
    per_try = conn.timeout if isinstance(conn.timeout, (int, float)) else 5.0
    sock = _open(conn.host, conn.port, per_try, deadline, watch)
    if isinstance(conn, http.client.HTTPSConnection):
        try:
            sock = watch(conn._context.wrap_socket(sock, server_hostname=conn.host, do_handshake_on_connect=False))
            sock.settimeout(min(per_try, deadline.remaining()))
            sock.do_handshake()
        except BaseException:
            sock.close()
            raise
    conn.sock = sock


# --- Sending --------------------------------------------------------------------------------------------------

class LocalSender:
    """The card service on this machine (spec/device.md 9.4): one line per card, one answer per line."""

    def __init__(self, path: str = DEFAULT_SOCKET, timeout: float = 5.0):
        self.path, self.timeout = path, timeout

    def send(self, changes: list[tuple[str, bytes | None]], deadline: Deadline | None = None) -> list[str]:
        deadline = deadline or Deadline(CYCLE_MARGIN_S)
        answers = []
        with deadline.cut() as watch, watch(socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)) as s:
            s.settimeout(min(self.timeout, deadline.remaining()))
            s.connect(self.path)
            reader = s.makefile("rb")
            for card_id, data in changes:
                line = f"set {card_id} ".encode() + data if data is not None else f"clear {card_id}".encode()
                s.sendall(line + b"\n")
                answer = reader.readline(64)
                if not answer.endswith(b"\n"):
                    raise ConnectionError("the card service closed the line" + (" at the deadline" if deadline.passed else ""))
                answers.append(answer.decode("ascii", "replace").strip())
        return answers


SENDER_RE = re.compile(r"[a-z0-9]{8}")


def read_secret(path: str) -> bytes:
    """The 16-byte secret a device showed: 32 hex digits, spaces and line breaks allowed, in a file only its owner reads."""
    _check_private(path)
    with open(path, encoding="ascii") as f:
        digits = "".join(f.read().split())
    if not re.fullmatch(r"[0-9a-fA-F]{32}", digits):
        raise ValueError(f"{path}: not 32 hex digits")
    return bytes.fromhex(digits)


def sign(secret: bytes, method: str, path: str, timestamp: str, body: bytes) -> str:
    """spec/device.md 9.5: HMAC-SHA256(secret, "sg-card/v1\\n" METHOD " " path "\\n" timestamp "\\n" sha256hex(body))."""
    message = f"sg-card/v1\n{method} {path}\n{timestamp}\n{hashlib.sha256(body).hexdigest()}".encode("ascii")
    return hmac.new(secret, message, hashlib.sha256).hexdigest()


class NetworkSender:
    """A device's network door (spec/device.md 9.5): one signed request per connection, answers without a body."""

    def __init__(self, host: str, port: int, sender: str, secret: bytes, timeout: float = 5.0):
        if not SENDER_RE.fullmatch(sender):
            raise ValueError("a sender name is 8 characters of a-z and 0-9")
        self.host, self.port, self.sender, self.secret, self.timeout = host, port, sender, secret, timeout
        self.last_ms = 0

    def _timestamp(self) -> str:
        # Every request's time is later than the one before: the device refuses an older or equal one.
        self.last_ms = max(int(time.time() * 1000), self.last_ms + 1)
        return str(self.last_ms)

    def send(self, changes: list[tuple[str, bytes | None]], deadline: Deadline | None = None) -> list[str]:
        deadline = deadline or Deadline(CYCLE_MARGIN_S)
        answers = []
        for card_id, data in changes:
            method, path, body = ("PUT", f"/cards/{card_id}", data) if data is not None else ("DELETE", f"/cards/{card_id}", b"")
            ts = self._timestamp()
            headers = {"X-SG-Sender": self.sender, "X-SG-Timestamp": ts, "X-SG-Signature": sign(self.secret, method, path, ts, body)}
            if method == "PUT":
                headers["Content-Length"] = str(len(body))
            conn = http.client.HTTPConnection(self.host, self.port, timeout=self.timeout)
            try:
                with deadline.cut() as watch:
                    _connect(conn, deadline, watch)
                    conn.putrequest(method, path, skip_host=False, skip_accept_encoding=True)
                    for k, v in headers.items():
                        conn.putheader(k, v)
                    conn.endheaders(body if body else None)
                    answers.append(str(conn.getresponse().status))
            finally:
                conn.close()
        return answers


# --- Reading the feed -------------------------------------------------------------------------------------------

def _check_private(path: str) -> None:
    st = os.stat(path)
    if stat.S_IMODE(st.st_mode) & 0o077:
        raise ValueError(f"{path} may be read by others; chmod 600 it")


def read_token(path: str) -> str:
    _check_private(path)
    with open(path, encoding="ascii") as f:
        token = f.read().strip()
    if not token or any(c.isspace() for c in token):
        raise ValueError(f"{path}: not one token")
    return token


def fetch_feed(url: str, token: str, timeout: float = 10.0, deadline: Deadline | None = None) -> dict:
    """The feed, read whole within `timeout` seconds (and the deadline, when one is given), however it trickles in."""
    deadline = (deadline or Deadline(timeout)).within(timeout)
    try:
        parts = urllib.parse.urlsplit(url)
        port = parts.port
    except ValueError as exc:
        raise FeedError("the feed address is http(s)://host[:port]/path") from exc
    if parts.scheme not in ("http", "https") or not parts.hostname or parts.query or parts.fragment:
        raise FeedError("the feed address is http(s)://host[:port]/path")
    conn_class = http.client.HTTPSConnection if parts.scheme == "https" else http.client.HTTPConnection
    conn = conn_class(parts.hostname, port, timeout=timeout)
    try:
        with deadline.cut() as watch:
            _connect(conn, deadline, watch)
            return _read_feed(conn, parts, token)
    except (FeedError, OSError, http.client.HTTPException, ValueError) as exc:
        # A feed cut at the deadline may look like a short or broken one: said as what it is.
        if deadline.over():
            raise FeedError(f"the feed was not read within {timeout:g} s") from exc
        if isinstance(exc, FeedError):
            raise
        raise FeedError(f"the feed cannot be reached ({type(exc).__name__})") from exc
    finally:
        conn.close()


def _read_feed(conn: http.client.HTTPConnection, parts: urllib.parse.SplitResult, token: str) -> dict:
    conn.request("GET", parts.path or "/v1/quota", headers={"Authorization": f"Bearer {token}", "Accept": "application/json"})
    resp = conn.getresponse()
    if resp.status != 200:
        raise FeedError(f"the feed answered {resp.status}")
    length = resp.getheader("Content-Length")
    if length is None or not length.isdigit() or int(length) > FEED_MAX_BYTES:
        raise FeedError("the feed has no Content-Length, or one over 2400")
    return parse_feed(resp.read(int(length) + 1))


# --- The loop ---------------------------------------------------------------------------------------------------

@dataclass
class State:
    shown: set[str]


def changes_for(cards: dict[str, dict | None], state: State) -> list[tuple[str, bytes | None]]:
    """Every card that has a body is sent again (that keeps it alive); a card shown before and empty now is cleared.
    `state` is only read here: `settle` records what the card service took."""
    out: list[tuple[str, bytes | None]] = []
    for card_id in sorted(cards):
        body = cards[card_id]
        data = None
        if body is not None:
            try:
                data = encode_card(body)
            except CardRefused as exc:
                # A body this program should never make: that one card is cleared, the others still go.
                print(f"sg-quota-cards: {card_id} not made ({exc})", file=sys.stderr)
        if data is not None:
            out.append((card_id, data))
        elif card_id in state.shown:
            out.append((card_id, None))
    return out


def settle(state: State, changes: list[tuple[str, bytes | None]], answers: list[str] | None) -> None:
    """Records what may be on the device now. Every card sent may be shown; a clear counts only once it was taken,
    so one that failed (or was never answered, `answers` None) is sent again next time."""
    answers = answers or []
    for i, (card_id, data) in enumerate(changes):
        taken = i < len(answers) and answers[i] in ("ok", "204")
        if data is not None:
            state.shown.add(card_id)
        elif taken:
            state.shown.discard(card_id)


def run_once(args, sender, state: State, token: str) -> int:
    deadline = Deadline(CYCLE_MARGIN_S)
    try:
        feed = fetch_feed(args.feed, token, FEED_DEADLINE_S, deadline)
    except FeedError as exc:
        # Nothing is sent: the cards on the device run out by their own time, and no old number stays on.
        print(f"sg-quota-cards: {exc}", file=sys.stderr)
        return 1
    changes = changes_for(cards_from_feed(feed, time.time(), args.lang, args.ttl), state)
    try:
        answers = sender.send(changes, deadline)
    except (OSError, http.client.HTTPException) as exc:
        settle(state, changes, None)
        print(f"sg-quota-cards: the card service cannot be reached ({type(exc).__name__})", file=sys.stderr)
        return 2
    settle(state, changes, answers)
    bad = [f"{cid}={a}" for (cid, _), a in zip(changes, answers) if a not in ("ok", "204")]
    if bad:
        print(f"sg-quota-cards: not taken: {' '.join(bad)}", file=sys.stderr)
        return 1
    return 0


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(prog="sg-quota-cards", description=__doc__.splitlines()[0])
    p.add_argument("--feed", required=True, help="the feed's address, e.g. http://192.168.1.10:8787/v1/quota")
    p.add_argument("--token-file", required=True, help="the feed's bearer token, in a file only you read")
    p.add_argument("--lang", choices=["auto", *sorted(TEXT)], default="auto",
                   help="the cards' language; auto (the default) follows the display's lang on this machine, "
                        "and is tr when sending to another device, as the device's own default")
    p.add_argument("--display-conf", default=DISPLAY_CONF, help=argparse.SUPPRESS)
    p.add_argument("--ttl", type=int, default=DEFAULT_TTL_S, help="seconds a card lives (60..86400)")
    p.add_argument("--interval", type=int, default=DEFAULT_INTERVAL_S, help="seconds between reads (at least 30)")
    p.add_argument("--once", action="store_true", help="read and send once, then exit")
    p.add_argument("--socket", default=DEFAULT_SOCKET, help="the card service's socket on this machine")
    p.add_argument("--to", help="HOST[:PORT] of a device's network door, instead of the socket")
    p.add_argument("--sender", help="the sender name the device made (with --to)")
    p.add_argument("--secret-file", help="the secret the device showed, in a file only you read (with --to)")
    args = p.parse_args(argv)
    if not 60 <= args.ttl <= 86400:
        p.error("--ttl is 60 to 86400")
    if args.interval < 30:
        p.error("--interval is at least 30")
    if args.interval + CYCLE_MARGIN_S > args.ttl:
        p.error(f"--ttl must be at least --interval + {CYCLE_MARGIN_S}, or a slow read lets the cards run out")
    try:
        token = read_token(args.token_file)
        if args.to:
            if not args.sender or not args.secret_file:
                p.error("--to needs --sender and --secret-file")
            host, _, port = args.to.rpartition(":") if ":" in args.to else (args.to, "", str(DEFAULT_PORT))
            sender = NetworkSender(host, int(port), args.sender, read_secret(args.secret_file))
        else:
            sender = LocalSender(args.socket)
    except (OSError, ValueError) as exc:
        print(f"sg-quota-cards: {exc}", file=sys.stderr)
        return 64
    if args.lang == "auto":
        args.lang = DEFAULT_LANG if args.to else device_lang(args.display_conf)
    state = State(shown=set())
    next_run = time.monotonic()
    while True:
        code = run_once(args, sender, state, token)
        if args.once:
            return code
        # The pace is kept from each start, not from each end: a slow feed does not stretch the gap past --ttl.
        next_run = max(next_run + args.interval, time.monotonic())
        time.sleep(max(0.0, next_run - time.monotonic()))


if __name__ == "__main__":
    sys.exit(main())
