"""Closed Pydantic v2 schemas and error definitions for BLACK 0.6 Phase F4.

Every request model enforces `ConfigDict(extra='forbid')` so any unexpected
field (e.g. `kills`, `score`, `role`, `is_admin`, `ban`, `password`) is
rejected with `422 VALIDATION_ERROR`.
"""
from __future__ import annotations

import json
import re
from typing import Any, Dict, List, Literal, Optional
from uuid import UUID

from pydantic import BaseModel, ConfigDict, Field, field_validator, model_validator

FORBIDDEN_NICKNAME_RE = re.compile(
    r"[\x00-\x1F\x7F\u0080-\u009F\u200B-\u200F\u202A-\u202E\u2066-\u2069\uFEFF]"
)
PUBLIC_ID_RE = re.compile(r"^blk_[0-9a-f]{24}$")
SERVER_ID_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{1,62}$")
COOP_ROOM_CODE_RE = re.compile(r"^[A-HJ-NP-Z2-9]{6}$")
ALLOWED_MAPS = {"veblensk", "cemetery"}
FORBIDDEN_PREFERENCE_KEYS = {
    "health_regeneration",
    "frag_limit",
    "time_limit_min",
    "grenades",
    "max_players",
    "damage_multiplier",
    "team_override",
    "admin",
    "role",
}
ALLOWED_ADMIN_SCOPES = {
    "config:read",
    "config:write",
    "moderation:execute",
    "webhooks:read",
    "webhooks:write",
    "audit:read",
    "outbox:read",
}
ALLOWED_EVENT_TYPES = {
    "player.joined",
    "player.left",
    "room.created",
    "match.finished",
    "config.applied",
}


class ApiError(Exception):
    def __init__(
        self,
        status_code: int,
        code: str,
        message: str,
        details: Optional[Dict[str, Any]] = None,
        headers: Optional[Dict[str, str]] = None,
    ) -> None:
        super().__init__(message)
        self.status_code = status_code
        self.code = code
        self.message = message
        self.details = details or {}
        self.headers = headers or {}


class StrictModel(BaseModel):
    model_config = ConfigDict(extra="forbid")


def validate_safe_nickname(value: str) -> str:
    if not isinstance(value, str):
        raise ValueError("Nickname must be a string.")
    if not (1 <= len(value) <= 24):
        raise ValueError("Nickname length must be between 1 and 24 characters.")
    if FORBIDDEN_NICKNAME_RE.search(value):
        raise ValueError("Nickname contains forbidden control or bidirectional characters.")
    if not value.strip():
        raise ValueError("Nickname cannot be blank.")
    return value


def validate_safe_server_name(value: str) -> str:
    if not isinstance(value, str):
        raise ValueError("Server name must be a string.")
    if not (1 <= len(value) <= 64):
        raise ValueError("Server name length must be between 1 and 64 characters.")
    if FORBIDDEN_NICKNAME_RE.search(value) or "\r" in value or "\n" in value:
        raise ValueError("Server name contains forbidden control characters.")
    if not value.strip():
        raise ValueError("Server name cannot be blank.")
    return value


# ---------------------------------------------------------------------------
# Player Auth, Profile, Preferences & Join Tickets
# ---------------------------------------------------------------------------
class AnonymousAuthRequest(StrictModel):
    nickname: str = Field(default="Operator", min_length=1, max_length=24)

    @field_validator("nickname")
    @classmethod
    def _check_nick(cls, v: str) -> str:
        return validate_safe_nickname(v)


class ProfilePatchRequest(StrictModel):
    nickname: str = Field(..., min_length=1, max_length=24)

    @field_validator("nickname")
    @classmethod
    def _check_nick(cls, v: str) -> str:
        return validate_safe_nickname(v)


class PreferencesPutRequest(StrictModel):
    mode: Literal["tdm", "coop", "global"]
    schema_version: int = Field(default=1, ge=1, le=100)
    settings: Dict[str, Any] = Field(default_factory=dict)

    @field_validator("settings")
    @classmethod
    def _check_settings(cls, v: Dict[str, Any]) -> Dict[str, Any]:
        if not isinstance(v, dict):
            raise ValueError("settings must be a JSON object.")
        forbidden = FORBIDDEN_PREFERENCE_KEYS.intersection(v.keys())
        if forbidden:
            raise ValueError(f"Forbidden competitive/privilege keys in preferences: {sorted(forbidden)}")
        encoded = json.dumps(v, ensure_ascii=False).encode("utf-8")
        if len(encoded) > 8192:
            raise ValueError("settings payload exceeds 8192 bytes.")
        return v


class JoinTicketRequest(StrictModel):
    server_id: str = Field(..., min_length=2, max_length=63)
    server_instance_id: UUID
    mode: Literal["tdm", "coop"]
    room_action: Literal["tdm_join", "coop_host", "coop_join"]
    room_code: Optional[str] = None

    @field_validator("server_id")
    @classmethod
    def _check_server_id(cls, v: str) -> str:
        if not SERVER_ID_RE.match(v):
            raise ValueError("Invalid server_id format.")
        return v

    @model_validator(mode="after")
    def _check_mode_combination(self) -> "JoinTicketRequest":
        if self.mode == "tdm":
            if self.room_action != "tdm_join":
                raise ValueError("mode='tdm' requires room_action='tdm_join'.")
            if self.room_code is not None:
                raise ValueError("mode='tdm' requires room_code=None.")
        else:
            if self.room_action not in ("coop_host", "coop_join"):
                raise ValueError("mode='coop' requires room_action in {'coop_host', 'coop_join'}.")
            if self.room_action == "coop_host":
                if self.room_code is not None:
                    raise ValueError("room_action='coop_host' requires room_code=None.")
            elif self.room_action == "coop_join":
                if not self.room_code or not COOP_ROOM_CODE_RE.match(self.room_code):
                    raise ValueError("room_action='coop_join' requires a valid 6-char room_code.")
        return self


# ---------------------------------------------------------------------------
# Service Ingestion, Ticket Consumption, Participation Binding & Config Ack
# ---------------------------------------------------------------------------
class PlayerJoinedData(StrictModel):
    public_id: str
    nickname: str
    mode: Literal["tdm", "coop"]
    map: str = Field(..., min_length=1, max_length=64)
    connection_id: int = Field(..., gt=0)
    slot: int = Field(..., ge=0, lt=8)
    rejoin: bool = False

    @field_validator("public_id")
    @classmethod
    def _check_pub(cls, v: str) -> str:
        if not PUBLIC_ID_RE.match(v):
            raise ValueError("Invalid public_id.")
        return v

    @field_validator("nickname")
    @classmethod
    def _check_nick(cls, v: str) -> str:
        return validate_safe_nickname(v)


class PlayerLeftData(StrictModel):
    public_id: str
    nickname: str
    connection_id: int = Field(..., gt=0)
    slot: int = Field(..., ge=0, lt=8)
    duration_seconds: int = Field(..., ge=0)
    reason: Literal["disconnect", "timeout", "kicked", "banned"]

    @field_validator("public_id")
    @classmethod
    def _check_pub(cls, v: str) -> str:
        if not PUBLIC_ID_RE.match(v):
            raise ValueError("Invalid public_id.")
        return v


class RoomCreatedData(StrictModel):
    room_id: str = Field(..., min_length=1, max_length=64)
    host_public_id: str
    build: str = Field(..., min_length=1, max_length=128)
    visibility: Literal["private", "public_notice"] = "private"
    room_code: Optional[str] = None

    @field_validator("host_public_id")
    @classmethod
    def _check_pub(cls, v: str) -> str:
        if not PUBLIC_ID_RE.match(v):
            raise ValueError("Invalid host_public_id.")
        return v

    @field_validator("room_code")
    @classmethod
    def _check_code(cls, v: Optional[str]) -> Optional[str]:
        if v is not None and not COOP_ROOM_CODE_RE.match(v):
            raise ValueError("Invalid room_code.")
        return v


class MatchParticipantStat(StrictModel):
    public_id: str
    nickname: str
    team: int = Field(..., ge=0, le=3)
    frags: int = Field(..., ge=-1000, le=10000)
    deaths: int = Field(..., ge=0, le=10000)

    @field_validator("public_id")
    @classmethod
    def _check_pub(cls, v: str) -> str:
        if not PUBLIC_ID_RE.match(v):
            raise ValueError("Invalid public_id.")
        return v


class MatchFinishedData(StrictModel):
    match_seq: int = Field(..., ge=0)
    mode: Literal["tdm", "coop"]
    map: str = Field(..., min_length=1, max_length=64)
    reason: int = Field(..., ge=0, le=16)
    winner: int = Field(..., ge=0, le=3)
    score_a: int = Field(..., ge=0)
    score_b: int = Field(..., ge=0)
    participants: List[MatchParticipantStat] = Field(default_factory=list, max_length=16)


class ConfigAppliedData(StrictModel):
    desired_revision: int = Field(..., ge=1)
    effective_revision: int = Field(..., ge=1)
    actor_admin_id: str = Field(..., min_length=1, max_length=64)
    restart_required: bool = False
    restart_required_fields: List[str] = Field(default_factory=list)


class ServiceEventEnvelope(StrictModel):
    event_id: UUID
    event_type: Literal["player.joined", "player.left", "room.created", "match.finished", "config.applied"]
    schema_version: Literal[1] = 1
    occurred_at: str = Field(..., min_length=10, max_length=64)
    server_id: str = Field(..., min_length=2, max_length=63)
    server_instance_id: UUID
    sequence: int = Field(default=0, ge=0)
    revision: Optional[int] = None
    visibility: Literal["public", "private", "public_notice", "internal"] = "private"
    data: Dict[str, Any]

    @field_validator("server_id")
    @classmethod
    def _check_sid(cls, v: str) -> str:
        if not SERVER_ID_RE.match(v):
            raise ValueError("Invalid server_id.")
        return v

    @model_validator(mode="after")
    def _validate_event_data(self) -> "ServiceEventEnvelope":
        if self.event_type == "player.joined":
            self.data = PlayerJoinedData(**self.data).model_dump()
        elif self.event_type == "player.left":
            self.data = PlayerLeftData(**self.data).model_dump()
        elif self.event_type == "room.created":
            parsed = RoomCreatedData(**self.data)
            self.data = parsed.model_dump()
        elif self.event_type == "match.finished":
            self.data = MatchFinishedData(**self.data).model_dump()
        elif self.event_type == "config.applied":
            parsed_cfg = ConfigAppliedData(**self.data)
            if self.revision is None:
                self.revision = parsed_cfg.effective_revision
            self.data = parsed_cfg.model_dump()
        return self


class ServiceTicketConsumeRequest(StrictModel):
    jti: UUID
    server_instance_id: UUID
    player_id: UUID
    expires_at: str = Field(..., min_length=10, max_length=64)


class ServiceParticipationBindRequest(StrictModel):
    server_instance_id: UUID
    connection_id: int = Field(..., gt=0)
    slot: int = Field(..., ge=0, lt=8)
    player_id: UUID
    public_id: str
    ticket_jti: Optional[str] = None

    @field_validator("public_id")
    @classmethod
    def _check_pub(cls, v: str) -> str:
        if not PUBLIC_ID_RE.match(v):
            raise ValueError("Invalid public_id.")
        return v


class ServiceParticipationUnbindRequest(StrictModel):
    server_instance_id: UUID
    connection_id: int = Field(..., gt=0)
    slot: int = Field(..., ge=0, lt=8)
    leave_reason: Literal["disconnect", "timeout", "kicked", "banned"] = "disconnect"


class ServerConfigPayload(StrictModel):
    name: str = Field(..., min_length=1, max_length=64)
    max_players: int = Field(..., ge=1, le=7)
    frag_limit: int = Field(..., ge=1, le=1000)
    time_limit_min: int = Field(..., ge=1, le=120)
    grenades: int = Field(..., ge=0, le=9)
    health_regeneration: bool
    maps: List[str] = Field(..., min_length=1, max_length=16)

    @field_validator("name")
    @classmethod
    def _check_name(cls, v: str) -> str:
        return validate_safe_server_name(v)

    @field_validator("maps")
    @classmethod
    def _check_maps(cls, v: List[str]) -> List[str]:
        if not v:
            raise ValueError("At least one map is required.")
        for m in v:
            if m not in ALLOWED_MAPS:
                raise ValueError(f"Unsupported map '{m}'. Allowed: {sorted(ALLOWED_MAPS)}")
        return v


class ServiceConfigAckRequest(StrictModel):
    server_instance_id: UUID
    revision: int = Field(..., ge=1)
    status: Literal["applied", "rejected"]
    effective_config: ServerConfigPayload
    restart_required: bool = False
    restart_required_fields: List[str] = Field(default_factory=list)
    error_message: Optional[str] = Field(default=None, max_length=256)


class ServiceModerationAckRequest(StrictModel):
    action_id: UUID
    status: Literal["applied", "rejected_stale_participant", "failed"]
    detail: Optional[str] = Field(default=None, max_length=256)


# ---------------------------------------------------------------------------
# Admin Auth, Runtime Config, Moderation & Webhooks
# ---------------------------------------------------------------------------
class AdminLoginRequest(StrictModel):
    handle: str = Field(..., min_length=3, max_length=64)
    password: str = Field(..., min_length=8, max_length=256)


class AdminMfaVerifyRequest(StrictModel):
    mfa_challenge_token: str = Field(..., min_length=16, max_length=2048)
    totp_code: str = Field(..., pattern=r"^[0-9]{6}$")


class AdminConfigPatchRequest(StrictModel):
    request_id: str = Field(..., min_length=8, max_length=64)
    expected_revision: int = Field(..., ge=1)
    config: ServerConfigPayload


class AdminModerationRequest(StrictModel):
    request_id: str = Field(..., min_length=8, max_length=64)
    server_instance_id: UUID
    connection_id: int = Field(..., gt=0)
    slot: int = Field(..., ge=0, lt=8)
    action: Literal["kick", "ban"]
    reason: str = Field(..., min_length=1, max_length=160)
    duration_seconds: int = Field(default=0, ge=0, le=2592000)

    @field_validator("reason")
    @classmethod
    def _check_reason(cls, v: str) -> str:
        if FORBIDDEN_NICKNAME_RE.search(v) or not v.strip():
            raise ValueError("Invalid moderation reason.")
        return v.strip()


class AdminWebhookCreateRequest(StrictModel):
    server_id: str = Field(..., min_length=2, max_length=63)
    name: str = Field(..., min_length=1, max_length=64)
    kind: Literal["discord", "generic"]
    url: str = Field(..., min_length=10, max_length=1024)
    secret: Optional[str] = Field(default=None, max_length=256)
    allow_private_room_codes: bool = False
    event_types: List[Literal["player.joined", "player.left", "room.created", "match.finished", "config.applied"]] = (
        Field(..., min_length=1, max_length=5)
    )

    @field_validator("server_id")
    @classmethod
    def _check_sid(cls, v: str) -> str:
        if not SERVER_ID_RE.match(v):
            raise ValueError("Invalid server_id.")
        return v

    @model_validator(mode="after")
    def _check_secret_for_generic(self) -> "AdminWebhookCreateRequest":
        if self.kind == "generic":
            if not self.secret or len(self.secret) < 32:
                raise ValueError("Generic webhooks require a signing secret of at least 32 characters.")
        return self
