"""Configuration loader for BLACK 0.6 Phase F4 Control Plane.

Loads environment variables and optional `server/.env` without ever logging or
exposing secret values.
"""
from __future__ import annotations

import hashlib
import ipaddress
import os
import uuid
from dataclasses import dataclass, field
from pathlib import Path
from typing import Tuple


def _parse_dotenv(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    if not path.is_file():
        return values
    try:
        content = path.read_text(encoding="utf-8")
    except OSError:
        return values
    for raw_line in content.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, _, val = line.partition("=")
        key = key.strip()
        val = val.strip()
        if len(val) >= 2 and ((val[0] == val[-1] == '"') or (val[0] == val[-1] == "'")):
            val = val[1:-1]
        if key:
            values[key] = val
    return values


def _derive_32byte_key(raw: str, context: str) -> bytes:
    return hashlib.sha256(f"{context}:{raw}".encode("utf-8")).digest()


@dataclass(frozen=True)
class ControlPlaneConfig:
    env_mode: str = "development"
    jwt_issuer: str = "black-control-plane"
    player_jwt_audience: str = "black-player-v1"
    admin_jwt_audience: str = "black-admin-v1"
    admin_mfa_audience: str = "black-admin-mfa-challenge-v1"
    bridge_ticket_audience: str = "black-bridge-v1"
    jwt_secret: str = "black-dev-only-jwt-secret-must-be-at-least-32-bytes"
    admin_jwt_secret: str = "black-dev-only-admin-jwt-secret-at-least-32-bytes"
    bridge_ticket_secret: str = "black-dev-only-bridge-ticket-secret-32-bytes!!"
    data_encryption_key: bytes = field(
        default_factory=lambda: _derive_32byte_key("black-dev-data-key-32-bytes-minimum", "aead")
    )
    player_token_ttl_seconds: int = 3600
    refresh_token_ttl_seconds: int = 2592000
    admin_token_ttl_seconds: int = 1800
    mfa_challenge_ttl_seconds: int = 180
    join_ticket_ttl_seconds: int = 60
    trusted_proxies: Tuple[str, ...] = ("127.0.0.1/32", "::1/128")
    allowed_origins: Tuple[str, ...] = (
        "http://localhost:8080",
        "http://127.0.0.1:8080",
        "http://localhost:8103",
        "http://127.0.0.1:8103",
    )
    supabase_url: str = ""
    supabase_publishable_key: str = ""
    supabase_secret_key: str = ""
    supabase_jwks_url: str = ""
    database_url: str = ""
    sqlite_path: str = ":memory:"
    outbox_pending_cap: int = 10000
    webhook_allow_test_hosts: bool = False
    control_agent_url: str = ""
    control_agent_secret: str = ""
    server_id: str = ""
    server_instance_id: str = ""
    coop_server_id: str = ""

    def validate(self, *, worker: bool = False) -> None:
        if self.env_mode not in {"development", "test", "production"}:
            raise ValueError("BLACK_ENV must be development, test or production")
        if self.env_mode != "production":
            return
        if not self.database_url.startswith(("postgresql://", "postgres://")):
            raise ValueError("Production requires a PostgreSQL DATABASE_URL; SQLite is not a fallback")
        known_seed = "black-dev-only-seed-material-32-bytes-minimum"
        bad_keys = (_derive_32byte_key("black-dev-data-key-32-bytes-minimum", "aead"),
                    _derive_32byte_key(known_seed, "black-f4-aead-v1"))
        if len(self.data_encryption_key) != 32 or self.data_encryption_key in bad_keys:
            raise ValueError("Production requires an explicit data encryption key")
        if self.webhook_allow_test_hosts:
            raise ValueError("Test webhook hosts cannot be enabled in production")
        if not worker:
            known = {hashlib.sha256(f"{name}:{known_seed}".encode()).hexdigest() for name in ("jwt", "admin_jwt", "bridge_ticket")}
            secrets = (self.jwt_secret, self.admin_jwt_secret, self.bridge_ticket_secret)
            if any(len(value.encode()) < 32 or value.startswith("black-dev-") or value in known for value in secrets):
                raise ValueError("Production requires explicit independent JWT and ticket secrets of at least 32 bytes")
            if len(set(secrets)) != 3:
                raise ValueError("Player, admin and ticket secrets must be independent")
            if not self.allowed_origins or any(not origin.startswith("https://") for origin in self.allowed_origins):
                raise ValueError("Production requires explicit HTTPS browser origins")
            if not self.control_agent_url or len(self.control_agent_secret.encode()) < 32 or not self.server_id:
                raise ValueError("Production requires a configured real control agent and server identity")
            if self.control_agent_secret in secrets:
                raise ValueError("Control transport secret must be independent of signing secrets")
            try:
                uuid.UUID(self.server_instance_id)
            except ValueError as exc:
                raise ValueError("Production requires a valid server instance UUID") from exc

    def is_trusted_proxy(self, remote_ip: str | None) -> bool:
        if not remote_ip:
            return False
        if remote_ip == "testclient":
            return True
        try:
            addr = ipaddress.ip_address(remote_ip)
        except ValueError:
            return False
        for cidr in self.trusted_proxies:
            try:
                if addr in ipaddress.ip_network(cidr, strict=False):
                    return True
            except ValueError:
                continue
        return False

    def extract_client_ip(self, remote_ip: str | None, x_forwarded_for: str | None) -> str:
        base_ip = remote_ip or "127.0.0.1"
        if x_forwarded_for and self.is_trusted_proxy(base_ip):
            first = x_forwarded_for.split(",")[0].strip()
            if first:
                try:
                    ipaddress.ip_address(first)
                    return first
                except ValueError:
                    pass
        return base_ip

    @classmethod
    def from_env(cls, dotenv_path: Path | None = None, **overrides) -> "ControlPlaneConfig":
        if dotenv_path is None:
            dotenv_path = Path(__file__).resolve().parent.parent / ".env"
        file_vars = _parse_dotenv(dotenv_path)

        def get_var(name: str, default: str = "") -> str:
            if name in os.environ:
                return os.environ[name]
            return file_vars.get(name, default)

        supa_url = get_var("SUPABASE_URL", "")
        supa_pub = get_var("SUPABASE_PUBLISHABLE_KEY", "")
        supa_sec = get_var("SUPABASE_SECRET_KEY", "")
        supa_jwks = get_var("SUPABASE_JWKS_URL", "")

        base_secret_seed = "black-dev-only-seed-material-32-bytes-minimum"
        jwt_secret = get_var(
            "BLACK_JWT_SECRET",
            hashlib.sha256(f"jwt:{base_secret_seed}".encode("utf-8")).hexdigest(),
        )
        admin_jwt_secret = get_var(
            "BLACK_ADMIN_JWT_SECRET",
            hashlib.sha256(f"admin_jwt:{base_secret_seed}".encode("utf-8")).hexdigest(),
        )
        bridge_ticket_secret = get_var(
            "BLACK_BRIDGE_TICKET_SECRET",
            hashlib.sha256(f"bridge_ticket:{base_secret_seed}".encode("utf-8")).hexdigest(),
        )
        raw_enc_key = get_var("BLACK_DATA_ENCRYPTION_KEY", base_secret_seed)
        if get_var("BLACK_ENV", "development") == "production" and len(raw_enc_key.encode("utf-8")) < 32:
            raise ValueError("Production requires an encryption key input of at least 32 bytes")
        data_encryption_key = _derive_32byte_key(raw_enc_key, "black-f4-aead-v1")

        trusted_raw = get_var("BLACK_TRUSTED_PROXIES", "127.0.0.1/32,::1/128")
        trusted_proxies = tuple(p.strip() for p in trusted_raw.split(",") if p.strip())

        origins_raw = get_var(
            "BLACK_WEB_ORIGINS",
            "http://localhost:8080 http://127.0.0.1:8080 http://localhost:8103 http://127.0.0.1:8103",
        )
        allowed_origins = tuple(o.strip() for o in origins_raw.replace(",", " ").split() if o.strip())

        kwargs = {
            "env_mode": get_var("BLACK_ENV", "development"),
            "jwt_issuer": get_var("BLACK_JWT_ISSUER", "black-control-plane"),
            "jwt_secret": jwt_secret,
            "admin_jwt_secret": admin_jwt_secret,
            "bridge_ticket_secret": bridge_ticket_secret,
            "data_encryption_key": data_encryption_key,
            "trusted_proxies": trusted_proxies,
            "allowed_origins": allowed_origins,
            "supabase_url": supa_url,
            "supabase_publishable_key": supa_pub,
            "supabase_secret_key": supa_sec,
            "supabase_jwks_url": supa_jwks,
            "database_url": get_var("DATABASE_URL", ""),
            "sqlite_path": get_var("BLACK_SQLITE_PATH", ":memory:"),
            "control_agent_url": get_var("BLACK_CONTROL_AGENT_URL", ""),
            "control_agent_secret": get_var("BLACK_CONTROL_AGENT_SECRET", ""),
            "server_id": get_var("BLACK_SERVER_ID", ""),
            "server_instance_id": get_var("BLACK_SERVER_INSTANCE_ID", ""),
            "coop_server_id": get_var("BLACK_COOP_SERVER_ID", ""),
            "player_token_ttl_seconds": int(get_var("BLACK_PLAYER_TOKEN_TTL_SECONDS", "3600")),
            "refresh_token_ttl_seconds": int(get_var("BLACK_REFRESH_TOKEN_TTL_SECONDS", "2592000")),
        }
        kwargs.update(overrides)
        return cls(**kwargs)
