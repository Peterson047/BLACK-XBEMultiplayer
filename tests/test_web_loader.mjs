import assert from 'node:assert/strict';
import { supportsMemory64 } from '../web/features.mjs';
import { readFile, writeFile } from 'node:fs/promises';
import { XboxDisc } from '../web/disc.mjs';
import { pathToFileURL } from 'node:url';
import { resolve } from 'node:path';
const { default: createRuntime } = await import(pathToFileURL(resolve(process.env.BLACK_WEB_TEST_BUILD || 'out/web64', 'black-bootstrap.mjs')));

// Verify the artifact itself declares i64 memory addresses. sizeof(void*)
// alone would also pass a wasm64-to-wasm32 lowering build, which is forbidden.
assert(supportsMemory64(), 'Runtime must support genuine Memory64');
const artifact = new Uint8Array(await readFile(resolve(process.env.BLACK_WEB_TEST_BUILD || 'out/web64', 'black-bootstrap.wasm')));
let cursor = 8, memory64 = false;
function uleb() {
  let value = 0, power = 1;
  for (let i = 0; i < 10; i++) {
    const byte = artifact[cursor++];
    assert.notEqual(byte, undefined, 'Truncated module');
    value += (byte & 127) * power;
    if (!(byte & 128)) return value;
    power *= 128;
  }
  throw new Error('Invalid ULEB in module');
}
while (cursor < artifact.length) {
  const id = artifact[cursor++], length = uleb(), end = cursor + length;
  if (id === 5) { const count = uleb(); assert.equal(count, 1); memory64 = Boolean(uleb() & 4); break; }
  cursor = end;
}
assert(memory64, 'Artifact must declare Memory64; no wasm32 lowering accepted');

// Format-only fixture, no game bytes. It deliberately cannot execute.
const iso = new Uint8Array(40 * 2048);
const view = new DataView(iso.buffer);
const text = (at, value) => iso.set(new TextEncoder().encode(value), at);
text(32 * 2048, 'MICROSOFT*XBOX*MEDIA');
text(32 * 2048 + 0x7ec, 'MICROSOFT*XBOX*MEDIA');
view.setUint32(32 * 2048 + 0x14, 33, true);
view.setUint32(32 * 2048 + 0x18, 128, true);
function entry(at, name, sector, size) {
  view.setUint32(at + 4, sector, true);
  view.setUint32(at + 8, size, true);
  iso[at + 13] = name.length;
  text(at + 14, name);
}
const root = 33 * 2048;
entry(root, 'default.xbe', 34, 0x400);
view.setUint16(root + 2, 16, true);
entry(root + 64, 'GlobData.bin', 35, 16);
const xbe = 34 * 2048;
text(xbe, 'XBEH');
view.setUint32(xbe + 0x104, 0x10000, true);
view.setUint32(xbe + 0x108, 0x200, true);
view.setUint32(xbe + 0x10c, 0x2000, true);
view.setUint32(xbe + 0x118, 0x10180, true);
view.setUint32(xbe + 0x188, 0x45410083, true);
view.setUint32(xbe + 0x11c, 1, true);
view.setUint32(xbe + 0x120, 0x101a0, true);
view.setUint32(xbe + 0x1a4, 0x11000, true);
view.setUint32(xbe + 0x1a8, 0x1000, true);
view.setUint32(xbe + 0x1ac, 0x200, true);
view.setUint32(xbe + 0x1b0, 0x200, true);
let maxRead = 0;
const blob = new Blob([iso]);
const file = { size: blob.size, slice(at, end) { maxRead = Math.max(maxRead, end - at); return blob.slice(at, end); } };
const disc = await new XboxDisc(file).open();
const info = await disc.inspectBlack();
assert.equal(info.titleId, 0x45410083);
assert.equal(disc.root.length, 2);
assert(maxRead <= 2048, 'Identification must not read the entire ISO');
await assert.rejects(new XboxDisc(new Blob([iso.subarray(0, 100)])).open(), /Formato/);
const cycle = iso.slice();
new DataView(cycle.buffer).setUint16(root, 16, true);
new DataView(cycle.buffer).setUint16(root + 64, 16, true);
await assert.rejects(new XboxDisc(new Blob([cycle])).open(), /cíclica/);
const badTitle = iso.slice();
new DataView(badTitle.buffer).setUint32(xbe + 0x188, 0, true);
await assert.rejects((await new XboxDisc(new Blob([badTitle])).open()).inspectBlack(), /Title ID/);
const runtime = await createRuntime();
if (runtime._black_disc_open) {
  runtime.FS.writeFile('/fixture.iso', iso);
  assert.equal(runtime.ccall('black_disc_open', 'number', ['string'], ['/fixture.iso']), 1);
  assert.equal(runtime._black_disc_xbe_size(), 0x400);
  const sample = runtime._malloc(32);
  try {
    assert.equal(runtime.ccall('black_disc_read', 'number', ['string', 'number', 'number', 'number'], ['GlobData.bin', 0, sample, 32]), 16);
    assert.equal(runtime.ccall('black_disc_read', 'number', ['string', 'number', 'number', 'number'], ['GlobData.bin', 16, sample, 32]), 0);
  } finally { runtime._free(sample); }
  runtime._black_disc_close();
  assert.equal(runtime._black_disc_xbe_size(), 0);
  assert.equal(runtime.ccall('black_disc_open', 'number', ['string'], ['/missing.iso']), 0);
  runtime.FS.unlink('/fixture.iso');
}
assert.equal(runtime._black_pointer_bits(), 64, 'Browser runtime must be full Wasm64, not wasm32-lowered');
const bytes = await disc.read(info.xbe.offset, info.xbe.size);
const pointer = runtime._malloc(bytes.length);
try {
  runtime.HEAPU8.set(bytes, pointer);
  assert.equal(runtime._black_load_xbe(pointer, bytes.length), 1);
  assert.equal(runtime._black_gpu_probe(), 0, 'No GPU bridge in Node must fail initialization');
  // A corrupt raw section must fail and clear the previous image.
  runtime.HEAPU32[(pointer + 0x1b0) / 4] = 0xffffffff;
  assert.equal(runtime._black_load_xbe(pointer, bytes.length), 0);
  assert.match(runtime.UTF8ToString(runtime._black_error()), /section/);
  runtime._black_reset();
} finally { runtime._free(pointer); }
if (process.argv[2]) await writeFile(process.argv[2], iso);
console.log('Local ISO reads / XBE title / malformed trees / real Wasm section loader: passed (synthetic format fixture, no game execution)');
