"""Private typed control endpoint, co-located with the WebSocket gateway.

No shell, Docker socket or free-form console is exposed. Native requests and
receipts live in a dedicated shared directory and are consumed on the engine
thread. This module uses only stdlib so the bridge image stays independent of
the public API process.
"""
from __future__ import annotations

import asyncio
import hmac
import hashlib
import json
import os
import re
import threading
import time
import tomllib
import uuid
from pathlib import Path

CONFIG_KEYS = {"name", "max_players", "frag_limit", "time_limit_min", "grenades", "health_regeneration", "maps"}
CONFIG_FIELDS = {"server_id", "server_instance_id", "request_id", "desired_revision", "config", "restart_required", "restart_required_fields", "payload_hash"}
MOD_FIELDS = {"server_id", "server_instance_id", "request_id", "action_id", "connection_id", "slot", "action", "reason", "duration_seconds"}


class ControlError(Exception):
    def __init__(self, status, message):
        self.status, self.message = status, message


def validate_config(config):
    if not isinstance(config, dict) or set(config) != CONFIG_KEYS:
        raise ControlError(422, "Closed config schema required")
    name = config["name"]
    if not isinstance(name, str) or not 1 <= len(name) <= 64 or any(ord(c) < 32 for c in name):
        raise ControlError(422, "Invalid server name")
    for key, low, high in (("max_players", 1, 7), ("frag_limit", 1, 1000), ("time_limit_min", 1, 120), ("grenades", 0, 9)):
        if type(config[key]) is not int or not low <= config[key] <= high:
            raise ControlError(422, "Invalid config value")
    if type(config["health_regeneration"]) is not bool:
        raise ControlError(422, "Invalid regen value")
    if not isinstance(config["maps"], list) or not 1 <= len(config["maps"]) <= 16 or any(x not in ("veblensk", "cemetery") for x in config["maps"]):
        raise ControlError(422, "Invalid rotation")


class NativeControlChannel:
    def __init__(self, directory, server_id, instance_id, native_config, timeout=3.0):
        self.directory = Path(directory)
        self.server_id, self.instance_id = server_id, instance_id
        self.native_config = Path(native_config)
        self.timeout = timeout
        self._lock = threading.Lock()
        self._pending_ack = None

    def read_receipt(self):
        path = self.directory / "config-ack.toml"
        if not path.exists() or path.is_symlink() or path.stat().st_size > 32768:
            return None
        with path.open("rb") as f:
            result = tomllib.load(f)
        if result.get("instance_id") != self.instance_id:
            return None
        return result

    def apply(self, command):
        validate_config(command.get("config"))
        request_id = command.get("request_id", "")
        revision = command.get("desired_revision")
        if not isinstance(request_id, str) or not re.fullmatch(r"[A-Za-z0-9_-]{8,64}", request_id) or type(revision) is not int or revision < 1:
            raise ControlError(422, "Invalid request identity")
        payload_hash = hashlib.sha256(json.dumps({'revision': revision, 'config': command['config']}, sort_keys=True, separators=(',', ':'), ensure_ascii=False).encode()).hexdigest()
        if command.get('payload_hash') != payload_hash:
            raise ControlError(422, 'Config digest mismatch')
        if not self._lock.acquire(blocking=False):
            raise ControlError(503, "Another native operation is pending")
        try:
            receipt = self.read_receipt()
            if receipt and receipt.get("request_id") == request_id and receipt.get("revision") == revision:
                if receipt.get('payload_hash') != payload_hash:
                    raise ControlError(409, 'Config request identity was reused with different values')
                return {"status": receipt["status"], "request_id": request_id, "desired_revision": revision}
            if receipt and receipt.get("status") == "desired":
                raise ControlError(409, "Native revision is pending")
            self.directory.mkdir(mode=0o750, parents=True, exist_ok=True)
            if self.directory.is_symlink():
                raise ControlError(503, "Unsafe native control directory")
            # Preserve private native settings; never take password/path/motd from HTTP.
            with self.native_config.open("rb") as f:
                original = tomllib.load(f)
            config = command["config"]
            document = {
                "control_request_id": request_id, "control_revision": revision,
                "control_server_id": self.server_id, "control_instance_id": self.instance_id,
                "control_payload_hash": payload_hash,
                "name": config["name"], "max_players": config["max_players"],
                "frag_limit": config["frag_limit"], "time_limit": config["time_limit_min"],
                "grenades": config["grenades"], "health_regeneration": config["health_regeneration"],
                "maps": config["maps"],
            }
            for key in ("password", "motd", "bans_file"):
                if key in original:
                    document[key] = original[key]
            def scalar(value):
                if isinstance(value, bool):
                    return "true" if value else "false"
                return json.dumps(value, ensure_ascii=False)
            raw = "".join(f"{key} = {scalar(value)}\n" for key, value in document.items())
            tmp = self.directory / (".request-" + uuid.uuid4().hex)
            try:
                with tmp.open("x", encoding="utf-8") as file:
                    file.write(raw)
                    file.flush()
                    os.fsync(file.fileno())
                os.chmod(tmp, 0o640)
                os.replace(tmp, self.directory / "config-request.toml")
            finally:
                tmp.unlink(missing_ok=True)
            deadline = time.monotonic() + self.timeout
            while time.monotonic() < deadline:
                receipt = self.read_receipt()
                if receipt and receipt.get("request_id") == request_id and receipt.get("revision") == revision:
                    if receipt.get('payload_hash') != payload_hash:
                        raise ControlError(409, 'Native receipt digest mismatch')
                    if receipt.get("status") not in ("applied", "desired"):
                        raise ControlError(503, "Native rejected config")
                    return {"status": receipt["status"], "request_id": request_id, "desired_revision": revision}
                time.sleep(0.025)
            raise ControlError(503, "Native acknowledgement timed out")
        finally:
            self._lock.release()


class GatewayControlServer:
    def __init__(self, auth_manager, secret, native_channel, coop_auth_manager=None):
        if len(secret.encode()) < 32:
            raise ValueError("Control endpoint requires a separate 32-byte secret")
        self.auth = auth_manager
        self.secret = secret
        self.native_channel = native_channel
        self.coop_auth = coop_auth_manager
        self._last_ack = None
        self._last_match = None

    async def handle(self, reader, writer):
        status, response = 503, {"error": "Control failure"}
        try:
            headers = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), 3)
            if len(headers) > 8192:
                raise ControlError(413, "Headers too large")
            lines = headers.decode("ascii").split("\r\n")
            method, path, version = lines[0].split(" ")
            parsed = {}
            for line in lines[1:]:
                if not line:
                    continue
                key, value = line.split(":", 1)
                key = key.lower()
                if key in parsed:
                    raise ControlError(400, "Duplicate header")
                parsed[key] = value.strip()
            if not hmac.compare_digest(parsed.get("authorization", ""), "Bearer " + self.secret):
                raise ControlError(401, "Unauthorized")
            if method != "POST" or version != "HTTP/1.1" or path not in ("/control/v1/config", "/control/v1/moderation"):
                raise ControlError(404, "Unknown operation")
            if "transfer-encoding" in parsed or parsed.get("content-type", "").split(";")[0] != "application/json":
                raise ControlError(400, "Expected bounded JSON body")
            length = int(parsed.get("content-length", "0"))
            if not 0 < length <= 32768:
                raise ControlError(413, "Body too large")
            command = json.loads(await asyncio.wait_for(reader.readexactly(length), 3))
            if not isinstance(command, dict):
                raise ControlError(422, "Object required")
            expected = CONFIG_FIELDS if path.endswith("/config") else MOD_FIELDS
            if set(command) != expected:
                raise ControlError(422, "Closed operation schema required")
            if path.endswith("/config"):
                if command["server_id"] != self.auth.server_id or command["server_instance_id"] != self.auth.server_instance_id:
                    raise ControlError(409, "Server instance mismatch")
                if self.native_channel is None:
                    raise ControlError(503, "Native control is unavailable")
                response = await asyncio.to_thread(self.native_channel.apply, command)
            else:
                manager = next((manager for manager in (self.auth, self.coop_auth)
                    if manager and command["server_id"] == manager.server_id), None)
                if manager is None:
                    raise ControlError(409, "Server instance mismatch")
                if command["action"] not in ("kick", "ban") or type(command["slot"]) is not int or type(command["connection_id"]) is not int:
                    raise ControlError(422, "Invalid moderation")
                applied = await manager.moderate_connection(
                    command["server_instance_id"], command["connection_id"], command["slot"], command["action"])
                if not applied:
                    raise ControlError(409, "Participant no longer active")
                response = {"status": "applied", "action_id": command["action_id"]}
            status = 200
        except ControlError as error:
            status, response = error.status, {"error": error.message}
        except (ValueError, KeyError, UnicodeError, asyncio.IncompleteReadError, asyncio.LimitOverrunError):
            status, response = 400, {"error": "Malformed control request"}
        except (OSError, TimeoutError):
            pass
        finally:
            body = json.dumps(response).encode()
            writer.write(f"HTTP/1.1 {status} Response\r\nContent-Type: application/json\r\nContent-Length: {len(body)}\r\nConnection: close\r\n\r\n".encode() + body)
            try:
                await writer.drain()
            finally:
                writer.close()
                await writer.wait_closed()

    async def reconcile(self):
        """Deliver late native acks/events outside the engine tick, retrying errors."""
        while True:
            try:
                if self.native_channel:
                    ack = await asyncio.to_thread(self.native_channel.read_receipt)
                    if ack and ack.get("status") == "applied":
                        key = (ack.get("request_id"), ack.get("revision"))
                        if key != self._last_ack:
                            status, _ = await asyncio.to_thread(self.auth._post_service_json_sync,
                                "/api/v1/service/servers/" + self.auth.server_id + "/config/ack",
                                {"server_instance_id": self.auth.server_instance_id, "revision": ack["revision"],
                                 "status": "applied", "effective_config": ack["effective_config"],
                                 "restart_required": False, "restart_required_fields": []})
                            if status == 200:
                                self._last_ack = key
                    for match_path in list(self.native_channel.directory.glob("match-finished-*.toml"))[:50]:
                        try:
                            if match_path.is_symlink() or match_path.stat().st_size > 32768:
                                continue
                            with match_path.open("rb") as file:
                                event = tomllib.load(file)
                            if event.get("instance_id") != self.auth.server_instance_id:
                                continue
                            key = event.get("match_id")
                            if not key:
                                continue
                            data = {"match_seq": int(key), "mode": "tdm", "map": event["map"],
                                    "reason": event["reason"], "winner": event["winner"],
                                    "score_a": event["score_a"], "score_b": event["score_b"], "participants": []}
                            if await self.auth.emit_event("match.finished", data, key="match:" + str(key), visibility="public"):
                                match_path.unlink(missing_ok=True)
                        except (OSError, ValueError, KeyError):
                            continue
            except (OSError, ValueError, KeyError):
                pass
            await asyncio.sleep(1)
