"""Real local HTTP/WS control integration; SQLite is an explicit API fixture.

Native file-receipt tests exercise the channel, not the C++ engine. The RC's
native executable must additionally validate that receipt path in integration.
"""
from __future__ import annotations

import asyncio
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import socket
import struct
import tempfile
import threading
import time
import unittest
import uuid

import uvicorn
from websockets.asyncio.client import connect
from websockets.asyncio.server import serve
from websockets.exceptions import ConnectionClosed

from server.control_plane.app import create_app
from server.control_plane.config import ControlPlaneConfig
from server.control_plane.control_agent import ControlAgentAdapter, HttpControlAgentAdapter
from server.control_plane.models import ApiError
from server.control_plane.store import SqliteStore
from server.control_plane.tickets import issue_join_ticket
from server.control_runtime import NativeControlChannel, ControlError, GatewayControlServer
from server.web_bridge import BridgeAuthManager, CoopRelay, query_upstream_status, MAGIC

SECRET = 'fixture-ticket-secret-with-more-than-thirty-two-bytes'
CONTROL_SECRET = 'fixture-control-secret-with-more-than-thirty-two-bytes'
SERVICE_SECRET = 'fixture-service-secret-with-more-than-thirty-two-bytes'
INSTANCE = '11111111-1111-4111-8111-111111111111'


@contextmanager
def api_server(store):
    app = create_app(ControlPlaneConfig(env_mode='test'), store=store,
                     control_agent=ControlAgentAdapter(available=False))
    sock = socket.socket(); sock.bind(('127.0.0.1', 0))
    port = sock.getsockname()[1]
    server = uvicorn.Server(uvicorn.Config(app, log_level='error', access_log=False, lifespan='off'))
    thread = threading.Thread(target=server.run, kwargs={'sockets':[sock]}, daemon=True)
    thread.start()
    deadline = time.monotonic() + 5
    while not server.started and thread.is_alive() and time.monotonic() < deadline:
        time.sleep(0.01)
    if not server.started:
        server.should_exit = True; thread.join(5); sock.close()
        raise RuntimeError('Local API failed to start')
    try:
        yield f'http://127.0.0.1:{port}'
    finally:
        server.should_exit = True; thread.join(5); sock.close()
        if thread.is_alive():
            raise RuntimeError('Local API did not stop')


class ControlRuntimeTests(unittest.TestCase):
    def test_native_status_ignores_packets_from_a_different_udp_peer(self):
        listener = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        listener.bind(('127.0.0.1', 0)); listener.settimeout(3)
        rogue = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        def packet(level):
            return struct.pack('<IBBHIHBBB32s24s', MAGIC,21,0,1,0,4,1,7,1,b'BLACK',level)
        def respond():
            _, target = listener.recvfrom(512)
            rogue.sendto(packet(b'forged-map'), target)
            listener.sendto(packet(b'veblensk'), target)
        thread = threading.Thread(target=respond, daemon=True); thread.start()
        try:
            result = query_upstream_status(listener.getsockname())
            self.assertEqual(result['map_name'],'veblensk')
            self.assertEqual(result['current_players'],1)
        finally:
            thread.join(3); listener.close(); rogue.close()

    def test_queued_match_files_are_ingested_through_real_api_without_overwrite(self):
        store = SqliteStore(':memory:')
        store.seed_server(server_id='tdm-fixture', instance_id=INSTANCE, server_secret=SERVICE_SECRET)
        with tempfile.TemporaryDirectory(prefix='black-match-files-') as directory, api_server(store) as api:
            root = Path(directory)
            for seq in (1,2):
                (root/f'match-finished-{seq}.toml').write_text(
                    f'instance_id="{INSTANCE}"\nmatch_id={seq}\nmap="veblensk"\nreason=1\nwinner=1\nscore_a=50\nscore_b=40\n')
            auth = BridgeAuthManager(server_id='tdm-fixture', server_instance_id=INSTANCE,
                control_plane_url=api, service_secret=SERVICE_SECRET, event_directory=root/'pending-events')
            channel = NativeControlChannel(root,'tdm-fixture',INSTANCE,root/'server.toml')
            control = GatewayControlServer(auth,CONTROL_SECRET,channel)
            async def scenario():
                task = asyncio.create_task(control.reconcile())
                try:
                    deadline = time.monotonic()+5
                    while list(root.glob('match-finished-*.toml')) and time.monotonic()<deadline:
                        await asyncio.sleep(0.02)
                    self.assertFalse(list(root.glob('match-finished-*.toml')))
                finally:
                    task.cancel();await asyncio.gather(task,return_exceptions=True)
            asyncio.run(scenario())
            self.assertEqual(store._conn.execute('SELECT COUNT(*) AS count FROM match_results').fetchone()['count'],2)

    def test_two_real_coop_rooms_same_slot_and_exact_connection_moderation(self):
        store = SqliteStore(':memory:')
        store.seed_server(server_id='coop-fixture', mode='coop', instance_id=INSTANCE,
                          server_secret=SERVICE_SECRET, status='online', max_players=8)
        players = [store.create_anonymous_player(f'Host {n}') for n in range(2)]
        with api_server(store) as api:
            async def scenario():
                auth = BridgeAuthManager(require_auth=True, ticket_secret=SECRET,
                    server_id='coop-fixture', server_instance_id=INSTANCE,
                    control_plane_url=api, service_secret=SERVICE_SECRET)
                relay = CoopRelay(auth)
                primary = BridgeAuthManager(server_id='tdm-fixture', server_instance_id=str(uuid.uuid4()))
                control = GatewayControlServer(primary, CONTROL_SECRET, None, auth)
                control_listener = await asyncio.start_server(control.handle, '127.0.0.1', 0)
                control_port = control_listener.sockets[0].getsockname()[1]
                adapter = HttpControlAgentAdapter(f'http://127.0.0.1:{control_port}', CONTROL_SECRET,
                    primary.server_id, primary.server_instance_id, coop_server_id=auth.server_id)
                sockets = []
                try:
                    async with serve(relay.serve, '127.0.0.1', 0, subprotocols=['black-coop-v1']) as listener:
                        ws_port = listener.sockets[0].getsockname()[1]
                        for player in players:
                            ws = await connect(f'ws://127.0.0.1:{ws_port}/coop', subprotocols=['black-coop-v1'])
                            sockets.append(ws)
                            ticket = issue_join_ticket(SECRET, player_id=player['id'], public_id=player['public_id'],
                                nickname=player['nickname'], server_id=auth.server_id, server_instance_id=INSTANCE,
                                mode='coop', room_action='coop_host')['ticket']
                            await ws.send(json.dumps({'type':'auth', 'ticket':ticket, 'build':'fixture-v1'}))
                            room = json.loads(await asyncio.wait_for(ws.recv(), 5))
                            self.assertEqual(room['type'], 'room')
                            self.assertNotIn('connection_id', room)  # public room words aren't admin receipts
                        records = list(auth.active_bindings.items())
                        self.assertEqual(len(records), 2)
                        self.assertEqual([r['slot'] for _,r in records], [0,0])
                        self.assertNotEqual(records[0][1]['server_instance_id'], records[1][1]['server_instance_id'])
                        target_id, target = records[0]
                        command = dict(server_id=auth.server_id, server_instance_id=target['server_instance_id'],
                            connection_id=target_id, slot=0, action='kick', reason='local integration',
                            duration_seconds=0, action_id=str(uuid.uuid4()), request_id=str(uuid.uuid4()))
                        wrong_slot = {**command, 'slot':1}
                        with self.assertRaises(ApiError) as failure:
                            await asyncio.to_thread(adapter.moderate_participant, **wrong_slot)
                        self.assertEqual(failure.exception.status_code, 409)
                        ack = await asyncio.to_thread(adapter.moderate_participant, **command)
                        self.assertEqual(ack['status'], 'applied')
                        with self.assertRaises(ConnectionClosed):
                            await sockets[0].recv()
                        await (await sockets[1].ping())
                        with self.assertRaises(ApiError) as failure:
                            await asyncio.to_thread(adapter.moderate_participant, **command)
                        self.assertEqual(failure.exception.status_code, 409)
                        room_instances = [r['server_instance_id'] for _, r in records]
                        self.assertEqual(store.get_server_instance(room_instances[0])['status'], 'offline')
                finally:
                    for ws in sockets:
                        await ws.close()
                    control_listener.close(); await control_listener.wait_closed()
            asyncio.run(scenario())

    def test_native_channel_requires_correlated_receipt_and_rejects_changed_replay(self):
        with tempfile.TemporaryDirectory(prefix='black-control-channel-') as directory:
            root = Path(directory)
            config = root / 'server.toml'; config.write_text('name="BLACK"\nmax_players=7\n')
            channel = NativeControlChannel(root/'control', 'tdm-fixture', INSTANCE, config, timeout=0.03)
            values = {'name':'BLACK','max_players':7,'frag_limit':50,'time_limit_min':10,
                      'grenades':1,'health_regeneration':True,'maps':['veblensk']}
            command = {'request_id':str(uuid.uuid4()), 'desired_revision':2, 'config':values}
            command['payload_hash'] = hashlib.sha256(json.dumps({'revision':2,'config':values},sort_keys=True,separators=(',',':')).encode()).hexdigest()
            with self.assertRaises(ControlError) as error:
                channel.apply(command)
            self.assertEqual(error.exception.status,503)
            self.assertTrue((root/'control/config-request.toml').exists())
            ack = root/'control/config-ack.toml'
            ack.write_text(f'instance_id="{INSTANCE}"\nrequest_id="{command["request_id"]}"\nrevision=2\nstatus="applied"\npayload_hash="{command["payload_hash"]}"\n')
            self.assertEqual(channel.apply(command)['status'],'applied')
            changed = {**command, 'config':{**values,'health_regeneration':False}}
            changed['payload_hash'] = hashlib.sha256(json.dumps({'revision':2,'config':changed['config']},sort_keys=True,separators=(',',':')).encode()).hexdigest()
            with self.assertRaises(ControlError) as error:
                channel.apply(changed)
            self.assertEqual(error.exception.status,409)


if __name__ == '__main__':
    unittest.main()
