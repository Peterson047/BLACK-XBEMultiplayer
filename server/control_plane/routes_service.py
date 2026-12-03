"""Service endpoints (`/api/v1/service/*`) for authoritative server/gateway integration."""
from __future__ import annotations

from fastapi import APIRouter, Depends, Request
from fastapi.responses import JSONResponse
from pydantic import BaseModel, ConfigDict, Field
from uuid import UUID
from typing import Literal

from .auth import require_service_principal
from .models import (
    ApiError,
    ServiceConfigAckRequest,
    ServiceEventEnvelope,
    ServiceModerationAckRequest,
    ServiceParticipationBindRequest,
    ServiceParticipationUnbindRequest,
    ServiceTicketConsumeRequest,
)
from .store import SqliteStore

router = APIRouter(prefix="/service")


class RoomInstanceRequest(BaseModel):
    model_config = ConfigDict(extra="forbid")
    parent_relay_instance_id: UUID
    room_instance_id: UUID


class RoomCloseRequest(RoomInstanceRequest):
    reason: str = Field(default="room_closed", min_length=1, max_length=64, pattern=r"^[a-z_]+$")


class HeartbeatRequest(BaseModel):
    model_config = ConfigDict(extra="forbid")
    server_instance_id: UUID
    status: Literal["starting", "online", "draining", "offline"]
    map_name: str = Field(min_length=1, max_length=64)
    current_players: int = Field(ge=0, le=8, strict=True)
    max_players: int = Field(ge=1, le=8, strict=True)


@router.post("/instances/heartbeat")
def heartbeat(payload: HeartbeatRequest, request: Request,
              server_id: str = Depends(require_service_principal)) -> JSONResponse:
    result = request.app.state.store.heartbeat_instance(server_id=server_id,
        instance_id=str(payload.server_instance_id), status=payload.status,
        map_name=payload.map_name, current_players=payload.current_players,
        max_players=payload.max_players)
    return JSONResponse(status_code=200, content=result)


@router.post("/rooms/register")
def register_room(payload: RoomInstanceRequest, request: Request,
                  server_id: str = Depends(require_service_principal)) -> JSONResponse:
    result = request.app.state.store.register_room_instance(
        server_id=server_id, parent_relay_instance_id=str(payload.parent_relay_instance_id),
        room_instance_id=str(payload.room_instance_id))
    return JSONResponse(status_code=200, content=result)


@router.post("/rooms/close")
def close_room(payload: RoomCloseRequest, request: Request,
               server_id: str = Depends(require_service_principal)) -> JSONResponse:
    result = request.app.state.store.close_room_instance(
        server_id=server_id, parent_relay_instance_id=str(payload.parent_relay_instance_id),
        room_instance_id=str(payload.room_instance_id), leave_reason=payload.reason)
    return JSONResponse(status_code=200, content=result)


@router.post("/events")
def post_service_events(
    envelope: ServiceEventEnvelope,
    request: Request,
    authed_server_id: str = Depends(require_service_principal),
) -> JSONResponse:
    if envelope.server_id != authed_server_id:
        raise ApiError(
            403,
            "SERVER_SCOPE_DENIED",
            "Event server_id does not match authenticated X-Server-Id.",
        )
    store: SqliteStore = request.app.state.store
    res = store.ingest_service_event(authed_server_id, envelope.model_dump())
    status_code = 200 if res["duplicate"] else 201
    return JSONResponse(status_code=status_code, content=res)


@router.post("/tickets/consume")
def post_service_ticket_consume(
    payload: ServiceTicketConsumeRequest,
    request: Request,
    authed_server_id: str = Depends(require_service_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    res = store.consume_join_ticket(
        server_id=authed_server_id,
        jti=str(payload.jti),
        server_instance_id=str(payload.server_instance_id),
        player_id=str(payload.player_id),
        expires_at=payload.expires_at,
    )
    return JSONResponse(status_code=200, content=res)


@router.post("/participations/bind")
def post_service_participation_bind(
    payload: ServiceParticipationBindRequest,
    request: Request,
    authed_server_id: str = Depends(require_service_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    res = store.bind_participation(
        server_id=authed_server_id,
        server_instance_id=str(payload.server_instance_id),
        connection_id=payload.connection_id,
        slot=payload.slot,
        player_id=str(payload.player_id),
        public_id=payload.public_id,
        ticket_jti=payload.ticket_jti,
    )
    return JSONResponse(status_code=200, content=res)


@router.post("/participations/unbind")
def post_service_participation_unbind(
    payload: ServiceParticipationUnbindRequest,
    request: Request,
    authed_server_id: str = Depends(require_service_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    res = store.unbind_participation(
        server_id=authed_server_id,
        server_instance_id=str(payload.server_instance_id),
        connection_id=payload.connection_id,
        slot=payload.slot,
        leave_reason=payload.leave_reason,
    )
    return JSONResponse(status_code=200, content=res)


@router.post("/servers/{server_id}/config/ack")
def post_service_config_ack(
    server_id: str,
    payload: ServiceConfigAckRequest,
    request: Request,
    authed_server_id: str = Depends(require_service_principal),
) -> JSONResponse:
    if server_id != authed_server_id:
        raise ApiError(403, "SERVER_SCOPE_DENIED", "Path server_id does not match X-Server-Id.")
    store: SqliteStore = request.app.state.store
    res = store.ack_server_config(
        server_id=authed_server_id,
        server_instance_id=str(payload.server_instance_id),
        revision=payload.revision,
        status=payload.status,
        effective_config=payload.effective_config.model_dump(),
        restart_required=payload.restart_required,
        restart_required_fields=payload.restart_required_fields,
        error_message=payload.error_message,
    )
    return JSONResponse(status_code=200, content=res)


@router.post("/servers/{server_id}/moderation/ack")
def post_service_moderation_ack(
    server_id: str,
    payload: ServiceModerationAckRequest,
    request: Request,
    authed_server_id: str = Depends(require_service_principal),
) -> JSONResponse:
    if server_id != authed_server_id:
        raise ApiError(403, "SERVER_SCOPE_DENIED", "Path server_id does not match X-Server-Id.")
    store: SqliteStore = request.app.state.store
    res = store.ack_moderation_action(
        server_id=authed_server_id,
        action_id=str(payload.action_id),
        status=payload.status,
        detail=payload.detail,
    )
    return JSONResponse(status_code=200, content=res)
