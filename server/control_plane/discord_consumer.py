"""Outbox-driven Discord Consumer for BLACK 0.6 Phase F4 (`EVT-02`).

Consumes authoritative outbox events (`player.joined`, `room.created`,
`match.finished`) without requiring Docker socket access or raw log scraping,
while reusing `deploy/discord-notify/black_discord_notify.py`'s `Notifier`
(60s TDM join batching, 600s per-player dedup, 20 msgs/hr cap, `clean_name()`,
`allowed_mentions: {"parse": []}`, and skipping `reason=3` / `0-0` matches).

Enforces the strict `AND` privacy invariant for `room.created`:
  A co-op room notice is emitted with a `room_code` ONLY when
  `event.visibility == "public_notice"` AND `destination.allow_private_room_codes == True`
  AND `data.room_code` is non-empty.
"""
from __future__ import annotations

import importlib.util
from pathlib import Path
import time
from typing import Any, Callable, Dict, List

_NOTIFY_PATH = Path(__file__).resolve().parent.parent.parent / "deploy" / "discord-notify" / "black_discord_notify.py"
_SPEC = importlib.util.spec_from_file_location("black_discord_notify", _NOTIFY_PATH)
assert _SPEC and _SPEC.loader
_MOD = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(_MOD)

Notifier = _MOD.Notifier
clean_name = _MOD.clean_name
valid_webhook_url = _MOD.valid_webhook_url


class OutboxDiscordConsumer:
    """Adapts structured F4 outbox envelopes to the tactical BLACK 0.6 Discord Notifier."""

    def __init__(
        self,
        send_fn: Callable[[Dict[str, Any]], None],
        site: str = "https://black.example.com",
        clock: Callable[[], float] = time.monotonic,
        batch_seconds: int = 60,
        player_seconds: int = 600,
        coop_seconds: int = 60,
        hourly: int = 20,
        allow_private_room_codes: bool = False,
        now_iso=None,
    ) -> None:
        self.allow_private_room_codes = bool(allow_private_room_codes)
        self.sent_payloads: List[Dict[str, Any]] = []

        def _capture_and_send(payload: Dict[str, Any]) -> None:
            self.sent_payloads.append(payload)
            send_fn(payload)

        self.notifier = Notifier(
            send=_capture_and_send,
            site=site,
            clock=clock,
            player_seconds=player_seconds,
            batch_seconds=batch_seconds,
            coop_seconds=coop_seconds,
            hourly=hourly,
            now_iso=now_iso or _MOD.utc_iso,
        )

    def process_event(self, envelope: Dict[str, Any]) -> None:
        event_type = envelope.get("event_type")
        visibility = envelope.get("visibility", "private")
        data = envelope.get("data") or {}
        now = self.notifier.clock()

        if event_type == "player.joined":
            if data.get("rejoin"):
                return
            map_name = str(data.get("map") or "").strip()
            if map_name:
                self.notifier.current_map = map_name
            if data.get("mode") == "tdm":
                self.notifier.join(str(data.get("nickname") or "Operator"), now)
                self.notifier.tick()

        elif event_type == "room.created":
            data_vis = data.get("visibility")
            room_code = data.get("room_code")
            # Strict AND privacy rule: only publish room_code if visibility == 'public_notice' AND destination allows it
            if visibility == "public_notice" and data_vis == "public_notice" and self.allow_private_room_codes and room_code:
                self.notifier.coop(str(room_code), now)

        elif event_type == "match.finished":
            map_name = str(data.get("map") or "").strip()
            if map_name:
                self.notifier.current_map = map_name
            self.notifier.match_result(
                int(data.get("match_seq", 1)),
                int(data.get("reason", 1)),
                int(data.get("winner", 0)),
                int(data.get("score_a", 0)),
                int(data.get("score_b", 0)),
            )

    def tick(self) -> None:
        self.notifier.tick()
