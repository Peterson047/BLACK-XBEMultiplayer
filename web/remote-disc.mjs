// HTTP ranges + persistent OPFS blocks; never fetch the complete ISO.
export const DISC_BLOCK_BYTES = 1024 * 1024;
// A block the game waited on from the network starts the next ones in the background: a level's
// files are contiguous on the disc, and the game reads them one blocking 1 MiB at a time, so
// without this an area load paid a full round trip per MiB. They go to the OPFS cache.
export const DISC_READ_AHEAD = 8;
const DISC_PREFETCH_CONCURRENCY = 4;
const CACHE_PREFIX = 'black-disc-v2-';
const LEGACY_PREFIX = 'black-disc-';
const USE_LOCK_PREFIX = 'black-disc-use:';
const TRANSIENT_WRITE_ERRORS = new Set(['NoModificationAllowedError', 'InvalidStateError', 'AbortError']);

const hex = async text => [...new Uint8Array(await crypto.subtle.digest('SHA-256', new TextEncoder().encode(text)))].map(n => n.toString(16).padStart(2, '0')).join('');
export const discCacheName = async (tag, size) => CACHE_PREFIX + await hex(`${tag}\n${size}`);
async function sameBytes(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
  return true;
}

export async function adoptOldDiscCopies(root, disk, { name, blocks, blockSize, fetchBlock }) {
  const locks = globalThis.navigator?.locks;
  if (!locks?.request) return { adopted: 0, removed: 0, skipped: true };
  return locks.request('black-disc-adopt', { ifAvailable: true }, async lock => {
    const result = { adopted: 0, removed: 0, skipped: !lock };
    if (!lock) return result;
    const old = [];
    for await (const [entry, handle] of root.entries()) {
      if (handle.kind === 'directory' && entry !== name && entry.startsWith(LEGACY_PREFIX)) old.push([entry, handle]);
    }
    let aborted = false;
    for (const [entry, handle] of old) {
      if (aborted) break;
      await locks.request(USE_LOCK_PREFIX + entry, { mode: 'exclusive', ifAvailable: true }, async entryLock => {
        if (!entryLock) return; // Active in another tab or worker; leave untouched.
        const files = [];
        let totalEntries = 0;
        for await (const [file, fileHandle] of handle.entries()) {
          totalEntries++;
          const index = Number(file);
          if (fileHandle.kind === 'file' && String(index) === file && Number.isInteger(index) && index >= 0 && index < blocks) {
            files.push([index, fileHandle]);
          }
        }
        if (entry.startsWith(CACHE_PREFIX)) {
          // Only remove completely empty v2 directories; preserve valid other-ISO/release v2 caches.
          if (totalEntries === 0) {
            try { await root.removeEntry(entry, { recursive: true }); ++result.removed; } catch {}
          }
          return;
        }
        if (totalEntries === 0) {
          try { await root.removeEntry(entry, { recursive: true }); ++result.removed; } catch {}
          return;
        }
        if (files.length === 0) return;

        files.sort((a, b) => a[0] - b[0]);
        const samples = [files[0], files[files.length - 1]].filter((f, i, all) => all.indexOf(f) === i);
        let same = true;
        for (const [index, fileHandle] of samples) {
          let expected;
          try { expected = await fetchBlock(index); }
          catch { aborted = true; return; } // Offline or network error: abort cleanly without deleting anything.
          const file = await fileHandle.getFile();
          if (file.size !== blockSize(index) || !await sameBytes(new Uint8Array(await file.arrayBuffer()), expected)) {
            same = false;
            break;
          }
        }
        if (same) {
          if (typeof files[0][1].move !== 'function') return;
          let failedMoves = 0;
          for (const [index, fileHandle] of files) {
            let alreadyValid = false;
            try {
              const existing = await (await disk.getFileHandle(String(index))).getFile();
              alreadyValid = existing.size === blockSize(index);
            } catch {}
            if (alreadyValid) continue;
            try {
              await fileHandle.move(disk);
              ++result.adopted;
            } catch {
              ++failedMoves;
            }
          }
          if (failedMoves === 0 && files.length === totalEntries) {
            try { await root.removeEntry(entry, { recursive: true }); ++result.removed; } catch {}
          }
        } else {
          try { await root.removeEntry(entry, { recursive: true }); ++result.removed; } catch {}
        }
      });
    }
    return result;
  });
}

export async function createDiscReader(descriptor, { signal, onProgress = () => {} } = {}) {
  const { url, size, tag } = descriptor;
  const cacheName = await discCacheName(tag, size);

  let closed = Boolean(signal?.aborted);
  let releaseLock = null;
  const lockHeld = new Promise(resolve => { releaseLock = resolve; });
  const controller = new AbortController();
  if (closed) controller.abort(signal?.reason);

  const memory = new Map(), pending = new Map(), prefetching = new Set();
  function close() {
    if (closed) return;
    closed = true;
    controller.abort();
    memory.clear();
    prefetching.clear();
    releaseLock?.();
    signal?.removeEventListener('abort', close);
  }
  if (!closed) signal?.addEventListener('abort', close, { once: true });

  // Acquire the shared cache-use lock before creating/opening the OPFS directory so another
  // tab running adoptOldDiscCopies() cannot remove the freshly created empty directory.
  let lockReady = Promise.resolve();
  if (!closed && globalThis.navigator?.locks?.request) {
    lockReady = new Promise(resolveAcquired => {
      navigator.locks.request(USE_LOCK_PREFIX + cacheName, { mode: 'shared' }, () => {
        resolveAcquired();
        return closed ? undefined : lockHeld;
      }).catch(() => resolveAcquired());
    });
  }
  await lockReady;

  let root = null, disk = null, writable = false, warned = false, downloaded = 0, cacheHits = 0;
  try {
    root = await navigator.storage.getDirectory();
    try {
      disk = await root.getDirectoryHandle(cacheName, { create: true });
      writable = true;
    } catch (createError) {
      try {
        disk = await root.getDirectoryHandle(cacheName, { create: false });
        writable = false;
        console.warn('Cache persistente em modo somente leitura:', createError.message);
        warned = true;
      } catch {
        throw createError;
      }
    }
  } catch (error) {
    console.warn('Cache persistente indisponível; usando cache limitado em memória:', error.message);
    warned = true;
    releaseLock?.();
  }

  // Up to three readers exist (page, game worker, disc I/O worker). With the OPFS copy a
  // re-read is local, so the RAM LRU stays small; low-memory devices get a smaller one too.
  const lowMemory = (globalThis.navigator?.deviceMemory || 8) <= 4;
  const memoryBlocks = () => writable ? (lowMemory ? 8 : 16) : (lowMemory ? 16 : 32);
  const blocks = Math.ceil(size / DISC_BLOCK_BYTES);

  async function fetchBlockFromNetwork(index) {
    const start = index * DISC_BLOCK_BYTES, end = Math.min(size, start + DISC_BLOCK_BYTES);
    const response = await fetch(url, { headers: { Range: `bytes=${start}-${end - 1}` }, signal: controller.signal });
    const range = `bytes ${start}-${end - 1}/${size}`;
    if (response.status !== 206 || response.headers.get('content-range') !== range) {
      await response.body?.cancel();
      throw new Error('O servidor precisa responder às leituras parciais com HTTP 206 e Content-Range exato.');
    }
    if (response.headers.get('etag') !== tag) {
      await response.body?.cancel();
      throw new Error('A versão da ISO mudou. Recarregue a página.');
    }
    const data = new Uint8Array(await response.arrayBuffer());
    if (data.length !== end - start) throw new Error('Bloco da ISO truncado.');
    return data;
  }

  function readAhead(index) {
    if (closed) return;
    for (let next = index + 1; next <= index + DISC_READ_AHEAD && next < blocks; next++) {
      if (prefetching.size >= DISC_PREFETCH_CONCURRENCY) break;
      if (memory.has(next) || pending.has(next) || prefetching.has(next)) continue;
      prefetching.add(next);
      block(next, true).catch(() => {}).finally(() => prefetching.delete(next));
    }
  }

  async function block(index, background = false) {
    // the game's own read keeps the read-ahead going (a prefetched block is a local read then),
    // started after its own request so the block the game waits on goes first
    if (memory.has(index)) {
      if (!background) readAhead(index);
      const data = memory.get(index); memory.delete(index); memory.set(index, data);
      return data;
    }
    if (pending.has(index)) { if (!background) readAhead(index); return pending.get(index); }
    const task = (async () => {
      const start = index * DISC_BLOCK_BYTES, end = Math.min(size, start + DISC_BLOCK_BYTES), name = String(index);
      let data;
      if (disk) {
        try {
          const file = await (await disk.getFileHandle(name)).getFile();
          if (file.size === end - start) { data = new Uint8Array(await file.arrayBuffer()); ++cacheHits; }
        } catch {}
      }
      if (!data) {
        data = await fetchBlockFromNetwork(index);
        downloaded += data.length;
        if (writable) {
          try {
            const output = await (await disk.getFileHandle(name, { create: true })).createWritable();
            try { await output.write(data); await output.close(); }
            catch (error) { await output.abort().catch(() => {}); throw error; }
          } catch (error) {
            if (!TRANSIENT_WRITE_ERRORS.has(error?.name)) {
              if (!warned) { console.warn('Cache de disco cheio ou indisponível; blocos novos virão da rede:', error.message); warned = true; }
              writable = false;
            }
          }
        }
      }
      // a background block waits in the OPFS copy (or, when not writable, in the RAM cache)
      if (!background || !writable) {
        memory.set(index, data);
        while (memory.size > memoryBlocks()) memory.delete(memory.keys().next().value);
      }
      onProgress({ downloaded, cacheHits, total: size, streaming: true });
      return data;
    })();
    pending.set(index, task);
    if (!background) readAhead(index);
    try { return await task; } finally { pending.delete(index); }
  }

  if (root && disk && writable && !closed) {
    const blockSize = index => Math.min(size, (index + 1) * DISC_BLOCK_BYTES) - index * DISC_BLOCK_BYTES;
    adoptOldDiscCopies(root, disk, { name: cacheName, blocks, blockSize, fetchBlock: fetchBlockFromNetwork })
      .then(r => {
        if (r.adopted || r.removed) console.info(`Cache do disco: ${r.adopted} blocos aproveitados de cópias antigas, ${r.removed} cópias antigas removidas.`);
      })
      .catch(error => console.warn('Cache do disco: cópias antigas não verificadas:', error.message));
  }

  async function read(offset, length) {
    if (!Number.isSafeInteger(offset) || !Number.isSafeInteger(length) || offset < 0 || length < 0 || offset + length > size) {
      throw new Error('Leitura fora da ISO remota.');
    }
    const result = new Uint8Array(length);
    let copied = 0;
    while (copied < length) {
      const position = offset + copied, index = Math.floor(position / DISC_BLOCK_BYTES), inside = position % DISC_BLOCK_BYTES;
      const bytes = await block(index), count = Math.min(length - copied, bytes.length - inside);
      result.set(bytes.subarray(inside, inside + count), copied);
      copied += count;
    }
    return result;
  }
  read.close = close;
  read.dispose = close;
  return read;
}

export async function loadRemoteDisc(url, options = {}) {
  url = new URL(url, globalThis.location.href).href;
  const response = await fetch(url, { method: 'HEAD', cache: 'no-store', signal: options.signal });
  if (!response.ok) throw Object.assign(new Error(`Disco remoto indisponível (HTTP ${response.status}).`), { status: response.status });
  const size = Number(response.headers.get('content-length')), tag = response.headers.get('etag');
  if (!Number.isSafeInteger(size) || size <= 0 || !tag || response.headers.get('accept-ranges') !== 'bytes') {
    throw new Error('O servidor da ISO precisa informar tamanho, ETag e Accept-Ranges: bytes.');
  }
  const descriptor = { remote: true, url, size, tag, name: 'Black.iso' };
  const read = await createDiscReader(descriptor, options);
  return {
    ...descriptor,
    slice(start, end) {
      return { arrayBuffer: async () => { const bytes = await read(start, end - start); return bytes.buffer; } };
    },
    close: () => read.close?.(),
    dispose: () => read.close?.(),
  };
}

export async function mountRemoteDisc(runtime,descriptor){
  if(!crossOriginIsolated)throw new Error('Disco dinâmico precisa de COOP/COEP e SharedArrayBuffer.');
  const io=new Worker(new URL('./disc-io-worker.mjs',import.meta.url),{type:'module'});
  const shared=new SharedArrayBuffer(DISC_BLOCK_BYTES+16),state=new Int32Array(shared,0,4),bytes=new Uint8Array(shared,16);
  try {
    await new Promise((resolve,reject)=>{
      io.onmessage=({data})=>{if(data.type==='ready')resolve();else if(data.type==='error')reject(new Error(data.message));else self.postMessage(data);};
      io.onerror=event=>reject(new Error(event.message));io.postMessage({type:'init',descriptor:{url:descriptor.url,size:descriptor.size,tag:descriptor.tag},shared});
    });
  } catch (error) {
    io.terminate();
    throw error;
  }
  runtime.FS.createDataFile('/disc','game.iso',new Uint8Array(),true,false);
  const node=runtime.FS.lookupPath('/disc/game.iso').node;
  node.usedBytes=descriptor.size;
  node.stream_ops={...node.stream_ops,read(stream,buffer,offset,length,position){
    let copied=0;const count=Math.min(length,Math.max(0,descriptor.size-position));
    while(copied<count){const amount=Math.min(bytes.length,count-copied);Atomics.store(state,0,0);
      io.postMessage({type:'read',offset:position+copied,length:amount});
      while(Atomics.load(state,0)===0)if(Atomics.wait(state,0,0,120000)==='timed-out')throw new Error('Tempo limite na leitura remota da ISO.');
      if(Atomics.load(state,0)<0)throw new Error(new TextDecoder().decode(bytes.slice(0,Atomics.load(state,1))));
      const got=Atomics.load(state,1);if(got!==amount)throw new Error('Leitura remota incompleta.');buffer.set(bytes.subarray(0,got),offset+copied);copied+=got;
    }return copied;
  }};
  runtime.blackDiscIO=io;
}
