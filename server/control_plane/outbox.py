"""Persistent Event Outbox Dispatcher & Privacy Filter for BLACK 0.6 Phase F4 (`EVT-02`).

Responsibilities:
- Enforces the strict `AND` privacy rule for `room.created`:
  `room_code` is stripped to `None` unless `envelope.visibility == "public_notice"`
  AND `data.visibility == "public_notice"` AND `destination.allow_private_room_codes == True`.
- Never includes IPs, raw `sub` UUIDs, JWTs, or secrets in outbound payloads.
- Re-validates destination URLs through `validate_webhook_destination_url` (SSRF + DNS + port 443)
  at delivery time before opening any connection.
- Signs generic webhook payloads over exact `raw_body_bytes` (`X-Black-Signature-256`).
- Implements bounded exponential backoff on `5xx`/network errors, honors `429 Retry-After`
  (capped at `60s`), and transitions to `dead_letter` after `max_attempts = 8`.
"""
from __future__ import annotations

import copy
from datetime import datetime, timedelta, timezone
import json
import time
from typing import Any, Callable, Dict, List, Optional, Tuple

from .config import ControlPlaneConfig
from .discord_consumer import OutboxDiscordConsumer
from .outbox_pg import MemoryDispatchState
from .models import ApiError
from .ssrf import validate_webhook_destination_url
from .store import SqliteStore, parse_iso_ts
from .webhooks import decrypt_webhook_secret, sign_webhook_payload

MAX_DELIVERY_ATTEMPTS = 8
MAX_RETRY_AFTER_SECONDS = 60
MAX_BACKOFF_SECONDS = 300


def sanitize_envelope_for_destination(envelope: Dict[str, Any], destination: Dict[str, Any]) -> Dict[str, Any]:
    forbidden = {"ip", "client_ip", "remote_ip", "sub", "player_id", "ticket_jti", "token", "secret",
                 "access_token", "refresh_token", "authorization", "password", "service_secret"}
    def scrub(value, depth=0):
        if depth > 16:
            return None
        if isinstance(value, dict):
            return {key: scrub(item, depth + 1) for key, item in value.items()
                    if str(key).lower().replace("-", "_") not in forbidden}
        if isinstance(value, list):
            return [scrub(item, depth + 1) for item in value]
        return copy.deepcopy(value)
    out = scrub(envelope)
    data = out.get("data")
    if isinstance(data, dict):
        if out.get("event_type") == "room.created":
            env_vis = out.get("visibility", "private")
            data_vis = data.get("visibility")
            allow_codes = bool(destination.get("allow_private_room_codes", False))
            if not (env_vis == "public_notice" and data_vis == "public_notice" and allow_codes):
                data["room_code"] = None
    return out


class OutboxWorker:
    def __init__(
        self,
        config: ControlPlaneConfig,
        store: SqliteStore,
        *,
        http_sender: Optional[Callable[[str, bytes, Dict[str, str], List[str]], Tuple[int, Dict[str, str]]]] = None,
        dns_resolver: Optional[Callable[[str, int], List[str]]] = None,
        now_fn: Callable[[], float] = time.time,
        dispatch_state=None,
        site: str = "https://black.example.com",
    ) -> None:
        self.config = config
        self.store = store
        self.http_sender = http_sender
        self.dns_resolver = dns_resolver
        self.now_fn = now_fn
        self.dispatch_state = dispatch_state if dispatch_state is not None else MemoryDispatchState()
        self.site = site

    def _iso_at(self, ts: float) -> str:
        return datetime.fromtimestamp(ts, tz=timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")

    def process_pending_batch(self, server_id: Optional[str] = None, limit: int = 50) -> Dict[str, int]:
        now_ts = self.now_fn()
        if hasattr(self.store, "list_due_outbox_events"):
            events = self.store.list_due_outbox_events(server_id=server_id, limit=limit, now_ts=now_ts)
        else:
            events = self.store.list_outbox_events(server_id=server_id, status="pending", limit=limit)
        stats = {"processed": 0, "delivered": 0, "retried": 0, "dead_letter": 0, "waiting": 0}

        for ev in events:
            if ev["status"] not in ("pending", "delivering"):
                continue
            if parse_iso_ts(ev["next_attempt_at"]) > now_ts + 0.001:
                continue

            stats["processed"] += 1
            event_id = ev["event_id"]
            event_type = ev["event_type"]
            srv_id = ev["server_id"]
            envelope = ev["payload"]

            destinations = [
                d
                for d in self.store.list_webhook_destinations(srv_id, include_secrets=True)
                if d["enabled"] and event_type in d["event_types"]
            ]

            if not destinations:
                self.store.update_outbox_event_state(
                    event_id,
                    status="delivered",
                    attempts=ev["attempts"],
                    last_error=None,
                    delivered_at=self._iso_at(now_ts),
                )
                stats["delivered"] += 1
                continue

            all_succeeded = True
            max_delay_sec = 0
            last_err_msg: Optional[str] = None
            deferred = False
            failed = False

            for dest in destinations:
                dest_id = dest["destination_id"]
                prev_deliv = self.store.get_webhook_delivery(event_id, dest_id)
                if prev_deliv and prev_deliv["status"] == "delivered":
                    continue
                if prev_deliv and prev_deliv["status"] == "dead_letter":
                    all_succeeded = False
                    failed = True
                    last_err_msg = "MAX_DELIVERY_ATTEMPTS:DESTINATION_EXHAUSTED"
                    continue

                attempt_num = (int(prev_deliv["attempt"]) if prev_deliv else 0) + 1
                ok, http_code, retry_delay, err_text = self._deliver_to_destination(
                    envelope=envelope,
                    destination=dest,
                    now_ts=now_ts,
                )
                if ok:
                    self.store.record_webhook_delivery(
                        event_id=event_id,
                        destination_id=dest_id,
                        status="delivered",
                        attempt=attempt_num,
                        http_status=http_code,
                        error_message=None,
                    )
                else:
                    all_succeeded = False
                    if err_text and err_text.startswith("DEFERRED_"):
                        deferred = True
                        max_delay_sec = max(max_delay_sec, retry_delay)
                        continue
                    failed = True
                    if err_text and err_text.startswith("MAX_DELIVERY_ATTEMPTS:"):
                        attempt_num = max(attempt_num, MAX_DELIVERY_ATTEMPTS)
                    last_err_msg = err_text
                    max_delay_sec = max(max_delay_sec, retry_delay)
                    deliv_status = "dead_letter" if attempt_num >= MAX_DELIVERY_ATTEMPTS else "failed"
                    self.store.record_webhook_delivery(
                        event_id=event_id,
                        destination_id=dest_id,
                        status=deliv_status,
                        attempt=attempt_num,
                        http_status=http_code,
                        error_message=err_text,
                    )

            # Waiting for a batch/rate window is not a failed network attempt.
            new_attempts = int(ev["attempts"]) + (0 if deferred and not failed else 1)
            if last_err_msg and last_err_msg.startswith("MAX_DELIVERY_ATTEMPTS:"):
                new_attempts = max(new_attempts, MAX_DELIVERY_ATTEMPTS)
            if all_succeeded:
                self.store.update_outbox_event_state(
                    event_id,
                    status="delivered",
                    attempts=new_attempts,
                    last_error=None,
                    delivered_at=self._iso_at(now_ts),
                )
                stats["delivered"] += 1
            elif failed and new_attempts >= MAX_DELIVERY_ATTEMPTS:
                self.store.update_outbox_event_state(
                    event_id,
                    status="dead_letter",
                    attempts=new_attempts,
                    last_error=last_err_msg or "Max delivery attempts reached",
                )
                stats["dead_letter"] += 1
            else:
                backoff = max_delay_sec if max_delay_sec > 0 else min(MAX_BACKOFF_SECONDS, 2 ** min(new_attempts, 8))
                next_iso = self._iso_at(now_ts + backoff)
                self.store.update_outbox_event_state(
                    event_id,
                    status="pending",
                    attempts=new_attempts,
                    next_attempt_at=next_iso,
                    last_error=last_err_msg,
                )
                stats["waiting" if deferred and not failed else "retried"] += 1

        return stats

    def _deliver_to_destination(
        self,
        *,
        envelope: Dict[str, Any],
        destination: Dict[str, Any],
        now_ts: float,
    ) -> Tuple[bool, Optional[int], int, Optional[str]]:
        dest_id = destination["destination_id"]
        srv_id = destination["server_id"]
        kind = destination["kind"]
        url = destination["url"]

        # Re-validate destination URL & DNS at delivery time (prevents DNS rebinding SSRF)
        try:
            _, pinned_ips = validate_webhook_destination_url(url, kind=kind, resolver=self.dns_resolver)
        except ApiError as exc:
            return False, None, 30, f"SSRF_BLOCKED:{exc.message}"

        sanitized = sanitize_envelope_for_destination(envelope, destination)

        if kind == "generic":
            try:
                secret = decrypt_webhook_secret(
                    self.config.data_encryption_key,
                    dest_id,
                    srv_id,
                    destination["secret_ciphertext"],
                )
            except Exception:
                return False, None, 60, "SECRET_DECRYPT_FAILED"

            raw_bytes = json.dumps(sanitized, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
            headers = sign_webhook_payload(
                secret=secret,
                event_id=sanitized["event_id"],
                event_type=sanitized["event_type"],
                raw_body_bytes=raw_bytes,
                timestamp=int(now_ts),
            )
            return self._send_raw_http(url, raw_bytes, headers, pinned_ips)

        return self._deliver_discord(sanitized, destination, pinned_ips, now_ts)

    def _deliver_discord(self, envelope, destination, pinned_ips, now_ts):
        """Persist the queue and rate budget; acknowledge only after HTTP success.

        Delivery is at-least-once. A crash after the receiver accepted the POST
        but before PostgreSQL committed its receipt can cause a duplicate; no
        exactly-once promise is made for Discord's non-idempotent API.
        """
        dest_id = destination["destination_id"]
        event_id = envelope["event_id"]
        state = self.dispatch_state.load(dest_id)
        done = {key: at for key, at in state.get("completed", {}).items() if at > now_ts - 30 * 86400}
        exhausted = {key: at for key, at in state.get("exhausted", {}).items() if at > now_ts - 30 * 86400}
        sent = [at for at in state.get("sent", []) if at > now_ts - 3600]
        queue = state.get("queue", {})
        state.update(completed=done, sent=sent, queue=queue, exhausted=exhausted)
        if event_id in done:
            return True, 204, 0, None
        if event_id in exhausted:
            return False, None, 0, "MAX_DELIVERY_ATTEMPTS:DISCORD_DELIVERY_FAILED"
        if state.get("retry_at", 0) > now_ts:
            return False, None, max(1, int(state["retry_at"] - now_ts + 0.999)), "DEFERRED_NETWORK_RETRY"

        is_join = envelope.get("event_type") == "player.joined" and (envelope.get("data") or {}).get("mode") == "tdm"
        last_players = {key: at for key, at in state.get("last_players", {}).items() if at > now_ts - 600}
        state["last_players"] = last_players
        data = envelope.get("data") or {}
        player_key = str(data.get("public_id") or data.get("nickname") or "Operator").casefold()
        if is_join and player_key in last_players:
            done[event_id] = now_ts
            self.dispatch_state.save(dest_id, state)
            return True, 204, 0, None
        if envelope.get("event_type") == "room.created" and state.get("last_coop", 0) > now_ts - 60:
            done[event_id] = now_ts
            self.dispatch_state.save(dest_id, state)
            return True, 204, 0, None
        if is_join and not (envelope.get("data") or {}).get("rejoin"):
            queue.setdefault(event_id, {"envelope": envelope, "queued_at": now_ts})
            self.dispatch_state.save(dest_id, state)
            first_at = min(item["queued_at"] for item in queue.values())
            if now_ts < first_at + 60:
                return False, None, max(1, int(first_at + 60 - now_ts + 0.999)), "DEFERRED_BATCH"
            batch = sorted(queue.values(), key=lambda item: item["queued_at"])[:50]
            envelopes = [item["envelope"] for item in batch]
        else:
            envelopes = [envelope]

        if len(sent) >= 20:
            return False, None, max(1, int(min(sent) + 3600 - now_ts + 0.999)), "DEFERRED_HOURLY_LIMIT"

        payloads = []
        # A fresh formatter is intentionally used on every attempt. The legacy
        # Notifier's in-memory dedup must never eat a persisted network retry.
        consumer = OutboxDiscordConsumer(
            send_fn=payloads.append, site=self.site, clock=lambda: now_ts,
            allow_private_room_codes=bool(destination.get("allow_private_room_codes", False)),
            batch_seconds=0,
            now_iso=lambda: self._iso_at(min((item["queued_at"] for item in queue.values()), default=now_ts)),
        )
        if is_join:
            # Enqueue all names, then close the formatter's batch only once.
            consumer.notifier.batch_seconds = 60
            for item in envelopes:
                consumer.process_event(item)
            consumer.notifier.batch_seconds = 0
            consumer.tick()
        else:
            for item in envelopes:
                consumer.process_event(item)
            consumer.tick()

        for payload in payloads:
            raw = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            # Reserve a delivery attempt durably BEFORE touching the network.
            # If the process dies after the receiver accepts the POST, restart
            # must not restore a fresh hourly budget and exceed 20 messages.
            # Failed attempts also consume budget: deliberately conservative.
            if len(sent) >= 20:
                return False, None, max(1, int(min(sent) + 3600 - now_ts + 0.999)), "DEFERRED_HOURLY_LIMIT"
            sent.append(now_ts)
            self.dispatch_state.save(dest_id, state)
            result = self._send_raw_http(destination["url"], raw, {
                "Content-Type": "application/json; charset=utf-8",
                "User-Agent": "BLACK-Outbox-Discord/0.6",
            }, pinned_ips)
            if not result[0]:
                attempt_key = envelopes[0]["event_id"]
                attempts = state.setdefault("failure_counts", {})
                attempts[attempt_key] = attempts.get(attempt_key, 0) + 1
                if attempts[attempt_key] >= MAX_DELIVERY_ATTEMPTS:
                    for item in envelopes:
                        exhausted[item["event_id"]] = now_ts
                        queue.pop(item["event_id"], None)
                    attempts.pop(attempt_key, None)
                    self.dispatch_state.save(dest_id, state)
                    if event_id in exhausted:
                        return False, result[1], 0, "MAX_DELIVERY_ATTEMPTS:DISCORD_DELIVERY_FAILED"
                    return False, None, 1, "DEFERRED_BATCH"
                delay = max(result[2], min(MAX_BACKOFF_SECONDS, 2 ** attempts[attempt_key]))
                state["retry_at"] = now_ts + delay
                self.dispatch_state.save(dest_id, state)
                return result
        for item in envelopes:
            done[item["event_id"]] = now_ts
            queue.pop(item["event_id"], None)
            if payloads and item.get("event_type") == "player.joined":
                info = item.get("data") or {}
                last_players[str(info.get("public_id") or info.get("nickname") or "Operator").casefold()] = now_ts
        if payloads and envelope.get("event_type") == "room.created":
            state["last_coop"] = now_ts
        state.setdefault("failure_counts", {}).pop(envelopes[0]["event_id"], None)
        state["retry_at"] = 0
        self.dispatch_state.save(dest_id, state)
        if event_id not in done:
            return False, None, 1, "DEFERRED_BATCH"
        return True, 204, 0, None

    def _send_raw_http(
        self,
        url: str,
        raw_bytes: bytes,
        headers: Dict[str, str],
        pinned_ips: List[str],
    ) -> Tuple[bool, Optional[int], int, Optional[str]]:
        if self.http_sender is None:
            return False, None, 30, "HTTP_TRANSPORT_UNAVAILABLE"
        try:
            status_code, resp_headers = self.http_sender(url, raw_bytes, headers, pinned_ips)
        except Exception:
            # Exception messages can contain webhook URLs/tokens. Keep them out
            # of delivery receipts, API output and logs.
            return False, None, 5, "NETWORK_ERROR"

        # Reject 3xx redirects explicitly (follow_redirects=False)
        if 300 <= status_code < 400:
            return False, status_code, 30, f"REDIRECT_FORBIDDEN:HTTP {status_code}"

        if 200 <= status_code < 300:
            return True, status_code, 0, None

        if status_code == 429:
            h_low = {k.lower(): v for k, v in (resp_headers or {}).items()}
            ra_raw = h_low.get("retry-after", "5")
            try:
                retry_sec = max(1, min(MAX_RETRY_AFTER_SECONDS, int(float(ra_raw))))
            except ValueError:
                retry_sec = 5
            return False, 429, retry_sec, f"RATE_LIMITED:Retry-After={retry_sec}s"

        return False, status_code, 0, f"HTTP_{status_code}"
