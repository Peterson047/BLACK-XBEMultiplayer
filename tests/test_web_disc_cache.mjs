// Automated regression tests for remote ISO OPFS caching, Web Locks, lossless
// migration, and #retry-launch remote loop avoidance (WEB-01 / WEB-02).
// Run: node tests/test_web_disc_cache.mjs [../web/remote-disc.mjs]
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';

const __dirname = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(__dirname, '..');

const N = 1024 * 1024;
const size = 20 * N + 123;
const tag = '"iso-1"';
const blockLength = i => Math.min(size, (i + 1) * N) - i * N;
const blockBytes = (i, salt = 0) => new Uint8Array(blockLength(i)).fill((i * 7 + salt) & 255);

// In-memory OPFS mock with configurable create/quota/move/contention failure modes.
class File_ {
  constructor(bytes) { this.bytes = bytes; }
  get size() { return this.bytes.length; }
  async arrayBuffer() { return this.bytes.slice().buffer; }
}

class FileHandle {
  constructor(dir, name) {
    this.kind = 'file';
    this.dir = dir;
    this.name = name;
  }
  async getFile() {
    if (!this.dir.files.has(this.name)) {
      throw Object.assign(new Error('NotFound'), { name: 'NotFoundError' });
    }
    return new File_(this.dir.files.get(this.name));
  }
  async createWritable() {
    if (this.dir.failNextWriteError) {
      const err = this.dir.failNextWriteError;
      this.dir.failNextWriteError = null;
      throw err;
    }
    if (this.dir.quotaFull) {
      throw Object.assign(new Error('quota exceeded'), { name: 'QuotaExceededError' });
    }
    let data = new Uint8Array(0);
    const self = this;
    return {
      async write(d) { data = new Uint8Array(d); },
      async close() { self.dir.files.set(self.name, data); },
      async abort() {},
    };
  }
  async move(target) {
    if (this.dir.failMoveOn?.has(this.name)) {
      throw Object.assign(new Error(`move failed on ${this.name}`), { name: 'QuotaExceededError' });
    }
    const data = this.dir.files.get(this.name);
    this.dir.files.delete(this.name);
    target.files.set(this.name, data);
    this.dir = target;
  }
}

class Dir {
  constructor() {
    this.kind = 'directory';
    this.files = new Map();
    this.dirs = new Map();
    this.quotaFull = false;
    this.failCreateDir = false;
    this.failNextWriteError = null;
    this.failMoveOn = null;
  }
  async getDirectoryHandle(name, { create } = {}) {
    if (create && this.failCreateDir) {
      throw Object.assign(new Error('quota creating dir'), { name: 'QuotaExceededError' });
    }
    if (!this.dirs.has(name)) {
      if (!create) throw Object.assign(new Error('NotFound'), { name: 'NotFoundError' });
      this.dirs.set(name, new Dir());
    }
    return this.dirs.get(name);
  }
  async getFileHandle(name, { create } = {}) {
    if (!this.files.has(name)) {
      if (!create) throw Object.assign(new Error('NotFound'), { name: 'NotFoundError' });
      // Real OPFS creates a 0-byte entry when { create: true } is called before writing.
      this.files.set(name, new Uint8Array(0));
    }
    return new FileHandle(this, name);
  }
  async removeEntry(name, { recursive } = {}) {
    if (this.dirs.has(name)) {
      if (!recursive && (this.dirs.get(name).files.size || this.dirs.get(name).dirs.size)) {
        throw new Error('not empty');
      }
      this.dirs.delete(name);
    } else {
      this.files.delete(name);
    }
  }
  async *entries() {
    for (const [n, d] of this.dirs) yield [n, d];
    for (const n of this.files.keys()) yield [n, new FileHandle(this, n)];
  }
}

// Proper Web Locks mock supporting shared, exclusive, and ifAvailable.
function createLocksMock() {
  const state = new Map(); // name -> { shared: number, exclusive: boolean }
  const entry = name => {
    if (!state.has(name)) state.set(name, { shared: 0, exclusive: false });
    return state.get(name);
  };
  return {
    snapshot() {
      return new Map([...state.entries()].filter(([, v]) => v.shared > 0 || v.exclusive));
    },
    async request(name, optsOrCb, maybeCb) {
      const opts = typeof optsOrCb === 'function' ? {} : (optsOrCb || {});
      const cb = typeof optsOrCb === 'function' ? optsOrCb : maybeCb;
      const mode = opts.mode || 'exclusive';
      const st = entry(name);
      const canAcquire = mode === 'shared' ? !st.exclusive : (!st.exclusive && st.shared === 0);
      if (!canAcquire) {
        if (opts.ifAvailable) return await cb(null);
        throw new Error(`Lock contention on ${name} (${mode})`);
      }
      if (mode === 'shared') st.shared++;
      else st.exclusive = true;
      try {
        return await cb({ name, mode });
      } finally {
        if (mode === 'shared') st.shared--;
        else st.exclusive = false;
      }
    },
  };
}

let root = new Dir();
let locks = createLocksMock();
let online = true;
const fetched = [];

Object.defineProperty(globalThis, 'navigator', {
  value: {
    storage: { getDirectory: async () => root },
    locks: {
      request: (...args) => locks.request(...args),
    },
  },
  configurable: true,
});

globalThis.fetch = async (url, { headers }) => {
  if (!online) throw new Error('offline');
  const [a, b] = headers.Range.slice(6).split('-').map(Number);
  const index = a / N;
  fetched.push(index);
  return {
    status: 206,
    headers: {
      get: h => (h === 'content-range' ? `bytes ${a}-${b}/${size}` : h === 'etag' ? tag : null),
    },
    arrayBuffer: async () => blockBytes(index).buffer,
    body: null,
  };
};

const targetModule = process.argv[2] || '../web/remote-disc.mjs';
const mod = await import(targetModule);
const { createDiscReader, discCacheName, adoptOldDiscCopies } = mod;
const settle = () => new Promise(r => setTimeout(r, 35));

let failures = 0;
const check = (ok, what) => {
  console.log((ok ? 'ok   ' : 'FAIL ') + what);
  if (!ok) failures++;
};

check(typeof discCacheName === 'function', 'discCacheName is exported');
check(typeof adoptOldDiscCopies === 'function', 'adoptOldDiscCopies is exported');

const name = typeof discCacheName === 'function' ? await discCacheName(tag, size) : 'black-disc-missing';

// 1. Read-after-write-failure (QuotaExceededError preserves OPFS reads, uncached blocks still fetch)
{
  root = new Dir();
  locks = createLocksMock();
  fetched.length = 0;
  const mine = await root.getDirectoryHandle(name, { create: true });
  mine.files.set('15', blockBytes(15));
  mine.quotaFull = true;
  const read = await createDiscReader({ url: 'x', size, tag });
  await read(0, 10);
  await settle();
  fetched.length = 0;
  const b15 = await read(15 * N, 10);
  await settle();
  check(!fetched.includes(15) && b15[0] === blockBytes(15)[0], 'read-after-write-failure: cached block 15 still served from OPFS with 0 fetches');
  const b12 = await read(12 * N, 10);
  check(b12.length === 10 && fetched.includes(12), 'read-after-write-failure: uncached block 12 still fetches from network');
  read.close?.();
}

// 2. {create: true} failure falls back to {create: false} read-only directory handle
{
  root = new Dir();
  locks = createLocksMock();
  fetched.length = 0;
  const mine = await root.getDirectoryHandle(name, { create: true });
  mine.files.set('15', blockBytes(15));
  mine.quotaFull = true;
  root.failCreateDir = true;
  const read = await createDiscReader({ url: 'x', size, tag });
  root.failCreateDir = false;
  fetched.length = 0;
  const b15 = await read(15 * N, 10);
  check(!fetched.includes(15) && b15[0] === blockBytes(15)[0], 'create:true failure falls back to create:false and reads block 15 from OPFS');
  const b12 = await read(12 * N, 10);
  check(b12.length === 10 && fetched.includes(12), 'create:false fallback still fetches uncached block 12 from network');
  read.close?.();
}

// 3. Transient NoModificationAllowedError contention does NOT permanently disable writable
{
  root = new Dir();
  locks = createLocksMock();
  fetched.length = 0;
  const mine = await root.getDirectoryHandle(name, { create: true });
  mine.failNextWriteError = Object.assign(new Error('concurrent lock'), { name: 'NoModificationAllowedError' });
  const read = await createDiscReader({ url: 'x', size, tag });
  await read(0, 10); // block 0 write fails transiently
  await settle();
  await read(15 * N, 10); // block 15 (outside readAhead(0)) should still be writable and cached to OPFS
  await settle();
  read.close?.();
  check(mine.files.has('15') && mine.files.get('15').length === blockLength(15), 'transient NoModificationAllowedError keeps writable enabled for block 15');

  // Open a fresh reader to confirm block 15 was persisted to OPFS
  fetched.length = 0;
  const read2 = await createDiscReader({ url: 'x', size, tag });
  const b15 = await read2(15 * N, 10);
  check(!fetched.includes(15) && b15[0] === blockBytes(15)[0], 'block 15 written after transient error is readable from OPFS by fresh reader');
  read2.close?.();
}

// 4. Failed fileHandle.move() preserves source directory and remaining blocks (failedMoves > 0 -> zero deletion)
if (typeof adoptOldDiscCopies === 'function') {
  root = new Dir();
  locks = createLocksMock();
  fetched.length = 0;
  const oldName = 'black-disc-' + 'a'.repeat(64);
  const old = await root.getDirectoryHandle(oldName, { create: true });
  for (const i of [0, 2, 5]) old.files.set(String(i), blockBytes(i));
  old.failMoveOn = new Set(['2']);
  const read = await createDiscReader({ url: 'https://site/releases/v1/disc/Black.iso', size, tag });
  await settle();
  await settle();
  const mine = root.dirs.get(name);
  check(root.dirs.has(oldName), 'failed move() preserves source directory');
  check(old.files.has('2') && old.files.get('2').length === blockLength(2) && mine?.files.has('0') && (old.files.has('5') || mine?.files.has('5')), 'failed move() preserves unmoved source block 2 and loses zero blocks');
  read.close?.();
} else {
  check(false, 'failed move() test skipped because adoptOldDiscCopies missing');
}

// 5. Shared Web Lock 'black-disc-use:<entry>' protects active legacy and v2 caches; unlocked legacy cleanup vs unlocked v2 preservation
if (typeof adoptOldDiscCopies === 'function') {
  root = new Dir();
  locks = createLocksMock();
  fetched.length = 0;
  const activeLegacy = 'black-disc-' + 'b'.repeat(64);
  const activeV2 = 'black-disc-v2-' + 'c'.repeat(64);
  const legacyDir = await root.getDirectoryHandle(activeLegacy, { create: true });
  legacyDir.files.set('0', blockBytes(0, 1));
  legacyDir.files.set('3', blockBytes(3, 1));
  const v2Dir = await root.getDirectoryHandle(activeV2, { create: true });
  v2Dir.files.set('0', blockBytes(0, 2));
  v2Dir.files.set('3', blockBytes(3, 2));

  // Hold shared locks simulating another active browser tab using both caches
  let releaseLegacy, releaseV2;
  const legacyLockPromise = locks.request(`black-disc-use:${activeLegacy}`, { mode: 'shared' }, () => new Promise(r => { releaseLegacy = r; }));
  const v2LockPromise = locks.request(`black-disc-use:${activeV2}`, { mode: 'shared' }, () => new Promise(r => { releaseV2 = r; }));
  await settle();

  const read = await createDiscReader({ url: 'x', size, tag });
  await settle();
  await settle();
  check(root.dirs.has(activeLegacy) && legacyDir.files.has('3'), 'shared lock protects active legacy cache from deletion');
  check(root.dirs.has(activeV2) && v2Dir.files.has('3'), 'shared lock protects active black-disc-v2 cache from deletion');

  // Verify createDiscReader itself holds its own shared lock and releases on close()
  const activeLocks = locks.snapshot();
  check(activeLocks.has(`black-disc-use:${name}`), 'createDiscReader holds shared Web Lock on its own cache directory');
  read.close?.();
  await settle();
  check(!locks.snapshot().has(`black-disc-use:${name}`), 'reader.close() releases shared Web Lock');

  // Release tab locks and run adoptOldDiscCopies directly while offline -> nothing deleted
  releaseLegacy();
  releaseV2();
  await Promise.all([legacyLockPromise, v2LockPromise]);

  online = false;
  const mine = await root.getDirectoryHandle(name, { create: true });
  const blockSize = i => blockLength(i);
  const offlineRes = await adoptOldDiscCopies(root, mine, {
    name,
    blocks: Math.ceil(size / N),
    blockSize,
    fetchBlock: async i => { throw new Error('offline'); },
  });
  check(root.dirs.has(activeLegacy) && root.dirs.has(activeV2), 'offline/fetchBlock error aborts migration without deleting unlocked caches');
  online = true;

  // Now online and unlocked: stale legacy cache of another ISO is cleaned up, while valid other v2 cache is preserved
  const onlineRes = await adoptOldDiscCopies(root, mine, {
    name,
    blocks: Math.ceil(size / N),
    blockSize,
    fetchBlock: async i => blockBytes(i),
  });
  check(!root.dirs.has(activeLegacy) && onlineRes.removed >= 1, 'unlocked non-matching legacy cache is cleaned up when online');
  check(root.dirs.has(activeV2) && v2Dir.files.has('3'), 'valid black-disc-v2 cache of another ISO is not blindly deleted');
} else {
  check(false, 'Web Lock migration tests skipped because adoptOldDiscCopies missing');
}

// 6. 0-byte / corrupt target block in disk does not cause valid source block in old to be skipped and deleted
if (typeof adoptOldDiscCopies === 'function') {
  root = new Dir();
  locks = createLocksMock();
  fetched.length = 0;
  const mine = await root.getDirectoryHandle(name, { create: true });
  mine.files.set('2', new Uint8Array(0)); // 0-byte corrupt target block!
  const oldName = 'black-disc-' + 'd'.repeat(64);
  const old = await root.getDirectoryHandle(oldName, { create: true });
  for (const i of [0, 2, 5]) old.files.set(String(i), blockBytes(i));

  const read = await createDiscReader({ url: 'https://site/disc/Black.iso', size, tag });
  await settle();
  await settle();
  const migratedBlock2 = mine.files.get('2');
  check(migratedBlock2 && migratedBlock2.length === blockLength(2) && migratedBlock2[0] === blockBytes(2)[0], '0-byte target block in disk is replaced with valid source block from old (not skipped and deleted)');
  check(!root.dirs.has(oldName) && mine.files.has('0') && mine.files.has('5'), 'complete valid migration removes legacy source after replacing corrupt target');
  read.close?.();
} else {
  check(false, '0-byte target block test skipped because adoptOldDiscCopies missing');
}

// 7. #retry-launch avoids infinite stale-remote-descriptor loop in web/app.mjs
{
  const appScript = `
import assert from 'node:assert/strict';

const listeners = new Map();
const elements = new Map();
function makeEl(id) {
  if (!elements.has(id)) {
    const classSet = new Set();
    elements.set(id, {
      id,
      value: 'auto',
      textContent: '',
      innerText: '',
      content: id === 'meta-disc' ? 'disc/Black.iso' : id === 'meta-bridge' ? 'black' : '',
      hidden: false,
      disabled: false,
      open: false,
      checked: true,
      files: [],
      dataset: {},
      style: {},
      children: [],
      options: [{ value: 'auto', textContent: 'Auto' }],
      parentElement: { classList: { add() {}, remove() {}, contains() { return false; } } },
      classList: {
        add: c => classSet.add(c),
        remove: c => classSet.delete(c),
        contains: c => classSet.has(c),
      },
      addEventListener(type, fn) {
        if (!this._ev) this._ev = new Map();
        if (!this._ev.has(type)) this._ev.set(type, []);
        this._ev.get(type).push(fn);
      },
      dispatch(type, extra = {}) {
        for (const fn of this._ev?.get(type) || []) fn({ currentTarget: this, target: this, preventDefault() {}, ...extra });
      },
      querySelector(sel) {
        if (sel === 'option[value="auto"]') return this.options[0];
        return makeEl(sel);
      },
      add(opt) { this.options.push(opt); },
      blur() {},
      focus() {},
      showModal() {},
      close() {},
      replaceChildren() {},
      append() {},
      cloneNode() { return makeEl(id + '-clone'); },
      replaceWith() {},
      transferControlToOffscreen() { return { kind: 'offscreen' }; },
      setAttribute() {},
      getBoundingClientRect() { return { width: 640, height: 480, left: 0, top: 0 }; },
      hasAttribute() { return false; },
    });
  }
  return elements.get(id);
}

const elBySel = sel => {
  if (sel === 'meta[name="black-disc"]') return makeEl('meta-disc');
  if (sel === 'meta[name="black-bridge"]') return makeEl('meta-bridge');
  return makeEl(sel);
};

globalThis.window = globalThis;
globalThis.addEventListener = (t, fn) => {
  if (!listeners.has(t)) listeners.set(t, []);
  listeners.get(t).push(fn);
};
globalThis.removeEventListener = () => {};
globalThis.dispatchEvent = () => {};
globalThis.CustomEvent = class CustomEvent { constructor(t, d) { this.type = t; this.detail = d?.detail; } };
globalThis.Node = { TEXT_NODE: 3 };
globalThis.NodeFilter = { SHOW_TEXT: 4 };
globalThis.Option = class Option { constructor(t, v) { this.textContent = t; this.value = v; } };
globalThis.MutationObserver = class { observe() {} disconnect() {} };
globalThis.ResizeObserver = class { observe() {} disconnect() {} };
globalThis.matchMedia = () => ({ matches: false, addEventListener() {}, removeEventListener() {} });
globalThis.devicePixelRatio = 1;
globalThis.requestAnimationFrame = () => 1;
globalThis.cancelAnimationFrame = () => {};
globalThis.localStorage = { getItem: () => null, setItem() {} };
globalThis.location = { href: 'https://example.test/', hostname: 'example.test', search: '', protocol: 'https:' };
globalThis.isSecureContext = true;
globalThis.crossOriginIsolated = true;
globalThis.SharedArrayBuffer = ArrayBuffer;
globalThis.document = {
  documentElement: makeEl('html'),
  body: makeEl('body'),
  hidden: false,
  visibilityState: 'visible',
  activeElement: null,
  pointerLockElement: null,
  fullscreenElement: null,
  querySelector: elBySel,
  querySelectorAll: () => [],
  createTreeWalker: () => ({ nextNode: () => null }),
  createElement: () => makeEl('created'),
  createDocumentFragment: () => ({ append() {} }),
  addEventListener() {},
  removeEventListener() {},
};
Object.defineProperty(globalThis, 'navigator', {
  value: {
    languages: ['en-US'],
    language: 'en-US',
    userAgent: 'node-test',
    gpu: { requestAdapter: async () => ({ info: { name: 'MockGPU' } }) },
    storage: { getDirectory: async () => { throw new Error('no opfs'); } },
  },
  configurable: true,
});

// Build a tiny fake XISO in memory so XboxDisc.open() and inspectBlack() succeed on the 1st launch,
// then fail during Worker launch, and check what #retry-launch does!
const SECTOR = 2048;
const MAGIC = 'MICROSOFT*XBOX*MEDIA';
const isoSize = 64 * SECTOR;
const isoBuf = new Uint8Array(isoSize);
const putAscii = (at, s) => { for (let i = 0; i < s.length; i++) isoBuf[at + i] = s.charCodeAt(i); };
const dv = new DataView(isoBuf.buffer);
putAscii(32 * SECTOR, MAGIC);
putAscii(32 * SECTOR + 0x7ec, MAGIC);
dv.setUint32(32 * SECTOR + 0x14, 33, true); // root sector 33
dv.setUint32(32 * SECTOR + 0x18, 128, true); // root dir size
// Root dir at sector 33: binary tree with default.xbe (left=0, right=12) and GlobData.bin
const dirAt = 33 * SECTOR;
dv.setUint16(dirAt + 0, 0, true); // left
dv.setUint16(dirAt + 2, 12, true); // right -> offset 48 bytes
dv.setUint32(dirAt + 4, 35, true); // default.xbe sector
dv.setUint32(dirAt + 8, 0x200, true); // size 512
isoBuf[dirAt + 12] = 0x20;
isoBuf[dirAt + 13] = 11;
putAscii(dirAt + 14, 'default.xbe');
const d2 = dirAt + 48;
dv.setUint16(d2 + 0, 0, true);
dv.setUint16(d2 + 2, 0, true);
dv.setUint32(d2 + 4, 36, true);
dv.setUint32(d2 + 8, 16, true);
isoBuf[d2 + 12] = 0x20;
isoBuf[d2 + 13] = 12;
putAscii(d2 + 14, 'GlobData.bin');
// XBE header at sector 35
const xbeAt = 35 * SECTOR;
dv.setUint32(xbeAt + 0, 0x48454258, true); // XBEH
dv.setUint32(xbeAt + 0x104, 0x10000, true); // base addr
dv.setUint32(xbeAt + 0x118, 0x10180, true); // cert addr -> offset 0x180
dv.setUint32(xbeAt + 0x180 + 8, 0x45410083, true); // BLACK Title ID
// Stub SHA-1 to US_SHA1 so normalizeXbe passes and Worker is spawned with msg.file.tag
const origDigest = crypto.subtle.digest.bind(crypto.subtle);
Object.defineProperty(crypto.subtle, 'digest', {
  value: async (alg, data) => {
    if (alg === 'SHA-1') return Uint8Array.from('c5bfed25449c8212d7a976f15246e87ead57713f'.match(/../g).map(h => parseInt(h, 16))).buffer;
    return origDigest(alg, data);
  },
  configurable: true,
});

let headCalls = 0;
const workerTags = [];
globalThis.fetch = async (url, opts = {}) => {
  if (opts.method === 'HEAD') {
    headCalls++;
    const tag = '"tag-v' + headCalls + '"';
    return {
      ok: true,
      status: 200,
      headers: { get: h => h === 'content-length' ? String(isoSize) : h === 'etag' ? tag : h === 'accept-ranges' ? 'bytes' : null },
    };
  }
  const range = opts.headers?.Range || '';
  const [a, b] = range.slice(6).split('-').map(Number);
  const tag = '"tag-v' + headCalls + '"';
  return {
    status: 206,
    headers: { get: h => h === 'content-range' ? 'bytes ' + a + '-' + b + '/' + isoSize : h === 'etag' ? tag : null },
    arrayBuffer: async () => isoBuf.slice(a, b + 1).buffer,
    body: null,
  };
};

globalThis.Worker = class MockWorker {
  postMessage(msg) {
    if (msg.type === 'start') {
      workerTags.push(msg.file?.tag);
      queueMicrotask(() => this.onmessage?.({ data: { type: 'error', message: 'A versão da ISO mudou' } }));
    }
  }
  terminate() {}
};

await import('./web/app.mjs');

// 1st click: Play Online -> HEAD #1 (tag-v1), fails in worker (after lastFile = file is set)
elBySel('#play-online').dispatch('click');
await new Promise(r => setTimeout(r, 80));
assert.equal(headCalls, 1, 'initial Play Online performs 1 HEAD');
assert.deepEqual(workerTags, ['"tag-v1"'], '1st Worker start received tag-v1');

// Click #retry-launch -> MUST call startOnline() (HEAD #2 with tag-v2), NOT reuse stale lastFile (tag-v1)!
elBySel('#retry-launch').dispatch('click');
await new Promise(r => setTimeout(r, 80));
if (headCalls !== 2 || workerTags[1] !== '"tag-v2"') {
  console.error('FAIL retry-launch reused stale lastFile; headCalls=' + headCalls + ' workerTags=' + JSON.stringify(workerTags));
  process.exit(1);
}
console.log('ok   retry-launch performs fresh HEAD instead of reusing stale remote lastFile:', workerTags.join(' -> '));
process.exit(0);
`;
  try {
    const out = execFileSync(process.execPath, ['--input-type=module', '-e', appScript], {
      cwd: repoRoot,
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'pipe'],
    });
    for (const line of out.trim().split('\n')) console.log(line);
  } catch (err) {
    console.log('FAIL #retry-launch remote loop check:');
    if (err.stdout) process.stdout.write(err.stdout);
    if (err.stderr) process.stderr.write(err.stderr);
    failures++;
  }
}

// 8. black-audio-processor.mjs clears SharedArrayBuffer references on 'reset'
{
  const audioCheck = `
let ProcessorClass = null;
globalThis.AudioWorkletProcessor = class {
  constructor() { this.port = { onmessage: null }; }
};
globalThis.registerProcessor = (name, cls) => { ProcessorClass = cls; };
await import('./web/black-audio-processor.mjs');
const proc = new ProcessorClass();
const sab = new SharedArrayBuffer(256);
new Int32Array(sab, 0, 4)[2] = 16;
proc.port.onmessage({ data: { type: 'init', buffer: sab, offset: 0 } });
if (!proc.header || !proc.samples || !proc.initialized) {
  console.error('FAIL audio processor did not initialize');
  process.exit(1);
}
proc.port.onmessage({ data: { type: 'reset' } });
if (proc.initialized !== false || proc.header !== null || proc.samples !== null) {
  console.error('FAIL audio processor reset retained SharedArrayBuffer views');
  process.exit(1);
}
console.log('ok   black-audio-processor reset releases SharedArrayBuffer views');
`;
  try {
    const out = execFileSync(process.execPath, ['--input-type=module', '-e', audioCheck], {
      cwd: repoRoot,
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'pipe'],
    });
    for (const line of out.trim().split('\n')) console.log(line);
  } catch (err) {
    console.log('FAIL black-audio-processor reset check:');
    if (err.stdout) process.stdout.write(err.stdout);
    if (err.stderr) process.stderr.write(err.stderr);
    failures++;
  }
}

if (failures) {
  console.log(`${failures} failed`);
  process.exit(1);
}
console.log('disc cache ok');
