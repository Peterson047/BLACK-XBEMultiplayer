// Browser saves. The game writes its hard disk under /saves (MEMFS); only partition E
// (UDATA/TDATA: profiles and progress) is kept. A worker mirrors it into IndexedDB so it
// survives a reload; the page exports/imports it as a plain .zip file.
const DB = 'black-saves', STORE = 'files', ROOT = '/saves/E';
const MAX_TOTAL = 64 * 1024 * 1024;

function openDb() {
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(DB, 1);
    request.onupgradeneeded = () => request.result.createObjectStore(STORE);
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
  });
}
const done = tx => new Promise((resolve, reject) => { tx.oncomplete = resolve; tx.onerror = tx.onabort = () => reject(tx.error); });

// {path: Uint8Array}, paths relative to partition E, '/'-separated, no leading slash.
export async function readStoredSaves() {
  const db = await openDb();
  try {
    const tx = db.transaction(STORE, 'readonly'), store = tx.objectStore(STORE), files = {};
    await new Promise((resolve, reject) => {
      const cursor = store.openCursor();
      cursor.onsuccess = () => { const c = cursor.result; if (!c) return resolve(); files[c.key] = new Uint8Array(c.value); c.continue(); };
      cursor.onerror = () => reject(cursor.error);
    });
    return files;
  } finally { db.close(); }
}
export async function writeStoredSaves(files) {
  const db = await openDb();
  try {
    const tx = db.transaction(STORE, 'readwrite'), store = tx.objectStore(STORE);
    store.clear();
    for (const [path, data] of Object.entries(files)) store.put(data, path);
    await done(tx);
  } finally { db.close(); }
}

function safePath(path) {
  const parts = String(path).replace(/\\/g, '/').split('/').filter(Boolean);
  if (!parts.length || parts.some(p => p === '.' || p === '..' || /[\0:]/.test(p))) return null;
  return parts.join('/');
}

// ---- worker side (Emscripten FS) ----
function walk(FS, dir, prefix, out) {
  for (const name of FS.readdir(dir)) {
    if (name === '.' || name === '..') continue;
    const full = `${dir}/${name}`, rel = prefix ? `${prefix}/${name}` : name, stat = FS.stat(full);
    if (FS.isDir(stat.mode)) walk(FS, full, rel, out);
    else if (FS.isFile(stat.mode)) out.push({full, rel, size: stat.size, mtime: +stat.mtime});
  }
  return out;
}
export function snapshotFS(FS) {
  const files = {};
  try { for (const f of walk(FS, ROOT, '', [])) files[f.rel] = FS.readFile(f.full); } catch {}
  return files;
}
export function writeFS(FS, files) {
  try { FS.analyzePath(ROOT).exists && removeTree(FS, ROOT); } catch {}
  FS.mkdirTree(ROOT);
  for (const [path, data] of Object.entries(files)) {
    const rel = safePath(path); if (!rel) continue;
    const at = rel.lastIndexOf('/');
    if (at > 0) FS.mkdirTree(`${ROOT}/${rel.slice(0, at)}`);
    FS.writeFile(`${ROOT}/${rel}`, data);
  }
}
function removeTree(FS, dir) {
  for (const name of FS.readdir(dir)) {
    if (name === '.' || name === '..') continue;
    const full = `${dir}/${name}`;
    if (FS.isDir(FS.stat(full).mode)) { removeTree(FS, full); FS.rmdir(full); } else FS.unlink(full);
  }
}
function signature(FS) {
  try { return walk(FS, ROOT, '', []).map(f => `${f.rel}:${f.size}:${f.mtime}`).sort().join('|'); } catch { return ''; }
}
// Before boot: put the stored saves back. Then mirror changes once they settle
// (same listing on two checks in a row, so a save in progress is not caught half written).
export async function attachSaves(FS, report = () => {}) {
  let restored = 0;
  try { const files = await readStoredSaves(); writeFS(FS, files); restored = Object.keys(files).length; }
  catch (error) { report(`Saves locais indisponíveis: ${error.message}`, true); }
  let stored = signature(FS), seen = stored, busy = false, stopped = false;
  const timer = setInterval(async () => {
    if (busy || stopped) return;
    const now = signature(FS);
    if (now !== seen) { seen = now; return; }
    if (now === stored) return;
    busy = true;
    try {
      const files = snapshotFS(FS), total = Object.values(files).reduce((n, d) => n + d.length, 0);
      if (total > MAX_TOTAL) throw new Error('saves maiores que 64 MiB');
      await writeStoredSaves(files); stored = now;
      if (!stopped) self.postMessage({type: 'saves-stored', files: Object.keys(files).length, bytes: total});
    } catch (error) { if (!stopped) report(`Não foi possível guardar os saves: ${error.message}`, true); }
    finally { busy = false; }
  }, 1500);
  return {
    restored,
    async replace(files) { writeFS(FS, files); await writeStoredSaves(snapshotFS(FS)); stored = seen = signature(FS); },
    stop() { stopped = true; clearInterval(timer); },
  };
}

// ---- page side: .zip (store) export, .zip (store/deflate) import ----
const CRC = (() => { const t = new Uint32Array(256); for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1; t[n] = c >>> 0; } return t; })();
const crc32 = data => { let c = ~0; for (const b of data) c = CRC[(c ^ b) & 255] ^ (c >>> 8); return ~c >>> 0; };
export function zipFiles(files) {
  const enc = new TextEncoder(), parts = [], central = [];
  let offset = 0;
  for (const [path, data] of Object.entries(files)) {
    const name = enc.encode(path), crc = crc32(data);
    const local = new DataView(new ArrayBuffer(30));
    local.setUint32(0, 0x04034b50, true); local.setUint16(4, 20, true); local.setUint16(6, 0x0800, true); local.setUint16(12, 0x21, true);
    local.setUint32(14, crc, true); local.setUint32(18, data.length, true); local.setUint32(22, data.length, true); local.setUint16(26, name.length, true);
    parts.push(local.buffer, name, data);
    const entry = new DataView(new ArrayBuffer(46));
    entry.setUint32(0, 0x02014b50, true); entry.setUint16(4, 20, true); entry.setUint16(6, 20, true); entry.setUint16(8, 0x0800, true); entry.setUint16(14, 0x21, true);
    entry.setUint32(16, crc, true); entry.setUint32(20, data.length, true); entry.setUint32(24, data.length, true); entry.setUint16(28, name.length, true);
    entry.setUint32(42, offset, true);
    central.push(entry.buffer, name);
    offset += 30 + name.length + data.length;
  }
  const size = central.reduce((n, p) => n + p.byteLength, 0), end = new DataView(new ArrayBuffer(22)), count = Object.keys(files).length;
  end.setUint32(0, 0x06054b50, true); end.setUint16(8, count, true); end.setUint16(10, count, true); end.setUint32(12, size, true); end.setUint32(16, offset, true);
  return new Blob([...parts, ...central, end.buffer], {type: 'application/zip'});
}
export async function unzipFiles(buffer) {
  const bytes = new Uint8Array(buffer), view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength), dec = new TextDecoder();
  let end = -1;
  for (let i = bytes.length - 22; i >= Math.max(0, bytes.length - 65557); i--) if (view.getUint32(i, true) === 0x06054b50) { end = i; break; }
  if (end < 0) throw new Error('arquivo .zip inválido');
  const count = view.getUint16(end + 10, true);
  let at = view.getUint32(end + 16, true), total = 0;
  const files = {};
  for (let i = 0; i < count; i++) {
    if (view.getUint32(at, true) !== 0x02014b50) throw new Error('índice do .zip corrompido');
    const method = view.getUint16(at + 10, true), crc = view.getUint32(at + 16, true), packed = view.getUint32(at + 20, true), size = view.getUint32(at + 24, true);
    const nameLength = view.getUint16(at + 28, true), extra = view.getUint16(at + 30, true), comment = view.getUint16(at + 32, true), local = view.getUint32(at + 42, true);
    const name = dec.decode(bytes.subarray(at + 46, at + 46 + nameLength));
    at += 46 + nameLength + extra + comment;
    if (name.endsWith('/')) continue;
    const path = safePath(name); if (!path) throw new Error(`caminho inválido no .zip: ${name}`);
    if ((total += size) > MAX_TOTAL) throw new Error('saves maiores que 64 MiB');
    const start = local + 30 + view.getUint16(local + 26, true) + view.getUint16(local + 28, true);
    let data = bytes.slice(start, start + packed);
    if (method === 8) data = new Uint8Array(await new Response(new Blob([data]).stream().pipeThrough(new DecompressionStream('deflate-raw'))).arrayBuffer());
    else if (method !== 0) throw new Error(`compressão não suportada (${method})`);
    if (data.length !== size || crc32(data) !== crc) throw new Error(`arquivo corrompido no .zip: ${name}`);
    files[path] = data;
  }
  const names = Object.keys(files);
  if (!names.length) throw new Error('o .zip não tem nenhum save');
  // Accept a zip of the partition folder itself (E/UDATA/...) as well as of its contents.
  if (names.every(n => /^E\//i.test(n))) return Object.fromEntries(names.map(n => [n.slice(2), files[n]]));
  return files;
}
