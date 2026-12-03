"""Generic Webhook HMAC-SHA256 Signing, Anti-Poisoning Receiver Verification,
and AEAD Secret Storage for BLACK 0.6 Phase F4 (`EVT-02`).

Implements `docs/v0.6/CONTRATOS-F4.md` §4.2:
- Raw-body HMAC-SHA256 signing:
    `signing_input = f"{timestamp}.{event_id}.".encode("utf-8") + raw_body_bytes`
    `signature = "sha256=" + hmac.new(secret.encode("utf-8"), signing_input, hashlib.sha256).hexdigest()`
- Strict receiver verification order (anti-poisoning):
  1. Check required headers & strict formats (`X-Black-Event-Id` UUID, `X-Black-Event-Type`,
     `X-Black-Timestamp` `^[0-9]{1,12}$`, `X-Black-Signature-256` `^sha256=[0-9a-f]{64}$`).
  2. Check timestamp window: `now_utc_unix - 300 <= timestamp <= now_utc_unix + 60` (max span 361s).
  3. Compute and verify HMAC with `hmac.compare_digest` over `raw_body_bytes` BEFORE consulting or
     mutating the anti-replay cache and BEFORE parsing JSON.
  4. Check anti-replay cache (`TTL >= 3600s`); reject if `event_id` already seen.
  5. Parse JSON, verify `body["event_id"] == X-Black-Event-Id` and `body["event_type"] == X-Black-Event-Type`,
     and record `event_id` in the anti-replay cache.
"""
from __future__ import annotations

import hashlib
import hmac
import json
import re
import time
import uuid
from typing import Any, Dict, Mapping, Optional

from .admin_auth import decrypt_aead_secret, encrypt_aead_secret

TIMESTAMP_RE = re.compile(r"^[0-9]{1,12}$")
SIGNATURE_RE = re.compile(r"^sha256=[0-9a-f]{64}$")
PAST_WINDOW_SECONDS = 300
FUTURE_SKEW_SECONDS = 60
REPLAY_CACHE_TTL_SECONDS = 3600


def encrypt_webhook_secret(key_32: bytes, destination_id: str, server_id: str, secret: str) -> str:
    aad = f"webhook_secret:{destination_id}:{server_id}"
    return encrypt_aead_secret(key_32, secret, aad)


def decrypt_webhook_secret(key_32: bytes, destination_id: str, server_id: str, ciphertext: str) -> str:
    aad = f"webhook_secret:{destination_id}:{server_id}"
    return decrypt_aead_secret(key_32, ciphertext, aad)


def sign_webhook_payload(
    *,
    secret: str,
    event_id: str,
    event_type: str,
    raw_body_bytes: bytes,
    timestamp: Optional[int] = None,
) -> Dict[str, str]:
    ts = int(timestamp if timestamp is not None else time.time())
    signing_input = f"{ts}.{event_id}.".encode("utf-8") + raw_body_bytes
    digest = hmac.new(secret.encode("utf-8"), signing_input, hashlib.sha256).hexdigest()
    return {
        "Content-Type": "application/json; charset=utf-8",
        "User-Agent": "BLACK-Outbox/0.6",
        "X-Black-Event-Id": str(event_id),
        "X-Black-Event-Type": str(event_type),
        "X-Black-Timestamp": str(ts),
        "X-Black-Signature-256": f"sha256={digest}",
    }


class WebhookReplayCache:
    def __init__(self, ttl_seconds: int = REPLAY_CACHE_TTL_SECONDS) -> None:
        self.ttl_seconds = max(REPLAY_CACHE_TTL_SECONDS, int(ttl_seconds))
        self._seen: Dict[str, int] = {}

    def _prune(self, now_ts: int) -> None:
        expired = [eid for eid, exp in self._seen.items() if exp <= now_ts]
        for eid in expired:
            self._seen.pop(eid, None)

    def contains(self, event_id: str, now_ts: int) -> bool:
        self._prune(now_ts)
        return event_id in self._seen

    def record(self, event_id: str, now_ts: int) -> None:
        self._prune(now_ts)
        self._seen[event_id] = now_ts + self.ttl_seconds


def verify_webhook_delivery(
    *,
    secret: str,
    headers: Mapping[str, str],
    raw_body_bytes: bytes,
    replay_cache: WebhookReplayCache,
    now_ts: Optional[int] = None,
) -> Dict[str, Any]:
    """Verify incoming webhook delivery using strict anti-poisoning order."""
    # Case-insensitive header lookup
    h_lower = {k.lower(): v for k, v in headers.items()}
    event_id = h_lower.get("x-black-event-id", "")
    event_type = h_lower.get("x-black-event-type", "")
    ts_str = h_lower.get("x-black-timestamp", "")
    sig_str = h_lower.get("x-black-signature-256", "")

    # Step 1: Strict header presence & format validation
    if not event_id or not event_type or not ts_str or not sig_str:
        raise ValueError("MISSING_HEADERS:Required X-Black-* headers missing")
    try:
        uuid.UUID(event_id)
    except ValueError as exc:
        raise ValueError("INVALID_HEADER:X-Black-Event-Id is not a valid UUID") from exc
    if not TIMESTAMP_RE.fullmatch(ts_str):
        raise ValueError("INVALID_HEADER:X-Black-Timestamp must be strict ASCII digits")
    if not SIGNATURE_RE.fullmatch(sig_str):
        raise ValueError("INVALID_HEADER:X-Black-Signature-256 format invalid")

    # Step 2: Check timestamp window [now - 300, now + 60] (span 361s)
    now = int(now_ts if now_ts is not None else time.time())
    ts = int(ts_str)
    if not (now - PAST_WINDOW_SECONDS <= ts <= now + FUTURE_SKEW_SECONDS):
        raise ValueError("TIMESTAMP_OUT_OF_WINDOW:Webhook timestamp outside allowed [-300s, +60s] window")

    # Step 3: Verify HMAC-SHA256 over raw_body_bytes BEFORE consulting or mutating replay_cache
    signing_input = f"{ts}.{event_id}.".encode("utf-8") + raw_body_bytes
    expected_sig = "sha256=" + hmac.new(secret.encode("utf-8"), signing_input, hashlib.sha256).hexdigest()
    if not hmac.compare_digest(sig_str.encode("ascii"), expected_sig.encode("ascii")):
        raise ValueError("INVALID_SIGNATURE:HMAC-SHA256 signature mismatch")

    # Step 4: Check anti-replay cache (only after valid HMAC)
    if replay_cache.contains(event_id, now):
        raise ValueError("REPLAYED_EVENT:Event ID already processed")

    # Step 5: Decode JSON, confirm body event_id & event_type match headers, and record in cache
    try:
        body = json.loads(raw_body_bytes.decode("utf-8"))
    except Exception as exc:
        raise ValueError("INVALID_JSON:Malformed JSON payload") from exc
    if not isinstance(body, dict):
        raise ValueError("INVALID_JSON:Webhook payload must be a JSON object")
    if str(body.get("event_id")) != event_id or str(body.get("event_type")) != event_type:
        raise ValueError("ENVELOPE_MISMATCH:Body event_id or event_type does not match signed headers")

    replay_cache.record(event_id, now)
    return body
