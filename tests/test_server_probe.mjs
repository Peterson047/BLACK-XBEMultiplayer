import assert from 'node:assert/strict';
import {
  buildInfoRequest,
  parseInfoPacket,
  probeServer,
  PACKET_MAGIC,
  MSG_INFO_REQUEST,
  MSG_INFO,
  INFO_REQUEST_BYTES,
  INFO_RESPONSE_MIN_BYTES,
  INFO_FLAG_DEDICATED,
  INFO_FLAG_PASSWORD,
} from '../web/server-probe.mjs';

function makeInfoPacket({ version = 4, players = 2, maxPlayers = 7, flags = INFO_FLAG_DEDICATED, name = 'BLACK 0.6 Local', map = 'Veblensk City Street' } = {}) {
  const buf = new Uint8Array(INFO_RESPONSE_MIN_BYTES);
  const view = new DataView(buf.buffer);
  view.setUint32(0, PACKET_MAGIC, true);
  view.setUint8(4, MSG_INFO);
  view.setUint16(12, version, true);
  view.setUint8(14, players);
  view.setUint8(15, maxPlayers);
  view.setUint8(16, flags);
  const enc = new TextEncoder();
  buf.set(enc.encode(name).subarray(0, 31), 17);
  buf.set(enc.encode(map).subarray(0, 23), 49);
  return buf;
}

// 1. InfoRequest wire layout
const req = buildInfoRequest(7, 123456);
assert.equal(req.byteLength, INFO_REQUEST_BYTES);
const reqView = new DataView(req.buffer);
assert.equal(reqView.getUint32(0, true), PACKET_MAGIC);
assert.equal(reqView.getUint8(4), MSG_INFO_REQUEST);
assert.equal(reqView.getUint16(6, true), 7);
assert.equal(reqView.getUint32(8, true), 123456);

// 2. PacketInfo parse
const raw = makeInfoPacket({ players: 3, maxPlayers: 7, flags: INFO_FLAG_DEDICATED | INFO_FLAG_PASSWORD });
const parsed = parseInfoPacket(raw);
assert.deepEqual(parsed, {
  version: 4,
  players: 3,
  maxPlayers: 7,
  flags: INFO_FLAG_DEDICATED | INFO_FLAG_PASSWORD,
  name: 'BLACK 0.6 Local',
  map: 'Veblensk City Street',
});

// 3. Reject invalid/short packets
assert.equal(parseInfoPacket(new Uint8Array(20)), null);
const badMagic = makeInfoPacket();
badMagic[0] = 0x00;
assert.equal(parseInfoPacket(badMagic), null);
const badType = makeInfoPacket();
badType[4] = 19;
assert.equal(parseInfoPacket(badType), null);

// 4. probeServer roundtrip with mock WebSocket
class MockWebSocket extends EventTarget {
  constructor(url, protocol) {
    super();
    this.url = url;
    this.protocol = protocol;
    this.binaryType = 'blob';
    this.closed = false;
    queueMicrotask(() => this.dispatchEvent(new Event('open')));
  }
  send(data) {
    const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
    assert.equal(view.getUint8(4), MSG_INFO_REQUEST);
    const reply = makeInfoPacket({ players: 4, maxPlayers: 7, name: 'Test Arena', map: 'Naszran Cemetery' });
    queueMicrotask(() => this.dispatchEvent(new MessageEvent('message', { data: reply.buffer })));
  }
  close() { this.closed = true; }
}

const ok = await probeServer('ws://localhost:8103/black', { WebSocketImpl: MockWebSocket, timeoutMs: 500 });
assert.equal(ok.online, true);
assert.equal(ok.name, 'Test Arena');
assert.equal(ok.map, 'Naszran Cemetery');
assert.equal(ok.players, 4);
assert.equal(ok.maxPlayers, 7);
assert.ok(ok.pingMs >= 1);

// 5. Invalid URL fails cleanly offline
const badUrl = await probeServer('http://localhost:8103/black', { WebSocketImpl: MockWebSocket });
assert.equal(badUrl.online, false);

console.log('server-probe: all checks passed');
