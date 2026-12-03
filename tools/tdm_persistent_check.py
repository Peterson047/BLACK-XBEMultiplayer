#!/usr/bin/env python3
"""Eight concurrent protocol clients over real TLS; no native game instances."""
import datetime
import hashlib
import json
from pathlib import Path
import socket
import ssl
import struct
import subprocess
import tempfile
import time
from tdm_auth_check import ca, leaf, command, fingerprint

ROOT = Path(__file__).resolve().parent.parent
HELLO = b'TDM1' + bytes([5, 0, 1, 0, 63, 0, 0, 0, 8, 4, 0, 0])


def frame(kind, payload):
    return b'TDG2' + struct.pack('<BBH', kind, 0, len(payload)) + payload


def exact(client, count):
    data = b''
    while len(data) < count:
        chunk = client.recv(count - len(data))
        if not chunk:
            raise EOFError('channel closed')
        data += chunk
    return data


def receive(client, expected):
    header = exact(client, 8)
    assert header[:4] == b'TDG2' and header[4] == expected and header[5] == 0, header
    return exact(client, struct.unpack_from('<H', header, 6)[0])


def state(client):
    client.sendall(frame(9, b'\0'))
    data = receive(client, 5)
    assert len(data) == 505
    return data


def wait_count(client, count):
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline:
        data = state(client)
        if data[32] == count:
            return data
        time.sleep(.02)
    raise AssertionError(f'participant count {data[32]} != {count}')


def run():
    paths = ['tools/tdm_persistent_check.py', 'tools/tdm_persistent_probe.cpp',
             'src/net/tdm/server_session.h', 'src/net/tdm/tls_transport.h',
             'src/net/tdm/tls_transport.cpp', 'src/net/tdm/gameplay_wire.h',
             'tests/test_tdm_tls_transport.cpp', 'tests/test_tdm_server_session.cpp',
             'src/net/tdm/tls_client.h','src/net/tdm/tls_client.cpp','tests/test_tdm_tls_client.cpp',
             'src/net/tdm/match_rules.h','tests/test_tdm_match_rules.cpp','tests/test_tdm_competitive_session.cpp',
             'src/net/tdm/motion_wire.h','tests/test_tdm_motion_wire.cpp','tests/test_tdm_gameplay_wire.cpp',
             'src/net/tdm/social_wire.h','tests/test_tdm_social_wire.cpp','src/net/tdm/social.h']
    source_hashes = {path: hashlib.sha256((ROOT/path).read_bytes()).hexdigest() for path in paths}
    report = {'scope': 'Linux persistent TLS1.3 sessions with eight concurrent protocol clients; '
                       'v5 social/Admin/team framing and input/root framing with zero-root fixture, server-owned pose/equipment and empty collision backend; no native gameplay or movement',
              'recorded_at': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'protocol_version': 5, 'required_capabilities': 63, 'cases': []}
    clients = []
    with tempfile.TemporaryDirectory(prefix='tdm-persistent-') as temporary:
        folder = Path(temporary)
        authority = ca(folder, 'authority')
        server_key, server_cert = leaf(folder, 'server', authority, 'serverAuth')
        leaves = [leaf(folder, f'client{i}', authority, 'clientAuth') for i in range(9)]
        binary = folder / 'probe'
        command(['clang++', '-std=c++20', '-O1', '-g', '-UNDEBUG', '-Wall', '-Wextra', '-Werror',
                 '-pthread', '-Isrc', 'tools/tdm_persistent_probe.cpp', 'src/net/tdm/tls_transport.cpp',
                 '-lssl', '-lcrypto', '-o', str(binary)])
        transport_test = folder / 'transport_test'
        command(['clang++', '-std=c++20', '-O1', '-g', '-UNDEBUG', '-Wall', '-Wextra', '-Werror',
                 '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-pthread', '-Isrc',
                 'tests/test_tdm_tls_transport.cpp', 'src/net/tdm/tls_transport.cpp',
                 '-lssl', '-lcrypto', '-o', str(transport_test)])
        command([str(transport_test), str(authority[1]), str(server_cert), str(server_key),
                 str(leaves[0][1]), str(leaves[0][0])])
        report['cases'].append('transport ASan/UBSan: fragmentation, coalescing, isolation, drain, overflow terminal and Stop')
        client_test = folder / 'client_test'
        command(['clang++', '-std=c++20', '-O1', '-g', '-UNDEBUG', '-Wall', '-Wextra', '-Werror',
                 '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-pthread', '-Isrc',
                 'tests/test_tdm_tls_client.cpp', 'src/net/tdm/tls_transport.cpp', 'src/net/tdm/tls_client.cpp',
                 '-lssl', '-lcrypto', '-o', str(client_test)])
        command([str(client_test), str(authority[1]), str(server_cert), str(server_key),
                 str(leaves[0][1]), str(leaves[0][0]), fingerprint(server_cert)])
        report['cases'].append('client ASan/UBSan: async TLS, hostname/pin, fragmentation, timeout, cancellation and queue bounds')
        process = subprocess.Popen([str(binary), str(server_cert), str(server_key), str(authority[1])],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            import selectors
            selector = selectors.DefaultSelector()
            selector.register(process.stdout, selectors.EVENT_READ)
            assert selector.select(10), 'server readiness timeout'
            line = process.stdout.readline().strip()
            assert line.startswith('PORT '), (line, process.poll())
            port = int(line.split()[1])

            def connect(index, hello=True):
                context = ssl.create_default_context(cafile=str(authority[1]))
                context.minimum_version = ssl.TLSVersion.TLSv1_3
                context.maximum_version = ssl.TLSVersion.TLSv1_3
                key, cert = leaves[index]
                context.load_cert_chain(str(cert), str(key))
                client = context.wrap_socket(socket.create_connection(('127.0.0.1', port), timeout=4),
                                             server_hostname='localhost')
                client.settimeout(4)
                clients.append(client)
                if hello:
                    client.sendall(frame(1, HELLO))
                return client

            peers = [connect(i) for i in range(8)]
            assigned = [receive(peer, 2) for peer in peers]
            assert len({a[:25] for a in assigned}) == 8
            assert sorted(a[41] for a in assigned) == [0]*4 + [1]*4
            assert sorted(a[24] for a in assigned) == list(range(8))
            for peer in peers:
                assert state(peer)[32] == 8
            report['cases'].append('eight authenticated concurrent channels; distinct owners and teams 4x4')
            ninth = connect(8)
            assert receive(ninth, 6) == b'\2'
            ninth.close()
            duplicate = connect(0)
            assert receive(duplicate, 6) == b'\3'
            duplicate.close()
            report['cases'].append('ninth and duplicate principal refused without removing active players')
            for version, capabilities in ((1, 1), (2, 7), (3, 15), (4, 31)):
                old = connect(8, hello=False)
                old.sendall(frame(1, b'TDM1' + bytes([version, 0, 1, 0, capabilities, 0, 0, 0, 8, 4, 0, 0])))
                assert receive(old, 6) == b'\1'
                old.close()
                assert state(peers[0])[32] == 8
                report['cases'].append(f'old v{version} protocol refused before admission while eight v5 players remain active')
            for peer in peers:
                peer.sendall(frame(12, b'\0'))
                roots = receive(peer, 11)
                assert len(roots) == 553 and roots[32] == 8
                root_entries = [roots[33 + i*65:33 + (i+1)*65] for i in range(8)]
                assert {entry[:41] for entry in root_entries} == {entry[:41] for entry in assigned}
                assert [entry[24] for entry in root_entries] == list(range(8))
                assert all(entry[41:] == bytes(24) for entry in root_entries)
            peers[0].sendall(frame(12, b'\0') + frame(7, struct.pack('<Q', 321)))
            assert receive(peers[0], 11)[32] == 8
            assert receive(peers[0], 8) == struct.pack('<Q', 321)
            report['cases'].append('v5 RootRequest serves bounded canonical zero-root fixtures to all peers; coalesced root request and ping remain ordered')
            # Client zero forges client one's life. Server must bind identity to channel zero.
            peers[0].sendall(frame(3, assigned[1][25:41] + struct.pack('<Q', 1)))
            reply = receive(peers[0], 4)
            assert reply[8] == 1 and struct.unpack_from('<I', reply, 11)[0] == 3
            payload = assigned[0][25:41] + struct.pack('<Q', 1)
            # Fragment frame across separate TLS application writes.
            for byte in frame(3, payload):
                peers[0].sendall(bytes([byte]))
            reply = receive(peers[0], 4)
            assert reply[8:11] == bytes([13, 0, 10]) and struct.unpack_from('<I', reply, 11)[0] == 2, reply
            peers[0].sendall(frame(3, payload) + frame(7, struct.pack('<Q', 123)))
            assert receive(peers[0], 4)[8] == 2
            assert receive(peers[0], 8) == struct.pack('<Q', 123)
            report['cases'].append('channel-bound intent; fragmented shot; replay rejected; coalesced shot and ping')
            # Send malformed header on one connection; others must stay usable.
            peers[7].sendall(b'TDG2' + struct.pack('<BBH', 3, 0, 65535))
            assert wait_count(peers[0], 7)[32] == 7
            replacement = connect(7)
            new_assigned = receive(replacement, 2)
            assert new_assigned[24] == assigned[7][24] and new_assigned[:25] != assigned[7][:25]
            assert new_assigned[25:41] != assigned[7][25:41]
            wait_count(peers[0], 8)
            report['cases'].append('malformed peer isolated; same slot reconnect receives new owner and life')
            # Abrupt TCP loss, rather than a client-selected leave command.
            peers[6].close()
            wait_count(peers[0], 7)
            pending = connect(8, hello=False)
            time.sleep(3.2)
            try:
                closed = pending.recv(1) == b''
            except (ConnectionError, ssl.SSLError):
                closed = True
            assert closed, 'unnegotiated channel did not expire'
            wait_count(peers[0], 7)
            report['cases'].append('unexpected disconnect revokes player; unnegotiated TLS channel expires')
            unauthenticated = connect(8, hello=False)
            unauthenticated.sendall(frame(12, b'\0'))
            assert unauthenticated.recv(1) == b''
            assert state(peers[0])[32] == 7
            invalid_root = connect(8)
            receive(invalid_root, 2)
            invalid_root.sendall(frame(12, b'\1'))
            assert invalid_root.recv(1) == b''
            wait_count(peers[0], 7)
            unsupported_input = connect(8)
            input_assigned = receive(unsupported_input, 2)
            input_payload = input_assigned[25:41] + struct.pack('<QffffI', 1, 0, 0, 0, 0, 0)
            assert len(input_payload) == 44
            unsupported_input.sendall(frame(10, input_payload))
            assert unsupported_input.recv(1) == b''
            wait_count(peers[0], 7)
            report['cases'].append('root request requires admitted channel and reserved zero; input framing recognized but unsupported fixture movement closes only its peer')
            report['passed'] = True
        finally:
            for client in clients:
                client.close()
            process.terminate()
            try:
                stdout, stderr = process.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                stdout, stderr = process.communicate()
                raise AssertionError('server failed to stop')
            if stderr:
                print(stderr)
            assert process.returncode == 0, (process.returncode, stdout, stderr)
    for path, digest in source_hashes.items():
        assert hashlib.sha256((ROOT/path).read_bytes()).hexdigest() == digest, f'source changed during persistent check: {path}'
    report['source_sha256'] = source_hashes
    output = ROOT / 'out/tdm-validation/persistent-session.json'
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    run()
