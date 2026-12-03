"""Separated Admin Authentication, MFA (TOTP RFC 6238 + AES-256-GCM AEAD),
CSRF binding, and per-server scope authorization (`ADM-01`).

Admin identity is strictly separated from player identity:
- Password hashing: `scrypt` (`n=2**14, r=8, p=1`) with random 16-byte salt and
  constant-time dummy verification when a handle is unknown.
- TOTP secret at rest: encrypted with AES-256-GCM (`v1:<b64(nonce)>:<b64(ct)>`)
  and AAD `admin_totp:<admin_id>`.
- TOTP anti-replay: atomic `try_advance_admin_totp_step(admin_id, step)` so a
  6-digit code cannot be replayed within the same 30-second step.
- Session tokens require `aud="black-admin-v1"`, `aal="aal2"`, `"totp"` in `amr`,
  non-revoked `jti`, and `X-CSRF-Token` (HMAC-SHA256 of `jti`) when presented via
  `HttpOnly` cookie.
"""
from __future__ import annotations

import base64
import hashlib
import hmac
import secrets
import struct
import time
import uuid
from typing import Any, Dict, Optional

import jwt
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from fastapi import Header, Request

from .config import ControlPlaneConfig
from .models import ApiError
from .store import SqliteStore

ADMIN_COOKIE_NAME = "black_admin_session"
DUMMY_PASSWORD_HASH = "scrypt$16384$8$1$MDAwMDAwMDAwMDAwMDAwMA==$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="


def hash_admin_password(password: str) -> str:
    salt = secrets.token_bytes(16)
    n, r, p = 16384, 8, 1
    dk = hashlib.scrypt(password.encode("utf-8"), salt=salt, n=n, r=r, p=p, dklen=32)
    s_b64 = base64.b64encode(salt).decode("ascii")
    d_b64 = base64.b64encode(dk).decode("ascii")
    return f"scrypt${n}${r}${p}${s_b64}${d_b64}"


def verify_admin_password(password: str, encoded_hash: str) -> bool:
    try:
        alg, n_s, r_s, p_s, s_b64, d_b64 = encoded_hash.split("$")
        if alg != "scrypt":
            return False
        n, r, p = int(n_s), int(r_s), int(p_s)
        salt = base64.b64decode(s_b64.encode("ascii"))
        expected = base64.b64decode(d_b64.encode("ascii"))
        actual = hashlib.scrypt(password.encode("utf-8"), salt=salt, n=n, r=r, p=p, dklen=len(expected))
        return hmac.compare_digest(actual, expected)
    except Exception:
        return False


def encrypt_aead_secret(key_32: bytes, plaintext: str, aad: str) -> str:
    aes = AESGCM(key_32)
    nonce = secrets.token_bytes(12)
    ct = aes.encrypt(nonce, plaintext.encode("utf-8"), aad.encode("utf-8"))
    n_b64 = base64.urlsafe_b64encode(nonce).decode("ascii")
    c_b64 = base64.urlsafe_b64encode(ct).decode("ascii")
    return f"v1:{n_b64}:{c_b64}"


def decrypt_aead_secret(key_32: bytes, ciphertext: str, aad: str) -> str:
    if not ciphertext or not ciphertext.startswith("v1:"):
        raise ValueError("Unsupported AEAD ciphertext version.")
    _, n_b64, c_b64 = ciphertext.split(":", 2)
    nonce = base64.urlsafe_b64decode(n_b64.encode("ascii"))
    ct = base64.urlsafe_b64decode(c_b64.encode("ascii"))
    aes = AESGCM(key_32)
    pt = aes.decrypt(nonce, ct, aad.encode("utf-8"))
    return pt.decode("utf-8")


def encrypt_admin_totp_secret(key_32: bytes, admin_id: str, totp_base32: str) -> str:
    return encrypt_aead_secret(key_32, totp_base32, f"admin_totp:{admin_id}")


def decrypt_admin_totp_secret(key_32: bytes, admin_id: str, encrypted: str) -> str:
    return decrypt_aead_secret(key_32, encrypted, f"admin_totp:{admin_id}")


def generate_totp_code(base32_secret: str, timestamp: Optional[int] = None, period: int = 30) -> str:
    ts = int(timestamp if timestamp is not None else time.time())
    step = ts // period
    return _hotp(base32_secret, step)


def _hotp(base32_secret: str, counter: int) -> str:
    cleaned = base32_secret.strip().replace(" ", "").upper()
    pad = "=" * ((8 - (len(cleaned) % 8)) % 8)
    key = base64.b32decode((cleaned + pad).encode("ascii"))
    msg = struct.pack(">Q", counter)
    digest = hmac.new(key, msg, hashlib.sha1).digest()
    offset = digest[-1] & 0x0F
    code_int = (struct.unpack(">I", digest[offset : offset + 4])[0] & 0x7FFFFFFF) % 1000000
    return f"{code_int:06d}"


def verify_totp_code(base32_secret: str, code: str, timestamp: Optional[int] = None, period: int = 30) -> Optional[int]:
    """Return matched TOTP step integer if `code` matches current or +-1 step, else None."""
    if not code or len(code) != 6 or not code.isdigit():
        return None
    ts = int(timestamp if timestamp is not None else time.time())
    current_step = ts // period
    for delta in (0, -1, 1):
        step = current_step + delta
        expected = _hotp(base32_secret, step)
        if hmac.compare_digest(code.encode("ascii"), expected.encode("ascii")):
            return step
    return None


def compute_csrf_token(config: ControlPlaneConfig, session_jti: str) -> str:
    return hmac.new(
        config.admin_jwt_secret.encode("utf-8"),
        f"csrf:{session_jti}".encode("utf-8"),
        hashlib.sha256,
    ).hexdigest()


def issue_mfa_challenge_token(config: ControlPlaneConfig, admin_id: str, handle: str) -> Dict[str, Any]:
    now = int(time.time())
    exp = now + int(config.mfa_challenge_ttl_seconds)
    jti = str(uuid.uuid4())
    payload = {
        "iss": config.jwt_issuer,
        "aud": config.admin_mfa_audience,
        "sub": str(admin_id),
        "handle": handle,
        "aal": "aal1",
        "amr": ["pwd"],
        "jti": jti,
        "iat": now,
        "exp": exp,
    }
    token = jwt.encode(payload, config.admin_jwt_secret, algorithm="HS256")
    return {"mfa_challenge_token": token, "expires_in": config.mfa_challenge_ttl_seconds, "jti": jti, "exp": exp}


def issue_admin_session_token(
    config: ControlPlaneConfig,
    *,
    admin_id: str,
    handle: str,
    aal: str = "aal2",
    amr: Optional[list[str]] = None,
    ttl_seconds: Optional[int] = None,
) -> Dict[str, Any]:
    now = int(time.time())
    ttl = int(ttl_seconds if ttl_seconds is not None else config.admin_token_ttl_seconds)
    exp = now + ttl
    jti = str(uuid.uuid4())
    payload = {
        "iss": config.jwt_issuer,
        "aud": config.admin_jwt_audience,
        "sub": str(admin_id),
        "handle": handle,
        "role": "admin",
        "aal": aal,
        "amr": amr if amr is not None else ["pwd", "totp"],
        "jti": jti,
        "iat": now,
        "exp": exp,
    }
    token = jwt.encode(payload, config.admin_jwt_secret, algorithm="HS256")
    csrf = compute_csrf_token(config, jti)
    return {
        "admin_access_token": token,
        "token_type": "bearer",
        "expires_in": ttl,
        "jti": jti,
        "exp": exp,
        "csrf_token": csrf,
    }


def require_admin_principal(
    request: Request,
    authorization: Optional[str] = Header(default=None),
    x_csrf_token: Optional[str] = Header(default=None, alias="X-CSRF-Token"),
) -> Dict[str, Any]:
    config: ControlPlaneConfig = request.app.state.config
    store: SqliteStore = request.app.state.store
    if not getattr(store, "available", True):
        raise ApiError(503, "STORAGE_UNAVAILABLE", "Database storage unavailable.", headers={"Retry-After": "5"})

    token = None
    using_cookie = False
    if authorization and authorization.strip().lower().startswith("bearer "):
        token = authorization.strip().split(" ", 1)[1].strip()
    elif ADMIN_COOKIE_NAME in request.cookies:
        token = request.cookies.get(ADMIN_COOKIE_NAME)
        using_cookie = True

    if not token:
        raise ApiError(401, "UNAUTHORIZED", "Missing admin credentials.")

    # First check if a player token was mistakenly sent to an admin endpoint
    try:
        unverified = jwt.decode(token, options={"verify_signature": False})
    except jwt.PyJWTError as exc:
        raise ApiError(401, "UNAUTHORIZED", "Malformed admin token.") from exc

    aud = unverified.get("aud")
    if aud == config.player_jwt_audience:
        raise ApiError(403, "FORBIDDEN", "Player tokens are forbidden on admin endpoints.")
    if aud == config.admin_mfa_audience:
        raise ApiError(403, "MFA_REQUIRED", "MFA challenge token has not completed TOTP verification.")

    try:
        claims = jwt.decode(
            token,
            config.admin_jwt_secret,
            algorithms=["HS256"],
            issuer=config.jwt_issuer,
            audience=config.admin_jwt_audience,
            options={"require": ["iss", "aud", "sub", "jti", "iat", "exp", "aal", "amr"]},
            leeway=2,
        )
    except jwt.ExpiredSignatureError as exc:
        raise ApiError(401, "UNAUTHORIZED", "Admin token has expired.") from exc
    except jwt.PyJWTError as exc:
        raise ApiError(401, "UNAUTHORIZED", "Invalid admin token.") from exc

    admin_id = str(claims.get("sub", ""))
    jti = str(claims.get("jti", ""))
    iat = float(claims.get("iat", 0))
    aal = claims.get("aal")
    amr = claims.get("amr") or []

    if aal != "aal2" or not any(m in ("totp", "mfa") for m in amr):
        raise ApiError(403, "MFA_REQUIRED", "Admin endpoint requires verified MFA (aal2).")

    if store.is_token_revoked(jti, "admin", admin_id, iat):
        raise ApiError(401, "UNAUTHORIZED", "Admin session has been revoked.")

    admin_row = store.get_admin_by_id(admin_id)
    if not admin_row or not admin_row["active"]:
        raise ApiError(401, "UNAUTHORIZED", "Admin account is inactive.")
    if not admin_row["mfa_enabled"]:
        raise ApiError(403, "MFA_REQUIRED", "Admin account does not have MFA enabled.")

    if using_cookie and request.method.upper() in ("POST", "PUT", "PATCH", "DELETE"):
        expected_csrf = compute_csrf_token(config, jti)
        if not x_csrf_token or not hmac.compare_digest(x_csrf_token.encode("utf-8"), expected_csrf.encode("utf-8")):
            raise ApiError(403, "FORBIDDEN", "Missing or invalid X-CSRF-Token for cookie-authenticated admin request.")

    return {
        "admin_id": admin_id,
        "handle": admin_row["handle"],
        "jti": jti,
        "iat": int(iat),
        "exp": int(claims["exp"]),
    }


def require_server_scope(store: SqliteStore, admin_principal: Dict[str, Any], server_id: str, required_scope: str) -> None:
    scopes = store.get_admin_server_scopes(admin_principal["admin_id"], server_id)
    if required_scope not in scopes:
        store.append_audit_log(
            request_id=str(uuid.uuid4()),
            admin_id=admin_principal["admin_id"],
            server_id=server_id,
            action=f"authz.{required_scope}",
            outcome="denied",
            details={"required_scope": required_scope, "granted_scopes": scopes},
        )
        raise ApiError(
            403,
            "SERVER_SCOPE_DENIED",
            f"Admin does not have '{required_scope}' permission for server '{server_id}'.",
        )
