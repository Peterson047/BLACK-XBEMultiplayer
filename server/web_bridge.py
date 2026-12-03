#!/usr/bin/env python3
"""Fixed-upstream WebSocket ↔ UDP gateway for native BLACK hosts, and the
campaign co-op's relay.

/black (black-udp-v1): each accepted browser gets its own connected UDP socket
to the fixed native server, preserving native peer identity.

/coop (black-coop-v1): rooms between browsers. A browser cannot open a UDP port,
so the co-op's host is a page too: it creates a room and gets its code, and
joining pages name the code. Each binary frame is one game datagram after a
4-byte little-endian peer id - the target's from the host, rewritten to the
sender's on the way to it; a joiner can only reach the host (peer 1). Text
frames are the relay's JSON words: {"type":"room"}, {"type":"peer"},
{"type":"error"}. A room ends with its host.

Phase F4 (`--require-auth`, default True):
- `/black` requires a first-frame binary `BKAU` (`0x424B4155`) handshake with a
  single-use HMAC-SHA256 join ticket (`BLACK-JOIN-TICKET-V1`), replying with a
  48-byte `BKAR` (`0x424B4152`) acknowledgement, overwriting `PacketJoinRequest`
  `player_name` bytes `12..44` with the verified ticket nickname, and binding
  `(server_instance_id, connection_id, slot)` upon `PacketJoinAck`.
- `/coop` requires a first-frame JSON `{"type":"auth","ticket":...}` message
  (forbidding `?room=`, `?role=`, `?build=` query string parameters).
- Legacy local test mode remains selectable via `--no-require-auth`
  (`BLACK_BRIDGE_REQUIRE_AUTH=0`).

No ISO, executable or game assets pass through this service.
"""
import argparse
import asyncio
import base64
from datetime import datetime, timezone
import hashlib
import hmac
import ipaddress
import json
import logging
import os
import secrets
import socket
import ssl
import struct
import time
import uuid
from pathlib import Path
import urllib.error
import urllib.request
from urllib.parse import urlsplit
from websockets.asyncio.server import serve
from websockets.exceptions import ConnectionClosed
from websockets.protocol import State as WebSocketState
try:
    from .control_runtime import GatewayControlServer, NativeControlChannel
except ImportError:  # direct script execution in the bridge container
    from control_runtime import GatewayControlServer, NativeControlChannel

MAGIC = 0x424C4143
BKAU_MAGIC = 0x424B4155  # 'BKAU' client -> gateway first frame
BKAR_MAGIC = 0x424B4152  # 'BKAR' gateway -> client 48-byte ack
MSG_JOIN_REQUEST = 2
MSG_JOIN_ACK = 3
MAX_PACKET = 2048  # Native NetworkManager's receive buffer.
# Per-browser flood guard: a native client sends well under this; a page that
# exceeds it is closed instead of being relayed into the game server.
RATE_PACKETS = 400.0      # sustained packets per second
RATE_BURST = 800.0        # short bursts (level loads, reconnects)
JOIN_RATE_PER_SEC = 2.0
JOIN_RATE_BURST = 4.0

BKAR_OK = 0
BKAR_INVALID_FRAME = 1
BKAR_INVALID_TOKEN = 2
BKAR_EXPIRED = 3
BKAR_REPLAYED = 4
BKAR_INSTANCE_MISMATCH = 5
BKAR_RATE_LIMITED = 6
BKAR_AUTH_UNAVAILABLE = 7

COOP_PEERS = 8              # the mod's kMaxPlayers
COOP_MAGIC = 0x4F434B42     # 'BKCO', the co-op's own datagrams (src/game/seamless/coop.cpp kMagic)
COOP_ROOMS = 256
COOP_CODE = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789'  # no 0/O, 1/I: read aloud and typed
COOP_HOST = 1
COOP_BUILD_MAX = 128


class _NoServiceRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None
# Each peer has its own outgoing queue, so a peer that stops reading only loses
# its own frames (as a datagram is lost) and never stalls the room's other
# peers. One that keeps it full this many frames in a row is closed.
COOP_QUEUE = 256
COOP_DROPS_CLOSE = 2048

TICKET_TYP = 'BLACK-JOIN-TICKET-V1'
TICKET_ALG = 'HS256'
CLOCK_SKEW_SECONDS = 5


def valid_packet(data):
    return isinstance(data, bytes) and 12 <= len(data) <= MAX_PACKET and struct.unpack_from('<I', data)[0] == MAGIC


def pack_bkar(status, connection_id=0, public_id=''):
    pub_bytes = str(public_id or '').encode('ascii', errors='ignore')[:31]
    pub_padded = pub_bytes.ljust(32, b'\x00')
    return struct.pack('<IBBHQ32s', BKAR_MAGIC, status & 0xFF, 0, 0, connection_id & 0xFFFFFFFFFFFFFFFF, pub_padded)


def parse_bkau(frame):
    if not isinstance(frame, bytes) or len(frame) < 8 or len(frame) > MAX_PACKET:
        return None
    magic, version, ticket_len = struct.unpack_from('<IHH', frame, 0)
    if magic != BKAU_MAGIC or version != 1:
        return None
    if not (1 <= ticket_len <= 1536) or len(frame) != 8 + ticket_len:
        return None
    try:
        return frame[8:8 + ticket_len].decode('utf-8')
    except UnicodeDecodeError:
        return None


def rewrite_join_request_nickname(packet, verified_nickname):
    """Overwrite PacketJoinRequest.player_name (bytes 12..44) with verified nickname."""
    if len(packet) < 44:
        return packet
    msg_type = packet[4]
    if msg_type != MSG_JOIN_REQUEST:
        return packet
    nick_bytes = str(verified_nickname or 'Operator').encode('utf-8')[:31]
    # Ensure valid UTF-8 boundary after slice
    while nick_bytes:
        try:
            nick_bytes.decode('utf-8')
            break
        except UnicodeDecodeError:
            nick_bytes = nick_bytes[:-1]
    name_field = nick_bytes.ljust(32, b'\x00')
    return packet[:12] + name_field + packet[44:]


def extract_join_ack_slot(packet):
    """Inspect native PacketJoinAck (MsgType=3). Returns assigned slot > 0 when accepted."""
    if not isinstance(packet, bytes) or len(packet) < 46:
        return None
    magic, msg_type = struct.unpack_from('<IB', packet, 0)
    if magic != MAGIC or msg_type != MSG_JOIN_ACK:
        return None
    assigned_id = packet[12]
    reject = packet[49] if len(packet) >= 50 else 0
    if reject == 0 and 0 < assigned_id < 8:
        return int(assigned_id)
    return None


def _b64url_decode(segment):
    if not segment or any(c not in 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_' for c in segment):
        raise ValueError('Invalid base64url')
    pad = '=' * ((4 - (len(segment) % 4)) % 4)
    return base64.urlsafe_b64decode((segment + pad).encode('ascii'))


class BridgeAuthManager:
    """Stdlib-only Join Ticket verifier + Control Plane service consumer."""

    def __init__(
        self,
        *,
        require_auth=True,
        ticket_secret='',
        server_id='',
        server_instance_id='',
        control_plane_url='',
        service_secret='',
        issuer='black-control-plane',
        audience='black-bridge-v1',
        event_directory=None,
    ):
        self.require_auth = bool(require_auth)
        self.ticket_secret = ticket_secret or ''
        self.server_id = server_id or ''
        self.server_instance_id = server_instance_id or ''
        self.control_plane_url = (control_plane_url or '').rstrip('/')
        self.service_secret = service_secret or ''
        self.issuer = issuer
        self.audience = audience
        # Monotonic across ordinary process restarts, yet exactly representable in JS.
        self._next_conn_id = int(time.time() * 1000) * 1024
        self._consumed_jtis = {}  # jti -> exp_ts
        self.active_bindings = {}  # connection_id -> dict
        self.active_connections = {}
        self.event_directory = Path(event_directory) if event_directory else None
        self._service_opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), _NoServiceRedirect())
        if self.control_plane_url:
            parsed = urlsplit(self.control_plane_url)
            if parsed.scheme not in ('http', 'https') or not parsed.hostname or parsed.username or parsed.password or parsed.query or parsed.fragment:
                raise ValueError('Invalid internal Control Plane URL')

    def allocate_connection_id(self):
        cid = self._next_conn_id
        self._next_conn_id += 1
        if cid >= 2 ** 53:
            raise RuntimeError('Connection ID range exhausted')
        return cid

    async def moderate_connection(self, instance_id, connection_id, slot, action):
        record = self.active_bindings.get(connection_id)
        connection = self.active_connections.get(connection_id)
        if (not record or connection is None or
                record['server_instance_id'] != instance_id or record['slot'] != slot):
            return False
        if getattr(connection, 'state', None) != WebSocketState.OPEN:
            return False
        # Do not call the public API synchronously here: its moderation transaction
        # is waiting for this response. The relay's finally block unbinds afterward.
        record['leave_reason'] = 'banned' if action == 'ban' else 'kicked'
        await connection.close(4003, 'Banned' if action == 'ban' else 'Kicked')
        return True

    async def emit_event(self, event_type, data, *, key, visibility='private', instance_id=None):
        try:
            return await self._emit_event(event_type, data, key=key, visibility=visibility, instance_id=instance_id)
        except (OSError, ValueError, TypeError):
            logging.error('gateway: event persistence unavailable (%s)', event_type)
            return False

    async def _emit_event(self, event_type, data, *, key, visibility, instance_id):
        if not self.control_plane_url:
            return False
        instance_id = instance_id or self.server_instance_id
        event_id = str(uuid.uuid5(uuid.NAMESPACE_URL, instance_id + ':' + key))
        envelope = {'event_id': event_id, 'event_type': event_type, 'schema_version': 1,
            'occurred_at': datetime.now(timezone.utc).isoformat(), 'server_id': self.server_id,
            'server_instance_id': instance_id, 'sequence': 0,
            'visibility': visibility, 'data': data}
        pending = None
        if self.event_directory:
            self.event_directory.mkdir(mode=0o750, parents=True, exist_ok=True)
            pending = self.event_directory / (event_id + '.json')
            if pending.exists():
                if pending.is_symlink() or pending.stat().st_size > 32768:
                    return False
                envelope = json.loads(pending.read_text())
            else:
                if sum(1 for _ in self.event_directory.glob('*.json')) >= 4096:
                    return False
                temporary = self.event_directory / ('.' + uuid.uuid4().hex)
                with temporary.open('x') as file:
                    json.dump(envelope, file)
                    file.flush()
                    os.fsync(file.fileno())
                os.chmod(temporary, 0o640)
                os.replace(temporary, pending)
        status, _ = await asyncio.to_thread(self._post_service_json_sync, '/api/v1/service/events', envelope)
        if status in (200, 201):
            if pending:
                pending.unlink(missing_ok=True)
            return True
        return False

    async def flush_events(self):
        if not self.event_directory or not self.event_directory.exists():
            return
        for path in list(self.event_directory.glob('*.json'))[:50]:
            if path.is_symlink() or path.stat().st_size > 32768:
                continue
            try:
                envelope = json.loads(path.read_text())
                if envelope.get('operation') == 'close-room':
                    if envelope.get('parent_relay_instance_id') != self.server_instance_id:
                        continue
                    child = str(uuid.UUID(envelope['room_instance_id']))
                    status, _ = await asyncio.to_thread(self._post_service_json_sync,
                        '/api/v1/service/rooms/close', {'parent_relay_instance_id': self.server_instance_id,
                        'room_instance_id': child, 'reason': 'room_closed'})
                    if status == 200:
                        path.unlink(missing_ok=True)
                    continue
                if envelope.get('server_id') != self.server_id:
                    continue
                uuid.UUID(envelope.get('server_instance_id', ''))
                status, _ = await asyncio.to_thread(self._post_service_json_sync, '/api/v1/service/events', envelope)
                if status in (200, 201):
                    path.unlink(missing_ok=True)
            except (OSError, ValueError, KeyError, TypeError):
                continue

    def _prune_local_jtis(self, now_ts):
        expired = [k for k, exp in self._consumed_jtis.items() if exp + 300 < now_ts]
        for k in expired:
            self._consumed_jtis.pop(k, None)

    def verify_ticket(self, ticket, expected_mode):
        """Return (status_code, error_string_code, payload_or_None)."""
        if not self.ticket_secret or len(self.ticket_secret.encode('utf-8')) < 32:
            return BKAR_AUTH_UNAVAILABLE, 'AUTH_UNAVAILABLE', None
        if not isinstance(ticket, str) or ticket.count('.') != 2 or len(ticket) > 1536:
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None
        h_b64, p_b64, s_b64 = ticket.split('.')
        try:
            actual_sig = _b64url_decode(s_b64)
        except Exception:
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None
        signing_input = f'{h_b64}.{p_b64}'.encode('ascii')
        expected_sig = hmac.new(self.ticket_secret.encode('utf-8'), signing_input, hashlib.sha256).digest()
        if not hmac.compare_digest(actual_sig, expected_sig):
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None

        try:
            header = json.loads(_b64url_decode(h_b64).decode('utf-8'))
            payload = json.loads(_b64url_decode(p_b64).decode('utf-8'))
        except Exception:
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None

        if not isinstance(header, dict) or header.get('alg') != TICKET_ALG or header.get('typ') != TICKET_TYP:
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None
        if not isinstance(payload, dict):
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None

        req = {
            'iss', 'aud', 'jti', 'sub', 'public_id', 'nickname',
            'server_id', 'server_instance_id', 'mode', 'room_action', 'iat', 'exp',
        }
        if not req.issubset(payload.keys()):
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None
        if payload.get('iss') != self.issuer or payload.get('aud') != self.audience:
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None

        try:
            iat = int(payload['iat'])
            exp = int(payload['exp'])
        except (TypeError, ValueError):
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None
        if exp <= iat or (exp - iat) > 120:
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None

        now = int(time.time())
        if now > exp + CLOCK_SKEW_SECONDS:
            return BKAR_EXPIRED, 'EXPIRED', None
        if iat > now + CLOCK_SKEW_SECONDS:
            return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None

        if payload.get('mode') != expected_mode:
            return BKAR_INSTANCE_MISMATCH, 'INSTANCE_MISMATCH', None
        if self.server_id and payload.get('server_id') != self.server_id:
            return BKAR_INSTANCE_MISMATCH, 'INSTANCE_MISMATCH', None
        if self.server_instance_id and str(payload.get('server_instance_id')) != str(self.server_instance_id):
            return BKAR_INSTANCE_MISMATCH, 'INSTANCE_MISMATCH', None

        jti = str(payload['jti'])
        self._prune_local_jtis(now)
        if jti in self._consumed_jtis:
            return BKAR_REPLAYED, 'REPLAYED', None

        return BKAR_OK, 'OK', payload

    def _post_service_json_sync(self, path, body_dict, server_id_override=None):
        url = f'{self.control_plane_url}{path}'
        raw = json.dumps(body_dict).encode('utf-8')
        sid = server_id_override or self.server_id
        req = urllib.request.Request(
            url,
            data=raw,
            method='POST',
            headers={
                'Content-Type': 'application/json',
                'X-Server-Id': sid,
                'Authorization': f'Bearer {self.service_secret}',
            },
        )
        try:
            with self._service_opener.open(req, timeout=8.0) as resp:
                data = resp.read(32769)
                if len(data) > 32768:
                    return 503, {'error': {'code': 'AUTH_UNAVAILABLE'}}
                return resp.status, json.loads(data.decode('utf-8'))
        except urllib.error.HTTPError as exc:
            try:
                err_body = json.loads(exc.read(32769).decode('utf-8'))
            except Exception:
                err_body = {}
            return exc.code, err_body
        except Exception:
            return 503, {'error': {'code': 'AUTH_UNAVAILABLE'}}

    async def verify_and_consume(self, ticket, expected_mode):
        status, code, payload = self.verify_ticket(ticket, expected_mode)
        if status != BKAR_OK or payload is None:
            return status, code, None

        jti = str(payload['jti'])
        exp = int(payload['exp'])
        exp_iso = datetime.fromtimestamp(exp, tz=timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')

        if self.control_plane_url:
            http_status, resp_body = await asyncio.to_thread(
                self._post_service_json_sync,
                '/api/v1/service/tickets/consume',
                {
                    'jti': jti,
                    'server_instance_id': str(payload['server_instance_id']),
                    'player_id': str(payload['sub']),
                    'expires_at': exp_iso,
                },
                str(payload['server_id']),
            )
            if http_status == 409:
                return BKAR_REPLAYED, 'REPLAYED', None
            if http_status in (401, 403, 404, 422):
                return BKAR_INVALID_TOKEN, 'INVALID_TOKEN', None
            if http_status != 200:
                return BKAR_AUTH_UNAVAILABLE, 'AUTH_UNAVAILABLE', None

        if jti in self._consumed_jtis:
            return BKAR_REPLAYED, 'REPLAYED', None
        self._consumed_jtis[jti] = exp
        return BKAR_OK, 'OK', payload

    async def register_room(self, room_instance_id):
        if not self.control_plane_url:
            return False
        status, _ = await asyncio.to_thread(self._post_service_json_sync,
            '/api/v1/service/rooms/register', {'parent_relay_instance_id': self.server_instance_id,
            'room_instance_id': room_instance_id})
        return status == 200

    async def close_room(self, room_instance_id):
        if not self.control_plane_url:
            return False
        status, _ = await asyncio.to_thread(self._post_service_json_sync,
            '/api/v1/service/rooms/close', {'parent_relay_instance_id': self.server_instance_id,
            'room_instance_id': room_instance_id, 'reason': 'room_closed'})
        if status != 200 and self.event_directory:
            self.event_directory.mkdir(mode=0o750, parents=True, exist_ok=True)
            path = self.event_directory / (str(uuid.UUID(room_instance_id)) + '.close.json')
            if not path.is_symlink():
                temporary = self.event_directory / ('.' + uuid.uuid4().hex)
                try:
                    with temporary.open('x') as file:
                        json.dump({'operation': 'close-room', 'parent_relay_instance_id': self.server_instance_id,
                                   'room_instance_id': room_instance_id}, file)
                        file.flush(); os.fsync(file.fileno())
                    os.chmod(temporary, 0o640)
                    os.replace(temporary, path)
                except OSError:
                    logging.error('gateway: room cleanup persistence unavailable')
                finally:
                    temporary.unlink(missing_ok=True)
        return status == 200

    def make_binding_record(self, payload, connection_id, slot, binding_instance_id=None):
        return {
            'server_id': str(payload['server_id']),
            'server_instance_id': binding_instance_id or str(payload['server_instance_id']),
            'connection_id': int(connection_id),
            'slot': int(slot),
            'player_id': str(payload['sub']),
            'public_id': str(payload['public_id']),
            'nickname': str(payload['nickname']),
            'ticket_jti': str(payload['jti']),
            'joined_at': time.monotonic(),
        }

    async def register_local_binding(self, payload, connection_id, slot, binding_instance_id=None):
        record = self.make_binding_record(payload, connection_id, slot, binding_instance_id)
        # Close any stale binding occupying the same (server_instance_id, slot)
        stale_cids = [
            cid for cid, b in self.active_bindings.items()
            if b['server_instance_id'] == record['server_instance_id'] and b['slot'] == slot and cid != connection_id
        ]
        for cid in stale_cids:
            stale = self.active_connections.get(cid)
            self.active_bindings.pop(cid, None)
            if stale is not None:
                await stale.close(4003, 'Session replaced')
        self.active_bindings[connection_id] = record
        return record

    async def notify_bind(self, payload, connection_id, slot, binding_instance_id=None):
        record = await self.register_local_binding(payload, connection_id, slot, binding_instance_id)
        if self.control_plane_url:
            status, _ = await asyncio.to_thread(
                self._post_service_json_sync,
                '/api/v1/service/participations/bind',
                {
                    'server_instance_id': record['server_instance_id'],
                    'connection_id': record['connection_id'],
                    'slot': record['slot'],
                    'player_id': record['player_id'],
                    'public_id': record['public_id'],
                    'ticket_jti': record['ticket_jti'],
                },
                record['server_id'],
            )
            if status != 200:
                if self.active_bindings.get(connection_id) is record:
                    self.active_bindings.pop(connection_id, None)
                return False
        asyncio.create_task(self.emit_event('player.joined', {'public_id': record['public_id'],
            'nickname': record['nickname'], 'mode': payload['mode'], 'map': 'unknown',
            'connection_id': connection_id, 'slot': slot, 'rejoin': False},
            key='join:' + str(connection_id), visibility='public' if payload['mode'] == 'tdm' else 'private',
            instance_id=record['server_instance_id']))
        return True

    async def notify_unbind(self, connection_id, leave_reason='disconnect'):
        record = self.active_bindings.pop(connection_id, None)
        if not record:
            return
        leave_reason = record.get('leave_reason', leave_reason)
        if self.control_plane_url:
            await asyncio.to_thread(
                self._post_service_json_sync,
                '/api/v1/service/participations/unbind',
                {
                    'server_instance_id': record['server_instance_id'],
                    'connection_id': record['connection_id'],
                    'slot': record['slot'],
                    'leave_reason': leave_reason,
                },
                record['server_id'],
            )
        await self.emit_event('player.left', {'public_id': record['public_id'],
            'nickname': record['nickname'], 'connection_id': connection_id, 'slot': record['slot'],
            'duration_seconds': max(0, int(time.monotonic() - record.get('joined_at', time.monotonic()))),
            'reason': leave_reason}, key='leave:' + str(connection_id), visibility='private',
            instance_id=record['server_instance_id'])


class Responses(asyncio.DatagramProtocol):
    def __init__(self):
        self.queue = asyncio.Queue(maxsize=64)

    def datagram_received(self, data, address):
        if not valid_packet(data):
            return
        if self.queue.full():
            self.queue.get_nowait()  # Datagram loss is already part of the native contract.
        self.queue.put_nowait(data)


async def relay(connection, upstream, auth_mgr=None):
    require_auth = bool(auth_mgr and auth_mgr.require_auth)
    verified_payload = None
    connection_id = 0
    bound_slot = None

    if require_auth:
        try:
            first_frame = await asyncio.wait_for(connection.recv(), timeout=5.0)
        except Exception:
            return
        ticket = parse_bkau(first_frame)
        if ticket is None:
            await connection.send(pack_bkar(BKAR_INVALID_FRAME, 0, ''))
            await connection.close(1008, 'INVALID_FRAME')
            return
        status, code, payload = await auth_mgr.verify_and_consume(ticket, expected_mode='tdm')
        if status != BKAR_OK or payload is None:
            await connection.send(pack_bkar(status, 0, ''))
            close_code = 1013 if status == BKAR_AUTH_UNAVAILABLE else 1008
            await connection.close(close_code, code)
            return
        if payload.get('room_action') != 'tdm_join':
            await connection.send(pack_bkar(BKAR_INVALID_TOKEN, 0, ''))
            await connection.close(1008, 'INVALID_TOKEN')
            return
        verified_payload = payload
        connection_id = auth_mgr.allocate_connection_id()
        auth_mgr.active_connections[connection_id] = connection
        await connection.send(pack_bkar(BKAR_OK, connection_id, payload['public_id']))

    transport, responses = await asyncio.get_running_loop().create_datagram_endpoint(
        Responses, remote_addr=upstream)

    bind_tasks = set()

    async def _do_bind(slot_to_bind):
        if not await auth_mgr.notify_bind(verified_payload, connection_id, slot_to_bind):
            await connection.close(1013, 'AUTH_UNAVAILABLE')

    async def to_browser():
        nonlocal bound_slot
        while True:
            pkt = await responses.queue.get()
            await connection.send(pkt)
            if require_auth and verified_payload is not None:
                ack_slot = extract_join_ack_slot(pkt)
                if ack_slot is not None and bound_slot != ack_slot:
                    bound_slot = ack_slot
                    task = asyncio.create_task(_do_bind(bound_slot))
                    bind_tasks.add(task)
                    task.add_done_callback(bind_tasks.discard)

    sender = asyncio.create_task(to_browser())
    loop = asyncio.get_running_loop()
    tokens, stamp = RATE_BURST, loop.time()
    join_tokens, join_stamp = JOIN_RATE_BURST, loop.time()
    try:
        async for packet in connection:
            if not valid_packet(packet):
                await connection.close(1008, 'Invalid native packet')
                break
            now = loop.time()
            tokens = min(RATE_BURST, tokens + (now - stamp) * RATE_PACKETS)
            stamp = now
            if tokens < 1:
                logging.warning('closing flooding client %s', connection.remote_address)
                await connection.close(1008, 'Packet rate exceeded')
                break
            tokens -= 1

            if packet[4] == MSG_JOIN_REQUEST:
                join_tokens = min(JOIN_RATE_BURST, join_tokens + (now - join_stamp) * JOIN_RATE_PER_SEC)
                join_stamp = now
                if join_tokens < 1:
                    await connection.close(1008, 'JoinRequest rate exceeded')
                    break
                join_tokens -= 1
                if require_auth and verified_payload is not None:
                    packet = rewrite_join_request_nickname(packet, verified_payload['nickname'])

            transport.sendto(packet)
    except ConnectionClosed:
        pass
    finally:
        sender.cancel()
        await asyncio.gather(sender, return_exceptions=True)
        transport.close()
        if bind_tasks:
            await asyncio.gather(*bind_tasks, return_exceptions=True)
        if require_auth and connection_id > 0:
            auth_mgr.active_connections.pop(connection_id, None)
            await auth_mgr.notify_unbind(connection_id, leave_reason='disconnect')


class CoopPeer:
    """A room's member: its connection and the writer that alone sends to it."""

    def __init__(self, connection, public_id=''):
        self.connection = connection
        self.public_id = public_id
        self.connection_id = 0
        self.slot = None
        self.queue = asyncio.Queue(maxsize=COOP_QUEUE)
        self.drops = 0
        self.writer = asyncio.create_task(self.write())

    async def write(self):
        try:
            while True:
                item = await self.queue.get()
                if isinstance(item, tuple):  # ('close', code, reason): after what was queued before it
                    await self.connection.close(item[1], item[2])
                    return
                await self.connection.send(item)
        except ConnectionClosed:
            pass

    def send(self, message):
        """Queue a frame or a word; never waits. False: dropped, the peer is not reading."""
        try:
            self.queue.put_nowait(message)
            self.drops = 0
            return True
        except asyncio.QueueFull:
            self.drops += 1
            if self.drops == COOP_DROPS_CLOSE:
                logging.warning('coop: closing a peer that stopped reading')
                self.writer.cancel()
                asyncio.ensure_future(self.connection.close(1008, 'Not reading'))
            return False

    def close(self, code, reason):
        try:
            self.queue.put_nowait(('close', code, reason))
        except asyncio.QueueFull:
            self.writer.cancel()
            asyncio.ensure_future(self.connection.close(code, reason))

    async def stop(self):
        self.writer.cancel()
        await asyncio.gather(self.writer, return_exceptions=True)


class CoopRoom:
    def __init__(self, code, build, host, visibility='private'):
        self.code, self.build = code, build
        self.visibility = visibility
        self.room_id = str(uuid.uuid4())
        self.instance_id = str(uuid.uuid4())
        self.peers = {COOP_HOST: host}  # peer id -> CoopPeer
        self.next_id = COOP_HOST + 1
        self.ready = asyncio.Event()
        self.ready_ok = True
        self.init_task = None


class CoopRelay:
    def __init__(self, auth_mgr=None):
        self.rooms = {}
        self.auth_mgr = auth_mgr

    def new_code(self):
        for _ in range(64):
            code = ''.join(secrets.choice(COOP_CODE) for _ in range(6))
            if code not in self.rooms:
                return code
        raise RuntimeError('no free room code')

    @staticmethod
    def word(member, **fields):
        return member.send(json.dumps(fields))

    async def refuse(self, connection, message, code=None, ws_code=1008):
        payload = {'type': 'error', 'message': message}
        if code:
            payload['code'] = code
        try:
            await connection.send(json.dumps(payload))
        finally:
            await connection.close(ws_code, (code or message)[:120])

    async def serve(self, connection):
        require_auth = bool(self.auth_mgr and self.auth_mgr.require_auth)
        query = connection.request.path.partition('?')[2]
        params = dict(p.partition('=')[::2] for p in query.split('&') if p)
        public_id = ''
        visibility = 'private'
        payload = None

        if require_auth:
            if any(k in params for k in ('room', 'role', 'build', 'token', 'ticket')):
                return await self.refuse(
                    connection,
                    'Query parameters are forbidden in authenticated co-op mode.',
                    code='INVALID_FRAME',
                )
            try:
                first_msg = await asyncio.wait_for(connection.recv(), timeout=5.0)
            except Exception:
                return
            if not isinstance(first_msg, str):
                return await self.refuse(connection, 'First co-op frame must be JSON auth.', code='INVALID_FRAME')
            try:
                auth_frame = json.loads(first_msg)
            except Exception:
                return await self.refuse(connection, 'Malformed JSON auth frame.', code='INVALID_FRAME')
            if not isinstance(auth_frame, dict) or auth_frame.get('type') != 'auth':
                return await self.refuse(connection, 'Expected auth frame.', code='INVALID_FRAME')
            allowed_keys = {'type', 'ticket', 'build', 'visibility'}
            if not set(auth_frame.keys()).issubset(allowed_keys):
                return await self.refuse(connection, 'Unexpected fields in auth frame.', code='INVALID_FRAME')

            build = str(auth_frame.get('build', ''))
            visibility = str(auth_frame.get('visibility', 'private'))
            if visibility not in ('private', 'public_notice'):
                return await self.refuse(connection, 'Invalid room visibility.', code='INVALID_FRAME')
            if not build or len(build) > COOP_BUILD_MAX or not all(c.isalnum() or c in '-_.' for c in build):
                return await self.refuse(connection, 'Invalid build identifier.', code='INVALID_FRAME')

            ticket = auth_frame.get('ticket', '')
            status, err_code, payload = await self.auth_mgr.verify_and_consume(ticket, expected_mode='coop')
            if status != BKAR_OK or payload is None:
                ws_code = 1013 if status == BKAR_AUTH_UNAVAILABLE else 1008
                return await self.refuse(connection, f'Authentication failed ({err_code}).', code=err_code, ws_code=ws_code)

            room_action = payload.get('room_action')
            public_id = str(payload.get('public_id', ''))
            if room_action == 'coop_host':
                role = 'host'
                requested_room = ''
            elif room_action == 'coop_join':
                role = 'join'
                requested_room = str(payload.get('room_code') or '').upper()
            else:
                return await self.refuse(connection, 'Invalid ticket room_action for co-op.', code='INVALID_TOKEN')
        else:
            role, build = params.get('role', ''), params.get('build', '')
            requested_room = params.get('room', '').upper()
            if role not in ('host', 'join') or not build or len(build) > COOP_BUILD_MAX or \
                    not all(c.isalnum() or c in '-_.' for c in build):
                return await self.refuse(connection, 'Invalid co-op request.')

        if role == 'host':
            if len(self.rooms) >= COOP_ROOMS:
                return await self.refuse(
                    connection,
                    'The relay has no room left. Try again later.',
                    code='ROOM_FULL' if require_auth else None,
                )
            mine = CoopPeer(connection, public_id=public_id)
            room = CoopRoom(self.new_code(), build, mine, visibility=visibility)
            mine.slot = 0
            self.rooms[room.code] = room
            me = COOP_HOST
            logging.info('coop: room %s created (%s)', room.code, build)
        else:
            room = self.rooms.get(requested_room)
            if not room:
                return await self.refuse(
                    connection,
                    'No co-op room with that code.',
                    code='ROOM_NOT_FOUND' if require_auth else None,
                )
            if room.build != build:
                return await self.refuse(
                    connection,
                    'That room plays another version of the game. Reload the page.',
                    code='BUILD_MISMATCH' if require_auth else None,
                )
            if len(room.peers) >= COOP_PEERS or room.next_id > 0xFFFF:
                return await self.refuse(
                    connection,
                    'That co-op room is full.',
                    code='ROOM_FULL' if require_auth else None,
                )
            me = room.next_id
            room.next_id += 1
            mine = CoopPeer(connection, public_id=public_id)
            used_slots = {peer.slot for peer in room.peers.values()}
            mine.slot = next(slot for slot in range(COOP_PEERS) if slot not in used_slots)
            room.peers[me] = mine
            logging.info('coop: room %s peer %d joined', room.code, me)

        peer_bind_task = None
        if require_auth:
            mine.connection_id = self.auth_mgr.allocate_connection_id()
            self.auth_mgr.active_connections[mine.connection_id] = connection
            await self.auth_mgr.register_local_binding(payload, mine.connection_id, mine.slot, room.instance_id)
            if me == COOP_HOST:
                self.word(mine, type='room', room=room.code, peer=me, visibility=room.visibility, public_id=public_id)

                async def _persist_host_room():
                    try:
                        if not await self.auth_mgr.register_room(room.instance_id):
                            room.ready_ok = False
                            room.ready.set()
                            self.word(mine, type='error', code='AUTH_UNAVAILABLE', message='Room registration unavailable.')
                            mine.close(1013, 'AUTH_UNAVAILABLE')
                            return
                        room.ready.set()
                        if not await self.auth_mgr.notify_bind(payload, mine.connection_id, mine.slot, room.instance_id):
                            self.word(mine, type='error', code='AUTH_UNAVAILABLE', message='Room participation unavailable.')
                            mine.close(1013, 'AUTH_UNAVAILABLE')
                            return
                        asyncio.create_task(self.auth_mgr.emit_event('room.created', {'room_id': room.room_id,
                            'host_public_id': public_id, 'build': build, 'visibility': visibility,
                            'room_code': room.code if visibility == 'public_notice' else None},
                            key='room:' + room.room_id, visibility=visibility, instance_id=room.instance_id))
                    finally:
                        room.ready.set()

                room.init_task = asyncio.create_task(_persist_host_room())
            else:
                self.word(mine, type='room', room=room.code, peer=me, public_id=public_id)

                async def _persist_joiner():
                    await room.ready.wait()
                    if not room.ready_ok or not await self.auth_mgr.notify_bind(payload, mine.connection_id, mine.slot, room.instance_id):
                        self.word(mine, type='error', code='AUTH_UNAVAILABLE', message='Room participation unavailable.')
                        mine.close(1013, 'AUTH_UNAVAILABLE')

                peer_bind_task = asyncio.create_task(_persist_joiner())
        else:
            room.ready.set()
            self.word(mine, type='room', room=room.code, peer=me)

        if me != COOP_HOST:
            self.tell_host(room, type='peer', event='join', peer=me)
        loop = asyncio.get_running_loop()
        # the host sends each of its joiners its own stream
        scale = COOP_PEERS - 1 if me == COOP_HOST else 1
        tokens, stamp = RATE_BURST * scale, loop.time()
        try:
            async for frame in connection:
                if not isinstance(frame, bytes) or len(frame) < 4 + 12 or len(frame) > 4 + MAX_PACKET or \
                        struct.unpack_from('<I', frame, 4)[0] != COOP_MAGIC:
                    await connection.close(1008, 'Invalid co-op packet')
                    break
                now = loop.time()
                tokens = min(RATE_BURST * scale, tokens + (now - stamp) * RATE_PACKETS * scale)
                stamp = now
                if tokens < 1:
                    logging.warning('coop: closing flooding peer %d of room %s', me, room.code)
                    await connection.close(1008, 'Packet rate exceeded')
                    break
                tokens -= 1
                target = struct.unpack_from('<I', frame)[0] if me == COOP_HOST else COOP_HOST
                peer = room.peers.get(target)
                if peer is None or target == me:
                    continue  # gone a moment ago: lost, as a datagram is
                peer.send(struct.pack('<I', me) + frame[4:])  # the sender's id in place of the target's
        except ConnectionClosed:
            pass
        finally:
            if peer_bind_task is not None:
                await asyncio.gather(peer_bind_task, return_exceptions=True)
            await self.leave(room, me, require_auth=require_auth)
            if require_auth:
                self.auth_mgr.active_connections.pop(mine.connection_id, None)
                await self.auth_mgr.notify_unbind(mine.connection_id)
            await mine.stop()

    def tell_host(self, room, **fields):
        host = room.peers.get(COOP_HOST)
        if host is not None:
            self.word(host, **fields)

    async def leave(self, room, me, require_auth=False):
        room.peers.pop(me, None)
        if me == COOP_HOST:
            if self.rooms.get(room.code) is room:
                del self.rooms[room.code]
            logging.info('coop: room %s closed by its host', room.code)
            for peer in list(room.peers.values()):
                if require_auth:
                    self.word(peer, type='error', code='HOST_LEFT', message='The host left the co-op room.')
                else:
                    self.word(peer, type='error', message='The host left the co-op room.')
                peer.close(1000, 'Host left')
            room.peers.clear()
            if require_auth:
                if room.init_task is not None:
                    await asyncio.gather(room.init_task, return_exceptions=True)
                await self.auth_mgr.close_room(room.instance_id)
        else:
            logging.info('coop: room %s peer %d left', room.code, me)
            self.tell_host(room, type='peer', event='leave', peer=me)


def resolve_upstream(host):
    """Resolve once at start: the upstream stays a single fixed IPv4 address."""
    try:
        return str(ipaddress.IPv4Address(host))
    except ValueError:
        return socket.gethostbyname(host)


def query_upstream_status(upstream, timeout=0.6):
    """Bounded native liveness query, accepting replies only from the fixed peer."""
    header = struct.Struct('<IBBHI')
    body = struct.Struct('<HBBB32s24s')
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.settimeout(timeout)
        sock.connect(upstream)
        sock.send(header.pack(MAGIC, 20, 255, 1, 0) + bytes(64))
        deadline = time.monotonic() + timeout
        for _ in range(4):
            sock.settimeout(max(0.001, deadline - time.monotonic()))
            data = sock.recv(512)
            if len(data) < header.size + body.size:
                continue
            magic, kind, *_ = header.unpack_from(data)
            version, players, capacity, flags, _, map_name = body.unpack_from(data, header.size)
            if magic == MAGIC and kind == 21 and version == 4 and 1 <= capacity <= 7 and players <= capacity:
                return {'status': 'online', 'current_players': players, 'max_players': capacity,
                    'map_name': map_name.split(b'\0', 1)[0].decode('utf-8', 'replace')[:64] or 'unknown'}
        raise OSError('No valid native status response')


async def run(args):
    upstream = (resolve_upstream(args.upstream), args.udp_port)
    active = 0
    auth_mgr = BridgeAuthManager(
        require_auth=args.require_auth,
        ticket_secret=args.ticket_secret,
        server_id=args.server_id,
        server_instance_id=args.server_instance_id,
        control_plane_url=args.control_plane_url,
        service_secret=args.service_secret,
        event_directory=Path(args.event_directory) / 'tdm' if args.event_directory else None,
    )
    coop_auth_mgr = BridgeAuthManager(
        require_auth=args.require_auth, ticket_secret=args.ticket_secret,
        server_id=args.coop_server_id, server_instance_id=args.coop_server_instance_id,
        control_plane_url=args.control_plane_url, service_secret=args.coop_service_secret,
        event_directory=Path(args.event_directory) / 'coop' if args.event_directory else None,
    )
    coop = CoopRelay(auth_mgr=coop_auth_mgr)
    control = None
    reconciliation = None
    if args.control_port:
        native = NativeControlChannel(args.control_directory, args.server_id,
            args.server_instance_id, args.native_config)
        control = GatewayControlServer(auth_mgr, args.control_secret, native, coop_auth_mgr)
        control_server = await asyncio.start_server(control.handle, args.control_bind,
                                                    args.control_port, limit=8192)
        reconciliation = asyncio.create_task(control.reconcile())

    async def flush_gateway_events():
        while True:
            await auth_mgr.flush_events()
            await coop_auth_mgr.flush_events()
            await asyncio.sleep(1)
    event_flusher = asyncio.create_task(flush_gateway_events())

    async def publish_heartbeats():
        while True:
            try:
                native_status = await asyncio.to_thread(query_upstream_status, upstream)
            except OSError:
                native_status = {'status': 'offline', 'current_players': 0, 'max_players': 7, 'map_name': 'unknown'}
            for manager, status in (
                (auth_mgr, native_status),
                # The relay parent has no player slots of its own: each private room
                # has its own child instance. Publish capacity per room, not fake totals.
                (coop_auth_mgr, {'status': 'online' if len(coop.rooms) < COOP_ROOMS else 'draining',
                    'current_players': 0, 'max_players': COOP_PEERS, 'map_name': 'relay'}),
            ):
                if manager.control_plane_url:
                    await asyncio.to_thread(manager._post_service_json_sync,
                        '/api/v1/service/instances/heartbeat', {'server_instance_id': manager.server_instance_id, **status})
            await asyncio.sleep(5)

    async def client(connection):
        nonlocal active
        path = connection.request.path.partition('?')[0]
        coop_path = path == '/coop' and connection.subprotocol == 'black-coop-v1'
        if not coop_path and (path != '/black' or connection.subprotocol != 'black-udp-v1'):
            await connection.close(1008, 'Unknown endpoint')
            return
        if active >= args.max_clients:
            await connection.close(1013, 'Gateway full')
            return
        active += 1
        try:
            if coop_path:
                await coop.serve(connection)
            else:
                await relay(connection, upstream, auth_mgr=auth_mgr)
        finally:
            active -= 1

    context = None
    if args.cert:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(args.cert, args.key)
    async with serve(client, args.bind, args.port, ssl=context, origins=args.origin,
                     subprotocols=['black-udp-v1', 'black-coop-v1'], compression=None, max_size=MAX_PACKET + 4,
                     max_queue=16, write_limit=65536):
        heartbeat_task = asyncio.create_task(publish_heartbeats()) if args.require_auth else None
        logging.info(
            'BLACK gateway listening on %s:%s; fixed upstream %s:%s (require_auth=%s)',
            args.bind, args.port, *upstream, args.require_auth,
        )
        try:
            await asyncio.Future()
        finally:
            if heartbeat_task:
                heartbeat_task.cancel()
                await asyncio.gather(heartbeat_task, return_exceptions=True)
            event_flusher.cancel()
            if reconciliation:
                reconciliation.cancel()
                await asyncio.gather(reconciliation, return_exceptions=True)
                control_server.close()
                await control_server.wait_closed()
            await asyncio.gather(event_flusher, return_exceptions=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    env = os.environ.get
    parser.add_argument('--bind', default=env('BLACK_BRIDGE_BIND', '127.0.0.1'))
    parser.add_argument('--port', type=int, default=int(env('BLACK_BRIDGE_PORT', '8765')))
    parser.add_argument('--upstream', default=env('BLACK_UDP_UPSTREAM', '127.0.0.1'),
                        help='Fixed native server IPv4 address or host name (resolved once)')
    parser.add_argument('--udp-port', type=int, default=int(env('BLACK_UDP_PORT', '1508')))
    parser.add_argument('--origin', action='append',
                        help='Allowed game page origin; repeat as needed (or BLACK_WEB_ORIGINS, space separated)')
    parser.add_argument('--max-clients', type=int, default=int(env('BLACK_BRIDGE_MAX_CLIENTS', '64')))
    default_req_auth = env('BLACK_BRIDGE_REQUIRE_AUTH', '1').strip().lower() not in ('0', 'false', 'no')
    parser.add_argument('--require-auth', dest='require_auth', action='store_true', default=default_req_auth)
    parser.add_argument('--no-require-auth', dest='require_auth', action='store_false')
    parser.add_argument('--ticket-secret', default=env('BLACK_BRIDGE_TICKET_SECRET', ''))
    parser.add_argument('--server-id', default=env('BLACK_SERVER_ID', ''))
    parser.add_argument('--server-instance-id', default=env('BLACK_SERVER_INSTANCE_ID', ''))
    parser.add_argument('--control-plane-url', default=env('BLACK_CONTROL_PLANE_URL', ''))
    parser.add_argument('--service-secret', default=env('BLACK_SERVER_SERVICE_SECRET', ''))
    parser.add_argument('--coop-server-id', default=env('BLACK_COOP_SERVER_ID', ''))
    parser.add_argument('--coop-server-instance-id', default=env('BLACK_COOP_SERVER_INSTANCE_ID', ''))
    parser.add_argument('--coop-service-secret', default=env('BLACK_COOP_SERVER_SERVICE_SECRET', ''))
    parser.add_argument('--event-directory', default=env('BLACK_GATEWAY_EVENT_DIRECTORY', ''))
    parser.add_argument('--control-bind', default=env('BLACK_CONTROL_AGENT_BIND', '127.0.0.1'))
    parser.add_argument('--control-port', type=int, default=int(env('BLACK_CONTROL_AGENT_PORT', '0')))
    parser.add_argument('--control-secret', default=env('BLACK_CONTROL_AGENT_SECRET', ''))
    parser.add_argument('--control-directory', default=env('BLACK_CONTROL_DIRECTORY', ''))
    parser.add_argument('--native-config', default=env('BLACK_NATIVE_CONFIG', '/state/server.toml'))
    parser.add_argument('--cert')
    parser.add_argument('--key')
    args = parser.parse_args()
    args.origin = args.origin or env('BLACK_WEB_ORIGINS', '').split()
    if not args.origin:
        parser.error('at least one --origin (or BLACK_WEB_ORIGINS) is required')
    if bool(args.cert) != bool(args.key):
        parser.error('--cert and --key must be supplied together')
    if not (1 <= args.port <= 65535 and 1 <= args.udp_port <= 65535 and 1 <= args.max_clients <= 1024):
        parser.error('Invalid port or client limit')
    if args.require_auth and len(args.ticket_secret.encode('utf-8')) < 32:
        parser.error('--require-auth requires BLACK_BRIDGE_TICKET_SECRET (--ticket-secret) of at least 32 bytes')
    if args.require_auth:
        if (not args.control_plane_url or not args.server_id or not args.server_instance_id or
                not args.coop_server_id or not args.coop_server_instance_id or not args.event_directory or
                len(args.service_secret.encode()) < 32 or len(args.coop_service_secret.encode()) < 32 or
                args.service_secret == args.coop_service_secret):
            parser.error('Authenticated gateway requires distinct TDM/co-op service identities, API and durable event directory')
        if not 1 <= args.control_port <= 65535 or not args.control_directory or len(args.control_secret.encode()) < 32:
            parser.error('Authenticated gateway requires a private typed control endpoint')
    logging.basicConfig(level=logging.INFO, format='%(message)s')
    try:
        asyncio.run(run(args))
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
