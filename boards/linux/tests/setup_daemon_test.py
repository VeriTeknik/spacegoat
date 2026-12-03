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
ok = d + "/hook-ok"
if a[:2] == ["connection", "add"]:
    n = len([l for l in open(d + "/calls") if l.startswith("connection\x1fadd")])
    print("Connection '%s' (0000aaaa-0000-4000-8000-%012d) successfully added." % (a[a.index("con-name") + 1], n))
if "up" in a and "spacegoat-setup" in a and not flag("no-hook"):
    open(ok, "w").write("wlan0")   # what the root hook does once its rules are in place
if ("down" in a or "delete" in a) and "spacegoat-setup" in a and os.path.exists(ok):
    os.unlink(ok)
if a[:4] == ["-t", "-f", "DEVICE,TYPE", "device"]:
    print("eth0:ethernet\nwlan0:wifi\nlo:loopback")
elif a[:4] == ["-t", "-f", "TYPE,STATE", "device"]:
    print("ethernet:%s\nwifi:%s" % ("connected" if flag("cable") else "connecting (getting IP configuration)" if flag("cable-coming") else "unavailable",
                                    "connected" if flag("wifi") else "disconnected"))
elif a[:5] == ["-t", "-f", "UUID,NAME", "connection", "show"]:
    print("11111111-0000-4000-8000-000000000001:Wired\n" + ("22222222-0000-4000-8000-000000000002:spacegoat-wifi\n" if flag("kept") else ""), end="")
elif a[:2] == ["connection", "modify"]:
    sys.exit(10 if flag("modify-fail") else 0)
elif a[:5] == ["-t", "-f", "TYPE,NAME", "connection", "show"]:
    print("802-3-ethernet:Wired\n" + ("802-11-wireless:home\n" if flag("saved") else ""), end="")
elif a[:6] == ["-t", "-f", "SSID", "device", "wifi", "list"]:
    print("Ev\nKafe\\:Misafir\n\nEv\n<script>")
elif a[:5] == ["-t", "-f", "IP4.ADDRESS", "device", "show"]:
    print("IP4.ADDRESS[1]:127.0.0.1/8")
elif "up" in a and "uuid" in a:
    sys.exit(0 if flag("join-ok") else 4)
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
    for name in ("cable", "cable-coming", "wifi", "saved", "join-ok", "calls", "secrets", "kept", "modify-fail", "no-hook", "hook-ok"):
        try:
            os.unlink(d + "/" + name)
        except OSError:
            pass
    for name in flags:
        open(d + "/" + name, "w").close()
    return subprocess.Popen([binary, d + "/run", pwd.getpwuid(os.getuid()).pw_name, d + "/nmcli", d + "/hook-ok"])


def in_file(secret):
    """A secret as it stands in the file nmcli reads: every byte in octal, so that nmcli changes none of them."""
    return "600 802-11-wireless-security.psk:%s\n" % "".join("\\%03o" % b for b in secret.encode())


def main():
    binary = sys.argv[1]
    d = tempfile.mkdtemp(prefix="sg-setup-test-")
    os.mkdir(d + "/run", 0o700)
    with open(d + "/nmcli", "w") as f:
        f.write(FAKE)
    os.chmod(d + "/nmcli", 0o755)

    # ---- opened by the display; the form; a network that cannot be joined, then one that can ----
    service = start(binary, d, "cable", "kept")
    try:
        check("the display's socket appears", until(lambda: os.path.exists(d + "/run/display.sock")))
        check("what an earlier life left open is closed first",
              any(c[:4] == ["connection", "delete", "id", "spacegoat-setup"] for c in calls(d)))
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
        made = [c for c in calls(d) if c[:2] == ["connection", "add"] and "spacegoat-setup" in c]
        check("the setup network is made in memory, WPA2, shared, as an access point",
              len(made) == 1 and made[0][2:4] == ["save", "no"] and "ap" in made[0] and "wpa-psk" in made[0] and "shared" in made[0])
        check("phones on it do not reach each other", "802-11-wireless.ap-isolation" in made[0])
        check("no command line carries its password", not any(password in part for c in calls(d) for part in c))
        secrets = open(d + "/secrets").read()
        check("the password went in a file only this user reads, every byte spelled out", secrets == in_file(password))
        check("that file is gone", not os.path.exists(d + "/run/secret"))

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
        check("it could not be joined: the setup network is open again, with the same password, and says so",
              told is not None and told.split()[2] == password and told.split()[4] == "1")
        log = calls(d)
        check("the network was tried by its name, with its password in a file",
              any(c[:2] == ["connection", "add"] and "spacegoat-wifi-new" in c and "Ev Agi" in c for c in log)
              and in_file(wifi_pass) in open(d + "/secrets").read())
        check("no command line carries the WiFi password", not any(wifi_pass in part for c in log for part in c))
        ups = [i for i, c in enumerate(log) if "up" in c and "uuid" in c]
        tried = log[ups[0]][log[ups[0]].index("uuid") + 1] if ups else ""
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
        check("the setup network is gone", until(lambda: not form_open())
              and until(lambda: any(c[:4] == ["connection", "down", "id", "spacegoat-setup"] for c in calls(d))))

        # ---- the display goes: so does the setup network ----
        display.say("open 1a2B")
        check("opened again", display.line("open ") is not None and until(form_open))
        before = len(calls(d))
        display.close()
        # The form's port closes first and the network is taken down right after: both are waited for.
        check("when the display goes the setup network closes", until(lambda: not form_open())
              and until(lambda: any(c[:4] == ["connection", "down", "id", "spacegoat-setup"] for c in calls(d)[before:])))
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
                               (("saved",), False, "a saved WiFi that is not up yet is waited for (five minutes) before it asks")):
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
        check("without its rules in place the setup network is not open: the display is told", display.line("unavailable", 12.0) == "unavailable")
        check("  and it was taken down again", until(lambda: any(c[:4] == ["connection", "down", "id", "spacegoat-setup"] for c in calls(d))) and not form_open())
        display.close()
    finally:
        service.terminate()
        service.wait()
    print("%d failed" % failures)


if __name__ == "__main__":
    main()
    sys.exit(1 if failures else 0)
