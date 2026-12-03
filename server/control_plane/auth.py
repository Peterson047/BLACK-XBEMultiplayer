"""Player & Service Authentication for BLACK 0.6 Phase F4 Control Plane.

Validates JWT signature, issuer, audience (`black-player-v1`), expiration,
revocation (`token_revocations` + `subject_revocations`), and active profile
status (`deleted_at IS NULL`) and durable-session family revocation. The API
issues BLACK-scoped player tokens with its own signing key; a Supabase database
connection does not make external Supabase Auth JWTs valid BLACK credentials.
"""
from __future__ import annotations

import time
import uuid
from typing import Any, Dict, Optional

import jwt
from fastapi import Header, Request

from .config import ControlPlaneConfig
from .models import ApiError
from .store import SqliteStore, utc_now_iso


def issue_player_jwt(
    config: ControlPlaneConfig,
    *,
    player_id: str,
    public_id: str,
    ttl_seconds: Optional[int] = None,
    now_ts: Optional[int] = None,
    jti: Optional[str] = None,
    session_family_id: Optional[str] = None,
) -> Dict[str, Any]:
    iat = int(now_ts if now_ts is not None else time.time())
    ttl = int(ttl_seconds if ttl_seconds is not None else config.player_token_ttl_seconds)
    exp = iat + ttl
    token_jti = jti or str(uuid.uuid4())
    payload = {
        "iss": config.jwt_issuer,
        "aud": config.player_jwt_audience,
        "sub": str(player_id),
        "public_id": str(public_id),
        "role": "authenticated",
        "is_anonymous": True,
        "jti": token_jti,
        "iat": iat,
        "exp": exp,
    }
    if session_family_id:
        payload["session_family_id"] = session_family_id
    token = jwt.encode(payload, config.jwt_secret, algorithm="HS256")
    return {
        "access_token": token,
        "token_type": "bearer",
        "expires_in": ttl,
        "jti": token_jti,
        "exp": exp,
        "exp_iso": utc_now_iso(ttl),
    }


def verify_player_jwt(
    token: str,
    config: ControlPlaneConfig,
    store: SqliteStore,
) -> Dict[str, Any]:
    if not getattr(store, "available", True):
        raise ApiError(
            503,
            "STORAGE_UNAVAILABLE",
            "Database storage unavailable during authentication.",
            headers={"Retry-After": "5"},
        )
    if getattr(config, "auth_outage", False):
        raise ApiError(
            503,
            "AUTH_UNAVAILABLE",
            "Authentication service is temporarily unavailable.",
            headers={"Retry-After": "5"},
        )
    if not token:
        raise ApiError(401, "UNAUTHORIZED", "Missing bearer token.")

    try:
        header = jwt.get_unverified_header(token)
    except jwt.PyJWTError as exc:
        raise ApiError(401, "UNAUTHORIZED", "Malformed JWT header.") from exc

    if header.get("alg") != "HS256":
        raise ApiError(401, "UNAUTHORIZED", "Unsupported JWT signing algorithm.")

    try:
        claims = jwt.decode(
            token,
            config.jwt_secret,
            algorithms=["HS256"],
            issuer=config.jwt_issuer,
            audience=config.player_jwt_audience,
            options={"require": ["iss", "aud", "sub", "jti", "iat", "exp"]},
            leeway=2,
        )
    except jwt.ExpiredSignatureError as exc:
        raise ApiError(401, "UNAUTHORIZED", "Player token has expired.") from exc
    except jwt.PyJWTError as exc:
        raise ApiError(401, "UNAUTHORIZED", "Invalid player token.") from exc

    # Explicitly ignore any user_metadata claim for authorization
    player_id = str(claims.get("sub", ""))
    jti = str(claims.get("jti", ""))
    iat = float(claims.get("iat", 0))
    if not player_id or not jti:
        raise ApiError(401, "UNAUTHORIZED", "Token missing subject or JTI.")

    family_id = claims.get("session_family_id")
    if family_id is not None:
        try:
            family_id = str(uuid.UUID(family_id))
        except (ValueError, TypeError, AttributeError) as exc:
            raise ApiError(401, "UNAUTHORIZED", "Invalid session family.") from exc

    err_msg, profile = store.verify_player_session_state(
        player_id=player_id,
        jti=jti,
        family_id=family_id,
        iat_ts=iat,
    )
    if err_msg or not profile:
        raise ApiError(401, "UNAUTHORIZED", err_msg or "Player profile is deleted or inactive.")

    return {
        "player_id": player_id,
        "public_id": profile["public_id"],
        "nickname": profile["nickname"],
        "created_at": profile["created_at"],
        "updated_at": profile["updated_at"],
        "jti": jti,
        "iat": int(iat),
        "exp": int(claims["exp"]),
    }


def extract_bearer_token(authorization: Optional[str]) -> str:
    if not authorization or not isinstance(authorization, str):
        raise ApiError(401, "UNAUTHORIZED", "Missing Authorization header.")
    parts = authorization.strip().split(" ", 1)
    if len(parts) != 2 or parts[0].lower() != "bearer" or not parts[1].strip():
        raise ApiError(401, "UNAUTHORIZED", "Authorization header must be 'Bearer <token>'.")
    return parts[1].strip()


def require_player_principal(
    request: Request,
    authorization: Optional[str] = Header(default=None),
) -> Dict[str, Any]:
    token = extract_bearer_token(authorization)
    config: ControlPlaneConfig = request.app.state.config
    store: SqliteStore = request.app.state.store
    return verify_player_jwt(token, config, store)


def require_service_principal(
    request: Request,
    authorization: Optional[str] = Header(default=None),
    x_server_id: Optional[str] = Header(default=None, alias="X-Server-Id"),
) -> str:
    if not x_server_id or not x_server_id.strip():
        raise ApiError(401, "UNAUTHORIZED", "Missing X-Server-Id header.")
    secret = extract_bearer_token(authorization)
    store: SqliteStore = request.app.state.store
    server_id = x_server_id.strip()
    if not store.verify_server_credential(server_id, secret):
        raise ApiError(401, "UNAUTHORIZED", "Invalid or inactive server credential.")
    return server_id
