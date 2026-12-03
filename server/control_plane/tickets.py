"""Compact single-use HMAC-SHA256 Join Ticket codec (`BLACK-JOIN-TICKET-V1`).

Format:
  `<b64url(header)>.<b64url(payload)>.<b64url(hmac_sha256(signing_input))>`
Stdlib-only so `server/web_bridge.py` can also import or mirror it without
adding external dependencies to `Dockerfile.bridge`.
"""
from __future__ import annotations

import base64
import hashlib
import hmac
import json
import time
import uuid
from typing import Any, Dict, Optional

TICKET_TYP = "BLACK-JOIN-TICKET-V1"
TICKET_ALG = "HS256"
TICKET_ISS = "black-control-plane"
TICKET_AUD = "black-bridge-v1"
CLOCK_SKEW_SECONDS = 5


def _b64url_encode(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def _b64url_decode(segment: str) -> bytes:
    if not segment or any(c not in "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_" for c in segment):
        raise ValueError("Invalid base64url segment")
    pad = "=" * ((4 - (len(segment) % 4)) % 4)
    return base64.urlsafe_b64decode((segment + pad).encode("ascii"))


def issue_join_ticket(
    secret: str,
    *,
    player_id: str,
    public_id: str,
    nickname: str,
    server_id: str,
    server_instance_id: str,
    mode: str,
    room_action: str,
    room_code: Optional[str] = None,
    ttl_seconds: int = 60,
    now_ts: Optional[int] = None,
    jti: Optional[str] = None,
    issuer: str = TICKET_ISS,
    audience: str = TICKET_AUD,
) -> Dict[str, Any]:
    if not secret or len(secret.encode("utf-8")) < 32:
        raise ValueError("Bridge ticket secret must be at least 32 bytes.")
    iat = int(now_ts if now_ts is not None else time.time())
    exp = iat + int(ttl_seconds)
    ticket_jti = jti or str(uuid.uuid4())
    header = {"alg": TICKET_ALG, "typ": TICKET_TYP}
    payload = {
        "iss": issuer,
        "aud": audience,
        "jti": ticket_jti,
        "sub": str(player_id),
        "public_id": str(public_id),
        "nickname": str(nickname),
        "server_id": str(server_id),
        "server_instance_id": str(server_instance_id),
        "mode": str(mode),
        "room_action": str(room_action),
        "room_code": room_code,
        "iat": iat,
        "exp": exp,
    }
    h_b64 = _b64url_encode(json.dumps(header, separators=(",", ":"), sort_keys=True).encode("utf-8"))
    p_b64 = _b64url_encode(json.dumps(payload, separators=(",", ":")).encode("utf-8"))
    signing_input = f"{h_b64}.{p_b64}".encode("ascii")
    sig = hmac.new(secret.encode("utf-8"), signing_input, hashlib.sha256).digest()
    s_b64 = _b64url_encode(sig)
    return {
        "ticket": f"{h_b64}.{p_b64}.{s_b64}",
        "jti": ticket_jti,
        "iat": iat,
        "exp": exp,
        "expires_in": ttl_seconds,
        "server_instance_id": str(server_instance_id),
        "payload": payload,
    }


def verify_join_ticket(
    ticket: str,
    secret: str,
    *,
    expected_server_id: Optional[str] = None,
    expected_instance_id: Optional[str] = None,
    expected_mode: Optional[str] = None,
    now_ts: Optional[int] = None,
    issuer: str = TICKET_ISS,
    audience: str = TICKET_AUD,
) -> Dict[str, Any]:
    """Verify signature, header, claims, expiry, and instance binding.

    Raises ValueError with an explicit error code prefix:
      - `INVALID_TOKEN:...`
      - `EXPIRED:...`
      - `INSTANCE_MISMATCH:...`
    """
    if not secret or len(secret.encode("utf-8")) < 32:
        raise ValueError("INVALID_TOKEN:Ticket secret not configured")
    if not isinstance(ticket, str) or ticket.count(".") != 2 or len(ticket) > 1536:
        raise ValueError("INVALID_TOKEN:Malformed compact ticket")
    h_b64, p_b64, s_b64 = ticket.split(".")
    try:
        actual_sig = _b64url_decode(s_b64)
    except Exception as exc:
        raise ValueError("INVALID_TOKEN:Invalid signature encoding") from exc
    signing_input = f"{h_b64}.{p_b64}".encode("ascii")
    expected_sig = hmac.new(secret.encode("utf-8"), signing_input, hashlib.sha256).digest()
    if not hmac.compare_digest(actual_sig, expected_sig):
        raise ValueError("INVALID_TOKEN:Signature mismatch")

    try:
        header = json.loads(_b64url_decode(h_b64).decode("utf-8"))
        payload = json.loads(_b64url_decode(p_b64).decode("utf-8"))
    except Exception as exc:
        raise ValueError("INVALID_TOKEN:Malformed ticket JSON") from exc

    if not isinstance(header, dict) or header.get("alg") != TICKET_ALG or header.get("typ") != TICKET_TYP:
        raise ValueError("INVALID_TOKEN:Unsupported ticket header")
    if not isinstance(payload, dict):
        raise ValueError("INVALID_TOKEN:Invalid ticket payload")

    required_fields = {
        "iss",
        "aud",
        "jti",
        "sub",
        "public_id",
        "nickname",
        "server_id",
        "server_instance_id",
        "mode",
        "room_action",
        "iat",
        "exp",
    }
    if not required_fields.issubset(payload.keys()):
        raise ValueError("INVALID_TOKEN:Missing required ticket claims")

    if payload.get("iss") != issuer or payload.get("aud") != audience:
        raise ValueError("INVALID_TOKEN:Issuer or audience mismatch")

    try:
        iat = int(payload["iat"])
        exp = int(payload["exp"])
    except (TypeError, ValueError) as exc:
        raise ValueError("INVALID_TOKEN:Non-integer timestamps") from exc

    if exp <= iat or (exp - iat) > 120:
        raise ValueError("INVALID_TOKEN:Invalid ticket lifetime")

    now = int(now_ts if now_ts is not None else time.time())
    if now > exp + CLOCK_SKEW_SECONDS:
        raise ValueError("EXPIRED:Join ticket has expired")
    if iat > now + CLOCK_SKEW_SECONDS:
        raise ValueError("INVALID_TOKEN:Join ticket issued in the future")

    if expected_server_id and payload.get("server_id") != expected_server_id:
        raise ValueError("INSTANCE_MISMATCH:Server ID mismatch")
    if expected_instance_id and str(payload.get("server_instance_id")) != str(expected_instance_id):
        raise ValueError("INSTANCE_MISMATCH:Server instance mismatch")
    if expected_mode and payload.get("mode") != expected_mode:
        raise ValueError("INSTANCE_MISMATCH:Game mode mismatch")

    return payload
