"""API contract and credential lifecycle against real migrated PostgreSQL 16.

Each test gets a disposable database. No DATABASE_URL from the developer's
environment is used, and no hosted Supabase endpoint is contacted.
"""
from __future__ import annotations

import hashlib
from concurrent.futures import ThreadPoolExecutor
import threading
import json
import subprocess
import time
import tempfile
import unittest
import uuid
from pathlib import Path
from unittest.mock import patch

import psycopg
from fastapi.testclient import TestClient

from server.control_plane.app import create_app
from server.control_plane.config import ControlPlaneConfig
from server.control_plane.models import ApiError
from server.control_plane.store import utc_now_iso
from server.control_plane.postgres_store import PostgresStore
from tests import test_f4_api as api_cases
from tests import test_f4_admin as admin_cases

ROOT = Path(__file__).resolve().parents[1]


class _PostgresFixture:
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.container = "black-f4-runtime-test-" + uuid.uuid4().hex[:10]
        result = subprocess.run([
            "docker", "run", "-d", "--rm", "--name", cls.container,
            "-e", "POSTGRES_PASSWORD=ephemeral-runtime-test-only", "-p", "127.0.0.1::5432", "postgres:16-alpine",
        ], text=True, capture_output=True, check=True)
        cls.addClassCleanup(lambda: subprocess.run(["docker", "rm", "-f", cls.container], capture_output=True))
        port = subprocess.check_output(["docker", "port", cls.container, "5432/tcp"], text=True).strip().rsplit(":", 1)[1]
        cls.admin_dsn = f"postgresql://postgres:ephemeral-runtime-test-only@127.0.0.1:{port}/postgres"
        # The image briefly starts a Unix-socket-only server during initdb.
        # pg_isready inside the container sees it before the published TCP
        # listener exists. Probe the same actual connection the API will use.
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            try:
                with psycopg.connect(cls.admin_dsn, connect_timeout=1) as connection:
                    connection.execute("SELECT 1")
                break
            except psycopg.OperationalError:
                time.sleep(0.1)
        else:
            raise RuntimeError("Disposable PostgreSQL TCP connection did not become ready")

    def setUp(self):
        self.database_name = "black_f4_test_" + uuid.uuid4().hex
        with psycopg.connect(self.admin_dsn, autocommit=True) as connection:
            connection.execute(psycopg.sql.SQL("CREATE DATABASE {}").format(psycopg.sql.Identifier(self.database_name)))
        self.dsn = self.admin_dsn.rsplit("/", 1)[0] + "/" + self.database_name
        self.addCleanup(self._drop_database)
        with psycopg.connect(self.dsn, autocommit=True) as connection:
            for name in ("0001_f4_core.sql", "0002_player_refresh_tokens.sql", "0004_coop_room_instances.sql"):
                connection.execute((ROOT / "supabase/migrations" / name).read_text())

    def _drop_database(self):
        with psycopg.connect(self.admin_dsn, autocommit=True) as connection:
            connection.execute(psycopg.sql.SQL("DROP DATABASE {} WITH (FORCE)").format(psycopg.sql.Identifier(self.database_name)))

    def new_store(self):
        store = PostgresStore(self.dsn)
        self.addCleanup(store.close)
        return store


class _InheritedContractMixin(_PostgresFixture):
    case_module = None

    def setUp(self):
        _PostgresFixture.setUp(self)
        replacement = patch.object(self.case_module, "SqliteStore", lambda *args, **kwargs: self.new_store())
        replacement.start()
        self.addCleanup(replacement.stop)
        # Execute the existing endpoint contract with PostgreSQL replacing only
        # the storage fixture. Agent/DNS/HTTP fixtures retain their stated scope.
        self.case_module.__dict__[self.original_class].setUp(self)
        self.addCleanup(self.client.close)


class TestPostgresAPI(_InheritedContractMixin, api_cases.TestF4Api01):
    case_module = api_cases
    original_class = "TestF4Api01"


class TestPostgresAdmin(_InheritedContractMixin, admin_cases.TestF4Admin01):
    case_module = admin_cases
    original_class = "TestF4Admin01"


class TestPostgresIdentity(_PostgresFixture, unittest.TestCase):
    def setUp(self):
        super().setUp()
        self.store = self.new_store()
        self.config = ControlPlaneConfig()
        self.client = TestClient(create_app(config=self.config, store=self.store))
        self.addCleanup(self.client.close)

    def test_refresh_rotates_and_survives_process_restart(self):
        first = self.client.post("/api/v1/auth/anonymous", json={"nickname": "Persistent"})
        self.assertEqual(first.status_code, 201)
        identity = first.json()
        raw = identity["refresh_token"]
        self.assertEqual(len(raw), 43)
        with psycopg.connect(self.dsn) as admin:
            stored = admin.execute("SELECT token_hash FROM black_internal.player_refresh_tokens").fetchone()[0]
            self.assertEqual(stored, hashlib.sha256(raw.encode()).hexdigest())
            self.assertNotEqual(stored, raw)
        replacement = self.new_store()
        restarted = TestClient(create_app(config=self.config, store=replacement))
        self.addCleanup(restarted.close)
        renewed = restarted.post("/api/v1/auth/refresh", json={"refresh_token": raw})
        self.assertEqual(renewed.status_code, 200)
        self.assertEqual(renewed.json()["profile"]["public_id"], identity["profile"]["public_id"])
        self.assertNotEqual(renewed.json()["refresh_token"], raw)
        self.assertEqual(restarted.post("/api/v1/auth/refresh", json={"refresh_token": raw}).status_code, 401)
        self.assertEqual(restarted.get("/api/v1/me", headers={"Authorization": "Bearer " + renewed.json()["access_token"]}).status_code, 401)
        self.assertEqual(restarted.post("/api/v1/auth/refresh", json={"refresh_token": renewed.json()["refresh_token"]}).status_code, 401)
        with psycopg.connect(self.dsn) as admin:
            self.assertEqual(admin.execute("SELECT count(*) FROM public.player_profiles").fetchone()[0], 1)

    def test_refresh_deleted_expired_unknown_and_privilege_fields_denied(self):
        first = self.client.post("/api/v1/auth/anonymous", json={"nickname": "Deleted"}).json()
        extra = self.client.post("/api/v1/auth/refresh", json={"refresh_token": first["refresh_token"], "role": "admin"})
        self.assertEqual(extra.status_code, 422)
        self.assertEqual(self.client.delete("/api/v1/me", headers={"Authorization": "Bearer " + first["access_token"]}).status_code, 200)
        self.assertEqual(self.client.post("/api/v1/auth/refresh", json={"refresh_token": first["refresh_token"]}).status_code, 401)
        self.assertEqual(self.client.post("/api/v1/auth/refresh", json={"refresh_token": "x" * 43}).status_code, 401)
        another = self.client.post("/api/v1/auth/anonymous", json={"nickname": "Expired"}).json()
        with psycopg.connect(self.dsn) as admin:
            admin.execute("UPDATE black_internal.player_refresh_tokens SET expires_at=now()-interval '1 second', created_at=now()-interval '2 seconds' WHERE token_hash=%s", (hashlib.sha256(another["refresh_token"].encode()).hexdigest(),))
        self.assertEqual(self.client.post("/api/v1/auth/refresh", json={"refresh_token": another["refresh_token"]}).status_code, 401)

    def test_concurrent_refresh_reuse_is_atomic_across_connections(self):
        identity = self.client.post("/api/v1/auth/anonymous", json={"nickname": "Concurrent"}).json()
        clients = [TestClient(create_app(config=self.config, store=self.new_store())) for _ in range(2)]
        for client in clients:
            self.addCleanup(client.close)
        barrier = threading.Barrier(2)
        def renew(client):
            barrier.wait(timeout=5)
            return client.post("/api/v1/auth/refresh", json={"refresh_token": identity["refresh_token"]})
        with ThreadPoolExecutor(max_workers=2) as pool:
            responses = list(pool.map(renew, clients))
        self.assertEqual(sorted(result.status_code for result in responses), [200, 401])
        accepted = next(result.json() for result in responses if result.status_code == 200)
        self.assertEqual(accepted["profile"]["public_id"], identity["profile"]["public_id"])
        self.assertEqual(self.client.get("/api/v1/me", headers={"Authorization": "Bearer " + accepted["access_token"]}).status_code, 401)

    def test_profile_policies_still_deny_player_b_and_refresh_table(self):
        first = self.client.post("/api/v1/auth/anonymous", json={"nickname": "PlayerA"}).json()
        self.client.post("/api/v1/auth/anonymous", json={"nickname": "PlayerB"})
        with psycopg.connect(self.dsn, autocommit=True) as connection:
            player_id = connection.execute("SELECT id FROM public.player_profiles WHERE public_id=%s", (first["profile"]["public_id"],)).fetchone()[0]
            connection.execute("SET ROLE authenticated")
            connection.execute("SELECT set_config('request.jwt.claim.sub',%s,false)", (str(player_id),))
            rows = connection.execute("SELECT public_id FROM public.player_profiles").fetchall()
            self.assertEqual(rows, [(first["profile"]["public_id"],)])
            with self.assertRaises(psycopg.errors.InsufficientPrivilege):
                connection.execute("SELECT token_hash FROM black_internal.player_refresh_tokens")

    def test_production_rejects_development_secrets_and_sqlite(self):
        with self.assertRaises(ValueError):
            create_app(config=ControlPlaneConfig(env_mode="production"))
        from dataclasses import replace
        secure = replace(self.config, env_mode="production", database_url=self.dsn,
                         jwt_secret="p" * 40, admin_jwt_secret="a" * 40, bridge_ticket_secret="t" * 40,
                         data_encryption_key=b"k" * 32, allowed_origins=("https://black.example",),
                         control_agent_url="http://control:8766", control_agent_secret="c" * 40,
                         server_id="tdm-test", server_instance_id=str(uuid.uuid4()))
        from server.control_plane.store import SqliteStore
        with self.assertRaises(ValueError):
            create_app(config=secure, store=SqliteStore(":memory:"))
        application = create_app(config=secure)
        self.addCleanup(application.state.store.close)
        self.assertIsInstance(application.state.store, PostgresStore)
        self.assertNotEqual(type(application.state.control_agent).__name__, "ControlAgentAdapter")

    def test_broken_database_connection_fails_closed_then_recovers(self):
        identity = self.client.post("/api/v1/auth/anonymous", json={"nickname": "Reconnect"}).json()
        pid = self.store.connection.info.backend_pid
        with psycopg.connect(self.dsn, autocommit=True) as admin:
            self.assertTrue(admin.execute("SELECT pg_terminate_backend(%s)", (pid,)).fetchone()[0])
        headers = {"Authorization": "Bearer " + identity["access_token"]}
        failed = self.client.get("/api/v1/me", headers=headers)
        self.assertEqual(failed.status_code, 503)
        self.assertEqual(failed.json()["error"]["code"], "STORAGE_UNAVAILABLE")
        self.assertNotIn(self.dsn, failed.text)
        recovered = self.client.get("/api/v1/me", headers=headers)
        self.assertEqual(recovered.status_code, 200)
        self.assertEqual(recovered.json()["public_id"], identity["profile"]["public_id"])
        self.assertNotEqual(self.store.connection.info.backend_pid, pid)


class TestPostgresRooms(_PostgresFixture, unittest.TestCase):
    def setUp(self):
        super().setUp()
        self.store = self.new_store()
        self.parent = str(uuid.uuid4())
        self.other_parent = str(uuid.uuid4())
        self.store.seed_server(server_id="coop-a", instance_id=self.parent, mode="coop", server_secret="fixture-coop-a-secret-at-least-32-bytes", status="online")
        self.store.seed_server(server_id="coop-b", instance_id=self.other_parent, mode="coop", server_secret="fixture-coop-b-secret-at-least-32-bytes", status="online")

    def register(self, room):
        return self.store.register_room_instance(server_id="coop-a", parent_relay_instance_id=self.parent, room_instance_id=room)

    def test_rooms_have_independent_slots_and_are_not_publicly_listed(self):
        rooms = [str(uuid.uuid4()), str(uuid.uuid4())]
        for index, room in enumerate(rooms):
            self.register(room)
            self.register(room)  # idempotent; no additional instance/identity.
            player = self.store.create_anonymous_player(nickname=f"Room{index}")
            jti = str(uuid.uuid4())
            self.store.consume_join_ticket(server_id="coop-a", server_instance_id=self.parent,
                                           player_id=player["id"], jti=jti, expires_at=utc_now_iso(60))
            self.store.bind_participation(server_id="coop-a", server_instance_id=room,
                                          connection_id=index + 10, slot=0, player_id=player["id"],
                                          public_id=player["public_id"], ticket_jti=jti)
        with psycopg.connect(self.dsn) as connection:
            self.assertEqual(connection.execute("SELECT count(*) FROM black_internal.participations WHERE left_at IS NULL").fetchone()[0], 2)
        public = self.store.list_public_servers()
        self.assertEqual({row["instance_id"] for row in public}, {self.parent, self.other_parent})
        self.store.close_room_instance(server_id="coop-a", parent_relay_instance_id=self.parent, room_instance_id=rooms[0])
        with psycopg.connect(self.dsn) as connection:
            self.assertEqual(connection.execute("SELECT count(*) FROM black_internal.participations WHERE left_at IS NULL").fetchone()[0], 1)
        self.assertEqual(self.store.get_server_instance(rooms[0])["status"], "offline")
        with self.assertRaises(ApiError):
            self.register(rooms[0])  # Never resurrect a closed room UUID.

    def test_room_scope_and_consumed_parent_ticket_are_required(self):
        room = str(uuid.uuid4())
        with self.assertRaises(ApiError):
            self.store.register_room_instance(server_id="coop-a", parent_relay_instance_id=self.other_parent, room_instance_id=room)
        self.register(room)
        with self.assertRaises(ApiError):
            self.store.close_room_instance(server_id="coop-b", parent_relay_instance_id=self.other_parent, room_instance_id=room)
        player = self.store.create_anonymous_player(nickname="Scoped")
        with self.assertRaises(ApiError):
            self.store.bind_participation(server_id="coop-a", server_instance_id=room, connection_id=20,
                                          slot=0, player_id=player["id"], public_id=player["public_id"])
        jti = str(uuid.uuid4())
        self.store.consume_join_ticket(server_id="coop-b", server_instance_id=self.other_parent,
                                       player_id=player["id"], jti=jti, expires_at=utc_now_iso(60))
        with self.assertRaises(ApiError):
            self.store.bind_participation(server_id="coop-a", server_instance_id=room, connection_id=20,
                                          slot=0, player_id=player["id"], public_id=player["public_id"], ticket_jti=jti)
        with psycopg.connect(self.dsn, autocommit=True) as connection:
            connection.execute("SET ROLE black_service")
            with self.assertRaises(psycopg.errors.CheckViolation):
                connection.execute("UPDATE black_internal.server_instances SET parent_instance_id=%s WHERE instance_id=%s", (self.other_parent, room))
        self.assertEqual(self.store.get_server_instance(room)["parent_instance_id"], self.parent)

    def test_public_availability_requires_fresh_authoritative_heartbeat(self):
        self.store.heartbeat_instance(server_id="coop-a", instance_id=self.parent, status="online",
                                      map_name="relay", current_players=0, max_players=8)
        self.assertTrue(next(row for row in self.store.list_public_servers() if row["instance_id"] == self.parent)["available"])
        with psycopg.connect(self.dsn) as connection:
            connection.execute("UPDATE black_internal.server_instances SET last_heartbeat_at=now()-interval '20 seconds' WHERE instance_id=%s", (self.parent,))
        self.assertFalse(next(row for row in self.store.list_public_servers() if row["instance_id"] == self.parent)["available"])
        room = str(uuid.uuid4())
        self.register(room)
        with self.assertRaises(ApiError):
            self.store.heartbeat_instance(server_id="coop-a", instance_id=room, status="online",
                                          map_name="relay", current_players=0, max_players=8)

    def test_worker_needs_no_player_or_admin_signing_keys(self):
        from dataclasses import replace
        config = replace(ControlPlaneConfig(), env_mode="production", database_url=self.dsn,
                         data_encryption_key=b"w" * 32)
        config.validate(worker=True)
        with self.assertRaises(ValueError):
            config.validate()

    def test_room_schema_rollback_refuses_live_rooms(self):
        room = str(uuid.uuid4())
        self.register(room)
        down = (ROOT / "supabase/rollbacks/0004_coop_room_instances.down.sql").read_text()
        with psycopg.connect(self.dsn, autocommit=True) as connection:
            with self.assertRaises(psycopg.errors.RaiseException):
                connection.execute(down)
            connection.execute("ROLLBACK")
            self.assertEqual(connection.execute("SELECT parent_instance_id FROM black_internal.server_instances WHERE instance_id=%s", (room,)).fetchone()[0], uuid.UUID(self.parent))
        self.store.close_room_instance(server_id="coop-a", parent_relay_instance_id=self.parent, room_instance_id=room)
        with psycopg.connect(self.dsn, autocommit=True) as connection:
            connection.execute(down)
            connection.execute((ROOT / "supabase/migrations/0004_coop_room_instances.sql").read_text())

    def test_production_cannot_derive_encryption_key_from_empty_or_short_input(self):
        with tempfile.TemporaryDirectory(prefix="black-config-test-") as directory:
            missing = Path(directory) / "no-dotenv"
            for key in ("", "short"):
                with patch.dict("os.environ", {"BLACK_ENV": "production", "BLACK_DATA_ENCRYPTION_KEY": key}, clear=True):
                    with self.assertRaises(ValueError):
                        ControlPlaneConfig.from_env(dotenv_path=missing)


if __name__ == "__main__":
    unittest.main()
