// Lightweight WebSocket probe for native BLACK TDM servers using MsgType::InfoRequest (20)
// and MsgType::Info (21), matching src/net/network.h without joining a session.

export const PACKET_MAGIC = 0x424C4143;
export const MSG_INFO_REQUEST = 20;
export const MSG_INFO = 21;
export const INFO_REQUEST_BYTES = 76; // PacketHeader (12) + padding (64)
export const INFO_RESPONSE_MIN_BYTES = 73; // PacketHeader (12) + version(2) + players(1) + max(1) + flags(1) + name(32) + map(24)
export const INFO_FLAG_DEDICATED = 1 << 0;
export const INFO_FLAG_PASSWORD = 1 << 1;

export function buildInfoRequest(sequence = 1, timestampMs = Date.now() >>> 0) {
  const bytes = new Uint8Array(INFO_REQUEST_BYTES);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, PACKET_MAGIC, true);
  view.setUint8(4, MSG_INFO_REQUEST);
  view.setUint8(5, 0);
  view.setUint16(6, sequence & 0xFFFF, true);
  view.setUint32(8, timestampMs >>> 0, true);
  return bytes;
}

function readCString(bytes, offset, maxLen) {
  let end = offset;
  const limit = Math.min(bytes.length, offset + maxLen);
  while (end < limit && bytes[end] !== 0) ++end;
  return new TextDecoder().decode(bytes.subarray(offset, end)).trim();
}

export function parseInfoPacket(buffer) {
  const bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
  if (bytes.byteLength < INFO_RESPONSE_MIN_BYTES) return null;
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (view.getUint32(0, true) !== PACKET_MAGIC) return null;
  if (view.getUint8(4) !== MSG_INFO) return null;
  return {
    version: view.getUint16(12, true),
    players: view.getUint8(14),
    maxPlayers: view.getUint8(15),
    flags: view.getUint8(16),
    name: readCString(bytes, 17, 32),
    map: readCString(bytes, 49, 24),
  };
}

export function probeServer(address, { timeoutMs = 3000, WebSocketImpl = globalThis.WebSocket } = {}) {
  if (!address || !/^wss?:\/\//i.test(address) || !WebSocketImpl) {
    return Promise.resolve({ online: false, address: address || '' });
  }
  return new Promise(resolve => {
    let settled = false;
    let ws = null;
    let sentAt = 0;
    const finish = result => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      try { ws?.close(); } catch {}
      resolve(result);
    };
    const timer = setTimeout(() => finish({ online: false, address }), timeoutMs);
    try {
      ws = new WebSocketImpl(address, 'black-udp-v1');
      ws.binaryType = 'arraybuffer';
    } catch {
      finish({ online: false, address });
      return;
    }
    ws.addEventListener('open', () => {
      sentAt = performance.now();
      try { ws.send(buildInfoRequest()); } catch { finish({ online: false, address }); }
    });
    ws.addEventListener('message', event => {
      const info = parseInfoPacket(event.data);
      if (!info) return;
      const pingMs = sentAt ? Math.max(1, Math.round(performance.now() - sentAt)) : 0;
      finish({ online: true, address, pingMs, ...info });
    });
    ws.addEventListener('error', () => finish({ online: false, address }));
    ws.addEventListener('close', () => finish({ online: false, address }));
  });
}
