#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The setup service, tried from outside with a stand-in for nmcli: `setup_daemon_test.py path/to/sg-setup`.

Linux only, and not as root (the service refuses to run as root). The stand-in reports this machine's loopback as
the setup network's address, so the form is asked for on 127.0.0.1:80: the test needs leave to bind port 80
(`sysctl net.ipv4.ip_unprivileged_port_start=0`).
"""
import os
import pwd
import socket
import stat
import subprocess
import sys
import tempfile
import time

failures = 0
FAKE = r'''#!/usr/bin/env python3
import os, shutil, sys
d = os.environ.get("SG_FAKE_DIR") or os.path.dirname(os.path.abspath(__file__))
a = sys.argv[1:]
with open(d + "/calls", "a") as f:
    f.write("\x1f".join(a) + "\n")
def flag(name): return os.path.exists(d + "/" + name)
if "passwd-file" in a:
    p = a[a.index("passwd-file") + 1]
    with open(d + "/secrets", "a") as f:
        f.write("%o %s" % (os.stat(p).st_mode & 0o777, open(p).read()))
if a[:2] == ["connection", "add"]:
    n = len([l for l in open(d + "/calls") if l.startswith("connection\x1fadd")])
    print("Connection '%s' (0000aaaa-0000-4000-8000-%012d) successfully added." % (a[a.index("con-name") + 1], n))
if a[:4] == ["-t", "-f", "DEVICE,TYPE", "device"]:
    print("eth0:ethernet\nwlan0:wifi\nlo:loopback")
elif a[:4] == ["-t", "-f", "DEVICE,STATE", "device"]:
    # wlan1 is another radio that NetworkManager has; the one the setup scans and joins with is wlan0.
    print("eth0:%s\nwlan0:%s\nwlan1:disconnected" % ("connected" if flag("cable") else "unavailable", "unavailable" if flag("radio-gone") else "disconnected"))
elif a[:4] == ["-t", "-f", "TYPE,STATE", "device"]:
    print("ethernet:%s\nwifi:%s" % ("connected" if flag("cable") else "connecting (getting IP configuration)" if flag("cable-coming") else "unavailable",
                                    "connected" if flag("wifi") else "disconnected"))
elif a[:5] == ["-t", "-f", "UUID,NAME", "connection", "show"]:
    print("11111111-0000-4000-8000-000000000001:Wired\n" + ("22222222-0000-4000-8000-000000000002:spacegoat-wifi\n" if flag("kept") else "")
          + "".join("3333333%d-0000-4000-8000-000000000003:spacegoat-wifi\n" % i for i in range(5) if flag("kept5")), end="")
elif a[:2] == ["connection", "modify"]:
    sys.exit(10 if flag("modify-fail") else 0)
elif a[:5] == ["-t", "-f", "TYPE,NAME", "connection", "show"]:
    print("802-3-ethernet:Wired\n" + ("802-11-wireless:home\n" if flag("saved") else "")
          + ("802-11-wireless:spacegoat-setup\n" if flag("legacy-ap") else ""), end="")
elif a[:6] == ["-t", "-f", "SSID", "device", "wifi", "list"]:
    print("Ev\nKafe\\:Misafir\n\nEv\n<script>")
elif a[:5] == ["-t", "-f", "IP4.ADDRESS", "device", "show"]:
    print("IP4.ADDRESS[1]:127.0.0.1/8")
elif "up" in a and "uuid" in a:
    sys.exit(0 if flag("join-ok") else 4)
sys.exit(0)
'''


SYSTEMCTL = r'''#!/usr/bin/env python3
# A stand-in for the root unit that opens the access point: it reads the request as that unit would, and leaves
# or removes the word the service waits for.
import os, sys
d = os.path.dirname(os.path.abspath(__file__))
a = sys.argv[1:]
with open(d + "/calls", "a") as f:
    f.write("\x1f".join(["systemctl"] + a) + "\n")
ok, req = d + "/hook-ok", d + "/run/ap-request"
if a[:1] == ["start"]:
    if os.path.exists(d + "/unit-fails"):
        sys.exit(1)
    if os.path.exists(req):
        with open(d + "/request.seen", "w") as f:
            f.write("%o\n%s" % (os.stat(req).st_mode & 0o777, open(req).read()))
        with open(d + "/request.gid", "w") as f:
            f.write("%d" % os.stat(req).st_gid)
    if not os.path.exists(d + "/no-hook") and not os.path.exists(ok):
        open(ok, "w").write("wlan0")
elif a[:1] == ["stop"] and os.path.exists(d + "/stop-fails"):
    sys.exit(1)  # the unit stays up, and so does its word
elif a[:1] == ["stop"] and os.path.exists(ok):
    os.unlink(ok)
sys.exit(0)
'''


def check(what, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


class Display:
    def __init__(self, path):
        # The socket's name can be there from an earlier life of the service before this one listens on it.
        end = time.time() + 5.0
        while True:
            self.s = socket.socket(socket.AF_UNIX)
            self.s.settimeout(0.5)
            try:
                self.s.connect(path)
                break
            except OSError:
                self.s.close()
                if time.time() >= end:
                    raise
                time.sleep(0.1)
        self.kept = b""

    def say(self, line):
        self.s.sendall(line.encode() + b"\n")

    def line(self, start, seconds=8.0):
        end = time.time() + seconds
        while time.time() < end:
            while b"\n" in self.kept:
                one, self.kept = self.kept.split(b"\n", 1)
                if one.decode().startswith(start):
                    return one.decode()
            try:
                got = self.s.recv(4096)
            except socket.timeout:
                continue
            except OSError:
                return None
            if not got:
                return None
            self.kept += got
        return None

    def close(self):
        self.s.close()


def http(request, wait=3.0, source="127.0.0.2"):
    s = socket.socket()
    s.settimeout(wait)
    try:
        s.bind((source, 0))  # another machine of the setup network, as a phone is; not this machine itself
        s.connect(("127.0.0.1", 80))
        s.sendall(request)
        out = b""
        while True:
            got = s.recv(8192)
            if not got:
                break
            out += got
    except OSError:
        out = b"" if "out" not in dir() else out
    s.close()
    return out.decode("utf-8", "replace")


def form_open():
    s = socket.socket()
    s.settimeout(0.5)
    try:
        s.connect(("127.0.0.1", 80))
    except OSError:
        s.close()
        return False
    s.close()
    return True


def until(condition, seconds=6.0):
    end = time.time() + seconds
    while time.time() < end:
        if condition():
            return True
        time.sleep(0.1)
    return False


def post(body):
    return http(("POST /save HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x-www-form-urlencoded\r\n"
                 "Content-Length: %d\r\n\r\n%s" % (len(body), body)).encode())


def calls(d):
    try:
        return [line.split("\x1f") for line in open(d + "/calls").read().splitlines()]
    except OSError:
        return []


def start(binary, d, *flags):
    for name in ("cable", "cable-coming", "wifi", "saved", "join-ok", "calls", "secrets", "kept", "modify-fail", "no-hook", "hook-ok", "unit-fails", "request.seen",
                 "request.gid", "stop-fails", "radio-gone", "kept5", "legacy-ap"):
        try:
            os.unlink(d + "/" + name)
        except OSError:
            pass
    for name in flags:
        open(d + "/" + name, "w").close()
    return subprocess.Popen([binary, d + "/run", pwd.getpwuid(os.getuid()).pw_name, d + "/nmcli", d + "/hook-ok", d + "/systemctl", "127.0.0.1"])


def stops(d):
    """How many times the access point's unit was told to stop."""
    return len([c for c in calls(d) if c[:2] == ["systemctl", "stop"]])


def in_file(secret):
    """A secret as it stands in the file nmcli reads: every byte in octal, so that nmcli changes none of them."""
    return "600 802-11-wireless-security.psk:%s\n" % "".join("\\%03o" % b for b in secret.encode())


def main():
    binary = sys.argv[1]
    d = tempfile.mkdtemp(prefix="sg-setup-test-")
    os.mkdir(d + "/run", 0o700)
    for name, text in (("nmcli", FAKE), ("systemctl", SYSTEMCTL)):
        with open(d + "/" + name, "w") as f:
            f.write(text)
        os.chmod(d + "/" + name, 0o755)

    # ---- opened by the display; the form; a network that cannot be joined, then one that can ----
    service = start(binary, d, "cable", "kept")
    try:
        check("the display's socket appears", until(lambda: os.path.exists(d + "/run/display.sock")))
        check("what an earlier life left open is closed first", stops(d) == 1)
        display = Display(d + "/run/display.sock")
        check("the display is told it is closed", display.line("closed") == "closed")
        check("nothing listens for the form while it is closed", not form_open())
        display.say("open 1a2B")
        told = display.line("open ")
        check("opened, the display is told the name, the password and the time", told is not None and told.split()[1] == "SpaceGoat-1a2B"
              and len(told.split()[2]) == 12 and told.split()[3] in ("900", "899") and told.split()[4] == "0")
        if told is None:
            return
        password = told.split()[2]
        seen = open(d + "/request.seen").read() if os.path.exists(d + "/request.seen") else ""
        check("the access point's unit is started, with the name and the password in a file this user and its group read and nobody else",
              ["systemctl", "start", "spacegoat-setup-ap.service"] in calls(d) and seen == "640\nSpaceGoat-1a2B\n%s\n" % password)
        gid = open(d + "/request.gid").read() if os.path.exists(d + "/request.gid") else ""
        check("  and its group is this user's own, the group the access point's unit is given", gid == str(os.getgid()))
        check("no command line carries its password", not any(password in part for c in calls(d) for part in c))
        check("NetworkManager is not asked to open any access point", not any("ap" in c or "shared" in c for c in calls(d) if c[0] != "systemctl"))

        page = http(b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
        check("the page", page.startswith("HTTP/1.1 200 OK") and 'name="ssid"' in page)
        check("names seen nearby are offered, once each, and never as markup",
              page.count('<option value="Ev">') == 1 and '<option value="Kafe:Misafir">' in page and "<script>" not in page)
        token = page.split('name="token" value="')[1].split('"')[0] if 'name="token" value="' in page else ""
        check("a program on the device itself is not a phone: it gets no page", http(b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", source="127.0.0.1") == "")
        check("a phone looking for the internet is sent to the page",
              http(b"GET /generate_204 HTTP/1.1\r\nHost: connectivitycheck.gstatic.com\r\n\r\n").startswith("HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1/"))
        check("a form without this session's token is refused", post("token=%s&ssid=Ev&pass=parola1234" % ("0" * 32)).startswith("HTTP/1.1 400"))
        check("a form from another page is refused", http(("POST /save HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: http://evil.example\r\n"
              "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: 5\r\n\r\ntoken").encode()).startswith("HTTP/1.1 400"))
        check("half a request is dropped", http(b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n", wait=8.0) == "")

        wifi_pass = " yanlis\\Parola+1 "  # spaces at its ends and a backslash: nmcli would change them if they were written plainly
        check("the form is taken", post("token=%s&ssid=Ev+Agi&pass=%s" % (token, wifi_pass.replace("+", "%2B").replace("\\", "%5C").replace(" ", "+"))).startswith("HTTP/1.1 200 OK"))
        check("the display is told the network is being tried", display.line("trying") == "trying")
        display.kept = b""
        told = display.line("open ", 12.0)
        check("it could not be joined: the setup network is open again, with a new password, and says so",
              told is not None and told.split()[2] != password and len(told.split()[2]) == 12 and told.split()[4] == "1")
        old_password, password = password, told.split()[2] if told is not None else password
        seen = open(d + "/request.seen").read() if os.path.exists(d + "/request.seen") else ""
        check("  and the access point's unit was given the new one, not the one before", seen.endswith("\n%s\n" % password) and old_password not in seen)
        log = calls(d)
        check("the network was tried by its name, with its password in a file",
              any(c[:2] == ["connection", "add"] and "spacegoat-wifi-new" in c and "Ev Agi" in c for c in log)
              and in_file(wifi_pass) in open(d + "/secrets").read())
        check("no command line carries the WiFi password", not any(wifi_pass in part for c in log for part in c))
        ups = [i for i, c in enumerate(log) if "up" in c and "uuid" in c]
        tried = log[ups[0]][log[ups[0]].index("uuid") + 1] if ups else ""
        check("a name that was not among the networks seen nearby is joined as a hidden network",
              any(c[:2] == ["connection", "add"] and "Ev Agi" in c and c[c.index("802-11-wireless.hidden") + 1] == "yes"
                  for c in log if "802-11-wireless.hidden" in c))
        check("the try is not a network the device would join by itself",
              any(c[:2] == ["connection", "add"] and "spacegoat-wifi-new" in c and c[c.index("autoconnect") + 1] == "no" for c in log))
        check("nothing of a network that could not be joined is kept: the try is deleted, by its own id and nothing else",
              len(ups) == 1 and ["connection", "delete", "uuid", tried] in log[ups[0]:])
        check("the network saved before was not touched", not any("22222222-0000-4000-8000-000000000002" in c for c in log)
              and not any(c[:4] == ["connection", "delete", "id", "spacegoat-wifi"] for c in log))
        page = http(b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
        check("the form says the network could not be joined", 'class="e"' in page)

        # Joined, but it could not be made the saved network: that is not "joined", and the one saved before stays.
        open(d + "/join-ok", "w").close()
        open(d + "/modify-fail", "w").close()
        before = len(calls(d))
        check("the form is taken again", post("token=%s&ssid=Ev+Agi&pass=dogruParola1" % token).startswith("HTTP/1.1 200 OK"))
        check("it is tried", display.line("trying") == "trying")
        display.kept = b""  # what was said before the try is not an answer to it
        told = display.line("open ", 14.0)
        log = calls(d)[before:]
        check("a network that was joined but could not be saved is not called joined", told is not None and told.split()[4] == "1")
        check("  and the network saved before is still there", not any("22222222-0000-4000-8000-000000000002" in c for c in log))
        check("  and the try is gone", any(c[:3] == ["connection", "delete", "uuid"] for c in log))
        os.unlink(d + "/modify-fail")

        before = len(calls(d))
        check("the form is taken a third time", post("token=%s&ssid=Ev+Agi&pass=dogruParola1" % token).startswith("HTTP/1.1 200 OK"))
        check("joined: the display is told, with the network's name", display.line("joined", 12.0) == "joined " + "Ev Agi".encode().hex())
        log = calls(d)[before:]
        named = [i for i, c in enumerate(log) if c[:3] == ["connection", "modify", "uuid"] and "spacegoat-wifi" in c and "yes" in c]
        gone = [i for i, c in enumerate(log) if c == ["connection", "delete", "uuid", "22222222-0000-4000-8000-000000000002"]]
        check("the joined network becomes the saved one, joined by itself from now on", len(named) == 1)
        check("the one saved before goes only after that", len(gone) == 1 and named and gone[0] > named[0])
        check("the setup network is gone: the unit is stopped and its request removed", until(lambda: not form_open())
              and stops(d) >= 4 and not os.path.exists(d + "/run/ap-request"))

        # ---- the display goes: so does the setup network ----
        display.say("open 1a2B")
        check("opened again", display.line("open ") is not None and until(form_open))
        before = stops(d)
        display.close()
        # The form's port closes first and the network is taken down right after: both are waited for.
        check("when the display goes the setup network closes", until(lambda: not form_open()) and until(lambda: stops(d) > before))
        display = Display(d + "/run/display.sock")
        check("a display that comes back is told it is closed", display.line("closed") == "closed")
        display.say("open ../x")
        display.say("open 12345")
        display.say("net on")
        time.sleep(1.0)
        check("nothing but `open` with four letters or digits opens it", not form_open())
        display.say("open 0000")
        check("opened", display.line("open ") is not None)
        display.say("close")
        check("closed at the device", display.line("closed") == "closed" and until(lambda: not form_open()))
        display.close()
    finally:
        service.terminate()
        service.wait()

    # ---- what it would open by itself ----
    for flags, wants, what in ((("cable",), False, "a cable: it never asks to open by itself"),
                               (("wifi", "saved"), False, "on its saved WiFi: it does not ask"),
                               (("cable-coming",), False, "a cable that is getting its address: it does not ask"),
                               ((), True, "no cable and no saved WiFi, seen four times in a row: it asks the display"),
                               (("saved",), False, "a saved WiFi that is not up yet is waited for (five minutes) before it asks"),
                               (("legacy-ap",), True, "the access point profile an earlier version left is not a saved WiFi: it asks")):
        service = start(binary, d, *flags)
        try:
            until(lambda: os.path.exists(d + "/run/display.sock"))
            time.sleep(0.3)
            display = Display(d + "/run/display.sock")
            got = display.line("want", 50.0 if wants else 45.0)
            check(what, (got == "want") == wants)
            check("  and opens nothing until the display says so", not form_open())
            display.close()
        finally:
            service.terminate()
            service.wait()
    # ---- the rules that keep a phone on the setup network away from everything else did not load ----
    service = start(binary, d, "cable", "no-hook")
    try:
        until(lambda: os.path.exists(d + "/run/display.sock"))
        display = Display(d + "/run/display.sock")
        display.say("open 0000")
        check("without its rules in place the setup network is not open: the display is told", display.line("unavailable", 30.0) == "unavailable")
        check("  and it was taken down again", until(lambda: stops(d) >= 2) and not form_open())
        display.close()
    finally:
        service.terminate()
        service.wait()
    # ---- the access point ends by itself while the setup network is open ----
    service = start(binary, d, "cable")
    try:
        until(lambda: os.path.exists(d + "/run/display.sock"))
        display = Display(d + "/run/display.sock")
        display.say("open 0000")
        check("opened", display.line("open ") is not None and form_open())
        os.unlink(d + "/hook-ok")
        check("the access point ended by itself: the display is told, not left showing a network that is not there",
              display.line("unavailable", 10.0) == "unavailable")
        check("  and the form is not served any more, the unit is stopped and its request gone",
              until(lambda: not form_open()) and ["systemctl", "stop", "spacegoat-setup-ap.service"] in calls(d)
              and not os.path.exists(d + "/run/ap-request"))
        display.close()
    finally:
        service.terminate()
        service.wait()
    # ---- the access point's unit would not stop: it is not opened again over it ----
    service = start(binary, d, "cable")
    try:
        until(lambda: os.path.exists(d + "/run/display.sock"))
        display = Display(d + "/run/display.sock")
        display.say("open 0000")
        check("opened", display.line("open ") is not None)
        open(d + "/stop-fails", "w").close()
        before = stops(d)
        display.say("close")
        check("closed at the device; the unit's stop failed and was tried again", display.line("closed") == "closed" and until(lambda: stops(d) >= before + 2))
        display.say("open 0000")
        check("a unit that is still up, with the password of the last opening, is not served over: unavailable",
              display.line("unavailable", 15.0) == "unavailable" and not form_open())
        display.close()
    finally:
        service.terminate()
        service.wait()
    # ---- the radio does not come back from the access point; more than four networks saved before ----
    service = start(binary, d, "cable", "radio-gone")
    try:
        until(lambda: os.path.exists(d + "/run/display.sock"))
        display = Display(d + "/run/display.sock")
        display.say("open 0000")
        told = display.line("open ")
        token = ""
        if told is not None:
            page = http(b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
            token = page.split('name="token" value="')[1].split('"')[0] if 'name="token" value="' in page else ""
        before = len(calls(d))
        check("a form is taken", told is not None and post("token=%s&ssid=Ev&pass=dogruParola1" % token).startswith("HTTP/1.1 200 OK"))
        check("it is tried", display.line("trying") == "trying")
        display.kept = b""  # the time left said before the try is not an answer to it
        told = display.line("open ", 45.0)
        log = calls(d)[before:]
        check("the setup's own radio did not come back: nothing is tried on it, and the form says it was not joined",
              told is not None and told.split()[4] == "1" and not any(c[:2] == ["connection", "add"] for c in log))
        display.close()
    finally:
        service.terminate()
        service.wait()
    service = start(binary, d, "cable", "kept5", "join-ok")
    try:
        until(lambda: os.path.exists(d + "/run/display.sock"))
        display = Display(d + "/run/display.sock")
        display.say("open 0000")
        told = display.line("open ")
        page = http(b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n") if told else ""
        token = page.split('name="token" value="')[1].split('"')[0] if 'name="token" value="' in page else ""
        check("a form is taken", post("token=%s&ssid=Ev&pass=dogruParola1" % token).startswith("HTTP/1.1 200 OK"))
        check("joined", (display.line("joined", 14.0) or "").startswith("joined"))
        check("a name that was among the networks seen nearby is not joined as a hidden one",
              any(c[:2] == ["connection", "add"] and "Ev" in c for c in calls(d)) and not any(c[:2] == ["connection", "add"] and "802-11-wireless.hidden" in c for c in calls(d)))
        gone = [c[3] for c in calls(d) if c[:3] == ["connection", "delete", "uuid"]]
        check("every one of five networks a previous setup saved goes, not the first four", all("3333333%d-0000-4000-8000-000000000003" % i in gone for i in range(5)))
        display.close()
    finally:
        service.terminate()
        service.wait()
    print("%d failed" % failures)


if __name__ == "__main__":
    main()
    sys.exit(1 if failures else 0)
