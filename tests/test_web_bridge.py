"""Wire interoperability against a real native host, through the local gateway.
Run server/web_bridge.py with --origin http://localhost:8103 and a running native
0.4.1 host, then: python3 tests/test_web_bridge.py ws://localhost:8765/black
This verifies transport/admission/chat, not a rendered multiplayer match.
"""
import asyncio
import struct
import sys
from websockets.asyncio.client import connect
from websockets.exceptions import InvalidStatus, ConnectionClosed

MAGIC = 0x424C4143
ORIGIN = 'http://localhost:8103'


def header(kind, player, sequence=1):
    return struct.pack('<IBBHI', MAGIC, kind, player, sequence, 0)


async def receive_kind(socket, kind):
    async with asyncio.timeout(12):
        while True:
            packet = await socket.recv()
            assert isinstance(packet, bytes) and len(packet) >= 12
            assert struct.unpack_from('<I', packet)[0] == MAGIC
            if packet[4] == 0:
                await socket.send(header(1, packet[5], struct.unpack_from('<H', packet, 6)[0]))
            if packet[4] == kind:
                return packet


async def join(socket, name):
    await socket.send(header(2, 255) + name.encode().ljust(32, b'\0') + struct.pack('<H', 3) + bytes(32))
    packet = await receive_kind(socket, 3)
    assert len(packet) >= 50 and 1 <= packet[12] <= 7
    assert struct.unpack_from('<H', packet, 47)[0] == 3 and packet[49] == 0
    return packet[12]


async def main(url):
    try:
        async with connect(url, origin='http://denied.invalid', subprotocols=['black-udp-v1']):
            raise AssertionError('Foreign origin accepted')
    except InvalidStatus as error:
        assert error.response.status_code == 403
    async with connect(url, origin=ORIGIN, subprotocols=['black-udp-v1']) as first:
        a = await join(first, 'WebBridge-A')
        async with connect(url, origin=ORIGIN, subprotocols=['black-udp-v1']) as second:
            b = await join(second, 'WebBridge-B')
            assert a != b, 'Browser peers share an upstream UDP identity'
            text = b'web-native-wire-check'
            await first.send(header(8, a, 2) + text.ljust(128, b'\0'))
            async with asyncio.timeout(12):
                while True:
                    chat = await receive_kind(second, 8)
                    if chat[12:].split(b'\0', 1)[0] == text:
                        assert chat[5] == a
                        break
            await second.send(header(7, b, 3))
        await first.send(header(7, a, 3))
    async with connect(url, origin=ORIGIN, subprotocols=['black-udp-v1']) as invalid:
        await invalid.send(b'not-a-native-packet')
        try:
            await invalid.recv()
            raise AssertionError('Invalid packet accepted')
        except ConnectionClosed as error:
            assert error.rcvd.code == 1008
    print('Native protocol3 through gateway: distinct peer admission, native chat relay, disconnect, origin and packet validation passed.')


asyncio.run(main(sys.argv[1]))
