"""Admin endpoints (`/api/v1/admin/*`) for BLACK 0.6 Phase F4 (`ADM-01`).

Covers:
- `POST /api/v1/admin/auth/login`
- `POST /api/v1/admin/auth/mfa/verify`
- `POST /api/v1/admin/auth/logout`
- `GET /api/v1/admin/servers/{server_id}/config`
- `PATCH /api/v1/admin/servers/{server_id}/config` (`If-Match` + `expected_revision` + `request_id` idempotency)
- `POST /api/v1/admin/servers/{server_id}/moderation` (typed `(server_instance_id, connection_id, slot)`)
- `GET /api/v1/admin/servers/{server_id}/moderation/{action_id}`
- `GET /api/v1/admin/servers/{server_id}/bans`
- `DELETE /api/v1/admin/servers/{server_id}/bans/{ban_id}`
- `GET /api/v1/admin/audit-logs`
- `GET /api/v1/admin/outbox`
"""
from __future__ import annotations

import re
from typing import Any, Dict, Optional

import jwt
from fastapi import APIRouter, Depends, Header, Query, Request
from fastapi.responses import JSONResponse

from .admin_auth import (
    ADMIN_COOKIE_NAME,
    DUMMY_PASSWORD_HASH,
    decrypt_admin_totp_secret,
    issue_admin_session_token,
    issue_mfa_challenge_token,
    require_admin_principal,
    require_server_scope,
    verify_admin_password,
    verify_totp_code,
)
from .app import get_request_id
from .config import ControlPlaneConfig
from .control_agent import ControlAgentAdapter
from .models import (
    AdminConfigPatchRequest,
    AdminLoginRequest,
    AdminMfaVerifyRequest,
    AdminModerationRequest,
    ApiError,
)
from .rate_limit import TokenBucketLimiter
from .store import SqliteStore, utc_now_iso

router = APIRouter(prefix="/admin")

STRICT_IF_MATCH_RE = re.compile(r'^"(?:rev-)?([1-9][0-9]*)"$')


def parse_strict_if_match(if_match: Optional[str], expected_revision: int) -> int:
    if if_match is None or not if_match.strip():
        raise ApiError(
            status_code=428,
            code="PRECONDITION_REQUIRED",
            message="Missing required If-Match header.",
        )
    raw = if_match.strip()
    if "," in raw or raw == "*" or raw.startswith("W/"):
        raise ApiError(
            status_code=400,
            code="BAD_REQUEST",
            message="Weak, wildcard, or multi-value If-Match headers are forbidden.",
        )
    m = STRICT_IF_MATCH_RE.match(raw)
    if not m:
        raise ApiError(
            status_code=400,
            code="BAD_REQUEST",
            message='If-Match must be a quoted revision ETag without leading zeros (e.g. "rev-1").',
        )
    parsed_rev = int(m.group(1))
    if parsed_rev != expected_revision:
        raise ApiError(
            status_code=422,
            code="VALIDATION_ERROR",
            message="If-Match revision does not match body expected_revision.",
            details={"if_match_revision": parsed_rev, "expected_revision": expected_revision},
        )
    return parsed_rev


@router.post("/auth/login")
def post_admin_login(payload: AdminLoginRequest, request: Request) -> JSONResponse:
    config: ControlPlaneConfig = request.app.state.config
    store: SqliteStore = request.app.state.store
    limiter: TokenBucketLimiter = request.app.state.limiter
    client_ip = config.extract_client_ip(
        request.client.host if request.client else "127.0.0.1",
        request.headers.get("X-Forwarded-For"),
    )
    limiter.check_admin_auth(client_ip, payload.handle)

    admin_row = store.get_admin_by_handle(payload.handle)
    if not admin_row:
        verify_admin_password(payload.password, DUMMY_PASSWORD_HASH)
        raise ApiError(401, "UNAUTHORIZED", "Invalid admin handle or password.")

    if not admin_row["active"] or not verify_admin_password(payload.password, admin_row["password_hash"]):
        store.append_audit_log(
            request_id=get_request_id(request),
            admin_id=admin_row["admin_id"],
            server_id=None,
            action="admin.auth.login",
            outcome="denied",
            details={"reason": "invalid_password_or_inactive"},
        )
        raise ApiError(401, "UNAUTHORIZED", "Invalid admin handle or password.")

    if not admin_row["mfa_enabled"]:
        raise ApiError(403, "MFA_REQUIRED", "Admin account requires MFA enrollment.")

    challenge = issue_mfa_challenge_token(config, admin_row["admin_id"], admin_row["handle"])
    return JSONResponse(
        status_code=200,
        content={
            "mfa_required": True,
            "mfa_challenge_token": challenge["mfa_challenge_token"],
            "expires_in": challenge["expires_in"],
        },
        headers={"Cache-Control": "no-store"},
    )


@router.post("/auth/mfa/verify")
def post_admin_mfa_verify(payload: AdminMfaVerifyRequest, request: Request) -> JSONResponse:
    config: ControlPlaneConfig = request.app.state.config
    store: SqliteStore = request.app.state.store
    limiter: TokenBucketLimiter = request.app.state.limiter
    client_ip = config.extract_client_ip(
        request.client.host if request.client else "127.0.0.1",
        request.headers.get("X-Forwarded-For"),
    )

    try:
        claims = jwt.decode(
            payload.mfa_challenge_token,
            config.admin_jwt_secret,
            algorithms=["HS256"],
            issuer=config.jwt_issuer,
            audience=config.admin_mfa_audience,
            options={"require": ["iss", "aud", "sub", "handle", "jti", "iat", "exp"]},
            leeway=2,
        )
    except jwt.PyJWTError as exc:
        raise ApiError(401, "UNAUTHORIZED", "Invalid or expired MFA challenge token.") from exc

    admin_id = str(claims["sub"])
    handle = str(claims["handle"])
    challenge_jti = str(claims["jti"])
    iat = float(claims["iat"])

    limiter.check_admin_auth(client_ip, handle)

    if store.is_token_revoked(challenge_jti, "admin", admin_id, iat):
        raise ApiError(401, "UNAUTHORIZED", "MFA challenge token has already been used.")

    admin_row = store.get_admin_by_id(admin_id)
    if not admin_row or not admin_row["active"] or not admin_row["mfa_enabled"]:
        raise ApiError(401, "UNAUTHORIZED", "Admin account is inactive.")

    try:
        totp_secret = decrypt_admin_totp_secret(
            config.data_encryption_key,
            admin_id,
            admin_row["totp_secret_encrypted"],
        )
    except Exception as exc:
        raise ApiError(401, "UNAUTHORIZED", "Unable to verify admin TOTP factor.") from exc

    matched_step = verify_totp_code(totp_secret, payload.totp_code)
    if matched_step is None:
        store.append_audit_log(
            request_id=get_request_id(request),
            admin_id=admin_id,
            server_id=None,
            action="admin.auth.mfa_verify",
            outcome="denied",
            details={"reason": "invalid_totp_code"},
        )
        raise ApiError(401, "UNAUTHORIZED", "Invalid TOTP verification code.")

    if not store.try_advance_admin_totp_step(admin_id, matched_step):
        store.append_audit_log(
            request_id=get_request_id(request),
            admin_id=admin_id,
            server_id=None,
            action="admin.auth.mfa_verify",
            outcome="denied",
            details={"reason": "replayed_totp_step"},
        )
        raise ApiError(401, "UNAUTHORIZED", "TOTP code has already been used in this time window.")

    # Consume the single-use MFA challenge token
    store.revoke_token(challenge_jti, "admin", admin_id, utc_now_iso(300), reason="mfa_challenge_consumed")

    session_bundle = issue_admin_session_token(config, admin_id=admin_id, handle=handle)
    store.append_audit_log(
        request_id=get_request_id(request),
        admin_id=admin_id,
        server_id=None,
        action="admin.auth.mfa_verify",
        outcome="allowed",
        details={"aal": "aal2"},
    )
    resp = JSONResponse(
        status_code=200,
        content={
            "admin_access_token": session_bundle["admin_access_token"],
            "token_type": "bearer",
            "expires_in": session_bundle["expires_in"],
            "csrf_token": session_bundle["csrf_token"],
            "admin": {"admin_id": admin_id, "handle": handle, "aal": "aal2"},
        },
        headers={"Cache-Control": "no-store"},
    )
    resp.set_cookie(
        key=ADMIN_COOKIE_NAME,
        value=session_bundle["admin_access_token"],
        httponly=True,
        secure=True,
        samesite="strict",
        max_age=session_bundle["expires_in"],
        path="/api/v1/admin",
    )
    return resp


@router.post("/auth/logout")
def post_admin_logout(
    request: Request,
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    store.revoke_token(admin["jti"], "admin", admin["admin_id"], utc_now_iso(3600), reason="logout")
    store.append_audit_log(
        request_id=get_request_id(request),
        admin_id=admin["admin_id"],
        server_id=None,
        action="admin.auth.logout",
        outcome="allowed",
    )
    resp = JSONResponse(status_code=200, content={"logged_out": True}, headers={"Cache-Control": "no-store"})
    resp.delete_cookie(ADMIN_COOKIE_NAME, path="/api/v1/admin")
    return resp


@router.get("/servers/{server_id}/config")
def get_admin_server_config(
    server_id: str,
    request: Request,
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    require_server_scope(store, admin, server_id, "config:read")
    state = store.get_server_config(server_id)
    etag = f'"rev-{state["desired_revision"]}"'
    return JSONResponse(
        status_code=200,
        content=state,
        headers={"ETag": etag, "Cache-Control": "no-store"},
    )


@router.patch("/servers/{server_id}/config")
def patch_admin_server_config(
    server_id: str,
    payload: AdminConfigPatchRequest,
    request: Request,
    if_match: Optional[str] = Header(default=None, alias="If-Match"),
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    control_agent: ControlAgentAdapter = request.app.state.control_agent
    require_server_scope(store, admin, server_id, "config:write")
    parse_strict_if_match(if_match, payload.expected_revision)

    status_code, state = store.apply_admin_config_patch(
        server_id=server_id,
        admin_id=admin["admin_id"],
        request_id=payload.request_id,
        expected_revision=payload.expected_revision,
        new_config=payload.config.model_dump(),
        control_agent_apply_fn=control_agent.apply_config,
    )
    etag = f'"rev-{state["desired_revision"]}"'
    return JSONResponse(
        status_code=status_code,
        content=state,
        headers={"ETag": etag, "Cache-Control": "no-store"},
    )


@router.post("/servers/{server_id}/moderation")
def post_admin_moderation(
    server_id: str,
    payload: AdminModerationRequest,
    request: Request,
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    control_agent: ControlAgentAdapter = request.app.state.control_agent
    require_server_scope(store, admin, server_id, "moderation:execute")

    status_code, res = store.create_moderation_action(
        server_id=server_id,
        admin_id=admin["admin_id"],
        request_id=payload.request_id,
        server_instance_id=str(payload.server_instance_id),
        connection_id=payload.connection_id,
        slot=payload.slot,
        action_type=payload.action,
        reason=payload.reason,
        duration_seconds=payload.duration_seconds,
        control_agent_moderate_fn=control_agent.moderate_participant,
    )
    return JSONResponse(
        status_code=status_code,
        content=res,
        headers={"Cache-Control": "no-store"},
    )


@router.get("/servers/{server_id}/moderation/{action_id}")
def get_admin_moderation_action(
    server_id: str,
    action_id: str,
    request: Request,
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    require_server_scope(store, admin, server_id, "moderation:execute")
    res = store.get_moderation_action(server_id, action_id)
    return JSONResponse(status_code=200, content=res, headers={"Cache-Control": "no-store"})


@router.get("/servers/{server_id}/bans")
def get_admin_server_bans(
    server_id: str,
    request: Request,
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    require_server_scope(store, admin, server_id, "moderation:execute")
    bans = store.list_server_bans(server_id)
    return JSONResponse(status_code=200, content={"bans": bans}, headers={"Cache-Control": "no-store"})


@router.delete("/servers/{server_id}/bans/{ban_id}")
def delete_admin_server_ban(
    server_id: str,
    ban_id: str,
    request: Request,
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    require_server_scope(store, admin, server_id, "moderation:execute")
    res = store.revoke_server_ban(server_id, ban_id, admin["admin_id"], get_request_id(request))
    return JSONResponse(status_code=200, content=res, headers={"Cache-Control": "no-store"})


@router.get("/audit-logs")
def get_admin_audit_logs(
    request: Request,
    server_id: str = Query(..., min_length=2, max_length=63),
    limit: int = Query(default=50, ge=1, le=200),
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    require_server_scope(store, admin, server_id, "audit:read")
    logs = store.list_audit_logs(server_id=server_id, limit=limit)
    return JSONResponse(status_code=200, content={"audit_logs": logs}, headers={"Cache-Control": "no-store"})


@router.get("/outbox")
def get_admin_outbox(
    request: Request,
    server_id: str = Query(..., min_length=2, max_length=63),
    status: Optional[str] = Query(default=None),
    limit: int = Query(default=50, ge=1, le=200),
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    require_server_scope(store, admin, server_id, "outbox:read")
    events = store.list_outbox_events(server_id=server_id, status=status, limit=limit)
    return JSONResponse(status_code=200, content={"events": events}, headers={"Cache-Control": "no-store"})
