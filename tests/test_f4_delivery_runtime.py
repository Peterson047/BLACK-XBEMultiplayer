"""Delivery regressions and real local TLS transport checks. No external HTTP."""
from __future__ import annotations

import copy
import http.server
import http.client
import json
from pathlib import Path
import socket
import ssl
import subprocess
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

from server.control_plane.config import ControlPlaneConfig
from server.control_plane.https_transport import PinnedHTTPSender, MAX_RESPONSE_BYTES
from server.control_plane.outbox import OutboxWorker, sanitize_envelope_for_destination
from server.control_plane.outbox_pg import MemoryDispatchState


URL = "https://discord.com/api/webhooks/123456789012345678/abcdefghijklmnopqrstuvwx"
DEST = {"destination_id": "d1", "server_id": "s1", "kind": "discord", "url": URL, "allow_private_room_codes": False}


def event(number=1, name="Player"):
    return {"event_id": f"event-{number}", "event_type": "player.joined", "visibility": "public", "data": {"mode": "tdm", "nickname": name, "public_id": f"blk_{number}", "map": "Veblensk", "rejoin": False}}


class DeliveryRegressionTest(unittest.TestCase):
    def make_worker(self, sender=None, state=None):
        return OutboxWorker(ControlPlaneConfig(), None, http_sender=sender, dns_resolver=lambda *_: ["93.184.216.34"], dispatch_state=state)

    def deliver(self, worker, ev, now):
        return worker._deliver_to_destination(envelope=ev, destination=DEST, now_ts=now)

    def test_missing_sender_never_acknowledges_delivery(self):
        worker = self.make_worker()
        self.assertFalse(worker._send_raw_http(URL, b"{}", {}, ["93.184.216.34"])[0])

    def test_failed_discord_post_is_retried_after_worker_restart(self):
        state = MemoryDispatchState()
        calls = []
        def sender(*args):
            calls.append(args)
            return (503 if len(calls) == 1 else 204), {}
        worker = self.make_worker(sender, state)
        self.assertEqual(self.deliver(worker, event(), 100)[3], "DEFERRED_BATCH")
        self.assertFalse(self.deliver(worker, event(), 161)[0])
        # A new instance has no formatter/dedup memory from the failed attempt.
        worker = self.make_worker(sender, state)
        self.assertTrue(self.deliver(worker, event(), 166)[0])
        self.assertEqual(len(calls), 2)
        self.assertEqual(calls[0][1], calls[1][1])
        self.assertTrue(self.deliver(worker, event(), 170)[0])
        self.assertEqual(len(calls), 2)

    def test_batch_window_and_rate_budget_survive_instance_restart(self):
        state = MemoryDispatchState()
        calls = []
        sender = lambda *args: (calls.append(args) or (204, {}))
        worker = self.make_worker(sender, state)
        self.deliver(worker, event(1, "Alice"), 100)
        self.deliver(worker, event(2, "Bob"), 130)
        self.assertEqual(len(calls), 0)
        worker = self.make_worker(sender, state)
        self.assertTrue(self.deliver(worker, event(1, "Alice"), 161)[0])
        self.assertEqual(len(calls), 1)
        self.assertIn("Alice", calls[0][1].decode())
        self.assertIn("Bob", calls[0][1].decode())
        self.assertTrue(self.deliver(worker, event(2, "Bob"), 162)[0])
        state.states["d1"]["sent"] = list(range(100, 120))
        worker = self.make_worker(sender, state)
        self.deliver(worker, event(3), 200)
        result = self.deliver(worker, event(3), 261)
        self.assertEqual(result[3], "DEFERRED_HOURLY_LIMIT")
        self.assertEqual(len(calls), 1)

    def test_dns_rebinding_and_missing_visibility_do_not_leak(self):
        calls = []
        worker = self.make_worker(lambda *args: (calls.append(args) or (204, {})))
        worker.dns_resolver = lambda *_: ["127.0.0.1"]
        self.assertFalse(self.deliver(worker, event(), 100)[0])
        self.assertEqual(calls, [])

    def test_shared_discord_batch_failure_does_not_bypass_retry_budget(self):
        calls = []
        state = MemoryDispatchState()
        worker = self.make_worker(lambda *args: (calls.append(args) or (503, {})), state)
        self.deliver(worker, event(1), 100)
        self.deliver(worker, event(2), 101)
        now = 161
        for attempt in range(8):
            result = self.deliver(worker, event(1), now)
            self.assertFalse(result[0])
            if attempt < 7:
                other = self.deliver(worker, event(2), now)
                self.assertEqual(other[3], "DEFERRED_NETWORK_RETRY")
                now = state.states["d1"]["retry_at"]
        self.assertTrue(result[3].startswith("MAX_DELIVERY_ATTEMPTS:"))
        self.assertTrue(self.deliver(worker, event(2), now)[3].startswith("MAX_DELIVERY_ATTEMPTS:"))
        self.assertEqual(len(calls), 8)
        # Privacy suppression is independent of a previous destination's retry
        # state and does not use a backwards clock to bypass its retry window.
        worker = self.make_worker(lambda *args: (calls.append(args) or (204, {})))
        calls.clear()
        worker.dns_resolver = lambda *_: ["93.184.216.34"]
        room = {"event_id": "room", "event_type": "room.created", "visibility": "public_notice", "data": {"room_code": "PRIVATE"}}
        dest = dict(DEST, allow_private_room_codes=True)
        self.assertTrue(worker._deliver_to_destination(envelope=room, destination=dest, now_ts=100)[0])
        self.assertEqual(calls, [])

    def test_secrets_are_scrubbed_recursively_before_generic_delivery(self):
        original = {"event_type": "player.joined", "data": {"nickname": "Operator",
                    "nested": [{"refresh_token": "credential", "CLIENT-IP": "127.0.0.1", "safe": 1}],
                    "authorization": "Bearer secret"}}
        cleaned = sanitize_envelope_for_destination(original, DEST)
        self.assertEqual(cleaned["data"], {"nickname": "Operator", "nested": [{"safe": 1}]})
        self.assertEqual(original["data"]["nested"][0]["refresh_token"], "credential")

    def test_hourly_reservation_survives_crash_after_http_starts(self):
        state = MemoryDispatchState()
        state.states["d1"] = {"sent": [100] * 19}
        def crashing_sender(*_):
            raise SystemExit("simulated process crash after network side effect")
        worker = self.make_worker(crashing_sender, state)
        self.deliver(worker, event(), 100)
        with self.assertRaises(SystemExit):
            self.deliver(worker, event(), 161)
        self.assertEqual(len(state.load("d1")["sent"]), 20)
        calls=[]
        restarted = self.make_worker(lambda *args: (calls.append(args) or (204, {})), state)
        self.assertEqual(self.deliver(restarted, event(), 162)[3], "DEFERRED_HOURLY_LIMIT")
        self.assertEqual(calls, [])


class RealTLSDeliveryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="black-delivery-tls-")
        cert = Path(cls.tmp.name) / "cert.pem"
        key = Path(cls.tmp.name) / "key.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1", "-subj", "/CN=hooks.example.com", "-addext", "subjectAltName=DNS:hooks.example.com", "-keyout", str(key), "-out", str(cert)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
        cls.received = []
        cls.response_size = 2
        class Handler(http.server.BaseHTTPRequestHandler):
            def do_POST(self):
                body = self.rfile.read(int(self.headers["Content-Length"]))
                cls.received.append((self.headers["Host"], self.path, body))
                if self.path == "/slow":
                    try:
                        for char in b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}":
                            self.wfile.write(bytes([char]))
                            self.wfile.flush()
                            time.sleep(0.02)
                    except OSError:
                        pass
                    return
                self.send_response(204 if cls.response_size == 2 else 200)
                self.send_header("Content-Length", str(0 if cls.response_size == 2 else cls.response_size))
                self.end_headers()
                if cls.response_size > 2:
                    self.wfile.write(b"x" * cls.response_size)
            def log_message(self, *_):
                pass
        cls.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        cls.sni = []
        context.set_servername_callback(lambda _, name, __: cls.sni.append(name))
        cls.server.socket = context.wrap_socket(cls.server.socket, server_side=True)
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.context = ssl.create_default_context(cafile=str(cert))

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join(timeout=5)
        cls.tmp.cleanup()

    def test_real_tls_preserves_hostname_while_connecting_to_pinned_ip(self):
        actual_connect = socket.create_connection
        requested = []
        def local_fixture(address, timeout=None, *args, **kwargs):
            requested.append(address)
            return actual_connect(self.server.server_address, timeout, *args, **kwargs)
        sender = PinnedHTTPSender()
        sender.context = self.context
        with patch("server.control_plane.https_transport.socket.create_connection", local_fixture):
            status, _ = sender("https://hooks.example.com/receiver?q=1", b'{"event":"test"}', {"Content-Type": "application/json"}, ["93.184.216.34"])
        self.assertEqual(status, 204)
        self.assertEqual(requested, [("93.184.216.34", 443)])
        self.assertEqual(self.sni[-1], "hooks.example.com")
        self.assertEqual(self.received[-1], ("hooks.example.com", "/receiver?q=1", b'{"event":"test"}'))

    def test_production_transport_rejects_private_pins_without_connecting(self):
        with patch("server.control_plane.https_transport.socket.create_connection") as connect:
            with self.assertRaises(ValueError):
                PinnedHTTPSender()("https://hooks.example.com/", b"{}", {}, ["127.0.0.1"])
            connect.assert_not_called()

    def test_real_tls_rejects_wrong_hostname(self):
        actual_connect = socket.create_connection
        sender = PinnedHTTPSender()
        sender.context = self.context
        with patch("server.control_plane.https_transport.socket.create_connection", lambda address, timeout: actual_connect(self.server.server_address, timeout)):
            with self.assertRaises(ssl.SSLCertVerificationError):
                sender("https://other.example.com/", b"{}", {}, ["93.184.216.34"])

    def test_tls_default_cannot_disable_verification_and_host_cannot_be_overridden(self):
        sender = PinnedHTTPSender()
        self.assertTrue(sender.context.check_hostname)
        self.assertEqual(sender.context.verify_mode, ssl.CERT_REQUIRED)
        with patch("server.control_plane.https_transport.socket.create_connection") as connect:
            with self.assertRaises(ValueError):
                sender("https://hooks.example.com/", b"{}", {"Host": "evil.example.com"}, ["93.184.216.34"])
            connect.assert_not_called()

    def test_total_deadline_stops_a_receiver_trickling_headers(self):
        actual_connect = socket.create_connection
        sender = PinnedHTTPSender(timeout=0.15)
        sender.context = self.context
        started = time.monotonic()
        with patch("server.control_plane.https_transport.socket.create_connection", lambda address, timeout: actual_connect(self.server.server_address, timeout)):
            with self.assertRaises((OSError, http.client.HTTPException)):
                sender("https://hooks.example.com/slow", b"{}", {}, ["93.184.216.34"])
        self.assertLess(time.monotonic() - started, 0.7)


if __name__ == "__main__":
    unittest.main()
