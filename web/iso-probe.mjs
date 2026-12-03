// Opt-in local I/O experiment. The ordinary runtime does not install this hook.
const BLOCK = 65536;
const LIMIT = 512 * 1024 * 1024;
export async function installISOProbe(runtime, file, mode, manifest) {
  if (!['direct', 'cached'].includes(mode)) throw new Error('Invalid ISO probe mode');
  const cache = new Map();
  if (mode === 'cached') {
    if (!manifest || manifest.size !== file.size || manifest.name !== file.name ||
        manifest.lastModified !== file.lastModified || manifest.blockSize !== BLOCK ||
        !Array.isArray(manifest.blocks)) throw new Error('ISO probe manifest does not match file');
    const blocks = [...new Set(manifest.blocks)];
    if (blocks.length * BLOCK > LIMIT || blocks.some(b => !Number.isSafeInteger(b) || b < 0 || b * BLOCK >= file.size))
      throw new Error('ISO probe cache exceeds bounds');
    const start = performance.now();
    for (let i = 0; i < blocks.length; i += 16) {
      await Promise.all(blocks.slice(i, i + 16).map(async b => {
        cache.set(b, new Uint8Array(await file.slice(b * BLOCK, (b + 1) * BLOCK).arrayBuffer()));
      }));
    }
    console.log('[BLACK-IO-PRELOAD]', JSON.stringify({blocks: cache.size, bytes: [...cache.values()].reduce((n,b)=>n+b.length,0), ms: performance.now()-start}));
  }
  const node = runtime.FS.lookupPath('/disc/game.iso').node;
  const original = node.stream_ops;
  const seen = new Set();
  let fresh = [], frames = [], reads = 0, bytes = 0, ioMs = 0, maxReadMs = 0;
  let hits = 0, misses = 0, lastFrame = null;
  const started = performance.now();
  node.stream_ops = {...original, read(stream, buffer, offset, length, position) {
    const start = performance.now();
    const size = Math.max(0, Math.min(length, stream.node.size-position));
    const first = Math.floor(position/BLOCK), last = Math.floor((position+size-1)/BLOCK);
    let cached = mode === 'cached';
    if (size) for (let b=first; b<=last; b++) {
      if (!seen.has(b)) { seen.add(b); fresh.push(b); }
      if (!cache.has(b)) cached = false;
    }
    let result;
    if (cached && size) {
      let cursor = position, output = offset, remaining = size;
      while (remaining) {
        const block = cache.get(Math.floor(cursor/BLOCK)), at = cursor%BLOCK;
        const count = Math.min(remaining, block.length-at);
        buffer.set(block.subarray(at,at+count),output);
        cursor += count; output += count; remaining -= count;
      }
      result = size; hits++;
    } else {
      result = original.read.call(original,stream,buffer,offset,length,position);
      if (size) misses++;
    }
    const elapsed = performance.now()-start;
    reads++; bytes += result; ioMs += elapsed; maxReadMs = Math.max(maxReadMs,elapsed);
    return result;
  }};
  const report = () => {
    console.log('[BLACK-IO]', JSON.stringify({mode, elapsedMs:performance.now()-started,
      reads,bytes,ioMs,maxReadMs,hits,misses,blocks:fresh,frameMs:frames}));
    fresh=[];frames=[];reads=bytes=ioMs=maxReadMs=hits=misses=0;
  };
  const timer = setInterval(report,1000);
  console.log('[BLACK-IO-FILE]',JSON.stringify({name:file.name,size:file.size,lastModified:file.lastModified,blockSize:BLOCK,mode}));
  return {
    frame(now) {if(lastFrame!==null && frames.length<4096)frames.push(now-lastFrame);lastFrame=now;},
    stop() {clearInterval(timer); report();},
  };
}
