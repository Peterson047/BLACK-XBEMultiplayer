"""PostgreSQL implementation of the shared control-plane storage operations.

The business operations in ``store.SqliteStore`` are reused, but every statement
executes against the migrated public/black_internal PostgreSQL tables. No tables
are created at startup, and no SQLite fallback exists here. A small DB-API
adapter translates the parameter marker and the few dialect-specific statements
used by those operations; PostgreSQL constraints, roles and RLS remain active.
"""
from __future__ import annotations

import json
import re
import threading
import uuid
from datetime import datetime, timezone

from .models import ApiError
from .store import SqliteStore


def _value(value):
    if isinstance(value, uuid.UUID):
        return str(value)
    if isinstance(value, datetime):
        return value.astimezone(timezone.utc).isoformat().replace("+00:00", "Z")
    if isinstance(value, (dict, list)):
        return json.dumps(value, ensure_ascii=False)
    return value


def _parts(text):
    """Split an internal SQL column/value list outside quotes/parentheses."""
    result, start, depth, quoted = [], 0, 0, False
    for i, ch in enumerate(text):
        if ch == "'":
            quoted = not quoted
        elif not quoted:
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
            elif ch == "," and depth == 0:
                result.append(text[start:i].strip())
                start = i + 1
    result.append(text[start:].strip())
    return result


class _Cursor:
    def __init__(self, cursor, lastrowid=None):
        self.cursor = cursor
        self.lastrowid = lastrowid

    @property
    def rowcount(self):
        return self.cursor.rowcount

    def fetchone(self):
        row = self.cursor.fetchone()
        return {key: _value(value) for key, value in row.items()} if row is not None else None

    def fetchall(self):
        return [{key: _value(value) for key, value in row.items()} for row in self.cursor.fetchall()]


class _Connection:
    """Adapter for the fixed internal queries, never for client-supplied SQL."""
    def __init__(self, connection, columns):
        self.connection = connection
        self.columns = columns

    def execute(self, query, params=()):
        params = list(params)
        query = query.strip()
        ignore = query.startswith("INSERT OR IGNORE INTO ")
        replace = query.startswith("INSERT OR REPLACE INTO token_revocations ")
        query = query.replace("INSERT OR IGNORE INTO ", "INSERT INTO ", 1)
        if replace:
            query = query.replace("INSERT OR REPLACE INTO ", "INSERT INTO ", 1)

        # Identify typed insertion values, including literal boolean values.
        insertion = re.match(r"INSERT INTO (\w+)\s*\((.*?)\)\s*VALUES\s*\((.*?)\)", query, re.S)
        if insertion:
            table = insertion[1]
            columns, expressions = _parts(insertion[2]), _parts(insertion[3])
            parameter = query[:insertion.start(3)].count("?")
            for i, (column, expression) in enumerate(zip(columns, expressions)):
                typ = self.columns.get((table, column))
                if expression == "?":
                    if typ == "bool" and params[parameter] is not None:
                        params[parameter] = bool(params[parameter])
                    elif typ == "_text" and isinstance(params[parameter], str):
                        params[parameter] = json.loads(params[parameter])
                elif typ == "bool" and expression in ("0", "1"):
                    expressions[i] = "true" if expression == "1" else "false"
                parameter += expression.count("?")
            query = query[:insertion.start(3)] + ", ".join(expressions) + query[insertion.end(3):]

        # Typed UPDATE assignments. Parameters elsewhere (including WHERE) retain
        # their native types. Only booleans in the migrated schema are coerced.
        update = re.match(r"UPDATE (\w+)\s+SET\s+(.*?)\s+WHERE\s", query, re.S | re.I)
        if update:
            parameter = query[:update.start(2)].count("?")
            for assignment in _parts(update[2]):
                match = re.match(r"(\w+)\s*=\s*(.*)", assignment, re.S)
                if match and match[2].strip() == "?" and self.columns.get((update[1], match[1])) == "bool":
                    params[parameter] = bool(params[parameter])
                parameter += assignment.count("?")

        query = re.sub(r"\b(enabled|active|mfa_enabled|restart_required|allow_private_room_codes)\s*=\s*([01])\b",
                       lambda m: f"{m[1]} = {'true' if m[2] == '1' else 'false'}", query)
        query = query.replace("CASE WHEN ? THEN", "CASE WHEN ? <> 0 THEN")
        query = query.replace("MIN(max_players, ?)", "LEAST(max_players, ?)")
        if ignore:
            query += " ON CONFLICT DO NOTHING"
        if replace:
            query += " ON CONFLICT(jti) DO UPDATE SET subject_type=excluded.subject_type, subject_id=excluded.subject_id, revoked_at=excluded.revoked_at, expires_at=excluded.expires_at, reason=excluded.reason"
        audit = query.startswith("INSERT INTO admin_audit_log ")
        if audit:
            query += " RETURNING audit_id"
        # None of the shared operation strings contains question marks inside
        # string literals or PostgreSQL JSON operators; all are bind markers.
        cursor = self.connection.execute(query.replace("?", "%s"), params)
        lastrowid = cursor.fetchone()["audit_id"] if audit else None
        return _Cursor(cursor, lastrowid)

    def commit(self):
        # The outer operation lock commits the complete operation, including
        # nested audit calls, rather than splitting its transaction here.
        pass


class _OperationLock:
    def __init__(self, store):
        self.store = store
        self.lock = threading.RLock()
        self.depth = 0

    def __enter__(self):
        self.lock.acquire()
        entered = False
        try:
            if self.depth == 0:
                self.store._ensure_connection()
                self.transaction = self.store.connection.transaction()
                self.transaction.__enter__()
                entered = True
                # Serialize the small control-plane write operations across processes.
                # This closes check-then-write races in ticket consumption,
                # optimistic revisions, refresh rotation and participant turnover.
                self.store.connection.execute("SELECT pg_advisory_xact_lock(1684104551, 600)")
            self.depth += 1
            return self
        except Exception:
            try:
                if entered:
                    self.transaction.__exit__(*__import__('sys').exc_info())
            finally:
                self.lock.release()
            raise

    def __exit__(self, typ, value, traceback):
        self.depth -= 1
        try:
            if self.depth == 0:
                # Validation failures can include an append-only audit entry.
                # They never represent SQL errors; preserve that audit entry.
                if isinstance(value, ApiError):
                    self.transaction.__exit__(None, None, None)
                else:
                    self.transaction.__exit__(typ, value, traceback)
        finally:
            self.lock.release()
        return False


class _ReadLock:
    """In-process serialization for pure read-only queries without global advisory locks."""
    def __init__(self, op_lock: _OperationLock):
        self._op_lock = op_lock

    def __enter__(self):
        self._op_lock.lock.acquire()
        try:
            if self._op_lock.depth == 0:
                self._op_lock.store._ensure_connection()
            return self
        except Exception:
            self._op_lock.lock.release()
            raise

    def __exit__(self, typ, value, traceback):
        self._op_lock.lock.release()
        return False


class PostgresStore(SqliteStore):
    """Persistent store using the existing migration schema and service role."""
    def __init__(self, database_url: str, outbox_pending_cap: int = 10000):
        self._database_url = database_url
        self._closed = False
        self.db_path = None
        self.outbox_pending_cap = outbox_pending_cap
        self.available = True
        self.connection, types = self._open_connection()
        self._conn = _Connection(self.connection, types)
        self._lock = _OperationLock(self)
        self._read_lock = _ReadLock(self._lock)

    def _open_connection(self):
        import psycopg
        from psycopg.rows import dict_row

        connection = psycopg.connect(self._database_url, autocommit=True,
                                           row_factory=dict_row, connect_timeout=5,
                                           prepare_threshold=None)
        try:
            connection.execute(
                "SET ROLE black_service; "
                "SET search_path TO black_internal, public; "
                "SET lock_timeout = '5s'; "
                "SET statement_timeout = '10s'"
            )
            columns = connection.execute(
                "SELECT table_name, column_name, udt_name FROM information_schema.columns "
                "WHERE table_schema IN ('black_internal','public')"
            ).fetchall()
            types = {(row['table_name'], row['column_name']): row['udt_name'] for row in columns}
            required = {('player_profiles', 'public_id'), ('event_outbox', 'event_id'),
                        ('player_refresh_tokens', 'token_hash'), ('server_instances', 'parent_instance_id')}
            if not required.issubset(types):
                raise RuntimeError("Control-plane migrations 0001, 0002 and 0004 are required")
            return connection, types
        except Exception:
            connection.close()
            raise

    def _ensure_connection(self):
        if self._closed:
            from psycopg import OperationalError
            raise OperationalError("Control-plane store is closed")
        if self.connection.closed or self.connection.broken:
            # Never replay the operation that lost its connection: its commit
            # outcome can be uncertain. Reconnect only for the next request,
            # preserving the endpoint's explicit idempotency contract.
            connection, types = self._open_connection()
            self.connection = connection
            self._conn = _Connection(connection, types)

    def close(self):
        self._closed = True
        self.connection.close()
