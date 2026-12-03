// Real Wasm64 C++ capture with a JS observer; this does not claim GPU rendering.
import assert from 'node:assert/strict';
import {resolve} from 'node:path';
import {pathToFileURL} from 'node:url';
if(!process.argv[2])throw new Error('Usage: node tests/test_web_draw_batch.mjs /path/batch-fixture.mjs');
const {default:createRuntime}=await import(pathToFileURL(resolve(process.argv[2])));
const events=[],commands=[];
const NativeTextDecoder=globalThis.TextDecoder;
let metadataDecodes=0;
globalThis.TextDecoder=class extends NativeTextDecoder {
 decode(input,options){
  if(input?.buffer instanceof SharedArrayBuffer&&input[0]===123)metadataDecodes++;
  return super.decode(input,options);
 }
};
const blackGPU={
 drawGuest(command){
  // The production consumer stages/encodes synchronously. Consume these views
  // now: the owned C++ batch may release its backing when the RPC returns.
  for(const view of [command.vertices,command.indices,command.simple,command.rs,
                     command.vertexConstants,command.drawConstants,...command.textures.map(t=>t.tss)])
   assert.equal(view.byteOffset%4,0,'Transport view alignment');
  events.push('draw');
  commands.push({...command,
   vertices:Uint8Array.from(command.vertices),indices:Uint32Array.from(command.indices),
   simple:Uint32Array.from(command.simple),rs:Uint32Array.from(command.rs),
   vertexConstants:Uint8Array.from(command.vertexConstants),drawConstants:Uint8Array.from(command.drawConstants),
   textures:command.textures.map(t=>({...t,tss:Uint32Array.from(t.tss),
    uploads:t.uploads.map(level=>({...level,bytes:Uint8Array.from(level.bytes)}))})),
  });
 },
 flush(){events.push('flush');},
 clearGuest(){events.push('clear');},
 presentGuest(){events.push('present');},
 hasTarget(){throw new Error('Draw capture unexpectedly performed a JS target query');},
};
let runtime;
function verifySnapshots(){
 commands.forEach((command,index)=>{
  const marker=11+index*11;
  assert.equal(new Float32Array(command.vertices.buffer,command.vertices.byteOffset,command.vertices.byteLength/4)[0],marker,'Vertex snapshot');
  assert.equal(command.simple.at(-1),marker,'Render-state snapshot');
  assert.equal(command.rs[0],marker,'Deferred-state snapshot');
  assert.equal(command.textures[0].tss.at(-1),marker,'Texture-state snapshot');
  assert.equal(new DataView(command.vertexConstants.buffer,command.vertexConstants.byteOffset).getFloat32(0,true),marker,'Vertex constant snapshot');
  assert.equal(command.viewport.x,marker,'Metadata snapshot');
  assert.equal(command.drawConstants.byteLength,Number(runtime.blackBatchLayout.drawConstants));
  const fog=new DataView(command.drawConstants.buffer,command.drawConstants.byteOffset).getFloat32(Number(runtime.blackBatchLayout.fogColor),true);
  assert(Math.abs(fog-marker/255)<1e-6,'Draw constant snapshot');
  assert.equal(command.textures[0].uploads.length,1,'Updated texture retained');
  assert(command.textures[0].uploads[0].bytes.every(v=>v===marker),'Texture bytes owned by each draw');
  assert.deepEqual(Array.from(command.indices),[0,1,2]);
  assert(command.vertexShader.length>0&&command.fragmentShader.length>0,'Shader text retained');
  assert(command.vertexShaderId>0&&command.fragmentShaderId>0);
 });
}
runtime=await createRuntime({blackGPU,blackBatchCheckpoint(stage){
 const before=[[],['draw','draw','flush'],['draw','draw','flush','draw','draw','clear']];
 const after=[...before.slice(1),['draw','draw','flush','draw','draw','clear','draw','draw','present']];
 if(stage<6)assert.deepEqual(events,stage%2?after[Math.floor(stage/2)]:before[Math.floor(stage/2)],'Batch boundary ordering/no early JS calls');
 else assert.equal(commands.length,6);
 verifySnapshots();
}});
try {
 assert.equal(runtime._black_batch_fixture(),1);
 verifySnapshots();
 assert.equal(metadataDecodes,6,'Every metadata JSON packet uses explicit-length shared-buffer decoding');
} finally {globalThis.TextDecoder=NativeTextDecoder;}
console.log('Actual Wasm64 draw batch: 6 original vertex/texture/state/constant snapshots, no early JS draw, Flush/Clear/Present ordering and aligned synchronous JS consumption and explicit-length shared metadata decoding passed. No GPU rendering claimed.');
