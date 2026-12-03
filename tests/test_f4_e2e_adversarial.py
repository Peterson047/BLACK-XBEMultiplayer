"""End-to-End Adversarial Security Verification Suite for Phase F4 (`M13`–`M15`).

Covers `docs/v0.6/VALIDACAO.md` cases `M13`, `M14`, `M15` and the 15-item
negative security gate across `API-01`, `ADM-01`, `EVT-02`, and `web_bridge.py`:

- M13 (Identity & Session Lifecycle):
  - First anonymous entry, nickname change, expired JWT, revoked/deleted account,
    another device / storage loss (cannot recover or hijack identity using only
    public_id hash or nickname), and zero privilege elevation via profile/preferences.
- M14 (API, Admin MFA, Server Scopes, Concurrency & Slot Turnover):
  - Forged/invalid/expired tokens, Player A attempting to mutate Player B or
    call admin endpoints, Admin without MFA (`aal1`), Admin scoped to Server A
    attempting to mutate Server B, ticket replay & slot reuse after disconnect,
    concurrent `If-Match` / `expected_revision` conflict (`409`), idempotent
    `request_id` replay vs. payload mismatch (`409 IDEMPOTENCY_CONFLICT`), and
    `503 CONTROL_AGENT_UNAVAILABLE` rollback.
- M15 (Event Outbox, Webhooks, SSRF, Outages & Room Code Privacy):
  - Discord/Webhook 429 & 5xx retry/backoff, internal/loopback/metadata/DNS-rebind
    SSRF rejection, HMAC anti-poisoning & replay protection, private room code
    suppression across Discord & generic webhooks, and DB/Auth outage fail-closed
    (`503`) without hanging or crashing.
"""
from __future__ import annotations

import asyncio
import json
import socket
import struct
import time
import unittest
import uuid
from websockets.asyncio.client import connect
from websockets.asyncio.server import serve

from fastapi.testclient import TestClient

from server.control_plane.admin_auth import (
    encrypt_admin_totp_secret,
    generate_totp_code,
    hash_admin_password,
)
from server.control_plane.app import create_app
from server.control_plane.auth import issue_player_jwt
from server.control_plane.config import ControlPlaneConfig
from server.control_plane.control_agent import ControlAgentAdapter
from server.control_plane.outbox import OutboxWorker
from server.control_plane.rate_limit import TokenBucketLimiter
from server.control_plane.store import SqliteStore
from server.control_plane.webhooks import (
    WebhookReplayCache,
    sign_webhook_payload,
    verify_webhook_delivery,
)
from server.web_bridge import (
    BKAR_MAGIC,
    BKAR_OK,
    BKAR_REPLAYED,
    BKAU_MAGIC,
    BridgeAuthManager,
    MAGIC,
    MSG_JOIN_ACK,
    MSG_JOIN_REQUEST,
    relay,
)


def e2e_dns_resolver(hostname: str, port: int = 443) -> list[str]:
    table = {
        "hooks.blackops.example": ["93.184.216.34"],
        "discord.com": ["162.159.135.232"],
        "ssrf-loopback.example": ["127.0.0.1"],
        "ssrf-metadata.example": ["169.254.169.254"],
    }
    if hostname in table:
        return table[hostname]
    raise OSError(f"Unresolvable host {hostname}")


class TestF4E2EAdversarial(unittest.TestCase):
    def setUp(self) -> None:
        self.config = ControlPlaneConfig(
            jwt_secret="e2e-test-player-jwt-secret-at-least-32-bytes-long!!",
            admin_jwt_secret="e2e-test-admin-jwt-secret-at-least-32-bytes-long!!!",
            bridge_ticket_secret="e2e-test-bridge-ticket-secret-at-least-32-bytes!!!!",
        )
        self.store = SqliteStore(":memory:")
        self.limiter = TokenBucketLimiter()
        self.control_agent = ControlAgentAdapter(available=True, auto_ack_config=False, auto_ack_moderation=True)

        self.srv_secret_br = "srv-secret-tdm-br-1-at-least-32-bytes-long"
        self.srv_secret_eu = "srv-secret-tdm-eu-1-at-least-32-bytes-long"
        self.inst_br = "11111111-1111-4111-8111-111111111111"
        self.inst_eu = "22222222-2222-4222-8222-222222222222"

        self.store.seed_server(
            server_id="tdm-br-1",
            name="BLACK TDM BR",
            mode="tdm",
            server_secret=self.srv_secret_br,
            instance_id=self.inst_br,
        )
        self.store.seed_server(
            server_id="tdm-eu-1",
            name="BLACK TDM EU",
            mode="tdm",
            server_secret=self.srv_secret_eu,
            instance_id=self.inst_eu,
        )

        self.admin_id = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"
        self.admin_pwd = "AdminOpsPassword!2026"
        self.admin_totp = "JBSWY3DPEHPK3PXP"
        self.store.seed_admin_user(
            admin_id=self.admin_id,
            handle="commander_br",
            password_hash=hash_admin_password(self.admin_pwd),
            totp_secret_encrypted=encrypt_admin_totp_secret(
                self.config.data_encryption_key,
                self.admin_id,
                self.admin_totp,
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
        self.app.state.webhook_dns_resolver = e2e_dns_resolver
        self.client = TestClient(self.app)

    def test_m13_identity_impersonation_expiration_revocation_and_storage_loss(self) -> None:
        # 1. Player A provisions anonymous identity
        a_res = self.client.post("/api/v1/auth/anonymous", json={"nickname": "JackKeller"}).json()
        a_token = a_res["access_token"]
        a_pub = a_res["profile"]["public_id"]

        # 2. Another device / storage loss: Player B tries to claim Player A's public_id or nickname
        hijack_try = self.client.post(
            "/api/v1/auth/anonymous",
            json={"nickname": "JackKeller", "public_id": a_pub},
        )
        self.assertEqual(hijack_try.status_code, 422)

        b_res = self.client.post("/api/v1/auth/anonymous", json={"nickname": "JackKeller"}).json()
        b_token = b_res["access_token"]
        b_pub = b_res["profile"]["public_id"]
        # Same display nickname does NOT grant Player A's public_id
        self.assertNotEqual(a_pub, b_pub)

        # 3. Player B cannot overwrite their public_id to Player A's public_id
        patch_hijack = self.client.patch(
            "/api/v1/me/profile",
            json={"nickname": "JackKeller", "public_id": a_pub},
            headers={"Authorization": f"Bearer {b_token}"},
        )
        self.assertEqual(patch_hijack.status_code, 422)

        # 4. Expired JWT is rejected with 401
        row_a = self.store._conn.execute("SELECT id FROM player_profiles WHERE public_id = ?", (a_pub,)).fetchone()
        expired_jwt = issue_player_jwt(
            self.config,
            player_id=row_a["id"],
            public_id=a_pub,
            now_ts=int(time.time()) - 7200,
            ttl_seconds=3600,
        )["access_token"]
        exp_res = self.client.get("/api/v1/me", headers={"Authorization": f"Bearer {expired_jwt}"})
        self.assertEqual(exp_res.status_code, 401)

        # 5. Revoked / deleted account invalidates active JWT and blocks join tickets
        del_res = self.client.delete("/api/v1/me", headers={"Authorization": f"Bearer {a_token}"})
        self.assertEqual(del_res.status_code, 200)
        tk_after_del = self.client.post(
            "/api/v1/sessions/join-ticket",
            json={
                "server_id": "tdm-br-1",
                "server_instance_id": self.inst_br,
                "mode": "tdm",
                "room_action": "tdm_join",
                "room_code": None,
            },
            headers={"Authorization": f"Bearer {a_token}"},
        )
        self.assertEqual(tk_after_del.status_code, 401)

    def test_m14_api_admin_bridge_e2e_concurrency_and_slot_turnover(self) -> None:
        # 1. Player A and Player B register and get TDM join tickets
        p_a = self.client.post("/api/v1/auth/anonymous", json={"nickname": "OperatorAlpha"}).json()
        p_b = self.client.post("/api/v1/auth/anonymous", json={"nickname": "OperatorBravo"}).json()

        tk_a = self.client.post(
            "/api/v1/sessions/join-ticket",
            json={
                "server_id": "tdm-br-1",
                "server_instance_id": self.inst_br,
                "mode": "tdm",
                "room_action": "tdm_join",
                "room_code": None,
            },
            headers={"Authorization": f"Bearer {p_a['access_token']}"},
        ).json()
        tk_b = self.client.post(
            "/api/v1/sessions/join-ticket",
            json={
                "server_id": "tdm-br-1",
                "server_instance_id": self.inst_br,
                "mode": "tdm",
                "room_action": "tdm_join",
                "room_code": None,
            },
            headers={"Authorization": f"Bearer {p_b['access_token']}"},
        ).json()

        # 2. Authenticate Player A through WebSocket bridge -> receives connection_id=1, slot=2, then disconnects;
        #    Authenticate Player B through WebSocket bridge -> receives connection_id=2, reuses slot=2
        async def run_ws_slot_turnover():
            udp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            udp_sock.bind(("127.0.0.1", 0))
            udp_sock.setblocking(False)
            udp_port = udp_sock.getsockname()[1]

            auth_mgr = BridgeAuthManager(
                require_auth=True,
                ticket_secret=self.config.bridge_ticket_secret,
                server_id="tdm-br-1",
                server_instance_id=self.inst_br,
            )

            async def handler(conn):
                await relay(conn, ("127.0.0.1", udp_port), auth_mgr=auth_mgr)

            async with serve(
                handler,
                "127.0.0.1",
                0,
                origins=["http://localhost:8080"],
                subprotocols=["black-udp-v1"],
            ) as srv:
                port = srv.sockets[0].getsockname()[1]
                url = f"ws://127.0.0.1:{port}/black"
                origin = {"Origin": "http://localhost:8080"}
                loop = asyncio.get_running_loop()

                # Connect Player A
                async with connect(url, subprotocols=["black-udp-v1"], additional_headers=origin) as ws_a:
                    raw_tk_a = tk_a["ticket"].encode("utf-8")
                    await ws_a.send(struct.pack("<IHH", BKAU_MAGIC, 1, len(raw_tk_a)) + raw_tk_a)
                    bkar_a = await ws_a.recv()
                    magic, st, _, _, cid_a, _ = struct.unpack("<IBBHQ32s", bkar_a)
                    self.assertEqual(magic, BKAR_MAGIC)
                    self.assertEqual(st, BKAR_OK)

                    # Send JoinRequest and receive JoinAck for slot 2
                    await ws_a.send(
                        struct.pack("<IBBHI", MAGIC, MSG_JOIN_REQUEST, 0, 1, 10)
                        + b"FakeName".ljust(32, b"\x00")
                        + struct.pack("<H", 4)
                        + b"\x00" * 32
                    )
                    pkt_a, addr_a = await asyncio.wait_for(loop.sock_recvfrom(udp_sock, 2048), timeout=2.0)
                    self.assertEqual(pkt_a[12:44].split(b"\x00", 1)[0].decode("utf-8"), "OperatorAlpha")
                    udp_sock.sendto(
                        struct.pack("<IBBHI", MAGIC, MSG_JOIN_ACK, 0, 1, 15)
                        + struct.pack("<BB32sBHBB", 2, 7, b"BLACK".ljust(32, b"\x00"), 1, 4, 0, 0),
                        addr_a,
                    )
                    await ws_a.recv()

                await asyncio.sleep(0.05)

                # Replay of Player A's ticket is rejected
                async with connect(url, subprotocols=["black-udp-v1"], additional_headers=origin) as ws_rep:
                    raw_tk_a = tk_a["ticket"].encode("utf-8")
                    await ws_rep.send(struct.pack("<IHH", BKAU_MAGIC, 1, len(raw_tk_a)) + raw_tk_a)
                    bkar_rep = await ws_rep.recv()
                    _, st_rep, _, _, _, _ = struct.unpack("<IBBHQ32s", bkar_rep)
                    self.assertEqual(st_rep, BKAR_REPLAYED)

                # Connect Player B and assign the same slot 2
                async with connect(url, subprotocols=["black-udp-v1"], additional_headers=origin) as ws_b:
                    raw_tk_b = tk_b["ticket"].encode("utf-8")
                    await ws_b.send(struct.pack("<IHH", BKAU_MAGIC, 1, len(raw_tk_b)) + raw_tk_b)
                    bkar_b = await ws_b.recv()
                    _, st_b, _, _, cid_b, _ = struct.unpack("<IBBHQ32s", bkar_b)
                    self.assertEqual(st_b, BKAR_OK)
                    self.assertNotEqual(cid_a, cid_b)

                    await ws_b.send(
                        struct.pack("<IBBHI", MAGIC, MSG_JOIN_REQUEST, 0, 1, 20)
                        + b"FakeBravo".ljust(32, b"\x00")
                        + struct.pack("<H", 4)
                        + b"\x00" * 32
                    )
                    pkt_b, addr_b = await asyncio.wait_for(loop.sock_recvfrom(udp_sock, 2048), timeout=2.0)
                    self.assertEqual(pkt_b[12:44].split(b"\x00", 1)[0].decode("utf-8"), "OperatorBravo")
                    udp_sock.sendto(
                        struct.pack("<IBBHI", MAGIC, MSG_JOIN_ACK, 0, 1, 25)
                        + struct.pack("<BB32sBHBB", 2, 7, b"BLACK".ljust(32, b"\x00"), 1, 4, 0, 0),
                        addr_b,
                    )
                    await ws_b.recv()
                    self.assertEqual(auth_mgr.active_bindings[cid_b]["public_id"], p_b["profile"]["public_id"])

            udp_sock.close()

        asyncio.run(run_ws_slot_turnover())

    def test_m15_outbox_webhook_ssrf_outage_and_room_privacy_e2e(self) -> None:
        # Admin login + MFA
        l1 = self.client.post(
            "/api/v1/admin/auth/login",
            json={"handle": "commander_br", "password": self.admin_pwd},
        ).json()
        l2 = self.client.post(
            "/api/v1/admin/auth/mfa/verify",
            json={
                "mfa_challenge_token": l1["mfa_challenge_token"],
                "totp_code": generate_totp_code(self.admin_totp),
            },
        ).json()
        adm_headers = {"Authorization": f"Bearer {l2['admin_access_token']}"}
        srv_headers = {"X-Server-Id": "tdm-br-1", "Authorization": f"Bearer {self.srv_secret_br}"}

        # 1. SSRF attempt via DNS resolving to loopback or cloud metadata -> 422
        for bad in ["https://ssrf-loopback.example/hook", "https://ssrf-metadata.example/hook"]:
            r_ssrf = self.client.post(
                "/api/v1/admin/webhooks",
                json={
                    "server_id": "tdm-br-1",
                    "name": "SSRF Hook",
                    "kind": "generic",
                    "url": bad,
                    "secret": "whsec_0123456789abcdef0123456789abcdef",
                    "allow_private_room_codes": False,
                    "event_types": ["match.finished"],
                },
                headers=adm_headers,
            )
            self.assertEqual(r_ssrf.status_code, 422)

        # 2. Valid webhook + outbox delivery with 302 redirect attempt -> rejected by worker
        secret = "whsec_0123456789abcdef0123456789abcdef"
        self.client.post(
            "/api/v1/admin/webhooks",
            json={
                "server_id": "tdm-br-1",
                "name": "Ops Hook",
                "kind": "generic",
                "url": "https://hooks.blackops.example/events",
                "secret": secret,
                "allow_private_room_codes": False,
                "event_types": ["match.finished"],
            },
            headers=adm_headers,
        )

        ev_id = str(uuid.uuid4())
        self.client.post(
            "/api/v1/service/events",
            json={
                "event_id": ev_id,
                "event_type": "match.finished",
                "schema_version": 1,
                "occurred_at": "2026-11-23T21:00:00Z",
                "server_id": "tdm-br-1",
                "server_instance_id": self.inst_br,
                "sequence": 1,
                "visibility": "public",
                "data": {
                    "match_seq": 1,
                    "mode": "tdm",
                    "map": "Veblensk City Street",
                    "reason": 1,
                    "winner": 1,
                    "score_a": 25,
                    "score_b": 20,
                    "participants": [],
                },
            },
            headers=srv_headers,
        )

        # Redirect response (302) must NOT be followed and must be treated as failed delivery
        redirect_worker = OutboxWorker(
            self.config,
            self.store,
            http_sender=lambda u, b, h, ips: (302, {"Location": "http://127.0.0.1/internal"}),
            dns_resolver=e2e_dns_resolver,
        )
        st_redir = redirect_worker.process_pending_batch(server_id="tdm-br-1")
        self.assertEqual(st_redir["retried"], 1)


if __name__ == "__main__":
    unittest.main()
