#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The card service's network door, tried from outside: `cards_net_test.py path/to/sg-cards`.

Linux only (the service is). It starts the service in a directory of its own, plays the display on the display's
socket, and sends requests to 127.0.0.x:8765. The machine's clock has to be one the system calls synchronised:
the service believes no request otherwise, and this test says so instead of passing.
"""
import hashlib
import hmac
import os
import pwd
import socket
import subprocess
import sys
import tempfile
import threading
import time

PORT = 8765
failures = 0


def check(what, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


last_at = 0


def signed(secret, sender, method, card, body=b"", at_ms=None):
    global last_at
    if at_ms is None:
        # A sender's times only go up, and this test asks more than once in a millisecond.
        last_at = at_ms = max(int(time.time() * 1000), last_at + 1)
    at = str(at_ms)
    path = "/cards/" + card
    message = "sg-card/v1\n%s %s\n%s\n%s" % (method, path, at, hashlib.sha256(body).hexdigest())
    signature = hmac.new(secret, message.encode(), hashlib.sha256).hexdigest()
    head = "%s %s HTTP/1.1\r\nX-SG-Sender: %s\r\nX-SG-Timestamp: %s\r\nX-SG-Signature: %s\r\n" % (method, path, sender, at, signature)
    if body:
        head += "Content-Length: %d\r\n" % len(body)
    return head.encode() + b"\r\n" + body


def ask(request, source="127.0.0.1", wait=4.0):
    """The status of the answer; 0 when the connection ended without one; -1 when nothing took the connection."""
    s = socket.socket()
    s.settimeout(wait)
    try:
        s.bind((source, 0))
        s.connect(("127.0.0.1", PORT))
    except OSError:
        s.close()
        return -1
    try:
        s.sendall(request)
        answer = s.recv(200)
    except OSError:
        answer = b""
    s.close()
    return int(answer[9:12]) if answer.startswith(b"HTTP/1.1 ") else 0


def local_send(path, line):
    """What the card service answers a sender on this machine: one line, without its end."""
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(3.0)
    s.connect(path)
    s.sendall(line.encode() + b"\n")
    answer = b""
    while not answer.endswith(b"\n"):
        got = s.recv(64)
        if not got:
            break
        answer += got
    s.close()
    return answer.decode().strip()


def door_is_open():
    s = socket.socket()
    s.settimeout(1.0)
    try:
        s.connect(("127.0.0.1", PORT))
    except OSError:
        s.close()
        return False
    s.close()
    return True


def until(condition, seconds=5.0):
    end = time.time() + seconds
    while time.time() < end:
        if condition():
            return True
        time.sleep(0.1)
    return False


class Display:
    """What the display is to the card service: a connection on the display's socket, and lines."""

    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.settimeout(3.0)
        self.s.connect(path)
        self.kept = b""

    def say(self, line):
        self.s.sendall(line.encode() + b"\n")

    def line(self, start):
        end = time.time() + 3.0
        while time.time() < end:
            while b"\n" in self.kept:
                one, self.kept = self.kept.split(b"\n", 1)
                if one.decode().startswith(start):
                    return one.decode()
            try:
                got = self.s.recv(4096)
            except OSError:
                return None
            if not got:
                return None
            self.kept += got
        return None

    def close(self):
        self.s.close()


def split_answer(card):
    """sg-card reads a status line that comes in pieces, and writes its whole request before it reads."""
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    port = listener.getsockname()[1]
    got = {}

    def serve():
        c, _ = listener.accept()
        c.settimeout(3.0)
        data = b""
        try:
            while b"\r\n\r\n" not in data:
                more = c.recv(4096)
                if not more:
                    break
                data += more
            head, _, body = data.partition(b"\r\n\r\n")
            length = [int(l.split(b":")[1]) for l in head.split(b"\r\n") if l.lower().startswith(b"content-length:")]
            while length and len(body) < length[0]:
                more = c.recv(4096)
                if not more:
                    break
                body += more
            got["whole"] = bool(length) and len(body) == length[0]
            c.sendall(b"HTTP/1.1 2")
            time.sleep(0.3)
            c.sendall(b"04 No Content\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
        finally:
            c.close()

    th = threading.Thread(target=serve)
    th.start()
    env = dict(os.environ, SG_CARD_SECRET="00" * 16)
    run = subprocess.run([card, "--to", "127.0.0.1:%d" % port, "--sender", "abcdefgh", "set", "split", "--title", "A", "--value", "1"],
                         env=env, capture_output=True, text=True, timeout=20)
    th.join()
    listener.close()
    check("sg-card writes its whole request", got.get("whole", False))
    check("sg-card reads a status line that came in two pieces (%d: %s)" % (run.returncode, run.stderr.strip()), run.returncode == 0)


def main():
    binary = sys.argv[1]
    split_answer(os.path.join(os.path.dirname(binary), "sg-card"))
    home = tempfile.mkdtemp(prefix="sg-cards-test-")
    run, state = os.path.join(home, "run"), os.path.join(home, "state")
    os.mkdir(run, 0o755)
    os.mkdir(state, 0o700)
    # A door a person left open before the service stopped.
    with open(os.open(os.path.join(state, "net"), os.O_WRONLY | os.O_CREAT, 0o600), "w") as f:
        f.write("on\n")
    # The same sender twice in the kept file (written by hand, or by an older program): it is one sender.
    with open(os.open(os.path.join(state, "senders"), os.O_WRONLY | os.O_CREAT, 0o600), "w") as f:
        f.write("dupdup00 %s\ndupdup00 %s\n" % ("11" * 16, "22" * 16))
    service = subprocess.Popen([binary, run, pwd.getpwuid(os.getuid()).pw_name, state])
    try:
        check("the display's socket appears", until(lambda: os.path.exists(os.path.join(run, "display.sock"))))
        time.sleep(1.5)
        check("with no display connected the port is closed, whatever was saved", not door_is_open())

        display = Display(os.path.join(run, "display.sock"))
        # The port opens in the turn after the display came: it may first be told "off", then "on" once it is.
        told = display.line("state on") or ""
        check("the display is told the door is open", told.startswith("state on"))
        check("a sender kept twice is listed once (%s)" % told, told.split().count("dupdup00") == 1)
        check("with a display connected the port is open", until(door_is_open))

        # From a sender on this machine: a card of the second format goes to the display as it was sent, and the
        # status view's id is no card's.
        senders = os.path.join(run, "cards.sock")
        view = '{"eyebrow":"Quota","line":"*62%* of the week used","more":"Resets on Monday.","figures":[{"value":"62%","label":"used"}],"shape":{"kind":"ring","fill":62},"ttl_s":3600}'
        check("a card of the second format is taken", local_send(senders, "set quota " + view) == "ok")
        told = display.line("set quota ") or ""
        check("and handed to the display unchanged", told.startswith("set quota ") and told.split(" ", 3)[3:] == [view])
        check("a card under the id `status` is refused", local_send(senders, "set status " + view) == "refused")
        check("and so is clearing it", local_send(senders, "clear status") == "refused")
        check("a card of both formats is refused", local_send(senders, "set both " + view[:-1] + ',"title":"x"}') == "refused")
        local_send(senders, "clear quota")
        display.say("sender new")
        told = display.line("secret ")
        time.sleep(0.01)  # a new sender's first request is later than the millisecond it was made in
        check("a new sender's secret comes once", told is not None and len(told.split()) == 3)
        if told is None:
            return
        _, sender, secret_hex = told.split()
        secret = bytes.fromhex(secret_hex)
        card = b'{"title":"Test","value":"1","note":"","bar":null,"ttl_s":60}'

        first_request = signed(secret, sender, "PUT", "one", card)
        first = ask(first_request)
        if first == 401:
            print("FAIL the service believes no request: this machine's clock is not synchronised (adjtimex says so)")
            return 1
        check("a signed card is taken", first == 204)
        check("a card for the id `status` is not a request, however it is signed (PUT)", ask(signed(secret, sender, "PUT", "status", card)) == 401)
        check("nor is taking it off (DELETE)", ask(signed(secret, sender, "DELETE", "status")) == 401)
        # The very bytes of the first request, sent again: its time is well within the window and no later than the
        # sender's last, so only the sender's floor can refuse it.
        check("the same request again is not", ask(first_request) == 401)
        check("a wrong secret is not", ask(signed(bytes(16), sender, "PUT", "one", card)) == 401)

        # Four connections that say nothing, from four other addresses of this machine.
        hogs = []
        for i in range(4):
            h = socket.socket()
            h.bind(("127.0.0.%d" % (i + 2), 0))
            h.connect(("127.0.0.1", PORT))
            hogs.append(h)
        time.sleep(0.3)
        check("a signed card is taken while four silent connections hold every place", ask(signed(secret, sender, "PUT", "two", card)) == 204)
        for h in hogs:
            h.close()

        # One address holds one place: its second connection takes the place of its first.
        own = [socket.socket() for _ in range(4)]
        for h in own:
            h.bind(("127.0.0.9", 0))
            h.connect(("127.0.0.1", PORT))
        time.sleep(0.3)

        def closed(h):
            h.settimeout(0.5)
            try:
                return h.recv(1) == b""
            except socket.timeout:
                return False
            except OSError:
                return True

        check("each new connection from one address took its earlier one's place", all(closed(h) for h in own[:3]))
        hogs = []
        for i in range(3):
            h = socket.socket()
            h.bind(("127.0.0.%d" % (i + 2), 0))
            h.connect(("127.0.0.1", PORT))
            hogs.append(h)
        time.sleep(0.3)
        own[3].settimeout(0.5)
        try:
            still = own[3].recv(1) != b""
        except socket.timeout:
            still = True
        except OSError:
            still = False
        check("four connections from one address took one place: three more from elsewhere drop none of the newest", still)
        for h in own + hogs:
            h.close()

        # Many addresses that connect, say nothing and come again, as fast as they can: cards still arrive.
        stop = threading.Event()

        def flood(k):
            n = 0
            while not stop.is_set():
                n += 1
                h = socket.socket()
                try:
                    h.bind(("127.%d.%d.%d" % (k + 1, (n >> 8) & 255, n & 255 or 1), 0))
                    h.settimeout(0.05)
                    h.connect(("127.0.0.1", PORT))
                    h.recv(1)
                except OSError:
                    pass
                h.close()

        threads = [threading.Thread(target=flood, args=(k,)) for k in range(4)]
        for th in threads:
            th.start()
        time.sleep(0.5)
        taken = sum(ask(signed(secret, sender, "PUT", "two", card), source="127.0.0.30") == 204 for _ in range(20))
        stop.set()
        for th in threads:
            th.join()
        print("     under a flood from many addresses: %d of 20 cards taken" % taken)
        check("most cards still arrive while many addresses flood the door without a secret", taken >= 15)

        # A client that is answered and keeps sending, as fast as it can: the answer does not wait for it to stop.
        stop = threading.Event()

        def pour():
            h = socket.socket()
            try:
                h.bind(("127.0.0.40", 0))
                h.connect(("127.0.0.1", PORT))
                h.sendall(b"GET / HTTP/1.1\r\n\r\n")
                chunk = b"x" * 65536
                while not stop.is_set():
                    h.sendall(chunk)
            except OSError:
                pass
            h.close()

        pourer = threading.Thread(target=pour)
        pourer.start()
        time.sleep(0.5)
        started = time.time()
        status = ask(signed(secret, sender, "PUT", "two", card), source="127.0.0.41", wait=8.0)
        took = time.time() - started
        stop.set()
        pourer.join()
        check("a card is taken within two seconds while an answered client keeps sending (%d after %.1f s)" % (status, took), status == 204 and took < 2.0)

        # More than the minute's count from one address: told so, in words the client can read.
        statuses = [ask(signed(secret, sender, "PUT", "three", card), source="127.0.0.20") for _ in range(34)]
        check("the first thirty from one address are taken", statuses[:30] == [204] * 30)
        check("past thirty in a minute the answer is 429, and it reaches the client", statuses[30:] == [429] * 4)

        # The display goes: so does the door. It comes back: so does the door.
        display.close()
        check("when the display goes the port closes", until(lambda: not door_is_open()))
        display = Display(os.path.join(run, "display.sock"))
        check("when it is back the port opens", until(door_is_open))
        display.say("net off")
        check("closed by the display, the port closes", until(lambda: not door_is_open()))
        display.close()

        # A door that cannot be opened (something else holds the port) is not said to be open, and is not kept: it
        # does not open by itself when the port is free again, only when a person opens it again.
        blocker = socket.socket()
        blocker.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        blocker.bind(("0.0.0.0", PORT))
        blocker.listen(1)
        display = Display(os.path.join(run, "display.sock"))
        display.line("state ")
        display.say("net on")
        told = display.line("state ") or ""
        time.sleep(1.5)
        later = display.line("state ") or told
        check("with the port held elsewhere the display is told the door is closed (%s)" % later, later.startswith("state off"))
        blocker.close()
        time.sleep(1.5)
        check("with the port free again the door stays closed until a person opens it", not door_is_open())
        display.say("net on")
        told = display.line("state on") or ""
        check("opened again by the display, it is told the door is open (%s)" % told, told.startswith("state on") and until(door_is_open))
        display.close()
    finally:
        service.terminate()
        service.wait()
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main() or (1 if failures else 0))
