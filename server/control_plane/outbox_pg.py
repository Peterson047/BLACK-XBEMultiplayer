"""Persistent dispatch state and a crash-released, connection-owned worker lock."""
from __future__ import annotations

import copy
import hashlib
import re

SERVER_ID_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{1,62}$")


def validate_server_scope(server_ids):
    if not isinstance(server_ids, (tuple, list)) or not 1 <= len(server_ids) <= 16:
        raise ValueError("An explicit outbox server scope of 1..16 IDs is required")
    if any(not isinstance(sid, str) or not SERVER_ID_RE.fullmatch(sid) for sid in server_ids):
        raise ValueError("Invalid outbox server ID")
    return tuple(sorted(set(server_ids)))


def server_lock_key(server_id):
    # Stable across Python processes and releases, unlike hash(). A dedicated
    # namespace keeps this separate from API transaction-level locks.
    return int.from_bytes(hashlib.sha256(f"black-outbox:{server_id}".encode()).digest()[:8], "big", signed=True)


class MemoryDispatchState:
    """Explicit fixture/development state. The production CLI never selects it."""
    def __init__(self):
        self.states = {}

    def load(self, destination_id):
        return copy.deepcopy(self.states.get(destination_id, {}))

    def save(self, destination_id, state):
        self.states[destination_id] = copy.deepcopy(state)


class PostgresDispatchState:
    def __init__(self, database_url: str, *, server_ids):
        self.server_ids = validate_server_scope(server_ids)
        import psycopg
        from psycopg.types.json import Jsonb
        self._jsonb = Jsonb
        self.connection = psycopg.connect(database_url, autocommit=True, connect_timeout=10)
        self.connection.execute("SET ROLE black_service")
        self.connection.execute("SET search_path TO black_internal, public")
        self._leader = False
        self._owned_keys = []

    def acquire(self):
        if self._leader:
            return True
        found = {row[0] for row in self.connection.execute("SELECT server_id FROM servers WHERE server_id=ANY(%s)", (list(self.server_ids),)).fetchall()}
        if found != set(self.server_ids):
            raise RuntimeError("Outbox scope contains an unprovisioned server")
        try:
            # Acquire in stable order so overlapping scopes cannot deadlock.
            for sid in self.server_ids:
                key = server_lock_key(sid)
                if not self.connection.execute("SELECT pg_try_advisory_lock(%s)", (key,)).fetchone()[0]:
                    for held in self._owned_keys:
                        self.connection.execute("SELECT pg_advisory_unlock(%s)", (held,))
                    self._owned_keys.clear()
                    return False
                self._owned_keys.append(key)
        except BaseException:
            for held in self._owned_keys:
                self.connection.execute("SELECT pg_advisory_unlock(%s)", (held,))
            self._owned_keys.clear()
            raise
        self._leader = True
        return True

    def _check_destination(self, destination_id):
        if not self._leader:
            raise RuntimeError("Outbox worker does not own the dispatch lock")
        allowed = self.connection.execute(
            "SELECT 1 FROM webhook_destinations WHERE destination_id=%s AND server_id=ANY(%s)",
            (destination_id, list(self.server_ids)),
        ).fetchone()
        if not allowed:
            raise RuntimeError("Destination is outside this worker's server scope")

    def load(self, destination_id):
        self._check_destination(destination_id)
        row = self.connection.execute("SELECT state FROM delivery_runtime WHERE destination_id=%s", (destination_id,)).fetchone()
        return copy.deepcopy(row[0]) if row else {}

    def save(self, destination_id, state):
        self._check_destination(destination_id)
        self.connection.execute(
            "INSERT INTO delivery_runtime(destination_id,state) VALUES(%s,%s) "
            "ON CONFLICT(destination_id) DO UPDATE SET state=excluded.state,updated_at=now()",
            (destination_id, self._jsonb(state)),
        )

    def close(self):
        self.connection.close()
        self._leader = False
        self._owned_keys.clear()
