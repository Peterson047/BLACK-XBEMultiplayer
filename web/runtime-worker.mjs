import { requireMemory64 } from './features.mjs';
import createRuntime from './black-bootstrap.mjs';
import { normalizeXbe, sha1, EUROPE_SHA1 } from './xbe.mjs';
let busy = false;
self.onmessage = async ({ data }) => {
  if (busy || data?.type !== 'inspect-disc' || !(data.file instanceof Blob)) return;
  busy = true;
  let runtime, mounted = false;
  try {
    requireMemory64();
    runtime = await createRuntime();
    runtime.FS.mkdir('/disc');
    // The File/Blob is structured-cloned, not loaded wholesale into Wasm RAM.
    runtime.FS.mount(runtime.WORKERFS, { blobs: [{ name: 'game.iso', data: data.file }] }, '/disc');
    mounted = true;
    if (!runtime.ccall('black_disc_open', 'number', ['string'], ['/disc/game.iso']))
      throw new Error(runtime.UTF8ToString(runtime._black_disc_error()));
    const original = runtime.HEAPU8.slice(runtime._black_disc_xbe(), runtime._black_disc_xbe() + runtime._black_disc_xbe_size());
    let patch;
    if (await sha1(original) === EUROPE_SHA1) {
      const response = await fetch('./europe.patch');
      if (!response.ok) throw new Error('europe.patch não encontrado.');
      patch = new Uint8Array(await response.arrayBuffer());
    }
    const { bytes, release } = await normalizeXbe(original, patch);
    const pointer = runtime._malloc(bytes.length);
    if (!pointer) throw new Error('Sem memória para o XBE.');
    try {
      runtime.HEAPU8.set(bytes, pointer);
      if (!runtime._black_load_xbe(pointer, bytes.length)) throw new Error(runtime.UTF8ToString(runtime._black_error()));
    } finally { runtime._free(pointer); }
    const sample = runtime._malloc(64);
    if (!sample) throw new Error('Sem memória para leitura do disco.');
    let read;
    try { read = runtime.ccall('black_disc_read', 'number', ['string', 'number', 'number', 'number'], ['GlobData.bin', 0, sample, 64]); }
    finally { runtime._free(sample); }
    if (read !== 64) throw new Error('Leitura nativa de GlobData.bin incompleta.');
    self.postMessage({ type: 'disc-ready', release, xbeBytes: bytes.length, nativeReadBytes: read });
  } catch (error) { self.postMessage({ type: 'disc-error', message: error.message }); }
  finally {
    if (runtime) {
      runtime._black_disc_close();
      runtime._black_reset();
      if (mounted) runtime.FS.unmount('/disc');
    }
    busy = false;
  }
};
