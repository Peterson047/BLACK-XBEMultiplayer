"""Typed Control Agent Adapter (`Control Plane <-> mp_server`).

Communicates only typed JSON operations (`apply_config`, `moderate_participant`).
Never exposes a raw shell, free-form console command, or Docker socket.
When `available=False`, synchronously raises `503 CONTROL_AGENT_UNAVAILABLE`
so `PATCH /api/v1/admin/servers/{server_id}/config` rolls back without
incrementing `desired_revision`.
"""
from __future__ import annotations

import time
import hashlib
import json
import urllib.error
import urllib.request
from urllib.parse import urlsplit
from typing import Any, Dict, List

from .models import ApiError


class ControlAgentAdapter:
    def __init__(self, *, available: bool = False, auto_ack_config: bool = False, auto_ack_moderation: bool = True) -> None:
        self.available = available
        self.auto_ack_config = auto_ack_config
        self.auto_ack_moderation = auto_ack_moderation
        self.dispatched_commands: List[Dict[str, Any]] = []

    def apply_config(
        self,
        *,
        server_id: str,
        request_id: str,
        desired_revision: int,
        config: Dict[str, Any],
        restart_required: bool,
        restart_required_fields: List[str],
    ) -> Dict[str, Any]:
        if not self.available:
            raise ApiError(
                status_code=503,
                code="CONTROL_AGENT_UNAVAILABLE",
                message="Typed Control Agent for target server is unreachable.",
                headers={"Retry-After": "5"},
            )
        cmd = {
            "op": "apply_config",
            "server_id": server_id,
            "request_id": request_id,
            "desired_revision": desired_revision,
            "config": dict(config),
            "restart_required": restart_required,
            "restart_required_fields": list(restart_required_fields),
            "ts": int(time.time()),
        }
        self.dispatched_commands.append(cmd)
        return {
            "op": "config_ack",
            "request_id": request_id,
            "desired_revision": desired_revision,
            "status": "applied" if self.auto_ack_config else "desired",
        }

    def moderate_participant(
        self,
        *,
        server_id: str,
        action_id: str,
        request_id: str,
        server_instance_id: str,
        connection_id: int,
        slot: int,
        action: str,
        reason: str,
        duration_seconds: int,
    ) -> Dict[str, Any]:
        if not self.available:
            raise ApiError(
                status_code=503,
                code="CONTROL_AGENT_UNAVAILABLE",
                message="Typed Control Agent for target server is unreachable.",
                headers={"Retry-After": "5"},
            )
        cmd = {
            "op": "moderate_participant",
            "server_id": server_id,
            "action_id": action_id,
            "request_id": request_id,
            "server_instance_id": server_instance_id,
            "connection_id": connection_id,
            "slot": slot,
            "action": action,
            "reason": reason,
            "duration_seconds": duration_seconds,
            "ts": int(time.time()),
        }
        self.dispatched_commands.append(cmd)
        return {
            "op": "moderation_ack",
            "action_id": action_id,
            "status": "applied" if self.auto_ack_moderation else "pending",
        }


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


class HttpControlAgentAdapter:
    """Production adapter to the fixed internal gateway; never simulates an ack."""

    def __init__(self, base_url: str, secret: str, server_id: str, instance_id: str,
                 timeout_seconds: float = 5.0, coop_server_id: str = '') -> None:
        parsed = urlsplit(base_url)
        if (parsed.scheme not in ("http", "https") or not parsed.hostname or
                parsed.username or parsed.password or parsed.query or parsed.fragment or
                parsed.path not in ("", "/") or len(secret.encode()) < 32):
            raise ValueError("Invalid internal control-agent configuration")
        self.base_url = base_url.rstrip("/")
        self.secret, self.server_id, self.instance_id = secret, server_id, instance_id
        self.coop_server_id = coop_server_id
        self.timeout_seconds = timeout_seconds
        self._opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), _NoRedirect())

    def _post(self, operation: str, command: Dict[str, Any]) -> Dict[str, Any]:
        is_coop = bool(self.coop_server_id and command.get("server_id") == self.coop_server_id)
        if command.get("server_id") != self.server_id and not (is_coop and operation == "moderation"):
            raise ApiError(403, "SERVER_SCOPE_DENIED", "Control Agent server mismatch.")
        command["server_instance_id"] = command.get("server_instance_id", self.instance_id)
        if not is_coop and command["server_instance_id"] != self.instance_id:
            raise ApiError(409, "PARTICIPANT_NOT_ACTIVE", "Control Agent instance mismatch.")
        if operation == 'config':
            content = {'revision': command['desired_revision'], 'config': command['config']}
            command['payload_hash'] = hashlib.sha256(json.dumps(content, sort_keys=True, separators=(',', ':'), ensure_ascii=False).encode()).hexdigest()
        req = urllib.request.Request(
            self.base_url + "/control/v1/" + operation,
            data=json.dumps(command, separators=(",", ":")).encode(), method="POST",
            headers={"Content-Type": "application/json", "Authorization": "Bearer " + self.secret},
        )
        try:
            with self._opener.open(req, timeout=self.timeout_seconds) as response:
                body = response.read(32769)
                if len(body) > 32768:
                    raise ValueError("Oversized control response")
                result = json.loads(body)
                if not isinstance(result, dict) or result.get("status") not in ("applied", "desired", "pending"):
                    raise ValueError("Invalid control acknowledgement")
                if operation == 'config' and (result.get('request_id') != command['request_id'] or result.get('desired_revision') != command['desired_revision']):
                    raise ValueError('Uncorrelated native acknowledgement')
                if operation == 'moderation' and result.get('action_id') != command['action_id']:
                    raise ValueError('Uncorrelated moderation acknowledgement')
                return result
        except urllib.error.HTTPError as exc:
            if exc.code == 409:
                raise ApiError(409, "PARTICIPANT_NOT_ACTIVE", "Control target is no longer active.") from exc
            raise ApiError(503, "CONTROL_AGENT_UNAVAILABLE", "Control Agent rejected or failed the operation.",
                           headers={"Retry-After": "5"}) from exc
        except (OSError, ValueError) as exc:
            raise ApiError(503, "CONTROL_AGENT_UNAVAILABLE", "Control Agent did not acknowledge the operation.",
                           headers={"Retry-After": "5"}) from exc

    def apply_config(self, **command) -> Dict[str, Any]:
        return self._post("config", command)

    def moderate_participant(self, **command) -> Dict[str, Any]:
        return self._post("moderation", command)
