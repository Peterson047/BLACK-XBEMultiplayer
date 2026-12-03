// Actual mip-selection readback through the production sampler and Slang lowering.
import {readFile} from 'node:fs/promises';
import {resolve} from 'node:path';
import {pathToFileURL} from 'node:url';
import {createShaderCompiler} from '../web/shader-compiler.mjs';
import {GuestTextures} from '../web/gpu-textures.mjs';
const {create,globals}=await import(process.env.BLACK_WEBGPU_MODULE);Object.assign(globalThis,globals);
const gpu=create(['backend=vulkan']);const adapter=await gpu.requestAdapter();const device=await adapter.requestDevice();
const slangPath=pathToFileURL(resolve(process.env.BLACK_SLANG_MODULE));
const {default:createSlang}=await import(slangPath);
const compiler=await createShaderCompiler(createSlang,{wasmBinary:await readFile(new URL('./slang-wasm.wasm',slangPath))});
const textures=new GuestTextures(device,{targets:new Map()});
const source=`Texture2D tex0 : register(t0);
SamplerState smp0 : register(s0);
float4 main(float4 position : SV_Position) : SV_Target { return tex0.Sample(smp0, (position.xy / float2(4, 4))); }`;
const fs=compiler.compile(source,'fragment',{samplerBias:true});
if(!fs.code.includes('textureSampleBias'))throw new Error('Bias was not lowered into WGSL sampling');
const vertex=device.createShaderModule({code:`@vertex fn main(@builtin(vertex_index) i:u32)->@builtin(position) vec4f {let p=array<vec2f,3>(vec2f(-1,-1),vec2f(3,-1),vec2f(-1,3));return vec4f(p[i],0,1);}`});
device.pushErrorScope('validation');
const pipeline=device.createRenderPipeline({layout:'auto',vertex:{module:vertex},fragment:{module:device.createShaderModule({code:fs.code}),targets:[{format:'rgba8unorm'}]}});
const colors=[[255,0,0,255],[0,255,0,255],[0,0,255,255]];
const descriptor={address:4096,width:4,height:4,depth:1,levels:3,kind:1,shadow:0,format:'rgba8unorm',version:'1'};
const uploads=colors.map((color,level)=>{const size=4>>level;return {level,face:0,width:size,height:size,depth:1,rowPitch:size*4,bytes:Uint8Array.from({length:size*size*4},(_,i)=>color[i%4])};});
try {
 for(const [bias,expected] of [[0,colors[0]],[1,colors[1]],[2,colors[2]],[-1,colors[0]]]) {
  const encoder=device.createCommandEncoder();
  const tss=Array(32).fill(0);tss[3]=tss[4]=tss[5]=1;tss[6]=new Uint32Array(Float32Array.of(bias).buffer)[0];
  const bound=textures.bind(encoder,descriptor,uploads,tss);
  if(bound.lodBias!==bias)throw new Error('Guest IEEE float bias decoded incorrectly');
  const uniform=device.createBuffer({size:16,usage:GPUBufferUsage.UNIFORM,mappedAtCreation:true});new Float32Array(uniform.getMappedRange()).set([bound.lodBias,0,0,0]);uniform.unmap();
  const output=device.createTexture({size:[4,4],format:'rgba8unorm',usage:GPUTextureUsage.RENDER_ATTACHMENT|GPUTextureUsage.COPY_SRC});
  const read=device.createBuffer({size:1024,usage:GPUBufferUsage.MAP_READ|GPUBufferUsage.COPY_DST});
  const pass=encoder.beginRenderPass({colorAttachments:[{view:output.createView(),loadOp:'clear',storeOp:'store'}]});pass.setPipeline(pipeline);
  pass.setBindGroup(0,device.createBindGroup({layout:pipeline.getBindGroupLayout(0),entries:[{binding:2,resource:bound.view},{binding:6,resource:bound.sampler},{binding:10,resource:{buffer:uniform}}]}));pass.draw(3);pass.end();
  encoder.copyTextureToBuffer({texture:output},{buffer:read,bytesPerRow:256},[4,4]);device.queue.submit([encoder.finish()]);await read.mapAsync(GPUMapMode.READ);
  const bytes=new Uint8Array(read.getMappedRange());
  for(let y=0;y<4;y++)for(let x=0;x<4;x++){const actual=Array.from(bytes.subarray(y*256+x*4,y*256+x*4+4));if(String(actual)!==String(expected))throw new Error(`Bias ${bias}: ${actual}, expected ${expected}`);}
  read.unmap();read.destroy();uniform.destroy();output.destroy();await textures.submitted();
 }
 const error=await device.popErrorScope();if(error)throw new Error(error.message);
 console.log('Actual LOD bias -1/0/1/2 mip selection and sampler float decoding passed');
} finally {textures.destroy();compiler.destroy();device.destroy();}
