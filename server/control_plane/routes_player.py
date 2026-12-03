"""Player endpoints (`/api/v1/auth/anonymous`, `/api/v1/me*`, `/api/v1/sessions/join-ticket`)."""
from __future__ import annotations

from typing import Any, Dict, Literal

from fastapi import APIRouter, Depends, Query, Request
from fastapi.responses import JSONResponse
from pydantic import BaseModel, ConfigDict, Field

from .auth import issue_player_jwt, require_player_principal
from .config import ControlPlaneConfig
from .models import (
    AnonymousAuthRequest,
    ApiError,
    JoinTicketRequest,
    PreferencesPutRequest,
    ProfilePatchRequest,
)
from .rate_limit import TokenBucketLimiter
from .store import SqliteStore, utc_now_iso
from .tickets import issue_join_ticket

router = APIRouter()


class RefreshRequest(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)
    refresh_token: str = Field(min_length=40, max_length=128)


@router.post("/auth/anonymous")
def post_anonymous_auth(payload: AnonymousAuthRequest, request: Request) -> JSONResponse:
    config: ControlPlaneConfig = request.app.state.config
    store: SqliteStore = request.app.state.store
    limiter: TokenBucketLimiter = request.app.state.limiter
    if getattr(config, "auth_outage", False):
        raise ApiError(
            503,
            "AUTH_UNAVAILABLE",
            "Authentication service is temporarily unavailable.",
            headers={"Retry-After": "5"},
        )
    client_ip = config.extract_client_ip(
        request.client.host if request.client else "127.0.0.1",
        request.headers.get("X-Forwarded-For"),
    )
    origin = request.headers.get("Origin", "")
    limiter.check_anonymous_bootstrap(client_ip, origin)

    with store._lock:
        profile = store.create_anonymous_player(nickname=payload.nickname)
        refresh = store.create_refresh_token(profile["id"], config.refresh_token_ttl_seconds)
    family_id = refresh.pop("family_id")
    token_bundle = issue_player_jwt(
        config,
        player_id=profile["id"],
        public_id=profile["public_id"],
        session_family_id=family_id,
    )
    return JSONResponse(
        status_code=201,
        content={
            "access_token": token_bundle["access_token"],
            "token_type": "bearer",
            "expires_in": token_bundle["expires_in"],
            **refresh,
            "profile": {
                "public_id": profile["public_id"],
                "nickname": profile["nickname"],
            },
        },
        headers={"Cache-Control": "no-store"},
    )


@router.post("/auth/refresh")
def post_refresh(payload: RefreshRequest, request: Request) -> JSONResponse:
    config = request.app.state.config
    store = request.app.state.store
    client_ip = config.extract_client_ip(request.client.host if request.client else None, request.headers.get("X-Forwarded-For"))
    request.app.state.limiter.check(f"refresh:ip:{client_ip}", 30.0, 30.0)
    result = store.rotate_refresh_token(payload.refresh_token, config.refresh_token_ttl_seconds)
    profile = result.pop("profile")
    family_id = result.pop("family_id")
    bundle = issue_player_jwt(config, player_id=profile["id"], public_id=profile["public_id"], session_family_id=family_id)
    return JSONResponse(content={
        "access_token": bundle["access_token"], "token_type": "bearer", "expires_in": bundle["expires_in"],
        **result, "profile": {"public_id": profile["public_id"], "nickname": profile["nickname"]},
    }, headers={"Cache-Control": "no-store"})


@router.get("/me")
def get_me(
    request: Request,
    principal: Dict[str, Any] = Depends(require_player_principal),
) -> JSONResponse:
    limiter: TokenBucketLimiter = request.app.state.limiter
    limiter.check_player_me(principal["player_id"])
    return JSONResponse(
        status_code=200,
        content={
            "public_id": principal["public_id"],
            "nickname": principal["nickname"],
            "created_at": principal["created_at"],
            "updated_at": principal["updated_at"],
        },
        headers={"Cache-Control": "no-store"},
    )


@router.patch("/me/profile")
def patch_me_profile(
    payload: ProfilePatchRequest,
    request: Request,
    principal: Dict[str, Any] = Depends(require_player_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    limiter: TokenBucketLimiter = request.app.state.limiter
    limiter.check_player_me(principal["player_id"])
    updated = store.update_player_nickname(principal["player_id"], payload.nickname)
    return JSONResponse(
        status_code=200,
        content={
            "public_id": updated["public_id"],
            "nickname": updated["nickname"],
            "created_at": updated["created_at"],
            "updated_at": updated["updated_at"],
        },
        headers={"Cache-Control": "no-store"},
    )


@router.get("/me/preferences")
def get_me_preferences(
    request: Request,
    mode: Literal["tdm", "coop", "global"] = Query(default="global"),
    principal: Dict[str, Any] = Depends(require_player_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    limiter: TokenBucketLimiter = request.app.state.limiter
    limiter.check_player_me(principal["player_id"])
    prefs = store.get_player_preferences(principal["player_id"], mode)
    return JSONResponse(
        status_code=200,
        content=prefs,
        headers={"Cache-Control": "no-store"},
    )


@router.put("/me/preferences")
def put_me_preferences(
    payload: PreferencesPutRequest,
    request: Request,
    principal: Dict[str, Any] = Depends(require_player_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    limiter: TokenBucketLimiter = request.app.state.limiter
    limiter.check_player_me(principal["player_id"])
    saved = store.put_player_preferences(
        principal["player_id"],
        payload.mode,
        payload.schema_version,
        payload.settings,
    )
    return JSONResponse(
        status_code=200,
        content=saved,
        headers={"Cache-Control": "no-store"},
    )


@router.delete("/me")
def delete_me(
    request: Request,
    principal: Dict[str, Any] = Depends(require_player_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    limiter: TokenBucketLimiter = request.app.state.limiter
    limiter.check_player_me(principal["player_id"])
    res = store.delete_player_account(
        principal["player_id"],
        principal["jti"],
        utc_now_iso(3600),
    )
    return JSONResponse(
        status_code=200,
        content=res,
        headers={"Cache-Control": "no-store"},
    )


@router.post("/sessions/join-ticket")
def post_join_ticket(
    payload: JoinTicketRequest,
    request: Request,
    principal: Dict[str, Any] = Depends(require_player_principal),
) -> JSONResponse:
    config: ControlPlaneConfig = request.app.state.config
    store: SqliteStore = request.app.state.store
    limiter: TokenBucketLimiter = request.app.state.limiter
    client_ip = config.extract_client_ip(
        request.client.host if request.client else "127.0.0.1",
        request.headers.get("X-Forwarded-For"),
    )
    limiter.check_join_ticket(principal["player_id"], client_ip)

    instance_id_str = str(payload.server_instance_id)
    inst = store.get_server_instance(instance_id_str)
    if (not inst or inst["server_id"] != payload.server_id or inst["status"] not in ("starting", "online")
            or inst.get("parent_instance_id") is not None):
        raise ApiError(404, "NOT_FOUND", "Target server instance is not online.")
    if inst["mode"] != payload.mode:
        raise ApiError(422, "VALIDATION_ERROR", "Requested mode does not match server instance mode.")

    if store.is_player_banned(payload.server_id, principal["player_id"]):
        raise ApiError(403, "PLAYER_BANNED", "You are banned from this server.")

    ticket_info = issue_join_ticket(
        config.bridge_ticket_secret,
        player_id=principal["player_id"],
        public_id=principal["public_id"],
        nickname=principal["nickname"],
        server_id=payload.server_id,
        server_instance_id=instance_id_str,
        mode=payload.mode,
        room_action=payload.room_action,
        room_code=payload.room_code,
        ttl_seconds=config.join_ticket_ttl_seconds,
        issuer=config.jwt_issuer,
        audience=config.bridge_ticket_audience,
    )
    return JSONResponse(
        status_code=201,
        content={
            "ticket": ticket_info["ticket"],
            "expires_in": ticket_info["expires_in"],
            "jti": ticket_info["jti"],
            "server_instance_id": ticket_info["server_instance_id"],
        },
        headers={"Cache-Control": "no-store"},
    )
