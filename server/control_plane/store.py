"""Storage abstraction (`ControlPlaneStore`) with thread-safe `SqliteStore` and
PostgreSQL/Docker adapters for BLACK 0.6 Phase F4.
"""
from __future__ import annotations

import hashlib
import json
import secrets
import sqlite3
import threading
import time
import uuid
from datetime import datetime, timedelta, timezone
from typing import Any, Dict, List, Optional, Tuple

from .models import ApiError

RESTART_REQUIRED_CONFIG_KEYS = ("max_players", "name")
NEXT_MATCH_CONFIG_KEYS = ("frag_limit", "time_limit_min", "grenades", "maps")
IMMEDIATE_CONFIG_KEYS = ("health_regeneration",)


def utc_now_iso(offset_seconds: int = 0) -> str:
    dt = datetime.now(timezone.utc) + timedelta(seconds=offset_seconds)
    return dt.strftime("%Y-%m-%dT%H:%M:%SZ")


def parse_iso_ts(value: str) -> float:
    v = value.strip()
    if v.endswith("Z"):
        v = v[:-1] + "+00:00"
    try:
        return datetime.fromisoformat(v).timestamp()
    except ValueError:
        return time.time()


def generate_public_id() -> str:
    return f"blk_{secrets.token_hex(12)}"


def canonical_payload_hash(expected_revision: int, config: Dict[str, Any]) -> str:
    doc = {"expected_revision": int(expected_revision), "config": config}
    raw = json.dumps(doc, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    return hashlib.sha256(raw).hexdigest()


class SqliteStore:
    """In-process relational store mirroring all 20 F4 tables and invariants."""

    def __init__(self, db_path: str = ":memory:", outbox_pending_cap: int = 10000) -> None:
        self.db_path = db_path
        self.outbox_pending_cap = outbox_pending_cap
        self.available = True
        self._lock = threading.RLock()
        self._read_lock = self._lock
        self._conn = sqlite3.connect(db_path, check_same_thread=False)
        self._conn.row_factory = sqlite3.Row
        self._init_schema()

    def _check_available(self) -> None:
        if not self.available:
            raise ApiError(
                status_code=503,
                code="STORAGE_UNAVAILABLE",
                message="Database storage is currently unavailable.",
                headers={"Retry-After": "5"},
            )

    def _init_schema(self) -> None:
        with self._lock:
            cur = self._conn.cursor()
            cur.executescript(
                """
                PRAGMA foreign_keys = ON;

                CREATE TABLE IF NOT EXISTS player_profiles (
                    id TEXT PRIMARY KEY,
                    public_id TEXT NOT NULL UNIQUE,
                    nickname TEXT NOT NULL,
                    created_at TEXT NOT NULL,
                    updated_at TEXT NOT NULL,
                    deleted_at TEXT NULL
                );

                CREATE TABLE IF NOT EXISTS player_preferences (
                    player_id TEXT NOT NULL,
                    mode TEXT NOT NULL,
                    schema_version INTEGER NOT NULL DEFAULT 1,
                    settings TEXT NOT NULL DEFAULT '{}',
                    updated_at TEXT NOT NULL,
                    PRIMARY KEY (player_id, mode),
                    FOREIGN KEY (player_id) REFERENCES player_profiles(id) ON DELETE CASCADE
                );

                CREATE TABLE IF NOT EXISTS servers (
                    server_id TEXT PRIMARY KEY,
                    name TEXT NOT NULL,
                    mode TEXT NOT NULL,
                    region TEXT NOT NULL DEFAULT 'default',
                    enabled INTEGER NOT NULL DEFAULT 1,
                    created_at TEXT NOT NULL
                );

                CREATE TABLE IF NOT EXISTS server_credentials (
                    credential_id TEXT PRIMARY KEY,
                    server_id TEXT NOT NULL,
                    token_hash TEXT NOT NULL UNIQUE,
                    active INTEGER NOT NULL DEFAULT 1,
                    expires_at TEXT NULL,
                    rotated_at TEXT NULL,
                    created_at TEXT NOT NULL,
                    FOREIGN KEY (server_id) REFERENCES servers(server_id) ON DELETE CASCADE
                );

                CREATE TABLE IF NOT EXISTS server_instances (
                    instance_id TEXT PRIMARY KEY,
                    parent_instance_id TEXT NULL,
                    server_id TEXT NOT NULL,
                    server_run_id TEXT NOT NULL UNIQUE,
                    mode TEXT NOT NULL,
                    map_name TEXT NOT NULL,
                    max_players INTEGER NOT NULL,
                    current_players INTEGER NOT NULL DEFAULT 0,
                    status TEXT NOT NULL,
                    started_at TEXT NOT NULL,
                    last_heartbeat_at TEXT NOT NULL,
                    ended_at TEXT NULL,
                    FOREIGN KEY (server_id) REFERENCES servers(server_id) ON DELETE CASCADE
                );

                CREATE TABLE IF NOT EXISTS participations (
                    participation_id TEXT PRIMARY KEY,
                    instance_id TEXT NOT NULL,
                    player_id TEXT NOT NULL,
                    public_id TEXT NOT NULL,
                    connection_id INTEGER NOT NULL,
                    slot INTEGER NOT NULL,
                    ticket_jti TEXT NULL,
                    joined_at TEXT NOT NULL,
                    left_at TEXT NULL,
                    leave_reason TEXT NULL,
                    UNIQUE (instance_id, connection_id)
                );

                CREATE TABLE IF NOT EXISTS match_results (
                    match_id TEXT PRIMARY KEY,
                    instance_id TEXT NOT NULL,
                    external_match_seq INTEGER NOT NULL,
                    mode TEXT NOT NULL,
                    map_name TEXT NOT NULL,
                    reason INTEGER NOT NULL,
                    winner INTEGER NOT NULL,
                    score_a INTEGER NOT NULL,
                    score_b INTEGER NOT NULL,
                    participant_stats TEXT NOT NULL DEFAULT '[]',
                    finished_at TEXT NOT NULL,
                    UNIQUE (instance_id, external_match_seq)
                );

                CREATE TABLE IF NOT EXISTS server_configs (
                    server_id TEXT PRIMARY KEY,
                    desired_revision INTEGER NOT NULL DEFAULT 1,
                    desired_config TEXT NOT NULL,
                    effective_revision INTEGER NOT NULL DEFAULT 0,
                    effective_config TEXT NOT NULL DEFAULT '{}',
                    restart_required INTEGER NOT NULL DEFAULT 0,
                    restart_required_fields TEXT NOT NULL DEFAULT '[]',
                    updated_by_admin_id TEXT NULL,
                    updated_at TEXT NOT NULL,
                    applied_at TEXT NULL
                );

                CREATE TABLE IF NOT EXISTS server_config_revisions (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    server_id TEXT NOT NULL,
                    revision INTEGER NOT NULL,
                    request_id TEXT NOT NULL,
                    payload_hash TEXT NOT NULL,
                    config TEXT NOT NULL,
                    author_admin_id TEXT NOT NULL,
                    status TEXT NOT NULL,
                    error_message TEXT NULL,
                    created_at TEXT NOT NULL,
                    acked_at TEXT NULL,
                    UNIQUE (server_id, revision),
                    UNIQUE (server_id, request_id)
                );

                CREATE TABLE IF NOT EXISTS admin_users (
                    admin_id TEXT PRIMARY KEY,
                    handle TEXT NOT NULL UNIQUE,
                    password_hash TEXT NOT NULL,
                    totp_secret_encrypted TEXT NOT NULL,
                    last_totp_step INTEGER NULL,
                    mfa_enabled INTEGER NOT NULL DEFAULT 1,
                    active INTEGER NOT NULL DEFAULT 1,
                    created_at TEXT NOT NULL
                );

                CREATE TABLE IF NOT EXISTS admin_server_scopes (
                    admin_id TEXT NOT NULL,
                    server_id TEXT NOT NULL,
                    scopes TEXT NOT NULL,
                    PRIMARY KEY (admin_id, server_id)
                );

                CREATE TABLE IF NOT EXISTS admin_audit_log (
                    audit_id INTEGER PRIMARY KEY AUTOINCREMENT,
                    occurred_at TEXT NOT NULL,
                    request_id TEXT NOT NULL,
                    admin_id TEXT NULL,
                    server_id TEXT NULL,
                    action TEXT NOT NULL,
                    target_ref TEXT NULL,
                    before_revision INTEGER NULL,
                    after_revision INTEGER NULL,
                    outcome TEXT NOT NULL,
                    details TEXT NOT NULL DEFAULT '{}'
                );

                CREATE TABLE IF NOT EXISTS token_revocations (
                    jti TEXT PRIMARY KEY,
                    subject_type TEXT NOT NULL,
                    subject_id TEXT NOT NULL,
                    revoked_at TEXT NOT NULL,
                    expires_at TEXT NOT NULL,
                    reason TEXT NOT NULL DEFAULT 'revoked'
                );

                CREATE TABLE IF NOT EXISTS subject_revocations (
                    subject_type TEXT NOT NULL,
                    subject_id TEXT NOT NULL,
                    revoked_before TEXT NOT NULL,
                    reason TEXT NOT NULL DEFAULT 'revoked',
                    updated_at TEXT NOT NULL,
                    PRIMARY KEY (subject_type, subject_id)
                );

                CREATE TABLE IF NOT EXISTS join_tickets_used (
                    jti TEXT PRIMARY KEY,
                    instance_id TEXT NOT NULL,
                    player_id TEXT NOT NULL,
                    consumed_at TEXT NOT NULL,
                    expires_at TEXT NOT NULL
                );

                CREATE TABLE IF NOT EXISTS moderation_actions (
                    action_id TEXT PRIMARY KEY,
                    request_id TEXT NOT NULL UNIQUE,
                    server_id TEXT NOT NULL,
                    instance_id TEXT NOT NULL,
                    connection_id INTEGER NOT NULL,
                    slot INTEGER NOT NULL,
                    target_player_id TEXT NULL,
                    target_public_id TEXT NULL,
                    action_type TEXT NOT NULL,
                    reason TEXT NOT NULL,
                    duration_seconds INTEGER NOT NULL DEFAULT 0,
                    admin_id TEXT NOT NULL,
                    status TEXT NOT NULL,
                    created_at TEXT NOT NULL,
                    acked_at TEXT NULL
                );

                CREATE TABLE IF NOT EXISTS server_bans (
                    ban_id TEXT PRIMARY KEY,
                    server_id TEXT NOT NULL,
                    player_id TEXT NOT NULL,
                    public_id TEXT NOT NULL,
                    reason TEXT NOT NULL,
                    banned_by_admin_id TEXT NOT NULL,
                    created_at TEXT NOT NULL,
                    expires_at TEXT NULL,
                    revoked_at TEXT NULL
                );

                CREATE TABLE IF NOT EXISTS event_outbox (
                    outbox_id INTEGER PRIMARY KEY AUTOINCREMENT,
                    event_id TEXT NOT NULL UNIQUE,
                    event_type TEXT NOT NULL,
                    server_id TEXT NOT NULL,
                    instance_id TEXT NOT NULL,
                    revision INTEGER NULL,
                    visibility TEXT NOT NULL DEFAULT 'private',
                    payload TEXT NOT NULL,
                    status TEXT NOT NULL DEFAULT 'pending',
                    attempts INTEGER NOT NULL DEFAULT 0,
                    next_attempt_at TEXT NOT NULL,
                    last_error TEXT NULL,
                    created_at TEXT NOT NULL,
                    delivered_at TEXT NULL
                );

                CREATE TABLE IF NOT EXISTS webhook_destinations (
                    destination_id TEXT PRIMARY KEY,
                    server_id TEXT NOT NULL,
                    name TEXT NOT NULL,
                    kind TEXT NOT NULL,
                    url TEXT NOT NULL,
                    secret_ciphertext TEXT NULL,
                    enabled INTEGER NOT NULL DEFAULT 1,
                    allow_private_room_codes INTEGER NOT NULL DEFAULT 0,
                    event_types TEXT NOT NULL,
                    created_by_admin_id TEXT NOT NULL,
                    created_at TEXT NOT NULL,
                    updated_at TEXT NOT NULL
                );

                CREATE TABLE IF NOT EXISTS webhook_deliveries (
                    delivery_id INTEGER PRIMARY KEY AUTOINCREMENT,
                    event_id TEXT NOT NULL,
                    destination_id TEXT NOT NULL,
                    status TEXT NOT NULL,
                    attempt INTEGER NOT NULL DEFAULT 0,
                    http_status INTEGER NULL,
                    error_message TEXT NULL,
                    created_at TEXT NOT NULL,
                    delivered_at TEXT NULL,
                    UNIQUE (event_id, destination_id)
                );
                CREATE TABLE IF NOT EXISTS player_refresh_tokens (
                    token_hash TEXT PRIMARY KEY,
                    family_id TEXT NOT NULL,
                    player_id TEXT NOT NULL REFERENCES player_profiles(id),
                    created_at TEXT NOT NULL,
                    expires_at TEXT NOT NULL,
                    consumed_at TEXT NULL,
                    revoked_at TEXT NULL,
                    replaced_by_hash TEXT NULL
                );
                CREATE INDEX IF NOT EXISTS ix_player_refresh_family ON player_refresh_tokens(family_id);
                """
            )
            # Development SQLite files can predate the room namespace column.
            # Production PostgreSQL requires its versioned migration instead.
            if "parent_instance_id" not in {row[1] for row in self._conn.execute("PRAGMA table_info(server_instances)").fetchall()}:
                self._conn.execute("ALTER TABLE server_instances ADD COLUMN parent_instance_id TEXT NULL")
            self._conn.commit()

    # -----------------------------------------------------------------------
    # Bootstrap / Seeding Helpers
    # -----------------------------------------------------------------------
    def seed_server(
        self,
        *,
        server_id: str,
        name: str = "BLACK TDM 0.6",
        mode: str = "tdm",
        region: str = "br",
        server_secret: Optional[str] = None,
        instance_id: Optional[str] = None,
        map_name: str = "Veblensk City Street",
        max_players: int = 7,
        current_players: int = 0,
        status: str = "online",
        initial_config: Optional[Dict[str, Any]] = None,
    ) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        default_cfg = initial_config or {
            "name": name,
            "max_players": min(max_players, 7),
            "frag_limit": 25,
            "time_limit_min": 15,
            "grenades": 2,
            "health_regeneration": False,
            "maps": ["veblensk", "cemetery"],
        }
        with self._lock:
            self._conn.execute(
                """
                INSERT INTO servers (server_id, name, mode, region, enabled, created_at)
                VALUES (?, ?, ?, ?, 1, ?)
                ON CONFLICT(server_id) DO UPDATE SET name=excluded.name, mode=excluded.mode, region=excluded.region
                """,
                (server_id, name, mode, region, now),
            )
            self._conn.execute(
                """
                INSERT INTO server_configs (
                    server_id, desired_revision, desired_config, effective_revision, effective_config,
                    restart_required, restart_required_fields, updated_at, applied_at
                )
                VALUES (?, 1, ?, 1, ?, 0, '[]', ?, ?)
                ON CONFLICT(server_id) DO NOTHING
                """,
                (server_id, json.dumps(default_cfg), json.dumps(default_cfg), now, now),
            )
            cred_id = None
            if server_secret:
                cred_id = str(uuid.uuid4())
                token_hash = hashlib.sha256(server_secret.encode("utf-8")).hexdigest()
                self._conn.execute(
                    """
                    INSERT INTO server_credentials (credential_id, server_id, token_hash, active, created_at)
                    VALUES (?, ?, ?, 1, ?)
                    ON CONFLICT(token_hash) DO UPDATE SET active=1, server_id=excluded.server_id
                    """,
                    (cred_id, server_id, token_hash, now),
                )
            inst_id = instance_id or str(uuid.uuid4())
            run_id = secrets.token_hex(16)
            self._conn.execute(
                """
                INSERT INTO server_instances (
                    instance_id, server_id, server_run_id, mode, map_name, max_players,
                    current_players, status, started_at, last_heartbeat_at
                )
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(instance_id) DO UPDATE SET
                    server_id=excluded.server_id,
                    mode=excluded.mode,
                    map_name=excluded.map_name,
                    max_players=excluded.max_players,
                    current_players=excluded.current_players,
                    status=excluded.status,
                    last_heartbeat_at=excluded.last_heartbeat_at
                """,
                (inst_id, server_id, run_id, mode, map_name, max_players, current_players, status, now, now),
            )
            self._conn.commit()
            return {"server_id": server_id, "instance_id": inst_id, "credential_id": cred_id}

    def rotate_server_credential(self, server_id: str, new_secret: str) -> str:
        self._check_available()
        now = utc_now_iso()
        cred_id = str(uuid.uuid4())
        token_hash = hashlib.sha256(new_secret.encode("utf-8")).hexdigest()
        with self._lock:
            self._conn.execute(
                "UPDATE server_credentials SET active = 0, rotated_at = ? WHERE server_id = ?",
                (now, server_id),
            )
            self._conn.execute(
                """
                INSERT INTO server_credentials (credential_id, server_id, token_hash, active, created_at)
                VALUES (?, ?, ?, 1, ?)
                """,
                (cred_id, server_id, token_hash, now),
            )
            self._conn.commit()
        return cred_id

    # -----------------------------------------------------------------------
    # Health & Public Status
    # -----------------------------------------------------------------------
    def check_health(self) -> bool:
        if not self.available:
            return False
        try:
            with self._read_lock:
                self._conn.execute("SELECT 1").fetchone()
            return True
        except Exception:
            return False

    def list_public_servers(self) -> List[Dict[str, Any]]:
        self._check_available()
        with self._read_lock:
            rows = self._conn.execute(
                """
                SELECT s.server_id, s.name, s.mode, i.instance_id, i.map_name,
                       i.current_players, i.max_players, i.status, i.last_heartbeat_at
                FROM servers s
                JOIN server_instances i ON i.server_id = s.server_id
                WHERE s.enabled = 1 AND i.status IN ('starting', 'online') AND i.parent_instance_id IS NULL
                ORDER BY s.server_id ASC
                """
            ).fetchall()
        result = []
        for r in rows:
            result.append(
                {
                    "server_id": r["server_id"],
                    "name": r["name"],
                    "version": "0.6",
                    "mode": r["mode"],
                    "map": r["map_name"],
                    "slots_used": int(r["current_players"]),
                    "slots_max": int(r["max_players"]),
                    "available": r["status"] == "online" and time.time() - parse_iso_ts(r["last_heartbeat_at"]) <= 15
                                 and int(r["current_players"]) < int(r["max_players"]),
                    "instance_id": r["instance_id"],
                }
            )
        return result

    # -----------------------------------------------------------------------
    # Player Profiles, Preferences & Revocations
    # -----------------------------------------------------------------------
    def create_anonymous_player(self, nickname: str, player_id: Optional[str] = None) -> Dict[str, Any]:
        self._check_available()
        pid = player_id or str(uuid.uuid4())
        pub_id = generate_public_id()
        now = utc_now_iso()
        with self._lock:
            self._conn.execute(
                """
                INSERT INTO player_profiles (id, public_id, nickname, created_at, updated_at, deleted_at)
                VALUES (?, ?, ?, ?, ?, NULL)
                """,
                (pid, pub_id, nickname, now, now),
            )
            self._conn.commit()
        return {
            "id": pid,
            "public_id": pub_id,
            "nickname": nickname,
            "created_at": now,
            "updated_at": now,
        }

    def get_active_player(self, player_id: str) -> Optional[Dict[str, Any]]:
        self._check_available()
        with self._read_lock:
            row = self._conn.execute(
                """
                SELECT id, public_id, nickname, created_at, updated_at
                FROM player_profiles
                WHERE id = ? AND deleted_at IS NULL
                """,
                (player_id,),
            ).fetchone()
        if not row:
            return None
        return dict(row)

    def create_refresh_token(self, player_id: str, ttl_seconds: int = 2592000) -> Dict[str, Any]:
        self._check_available()
        with self._lock:
            if not self.get_active_player(player_id):
                raise ApiError(401, "UNAUTHORIZED", "Inactive player profile.")
            raw = secrets.token_urlsafe(32)
            digest = hashlib.sha256(raw.encode("ascii")).hexdigest()
            family_id = str(uuid.uuid4())
            now, expires = utc_now_iso(), utc_now_iso(ttl_seconds)
            self._conn.execute(
                "INSERT INTO player_refresh_tokens (token_hash, family_id, player_id, created_at, expires_at) VALUES (?, ?, ?, ?, ?)",
                (digest, family_id, player_id, now, expires),
            )
            self._conn.commit()
        return {"refresh_token": raw, "refresh_expires_at": expires, "family_id": family_id}

    def rotate_refresh_token(self, raw: str, ttl_seconds: int = 2592000) -> Dict[str, Any]:
        self._check_available()
        if not isinstance(raw, str) or not 40 <= len(raw) <= 128 or not raw.isascii():
            raise ApiError(401, "UNAUTHORIZED", "Invalid refresh credential.")
        digest = hashlib.sha256(raw.encode("ascii")).hexdigest()
        with self._lock:
            row = self._conn.execute("SELECT * FROM player_refresh_tokens WHERE token_hash = ?", (digest,)).fetchone()
            if not row or row["revoked_at"] or parse_iso_ts(row["expires_at"]) <= time.time():
                raise ApiError(401, "UNAUTHORIZED", "Refresh credential expired or revoked.")
            now = utc_now_iso()
            if row["consumed_at"]:
                self._conn.execute("UPDATE player_refresh_tokens SET revoked_at = ? WHERE family_id = ?", (now, row["family_id"]))
                self._conn.commit()
                raise ApiError(401, "REFRESH_REPLAYED", "Refresh credential reuse revoked this session family.")
            profile = self.get_active_player(row["player_id"])
            if not profile:
                raise ApiError(401, "UNAUTHORIZED", "Inactive player profile.")
            new_raw = secrets.token_urlsafe(32)
            new_digest = hashlib.sha256(new_raw.encode("ascii")).hexdigest()
            expires = utc_now_iso(ttl_seconds)
            self._conn.execute(
                "INSERT INTO player_refresh_tokens (token_hash, family_id, player_id, created_at, expires_at) VALUES (?, ?, ?, ?, ?)",
                (new_digest, row["family_id"], row["player_id"], now, expires),
            )
            self._conn.execute("UPDATE player_refresh_tokens SET consumed_at = ?, replaced_by_hash = ? WHERE token_hash = ?", (now, new_digest, digest))
            self._conn.commit()
        return {"profile": profile, "refresh_token": new_raw, "refresh_expires_at": expires, "family_id": row["family_id"]}

    def is_refresh_family_active(self, family_id: str, player_id: str) -> bool:
        self._check_available()
        with self._read_lock:
            rows = self._conn.execute(
                "SELECT expires_at, revoked_at FROM player_refresh_tokens WHERE family_id = ? AND player_id = ?",
                (family_id, player_id),
            ).fetchall()
        return bool(rows) and not any(row["revoked_at"] for row in rows) and any(parse_iso_ts(row["expires_at"]) > time.time() for row in rows)

    def update_player_nickname(self, player_id: str, nickname: str) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            cur = self._conn.execute(
                """
                UPDATE player_profiles
                SET nickname = ?, updated_at = ?
                WHERE id = ? AND deleted_at IS NULL
                """,
                (nickname, now, player_id),
            )
            self._conn.commit()
            if cur.rowcount == 0:
                raise ApiError(404, "NOT_FOUND", "Player profile not found.")
            return self.get_active_player(player_id)  # type: ignore[return-value]

    def get_player_preferences(self, player_id: str, mode: str) -> Dict[str, Any]:
        self._check_available()
        with self._lock:
            row = self._conn.execute(
                """
                SELECT mode, schema_version, settings, updated_at
                FROM player_preferences
                WHERE player_id = ? AND mode = ?
                """,
                (player_id, mode),
            ).fetchone()
        if not row:
            return {
                "mode": mode,
                "schema_version": 1,
                "settings": {},
                "updated_at": utc_now_iso(),
            }
        return {
            "mode": row["mode"],
            "schema_version": int(row["schema_version"]),
            "settings": json.loads(row["settings"]),
            "updated_at": row["updated_at"],
        }

    def put_player_preferences(
        self, player_id: str, mode: str, schema_version: int, settings: Dict[str, Any]
    ) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        settings_json = json.dumps(settings, ensure_ascii=False)
        with self._lock:
            self._conn.execute(
                """
                INSERT INTO player_preferences (player_id, mode, schema_version, settings, updated_at)
                VALUES (?, ?, ?, ?, ?)
                ON CONFLICT(player_id, mode) DO UPDATE SET
                    schema_version = excluded.schema_version,
                    settings = excluded.settings,
                    updated_at = excluded.updated_at
                """,
                (player_id, mode, schema_version, settings_json, now),
            )
            self._conn.commit()
        return {
            "mode": mode,
            "schema_version": schema_version,
            "settings": settings,
            "updated_at": now,
        }

    def delete_player_account(self, player_id: str, token_jti: str, token_exp_iso: str) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            row = self._conn.execute(
                "SELECT public_id FROM player_profiles WHERE id = ? AND deleted_at IS NULL",
                (player_id,),
            ).fetchone()
            if not row:
                raise ApiError(404, "NOT_FOUND", "Active player profile not found.")
            pub_id = row["public_id"]
            self._conn.execute(
                """
                UPDATE player_profiles
                SET deleted_at = ?, nickname = 'deleted', updated_at = ?
                WHERE id = ?
                """,
                (now, now, player_id),
            )
            self._conn.execute("DELETE FROM player_preferences WHERE player_id = ?", (player_id,))
            self._conn.execute("UPDATE player_refresh_tokens SET revoked_at = ? WHERE player_id = ?", (now, player_id))
            self._conn.execute(
                """
                INSERT OR REPLACE INTO token_revocations (jti, subject_type, subject_id, revoked_at, expires_at, reason)
                VALUES (?, 'player', ?, ?, ?, 'account_deleted')
                """,
                (token_jti, player_id, now, token_exp_iso),
            )
            self._conn.execute(
                """
                INSERT INTO subject_revocations (subject_type, subject_id, revoked_before, reason, updated_at)
                VALUES ('player', ?, ?, 'account_deleted', ?)
                ON CONFLICT(subject_type, subject_id) DO UPDATE SET
                    revoked_before = excluded.revoked_before,
                    reason = excluded.reason,
                    updated_at = excluded.updated_at
                """,
                (player_id, now, now),
            )
            self._conn.commit()
        return {"deleted": True, "public_id": pub_id}

    def revoke_token(self, jti: str, subject_type: str, subject_id: str, expires_at: str, reason: str = "revoked") -> None:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            self._conn.execute(
                """
                INSERT OR REPLACE INTO token_revocations (jti, subject_type, subject_id, revoked_at, expires_at, reason)
                VALUES (?, ?, ?, ?, ?, ?)
                """,
                (jti, subject_type, subject_id, now, expires_at, reason),
            )
            self._conn.commit()

    def is_token_revoked(self, jti: str, subject_type: str, subject_id: str, iat_ts: float) -> bool:
        self._check_available()
        with self._read_lock:
            rows = self._conn.execute(
                """
                SELECT 1 AS kind, NULL AS revoked_before
                FROM token_revocations
                WHERE jti = ?
                UNION ALL
                SELECT 2 AS kind, revoked_before
                FROM subject_revocations
                WHERE subject_type = ? AND subject_id = ?
                """,
                (jti, subject_type, subject_id),
            ).fetchall()
            for r in rows:
                if r["kind"] == 1:
                    return True
                if r["revoked_before"] is not None:
                    revoked_before_ts = parse_iso_ts(r["revoked_before"])
                    if iat_ts <= revoked_before_ts + 0.5:
                        return True
        return False

    # -----------------------------------------------------------------------
    # Server Instances, Bans, Ticket Verification & Consumption
    # -----------------------------------------------------------------------
    def get_server_instance(self, instance_id: str) -> Optional[Dict[str, Any]]:
        self._check_available()
        with self._read_lock:
            row = self._conn.execute(
                "SELECT * FROM server_instances WHERE instance_id = ?",
                (str(instance_id),),
            ).fetchone()
        return dict(row) if row else None

    def heartbeat_instance(self, *, server_id: str, instance_id: str, status: str,
                           map_name: str, current_players: int, max_players: int) -> Dict[str, Any]:
        self._check_available()
        if (status not in {"starting", "online", "draining", "offline"}
                or not isinstance(map_name, str) or not 1 <= len(map_name) <= 64
                or any(ord(ch) < 32 for ch in map_name)
                or type(max_players) is not int or not 1 <= max_players <= 8
                or type(current_players) is not int or not 0 <= current_players <= max_players):
            raise ApiError(422, "VALIDATION_ERROR", "Invalid authoritative instance heartbeat.")
        with self._lock:
            instance = self.get_server_instance(instance_id)
            if (not instance or instance["server_id"] != server_id
                    or instance.get("parent_instance_id") is not None):
                raise ApiError(403, "SERVER_SCOPE_DENIED", "Invalid root instance for this server.")
            self._conn.execute(
                """UPDATE server_instances SET status = ?, map_name = ?, current_players = ?,
                   max_players = ?, last_heartbeat_at = ? WHERE instance_id = ?""",
                (status, map_name, current_players, max_players, utc_now_iso(), instance_id),
            )
            self._conn.commit()
        return {"updated": True, "server_instance_id": instance_id}

    def _room_parent(self, server_id: str, parent_relay_instance_id: str, *, allow_closed=False):
        parent = self.get_server_instance(parent_relay_instance_id)
        if (not parent or parent["server_id"] != server_id or parent["mode"] != "coop"
                or parent.get("parent_instance_id") is not None):
            raise ApiError(403, "SERVER_SCOPE_DENIED", "Invalid relay parent for this server.")
        if not allow_closed and parent["status"] not in ("starting", "online"):
            raise ApiError(409, "RELAY_NOT_ACTIVE", "Relay instance cannot create rooms.")
        return parent

    def register_room_instance(self, *, server_id: str, parent_relay_instance_id: str,
                               room_instance_id: str) -> Dict[str, Any]:
        """Register a private room namespace; do not publish its ID or code."""
        self._check_available()
        try:
            parent_id, room_id = str(uuid.UUID(parent_relay_instance_id)), str(uuid.UUID(room_instance_id))
        except (ValueError, TypeError, AttributeError) as exc:
            raise ApiError(422, "VALIDATION_ERROR", "Room and relay identities must be UUIDs.") from exc
        if parent_id == room_id:
            raise ApiError(422, "VALIDATION_ERROR", "A room cannot be its own relay parent.")
        with self._lock:
            parent = self._room_parent(server_id, parent_id)
            room = self.get_server_instance(room_id)
            if room:
                if room["server_id"] != server_id or room.get("parent_instance_id") != parent_id or room["mode"] != "coop":
                    raise ApiError(409, "INSTANCE_CONFLICT", "Room identity is already assigned.")
                if room["status"] not in ("starting", "online"):
                    raise ApiError(409, "ROOM_CLOSED", "Closed room identities cannot be reused.")
            else:
                now = utc_now_iso()
                self._conn.execute(
                    """INSERT INTO server_instances
                       (instance_id, parent_instance_id, server_id, server_run_id, mode,
                        map_name, max_players, current_players, status, started_at, last_heartbeat_at)
                       VALUES (?, ?, ?, ?, 'coop', ?, ?, 0, 'online', ?, ?)""",
                    (room_id, parent_id, server_id, secrets.token_hex(16), parent["map_name"],
                     parent["max_players"], now, now),
                )
            self._conn.commit()
        return {"registered": True, "server_instance_id": room_id}

    def close_room_instance(self, *, server_id: str, parent_relay_instance_id: str,
                            room_instance_id: str, leave_reason: str = "room_closed") -> Dict[str, Any]:
        self._check_available()
        if (not isinstance(leave_reason, str) or not 1 <= len(leave_reason) <= 64
                or any(ord(ch) < 32 for ch in leave_reason)):
            raise ApiError(422, "VALIDATION_ERROR", "Invalid room close reason.")
        with self._lock:
            self._room_parent(server_id, parent_relay_instance_id, allow_closed=True)
            room = self.get_server_instance(room_instance_id)
            if room:
                if room["server_id"] != server_id or room.get("parent_instance_id") != parent_relay_instance_id or room["mode"] != "coop":
                    raise ApiError(403, "SERVER_SCOPE_DENIED", "Room does not belong to this relay.")
                now = utc_now_iso()
                self._conn.execute(
                    "UPDATE participations SET left_at = ?, leave_reason = ? WHERE instance_id = ? AND left_at IS NULL",
                    (now, leave_reason, room_instance_id),
                )
                self._conn.execute(
                    "UPDATE server_instances SET status = 'offline', current_players = 0, ended_at = COALESCE(ended_at, ?) WHERE instance_id = ?",
                    (now, room_instance_id),
                )
            self._conn.commit()
        return {"closed": True, "server_instance_id": room_instance_id}

    def is_player_banned(self, server_id: str, player_id: str) -> bool:
        self._check_available()
        now_ts = time.time()
        with self._read_lock:
            rows = self._conn.execute(
                """
                SELECT expires_at FROM server_bans
                WHERE server_id = ? AND player_id = ? AND revoked_at IS NULL
                """,
                (server_id, player_id),
            ).fetchall()
        for r in rows:
            exp = r["expires_at"]
            if exp is None or parse_iso_ts(exp) > now_ts:
                return True
        return False

    def verify_server_credential(self, server_id: str, bearer_secret: str) -> bool:
        self._check_available()
        if not server_id or not bearer_secret:
            return False
        token_hash = hashlib.sha256(bearer_secret.encode("utf-8")).hexdigest()
        now_ts = time.time()
        with self._read_lock:
            row = self._conn.execute(
                """
                SELECT server_id, active, expires_at
                FROM server_credentials
                WHERE token_hash = ?
                """,
                (token_hash,),
            ).fetchone()
        if not row or not row["active"] or row["server_id"] != server_id:
            return False
        if row["expires_at"] and parse_iso_ts(row["expires_at"]) <= now_ts:
            return False
        return True

    def verify_player_session_state(
        self,
        *,
        player_id: str,
        jti: str,
        family_id: Optional[str],
        iat_ts: float,
    ) -> Tuple[Optional[str], Optional[Dict[str, Any]]]:
        """Single-round-trip verification of revocation, refresh family, and active profile."""
        self._check_available()
        now_iso = utc_now_iso()
        with self._read_lock:
            row = self._conn.execute(
                """
                SELECT
                    p.id, p.public_id, p.nickname, p.created_at, p.updated_at,
                    (SELECT COUNT(*) FROM token_revocations WHERE jti = ?) AS jti_revoked,
                    (SELECT revoked_before FROM subject_revocations WHERE subject_type = 'player' AND subject_id = ? LIMIT 1) AS revoked_before,
                    (SELECT COUNT(*) FROM player_refresh_tokens WHERE family_id = ? AND player_id = ?) AS fam_total,
                    (SELECT COUNT(*) FROM player_refresh_tokens WHERE family_id = ? AND player_id = ? AND revoked_at IS NOT NULL) AS fam_revoked,
                    (SELECT COUNT(*) FROM player_refresh_tokens WHERE family_id = ? AND player_id = ? AND expires_at > ?) AS fam_valid
                FROM player_profiles p
                WHERE p.id = ? AND p.deleted_at IS NULL
                """,
                (
                    jti,
                    player_id,
                    family_id,
                    player_id,
                    family_id,
                    player_id,
                    family_id,
                    player_id,
                    now_iso,
                    player_id,
                ),
            ).fetchone()
        if not row:
            return "Player profile is deleted or inactive.", None
        if int(row["jti_revoked"] or 0) > 0:
            return "Player token has been revoked.", None
        if row["revoked_before"] is not None and iat_ts <= parse_iso_ts(row["revoked_before"]) + 0.5:
            return "Player token has been revoked.", None
        if family_id is not None:
            if int(row["fam_total"] or 0) == 0 or int(row["fam_revoked"] or 0) > 0 or int(row["fam_valid"] or 0) == 0:
                return "Player session has been revoked.", None
        return None, {
            "id": row["id"],
            "public_id": row["public_id"],
            "nickname": row["nickname"],
            "created_at": row["created_at"],
            "updated_at": row["updated_at"],
        }

    def consume_join_ticket(
        self,
        *,
        server_id: str,
        jti: str,
        server_instance_id: str,
        player_id: str,
        expires_at: str,
    ) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            chk = self._conn.execute(
                """
                SELECT
                    (SELECT COUNT(*) FROM server_instances WHERE instance_id = ? AND server_id = ? AND status IN ('starting', 'online')) AS inst_ok,
                    (SELECT COUNT(*) FROM player_profiles WHERE id = ? AND deleted_at IS NULL) AS player_ok,
                    (SELECT COUNT(*) FROM server_bans WHERE server_id = ? AND player_id = ? AND revoked_at IS NULL AND (expires_at IS NULL OR expires_at > ?)) AS banned
                """,
                (server_instance_id, server_id, player_id, server_id, player_id, now),
            ).fetchone()
            if not chk or int(chk["inst_ok"] or 0) == 0:
                raise ApiError(404, "NOT_FOUND", "Target server instance is not active for this server.")
            if int(chk["player_ok"] or 0) == 0:
                raise ApiError(401, "UNAUTHORIZED", "Player profile is no longer active.")
            if int(chk["banned"] or 0) > 0:
                raise ApiError(403, "PLAYER_BANNED", "Player is banned from this server.")
            cur = self._conn.execute(
                """
                INSERT OR IGNORE INTO join_tickets_used (jti, instance_id, player_id, consumed_at, expires_at)
                VALUES (?, ?, ?, ?, ?)
                """,
                (jti, server_instance_id, player_id, now, expires_at),
            )
            if cur.rowcount == 0:
                raise ApiError(409, "TICKET_REPLAYED", "Join ticket JTI has already been consumed.")
            self._conn.commit()
        return {"consumed": True, "jti": jti}

    # -----------------------------------------------------------------------
    # Participation Bind / Unbind & Authoritative Service Event Ingestion
    # -----------------------------------------------------------------------
    def bind_participation(
        self,
        *,
        server_id: str,
        server_instance_id: str,
        connection_id: int,
        slot: int,
        player_id: str,
        public_id: str,
        ticket_jti: Optional[str] = None,
    ) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            inst = self.get_server_instance(server_instance_id)
            if not inst or inst["server_id"] != server_id:
                raise ApiError(404, "NOT_FOUND", "Server instance not found for this server.")
            if inst.get("parent_instance_id"):
                if inst["status"] not in ("starting", "online"):
                    raise ApiError(409, "ROOM_CLOSED", "Cannot bind a closed room.")
                ticket = self._conn.execute(
                    "SELECT instance_id, player_id FROM join_tickets_used WHERE jti = ?", (ticket_jti,)
                ).fetchone() if ticket_jti else None
                profile = self.get_active_player(player_id)
                if (not ticket or ticket["instance_id"] != inst["parent_instance_id"]
                        or ticket["player_id"] != player_id or not profile or profile["public_id"] != public_id):
                    raise ApiError(403, "ROOM_TICKET_REQUIRED", "Room participation requires its relay's consumed player ticket.")
            # Close any stale open participation on the same (instance_id, slot) with lower connection_id
            self._conn.execute(
                """
                UPDATE participations
                SET left_at = ?, leave_reason = 'slot_turnover'
                WHERE instance_id = ? AND slot = ? AND left_at IS NULL AND connection_id < ?
                """,
                (now, server_instance_id, slot, connection_id),
            )
            existing = self._conn.execute(
                "SELECT participation_id FROM participations WHERE instance_id = ? AND connection_id = ?",
                (server_instance_id, connection_id),
            ).fetchone()
            if existing:
                part_id = existing["participation_id"]
            else:
                part_id = str(uuid.uuid4())
                self._conn.execute(
                    """
                    INSERT INTO participations (
                        participation_id, instance_id, player_id, public_id,
                        connection_id, slot, ticket_jti, joined_at, left_at, leave_reason
                    )
                    VALUES (?, ?, ?, ?, ?, ?, ?, ?, NULL, NULL)
                    """,
                    (part_id, server_instance_id, player_id, public_id, connection_id, slot, ticket_jti, now),
                )
            self._sync_instance_player_count(server_instance_id)
            self._conn.commit()
        return {"bound": True, "participation_id": part_id}

    def unbind_participation(
        self,
        *,
        server_id: str,
        server_instance_id: str,
        connection_id: int,
        slot: int,
        leave_reason: str = "disconnect",
    ) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            inst = self.get_server_instance(server_instance_id)
            if not inst or inst["server_id"] != server_id:
                raise ApiError(404, "NOT_FOUND", "Server instance not found for this server.")
            self._conn.execute(
                """
                UPDATE participations
                SET left_at = ?, leave_reason = ?
                WHERE instance_id = ? AND connection_id = ? AND slot = ? AND left_at IS NULL
                """,
                (now, leave_reason, server_instance_id, connection_id, slot),
            )
            self._sync_instance_player_count(server_instance_id)
            self._conn.commit()
        return {"unbound": True}

    def _sync_instance_player_count(self, instance_id: str) -> None:
        row = self._conn.execute(
            "SELECT COUNT(*) AS cnt FROM participations WHERE instance_id = ? AND left_at IS NULL",
            (instance_id,),
        ).fetchone()
        cnt = int(row["cnt"]) if row else 0
        self._conn.execute(
            "UPDATE server_instances SET current_players = MIN(max_players, ?) WHERE instance_id = ?",
            (cnt, instance_id),
        )

    def _enforce_outbox_cap_locked(self) -> None:
        row = self._conn.execute(
            "SELECT COUNT(*) AS cnt FROM event_outbox WHERE status IN ('pending', 'delivering')"
        ).fetchone()
        pending_count = int(row["cnt"]) if row else 0
        if pending_count < self.outbox_pending_cap:
            return
        # Prune oldest non-critical pending events (player.joined / player.left) first
        excess = (pending_count - self.outbox_pending_cap) + 1
        self._conn.execute(
            """
            DELETE FROM event_outbox
            WHERE outbox_id IN (
                SELECT outbox_id FROM event_outbox
                WHERE status = 'pending' AND event_type IN ('player.joined', 'player.left')
                ORDER BY outbox_id ASC
                LIMIT ?
            )
            """,
            (excess,),
        )

    def ingest_service_event(self, server_id: str, envelope: Dict[str, Any]) -> Dict[str, Any]:
        self._check_available()
        event_id = str(envelope["event_id"])
        event_type = envelope["event_type"]
        instance_id = str(envelope["server_instance_id"])
        visibility = envelope.get("visibility", "private")
        revision = envelope.get("revision")
        data = dict(envelope["data"])
        now = utc_now_iso()

        with self._lock:
            inst = self.get_server_instance(instance_id)
            if not inst or inst["server_id"] != server_id:
                raise ApiError(404, "NOT_FOUND", "Server instance does not belong to authenticated server.")

            dup = self._conn.execute(
                "SELECT 1 FROM event_outbox WHERE event_id = ?",
                (event_id,),
            ).fetchone()
            if dup:
                return {"accepted": True, "event_id": event_id, "duplicate": True}

            # Always persist authoritative match_results regardless of outbox cap
            if event_type == "match.finished":
                self._conn.execute(
                    """
                    INSERT OR IGNORE INTO match_results (
                        match_id, instance_id, external_match_seq, mode, map_name,
                        reason, winner, score_a, score_b, participant_stats, finished_at
                    )
                    VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                    """,
                    (
                        event_id,
                        instance_id,
                        int(data["match_seq"]),
                        data["mode"],
                        data["map"],
                        int(data["reason"]),
                        int(data["winner"]),
                        int(data["score_a"]),
                        int(data["score_b"]),
                        json.dumps(data.get("participants", [])),
                        now,
                    ),
                )
            elif event_type == "player.joined":
                conn_id = int(data["connection_id"])
                slot = int(data["slot"])
                pub_id = data["public_id"]
                self._conn.execute(
                    """
                    UPDATE participations
                    SET left_at = ?, leave_reason = 'slot_turnover'
                    WHERE instance_id = ? AND slot = ? AND left_at IS NULL AND connection_id < ?
                    """,
                    (now, instance_id, slot, conn_id),
                )
                p_row = self._conn.execute(
                    "SELECT id FROM player_profiles WHERE public_id = ?",
                    (pub_id,),
                ).fetchone()
                pid = p_row["id"] if p_row else str(uuid.uuid4())
                self._conn.execute(
                    """
                    INSERT OR IGNORE INTO participations (
                        participation_id, instance_id, player_id, public_id,
                        connection_id, slot, ticket_jti, joined_at, left_at, leave_reason
                    )
                    VALUES (?, ?, ?, ?, ?, ?, NULL, ?, NULL, NULL)
                    """,
                    (str(uuid.uuid4()), instance_id, pid, pub_id, conn_id, slot, now),
                )
                self._sync_instance_player_count(instance_id)
            elif event_type == "player.left":
                conn_id = int(data["connection_id"])
                slot = int(data["slot"])
                self._conn.execute(
                    """
                    UPDATE participations
                    SET left_at = ?, leave_reason = ?
                    WHERE instance_id = ? AND connection_id = ? AND slot = ? AND left_at IS NULL
                    """,
                    (now, data["reason"], instance_id, conn_id, slot),
                )
                self._sync_instance_player_count(instance_id)

            self._enforce_outbox_cap_locked()
            sanitized_envelope = {
                "event_id": event_id,
                "event_type": event_type,
                "schema_version": 1,
                "occurred_at": envelope["occurred_at"],
                "server_id": server_id,
                "server_instance_id": instance_id,
                "sequence": int(envelope.get("sequence", 0)),
                "revision": revision,
                "visibility": visibility,
                "data": data,
            }
            self._conn.execute(
                """
                INSERT INTO event_outbox (
                    event_id, event_type, server_id, instance_id, revision,
                    visibility, payload, status, attempts, next_attempt_at, created_at
                )
                VALUES (?, ?, ?, ?, ?, ?, ?, 'pending', 0, ?, ?)
                """,
                (
                    event_id,
                    event_type,
                    server_id,
                    instance_id,
                    revision,
                    visibility,
                    json.dumps(sanitized_envelope, ensure_ascii=False),
                    now,
                    now,
                ),
            )
            self._conn.commit()
        return {"accepted": True, "event_id": event_id, "duplicate": False}

    # -----------------------------------------------------------------------
    # Server Configs, Optimistic Concurrency & Service Acks
    # -----------------------------------------------------------------------
    def get_server_config(self, server_id: str) -> Dict[str, Any]:
        self._check_available()
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM server_configs WHERE server_id = ?",
                (server_id,),
            ).fetchone()
        if not row:
            raise ApiError(404, "NOT_FOUND", f"Server '{server_id}' not found.")
        return {
            "server_id": row["server_id"],
            "desired_revision": int(row["desired_revision"]),
            "effective_revision": int(row["effective_revision"]),
            "desired_config": json.loads(row["desired_config"]),
            "effective_config": json.loads(row["effective_config"]),
            "restart_required": bool(row["restart_required"]),
            "restart_required_fields": json.loads(row["restart_required_fields"]),
            "applicability": {
                "immediate": list(IMMEDIATE_CONFIG_KEYS),
                "next_match": list(NEXT_MATCH_CONFIG_KEYS),
                "restart_required": list(RESTART_REQUIRED_CONFIG_KEYS),
            },
        }

    def ack_server_config(
        self,
        *,
        server_id: str,
        server_instance_id: str,
        revision: int,
        status: str,
        effective_config: Dict[str, Any],
        restart_required: bool,
        restart_required_fields: List[str],
        error_message: Optional[str],
    ) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            inst = self.get_server_instance(server_instance_id)
            if not inst or inst["server_id"] != server_id or inst["status"] not in ("starting", "online"):
                raise ApiError(404, "NOT_FOUND", "Active server instance not found for config ack.")
            cfg_row = self._conn.execute(
                "SELECT desired_revision, effective_revision FROM server_configs WHERE server_id = ?",
                (server_id,),
            ).fetchone()
            if not cfg_row:
                raise ApiError(404, "NOT_FOUND", "Server config not found.")

            self._conn.execute(
                """
                UPDATE server_config_revisions
                SET status = ?, error_message = ?, acked_at = ?
                WHERE server_id = ? AND revision = ?
                """,
                (status, error_message, now, server_id, revision),
            )
            if status == "applied":
                # Monotonic guard: effective_revision < revision <= desired_revision
                self._conn.execute(
                    """
                    UPDATE server_configs
                    SET effective_revision = ?,
                        effective_config = ?,
                        restart_required = ?,
                        restart_required_fields = ?,
                        applied_at = ?
                    WHERE server_id = ? AND effective_revision < ? AND ? <= desired_revision
                    """,
                    (
                        revision,
                        json.dumps(effective_config),
                        1 if restart_required else 0,
                        json.dumps(restart_required_fields),
                        now,
                        server_id,
                        revision,
                        revision,
                    ),
                )
            self._conn.commit()
            updated = self.get_server_config(server_id)
        return {
            "server_id": server_id,
            "desired_revision": updated["desired_revision"],
            "effective_revision": updated["effective_revision"],
        }

    def ack_moderation_action(self, server_id: str, action_id: str, status: str, detail: Optional[str]) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            row = self._conn.execute(
                "SELECT server_id FROM moderation_actions WHERE action_id = ?",
                (action_id,),
            ).fetchone()
            if not row or row["server_id"] != server_id:
                raise ApiError(404, "NOT_FOUND", "Moderation action not found for this server.")
            self._conn.execute(
                "UPDATE moderation_actions SET status = ?, acked_at = ? WHERE action_id = ?",
                (status, now, action_id),
            )
            self._conn.commit()
        return {"acknowledged": True}

    # -----------------------------------------------------------------------
    # Admin Users, Scopes, Audit Logs, Config Patch, Moderation & Webhooks
    # -----------------------------------------------------------------------
    def seed_admin_user(
        self,
        *,
        handle: str,
        password_hash: str,
        totp_secret_encrypted: str,
        admin_id: Optional[str] = None,
        mfa_enabled: bool = True,
        active: bool = True,
        server_scopes: Optional[Dict[str, List[str]]] = None,
    ) -> str:
        self._check_available()
        aid = admin_id or str(uuid.uuid4())
        now = utc_now_iso()
        with self._lock:
            self._conn.execute(
                """
                INSERT INTO admin_users (
                    admin_id, handle, password_hash, totp_secret_encrypted,
                    last_totp_step, mfa_enabled, active, created_at
                )
                VALUES (?, ?, ?, ?, NULL, ?, ?, ?)
                ON CONFLICT(handle) DO UPDATE SET
                    password_hash = excluded.password_hash,
                    totp_secret_encrypted = excluded.totp_secret_encrypted,
                    mfa_enabled = excluded.mfa_enabled,
                    active = excluded.active
                """,
                (aid, handle, password_hash, totp_secret_encrypted, 1 if mfa_enabled else 0, 1 if active else 0, now),
            )
            if server_scopes:
                for sid, scopes in server_scopes.items():
                    self._conn.execute(
                        """
                        INSERT INTO admin_server_scopes (admin_id, server_id, scopes)
                        VALUES (?, ?, ?)
                        ON CONFLICT(admin_id, server_id) DO UPDATE SET scopes = excluded.scopes
                        """,
                        (aid, sid, json.dumps(list(scopes))),
                    )
            self._conn.commit()
        return aid

    def get_admin_by_handle(self, handle: str) -> Optional[Dict[str, Any]]:
        self._check_available()
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM admin_users WHERE handle = ?",
                (handle,),
            ).fetchone()
        return dict(row) if row else None

    def get_admin_by_id(self, admin_id: str) -> Optional[Dict[str, Any]]:
        self._check_available()
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM admin_users WHERE admin_id = ?",
                (admin_id,),
            ).fetchone()
        return dict(row) if row else None

    def try_advance_admin_totp_step(self, admin_id: str, step: int) -> bool:
        self._check_available()
        with self._lock:
            cur = self._conn.execute(
                """
                UPDATE admin_users
                SET last_totp_step = ?
                WHERE admin_id = ? AND (last_totp_step IS NULL OR last_totp_step < ?)
                """,
                (step, admin_id, step),
            )
            self._conn.commit()
            return cur.rowcount == 1

    def get_admin_server_scopes(self, admin_id: str, server_id: str) -> List[str]:
        self._check_available()
        with self._lock:
            row = self._conn.execute(
                "SELECT scopes FROM admin_server_scopes WHERE admin_id = ? AND server_id = ?",
                (admin_id, server_id),
            ).fetchone()
        if not row:
            return []
        return list(json.loads(row["scopes"]))

    def append_audit_log(
        self,
        *,
        request_id: str,
        admin_id: Optional[str],
        server_id: Optional[str],
        action: str,
        outcome: str,
        target_ref: Optional[Dict[str, Any]] = None,
        before_revision: Optional[int] = None,
        after_revision: Optional[int] = None,
        details: Optional[Dict[str, Any]] = None,
    ) -> int:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            cur = self._conn.execute(
                """
                INSERT INTO admin_audit_log (
                    occurred_at, request_id, admin_id, server_id, action,
                    target_ref, before_revision, after_revision, outcome, details
                )
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    now,
                    request_id,
                    admin_id,
                    server_id,
                    action,
                    json.dumps(target_ref) if target_ref is not None else None,
                    before_revision,
                    after_revision,
                    outcome,
                    json.dumps(details or {}),
                ),
            )
            self._conn.commit()
            return int(cur.lastrowid or 0)

    def list_audit_logs(self, server_id: Optional[str] = None, limit: int = 50) -> List[Dict[str, Any]]:
        self._check_available()
        with self._lock:
            if server_id:
                rows = self._conn.execute(
                    """
                    SELECT * FROM admin_audit_log
                    WHERE server_id = ?
                    ORDER BY audit_id DESC
                    LIMIT ?
                    """,
                    (server_id, limit),
                ).fetchall()
            else:
                rows = self._conn.execute(
                    "SELECT * FROM admin_audit_log ORDER BY audit_id DESC LIMIT ?",
                    (limit,),
                ).fetchall()
        out = []
        for r in rows:
            out.append(
                {
                    "audit_id": int(r["audit_id"]),
                    "occurred_at": r["occurred_at"],
                    "request_id": r["request_id"],
                    "admin_id": r["admin_id"],
                    "server_id": r["server_id"],
                    "action": r["action"],
                    "target_ref": json.loads(r["target_ref"]) if r["target_ref"] else None,
                    "before_revision": r["before_revision"],
                    "after_revision": r["after_revision"],
                    "outcome": r["outcome"],
                    "details": json.loads(r["details"]),
                }
            )
        return out

    def apply_admin_config_patch(
        self,
        *,
        server_id: str,
        admin_id: str,
        request_id: str,
        expected_revision: int,
        new_config: Dict[str, Any],
        control_agent_apply_fn,
    ) -> Tuple[int, Dict[str, Any]]:
        """Execute deterministic idempotency, optimistic concurrency, and Control Agent apply."""
        self._check_available()
        payload_hash = canonical_payload_hash(expected_revision, new_config)
        now = utc_now_iso()

        with self._lock:
            cfg_row = self._conn.execute(
                "SELECT * FROM server_configs WHERE server_id = ?",
                (server_id,),
            ).fetchone()
            if not cfg_row:
                raise ApiError(404, "NOT_FOUND", f"Server '{server_id}' not found.")

            current_desired = int(cfg_row["desired_revision"])
            current_cfg = json.loads(cfg_row["desired_config"])

            # 1. Check idempotency (server_id, request_id) FIRST
            existing_req = self._conn.execute(
                "SELECT * FROM server_config_revisions WHERE server_id = ? AND request_id = ?",
                (server_id, request_id),
            ).fetchone()
            if existing_req:
                if existing_req["author_admin_id"] != admin_id or existing_req["payload_hash"] != payload_hash:
                    self.append_audit_log(
                        request_id=request_id,
                        admin_id=admin_id,
                        server_id=server_id,
                        action="config.patch",
                        before_revision=current_desired,
                        after_revision=current_desired,
                        outcome="conflict",
                        details={"reason": "idempotency_payload_mismatch"},
                    )
                    raise ApiError(
                        409,
                        "IDEMPOTENCY_CONFLICT",
                        "request_id was already used with a different payload or principal.",
                    )
                state = self.get_server_config(server_id)
                status_code = 200 if state["effective_revision"] >= int(existing_req["revision"]) else 202
                return status_code, state

            # 2. Check optimistic concurrency expected_revision == desired_revision
            if expected_revision != current_desired:
                self.append_audit_log(
                    request_id=request_id,
                    admin_id=admin_id,
                    server_id=server_id,
                    action="config.patch",
                    before_revision=current_desired,
                    after_revision=current_desired,
                    outcome="conflict",
                    details={"expected_revision": expected_revision, "current_revision": current_desired},
                )
                raise ApiError(
                    409,
                    "CONFLICT",
                    "Configuration revision mismatch.",
                    details={"expected_revision": expected_revision, "current_revision": current_desired},
                )

            next_revision = current_desired + 1
            restart_fields = [
                k for k in RESTART_REQUIRED_CONFIG_KEYS if new_config.get(k) != current_cfg.get(k)
            ]
            restart_req = len(restart_fields) > 0

            # 3. Call Control Agent synchronously; rollback without advancing desired_revision if unavailable
            try:
                agent_result = control_agent_apply_fn(
                    server_id=server_id,
                    request_id=request_id,
                    desired_revision=next_revision,
                    config=new_config,
                    restart_required=restart_req,
                    restart_required_fields=restart_fields,
                )
            except ApiError as exc:
                self.append_audit_log(
                    request_id=request_id,
                    admin_id=admin_id,
                    server_id=server_id,
                    action="config.patch",
                    before_revision=current_desired,
                    after_revision=current_desired,
                    outcome="failed",
                    details={"error": exc.code},
                )
                raise

            applied_immediately = bool(agent_result and agent_result.get("status") == "applied")
            rev_status = "applied" if applied_immediately else "desired"
            new_effective_rev = next_revision if applied_immediately else int(cfg_row["effective_revision"])
            new_effective_cfg = json.dumps(new_config) if applied_immediately else cfg_row["effective_config"]

            self._conn.execute(
                """
                UPDATE server_configs
                SET desired_revision = ?,
                    desired_config = ?,
                    effective_revision = ?,
                    effective_config = ?,
                    restart_required = ?,
                    restart_required_fields = ?,
                    updated_by_admin_id = ?,
                    updated_at = ?,
                    applied_at = CASE WHEN ? THEN ? ELSE applied_at END
                WHERE server_id = ?
                """,
                (
                    next_revision,
                    json.dumps(new_config),
                    new_effective_rev,
                    new_effective_cfg,
                    1 if restart_req else 0,
                    json.dumps(restart_fields),
                    admin_id,
                    now,
                    1 if applied_immediately else 0,
                    now,
                    server_id,
                ),
            )
            self._conn.execute(
                """
                INSERT INTO server_config_revisions (
                    server_id, revision, request_id, payload_hash, config,
                    author_admin_id, status, created_at, acked_at
                )
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    server_id,
                    next_revision,
                    request_id,
                    payload_hash,
                    json.dumps(new_config),
                    admin_id,
                    rev_status,
                    now,
                    now if applied_immediately else None,
                ),
            )
            self.append_audit_log(
                request_id=request_id,
                admin_id=admin_id,
                server_id=server_id,
                action="config.patch",
                before_revision=current_desired,
                after_revision=next_revision,
                outcome="allowed",
                details={"restart_required": restart_req, "restart_required_fields": restart_fields},
            )
            self._conn.commit()
            state = self.get_server_config(server_id)
            return (200 if applied_immediately else 202), state

    def create_moderation_action(
        self,
        *,
        server_id: str,
        admin_id: str,
        request_id: str,
        server_instance_id: str,
        connection_id: int,
        slot: int,
        action_type: str,
        reason: str,
        duration_seconds: int,
        control_agent_moderate_fn,
    ) -> Tuple[int, Dict[str, Any]]:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            existing = self._conn.execute(
                "SELECT action_id, status, server_id, instance_id, connection_id, slot, action_type FROM moderation_actions WHERE request_id = ?",
                (request_id,),
            ).fetchone()
            if existing:
                if (
                    existing["server_id"] != server_id
                    or existing["instance_id"] != server_instance_id
                    or int(existing["connection_id"]) != connection_id
                    or int(existing["slot"]) != slot
                    or existing["action_type"] != action_type
                ):
                    raise ApiError(409, "IDEMPOTENCY_CONFLICT", "request_id already used with different moderation target.")
                return (200 if existing["status"] == "applied" else 202), {
                    "action_id": existing["action_id"],
                    "status": existing["status"],
                }

            inst = self.get_server_instance(server_instance_id)
            if not inst or inst["server_id"] != server_id:
                raise ApiError(404, "NOT_FOUND", "Server instance not found for this server.")

            part = self._conn.execute(
                """
                SELECT participation_id, player_id, public_id
                FROM participations
                WHERE instance_id = ? AND connection_id = ? AND slot = ? AND left_at IS NULL
                """,
                (server_instance_id, connection_id, slot),
            ).fetchone()
            if not part:
                self.append_audit_log(
                    request_id=request_id,
                    admin_id=admin_id,
                    server_id=server_id,
                    action=f"moderation.{action_type}",
                    target_ref={
                        "server_instance_id": server_instance_id,
                        "connection_id": connection_id,
                        "slot": slot,
                    },
                    outcome="conflict",
                    details={"reason": "participant_not_active"},
                )
                raise ApiError(
                    409,
                    "PARTICIPANT_NOT_ACTIVE",
                    "Target (server_instance_id, connection_id, slot) is no longer active.",
                )

            action_id = str(uuid.uuid4())
            target_player_id = part["player_id"]
            target_public_id = part["public_id"]

            agent_res = control_agent_moderate_fn(
                server_id=server_id,
                action_id=action_id,
                request_id=request_id,
                server_instance_id=server_instance_id,
                connection_id=connection_id,
                slot=slot,
                action=action_type,
                reason=reason,
                duration_seconds=duration_seconds,
            )
            status = agent_res.get("status", "pending") if isinstance(agent_res, dict) else "pending"

            self._conn.execute(
                """
                INSERT INTO moderation_actions (
                    action_id, request_id, server_id, instance_id, connection_id, slot,
                    target_player_id, target_public_id, action_type, reason, duration_seconds,
                    admin_id, status, created_at, acked_at
                )
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    action_id,
                    request_id,
                    server_id,
                    server_instance_id,
                    connection_id,
                    slot,
                    target_player_id,
                    target_public_id,
                    action_type,
                    reason,
                    duration_seconds,
                    admin_id,
                    status,
                    now,
                    now if status == "applied" else None,
                ),
            )

            if status == "applied":
                leave_reason = "banned" if action_type == "ban" else "kicked"
                self._conn.execute(
                    """
                    UPDATE participations
                    SET left_at = ?, leave_reason = ?
                    WHERE instance_id = ? AND connection_id = ? AND slot = ? AND left_at IS NULL
                    """,
                    (now, leave_reason, server_instance_id, connection_id, slot),
                )
                self._sync_instance_player_count(server_instance_id)

            ban_id = None
            if action_type == "ban":
                ban_id = str(uuid.uuid4())
                exp_iso = utc_now_iso(duration_seconds) if duration_seconds > 0 else None
                self._conn.execute(
                    """
                    INSERT INTO server_bans (
                        ban_id, server_id, player_id, public_id, reason,
                        banned_by_admin_id, created_at, expires_at, revoked_at
                    )
                    VALUES (?, ?, ?, ?, ?, ?, ?, ?, NULL)
                    """,
                    (ban_id, server_id, target_player_id, target_public_id, reason, admin_id, now, exp_iso),
                )

            self.append_audit_log(
                request_id=request_id,
                admin_id=admin_id,
                server_id=server_id,
                action=f"moderation.{action_type}",
                target_ref={
                    "server_instance_id": server_instance_id,
                    "connection_id": connection_id,
                    "slot": slot,
                    "public_id": target_public_id,
                    "ban_id": ban_id,
                },
                outcome="allowed",
                details={"reason": reason, "duration_seconds": duration_seconds, "status": status},
            )
            self._conn.commit()
        return (200 if status == "applied" else 202), {"action_id": action_id, "status": status, "ban_id": ban_id}

    def get_moderation_action(self, server_id: str, action_id: str) -> Dict[str, Any]:
        self._check_available()
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM moderation_actions WHERE server_id = ? AND action_id = ?",
                (server_id, action_id),
            ).fetchone()
        if not row:
            raise ApiError(404, "NOT_FOUND", "Moderation action not found.")
        return dict(row)

    def list_server_bans(self, server_id: str) -> List[Dict[str, Any]]:
        self._check_available()
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT ban_id, server_id, public_id, reason, banned_by_admin_id, created_at, expires_at
                FROM server_bans
                WHERE server_id = ? AND revoked_at IS NULL
                ORDER BY created_at DESC
                """,
                (server_id,),
            ).fetchall()
        return [dict(r) for r in rows]

    def revoke_server_ban(self, server_id: str, ban_id: str, admin_id: str, request_id: str) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM server_bans WHERE ban_id = ? AND server_id = ? AND revoked_at IS NULL",
                (ban_id, server_id),
            ).fetchone()
            if not row:
                raise ApiError(404, "NOT_FOUND", "Active server ban not found for this server.")
            self._conn.execute(
                "UPDATE server_bans SET revoked_at = ? WHERE ban_id = ? AND server_id = ?",
                (now, ban_id, server_id),
            )
            self.append_audit_log(
                request_id=request_id,
                admin_id=admin_id,
                server_id=server_id,
                action="moderation.unban",
                target_ref={"ban_id": ban_id, "public_id": row["public_id"]},
                outcome="allowed",
                details={},
            )
            self._conn.commit()
        return {"revoked": True, "ban_id": ban_id}

    # -----------------------------------------------------------------------
    # Webhooks & Outbox Queries
    # -----------------------------------------------------------------------
    def create_webhook_destination(
        self,
        *,
        destination_id: str,
        server_id: str,
        name: str,
        kind: str,
        url: str,
        secret_ciphertext: Optional[str],
        allow_private_room_codes: bool,
        event_types: List[str],
        created_by_admin_id: str,
        request_id: str,
    ) -> Dict[str, Any]:
        self._check_available()
        now = utc_now_iso()
        with self._lock:
            srv = self._conn.execute("SELECT 1 FROM servers WHERE server_id = ?", (server_id,)).fetchone()
            if not srv:
                raise ApiError(404, "NOT_FOUND", f"Server '{server_id}' not found.")
            self._conn.execute(
                """
                INSERT INTO webhook_destinations (
                    destination_id, server_id, name, kind, url, secret_ciphertext,
                    enabled, allow_private_room_codes, event_types, created_by_admin_id,
                    created_at, updated_at
                )
                VALUES (?, ?, ?, ?, ?, ?, 1, ?, ?, ?, ?, ?)
                """,
                (
                    destination_id,
                    server_id,
                    name,
                    kind,
                    url,
                    secret_ciphertext,
                    1 if allow_private_room_codes else 0,
                    json.dumps(list(event_types)),
                    created_by_admin_id,
                    now,
                    now,
                ),
            )
            self.append_audit_log(
                request_id=request_id,
                admin_id=created_by_admin_id,
                server_id=server_id,
                action="webhook.create",
                target_ref={"destination_id": destination_id, "kind": kind, "name": name},
                outcome="allowed",
                details={"event_types": list(event_types), "allow_private_room_codes": allow_private_room_codes},
            )
            self._conn.commit()
        return self._redact_webhook_row(
            {
                "destination_id": destination_id,
                "server_id": server_id,
                "name": name,
                "kind": kind,
                "url": url,
                "enabled": 1,
                "allow_private_room_codes": 1 if allow_private_room_codes else 0,
                "event_types": json.dumps(list(event_types)),
                "created_at": now,
                "updated_at": now,
            }
        )

    @staticmethod
    def _redact_webhook_row(row: Dict[str, Any]) -> Dict[str, Any]:
        url = str(row["url"])
        parts = url.split("/")
        url_preview = "/".join(parts[:3]) + "/***" if len(parts) >= 3 else "https://***"
        return {
            "destination_id": row["destination_id"],
            "server_id": row["server_id"],
            "name": row["name"],
            "kind": row["kind"],
            "url_preview": url_preview,
            "secret_redacted": True,
            "enabled": bool(row["enabled"]),
            "allow_private_room_codes": bool(row["allow_private_room_codes"]),
            "event_types": json.loads(row["event_types"]) if isinstance(row["event_types"], str) else row["event_types"],
            "created_at": row["created_at"],
            "updated_at": row["updated_at"],
        }

    def list_webhook_destinations(self, server_id: str, include_secrets: bool = False) -> List[Dict[str, Any]]:
        self._check_available()
        with self._lock:
            rows = self._conn.execute(
                "SELECT * FROM webhook_destinations WHERE server_id = ? ORDER BY created_at ASC",
                (server_id,),
            ).fetchall()
        if include_secrets:
            out = []
            for r in rows:
                d = dict(r)
                d["enabled"] = bool(d["enabled"])
                d["allow_private_room_codes"] = bool(d["allow_private_room_codes"])
                d["event_types"] = json.loads(d["event_types"])
                out.append(d)
            return out
        return [self._redact_webhook_row(dict(r)) for r in rows]

    def get_webhook_destination_raw(self, destination_id: str) -> Optional[Dict[str, Any]]:
        self._check_available()
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM webhook_destinations WHERE destination_id = ?",
                (destination_id,),
            ).fetchone()
        if not row:
            return None
        d = dict(row)
        d["enabled"] = bool(d["enabled"])
        d["allow_private_room_codes"] = bool(d["allow_private_room_codes"])
        d["event_types"] = json.loads(d["event_types"])
        return d

    def delete_webhook_destination(self, destination_id: str, admin_id: str, request_id: str) -> Dict[str, Any]:
        self._check_available()
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM webhook_destinations WHERE destination_id = ?",
                (destination_id,),
            ).fetchone()
            if not row:
                raise ApiError(404, "NOT_FOUND", "Webhook destination not found.")
            server_id = row["server_id"]
            self._conn.execute("DELETE FROM webhook_destinations WHERE destination_id = ?", (destination_id,))
            self.append_audit_log(
                request_id=request_id,
                admin_id=admin_id,
                server_id=server_id,
                action="webhook.delete",
                target_ref={"destination_id": destination_id},
                outcome="allowed",
                details={},
            )
            self._conn.commit()
        return {"deleted": True, "destination_id": destination_id, "server_id": server_id}

    def list_outbox_events(self, server_id: Optional[str] = None, status: Optional[str] = None, limit: int = 100) -> List[Dict[str, Any]]:
        self._check_available()
        query = "SELECT * FROM event_outbox WHERE 1=1"
        params: List[Any] = []
        if server_id:
            query += " AND server_id = ?"
            params.append(server_id)
        if status:
            query += " AND status = ?"
            params.append(status)
        query += " ORDER BY outbox_id ASC LIMIT ?"
        params.append(limit)
        with self._read_lock:
            rows = self._conn.execute(query, tuple(params)).fetchall()
        out = []
        for r in rows:
            out.append(
                {
                    "outbox_id": int(r["outbox_id"]),
                    "event_id": r["event_id"],
                    "event_type": r["event_type"],
                    "server_id": r["server_id"],
                    "instance_id": r["instance_id"],
                    "revision": r["revision"],
                    "visibility": r["visibility"],
                    "payload": json.loads(r["payload"]),
                    "status": r["status"],
                    "attempts": int(r["attempts"]),
                    "next_attempt_at": r["next_attempt_at"],
                    "last_error": r["last_error"],
                    "created_at": r["created_at"],
                    "delivered_at": r["delivered_at"],
                }
            )
        return out

    def list_due_outbox_events(self, server_id: Optional[str] = None, limit: int = 50, now_ts: Optional[float] = None) -> List[Dict[str, Any]]:
        self._check_available()
        now = datetime.fromtimestamp(now_ts if now_ts is not None else time.time(), timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        query = "SELECT * FROM event_outbox WHERE status IN ('pending', 'delivering') AND next_attempt_at <= ?"
        params: List[Any] = [now]
        if server_id:
            query += " AND server_id = ?"
            params.append(server_id)
        query += " ORDER BY outbox_id ASC LIMIT ?"
        params.append(limit)
        with self._read_lock:
            rows = self._conn.execute(query, params).fetchall()
            result = []
            for row in rows:
                value = dict(row)
                value["payload"] = json.loads(value["payload"])
                result.append(value)
            return result

    def update_outbox_event_state(
        self,
        event_id: str,
        *,
        status: str,
        attempts: int,
        next_attempt_at: Optional[str] = None,
        last_error: Optional[str] = None,
        delivered_at: Optional[str] = None,
    ) -> None:
        self._check_available()
        with self._lock:
            self._conn.execute(
                """
                UPDATE event_outbox
                SET status = ?,
                    attempts = ?,
                    next_attempt_at = COALESCE(?, next_attempt_at),
                    last_error = ?,
                    delivered_at = COALESCE(?, delivered_at)
                WHERE event_id = ?
                """,
                (status, attempts, next_attempt_at, last_error, delivered_at, event_id),
            )
            self._conn.commit()

    def record_webhook_delivery(
        self,
        *,
        event_id: str,
        destination_id: str,
        status: str,
        attempt: int,
        http_status: Optional[int],
        error_message: Optional[str],
    ) -> None:
        self._check_available()
        now = utc_now_iso()
        delivered_at = now if status == "delivered" else None
        with self._lock:
            self._conn.execute(
                """
                INSERT INTO webhook_deliveries (
                    event_id, destination_id, status, attempt, http_status,
                    error_message, created_at, delivered_at
                )
                VALUES (?, ?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(event_id, destination_id) DO UPDATE SET
                    status = excluded.status,
                    attempt = excluded.attempt,
                    http_status = excluded.http_status,
                    error_message = excluded.error_message,
                    delivered_at = COALESCE(excluded.delivered_at, webhook_deliveries.delivered_at)
                """,
                (event_id, destination_id, status, attempt, http_status, error_message, now, delivered_at),
            )
            self._conn.commit()

    def get_webhook_delivery(self, event_id: str, destination_id: str) -> Optional[Dict[str, Any]]:
        self._check_available()
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM webhook_deliveries WHERE event_id = ? AND destination_id = ?",
                (event_id, destination_id),
            ).fetchone()
        return dict(row) if row else None
