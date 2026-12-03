// Browser anonymous player identity, preferences & join-ticket helper for BLACK Online 0.6 (Phase F4).
// Stores ONLY the technical anonymous session token and opaque public_id in localStorage
// under 'black-online-identity-v1' (never written to Emscripten /saves/E or exported in saves.mjs .zip).
// Contains ZERO service keys, JWT signing secrets, or webhook URLs.

export const IDENTITY_STORAGE_KEY = 'black-online-identity-v1';
export const DEFAULT_API_BASE = new URL('./api/v1', import.meta.url).pathname.replace(/\/$/, '');
const pendingIdentities = new Map();
let volatileIdentity = null;
function browserStorage() { try { return globalThis.localStorage; } catch { return null; } }
export const BKAU_MAGIC = 0x424B4155;
export const BKAR_MAGIC = 0x424B4152;
export const BKAR_BYTE_LENGTH = 48;

export function buildBkauFrame(ticket) {
  const ticketBytes = new TextEncoder().encode(String(ticket || ''));
  if (!ticketBytes.length || ticketBytes.length > 1536) {
    throw new Error('Invalid join ticket length for BKAU frame.');
  }
  const frame = new Uint8Array(8 + ticketBytes.length);
  const view = new DataView(frame.buffer);
  view.setUint32(0, BKAU_MAGIC, true);
  view.setUint16(4, 1, true);
  view.setUint16(6, ticketBytes.length, true);
  frame.set(ticketBytes, 8);
  return frame;
}

export function parseBkarFrame(buffer) {
  const bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
  if (bytes.byteLength !== BKAR_BYTE_LENGTH) return null;
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (view.getUint32(0, true) !== BKAR_MAGIC) return null;
  const status = view.getUint8(4);
  const flags = view.getUint16(6, true);
  const connectionId = view.getBigUint64(8, true).toString();
  let end = 16;
  while (end < 48 && bytes[end] !== 0) ++end;
  const publicId = new TextDecoder().decode(bytes.subarray(16, end));
  return { status, ok: status === 0, flags, connectionId, publicId };
}

export function buildCoopAuthFrame({ ticket, build = '0.6.0-wasm64', visibility = 'private' }) {
  return JSON.stringify({
    type: 'auth',
    ticket: String(ticket || ''),
    build: String(build || '0.6.0-wasm64'),
    visibility: visibility === 'public_notice' ? 'public_notice' : 'private',
  });
}

export function readStoredIdentity(storage = browserStorage(), key = IDENTITY_STORAGE_KEY) {
  if (!storage) return null;
  try {
    const raw = storage.getItem(key);
    if (!raw) return null;
    const parsed = JSON.parse(raw);
    if (!parsed || typeof parsed.accessToken !== 'string' || typeof parsed.publicId !== 'string') return null;
    return parsed;
  } catch {
    return null;
  }
}

export function writeStoredIdentity(identity, storage = browserStorage(), key = IDENTITY_STORAGE_KEY) {
  if (!storage) return;
  try {
    if (!identity) {
      storage.removeItem(key);
      return;
    }
    storage.setItem(
      key,
      JSON.stringify({
        accessToken: String(identity.accessToken || ''),
        refreshToken: String(identity.refreshToken || ''),
        publicId: String(identity.publicId || ''),
        nickname: String(identity.nickname || 'Operator').slice(0, 24),
        expiresAt: Number(identity.expiresAt || 0),
      })
    );
  } catch {}
}

export async function ensureAnonymousIdentity({
  nickname = 'Operator',
  apiBase = DEFAULT_API_BASE,
  fetchImpl = globalThis.fetch,
  storage = browserStorage(),
} = {}) {
  const key = `${IDENTITY_STORAGE_KEY}:${apiBase}`;
  if (pendingIdentities.has(key)) return pendingIdentities.get(key);
  const operation = async () => {
  const existing = readStoredIdentity(storage, key) || (volatileIdentity?.key === key ? volatileIdentity.identity : null);
  const nowSec = Math.floor(Date.now() / 1000);
  if (existing && existing.accessToken && existing.expiresAt > nowSec + 60) {
    return existing;
  }
  const safeNick = String(nickname || 'Operator').trim().slice(0, 24) || 'Operator';
  if (existing && !existing.refreshToken) throw new Error('This session cannot be renewed. Restore your saved credentials or explicitly reset the local identity.');
  const res = await fetchImpl(`${apiBase}/auth/${existing ? 'refresh' : 'anonymous'}`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(existing ? {refresh_token: existing.refreshToken} : { nickname: safeNick }),
    cache: 'no-store',
    signal: AbortSignal.timeout(10000),
  });
  if (!res.ok) {
    throw new Error(`Player authentication failed (${res.status}). Your saved identity has been preserved.`);
  }
  const body = await res.json();
  const identity = {
    accessToken: body.access_token,
    refreshToken: body.refresh_token,
    publicId: body.profile?.public_id || '',
    nickname: body.profile?.nickname || safeNick,
    expiresAt: nowSec + Number(body.expires_in || 3600),
  };
  if (!identity.accessToken || !identity.refreshToken || !identity.publicId || !(identity.expiresAt > nowSec)) throw new Error('Invalid authentication response.');
  writeStoredIdentity(identity, storage, key);
  volatileIdentity = {key, identity};
  return identity;
  };
  const promise = globalThis.navigator?.locks?.request
    ? navigator.locks.request(`black-identity:${key}`, operation)
    : operation();
  pendingIdentities.set(key, promise);
  try { return await promise; } finally { pendingIdentities.delete(key); }
}

export async function requestJoinTicket({
  accessToken,
  serverId,
  serverInstanceId,
  mode = 'tdm',
  roomAction = 'tdm_join',
  roomCode = null,
  apiBase = DEFAULT_API_BASE,
  fetchImpl = globalThis.fetch,
} = {}) {
  const res = await fetchImpl(`${apiBase}/sessions/join-ticket`, {
    method: 'POST',
    headers: {
      'Content-Type': 'application/json',
      Authorization: `Bearer ${accessToken}`,
    },
    body: JSON.stringify({
      server_id: serverId,
      server_instance_id: serverInstanceId,
      mode,
      room_action: roomAction,
      room_code: roomCode,
    }),
    cache: 'no-store',
    signal: AbortSignal.timeout(10000),
  });
  if (!res.ok) {
    throw new Error(`Join ticket request failed (${res.status}).`);
  }
  return await res.json();
}

export async function fetchPublicServersStatus({
  apiBase = DEFAULT_API_BASE,
  fetchImpl = globalThis.fetch,
} = {}) {
  const started = performance.now();
  const res = await fetchImpl(`${apiBase}/servers/status`, {
    method: 'GET',
    headers: { Accept: 'application/json' },
    cache: 'no-store',
    signal: AbortSignal.timeout(8000),
  });
  if (!res.ok) return { online: false, servers: [] };
  const body = await res.json();
  const pingMs = Math.max(1, Math.round(performance.now() - started));
  const servers = Array.isArray(body?.servers) ? body.servers : [];
  const primary = servers.find(s => s.mode === 'tdm' && s.available) || servers[0];
  if (!primary) return { online: false, servers: [] };
  return {
    online: true,
    name: primary.name || 'BLACK TDM 0.6',
    map: primary.map || '',
    players: Number(primary.slots_used || 0),
    maxPlayers: Number(primary.slots_max || 7),
    pingMs,
    flags: 1,
    serverId: primary.server_id,
    instanceId: primary.instance_id,
    servers,
  };
}
