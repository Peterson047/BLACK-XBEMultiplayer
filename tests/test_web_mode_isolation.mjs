// Automated Node regression tests for Web Mode Isolation & Teardown (ISO-01).
// Tests web/multiplayer.mjs (reset(), no unconditional panel auto-open on ready())
// and web/game-worker.mjs (network-leave / network-join transport & relay cleanup).
import assert from 'node:assert/strict';
import { registerHooks } from 'node:module';

function makeElement(tag = 'div') {
  const listeners = new Map();
  return {
    tagName: tag.toUpperCase(),
    dataset: {},
    style: {},
    value: '',
    content: '',
    addEventListener(type, fn) {
      if (!listeners.has(type)) listeners.set(type, []);
      listeners.get(type).push(fn);
    },
    dispatch(type, evt = {}) {
      for (const fn of listeners.get(type) || []) fn(evt);
    },
    focus() { globalThis.document.activeElement = this; },
    blur() { if (globalThis.document.activeElement === this) globalThis.document.activeElement = null; },
    getBoundingClientRect() { return { left: 0, top: 0, width: 1280, height: 720 }; },
  };
}

// 1. Test web/multiplayer.mjs
{
  const screenEl = makeElement('canvas');
  const displayEl = makeElement('div');
  const onlineEl = makeElement('div');
  const imeEl = makeElement('input');
  const onlineMenuEl = makeElement('button');
  const bridgeMeta = makeElement('meta');
  bridgeMeta.content = 'https://example.test/black';

  const selectors = new Map([
    ['#screen', screenEl],
    ['#game-display', displayEl],
    ['#online', onlineEl],
    ['#native-text-input', imeEl],
    ['#online-menu', onlineMenuEl],
    ['meta[name="black-bridge"]', bridgeMeta],
  ]);

  const winListeners = new Map();
  globalThis.window = {
    addEventListener(type, fn) {
      if (!winListeners.has(type)) winListeners.set(type, []);
      winListeners.get(type).push(fn);
    },
    dispatchEvent(evt) {
      for (const fn of winListeners.get(evt.type) || []) fn(evt);
    },
  };
  globalThis.document = {
    activeElement: null,
    pointerLockElement: null,
    querySelector(sel) { return selectors.get(sel) || null; },
  };
  const storage = new Map();
  globalThis.localStorage = {
    getItem(k) { return storage.has(k) ? storage.get(k) : null; },
    setItem(k, v) { storage.set(k, String(v)); },
  };
  globalThis.location = { href: 'https://example.test/', host: 'example.test', protocol: 'https:' };
  globalThis.devicePixelRatio = 1;

  const { attachMultiplayer } = await import('../web/multiplayer.mjs');
  const sent = [];
  const blockCalls = [];
  let releaseCount = 0;

  const mp = attachMultiplayer(msg => sent.push(msg), {
    releasePointer: () => { releaseCount++; },
    blockInput: v => blockCalls.push(v),
    density: () => 1,
  });

  // Boot ready() must NOT unconditionally force-open the TDM network panel.
  mp.ready();
  assert.ok(sent.some(m => m.type === 'interface-language'), 'ready() sends interface-language');
  assert.ok(sent.some(m => m.type === 'network-preferences'), 'ready() sends network-preferences');
  assert.equal(
    sent.some(m => m.type === 'network-panel' && m.open === true),
    false,
    'ready() must NOT unconditionally send network-panel open:true at boot'
  );

  // Simulate active TDM match UI state
  mp.resize({ width: 1920, height: 1080 });
  mp.state({ blocked: true, text: true, capturing: true });
  mp.update({ canPlay: true, generation: 3, matchPhase: 2, connected: true, arsenal: true, loadoutStage: 1 });
  assert.equal(onlineEl.dataset.uiBlocked, 'true');
  assert.equal(onlineEl.dataset.textEntry, 'true');
  assert.equal(onlineEl.dataset.connected, 'true');
  assert.equal(onlineEl.dataset.canPlay, 'true');
  assert.equal(imeEl.value, '');
  imeEl.value = 'typed-text';

  // F10 is suppressed while capturing is true
  sent.length = 0;
  globalThis.window.dispatchEvent({ type: 'keydown', code: 'F10', keyCode: 121, key: 'F10', repeat: false, preventDefault() {} });
  assert.equal(sent.some(m => m.type === 'network-panel'), false, 'F10 suppressed while capturing');

  // reset() must exist and clear blocked, text, capturing, languageReady, output, and #online.dataset.*
  assert.equal(typeof mp.reset, 'function', 'attachMultiplayer must return reset()');
  mp.reset();

  assert.equal(blockCalls.at(-1), false, 'reset() must unblock input');
  assert.deepEqual(Object.keys(onlineEl.dataset), [], 'reset() must clear #online.dataset.*');
  assert.equal(screenEl.style.cursor, '', 'reset() must clear cursor style');
  assert.equal(imeEl.value, '', 'reset() must clear IME input value');

  // languageReady must be cleared by reset()
  sent.length = 0;
  globalThis.window.dispatchEvent({ type: 'black-interface-language' });
  assert.equal(sent.some(m => m.type === 'interface-language'), false, 'reset() must clear languageReady');

  // capturing must be cleared by reset() (F10 works again)
  globalThis.window.dispatchEvent({ type: 'keydown', code: 'F10', keyCode: 121, key: 'F10', repeat: false, preventDefault() {} });
  assert.equal(sent.some(m => m.type === 'network-panel' && m.toggle === true), true, 'reset() must clear capturing');

  // output must be cleared by reset() (mousemove uses 1:1 coords, not 1920/1280 scaling)
  sent.length = 0;
  globalThis.window.dispatchEvent({ type: 'mousemove', clientX: 640, clientY: 360 });
  const moveEvt = sent.find(m => m.type === 'native-ui-event' && m.kind === 0);
  assert.ok(moveEvt, 'mousemove sends native-ui-event');
  assert.equal(moveEvt.x, 640, 'reset() must clear cached output width');
  assert.equal(moveEvt.y, 360, 'reset() must clear cached output height');

  console.log('ok   web/multiplayer.mjs ready() and reset() isolation');
}

// 2. Test web/game-worker.mjs transport & leave cleanup
{
  const posted = [];
  let mockRuntime = null;
  const createdTransports = [];

  registerHooks({
    load(url, context, nextLoad) {
      if (url.endsWith('/web/native-game-worker.mjs')) {
        return {
          format: 'module',
          shortCircuit: true,
          source: 'export async function startNativeGame() { return globalThis.__mockWorkerRuntime; }',
        };
      }
      if (url.endsWith('/web/network-transport.mjs')) {
        return {
          format: 'module',
          shortCircuit: true,
          source: `
            export function createPacketTransport(runtime, address, notify) {
              const t = {
                address,
                opened: 0,
                closed: 0,
                notify,
                open() { this.opened++; return true; },
                close() { this.closed++; },
                send() { return true; }
              };
              globalThis.__createdTransports.push(t);
              return t;
            }
          `,
        };
      }
      return nextLoad(url, context);
    },
  });

  globalThis.__createdTransports = createdTransports;
  globalThis.setInterval = () => 0;
  globalThis.self = {
    addEventListener() {},
    postMessage(msg) { posted.push(msg); },
    onmessage: null,
  };

  let leaveCalls = 0;
  let joinReturn = 1;
  let relayCloseCalls = 0;
  let openTransportCalls = 0;

  mockRuntime = {
    _black_web_resize() {},
    _black_web_render_quality() {},
    _black_web_network_configure() { return 1; },
    _black_web_mp_leave() { leaveCalls++; },
    _black_web_mp_join() { return joinReturn; },
    ccall(name) {
      if (name === 'black_web_mp_join') {
        if (this.blackOpenTransport) this.blackOpenTransport('wss://native.test/black');
        else this.blackPacketTransport?.open?.();
        return joinReturn;
      }
      return 0;
    },
    blackCoopRelay: {
      close() { relayCloseCalls++; },
    },
    blackPacketTransport: null,
    blackOpenTransport: null,
  };
  globalThis.__mockWorkerRuntime = mockRuntime;

  await import('../web/game-worker.mjs');
  assert.equal(typeof globalThis.self.onmessage, 'function');

  // Start worker runtime
  await globalThis.self.onmessage({ data: { type: 'start', backend: 'native', displaySize: { width: 1280, height: 720 } } });

  // Case A: Fallback path (without blackOpenTransport)
  await globalThis.self.onmessage({ data: { type: 'network-join', address: 'wss://srv1.test/black', name: 'P1', password: '' } });
  assert.equal(createdTransports.length, 1);
  const t1 = createdTransports[0];
  assert.equal(t1.opened, 1);
  assert.equal(mockRuntime.blackPacketTransport, t1);

  // Re-joining must close t1 before creating t2
  await globalThis.self.onmessage({ data: { type: 'network-join', address: 'wss://srv2.test/black', name: 'P1', password: '' } });
  assert.equal(createdTransports.length, 2);
  const t2 = createdTransports[1];
  assert.equal(t1.closed >= 1, true, 'previous blackPacketTransport must be closed before second network-join');
  assert.equal(t2.opened, 1);
  assert.equal(mockRuntime.blackPacketTransport, t2);

  // network-leave must call _black_web_mp_leave, close blackPacketTransport, clear it, and close blackCoopRelay
  const prevLeave = leaveCalls;
  const prevRelayClose = relayCloseCalls;
  await globalThis.self.onmessage({ data: { type: 'network-leave' } });
  assert.equal(leaveCalls, prevLeave + 1, 'network-leave calls _black_web_mp_leave');
  assert.equal(t2.closed >= 1, true, 'network-leave closes blackPacketTransport');
  assert.equal(mockRuntime.blackPacketTransport, null, 'network-leave clears blackPacketTransport');
  assert.equal(relayCloseCalls, prevRelayClose + 1, 'network-leave closes blackCoopRelay');

  // Case B: Native path (with blackOpenTransport, like native-game-worker.mjs)
  createdTransports.length = 0;
  mockRuntime.blackOpenTransport = address => {
    openTransportCalls++;
    mockRuntime.blackPacketTransport?.close?.();
    const t = { address, opened: 1, closed: 0, open() { return true; }, close() { this.closed++; } };
    mockRuntime.blackPacketTransport = t;
    return true;
  };

  await globalThis.self.onmessage({ data: { type: 'network-join', address: 'wss://srv3.test/black', name: 'P2', password: '' } });
  assert.equal(createdTransports.length, 0, 'must NOT create duplicate unopened createPacketTransport when blackOpenTransport exists');
  assert.equal(openTransportCalls, 1);
  assert.ok(mockRuntime.blackPacketTransport);
  const t3 = mockRuntime.blackPacketTransport;

  // Failed join must clean up transport opened during attempt
  joinReturn = 0;
  posted.length = 0;
  await globalThis.self.onmessage({ data: { type: 'network-join', address: 'wss://srv4.test/black', name: 'P2', password: '' } });
  assert.equal(t3.closed >= 1, true, 'previous transport closed on new join');
  assert.equal(mockRuntime.blackPacketTransport, null, 'failed join clears blackPacketTransport');
  assert.ok(posted.some(m => m.type === 'network-error'), 'failed join posts network-error');

  console.log('ok   web/game-worker.mjs transport and leave isolation');
}

console.log('web mode isolation tests passed');
