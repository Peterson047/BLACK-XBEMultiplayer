#!/usr/bin/env python3
"""Authenticated protocol clients driving native BLACK bodies/hitscan (integration fixture)."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import selectors
import signal
import socket
import ssl
import struct
import subprocess
import tempfile
import time
from tdm_auth_check import ca, leaf, fingerprint
from tdm_native_probe import stop_group
from tdm_persistent_check import HELLO, frame, receive, state, wait_count

ROOT = Path(__file__).resolve().parent.parent


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--competitive',action='store_true')
    parser.add_argument('--native-clients', type=int, choices=(0, 2), default=0)
    options = parser.parse_args()
    native_clients = []
    output = ROOT / 'out/tdm-validation' 
    output.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix='native-session-', dir=output))
    sources=('src/game/tdm_runtime.cpp','src/game/tdm_native_probe.cpp','src/game/coop_body.cpp','src/game/hud.cpp',
             'src/common/main_sdl.cpp','src/net/tdm/server_session.h','src/net/tdm/tls_transport.cpp',
             'src/game/tdm_client_runtime.cpp','src/net/tdm/tls_client.cpp',
             'src/net/tdm/arsenal.h','src/net/tdm/arsenal_wire.h','src/net/tdm/social_wire.h',
             'src/net/tdm/combat_binding.h','src/net/tdm/combat_authority.h','src/net/tdm/match_rules.h',
             'src/net/tdm/gameplay_wire.h','src/net/tdm/vertical_motion.h',
             'tools/tdm_native_session_check.py','out/build/release/BLACK')
    initial_hashes={p:hashlib.sha256((ROOT/p).read_bytes()).hexdigest() for p in sources}
    clients = []
    game = xvfb = None
    report = {'scope': 'eight authenticated protocol clients with native BLACK bodies and hitscan; '
                       'fixture poses/equipment; internal protagonist retained; not eight playable game instances',
              'recorded_at': datetime.datetime.now(datetime.timezone.utc).isoformat()}
    try:
        with tempfile.TemporaryDirectory(prefix='tdm-native-pki-') as temporary:
            pki = Path(temporary)
            authority = ca(pki, 'authority')
            server_key, server_cert = leaf(pki, 'server', authority, 'serverAuth')
            leaves = [leaf(pki, f'client{i}', authority, 'clientAuth') for i in range(8)]
            with socket.socket() as reservation:
                reservation.bind(('127.0.0.1', 0))
                port = reservation.getsockname()[1]
            config = pki / 'server.toml'
            config.write_text(f'''config_version = 1
[server]
name = "Native integration"
bind = "127.0.0.1"
port = {port}
mode = "tdm"
map = 1
capacity = 8
team_capacity = 4
[identity]
certificate = "{server_cert}"
private_key = "{server_key}"
client_ca = "{authority[1]}"
[admin]
keys = ["{fingerprint(leaves[0][1])}"]
''')
            read_fd, write_fd = os.pipe()
            with (folder/'xvfb.log').open('wb') as log:
                xvfb = subprocess.Popen(['Xvfb', '-displayfd', str(write_fd), '-screen', '0', '1280x720x24'],
                                        pass_fds=(write_fd,), stdout=log, stderr=log, start_new_session=True)
            os.close(write_fd)
            with selectors.DefaultSelector() as selector:
                selector.register(read_fd, selectors.EVENT_READ)
                assert selector.select(5), 'Xvfb readiness timeout'
            display = os.read(read_fd, 64).decode().strip()
            os.close(read_fd)
            assert display.isdigit()
            environment = {k:v for k,v in os.environ.items() if not k.startswith(('BLACK_COOP_', 'BLACK_PVP_', 'BLACK_TDM_'))}
            environment['DISPLAY'] = ':' + display
            environment['BLACK_TDM_TEST_AUTOAIM']='1'
            if not options.competitive:
                environment['BLACK_TDM_INTEGRATION_FIXTURE']='1'
            with (folder/'game.log').open('wb') as log:
                game = subprocess.Popen([str(ROOT/'out/build/release/BLACK'), '--tdm-session-server', str(config)],
                                        cwd=ROOT, env=environment, stdout=log, stderr=log, start_new_session=True)
            deadline = time.monotonic() + 45
            while time.monotonic() < deadline:
                log_text = (folder/'game.log').read_text(errors='replace')
                if f'tdm_runtime: listening port={port}' in log_text:
                    break
                time.sleep(.2)
            else:
                raise AssertionError('native listener not ready')

            def connect(index, premature_shot=False):
                context = ssl.create_default_context(cafile=str(authority[1]))
                context.minimum_version = context.maximum_version = ssl.TLSVersion.TLSv1_3
                key, cert = leaves[index]
                context.load_cert_chain(str(cert), str(key))
                client = context.wrap_socket(socket.create_connection(('127.0.0.1', port), timeout=4), server_hostname='localhost')
                client.settimeout(4)
                clients.append(client)
                if premature_shot:
                    # A later Hello in the same batch must never authorize an earlier shot.
                    client.sendall(frame(3, struct.pack('<QQQ', 1, 1, 1)) + frame(1, HELLO))
                    assert receive(client, 6) == b'\x01', 'pre-Hello shot was not refused'
                    assert client.recv(1) == b'', 'refused channel remained open'
                    client.close()
                    return None
                client.sendall(frame(1, HELLO))
                return client, receive(client, 2)

            connect(0, premature_shot=True)
            report['pre_admission_shot_refused'] = True
            pairs = [connect(i) for i in range(8-options.native_clients)]
            for i in range(8-options.native_clients,8):
                client_config = pki / f'client{i}.toml'
                client_config.write_text(f'''config_version = 1
[server]
address = "127.0.0.1"
port = {port}
hostname = "localhost"
pin = "{fingerprint(server_cert)}"
[identity]
certificate = "{leaves[i][1]}"
private_key = "{leaves[i][0]}"
ca = "{authority[1]}"
''')
                with (folder/f'client{i}.log').open('wb') as log:
                    native_clients.append(subprocess.Popen([str(ROOT/'out/build/release/BLACK'),
                        '--tdm-session-client',str(client_config)],cwd=ROOT,env=environment,
                        stdout=log,stderr=log,start_new_session=True))
            deadline = time.monotonic()+40
            while time.monotonic()<deadline:
                if state(pairs[0][0])[32]==8:
                    break
                time.sleep(.1)
            else:
                raise AssertionError('eight native/protocol participants did not join')
            peers, assignments = zip(*pairs)
            wait_count(peers[0], 8)
            deadline = time.monotonic() + 8
            while time.monotonic() < deadline:
                data = state(peers[0])
                if all(data[33+i*59+58] for i in range(8)):
                    break
                time.sleep(.05)
            else:
                raise AssertionError('eight accepted native poses not ready')
            if options.competitive:
                time.sleep(7.2) # initial countdown5s plus spawn protection2s
            data=state(peers[0])
            for i in (0,1):
                offset=33+assignments[i][24]*59+9
                life=data[offset:offset+16]
                peers[i].sendall(frame(3, life+struct.pack('<Q', 1)))
                reply = receive(peers[i], 4)
                assert reply[8] == 13 and reply[10] == 12, (i,reply)  # Hit
            data = state(peers[0])
            health = [struct.unpack_from('<f', data,33+i*59+26)[0] for i in range(8)]
            assert health[0] == 90 and health[1] == 90, health
            if options.competitive:
                shooter_life=data[42:58]
                target_slot=assignments[1][24]
                target_offset=33+target_slot*59
                old_target_life=data[target_offset+9:target_offset+25]
                for sequence in range(2,11):
                    time.sleep(.11)
                    peers[0].sendall(frame(3,shooter_life+struct.pack('<Q',sequence)))
                    reply=receive(peers[0],4)
                    assert reply[8]==13 and reply[10]==(13 if sequence==10 else 12), (sequence,reply)
                dead=state(peers[0])
                assert struct.unpack_from('<f',dead,target_offset+26)[0]==0
                time.sleep(1.2)
                assert struct.unpack_from('<f',state(peers[0]),target_offset+26)[0]==0
                time.sleep(2.1)
                respawn=state(peers[0])
                current_life=respawn[target_offset+9:target_offset+25]
                assert current_life!=old_target_life
                assert struct.unpack_from('<f',respawn,target_offset+26)[0]==100
                peers[1].sendall(frame(3,old_target_life+struct.pack('<Q',2)))
                assert receive(peers[1],4)[8]==1 # old life rejected after respawn
                time.sleep(2.1)
                peers[1].sendall(frame(3,current_life+struct.pack('<Q',1)))
                assert receive(peers[1],4)[10]==12
                assert struct.unpack_from('<f',state(peers[0]),33+26)[0]==80
                report['native_death_respawn_validated']=True
            if options.competitive:
                def match_query(peer):
                    peer.sendall(frame(13,b'\0'))
                    value=receive(peer,14)
                    assert len(value)==512
                    return value
                match=match_query(peers[0])
                epoch,revision=struct.unpack_from('<QQ',match,16)
                entries={match[88+i*53+24]:match[88+i*53:88+(i+1)*53] for i in range(match[87])}
                own_team=entries[assignments[0][24]][25]
                assert entries[assignments[0][24]][52]==1
                # A full4x4 room cannot accept an opposite-team transfer.
                peers[0].sendall(frame(15,struct.pack('<QQB',epoch,1,1-own_team)))
                assert receive(peers[0],16)[16]==5
                # Auth is decided by verified configured principal, not first join.
                denied=struct.pack('<QQBIIQQ',epoch,1,0,120,25,epoch,revision)
                peers[1].sendall(frame(21,denied))
                assert receive(peers[1],22)[8]==2
                peers[0].sendall(frame(21,struct.pack('<QQBIIQQ',epoch,1,0,120,25,epoch,revision)))
                assert receive(peers[0],22)[8]==0
                staged=match_query(peers[0])
                assert struct.unpack_from('<QI',staged,32)==(600000,50)
                assert struct.unpack_from('<QI',staged,44)==(120000,25)
                for channel in (0,1):
                    text=f'native social channel{channel}'.encode()
                    payload=struct.pack('<QQBH',epoch,channel+1,channel,len(text))+text.ljust(256,b'\0')
                    peers[0].sendall(frame(17,payload))
                    ack=receive(peers[0],18)
                    assert ack[8]==0
                    message_id=ack[10:42]
                    for index,peer in enumerate(peers):
                        allowed=channel==0 or entries[assignments[index][24]][25]==own_team
                        peer.settimeout(.65)
                        received=0
                        try:
                            while True:
                                message=receive(peer,19)
                                assert allowed, 'team chat leaked to the opposite team'
                                assert message[:32]==message_id and message[57]==channel
                                assert message[126:126+len(text)]==text
                                peer.sendall(frame(20,message_id));received+=1
                        except (TimeoutError,socket.timeout):
                            pass
                        finally:
                            peer.settimeout(4)
                        assert bool(received)==allowed,(channel,index,received)
                # Reset is immediate and applies staged rules to a new match epoch.
                revision=struct.unpack_from('<Q',staged,24)[0]
                peers[0].sendall(frame(21,struct.pack('<QQBIIQQ',epoch,2,1,0,0,epoch,revision)))
                assert receive(peers[0],22)[8]==0
                reset=match_query(peers[0])
                assert struct.unpack_from('<Q',reset,16)[0]>epoch
                assert struct.unpack_from('<QI',reset,32)==(120000,25)
                log_path=pki/'logs/social.jsonl'
                time.sleep(.3)
                assert log_path.is_file()
                records=[json.loads(line) for line in log_path.read_text().splitlines()]
                assert len([r for r in records if r['kind']=='chat'])==2
                assert len([r for r in records if r['kind']=='admin'])==2
                (folder/'social.jsonl').write_text(log_path.read_text())
                report['native_social_admin_validated']=True
                time.sleep(2.2) # reset creates new lives and2s protection
                def arsenal_action(sequence,kind,weapon=0):
                    current=state(peers[0]);life=current[42:58]
                    peers[0].sendall(frame(23,life+struct.pack('<QBI',sequence,kind,weapon)))
                    response=receive(peers[0],24)
                    assert len(response)==58 and response[8]==0,(sequence,kind,response)
                    return response
                selected=arsenal_action(1,0,14)
                assert struct.unpack_from('<II',selected,26)==(14,8)
                fired=arsenal_action(2,2)
                assert struct.unpack_from('<I',fired,30)[0]==7
                damaged=state(peers[0])
                assert struct.unpack_from('<f',damaged,33+assignments[1][24]*59+26)[0]<100
                reloading=arsenal_action(3,1)
                assert struct.unpack_from('<I',reloading,42)[0]>0
                time.sleep(2.6)
                peers[0].sendall(frame(25,b'\0'))
                refilled=receive(peers[0],26)
                assert struct.unpack_from('<II',refilled,30)==(8,31)
                arsenal_action(4,3)
                assert struct.unpack_from('<f',state(peers[0]),33+assignments[1][24]*59+26)[0]==0
                time.sleep(.8)
                # Aim straight down through validated Input; no target/damage claim.
                life=state(peers[0])[42:58]
                peers[0].sendall(frame(10,life+struct.pack('<QffffI',1,0,0,0,-1.5707963267948966,0)))
                time.sleep(.1)
                thrown=arsenal_action(5,4)
                assert struct.unpack_from('<I',thrown,38)[0]==1
                time.sleep(3.4)
                assert struct.unpack_from('<f',state(peers[0]),33+26)[0]==0, 'native grenade self damage missing'
                report['native_arsenal_validated']=True
                # Verify that all 8 connected slots have valid floor support and did not fall into abyss.
                peers[0].sendall(frame(12,b'\0'))
                root_check=receive(peers[0],11)
                for index in range(root_check[32]):
                    at=33+index*65
                    slot_y=struct.unpack_from('<f',root_check,at+45)[0]
                    assert -1.0<slot_y<2.0,f'slot {index} fell through floor: y={slot_y}'
                report['native_all_spawns_grounded']=True
                # Drive one independent protocol participant through a jump.
                jumper=0
                # This owner respawns at the same point whose floor contact was
                # just verified by the grenade. Other grid cells are not yet
                # accepted spawn geometry (see preserved failed run).
                for _ in range(30):
                    if struct.unpack_from('<f',state(peers[0]),33+26)[0]>0:break
                    time.sleep(.2)
                else:raise AssertionError('jump participant did not respawn')
                def root_y():
                    peers[jumper].sendall(frame(12,b'\0'))
                    root=receive(peers[jumper],11)
                    for index in range(root[32]):
                        at=33+index*65
                        if root[at:at+25]==assignments[jumper][:25]:
                            return root[at+25:at+41],struct.unpack_from('<f',root,at+45)[0]
                    raise AssertionError('jump owner missing from root state')
                jump_life,base_y=root_y()
                heights=[]
                for sequence in range(1,31):
                    peers[jumper].sendall(frame(10,jump_life+struct.pack('<QffffI',sequence,0,0,0,0,4)))
                    time.sleep(.05)
                    _,height=root_y();heights.append(height)
                assert max(heights)>base_y+.3,('jump did not rise',base_y,heights)
                assert abs(heights[-1]-base_y)<.2,('held jump did not land',base_y,heights)
                assert max(heights[24:])<base_y+.2,('held jump launched repeatedly',heights)
                report['native_jump_landing_validated']=True

            victim = len(peers)-1
            peers[victim].close()
            wait_count(peers[0], 7)
            time.sleep(.2)
            replacement, assignment = connect(victim)
            assert assignment[24] == assignments[victim][24] and assignment[:25] != assignments[victim][:25]
            wait_count(peers[0], 8)
            time.sleep(2.2)
            for i in range(8-options.native_clients,8):
                text=(folder/f'client{i}.log').read_text(errors='replace')
                assert re.search(r'tdm_client: connected=1 admitted=1 snapshots=[1-9][0-9]* participants=8 rigs=7 .*failures=0',text), f'native client{i} mirror failed'
                assert 'result=failed' not in text
            report['native_client_instances']=options.native_clients
            for peer in clients:
                peer.close()
            for process in native_clients:
                stop_group(process)
            native_clients=[]
            time.sleep(2.2)
            log_text = (folder/'game.log').read_text(errors='replace')
            assert re.search(r'tdm_runtime: peers=8 rigs=8 .*failures=0', log_text), 'native eight-rig proof missing'
            assert re.search(r'tdm_runtime: peers=0 rigs=0 .*failures=0', log_text), 'empty-room cleanup missing'
            assert 'tdm_runtime: shot' in log_text and 'combat=12' in log_text
            assert not re.search(r'tdm_runtime: .*failures=[1-9]', log_text)
            report.update(passed=True, competitive=options.competitive, health_after_bilateral_shots=health,
                          cases=['eight native rigs from eight authenticated channels',
                                 'bilateral wire ShotIntent resolved against native capsules and geometry',
                                 'disconnect/reconnect same slot with new identity and native actor retirement',
                                 'room persists empty after all clients disconnect'])
    finally:
        for peer in clients:
            peer.close()
        for process in native_clients:
            stop_group(process)
        if game is not None:
            stop_group(game)
        if xvfb is not None:
            stop_group(xvfb)
        report['source_sha256'] = {p:hashlib.sha256((ROOT/p).read_bytes()).hexdigest() for p in sources}
        report['sources_unchanged_during_run']=report['source_sha256']==initial_hashes
        if not report['sources_unchanged_during_run']:
            report['passed']=False
        (folder/'report.json').write_text(json.dumps(report,indent=2)+'\n')
        print(folder)
    assert report.get("passed") and report["sources_unchanged_during_run"], report
    print(json.dumps(report,indent=2))


if __name__ == '__main__':
    run()
