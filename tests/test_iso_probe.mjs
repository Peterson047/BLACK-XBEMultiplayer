import assert from 'node:assert/strict';
import {installISOProbe} from '../web/iso-probe.mjs';

// Fixture deliberately crosses 64 KiB cache blocks and has a partial last block.
const source = Uint8Array.from({length: 65536*3+37}, (_,i)=>(i*37+(i>>>8))&255);
const file = new File([source], 'fixture.iso', {lastModified:123456});
let originalCalls = 0;
const node = {size:source.length,stream_ops:{read(stream,buffer,offset,length,position) {
  originalCalls++;
  const data=source.subarray(position,position+length);buffer.set(data,offset);return data.length;
}}};
const runtime = {FS:{lookupPath:()=>({node})}};
const manifest = {name:file.name,size:file.size,lastModified:file.lastModified,blockSize:65536,blocks:[0,1,3]};
const probe = await installISOProbe(runtime,file,'cached',manifest);
try {
  for(const [position,length,cached] of [[0,17,true],[65530,40,true],[65536*3+20,100,true],
      [65536*2-20,40,false],[65536*2+100,41,false],[source.length,20,false]]) {
    const output = new Uint8Array(length+18).fill(0xCC), calls=originalCalls;
    const count=node.stream_ops.read({node},output,9,length,position);
    assert.equal(count,Math.min(length,source.length-position));
    assert.deepEqual(output.subarray(9,9+count),source.subarray(position,position+count));
    assert.ok(output.subarray(0,9).every(v=>v===0xCC));
    assert.ok(output.subarray(9+count).every(v=>v===0xCC));
    assert.equal(originalCalls-calls,cached?0:1);
  }
} finally {probe.stop();}
await assert.rejects(()=>installISOProbe(runtime,file,'cached',{...manifest,lastModified:0}),/does not match/);
await assert.rejects(()=>installISOProbe(runtime,file,'cached',{...manifest,blocks:[-1]}),/bounds/);
console.log('ISO cache byte parity, crossing blocks, partial EOF, untouched buffer regions, misses and manifest bounds passed.');
