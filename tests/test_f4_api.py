"""Tests for Phase F4 API-01 (`/api/v1` public, player, and service endpoints)."""
from __future__ import annotations

import unittest
import uuid

from fastapi.testclient import TestClient

from server.control_plane.app import create_app
from server.control_plane.config import ControlPlaneConfig
from server.control_plane.rate_limit import TokenBucketLimiter
from server.control_plane.store import SqliteStore
from server.control_plane.tickets import verify_join_ticket


class TestF4Api01(unittest.TestCase):
    def setUp(self) -> None:
        self.config = ControlPlaneConfig(
            jwt_secret="unit-test-player-jwt-secret-at-least-32-bytes-long",
            admin_jwt_secret="unit-test-admin-jwt-secret-at-least-32-bytes-long!",
            bridge_ticket_secret="unit-test-bridge-ticket-secret-at-least-32-bytes!!",
        )
        self.store = SqliteStore(":memory:")
        self.limiter = TokenBucketLimiter()
        self.server_secret = "srv-secret-tdm-br-1-at-least-32-bytes-long"
        self.instance_id = "11111111-1111-4111-8111-111111111111"
        self.coop_instance_id = "22222222-2222-4222-8222-222222222222"
        self.store.seed_server(
            server_id="tdm-br-1",
            name="BLACK TDM 0.6",
            mode="tdm",
            server_secret=self.server_secret,
            instance_id=self.instance_id,
            map_name="Veblensk City Street",
            max_players=7,
            current_players=2,
            status="online",
        )
        self.store.seed_server(
            server_id="coop-br-1",
            name="BLACK Co-op Relay 0.6",
            mode="coop",
            server_secret=self.server_secret + "-coop",
            instance_id=self.coop_instance_id,
            map_name="Veblensk City Street",
            max_players=4,
            current_players=0,
            status="online",
        )
        self.app = create_app(config=self.config, store=self.store, limiter=self.limiter)
        self.client = TestClient(self.app)

    def test_health_and_public_status_no_sensitive_fields(self) -> None:
        r = self.client.get("/api/v1/health", headers={"X-Request-Id": "550e8400-e29b-41d4-a716-446655440000"})
        self.assertEqual(r.status_code, 200)
        self.assertEqual(r.headers["X-Request-Id"], "550e8400-e29b-41d4-a716-446655440000")
        self.assertEqual(r.json()["status"], "ok")

        st = self.client.get("/api/v1/servers/status")
        self.assertEqual(st.status_code, 200)
        servers = st.json()["servers"]
        self.assertEqual(len(servers), 2)
        for srv in servers:
            self.assertNotIn("ip", srv)
            self.assertNotIn("secret", srv)
            self.assertNotIn("room_code", srv)

    def test_anonymous_player_lifecycle_and_strict_schema_rejection(self) -> None:
        # Unknown fields on anonymous auth must return 422
        bad = self.client.post("/api/v1/auth/anonymous", json={"nickname": "Jack", "role": "admin"})
        self.assertEqual(bad.status_code, 422)
        self.assertEqual(bad.json()["error"]["code"], "VALIDATION_ERROR")

        # Control/Bidi characters in nickname must return 422
        bidi = self.client.post("/api/v1/auth/anonymous", json={"nickname": "Jack\u202eEvil"})
        self.assertEqual(bidi.status_code, 422)

        # Valid anonymous bootstrap
        auth_res = self.client.post("/api/v1/auth/anonymous", json={"nickname": "Keller"})
        self.assertEqual(auth_res.status_code, 201)
        self.assertEqual(auth_res.headers.get("Cache-Control"), "no-store")
        data = auth_res.json()
        token = data["access_token"]
        pub_id = data["profile"]["public_id"]
        self.assertTrue(pub_id.startswith("blk_"))
        headers = {"Authorization": f"Bearer {token}"}

        # GET /me
        me = self.client.get("/api/v1/me", headers=headers)
        self.assertEqual(me.status_code, 200)
        self.assertEqual(me.json()["nickname"], "Keller")
        self.assertEqual(me.json()["public_id"], pub_id)

        # PATCH /me/profile rejects extra competitive/privilege fields
        for forbidden_body in [
            {"nickname": "Keller2", "public_id": "blk_000000000000000000000000"},
            {"nickname": "Keller2", "role": "service_role"},
            {"nickname": "Keller2", "kills": 999},
            {"nickname": "Keller2", "score": 5000},
            {"nickname": "Keller2", "is_admin": True},
        ]:
            resp = self.client.patch("/api/v1/me/profile", json=forbidden_body, headers=headers)
            self.assertEqual(resp.status_code, 422)

        # Valid PATCH /me/profile
        upd = self.client.patch("/api/v1/me/profile", json={"nickname": "BlackActual"}, headers=headers)
        self.assertEqual(upd.status_code, 200)
        self.assertEqual(upd.json()["nickname"], "BlackActual")
        self.assertEqual(upd.json()["public_id"], pub_id)

        # PUT /me/preferences rejects competitive rule overrides
        bad_pref = self.client.put(
            "/api/v1/me/preferences",
            json={"mode": "tdm", "schema_version": 1, "settings": {"frag_limit": 100}},
            headers=headers,
        )
        self.assertEqual(bad_pref.status_code, 422)

        # Valid PUT & GET /me/preferences per mode (TDM vs Co-op isolation)
        put_tdm = self.client.put(
            "/api/v1/me/preferences",
            json={"mode": "tdm", "schema_version": 1, "settings": {"hud_scale": 1.1, "crosshair": "tactical"}},
            headers=headers,
        )
        self.assertEqual(put_tdm.status_code, 200)

        put_coop = self.client.put(
            "/api/v1/me/preferences",
            json={"mode": "coop", "schema_version": 1, "settings": {"hud_scale": 0.9, "subtitles": True}},
            headers=headers,
        )
        self.assertEqual(put_coop.status_code, 200)

        get_tdm = self.client.get("/api/v1/me/preferences?mode=tdm", headers=headers)
        self.assertEqual(get_tdm.status_code, 200)
        self.assertEqual(get_tdm.json()["settings"]["crosshair"], "tactical")

        get_coop = self.client.get("/api/v1/me/preferences?mode=coop", headers=headers)
        self.assertEqual(get_coop.status_code, 200)
        self.assertEqual(get_coop.json()["settings"]["subtitles"], True)

        # DELETE /me revokes all tokens and deletes preferences
        del_res = self.client.delete("/api/v1/me", headers=headers)
        self.assertEqual(del_res.status_code, 200)
        self.assertTrue(del_res.json()["deleted"])

        after_del = self.client.get("/api/v1/me", headers=headers)
        self.assertEqual(after_del.status_code, 401)

    def test_join_ticket_issuance_and_service_consumption_anti_replay(self) -> None:
        auth_res = self.client.post("/api/v1/auth/anonymous", json={"nickname": "MacCarver"}).json()
        token = auth_res["access_token"]
        headers = {"Authorization": f"Bearer {token}"}

        # Invalid mode/action combination -> 422
        bad_combo = self.client.post(
            "/api/v1/sessions/join-ticket",
            json={
                "server_id": "tdm-br-1",
                "server_instance_id": self.instance_id,
                "mode": "tdm",
                "room_action": "coop_host",
                "room_code": None,
            },
            headers=headers,
        )
        self.assertEqual(bad_combo.status_code, 422)

        # Valid TDM join ticket
        tk_res = self.client.post(
            "/api/v1/sessions/join-ticket",
            json={
                "server_id": "tdm-br-1",
                "server_instance_id": self.instance_id,
                "mode": "tdm",
                "room_action": "tdm_join",
                "room_code": None,
            },
            headers=headers,
        )
        self.assertEqual(tk_res.status_code, 201)
        tk_body = tk_res.json()
        claims = verify_join_ticket(
            tk_body["ticket"],
            self.config.bridge_ticket_secret,
            expected_server_id="tdm-br-1",
            expected_instance_id=self.instance_id,
            expected_mode="tdm",
        )
        self.assertEqual(claims["nickname"], "MacCarver")

        # Consume ticket via service endpoint
        srv_headers = {
            "X-Server-Id": "tdm-br-1",
            "Authorization": f"Bearer {self.server_secret}",
        }
        consume_payload = {
            "jti": claims["jti"],
            "server_instance_id": self.instance_id,
            "player_id": claims["sub"],
            "expires_at": "2026-11-23T23:59:59Z",
        }
        c1 = self.client.post("/api/v1/service/tickets/consume", json=consume_payload, headers=srv_headers)
        self.assertEqual(c1.status_code, 200)
        self.assertTrue(c1.json()["consumed"])

        # Replay of the same JTI must fail with 409 TICKET_REPLAYED
        c2 = self.client.post("/api/v1/service/tickets/consume", json=consume_payload, headers=srv_headers)
        self.assertEqual(c2.status_code, 409)
        self.assertEqual(c2.json()["error"]["code"], "TICKET_REPLAYED")

    def test_service_events_idempotency_and_credential_rotation(self) -> None:
        srv_headers = {
            "X-Server-Id": "tdm-br-1",
            "Authorization": f"Bearer {self.server_secret}",
        }
        ev_id = str(uuid.uuid4())
        event_payload = {
            "event_id": ev_id,
            "event_type": "match.finished",
            "schema_version": 1,
            "occurred_at": "2026-11-23T20:00:00Z",
            "server_id": "tdm-br-1",
            "server_instance_id": self.instance_id,
            "sequence": 1,
            "revision": None,
            "visibility": "public",
            "data": {
                "match_seq": 10,
                "mode": "tdm",
                "map": "Veblensk City Street",
                "reason": 1,
                "winner": 1,
                "score_a": 25,
                "score_b": 19,
                "participants": [
                    {
                        "public_id": "blk_0123456789abcdef01234567",
                        "nickname": "Keller",
                        "team": 0,
                        "frags": 15,
                        "deaths": 5,
                    }
                ],
            },
        }
        r1 = self.client.post("/api/v1/service/events", json=event_payload, headers=srv_headers)
        self.assertEqual(r1.status_code, 201)
        self.assertFalse(r1.json()["duplicate"])

        # Duplicate submission with same event_id is idempotent (200 duplicate=True)
        r2 = self.client.post("/api/v1/service/events", json=event_payload, headers=srv_headers)
        self.assertEqual(r2.status_code, 200)
        self.assertTrue(r2.json()["duplicate"])

        # Rotate server credential: old secret must fail with 401
        new_secret = "rotated-secret-tdm-br-1-at-least-32-bytes"
        self.store.rotate_server_credential("tdm-br-1", new_secret)
        old_try = self.client.post("/api/v1/service/events", json=event_payload, headers=srv_headers)
        self.assertEqual(old_try.status_code, 401)

        new_headers = {"X-Server-Id": "tdm-br-1", "Authorization": f"Bearer {new_secret}"}
        new_try = self.client.post("/api/v1/service/events", json=event_payload, headers=new_headers)
        self.assertEqual(new_try.status_code, 200)

    def test_rate_limiting_and_storage_outage_fail_closed(self) -> None:
        # Anonymous bootstrap limit is 5 req/min per IP
        for i in range(5):
            r = self.client.post(
                "/api/v1/auth/anonymous",
                json={"nickname": f"Op{i}"},
                headers={"X-Forwarded-For": "203.0.113.55"},
            )
            self.assertEqual(r.status_code, 201)

        limited = self.client.post(
            "/api/v1/auth/anonymous",
            json={"nickname": "OpFlood"},
            headers={"X-Forwarded-For": "203.0.113.55"},
        )
        self.assertEqual(limited.status_code, 429)
        self.assertIn("Retry-After", limited.headers)
        self.assertEqual(limited.json()["error"]["code"], "RATE_LIMITED")

        # Another IP is unaffected
        other_ip = self.client.post(
            "/api/v1/auth/anonymous",
            json={"nickname": "OpClean"},
            headers={"X-Forwarded-For": "198.51.100.77"},
        )
        self.assertEqual(other_ip.status_code, 201)
        token = other_ip.json()["access_token"]

        # Simulate DB outage -> must fail closed with 503 + Retry-After
        self.store.available = False
        try:
            me_outage = self.client.get("/api/v1/me", headers={"Authorization": f"Bearer {token}"})
            self.assertEqual(me_outage.status_code, 503)
            self.assertEqual(me_outage.json()["error"]["code"], "STORAGE_UNAVAILABLE")
            self.assertIn("Retry-After", me_outage.headers)
        finally:
            self.store.available = True


if __name__ == "__main__":
    unittest.main()
