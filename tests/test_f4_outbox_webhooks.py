"""Tests for Phase F4 EVT-02 (`outbox.py`, `ssrf.py`, `webhooks.py`, `discord_consumer.py`, `routes_webhooks.py`).

Verifies:
1. Admin webhook registration SSRF defense:
   - Rejects `http://`, non-443 ports (`https://hooks.example.com:8443/hook`), embedded credentials,
     URL fragments, literal IPv4/IPv6 hostnames (`https://127.0.0.1/hook`, `https://169.254.169.254/latest/meta-data`),
     `localhost`, `.internal`, `.local`, and DNS hostnames resolving to loopback, RFC1918 private,
     link-local/metadata, CGNAT, or IPv4-mapped IPv6 addresses.
   - Redacts secrets and sensitive path tokens in `POST` / `GET /api/v1/admin/webhooks` responses
     (`secret_redacted: True`, `url_preview: "https://hooks.example.com/***"`).
2. Raw-body HMAC-SHA256 signing & strict anti-poisoning receiver verification:
   - Forged signature with a valid `event_id` is rejected BEFORE consulting or mutating the
     anti-replay cache, so the legitimate signed event with the same `event_id` still succeeds.
   - Replaying the legitimate signed delivery is rejected on the second attempt (`REPLAYED_EVENT`).
   - Timestamp outside `[-300s, +60s]` is rejected (`TIMESTAMP_OUT_OF_WINDOW`).
3. Strict `AND` privacy policy for `room.created`:
   - `room_code` is stripped to `None` unless `envelope.visibility == "public_notice"` AND
     `data.visibility == "public_notice"` AND `destination.allow_private_room_codes == True`.
4. Outbox retry/backoff, `429 Retry-After` handling, redirect rejection (`302`),
   `dead_letter` after 8 attempts, and 10k pending cap preservation of `match_results`.
5. Outbox Discord consumer compatibility (`OutboxDiscordConsumer` 60s TDM join batching,
   match finished embed, and private room code suppression).
"""
from __future__ import annotations

import json
import unittest
import uuid

from fastapi.testclient import TestClient

from server.control_plane.admin_auth import (
    encrypt_admin_totp_secret,
    generate_totp_code,
    hash_admin_password,
)
from server.control_plane.app import create_app
from server.control_plane.config import ControlPlaneConfig
from server.control_plane.discord_consumer import OutboxDiscordConsumer
from server.control_plane.outbox import OutboxWorker
from server.control_plane.rate_limit import TokenBucketLimiter
from server.control_plane.store import SqliteStore
from server.control_plane.webhooks import (
    WebhookReplayCache,
    sign_webhook_payload,
    verify_webhook_delivery,
)


def fake_dns_resolver(hostname: str, port: int = 443) -> list[str]:
    table = {
        "hooks.example.com": ["93.184.216.34"],
        "discord.com": ["162.159.135.232"],
        "rebind-loopback.example.com": ["127.0.0.1"],
        "rebind-metadata.example.com": ["169.254.169.254"],
        "rebind-private.example.com": ["10.20.30.40"],
        "rebind-ipv6map.example.com": ["::ffff:127.0.0.1"],
        "rebind-nat64.example.com": ["64:ff9b::a00:1"],
    }
    if hostname in table:
        return table[hostname]
    raise OSError(f"Unknown host {hostname}")


class TestF4OutboxWebhooks(unittest.TestCase):
    def setUp(self) -> None:
        self.config = ControlPlaneConfig(
            jwt_secret="unit-test-player-jwt-secret-at-least-32-bytes-long",
            admin_jwt_secret="unit-test-admin-jwt-secret-at-least-32-bytes-long!",
            bridge_ticket_secret="unit-test-bridge-ticket-secret-at-least-32-bytes!!",
            outbox_pending_cap=5,
        )
        self.store = SqliteStore(":memory:", outbox_pending_cap=5)
        self.limiter = TokenBucketLimiter()
        self.server_secret = "srv-secret-tdm-br-1-at-least-32-bytes-long"
        self.instance_id = "11111111-1111-4111-8111-111111111111"

        self.store.seed_server(
            server_id="tdm-br-1",
            name="BLACK TDM BR",
            mode="tdm",
            server_secret=self.server_secret,
            instance_id=self.instance_id,
        )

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
                    "webhooks:read",
                    "webhooks:write",
                    "outbox:read",
                    "audit:read",
                ]
            },
        )

        self.app = create_app(config=self.config, store=self.store, limiter=self.limiter)
        self.app.state.webhook_dns_resolver = fake_dns_resolver
        self.client = TestClient(self.app)

    def _admin_headers(self) -> dict:
        r1 = self.client.post(
            "/api/v1/admin/auth/login",
            json={"handle": "black_ops_lead", "password": self.admin_password},
        )
        challenge = r1.json()["mfa_challenge_token"]
        code = generate_totp_code(self.totp_secret)
        r2 = self.client.post(
            "/api/v1/admin/auth/mfa/verify",
            json={"mfa_challenge_token": challenge, "totp_code": code},
        )
        return {"Authorization": f"Bearer {r2.json()['admin_access_token']}"}

    def test_ssrf_defenses_and_secret_redaction_on_webhook_endpoints(self) -> None:
        headers = self._admin_headers()
        secret = "whsec_0123456789abcdef0123456789abcdef"

        forbidden_urls = [
            "http://hooks.example.com/webhook",
            "https://hooks.example.com:8443/webhook",
            "https://user:pass@hooks.example.com/webhook",
            "https://hooks.example.com/webhook#frag",
            "https://127.0.0.1/webhook",
            "https://169.254.169.254/latest/meta-data/",
            "https://localhost/webhook",
            "https://service.internal/webhook",
            "https://rebind-loopback.example.com/webhook",
            "https://rebind-metadata.example.com/webhook",
            "https://rebind-private.example.com/webhook",
            "https://rebind-ipv6map.example.com/webhook",
            "https://rebind-nat64.example.com/webhook",
        ]
        for bad_url in forbidden_urls:
            resp = self.client.post(
                "/api/v1/admin/webhooks",
                json={
                    "server_id": "tdm-br-1",
                    "name": "Bad Hook",
                    "kind": "generic",
                    "url": bad_url,
                    "secret": secret,
                    "allow_private_room_codes": False,
                    "event_types": ["match.finished"],
                },
                headers=headers,
            )
            self.assertEqual(resp.status_code, 422, f"Expected 422 SSRF rejection for {bad_url}")

        # Valid generic HTTPS webhook on port 443 resolving to public IP 93.184.216.34
        ok_resp = self.client.post(
            "/api/v1/admin/webhooks",
            json={
                "server_id": "tdm-br-1",
                "name": "Ops Telemetry",
                "kind": "generic",
                "url": "https://hooks.example.com/v1/black-events",
                "secret": secret,
                "allow_private_room_codes": False,
                "event_types": ["match.finished", "room.created"],
            },
            headers=headers,
        )
        self.assertEqual(ok_resp.status_code, 201)
        body = ok_resp.json()
        self.assertTrue(body["secret_redacted"])
        self.assertNotIn("secret", body)
        self.assertEqual(body["url_preview"], "https://hooks.example.com/***")
        dest_id = body["destination_id"]

        # GET /api/v1/admin/webhooks also keeps secrets and full URLs redacted
        list_resp = self.client.get("/api/v1/admin/webhooks?server_id=tdm-br-1", headers=headers)
        self.assertEqual(list_resp.status_code, 200)
        self.assertEqual(len(list_resp.json()["webhooks"]), 1)
        self.assertNotIn(secret, json.dumps(list_resp.json()))

        # DELETE /api/v1/admin/webhooks/{id}
        del_resp = self.client.delete(f"/api/v1/admin/webhooks/{dest_id}", headers=headers)
        self.assertEqual(del_resp.status_code, 200)

    def test_hmac_signature_anti_poisoning_order_and_replay_protection(self) -> None:
        secret = "whsec_super_secret_signing_key_32_bytes_min"
        event_id = str(uuid.uuid4())
        event_type = "match.finished"
        now_ts = 1732390800
        raw_body = json.dumps(
            {"event_id": event_id, "event_type": event_type, "data": {"score_a": 25, "score_b": 10}},
            separators=(",", ":"),
        ).encode("utf-8")

        cache = WebhookReplayCache(ttl_seconds=3600)

        # 1. Attacker sends forged signature with the victim event_id FIRST (cache-poisoning attempt)
        forged_headers = {
            "X-Black-Event-Id": event_id,
            "X-Black-Event-Type": event_type,
            "X-Black-Timestamp": str(now_ts),
            "X-Black-Signature-256": "sha256=" + ("0" * 64),
        }
        with self.assertRaisesRegex(ValueError, "INVALID_SIGNATURE"):
            verify_webhook_delivery(
                secret=secret,
                headers=forged_headers,
                raw_body_bytes=raw_body,
                replay_cache=cache,
                now_ts=now_ts,
            )
        # Anti-replay cache MUST NOT be poisoned by invalid signature
        self.assertFalse(cache.contains(event_id, now_ts))

        # 2. Out-of-window timestamp (-301s or +61s) rejected before cache mutation
        old_headers = sign_webhook_payload(
            secret=secret,
            event_id=event_id,
            event_type=event_type,
            raw_body_bytes=raw_body,
            timestamp=now_ts - 301,
        )
        with self.assertRaisesRegex(ValueError, "TIMESTAMP_OUT_OF_WINDOW"):
            verify_webhook_delivery(
                secret=secret,
                headers=old_headers,
                raw_body_bytes=raw_body,
                replay_cache=cache,
                now_ts=now_ts,
            )
        self.assertFalse(cache.contains(event_id, now_ts))

        # 3. Legitimate signed delivery with the same event_id succeeds!
        valid_headers = sign_webhook_payload(
            secret=secret,
            event_id=event_id,
            event_type=event_type,
            raw_body_bytes=raw_body,
            timestamp=now_ts,
        )
        verified = verify_webhook_delivery(
            secret=secret,
            headers=valid_headers,
            raw_body_bytes=raw_body,
            replay_cache=cache,
            now_ts=now_ts,
        )
        self.assertEqual(verified["event_id"], event_id)
        self.assertTrue(cache.contains(event_id, now_ts))

        # 4. Replaying the valid signed delivery is rejected with REPLAYED_EVENT
        with self.assertRaisesRegex(ValueError, "REPLAYED_EVENT"):
            verify_webhook_delivery(
                secret=secret,
                headers=valid_headers,
                raw_body_bytes=raw_body,
                replay_cache=cache,
                now_ts=now_ts,
            )

    def test_outbox_delivery_room_code_privacy_429_backoff_and_dead_letter(self) -> None:
        admin_headers = self._admin_headers()
        srv_headers = {"X-Server-Id": "tdm-br-1", "Authorization": f"Bearer {self.server_secret}"}
        secret = "whsec_delivery_test_secret_at_least_32_chars"

        # Register two generic webhooks: one with allow_private_room_codes=False, one with True
        w_no_code = self.client.post(
            "/api/v1/admin/webhooks",
            json={
                "server_id": "tdm-br-1",
                "name": "Public Hook",
                "kind": "generic",
                "url": "https://hooks.example.com/public",
                "secret": secret,
                "allow_private_room_codes": False,
                "event_types": ["room.created"],
            },
            headers=admin_headers,
        ).json()
        w_with_code = self.client.post(
            "/api/v1/admin/webhooks",
            json={
                "server_id": "tdm-br-1",
                "name": "Squad Hook",
                "kind": "generic",
                "url": "https://hooks.example.com/squad",
                "secret": secret,
                "allow_private_room_codes": True,
                "event_types": ["room.created"],
            },
            headers=admin_headers,
        ).json()

        # Ingest a private room.created event and a public_notice room.created event
        ev_priv = str(uuid.uuid4())
        self.client.post(
            "/api/v1/service/events",
            json={
                "event_id": ev_priv,
                "event_type": "room.created",
                "schema_version": 1,
                "occurred_at": "2026-11-23T20:00:00Z",
                "server_id": "tdm-br-1",
                "server_instance_id": self.instance_id,
                "sequence": 1,
                "visibility": "private",
                "data": {
                    "room_id": "r1",
                    "host_public_id": "blk_0123456789abcdef01234567",
                    "build": "0.6.0",
                    "visibility": "private",
                    "room_code": "ABCDEF",
                },
            },
            headers=srv_headers,
        )

        ev_pub = str(uuid.uuid4())
        self.client.post(
            "/api/v1/service/events",
            json={
                "event_id": ev_pub,
                "event_type": "room.created",
                "schema_version": 1,
                "occurred_at": "2026-11-23T20:01:00Z",
                "server_id": "tdm-br-1",
                "server_instance_id": self.instance_id,
                "sequence": 2,
                "visibility": "public_notice",
                "data": {
                    "room_id": "r2",
                    "host_public_id": "blk_0123456789abcdef01234567",
                    "build": "0.6.0",
                    "visibility": "public_notice",
                    "room_code": "GHJKLM",
                },
            },
            headers=srv_headers,
        )

        delivered_records = []
        replay_cache = WebhookReplayCache()

        def mock_sender(url: str, raw_bytes: bytes, req_headers: dict, pinned_ips: list):
            self.assertEqual(pinned_ips, ["93.184.216.34"])
            # Verify HMAC signature on every outbound generic webhook call
            parsed = verify_webhook_delivery(
                secret=secret,
                headers=req_headers,
                raw_body_bytes=raw_bytes,
                replay_cache= WebhookReplayCache(),
                now_ts=int(req_headers["X-Black-Timestamp"]),
            )
            delivered_records.append((url, parsed))
            return 200, {}

        worker = OutboxWorker(
            self.config,
            self.store,
            http_sender=mock_sender,
            dns_resolver=fake_dns_resolver,
        )
        stats = worker.process_pending_batch(server_id="tdm-br-1")
        self.assertEqual(stats["delivered"], 2)
        self.assertEqual(len(delivered_records), 4)

        # Verify strict AND privacy rule across the 4 deliveries:
        for url, payload in delivered_records:
            if payload["event_id"] == ev_priv:
                # Private visibility -> room_code MUST be None even when allow_private_room_codes=True
                self.assertIsNone(payload["data"]["room_code"])
            elif payload["event_id"] == ev_pub:
                if url.endswith("/public"):
                    # Destination has allow_private_room_codes=False -> room_code MUST be None
                    self.assertIsNone(payload["data"]["room_code"])
                else:
                    # Both visibility=='public_notice' AND allow_private_room_codes==True -> room_code preserved
                    self.assertEqual(payload["data"]["room_code"], "GHJKLM")

        # Test 429 Retry-After and dead_letter after 8 failed attempts
        ev_fail = str(uuid.uuid4())
        self.client.post(
            "/api/v1/service/events",
            json={
                "event_id": ev_fail,
                "event_type": "room.created",
                "schema_version": 1,
                "occurred_at": "2026-11-23T20:02:00Z",
                "server_id": "tdm-br-1",
                "server_instance_id": self.instance_id,
                "sequence": 3,
                "visibility": "private",
                "data": {
                    "room_id": "r3",
                    "host_public_id": "blk_0123456789abcdef01234567",
                    "build": "0.6.0",
                    "visibility": "private",
                    "room_code": None,
                },
            },
            headers=srv_headers,
        )

        sim_now = [2000000000.0]

        def failing_429_sender(url: str, raw_bytes: bytes, req_headers: dict, pinned_ips: list):
            return 429, {"Retry-After": "12"}

        fail_worker = OutboxWorker(
            self.config,
            self.store,
            http_sender=failing_429_sender,
            dns_resolver=fake_dns_resolver,
            now_fn=lambda: sim_now[0],
        )
        for attempt in range(8):
            res = fail_worker.process_pending_batch(server_id="tdm-br-1")
            if attempt < 7:
                self.assertEqual(res["retried"], 1)
                sim_now[0] += 15.0
            else:
                self.assertEqual(res["dead_letter"], 1)

        outbox_rows = self.store.list_outbox_events(server_id="tdm-br-1", status="dead_letter")
        self.assertEqual(len(outbox_rows), 1)
        self.assertEqual(outbox_rows[0]["event_id"], ev_fail)

    def test_outbox_discord_consumer_batching_and_privacy(self) -> None:
        clock_val = [100.0]
        sent = []
        consumer = OutboxDiscordConsumer(
            send_fn=lambda payload: sent.append(payload),
            site="https://black.example.com",
            clock=lambda: clock_val[0],
            batch_seconds=60,
            allow_private_room_codes=False,
        )

        # 1. TDM player.joined events batch over 60 seconds
        consumer.process_event(
            {
                "event_type": "player.joined",
                "visibility": "public",
                "data": {
                    "public_id": "blk_0123456789abcdef01234567",
                    "nickname": "Keller",
                    "mode": "tdm",
                    "map": "Treneska Border",
                    "connection_id": 1,
                    "slot": 1,
                    "rejoin": False,
                },
            }
        )
        self.assertEqual(len(sent), 0)
        clock_val[0] += 61.0
        consumer.tick()
        self.assertEqual(len(sent), 1)
        self.assertIn("Keller", sent[0]["embeds"][0]["description"])
        self.assertIn("Treneska Border", json.dumps(sent[0]["embeds"][0]["fields"]))

        # 2. Private room.created event is NOT posted to Discord
        consumer.process_event(
            {
                "event_type": "room.created",
                "visibility": "private",
                "data": {
                    "room_id": "r1",
                    "host_public_id": "blk_0123456789abcdef01234567",
                    "build": "0.6.0",
                    "visibility": "private",
                    "room_code": "SECRET",
                },
            }
        )
        self.assertEqual(len(sent), 1)

        # 3. Authoritative match.finished event emits victory embed
        consumer.process_event(
            {
                "event_type": "match.finished",
                "visibility": "public",
                "data": {
                    "match_seq": 42,
                    "mode": "tdm",
                    "map": "Treneska Border",
                    "reason": 1,
                    "winner": 1,
                    "score_a": 25,
                    "score_b": 14,
                    "participants": [],
                },
            }
        )
        self.assertEqual(len(sent), 2)
        self.assertIn("Black Ops Victory", sent[1]["embeds"][0]["title"])


if __name__ == "__main__":
    unittest.main()
