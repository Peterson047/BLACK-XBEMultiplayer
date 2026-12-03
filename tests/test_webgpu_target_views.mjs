// Target-view reuse must preserve ordered writes, resize and feedback contents.
// Uses the shared runtime's generated fixed-function shaders and real WebGPU.
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {resolve} from 'node:path';
import {pathToFileURL} from 'node:url';
import {GuestRenderer} from '../web/gpu-renderer.mjs';
import {createShaderCompiler} from '../web/shader-compiler.mjs';
if(!process.argv[2]||!process.env.BLACK_SLANG_MODULE)
 throw new Error('Usage: BLACK_SLANG_MODULE=... BLACK_WEBGPU_MODULE=... node tests/test_webgpu_target_views.mjs fixture-directory');
const {default:createSlang}=await import(pathToFileURL(resolve(process.env.BLACK_SLANG_MODULE)));
const compiler=await createShaderCompiler(createSlang,{wasmBinary:await readFile(new URL('./slang-wasm.wasm',pathToFileURL(resolve(process.env.BLACK_SLANG_MODULE))))});
const {create,globals}=await import(process.env.BLACK_WEBGPU_MODULE||'webgpu');Object.assign(globalThis,globals);
const gpu=create(['backend=vulkan']);const adapter=await gpu.requestAdapter();assert(adapter,'No Vulkan adapter');
const device=await adapter.requestDevice();let renderer;
console.log('Target-view test adapter:',JSON.stringify({vendor:adapter.info?.vendor,architecture:adapter.info?.architecture,device:adapter.info?.device,description:adapter.info?.description}));
try {
 device.pushErrorScope('validation');
 renderer=new GuestRenderer(device,compiler);
 const vs=await readFile(resolve(process.argv[2],'pretransformed.vert.hlsl'),'utf8');
 const ps=await readFile(resolve(process.argv[2],'texture1.frag.hlsl'),'utf8');
 const reflected=compiler.compile(vs,'vertex').reflection.parameters.find(p=>p.name==='DC').type.elementType;
 const constants=new Float32Array(reflected.sizes.find(s=>s.kind==='uniform').value/4);
 const set=(name,values)=>constants.set(values,reflected.fields.find(f=>f.name===name).binding.offset/4);
 set('surf',[6,2,1,0]);set('misc',[0,7,0,0]);set('texsize',[2,2,0,0]);
 const source={header:0x1000,data:0x4000,format:0x1200,size:1|(1<<12)};
 const output={header:0x1100,data:0x5000,format:0x1200,size:5|(1<<12)};
 const texture=()=>({address:0x80004000,width:2,height:2,depth:1,levels:1,kind:1,shadow:0,format:'bgra8unorm',version:'0',tss:Array(32).fill(0),uploads:[]});
 const dummy=()=>({address:0,width:1,height:1,depth:1,levels:1,kind:0,shadow:0,format:'bgra8unorm',version:'0',tss:Array(32).fill(0),uploads:[{level:0,face:0,width:1,height:1,depth:1,rowPitch:4,bytes:Uint8Array.of(255,255,255,255)}]});
 const simple=Array(2048).fill(0);simple[0x358/4]=0x01010101;
 const makeVertices=(red=1)=>{
  const vertices=new Float32Array(3*36);
  [[0,0],[12,0],[0,4]].forEach(([x,y],i)=>{vertices.set([x,y,0.5,1],i*36);vertices.set([red,1,1,1],i*36+12);});
  return new Uint8Array(vertices.buffer);
 };
 const command={rt:output,zs:{},viewport:{x:0,y:0,w:2,h:2},simple,rs:Array(166).fill(0),regs:511,stride:144,vertexCount:3,topology:'triangle-list',vertexShader:vs,fragmentShader:ps,vertices:makeVertices(),indices:new Uint32Array(),vertexConstants:new Uint8Array(3072),drawConstants:new Uint8Array(constants.buffer),textures:[texture(),dummy(),dummy(),dummy()]};
 const bound=[];const bind=renderer.textures.bind.bind(renderer.textures);
 renderer.textures.bind=(...args)=>{const result=bind(...args);if(args[1].address===0x80004000)bound.push(result);return result;};
 renderer.clearGuest(output,{}, {x:0,y:0,w:6,h:2},[],0xf0,0xff000000,1,0);
 renderer.clearGuest(source,{}, {x:0,y:0,w:2,h:2},[],0xf0,0xffff0000,1,0);
 renderer.drawGuest(command);
 renderer.clearGuest(source,{}, {x:0,y:0,w:2,h:2},[],0xf0,0xff00ff00,1,0);
 renderer.drawGuest({...command,viewport:{x:2,y:0,w:2,h:2}});
 assert.equal(bound[0].view,bound[1].view,'Writing pixels must preserve the target sample view');
 assert.equal(bound[0].texture,bound[1].texture);
 const resized={...source,size:3|(3<<12)};
 renderer.clearGuest(resized,{}, {x:0,y:0,w:4,h:4},[],0xf0,0xff0000ff,1,0);
 renderer.drawGuest({...command,viewport:{x:4,y:0,w:2,h:2},textures:[{...texture(),width:4,height:4},dummy(),dummy(),dummy()]});
 assert.notEqual(bound[2].texture,bound[0].texture,'Resize must replace the underlying texture');
 assert.notEqual(bound[2].view,bound[0].view,'Resize cannot reuse a stale sample view');
 const sampled=await renderer.readback(0x80005000);
 for(const [x,expected] of [[0,[0,0,255,255]],[2,[0,255,0,255]],[4,[255,0,0,255]]])
  assert.deepEqual(Array.from(sampled.bytes.slice(x*4,x*4+4)),expected,'Red/green/blue ordered target samples');
 // Feedback must capture the newest result before every draw. Reusing the
 // first snapshot would produce 128 instead of 64 after two half-red draws.
 set('surf',[4,4,1,0]);set('texsize',[4,4,0,0]);
 renderer.clearGuest(resized,{}, {x:0,y:0,w:4,h:4},[],0xf0,0xffff0000,1,0);
 const feedback={...command,rt:resized,viewport:{x:0,y:0,w:4,h:4},vertices:makeVertices(0.5),textures:[{...texture(),width:4,height:4},dummy(),dummy(),dummy()]};
 renderer.drawGuest(feedback);renderer.drawGuest(feedback);
 assert.notEqual(bound[3].texture,bound[4].texture,'Feedback snapshots must be new per draw');
 assert.notEqual(bound[3].view,bound[4].view);
 const feedbackRead=await renderer.readback(0x80004000);
 const pixel=Array.from(feedbackRead.bytes.slice(0,4));
 assert.equal(pixel[0],0);assert.equal(pixel[1],0);assert(Math.abs(pixel[2]-64)<=1);assert.equal(pixel[3],255);
 // Multiple formats at one address retain the old lookup's first-match order.
 const first=renderer.textures.findTarget(0x80004000,false);
 renderer.targets.get({address:0x80004000,width:4,height:4,format:'rgba8unorm'});
 const depth=renderer.targets.get({address:0x80004000,width:4,height:4,format:'depth24plus-stencil8'});
 assert.equal(renderer.textures.findTarget(0x80004000,false),first);
 assert.equal(renderer.textures.findTarget(0x80004000,true),depth);
 assert.equal(renderer.textures.findTarget(0x8000ffff,false),undefined);
 const error=await device.popErrorScope();if(error)throw new Error(error.message);
 console.log('Actual WebGPU target views: stable view with red/green updates, new view on resize with preserved earlier draws, and distinct sequential feedback snapshots passed pixel readback.');
} finally {renderer?.destroy();compiler.destroy();device.destroy();}
