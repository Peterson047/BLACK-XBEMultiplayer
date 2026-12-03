// Credentials remain in the page. The game worker receives only short-lived join tickets.
import {DEFAULT_API_BASE, ensureAnonymousIdentity, requestJoinTicket, fetchPublicServersStatus} from './identity.mjs';
import {createPacketTransport} from './network-transport.mjs';
import {createCoopRelay} from './coop-relay.mjs';

export async function resolveSessionTicket({mode, address = '', roomAction, roomCode = null, nickname = 'Operator'}, {
  apiBase = DEFAULT_API_BASE, fetchImpl = globalThis.fetch, storage, base = globalThis.location?.href,
} = {}) {
  if (!['tdm', 'coop'].includes(mode)) throw new Error('Unsupported session mode.');
  const page = new URL(base);
  if (address) {
    const target = new URL(address, page);
    if (!['ws:', 'wss:'].includes(target.protocol) || target.host !== page.host || target.username || target.password) {
      throw new Error('Authenticated sessions require this release’s own gateway.');
    }
    const expected = new URL('./black', page).pathname;
    if (target.pathname !== expected || target.search || target.hash) throw new Error('Gateway does not belong to this candidate.');
  }
  const status = await fetchPublicServersStatus({apiBase, fetchImpl});
  const server = status.servers.find(s => s.mode === mode && s.available);
  if (!server) throw new Error('The selected game service is unavailable.');
  const identity = await ensureAnonymousIdentity({nickname, apiBase, fetchImpl, storage});
  const ticket = await requestJoinTicket({accessToken: identity.accessToken, serverId: server.server_id,
    serverInstanceId: server.instance_id, mode, roomAction: roomAction || (mode === 'tdm' ? 'tdm_join' : 'coop_join'),
    roomCode, apiBase, fetchImpl});
  if (typeof ticket.ticket !== 'string' || !ticket.ticket) throw new Error('The server returned no join ticket.');
  return ticket.ticket;
}

const clients = new WeakMap();
export function ticketRequester(scope = globalThis.self) {
  if (clients.has(scope)) return clients.get(scope);
  let sequence = 0;
  const pending = new Map();
  scope.addEventListener('message', ({data}) => {
    if (data?.type !== 'identity-ticket-response') return;
    const request = pending.get(data.id);
    if (!request) return;
    pending.delete(data.id); clearTimeout(request.timer);
    if (data.error) request.reject(new Error(String(data.error)));
    else if (typeof data.ticket === 'string' && data.ticket) request.resolve(data.ticket);
    else request.reject(new Error('Invalid authentication response.'));
  });
  const request = payload => new Promise((resolve, reject) => {
    if (pending.size >= 4) { reject(new Error('Too many pending authentication requests.')); return; }
    const id = ++sequence;
    const timer = setTimeout(() => {pending.delete(id); reject(new Error('Player authentication timed out.'));}, 30000);
    pending.set(id, {resolve, reject, timer});
    scope.postMessage({type:'identity-ticket-request', id, ...payload});
  });
  clients.set(scope, request);
  return request;
}

// Native callbacks are synchronous: start authentication and let the native network
// retry its packets while the asynchronous ticket/WS handshake completes.
export function deferredTransport(requestTicket, createTransport, notify) {
  let current = null, generation = 0, opened = false;
  return {
    open(payload) {
      this.close(); opened = true; const attempt = generation;
      Promise.resolve().then(() => requestTicket(payload)).then(ticket => {
        if (!opened || generation !== attempt) return;
        current = createTransport(ticket);
        if (!current.open()) throw new Error('The authenticated gateway could not be opened.');
      }).catch(error => {
        if (!opened || generation !== attempt) return;
        current?.close(); current = null; opened = false;
        notify({state:'transport-error', message:error.message});
      });
      return true;
    },
    send(bytes) { return current?.send(bytes) || false; },
    close() { ++generation; opened = false; current?.close(); current = null; },
  };
}

export function authenticatedPacketTransport(runtime, address, notify, request = ticketRequester()) {
  const transport = deferredTransport(request, ticket => createPacketTransport(runtime, address, notify, {joinTicket:ticket}), notify);
  return {...transport, open() { return transport.open({mode:'tdm', address, roomAction:'tdm_join'}); }};
}

export function authenticatedCoopRelay(runtime, notify, request = ticketRequester()) {
  let transport = null;
  return {
    open(host, room, build) {
      this.close();
      const payload = {mode:'coop', roomAction:host ? 'coop_host' : 'coop_join', roomCode:host ? null : String(room || '').trim().toUpperCase()};
      transport = deferredTransport(request, ticket => {
        const relay = createCoopRelay(runtime, notify);
        return {open:() => relay.open(host, room, build, {joinTicket:ticket}), send:bytes => relay.send(bytes), close:() => relay.close()};
      }, info => notify({...info, state:'coop-error'}));
      return transport.open(payload);
    },
    send(bytes) { return transport?.send(bytes) || false; },
    close() { transport?.close(); transport = null; },
  };
}
