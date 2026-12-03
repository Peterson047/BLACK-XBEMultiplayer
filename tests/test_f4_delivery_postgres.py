"""Real PostgreSQL delivery-state restart/leadership tests in a disposable DB."""
from __future__ import annotations

import json
from pathlib import Path
import subprocess
import time
import unittest
import uuid

import psycopg
from psycopg.types.json import Jsonb

from server.control_plane.config import ControlPlaneConfig
from server.control_plane.outbox import OutboxWorker
from server.control_plane.outbox_pg import PostgresDispatchState
from server.control_plane.postgres_store import PostgresStore
from server.control_plane.webhooks import encrypt_webhook_secret

ROOT = Path(__file__).resolve().parents[1]
DEST_ID = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"
URL = "https://discord.com/api/webhooks/123456789012345678/abcdefghijklmnopqrstuvwx"
DEST = {"destination_id": DEST_ID, "server_id": "test-server", "kind": "discord", "url": URL, "allow_private_room_codes": False}
EVENT = {"event_id": "cccccccc-cccc-4ccc-8ccc-cccccccccccc", "event_type": "player.joined", "visibility": "public", "data": {"mode": "tdm", "nickname": "Operator", "public_id": "blk_0123456789abcdef01234567"}}


class PostgresDeliveryTest(unittest.TestCase):
    container = None

    @classmethod
    def setUpClass(cls):
        name = "black-f4-delivery-test-" + uuid.uuid4().hex[:10]
        result = subprocess.run(["docker", "run", "-d", "--rm", "--pull=never", "--name", name,
                                 "--memory", "128m", "-e", "POSTGRES_PASSWORD=ephemeral_delivery_test_pw",
                                 "-e", "POSTGRES_DB=delivery_test", "-p", "127.0.0.1::5432", "postgres:16-alpine"],
                                text=True, capture_output=True, check=True)
        cls.container = result.stdout.strip()
        try:
            port = subprocess.check_output(["docker", "port", cls.container, "5432/tcp"], text=True).strip().rsplit(":", 1)[1]
            cls.dsn = f"postgresql://postgres:ephemeral_delivery_test_pw@127.0.0.1:{port}/delivery_test"
            for _ in range(60):
                try:
                    with psycopg.connect(cls.dsn, connect_timeout=1):
                        break
                except psycopg.OperationalError:
                    time.sleep(0.2)
            else:
                raise RuntimeError("Disposable PostgreSQL did not start")
            with psycopg.connect(cls.dsn, autocommit=True) as conn:
                for filename in sorted((ROOT / "supabase/migrations").glob("*.sql")):
                    conn.execute(filename.read_text())
                conn.execute("INSERT INTO black_internal.servers(server_id,name,mode) VALUES('test-server','Test','tdm')")
                conn.execute("INSERT INTO black_internal.servers(server_id,name,mode) VALUES('test-other','Other','tdm'),('test-third','Third','coop')")
                conn.execute("INSERT INTO black_internal.admin_users(admin_id,handle,password_hash,totp_secret_encrypted) VALUES(%s,'test-admin','fixture','fixture')", ("bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb",))
                conn.execute("INSERT INTO black_internal.webhook_destinations(destination_id,server_id,name,kind,url,event_types,created_by_admin_id) VALUES(%s,'test-server','Test','discord',%s,ARRAY['player.joined'],%s)",
                             (DEST_ID, URL, "bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb"))
        except BaseException:
            cls.tearDownClass()
            raise

    @classmethod
    def tearDownClass(cls):
        if cls.container:
            subprocess.run(["docker", "rm", "-f", cls.container], capture_output=True)
            cls.container = None

    def setUp(self):
        with psycopg.connect(self.dsn, autocommit=True) as conn:
            conn.execute("DELETE FROM black_internal.delivery_runtime")

    def test_exclusive_leadership_is_released_on_connection_close(self):
        first = PostgresDispatchState(self.dsn, server_ids=["test-server"])
        second = PostgresDispatchState(self.dsn, server_ids=["test-server"])
        try:
            self.assertTrue(first.acquire())
            self.assertFalse(second.acquire())
            first.close()
            self.assertTrue(second.acquire())
        finally:
            first.close()
            second.close()

    def test_disjoint_workers_can_run_in_the_same_database(self):
        first = PostgresDispatchState(self.dsn, server_ids=["test-server"])
        second = PostgresDispatchState(self.dsn, server_ids=["test-other", "test-third"])
        try:
            self.assertTrue(first.acquire())
            self.assertTrue(second.acquire())
            self.assertTrue(first.acquire())  # Does not stack another lock.
            with self.assertRaisesRegex(RuntimeError, "outside"):
                second.load(DEST_ID)
            with self.assertRaisesRegex(RuntimeError, "outside"):
                second.save(DEST_ID, {})
        finally:
            first.close()
            second.close()

    def test_overlap_releases_partially_acquired_scope(self):
        first = PostgresDispatchState(self.dsn, server_ids=["test-server"])
        overlap = PostgresDispatchState(self.dsn, server_ids=["test-other", "test-server"])
        other = PostgresDispatchState(self.dsn, server_ids=["test-other"])
        try:
            self.assertTrue(first.acquire())
            self.assertFalse(overlap.acquire())
            self.assertTrue(other.acquire())
        finally:
            first.close()
            overlap.close()
            other.close()

    def test_database_releases_scope_after_abrupt_backend_termination(self):
        first = PostgresDispatchState(self.dsn, server_ids=["test-server"])
        second = PostgresDispatchState(self.dsn, server_ids=["test-server"])
        try:
            self.assertTrue(first.acquire())
            pid = first.connection.execute("SELECT pg_backend_pid()").fetchone()[0]
            with psycopg.connect(self.dsn, autocommit=True) as admin:
                self.assertTrue(admin.execute("SELECT pg_terminate_backend(%s)", (pid,)).fetchone()[0])
            for _ in range(20):
                if second.acquire():
                    break
                time.sleep(0.02)
            else:
                self.fail("Dead worker's advisory locks were not released")
        finally:
            first.close()
            second.close()

    def test_missing_or_unprovisioned_scope_is_rejected(self):
        with self.assertRaises(ValueError):
            PostgresDispatchState(self.dsn, server_ids=[])
        unknown = PostgresDispatchState(self.dsn, server_ids=["unknown-server"])
        try:
            with self.assertRaisesRegex(RuntimeError, "unprovisioned"):
                unknown.acquire()
        finally:
            unknown.close()

    def test_batch_retry_and_budget_survive_actual_database_reconnect(self):
        calls = []
        def sender(*args):
            calls.append(args)
            return (503 if len(calls) == 1 else 204), {}
        def worker(state):
            return OutboxWorker(ControlPlaneConfig(), None, http_sender=sender,
                                dns_resolver=lambda *_: ["93.184.216.34"], dispatch_state=state)
        def deliver(state, now):
            return worker(state)._deliver_to_destination(envelope=EVENT, destination=DEST, now_ts=now)
        state = PostgresDispatchState(self.dsn, server_ids=["test-server"])
        self.assertTrue(state.acquire())
        self.assertEqual(deliver(state, 100)[3], "DEFERRED_BATCH")
        state.close()
        state = PostgresDispatchState(self.dsn, server_ids=["test-server"])
        try:
            self.assertTrue(state.acquire())
            self.assertFalse(deliver(state, 161)[0])
        finally:
            state.close()
        state = PostgresDispatchState(self.dsn, server_ids=["test-server"])
        try:
            self.assertTrue(state.acquire())
            self.assertTrue(deliver(state, 166)[0])
            self.assertEqual(len(calls), 2)
            self.assertEqual(state.load(DEST_ID)["sent"], [161, 166])
        finally:
            state.close()
        state = PostgresDispatchState(self.dsn, server_ids=["test-server"])
        try:
            self.assertTrue(state.acquire())
            self.assertTrue(deliver(state, 170)[0])
            self.assertEqual(len(calls), 2)
        finally:
            state.close()

    def test_player_roles_cannot_read_dispatch_metadata(self):
        with psycopg.connect(self.dsn, autocommit=True) as conn:
            for role in ("anon", "authenticated"):
                conn.execute(f"SET ROLE {role}")
                with self.assertRaises(psycopg.errors.InsufficientPrivilege):
                    conn.execute("SELECT * FROM black_internal.delivery_runtime")
                conn.execute("RESET ROLE")

    def test_scoped_dispatch_does_not_consume_another_release_events(self):
        config = ControlPlaneConfig()
        store = PostgresStore(self.dsn)
        state = None
        calls = []
        try:
            own = store.seed_server(server_id="isolation-own", server_secret="own-service-secret-at-least-32-bytes")
            other = store.seed_server(server_id="isolation-other", server_secret="other-service-secret-at-least-32-bytes")
            event_ids = {}
            for sid, provisioned in (("isolation-own", own), ("isolation-other", other)):
                dest_id = str(uuid.uuid4())
                store.create_webhook_destination(destination_id=dest_id, server_id=sid, name="Scoped test",
                    kind="generic", url="https://hooks.example.com/delivery", allow_private_room_codes=False,
                    secret_ciphertext=encrypt_webhook_secret(config.data_encryption_key, dest_id, sid, "generic-test-signing-secret-at-least-32-bytes"),
                    event_types=["config.applied"], created_by_admin_id="bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb", request_id=str(uuid.uuid4()))
                event_ids[sid] = str(uuid.uuid4())
                store.ingest_service_event(sid, {"event_id":event_ids[sid], "event_type":"config.applied",
                    "server_instance_id":provisioned["instance_id"], "occurred_at":"2026-01-01T00:00:00Z",
                    "visibility":"public", "data":{"revision":1}})
            state = PostgresDispatchState(self.dsn, server_ids=["isolation-own"])
            self.assertTrue(state.acquire())
            worker = OutboxWorker(config, store, http_sender=lambda *args: (calls.append(args) or (204, {})),
                                  dns_resolver=lambda *_:["93.184.216.34"], dispatch_state=state)
            result = worker.process_pending_batch(server_id="isolation-own")
            self.assertEqual(result["delivered"], 1)
            self.assertEqual(len(calls), 1)
            self.assertEqual(json.loads(calls[0][1])["server_id"], "isolation-own")
            untouched = store.list_outbox_events(server_id="isolation-other")
            self.assertEqual([(row["status"], row["attempts"]) for row in untouched], [("pending", 0)])
        finally:
            if state:
                state.close()
            store.close()


if __name__ == "__main__":
    unittest.main()
