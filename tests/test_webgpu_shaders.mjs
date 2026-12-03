import {readFile,readdir} from 'node:fs/promises';
import {pathToFileURL} from 'node:url';
import {resolve} from 'node:path';
import {GuestRenderer} from '../web/gpu-renderer.mjs';
import {createShaderCompiler} from '../web/shader-compiler.mjs';
if (!process.argv[2] || !process.env.BLACK_SLANG_MODULE) throw new Error('Usage: BLACK_SLANG_MODULE=/path/slang-wasm.js BLACK_WEBGPU_MODULE=/path/webgpu/index.js node tests/test_webgpu_shaders.mjs fixture-directory');
const {default:createSlang}=await import(pathToFileURL(resolve(process.env.BLACK_SLANG_MODULE)));
const wasmPath=new URL('./slang-wasm.wasm',pathToFileURL(resolve(process.env.BLACK_SLANG_MODULE)));
const compiler=await createShaderCompiler(createSlang,{wasmBinary:await readFile(wasmPath)});
const {create,globals}=await import(process.env.BLACK_WEBGPU_MODULE || 'webgpu');Object.assign(globalThis,globals);
const gpu=create(['backend=vulkan']);const adapter=await gpu.requestAdapter();if(!adapter)throw new Error('No Vulkan adapter');
const device=await adapter.requestDevice();let failures=0,count=0;
const vertexSource=await readFile(resolve(process.argv[2],'fixed.vert.hlsl'),'utf8');
const vertexCode=compiler.compile(vertexSource,'vertex').code;
const fragmentCode=compiler.compile(await readFile(resolve(process.argv[2],'texture0.frag.hlsl'),'utf8'),'fragment').code;
const attributes=Array.from({length:16},(_,i)=>({shaderLocation:i,offset:i*16,format:'float32x4'}));
try {
 for(const name of (await readdir(process.argv[2])).filter(n=>n.endsWith('.hlsl')).sort()) {
  try {
   const source=await readFile(resolve(process.argv[2],name),'utf8');
   const {code}=compiler.compile(source,name.includes('.vert.')?'vertex':'fragment');
   const module=device.createShaderModule({code,label:name});
   const info=await module.getCompilationInfo();
   const errors=info.messages.filter(m=>m.type==='error');
   if(errors.length)throw new Error(errors.map(m=>`${m.lineNum}:${m.linePos} ${m.message}`).join('\n'));
   // Validate stage interfaces, uniform/resource bindings and full pipeline too.
   const isVertex=name.includes('.vert.');
   await device.createRenderPipelineAsync({layout:'auto',
    vertex:{module:isVertex?module:device.createShaderModule({code:vertexCode}),entryPoint:'main',buffers:[{arrayStride:256,attributes}]},
    fragment:{module:isVertex?device.createShaderModule({code:fragmentCode}):module,entryPoint:'main',targets:[{format:'rgba8unorm'}]},
    primitive:{topology:'triangle-list'}});
   if (!isVertex) {
    const biased=compiler.compile(source,'fragment',{samplerBias:true});
    const biasedModule=device.createShaderModule({code:biased.code,label:name+' sampler bias'});
    const info=await biasedModule.getCompilationInfo();
    if(info.messages.some(m=>m.type==='error'))throw new Error('Biased shader compilation failed');
    await device.createRenderPipelineAsync({layout:'auto',vertex:{module:device.createShaderModule({code:vertexCode}),entryPoint:'main',buffers:[{arrayStride:256,attributes}]},fragment:{module:biasedModule,entryPoint:'main',targets:[{format:'rgba8unorm'}]},primitive:{topology:'triangle-list'}});
   }
   count++;
  } catch(error) { failures++;console.error(name,error.message); }
 }
 // Rasterize using the shared fixed-function generator, not a hand-written test shader.
 device.pushErrorScope('validation');
 const vs=compiler.compile(await readFile(resolve(process.argv[2],'pretransformed.vert.hlsl'),'utf8'),'vertex');
 const pipeline=await device.createRenderPipelineAsync({layout:'auto',vertex:{module:device.createShaderModule({code:vs.code}),entryPoint:'main',buffers:[{arrayStride:144,attributes:attributes.slice(0,9)}]},fragment:{module:device.createShaderModule({code:fragmentCode}),entryPoint:'main',targets:[{format:'rgba8unorm'}]}});
 const dc=vs.reflection.parameters.find(p=>p.name==='DC').type.elementType;
 const dcBytes=dc.sizes.find(s=>s.kind==='uniform').value;
 const nativeLayout=JSON.parse(await readFile(resolve(process.argv[2],'draw-constants-layout.json'),'utf8'));
 if(nativeLayout.size!==dcBytes)throw new Error(`Uniform size mismatch: native ${nativeLayout.size}, WGSL ${dcBytes}`);
 for(const [name,offset] of Object.entries(nativeLayout.offsets)){
  if(dc.fields.find(f=>f.name===name)?.binding.offset!==offset)throw new Error(`Uniform offset mismatch: ${name}`);
 }
 const constants=new Float32Array(dcBytes/4);
 const set=(name,values)=>constants.set(values,dc.fields.find(f=>f.name===name).binding.offset/4);
 set('surf',[4,4,1,0]);set('misc',[0,7,0,0]);
 const uniform=device.createBuffer({size:dcBytes,usage:GPUBufferUsage.UNIFORM,mappedAtCreation:true});new Float32Array(uniform.getMappedRange()).set(constants);uniform.unmap();
 const vertices=new Float32Array(3*36);
 [[0,0],[8,0],[0,8]].forEach(([x,y],i)=>{vertices.set([x,y,0.5,1],i*36);vertices.set([1,0,0,1],i*36+12);});
 const vb=device.createBuffer({size:vertices.byteLength,usage:GPUBufferUsage.VERTEX,mappedAtCreation:true});new Float32Array(vb.getMappedRange()).set(vertices);vb.unmap();
 const texture=device.createTexture({size:[8,8],format:'rgba8unorm',usage:GPUTextureUsage.RENDER_ATTACHMENT|GPUTextureUsage.COPY_SRC});
 const read=device.createBuffer({size:2048,usage:GPUBufferUsage.MAP_READ|GPUBufferUsage.COPY_DST});
 const encoder=device.createCommandEncoder();const pass=encoder.beginRenderPass({colorAttachments:[{view:texture.createView(),loadOp:'clear',storeOp:'store',clearValue:[0,0,1,1]}]});
 pass.setPipeline(pipeline);pass.setViewport(0,0,4,4,0,1);pass.setVertexBuffer(0,vb);
 pass.setBindGroup(0,device.createBindGroup({layout:pipeline.getBindGroupLayout(0),entries:[{binding:1,resource:{buffer:uniform}}]}));pass.draw(3);pass.end();
 encoder.copyTextureToBuffer({texture},{buffer:read,bytesPerRow:256},[8,8]);device.queue.submit([encoder.finish()]);await read.mapAsync(GPUMapMode.READ);
 const pixels=new Uint8Array(read.getMappedRange());
 for(let y=0;y<8;y++)for(let x=0;x<8;x++){
  const actual=Array.from(pixels.slice(y*256+x*4,y*256+x*4+4));const expected=x<4&&y<4?[255,0,0,255]:[0,0,255,255];
  if(String(actual)!==String(expected))throw new Error(`Shared shader pixel ${x},${y}: ${actual}, expected ${expected}`);
 }
 read.unmap();for(const resource of [texture,read,vb,uniform])resource.destroy();
 const error=await device.popErrorScope();if(error)throw new Error(error.message);
 console.log('Shared runtime vertex/fragment shaders: actual rasterized pixel readback passed');
 // Exercise the production draw executor, texture staging and presentation.
 const renderer=new GuestRenderer(device,compiler);
 const surface={header:4096,data:16384,format:0x1200,size:7|(7<<12)};
 const viewport={x:0,y:0,w:4,h:4};
 renderer.clearGuest(surface,{}, {x:0,y:0,w:8,h:8},[],0xf0,0xff0000ff,1,0);
 const simple=Array(2048).fill(0);simple[0x358/4]=0x01010101;
 set('surf',[8,8,1,0]);
 const command={vertexShaderId:101,fragmentShaderId:102,rt:surface,zs:{},viewport,simple,rs:Array(166).fill(0),regs:511,stride:144,vertexCount:3,topology:'triangle-list',
 vertexShader:await readFile(resolve(process.argv[2],'pretransformed.vert.hlsl'),'utf8'),fragmentShader:await readFile(resolve(process.argv[2],'texture0.frag.hlsl'),'utf8'),
 vertices:new Uint8Array(vertices.buffer),indices:new Uint32Array(),vertexConstants:new Uint8Array(3072),drawConstants:new Uint8Array(constants.buffer),
 textures:Array.from({length:4},()=>({address:0,width:1,height:1,depth:1,levels:1,kind:0,shadow:0,format:'bgra8unorm',tss:Array(32).fill(0),uploads:[{level:0,face:0,width:1,height:1,depth:1,rowPitch:4,bytes:Uint8Array.of(255,255,255,255)}]}))};
 renderer.drawGuest(command);
 const guestReadback=await renderer.readback(0x80004000);
 if(!guestReadback||guestReadback.guestPitch!==64)throw new Error('Guest readback layout mismatch');
 for(let y=0;y<8;y++)for(let x=0;x<8;x++){
  const actual=Array.from(guestReadback.bytes.slice(y*64+x*4,y*64+x*4+4)),expected=x<4&&y<4?[0,0,255,255]:[255,0,0,255];
  if(String(actual)!==String(expected))throw new Error(`Guest BGRA readback ${x},${y}: ${actual}`);
 }
 // Packed CPU vertices retain the original sparse guest register locations.
 const sparseVertices=new Float32Array(3*12);
 [[0,0],[8,0],[0,8]].forEach(([x,y],i)=>{sparseVertices.set([x,y,0.5,1,1,0,0,1,0,0,0,1],i*12);});
 renderer.drawGuest({...command,vertexShaderId:103,regs:(1<<0)|(1<<3)|(1<<9),stride:48,
   vertices:new Uint8Array(sparseVertices.buffer),vertexShader:await readFile(resolve(process.argv[2],'sparse.vert.hlsl'),'utf8')});
 const sparseReadback=await renderer.readback(0x80004000);
 for(let y=0;y<8;y++)for(let x=0;x<8;x++){
  const actual=Array.from(sparseReadback.bytes.slice(y*64+x*4,y*64+x*4+4)),expected=x<4&&y<4?[0,0,255,255]:[255,0,0,255];
  if(String(actual)!==String(expected))throw new Error(`Sparse guest attributes pixel ${x},${y}: ${actual}`);
 }
 if(renderer.readbackBytes(0x80004000)!==0)throw new Error('Completed readback remained dirty');
 renderer.setGamma(Uint8Array.from({length:768},(_,i)=>255-i%256));
 const output=device.createTexture({size:[8,8],format:'rgba8unorm',usage:GPUTextureUsage.RENDER_ATTACHMENT|GPUTextureUsage.COPY_SRC});
 await renderer.presentGuest(surface,output.createView(),'rgba8unorm');
 const result=device.createBuffer({size:2048,usage:GPUBufferUsage.MAP_READ|GPUBufferUsage.COPY_DST});const copy=device.createCommandEncoder();copy.copyTextureToBuffer({texture:output},{buffer:result,bytesPerRow:256},[8,8]);device.queue.submit([copy.finish()]);await result.mapAsync(GPUMapMode.READ);
 const finalPixels=new Uint8Array(result.getMappedRange());
 for(let y=0;y<8;y++)for(let x=0;x<8;x++){
  const actual=Array.from(finalPixels.slice(y*256+x*4,y*256+x*4+4)),expected=x<4&&y<4?[0,255,255,255]:[255,255,0,255];
  if(String(actual)!==String(expected))throw new Error(`GuestRenderer pixel ${x},${y}: ${actual}, expected ${expected}`);
 }
 result.unmap();result.destroy();output.destroy();
 // Two colors in one encoder, ring growth mid-frame, then reuse every slot.
 for(let frame=0;frame<6;frame++){
  renderer.clearGuest(surface,{}, {x:0,y:0,w:8,h:8},[],0xf0,0xff0000ff,1,0);
  const red=frame===0?new Uint8Array(4*1024*1024):new Uint8Array(vertices.buffer.slice(0));
  if(frame===0)red.set(new Uint8Array(vertices.buffer));
  const green=new Float32Array(vertices);
  for(let i=0;i<3;i++)green.set([0,1,0,1],i*36+12);
  renderer.drawGuest({...command,vertices:red,viewport:{x:0,y:0,w:4,h:8}});
  renderer.drawGuest({...command,vertices:new Uint8Array(green.buffer),viewport:{x:4,y:0,w:4,h:8}});
  const pixels=await renderer.readback(0x80004000);
  for(const [x,expected] of [[1,[0,0,255,255]],[5,[0,255,0,255]]]){
   const actual=Array.from(pixels.bytes.slice(64+x*4,64+x*4+4));
   if(String(actual)!==String(expected))throw new Error(`Staged draw order/ring reuse frame ${frame}: ${actual}, expected ${expected}`);
  }
 }
 if(renderer.draws.compiledShaders.size!==3)throw new Error('Source-ID shader cache did not reuse compilations');
 if(renderer.draws.bindGroups.size>6)throw new Error('Dynamic uniforms did not reuse bind groups');
 renderer.destroy();
 console.log('Production GuestRenderer: draw uploads, scissor, presentation and gamma readback passed');
} finally { compiler.destroy();device.destroy(); }
if(failures)throw new Error(`${failures} shader fixtures failed; ${count} passed`);
console.log(`${count} real runtime shader fixtures compiled HLSL -> WGSL and passed Dawn module/pipeline validation`);
