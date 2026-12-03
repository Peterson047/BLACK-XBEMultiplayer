"""Bounded HTTPS POST transport. DNS is validated upstream and never resolved again.

The TCP connection uses an approved numeric address while TLS SNI, certificate
verification and HTTP Host retain the original hostname. Environment proxy
settings and redirects are deliberately not used.
"""
from __future__ import annotations

import http.client
import socket
import ssl
import threading
import time
from urllib.parse import urlsplit

from .ssrf import is_public_routable_ip, validate_webhook_destination_url

MAX_REQUEST_BYTES = 256 * 1024
MAX_RESPONSE_BYTES = 64 * 1024


class _PinnedHTTPSConnection(http.client.HTTPSConnection):
    def __init__(self, hostname: str, address: str, *, context: ssl.SSLContext, timeout: float = 10.0):
        super().__init__(hostname, 443, timeout=timeout, context=context)
        self._address = address
        self.deadline = time.monotonic() + timeout
        self._active_socket = None

    def abort(self):
        # A socket timeout is per recv(), so it alone does not stop a receiver
        # trickling headers/body forever. Shutdown interrupts buffered HTTP I/O
        # at the whole-request deadline, including the TLS handshake.
        active = self._active_socket
        if active is not None:
            try:
                active.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def remaining(self):
        remaining = self.deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("HTTPS request deadline exceeded")
        return remaining

    def connect(self):
        raw = socket.create_connection((self._address, 443), self.remaining())
        self._active_socket = raw
        try:
            self.sock = self._context.wrap_socket(raw, server_hostname=self.host, do_handshake_on_connect=False)
            self._active_socket = self.sock
            self.sock.settimeout(self.remaining())
            self.sock.do_handshake()
        except BaseException:
            if self.sock is not None:
                self.sock.close()
            raw.close()
            raise


class PinnedHTTPSender:
    """Callable compatible with OutboxWorker.http_sender. No development bypass."""
    def __init__(self, *, timeout: float = 10.0):
        if not 0 < timeout <= 30:
            raise ValueError("HTTPS timeout must be in (0, 30]")
        self.timeout = timeout
        self.context = ssl.create_default_context()
        self.context.minimum_version = ssl.TLSVersion.TLSv1_2

    def __call__(self, url: str, body: bytes, headers: dict, pinned_ips: list[str]):
        if not isinstance(body, bytes) or len(body) > MAX_REQUEST_BYTES:
            raise ValueError("Webhook payload exceeds transport limit")
        if not pinned_ips or len(pinned_ips) > 16 or any(not is_public_routable_ip(ip) for ip in pinned_ips):
            raise ValueError("HTTPS transport requires public pinned addresses")
        if any(str(name).lower() in {"host", "connection", "proxy-authorization", "transfer-encoding"} for name in headers):
            raise ValueError("Transport headers cannot override connection authority")
        normalized, _ = validate_webhook_destination_url(url, resolver=lambda *_: pinned_ips)
        target = urlsplit(normalized)
        path = target.path or "/"
        if target.query:
            path += "?" + target.query
        # One address per attempt: retries are persisted by the outbox, not an
        # unbounded nested retry loop which could duplicate a successful POST.
        conn = _PinnedHTTPSConnection(target.hostname, pinned_ips[0], context=self.context, timeout=self.timeout)
        deadline = threading.Timer(self.timeout, conn.abort)
        deadline.daemon = True
        deadline.start()
        try:
            conn.request("POST", path, body=body, headers=headers)
            conn.sock.settimeout(conn.remaining())
            response = conn.getresponse()
            status = response.status
            response_headers = dict(response.getheaders())
            if sum(len(name) + len(value) for name, value in response_headers.items()) > 16 * 1024:
                raise ValueError("Webhook response headers exceed transport limit")
            content = response.read(MAX_RESPONSE_BYTES + 1)
            conn.remaining()
            if len(content) > MAX_RESPONSE_BYTES:
                raise ValueError("Webhook response exceeds transport limit")
            return status, response_headers
        finally:
            deadline.cancel()
            conn.close()
