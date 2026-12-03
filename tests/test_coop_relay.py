"""The /coop relay of server/web_bridge.py: host + 2 joiners, routing, refusals, host leaving.
Run: python3 tests/test_coop_relay.py server/web_bridge.py (needs websockets)."""
import asyncio, json, struct, subprocess, sys, time
from websockets.asyncio.client import connect
MAGIC = 0x4F434B42  # the co-op datagrams' own magic, BKCO
URL = "ws://127.0.0.1:18799/coop"
ORIGIN = {"Origin": "http://localhost:9999"}
def pkt(peer, tag):
    return struct.pack("<I", peer) + struct.pack("<IBBHI", MAGIC, 3, 0, tag, 0)
async def open_(q):
    return await connect(URL + q, subprotocols=["black-coop-v1"], additional_headers=ORIGIN)
async def main():
    host = await open_("?role=host&build=b1"); w = json.loads(await host.recv()); code = room = w["room"]
    assert w == {"type": "room", "room": code, "peer": 1}, w
    a = await open_(f"?role=join&build=b1&room={code.lower()}"); assert json.loads(await a.recv())["peer"] == 2
    assert json.loads(await host.recv()) == {"type": "peer", "event": "join", "peer": 2}
    b = await open_(f"?role=join&build=b1&room={code}"); assert json.loads(await b.recv())["peer"] == 3
    await host.recv()
    await a.send(pkt(99, 7))                           # a joiner always reaches the host, as itself
    got = await host.recv(); assert struct.unpack_from("<I", got)[0] == 2 and struct.unpack_from("<H", got, 10)[0] == 7
    await host.send(pkt(3, 9))                          # the host reaches one joiner, as the host
    got = await b.recv(); assert struct.unpack_from("<I", got)[0] == 1 and struct.unpack_from("<H", got, 10)[0] == 9
    bad = await open_(f"?role=join&build=b2&room={code}"); assert "another version" in json.loads(await bad.recv())["message"]
    none = await open_("?role=join&build=b1&room=ZZZZZZ"); assert "No co-op room" in json.loads(await none.recv())["message"]
    # A joiner that stops reading (b: its client stops after 16 queued messages) must not
    # stall the host's frames to the others: flood b well past every buffer, then reach a.
    big = struct.pack("<I", 3) + struct.pack("<IBBHI", MAGIC, 3, 0, 1, 0) + bytes(2000)
    for _ in range(4000):
        await host.send(big)
    await host.send(pkt(2, 11))
    got = await asyncio.wait_for(a.recv(), 5)
    assert struct.unpack_from("<H", got, 10)[0] == 11, "the host's frame to a was held behind b"
    await a.close(); assert json.loads(await host.recv()) == {"type": "peer", "event": "leave", "peer": 2}
    await b.close()  # (the relay closes a peer that keeps its queue full: COOP_DROPS_CLOSE)
    assert json.loads(await host.recv()) == {"type": "peer", "event": "leave", "peer": 3}
    c = await open_(f"?role=join&build=b1&room={room}"); json.loads(await c.recv())
    await host.recv()  # its join
    await host.close(); w = json.loads(await c.recv()); assert w["type"] == "error" and "host left" in w["message"]
    print("relay test passed, room", room)
bridge = subprocess.Popen([sys.executable, sys.argv[1], "--no-require-auth", "--port", "18799", "--origin", "http://localhost:9999"])
try:
    time.sleep(1.0); asyncio.run(main())
finally:
    bridge.terminate()
