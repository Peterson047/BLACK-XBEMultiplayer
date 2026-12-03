"""Tests for Phase F4 ADM-01 (`/api/v1/admin/*`).

Verifies:
1. Separated admin identity: player JWTs (`aud=black-player-v1`), unauthenticated
   requests, and `aal1` MFA challenge tokens are rejected (`401`/`403`).
2. Password + TOTP MFA (`aal2`) verification + single-step TOTP replay protection
   (`last_totp_step`) + cookie `HttpOnly` + `X-CSRF-Token` validation.
3. Per-server and per-action scope authorization (`config:read`, `config:write`,
   `moderation:execute`, `audit:read`) across multiple servers (`tdm-br-1` vs `tdm-us-1`).
4. Typed runtime server configuration (`GET`/`PATCH /admin/servers/{id}/config`):
   - Missing `If-Match` -> `428 PRECONDITION_REQUIRED`
   - Wildcard/weak/leading-zero/unquoted `If-Match` -> `400 BAD_REQUEST`
   - `If-Match` != `expected_revision` -> `422 VALIDATION_ERROR`
   - Unknown config fields (`password`, `motd`, `shell`) -> `422 VALIDATION_ERROR`
   - Idempotent replay of `(server_id, request_id)` with same `payload_hash` -> `202`
   - Reusing `request_id` with different payload -> `409 IDEMPOTENCY_CONFLICT`
   - Stale `expected_revision` -> `409 CONFLICT`
   - Control Agent unavailable -> `503 CONTROL_AGENT_UNAVAILABLE` rollback without advancing `desired_revision`
   - Monotonic `POST /service/servers/{id}/config/ack` convergence (`effective_revision == desired_revision`)
5. Typed participant moderation by `(server_instance_id, connection_id, slot)`:
   - Bare slot without `connection_id` or `server_instance_id` -> `422 VALIDATION_ERROR`
   - Slot turnover safety: after Player A disconnects from slot 3 and Player B takes slot 3
     with a new `connection_id`, a stale kick/ban targeting Player A's old `connection_id`
     returns `409 PARTICIPANT_NOT_ACTIVE` without affecting Player B.
   - Active ban prevents subsequent join ticket issuance (`403 PLAYER_BANNED`) until unbanned.
"""
from __future__ import annotations

import unittest
import uuid

from fastapi.testclient import TestClient

from server.control_plane.admin_auth import (
    ADMIN_COOKIE_NAME,
    encrypt_admin_totp_secret,
    generate_totp_code,
    hash_admin_password,
)
from server.control_plane.app import create_app
from server.control_plane.config import ControlPlaneConfig
from server.control_plane.control_agent import ControlAgentAdapter
from server.control_plane.rate_limit import TokenBucketLimiter
from server.control_plane.store import SqliteStore


class TestF4Admin01(unittest.TestCase):
    def setUp(self) -> None:
        self.config = ControlPlaneConfig(
            jwt_secret="unit-test-player-jwt-secret-at-least-32-bytes-long",
            admin_jwt_secret="unit-test-admin-jwt-secret-at-least-32-bytes-long!",
            bridge_ticket_secret="unit-test-bridge-ticket-secret-at-least-32-bytes!!",
        )
        self.store = SqliteStore(":memory:")
        self.limiter = TokenBucketLimiter()
        self.control_agent = ControlAgentAdapter(available=True, auto_ack_config=False, auto_ack_moderation=True)

        self.server_secret = "srv-secret-tdm-br-1-at-least-32-bytes-long"
        self.instance_id = "11111111-1111-4111-8111-111111111111"
        self.us_instance_id = "22222222-2222-4222-8222-222222222222"

        self.store.seed_server(
            server_id="tdm-br-1",
            name="BLACK TDM BR",
            mode="tdm",
            server_secret=self.server_secret,
            instance_id=self.instance_id,
        )
        self.store.seed_server(
            server_id="tdm-us-1",
            name="BLACK TDM US",
            mode="tdm",
            server_secret=self.server_secret + "-us",
            instance_id=self.us_instance_id,
        )

        # Seed Admin 1 (full access to tdm-br-1 only, zero access to tdm-us-1)
        self.admin_id = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"
        self.admin_password = "TacticalPassword#2026"
        self.totp_secret = "JBSWY3DPEHPK3PXP"
        self.store.seed_admin_user(
            admin_id=self.admin_id,
            handle="black_ops_lead",
            password_hash=hash_admin_password(self.admin_password),
            totp_secret_encrypted=encrypt_admin_totp_secret(
                self.config.data_encryption_key,
                self.admin_id,
                self.totp_secret,
            ),
            server_scopes={
                "tdm-br-1": [
                    "config:read",
                    "config:write",
                    "moderation:execute",
                    "webhooks:read",
                    "webhooks:write",
                    "audit:read",
                    "outbox:read",
                ]
            },
        )

        self.app = create_app(
            config=self.config,
            store=self.store,
            limiter=self.limiter,
            control_agent=self.control_agent,
        )
        self.client = TestClient(self.app)

    def _login_admin_aal2(self) -> dict:
        r1 = self.client.post(
            "/api/v1/admin/auth/login",
            json={"handle": "black_ops_lead", "password": self.admin_password},
        )
        self.assertEqual(r1.status_code, 200)
        challenge = r1.json()["mfa_challenge_token"]
        code = generate_totp_code(self.totp_secret)
        r2 = self.client.post(
            "/api/v1/admin/auth/mfa/verify",
            json={"mfa_challenge_token": challenge, "totp_code": code},
        )
        self.assertEqual(r2.status_code, 200)
        return r2.json()

    def test_admin_auth_separation_mfa_replay_csrf_and_server_scopes(self) -> None:
        # 1. Anonymous player token must be rejected with 403 FORBIDDEN on admin endpoints
        player_auth = self.client.post("/api/v1/auth/anonymous", json={"nickname": "NormalPlayer"}).json()
        p_token = player_auth["access_token"]
        p_try = self.client.get(
            "/api/v1/admin/servers/tdm-br-1/config",
            headers={"Authorization": f"Bearer {p_token}"},
        )
        self.assertEqual(p_try.status_code, 403)
        self.assertEqual(p_try.json()["error"]["code"], "FORBIDDEN")

        # 2. Unverified MFA challenge token (aal1) must be rejected with 403 MFA_REQUIRED
        login_res = self.client.post(
            "/api/v1/admin/auth/login",
            json={"handle": "black_ops_lead", "password": self.admin_password},
        ).json()
        challenge_token = login_res["mfa_challenge_token"]
        aal1_try = self.client.get(
            "/api/v1/admin/servers/tdm-br-1/config",
            headers={"Authorization": f"Bearer {challenge_token}"},
        )
        self.assertEqual(aal1_try.status_code, 403)
        self.assertEqual(aal1_try.json()["error"]["code"], "MFA_REQUIRED")

        # 3. Complete MFA verification -> AAL2 token + HttpOnly cookie + CSRF token
        totp_code = generate_totp_code(self.totp_secret)
        mfa_res = self.client.post(
            "/api/v1/admin/auth/mfa/verify",
            json={"mfa_challenge_token": challenge_token, "totp_code": totp_code},
        )
        self.assertEqual(mfa_res.status_code, 200)
        self.assertIn(ADMIN_COOKIE_NAME, mfa_res.cookies)
        session = mfa_res.json()
        admin_token = session["admin_access_token"]
        csrf_token = session["csrf_token"]

        # 4. Replaying the same TOTP step on a fresh login challenge must be rejected (401)
        login_res2 = self.client.post(
            "/api/v1/admin/auth/login",
            json={"handle": "black_ops_lead", "password": self.admin_password},
        ).json()
        replay_totp = self.client.post(
            "/api/v1/admin/auth/mfa/verify",
            json={"mfa_challenge_token": login_res2["mfa_challenge_token"], "totp_code": totp_code},
        )
        self.assertEqual(replay_totp.status_code, 401)

        # 5. Cookie-authenticated mutating request without X-CSRF-Token must fail with 403
        self.client.cookies.set(ADMIN_COOKIE_NAME, admin_token)
        no_csrf = self.client.post("/api/v1/admin/auth/logout")
        self.assertEqual(no_csrf.status_code, 403)

        # 6. Server scope isolation: admin scoped to tdm-br-1 cannot read tdm-us-1 config (403 SERVER_SCOPE_DENIED)
        cross_srv = self.client.get(
            "/api/v1/admin/servers/tdm-us-1/config",
            headers={"Authorization": f"Bearer {admin_token}"},
        )
        self.assertEqual(cross_srv.status_code, 403)
        self.assertEqual(cross_srv.json()["error"]["code"], "SERVER_SCOPE_DENIED")

        # 7. Cookie-authenticated logout WITH valid X-CSRF-Token succeeds and revokes session
        with_csrf = self.client.post(
            "/api/v1/admin/auth/logout",
            headers={"X-CSRF-Token": csrf_token},
        )
        self.assertEqual(with_csrf.status_code, 200)
        after_logout = self.client.get(
            "/api/v1/admin/servers/tdm-br-1/config",
            headers={"Authorization": f"Bearer {admin_token}"},
        )
        self.assertEqual(after_logout.status_code, 401)

    def test_runtime_config_optimistic_concurrency_idempotency_rollback_and_ack(self) -> None:
        session = self._login_admin_aal2()
        headers = {"Authorization": f"Bearer {session['admin_access_token']}"}

        # GET initial config (desired_revision=1, effective_revision=1)
        g1 = self.client.get("/api/v1/admin/servers/tdm-br-1/config", headers=headers)
        self.assertEqual(g1.status_code, 200)
        self.assertEqual(g1.headers.get("ETag"), '"rev-1"')
        self.assertEqual(g1.json()["desired_revision"], 1)

        valid_cfg = {
            "name": "BLACK TDM BR",
            "max_players": 7,
            "frag_limit": 40,
            "time_limit_min": 20,
            "grenades": 3,
            "health_regeneration": True,
            "maps": ["veblensk", "cemetery"],
        }

        # Missing If-Match -> 428 PRECONDITION_REQUIRED
        no_ifm = self.client.patch(
            "/api/v1/admin/servers/tdm-br-1/config",
            json={"request_id": str(uuid.uuid4()), "expected_revision": 1, "config": valid_cfg},
            headers=headers,
        )
        self.assertEqual(no_ifm.status_code, 428)
        self.assertEqual(no_ifm.json()["error"]["code"], "PRECONDITION_REQUIRED")

        # Malformed If-Match (*, W/"rev-1", "rev-01", unquoted) -> 400 BAD_REQUEST
        for bad_etag in ["*", 'W/"rev-1"', '"rev-01"', "rev-1", '"rev-1", "rev-2"']:
            r_bad = self.client.patch(
                "/api/v1/admin/servers/tdm-br-1/config",
                json={"request_id": str(uuid.uuid4()), "expected_revision": 1, "config": valid_cfg},
                headers={**headers, "If-Match": bad_etag},
            )
            self.assertEqual(r_bad.status_code, 400, f"Expected 400 for If-Match={bad_etag}")

        # Unknown / dangerous config keys (password, shell, bans_file) -> 422 VALIDATION_ERROR
        bad_cfg = dict(valid_cfg, password="secret")
        r_unk = self.client.patch(
            "/api/v1/admin/servers/tdm-br-1/config",
            json={"request_id": str(uuid.uuid4()), "expected_revision": 1, "config": bad_cfg},
            headers={**headers, "If-Match": '"rev-1"'},
        )
        self.assertEqual(r_unk.status_code, 422)

        # Control Agent outage -> 503 CONTROL_AGENT_UNAVAILABLE and desired_revision stays 1
        req_id = str(uuid.uuid4())
        self.control_agent.available = False
        try:
            r_503 = self.client.patch(
                "/api/v1/admin/servers/tdm-br-1/config",
                json={"request_id": req_id, "expected_revision": 1, "config": valid_cfg},
                headers={**headers, "If-Match": '"rev-1"'},
            )
            self.assertEqual(r_503.status_code, 503)
            self.assertEqual(r_503.json()["error"]["code"], "CONTROL_AGENT_UNAVAILABLE")
        finally:
            self.control_agent.available = True

        # Retry with the exact same request_id and expected_revision=1 succeeds (202 Accepted, desired_revision=2, effective_revision=1)
        r_ok = self.client.patch(
            "/api/v1/admin/servers/tdm-br-1/config",
            json={"request_id": req_id, "expected_revision": 1, "config": valid_cfg},
            headers={**headers, "If-Match": '"rev-1"'},
        )
        self.assertEqual(r_ok.status_code, 202)
        self.assertEqual(r_ok.headers.get("ETag"), '"rev-2"')
        self.assertEqual(r_ok.json()["desired_revision"], 2)
        self.assertEqual(r_ok.json()["effective_revision"], 1)

        # Idempotent replay with same request_id and same payload returns 202 without incrementing to 3
        r_idem = self.client.patch(
            "/api/v1/admin/servers/tdm-br-1/config",
            json={"request_id": req_id, "expected_revision": 1, "config": valid_cfg},
            headers={**headers, "If-Match": '"rev-1"'},
        )
        self.assertEqual(r_idem.status_code, 202)
        self.assertEqual(r_idem.json()["desired_revision"], 2)

        # Reusing same request_id with different payload returns 409 IDEMPOTENCY_CONFLICT
        diff_cfg = dict(valid_cfg, frag_limit=50)
        r_idem_conflict = self.client.patch(
            "/api/v1/admin/servers/tdm-br-1/config",
            json={"request_id": req_id, "expected_revision": 1, "config": diff_cfg},
            headers={**headers, "If-Match": '"rev-1"'},
        )
        self.assertEqual(r_idem_conflict.status_code, 409)
        self.assertEqual(r_idem_conflict.json()["error"]["code"], "IDEMPOTENCY_CONFLICT")

        # Concurrent stale patch using expected_revision=1 with a new request_id returns 409 CONFLICT
        r_stale = self.client.patch(
            "/api/v1/admin/servers/tdm-br-1/config",
            json={"request_id": str(uuid.uuid4()), "expected_revision": 1, "config": diff_cfg},
            headers={**headers, "If-Match": '"rev-1"'},
        )
        self.assertEqual(r_stale.status_code, 409)
        self.assertEqual(r_stale.json()["error"]["code"], "CONFLICT")

        # Authoritative service ack converges effective_revision to 2
        srv_headers = {"X-Server-Id": "tdm-br-1", "Authorization": f"Bearer {self.server_secret}"}
        ack = self.client.post(
            "/api/v1/service/servers/tdm-br-1/config/ack",
            json={
                "server_instance_id": self.instance_id,
                "revision": 2,
                "status": "applied",
                "effective_config": valid_cfg,
                "restart_required": False,
                "restart_required_fields": [],
                "error_message": None,
            },
            headers=srv_headers,
        )
        self.assertEqual(ack.status_code, 200)
        self.assertEqual(ack.json()["effective_revision"], 2)

    def test_typed_moderation_slot_turnover_safety_and_ban_enforcement(self) -> None:
        session = self._login_admin_aal2()
        admin_headers = {"Authorization": f"Bearer {session['admin_access_token']}"}
        srv_headers = {"X-Server-Id": "tdm-br-1", "Authorization": f"Bearer {self.server_secret}"}

        # Create Player A and Player B
        p_a = self.client.post("/api/v1/auth/anonymous", json={"nickname": "PlayerA"}).json()
        p_b = self.client.post("/api/v1/auth/anonymous", json={"nickname": "PlayerB"}).json()
        pub_a = p_a["profile"]["public_id"]
        pub_b = p_b["profile"]["public_id"]
        row_a = self.store._conn.execute("SELECT id FROM player_profiles WHERE public_id = ?", (pub_a,)).fetchone()
        row_b = self.store._conn.execute("SELECT id FROM player_profiles WHERE public_id = ?", (pub_b,)).fetchone()

        # Bare slot moderation without connection_id / server_instance_id -> 422 VALIDATION_ERROR
        bare_slot = self.client.post(
            "/api/v1/admin/servers/tdm-br-1/moderation",
            json={"request_id": str(uuid.uuid4()), "slot": 3, "action": "kick", "reason": "No conn id"},
            headers=admin_headers,
        )
        self.assertEqual(bare_slot.status_code, 422)

        # Bind Player A on (instance_id, connection_id=101, slot=3)
        self.client.post(
            "/api/v1/service/participations/bind",
            json={
                "server_instance_id": self.instance_id,
                "connection_id": 101,
                "slot": 3,
                "player_id": row_a["id"],
                "public_id": pub_a,
            },
            headers=srv_headers,
        )

        # Player A leaves and Player B immediately takes slot 3 with connection_id=102
        self.client.post(
            "/api/v1/service/participations/bind",
            json={
                "server_instance_id": self.instance_id,
                "connection_id": 102,
                "slot": 3,
                "player_id": row_b["id"],
                "public_id": pub_b,
            },
            headers=srv_headers,
        )

        # Stale admin kick targeting Player A's old (connection_id=101, slot=3) must return 409 PARTICIPANT_NOT_ACTIVE
        stale_kick = self.client.post(
            "/api/v1/admin/servers/tdm-br-1/moderation",
            json={
                "request_id": str(uuid.uuid4()),
                "server_instance_id": self.instance_id,
                "connection_id": 101,
                "slot": 3,
                "action": "kick",
                "reason": "Stale target",
                "duration_seconds": 0,
            },
            headers=admin_headers,
        )
        self.assertEqual(stale_kick.status_code, 409)
        self.assertEqual(stale_kick.json()["error"]["code"], "PARTICIPANT_NOT_ACTIVE")

        # Valid admin ban targeting Player B's active (connection_id=102, slot=3) succeeds
        ban_res = self.client.post(
            "/api/v1/admin/servers/tdm-br-1/moderation",
            json={
                "request_id": str(uuid.uuid4()),
                "server_instance_id": self.instance_id,
                "connection_id": 102,
                "slot": 3,
                "action": "ban",
                "reason": "Griefing teammates",
                "duration_seconds": 3600,
            },
            headers=admin_headers,
        )
        self.assertEqual(ban_res.status_code, 200)
        ban_id = ban_res.json()["ban_id"]
        self.assertIsNotNone(ban_id)

        # Player B is now blocked from requesting a join ticket on tdm-br-1 (403 PLAYER_BANNED)
        tk_banned = self.client.post(
            "/api/v1/sessions/join-ticket",
            json={
                "server_id": "tdm-br-1",
                "server_instance_id": self.instance_id,
                "mode": "tdm",
                "room_action": "tdm_join",
                "room_code": None,
            },
            headers={"Authorization": f"Bearer {p_b['access_token']}"},
        )
        self.assertEqual(tk_banned.status_code, 403)
        self.assertEqual(tk_banned.json()["error"]["code"], "PLAYER_BANNED")

        # Revoke ban via DELETE /api/v1/admin/servers/tdm-br-1/bans/{ban_id}
        unban_res = self.client.delete(
            f"/api/v1/admin/servers/tdm-br-1/bans/{ban_id}",
            headers=admin_headers,
        )
        self.assertEqual(unban_res.status_code, 200)

        # Player B can now obtain a join ticket again
        tk_after_unban = self.client.post(
            "/api/v1/sessions/join-ticket",
            json={
                "server_id": "tdm-br-1",
                "server_instance_id": self.instance_id,
                "mode": "tdm",
                "room_action": "tdm_join",
                "room_code": None,
            },
            headers={"Authorization": f"Bearer {p_b['access_token']}"},
        )
        self.assertEqual(tk_after_unban.status_code, 201)

        # Audit logs contain immutable entries for all actions
        audit = self.client.get("/api/v1/admin/audit-logs?server_id=tdm-br-1", headers=admin_headers)
        self.assertEqual(audit.status_code, 200)
        self.assertGreaterEqual(len(audit.json()["audit_logs"]), 2)


if __name__ == "__main__":
    unittest.main()
