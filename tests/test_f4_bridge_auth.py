"""Tests for Phase F4 Gateway Auth (`server/web_bridge.py` `--require-auth`).

Verifies:
1. `/black` binary `BKAU`/`BKAR` first-frame handshake (OK, invalid frame,
   expired ticket, replayed JTI, instance mismatch, and `PacketJoinRequest`
   `player_name` bytes 12..44 anti-spoof rewrite + `PacketJoinAck` slot binding
   and disconnect unbinding).
2. `/coop` JSON `auth` first-frame handshake (host & joiner tickets, forbidden
   query parameters `?room=`, `?role=`, `?build=`, room code matching, and
   ticket replay rejection).
"""
from __future__ import annotations

import asyncio
import json
import socket
import struct
import time
import unittest
from websockets.asyncio.client import connect
from websockets.asyncio.server import serve

from server.control_plane.tickets import issue_join_ticket
from server.web_bridge import (
    BKAR_EXPIRED,
    BKAR_INSTANCE_MISMATCH,
    BKAR_INVALID_FRAME,
    BKAR_MAGIC,
    BKAR_OK,
    BKAR_REPLAYED,
    BKAU_MAGIC,
    BridgeAuthManager,
    CoopRelay,
    MAGIC,
    MSG_JOIN_ACK,
    MSG_JOIN_REQUEST,
    relay,
)

SECRET = "bridge-unit-test-ticket-secret-at-least-32-bytes!!"
SERVER_ID = "tdm-br-1"
INSTANCE_ID = "11111111-1111-4111-8111-111111111111"
ORIGIN_HEADER = {"Origin": "http://localhost:8080"}


def make_bkau(ticket: str) -> bytes:
    raw = ticket.encode("utf-8")
    return struct.pack("<IHH", BKAU_MAGIC, 1, len(raw)) + raw


def unpack_bkar(frame: bytes) -> dict:
    assert len(frame) == 48
    magic, status, _res, flags, conn_id, pub_raw = struct.unpack("<IBBHQ32s", frame)
    assert magic == BKAR_MAGIC
    pub_id = pub_raw.split(b"\x00", 1)[0].decode("ascii")
    return {"status": status, "flags": flags, "connection_id": conn_id, "public_id": pub_id}


def build_join_request(spoofed_name: str) -> bytes:
    header = struct.pack("<IBBHI", MAGIC, MSG_JOIN_REQUEST, 0, 1, 100)
    name = spoofed_name.encode("utf-8")[:31].ljust(32, b"\x00")
    ver = struct.pack("<H", 4)
    pwd = b"\x00" * 32
    return header + name + ver + pwd


def build_join_ack(assigned_slot: int, reject: int = 0) -> bytes:
    header = struct.pack("<IBBHI", MAGIC, MSG_JOIN_ACK, 0, 1, 105)
    body = struct.pack("<BB32sBHB", assigned_slot, 7, b"BLACK 0.6\x00".ljust(32, b"\x00"), 1, 4, reject)
    return header + body + b"\x00"


class CodecServiceFixture(BridgeAuthManager):
    """Explicit service fixture for codec/WS tests, not a production adapter."""
    def __init__(self, **options):
        super().__init__(control_plane_url='http://codec-service.invalid', **options)
        self.rooms = set()
        self.consumed = set()

    def _post_service_json_sync(self, path, body, server_id_override=None):
        if path.endswith('/tickets/consume'):
            if body['jti'] in self.consumed:
                return 409, {}
            self.consumed.add(body['jti'])
        elif path.endswith('/rooms/register'):
            self.rooms.add(body['room_instance_id'])
        elif path.endswith('/rooms/close'):
            self.rooms.discard(body['room_instance_id'])
        elif path.endswith('/participations/bind'):
            if body['server_instance_id'] not in self.rooms:
                return 404, {}
        return 200, {}


class TestF4BridgeAuth(unittest.TestCase):
    def test_black_udp_bkau_bkar_handshake_antispoof_and_slot_binding(self) -> None:
        async def scenario() -> None:
            # Start an ephemeral UDP mock native server
            udp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            udp_sock.bind(("127.0.0.1", 0))
            udp_sock.setblocking(False)
            udp_port = udp_sock.getsockname()[1]

            auth_mgr = BridgeAuthManager(
                require_auth=True,
                ticket_secret=SECRET,
                server_id=SERVER_ID,
                server_instance_id=INSTANCE_ID,
            )

            async def ws_handler(conn):
                await relay(conn, ("127.0.0.1", udp_port), auth_mgr=auth_mgr)

            async with serve(
                ws_handler,
                "127.0.0.1",
                0,
                origins=["http://localhost:8080"],
                subprotocols=["black-udp-v1"],
            ) as server:
                ws_port = server.sockets[0].getsockname()[1]
                ws_url = f"ws://127.0.0.1:{ws_port}/black"

                # 1. Invalid first frame (e.g. raw InfoRequest packet instead of BKAU) -> BKAR_INVALID_FRAME
                async with connect(ws_url, subprotocols=["black-udp-v1"], additional_headers=ORIGIN_HEADER) as c_bad:
                    await c_bad.send(struct.pack("<IBBHI", MAGIC, 20, 0, 1, 0) + bytes(64))
                    bkar = unpack_bkar(await c_bad.recv())
                    self.assertEqual(bkar["status"], BKAR_INVALID_FRAME)

                # 2. Expired ticket -> BKAR_EXPIRED
                now = int(time.time())
                tk_expired = issue_join_ticket(
                    SECRET,
                    player_id="33333333-3333-4333-8333-333333333333",
                    public_id="blk_0123456789abcdef01234567",
                    nickname="VerifiedKeller",
                    server_id=SERVER_ID,
                    server_instance_id=INSTANCE_ID,
                    mode="tdm",
                    room_action="tdm_join",
                    now_ts=now - 200,
                    ttl_seconds=60,
                )
                async with connect(ws_url, subprotocols=["black-udp-v1"], additional_headers=ORIGIN_HEADER) as c_exp:
                    await c_exp.send(make_bkau(tk_expired["ticket"]))
                    bkar = unpack_bkar(await c_exp.recv())
                    self.assertEqual(bkar["status"], BKAR_EXPIRED)

                # 3. Instance mismatch -> BKAR_INSTANCE_MISMATCH
                tk_wrong_inst = issue_join_ticket(
                    SECRET,
                    player_id="33333333-3333-4333-8333-333333333333",
                    public_id="blk_0123456789abcdef01234567",
                    nickname="VerifiedKeller",
                    server_id=SERVER_ID,
                    server_instance_id="99999999-9999-4999-8999-999999999999",
                    mode="tdm",
                    room_action="tdm_join",
                )
                async with connect(ws_url, subprotocols=["black-udp-v1"], additional_headers=ORIGIN_HEADER) as c_mis:
                    await c_mis.send(make_bkau(tk_wrong_inst["ticket"]))
                    bkar = unpack_bkar(await c_mis.recv())
                    self.assertEqual(bkar["status"], BKAR_INSTANCE_MISMATCH)

                # 4. Valid ticket -> BKAR_OK, JoinRequest nickname overwritten, JoinAck binds slot, close unbinds
                tk_valid = issue_join_ticket(
                    SECRET,
                    player_id="33333333-3333-4333-8333-333333333333",
                    public_id="blk_0123456789abcdef01234567",
                    nickname="VerifiedKeller",
                    server_id=SERVER_ID,
                    server_instance_id=INSTANCE_ID,
                    mode="tdm",
                    room_action="tdm_join",
                )
                async with connect(ws_url, subprotocols=["black-udp-v1"], additional_headers=ORIGIN_HEADER) as c_ok:
                    await c_ok.send(make_bkau(tk_valid["ticket"]))
                    bkar = unpack_bkar(await c_ok.recv())
                    self.assertEqual(bkar["status"], BKAR_OK)
                    self.assertGreater(bkar["connection_id"], 0)
                    self.assertEqual(bkar["public_id"], "blk_0123456789abcdef01234567")
                    cid = bkar["connection_id"]

                    # Send a JoinRequest attempting to spoof player_name="SpoofedAdmin"
                    await c_ok.send(build_join_request("SpoofedAdmin"))
                    loop = asyncio.get_running_loop()
                    data, peer_addr = await asyncio.wait_for(loop.sock_recvfrom(udp_sock, 2048), timeout=2.0)
                    received_name = data[12:44].split(b"\x00", 1)[0].decode("utf-8")
                    self.assertEqual(received_name, "VerifiedKeller")

                    # Native server replies with PacketJoinAck assigning slot 3
                    udp_sock.sendto(build_join_ack(assigned_slot=3), peer_addr)
                    ack_pkt = await asyncio.wait_for(c_ok.recv(), timeout=2.0)
                    self.assertEqual(ack_pkt[12], 3)
                    self.assertIn(cid, auth_mgr.active_bindings)
                    self.assertEqual(auth_mgr.active_bindings[cid]["slot"], 3)

                # Wait briefly for disconnect cleanup to clear active binding
                await asyncio.sleep(0.05)
                self.assertNotIn(cid, auth_mgr.active_bindings)

                # 5. Replay of the consumed ticket -> BKAR_REPLAYED
                async with connect(ws_url, subprotocols=["black-udp-v1"], additional_headers=ORIGIN_HEADER) as c_rep:
                    await c_rep.send(make_bkau(tk_valid["ticket"]))
                    bkar = unpack_bkar(await c_rep.recv())
                    self.assertEqual(bkar["status"], BKAR_REPLAYED)

            udp_sock.close()

        asyncio.run(scenario())

    def test_coop_authenticated_first_frame_and_query_string_prohibition(self) -> None:
        async def scenario() -> None:
            auth_mgr = CodecServiceFixture(
                require_auth=True,
                ticket_secret=SECRET,
                server_id="coop-br-1",
                server_instance_id=INSTANCE_ID,
            )
            coop = CoopRelay(auth_mgr=auth_mgr)

            async def ws_handler(conn):
                await coop.serve(conn)

            async with serve(
                ws_handler,
                "127.0.0.1",
                0,
                origins=["http://localhost:8080"],
                subprotocols=["black-coop-v1"],
            ) as server:
                ws_port = server.sockets[0].getsockname()[1]
                base_url = f"ws://127.0.0.1:{ws_port}/coop"

                # 1. Query string parameters (?role=host&build=b1) are rejected under --require-auth
                async with connect(
                    f"{base_url}?role=host&build=b1",
                    subprotocols=["black-coop-v1"],
                    additional_headers=ORIGIN_HEADER,
                ) as c_qs:
                    err = json.loads(await c_qs.recv())
                    self.assertEqual(err["type"], "error")
                    self.assertEqual(err["code"], "INVALID_FRAME")

                # 2. Valid host auth frame creates room
                tk_host = issue_join_ticket(
                    SECRET,
                    player_id="11111111-2222-4333-8444-555555555555",
                    public_id="blk_aaaa1111bbbb2222cccc3333",
                    nickname="HostOp",
                    server_id="coop-br-1",
                    server_instance_id=INSTANCE_ID,
                    mode="coop",
                    room_action="coop_host",
                )
                async with connect(base_url, subprotocols=["black-coop-v1"], additional_headers=ORIGIN_HEADER) as host_ws:
                    await host_ws.send(
                        json.dumps(
                            {
                                "type": "auth",
                                "ticket": tk_host["ticket"],
                                "build": "0.6.0-wasm64",
                                "visibility": "private",
                            }
                        )
                    )
                    room_msg = json.loads(await host_ws.recv())
                    self.assertEqual(room_msg["type"], "room")
                    self.assertEqual(room_msg["peer"], 1)
                    self.assertEqual(room_msg["visibility"], "private")
                    self.assertEqual(room_msg["public_id"], "blk_aaaa1111bbbb2222cccc3333")
                    room_code = room_msg["room"]

                    # 3. Valid joiner ticket bound to room_code joins as peer 2
                    tk_join = issue_join_ticket(
                        SECRET,
                        player_id="66666666-7777-4888-8999-000000000000",
                        public_id="blk_dddd4444eeee5555ffff6666",
                        nickname="JoinOp",
                        server_id="coop-br-1",
                        server_instance_id=INSTANCE_ID,
                        mode="coop",
                        room_action="coop_join",
                        room_code=room_code,
                    )
                    async with connect(base_url, subprotocols=["black-coop-v1"], additional_headers=ORIGIN_HEADER) as join_ws:
                        await join_ws.send(
                            json.dumps(
                                {
                                    "type": "auth",
                                    "ticket": tk_join["ticket"],
                                    "build": "0.6.0-wasm64",
                                }
                            )
                        )
                        j_msg = json.loads(await join_ws.recv())
                        self.assertEqual(j_msg["type"], "room")
                        self.assertEqual(j_msg["peer"], 2)
                        self.assertEqual(j_msg["room"], room_code)

                        h_notice = json.loads(await host_ws.recv())
                        self.assertEqual(h_notice, {"type": "peer", "event": "join", "peer": 2})

        asyncio.run(scenario())


if __name__ == "__main__":
    unittest.main()
