# SPDX-License-Identifier: AGPL-3.0-or-later
"""Tests of sg_quota_cards.py. Run from the repository root: python3 -I -m unittest discover -s contrib/maylo-quota-cards/tests -v"""

import http.server
import json
import os
import socket
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent))

import sg_quota_cards as q  # noqa: E402

VECTORS = json.loads((HERE / "vectors.json").read_text(encoding="utf-8"))
CARD_VIEWS = json.loads((ROOT / "spec/vectors/card-views.json").read_text(encoding="utf-8"))
CARD_SIGNING = json.loads((ROOT / "spec/vectors/card-signing.json").read_text(encoding="utf-8"))


class FeedToCards(unittest.TestCase):
    def test_vectors(self):
        for lang, expected in VECTORS["cards"].items():
            cards = q.cards_from_feed(VECTORS["feed"], VECTORS["now"], lang)
            got = {k: (None if v is None else q.encode_card(v).decode("utf-8")) for k, v in cards.items()}
            self.assertEqual(got, expected, lang)

    def test_every_card_it_makes_is_one_the_device_takes(self):
        windows = [{}, {"remaining": 0, "label": "X", "resetIn": 0}, {"remaining": 100, "label": "MONTH", "resetIn": 10**9},
                   {"remaining": 1, "label": "ABCDEFGHIJK", "resetIn": 59}]
        for lang in q.TEXT:
            for demo in (False, True):
                for a in windows:
                    for b in windows:
                        feed = {"version": 1, "demo": demo, "gemini": {"first": a, "second": b},
                                "claude": {"first": b, "second": a}, "openai": {"first": a, "second": a},
                                "server": {"status": "offline", "updatedAt": 1000, "cpuPct": 100, "ramPct": 0,
                                           "siteUp": False, "uptimeSec": 10**9}}
                        for body in q.cards_from_feed(feed, 1000, lang).values():
                            if body is not None:
                                q.encode_card(body)  # raises CardRefused otherwise

    def test_at_most_eight_cards_and_ids_the_device_allows(self):
        ids = q.cards_from_feed({"version": 1}, 0)
        self.assertLessEqual(len(ids), 8)
        for card_id in ids:
            self.assertRegex(card_id, r"^[a-z0-9-]{1,24}$")
            self.assertNotEqual(card_id, "status")
            self.assertFalse(card_id.startswith("hub-"))

    def test_unknown_windows_are_cleared_never_shown_as_zero(self):
        feed = {"version": 1, "claude": {"first": {}, "second": {"remaining": "62", "label": "5H"}},
                "gemini": {"first": {"remaining": 101, "label": "DAY"}}, "openai": "x"}
        cards = q.cards_from_feed(feed, 0)
        self.assertIsNone(cards["quota-claude"])
        self.assertIsNone(cards["quota-gemini"])
        self.assertIsNone(cards["quota-openai"])

    def test_a_known_second_window_stands_alone(self):
        feed = {"version": 1, "claude": {"first": {}, "second": {"remaining": 10, "label": "WEEK", "resetIn": 0}}}
        body = q.cards_from_feed(feed, 0)["quota-claude"]
        self.assertEqual(body["shape"], {"kind": "ring", "fill": 90})
        self.assertEqual(body["more"], "")

    def test_demo_is_said(self):
        feed = {"version": 1, "demo": True, "gemini": {"first": {"remaining": 5, "label": "DAY", "resetIn": 0}}}
        self.assertEqual(q.cards_from_feed(feed, 0, "en")["quota-gemini"]["more"], "Demo data.")
        self.assertEqual(q.cards_from_feed(feed, 0)["quota-gemini"]["more"], "Örnek veri.")

    def test_old_or_future_server_reading_is_cleared(self):
        for updated in (1000 - 601, 1000 + 601):
            feed = {"version": 1, "server": {"status": "ok", "updatedAt": updated}}
            self.assertIsNone(q.cards_from_feed(feed, 1000)["quota-server"])
        feed = {"version": 1, "server": {"status": "ok", "updatedAt": 1000 - 600}}
        self.assertEqual(q.cards_from_feed(feed, 1000)["quota-server"]["shape"], {"kind": "horizon"})

    def test_hostile_feed_values_make_no_crash(self):
        feed = {"version": 1, "claude": {"first": {"remaining": 5, "label": "5H*", "resetIn": 10**400}},
                "gemini": {"first": {"remaining": 5, "label": "*", "resetIn": 0}},
                "server": {"status": "ok", "updatedAt": 10**400, "uptimeSec": 10**400}}
        cards = q.cards_from_feed(feed, 1000)
        self.assertIsNone(cards["quota-claude"])
        self.assertIsNone(cards["quota-gemini"])
        self.assertIsNone(cards["quota-server"])

    def test_a_card_it_cannot_make_is_cleared_and_the_others_still_go(self):
        state = q.State(shown={"quota-claude"})
        good = {"eyebrow": "A", "line": "ok", "shape": {"kind": "horizon"}, "ttl_s": 120}
        bad = {"eyebrow": "A", "line": "*", "shape": {"kind": "horizon"}, "ttl_s": 120}
        out = q.changes_for({"quota-claude": bad, "quota-gemini": good}, state)
        self.assertEqual([(c, d is None) for c, d in out], [("quota-claude", True), ("quota-gemini", False)])

    def test_a_bad_feed_address_is_a_feed_error(self):
        for url in ("http://h:99999/v1/quota", "http://[h/v1/quota", "ftp://h/v1/quota", "http://h/v1/quota?x=1"):
            with self.assertRaises(q.FeedError, msg=url):
                q.fetch_feed(url, "t", timeout=0.1)

    def test_a_feed_that_trickles_in_is_cut_at_its_deadline(self):
        # Every byte comes well inside a socket timeout; the whole answer would take ~6 s.
        class Slow(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                body = b'{"version":1,"demo":true}'
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                try:
                    for b in body:
                        self.wfile.write(bytes([b]))
                        self.wfile.flush()
                        time.sleep(0.25)
                except OSError:
                    pass

            def log_message(self, *a):
                pass

        httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Slow)
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        try:
            start = time.monotonic()
            with self.assertRaisesRegex(q.FeedError, "within 1 s"):
                q.fetch_feed(f"http://127.0.0.1:{httpd.server_port}/v1/quota", "t", timeout=1)
            self.assertLess(time.monotonic() - start, 2)
            # The cycle's deadline also bounds the feed when it is the nearer one.
            start = time.monotonic()
            with self.assertRaises(q.FeedError):
                q.fetch_feed(f"http://127.0.0.1:{httpd.server_port}/v1/quota", "t", 10, q.Deadline(0.5))
            self.assertLess(time.monotonic() - start, 1.5)
        finally:
            httpd.shutdown()
            httpd.server_close()

    def test_a_slow_name_lookup_is_inside_the_deadline(self):
        def slow(*a, **k):
            time.sleep(3)
            return []

        start = time.monotonic()
        with mock.patch("socket.getaddrinfo", slow), self.assertRaisesRegex(q.FeedError, "within 0.5 s"):
            q.fetch_feed("http://feed.example/v1/quota", "t", timeout=0.5)
        self.assertLess(time.monotonic() - start, 1.2)

    def test_many_addresses_share_one_deadline(self):
        addrs = [(socket.AF_INET, socket.SOCK_STREAM, 6, "", ("192.0.2.%d" % i, 80)) for i in range(1, 9)]
        tries = []

        def hangs(family, addr, timeout, watch):
            tries.append(timeout)
            time.sleep(timeout)
            raise TimeoutError("timed out")

        start = time.monotonic()
        with mock.patch("socket.getaddrinfo", lambda *a, **k: addrs), mock.patch.object(q, "_connect_one", hangs):
            with self.assertRaisesRegex(q.FeedError, "within 1 s"):
                q.fetch_feed("http://feed.example/v1/quota", "t", timeout=1)
        self.assertLess(time.monotonic() - start, 1.5)
        self.assertLess(len(tries), len(addrs))
        self.assertLessEqual(sum(tries), 1.05)

    def test_a_tls_handshake_that_stalls_is_inside_the_deadline(self):
        server = socket.socket()
        server.bind(("127.0.0.1", 0))
        server.listen(1)

        def serve():
            conn, _ = server.accept()
            with conn:
                try:
                    # A TLS record header announcing 64 bytes, then those bytes one at a time: each wait is short.
                    for b in b"\x16\x03\x03\x00\x40" + b"\x02" * 64:
                        conn.sendall(bytes([b]))
                        time.sleep(0.2)
                except OSError:
                    pass

        threading.Thread(target=serve, daemon=True).start()
        start = time.monotonic()
        with self.assertRaisesRegex(q.FeedError, "within 1 s"):
            q.fetch_feed(f"https://127.0.0.1:{server.getsockname()[1]}/v1/quota", "t", timeout=1)
        self.assertLess(time.monotonic() - start, 1.5)
        # A connect that takes most of the time leaves the handshake only what is left, not a timeout of its own.
        threading.Thread(target=serve, daemon=True).start()
        real = q._connect_one

        def slow_connect(*a):
            time.sleep(0.7)
            return real(*a)

        start = time.monotonic()
        with mock.patch.object(q, "_connect_one", slow_connect), self.assertRaisesRegex(q.FeedError, "within 1 s"):
            q.fetch_feed(f"https://127.0.0.1:{server.getsockname()[1]}/v1/quota", "t", timeout=1)
        self.assertLess(time.monotonic() - start, 1.3)
        server.close()

    def test_feed_refusals(self):
        for body in (b"x" * 2401, b"not json", b"[]", b'{"version":2}', b'{"version":true}', b'{"version":1.0}'):
            with self.assertRaises(q.FeedError, msg=body[:20]):
                q.parse_feed(body)
        self.assertEqual(q.parse_feed(b'{"version":1}'), {"version": 1})


class CardRules(unittest.TestCase):
    def test_spec_card_view_vectors(self):
        for v in CARD_VIEWS["vectors"]:
            problem = q.card_problem(v["body"].encode("utf-8"))
            if v["expect"] == "accept":
                self.assertIsNone(problem, v["name"])
            else:
                self.assertIsNotNone(problem, v["name"])

    def test_a_field_twice_is_refused(self):
        self.assertIsNotNone(q.card_problem(b'{"eyebrow":"a","eyebrow":"b","line":"ok","shape":{"kind":"horizon"},"ttl_s":60}'))


class Signing(unittest.TestCase):
    def test_spec_vectors(self):
        secret = bytes.fromhex(CARD_SIGNING["secretHex"])
        for key in ("put", "delete"):
            v = CARD_SIGNING[key]
            got = q.sign(secret, v["method"], v["path"], v["timestamp"], bytes.fromhex(v["bodyHex"]))
            self.assertEqual(got, v["signature"], key)

    def test_secret_file(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "secret")
            Path(path).write_text("0001 0203 0405 0607\n0809 0a0b 0c0d 0e0f\n", encoding="ascii")
            os.chmod(path, 0o644)
            with self.assertRaises(ValueError):
                q.read_secret(path)
            os.chmod(path, 0o600)
            self.assertEqual(q.read_secret(path), bytes(range(16)))


class Sending(unittest.TestCase):
    def test_local_socket(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "cards.sock")
            server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            server.bind(path)
            server.listen(1)
            lines = []

            def serve():
                conn, _ = server.accept()
                with conn, conn.makefile("rb") as r:
                    for line in r:
                        lines.append(line)
                        conn.sendall(b"full\n" if line.startswith(b"set quota-gemini") else b"ok\n")

            t = threading.Thread(target=serve, daemon=True)
            t.start()
            answers = q.LocalSender(path).send([("quota-claude", b'{"a":1}'), ("quota-gemini", b"{}"), ("quota-server", None)])
            t.join(2)
            server.close()
        self.assertEqual(answers, ["ok", "full", "ok"])
        self.assertEqual(lines, [b'set quota-claude {"a":1}\n', b"set quota-gemini {}\n", b"clear quota-server\n"])

    def test_a_card_service_that_trickles_is_cut_at_the_deadline(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "cards.sock")
            server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            server.bind(path)
            server.listen(1)

            def serve():
                conn, _ = server.accept()
                with conn:
                    try:
                        conn.recv(4096)
                        for b in b"ok\n" * 10:
                            conn.sendall(bytes([b]))
                            time.sleep(0.3)
                    except OSError:
                        pass

            threading.Thread(target=serve, daemon=True).start()
            start = time.monotonic()
            with self.assertRaises(OSError):
                q.LocalSender(path).send([("quota-claude", b"{}"), ("quota-gemini", b"{}")], q.Deadline(0.5))
            self.assertLess(time.monotonic() - start, 1.5)
            server.close()

    def test_network_door(self):
        secret = bytes(range(16))
        seen = []

        class Door(http.server.BaseHTTPRequestHandler):
            def _take(self):
                length = int(self.headers.get("Content-Length") or 0)
                body = self.rfile.read(length)
                ts = self.headers["X-SG-Timestamp"]
                ok = self.headers["X-SG-Signature"] == q.sign(secret, self.command, self.path, ts, body)
                seen.append((self.command, self.path, self.headers["X-SG-Sender"], int(ts), ok, body))
                self.send_response(204 if ok else 401)
                self.end_headers()

            do_PUT = do_DELETE = _take

            def log_message(self, *a):
                pass

        httpd = http.server.HTTPServer(("127.0.0.1", 0), Door)
        t = threading.Thread(target=httpd.serve_forever, daemon=True)
        t.start()
        try:
            sender = q.NetworkSender("127.0.0.1", httpd.server_address[1], "testsend", secret)
            answers = sender.send([("quota-claude", b'{"a":1}'), ("quota-openai", None)])
        finally:
            httpd.shutdown()
            httpd.server_close()
        self.assertEqual(answers, ["204", "204"])
        self.assertEqual([s[:3] for s in seen], [("PUT", "/cards/quota-claude", "testsend"), ("DELETE", "/cards/quota-openai", "testsend")])
        self.assertTrue(all(s[4] for s in seen))
        self.assertLess(seen[0][3], seen[1][3], "timestamps strictly increase")
        self.assertEqual(seen[1][5], b"")

    def test_sender_name(self):
        with self.assertRaises(ValueError):
            q.NetworkSender("h", 1, "TestSend", bytes(16))


class Changes(unittest.TestCase):
    def test_send_again_and_clear_only_what_was_shown(self):
        state = q.State(shown=set())
        body = {"eyebrow": "A", "line": "ok", "shape": {"kind": "horizon"}, "ttl_s": 120}
        first = q.changes_for({"quota-claude": body, "quota-openai": None}, state)
        self.assertEqual([c for c, _ in first], ["quota-claude"])
        q.settle(state, first, ["ok"])
        self.assertEqual(state.shown, {"quota-claude"})
        gone = q.changes_for({"quota-claude": None, "quota-openai": None}, state)
        self.assertEqual(gone, [("quota-claude", None)])
        q.settle(state, gone, ["ok"])
        self.assertEqual(q.changes_for({"quota-claude": None}, state), [])

    def test_a_clear_not_taken_is_sent_again(self):
        state = q.State(shown={"quota-claude"})
        gone = q.changes_for({"quota-claude": None}, state)
        q.settle(state, gone, None)  # the card service could not be reached
        self.assertEqual(q.changes_for({"quota-claude": None}, state), [("quota-claude", None)])
        q.settle(state, gone, ["refused"])
        self.assertEqual(q.changes_for({"quota-claude": None}, state), [("quota-claude", None)])


class DeviceLanguage(unittest.TestCase):
    def lang_of(self, text):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "display.conf")
            Path(path).write_bytes(text)
            return q.device_lang(path)

    def test_read_as_the_display_reads_it(self):
        self.assertEqual(self.lang_of(b"hub = https://h\nlang = en\n"), "en")
        self.assertEqual(self.lang_of(b"\t lang\t=\tEN \r\n"), "en")
        self.assertEqual(self.lang_of(b"lang = en\nlang = tr\n"), "tr")
        self.assertEqual(self.lang_of(b"lang = de\n"), "tr")
        self.assertEqual(self.lang_of(b"hub=https://h\nlang=en\nlang=de\n"), "en")
        self.assertEqual(self.lang_of(b"# lang = en\n"), "tr")
        self.assertEqual(self.lang_of(b"hub = https://h\n"), "tr")
        self.assertEqual(self.lang_of(b"lang = en\0\n"), "tr")
        self.assertEqual(q.device_lang("/nonexistent/display.conf"), "tr")
        # A line of 1024 bytes is dropped whole by the display; one of 1023 is read.
        self.assertEqual(self.lang_of(b"lang=en\nlang=" + b" " * 1017 + b"tr"), "en")
        self.assertEqual(self.lang_of(b"lang=en\nlang=" + b" " * 1016 + b"tr"), "tr")
        # A file over 4096 bytes is not read at all.
        self.assertEqual(self.lang_of(b"lang = en\n" + b"#" * 4096 + b"\n"), "tr")

    def test_auto_follows_the_display_here_and_is_tr_over_the_network(self):
        seen = {}
        real = q.run_once

        def stop(args, sender, state, token):
            seen["lang"] = args.lang
            return 0

        q.run_once = stop
        try:
            with tempfile.TemporaryDirectory() as d:
                conf, token, secret = (os.path.join(d, n) for n in ("display.conf", "token", "secret"))
                Path(conf).write_text("lang = en\n", encoding="ascii")
                for path, text in ((token, "t\n"), (secret, "00" * 16)):
                    Path(path).write_text(text, encoding="ascii")
                    os.chmod(path, 0o600)
                base = ["--feed", "http://h/v1/quota", "--token-file", token, "--once", "--display-conf", conf]
                q.main(base)
                self.assertEqual(seen["lang"], "en")
                q.main(base + ["--to", "127.0.0.1", "--sender", "testsend", "--secret-file", secret])
                self.assertEqual(seen["lang"], "tr")
                q.main(base + ["--lang", "en", "--to", "127.0.0.1", "--sender", "testsend", "--secret-file", secret])
                self.assertEqual(seen["lang"], "en")
        finally:
            q.run_once = real


class Arguments(unittest.TestCase):
    def test_token_file_must_be_private(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "token")
            Path(path).write_text("abc\n", encoding="ascii")
            os.chmod(path, 0o640)
            with self.assertRaises(ValueError):
                q.read_token(path)
            os.chmod(path, 0o600)
            self.assertEqual(q.read_token(path), "abc")

    def test_interval_shorter_than_ttl(self):
        with self.assertRaises(SystemExit):
            q.main(["--feed", "http://h/v1/quota", "--token-file", "/nonexistent", "--interval", "91", "--ttl", "120"])


if __name__ == "__main__":
    unittest.main()
