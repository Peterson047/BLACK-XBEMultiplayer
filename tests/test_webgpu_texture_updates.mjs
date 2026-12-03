import {GuestTextures} from '../web/gpu-textures.mjs';
import {GuestTargets} from '../web/gpu-targets.mjs';
const {create,globals}=await import(process.env.BLACK_WEBGPU_MODULE || 'webgpu');Object.assign(globalThis,globals);
const gpu=create(['backend=vulkan']);const adapter=await gpu.requestAdapter();if(!adapter)throw new Error('No Vulkan adapter');const device=await adapter.requestDevice();
device.pushErrorScope('validation');
const targets=new GuestTargets(device),textures=new GuestTextures(device,targets);
const output=device.createTexture({size:[4,2],format:'rgba8unorm',usage:GPUTextureUsage.RENDER_ATTACHMENT|GPUTextureUsage.COPY_SRC});
const module=device.createShaderModule({code:`@group(0) @binding(0) var image:texture_2d<f32>;
@vertex fn vs(@builtin(vertex_index) id:u32)->@builtin(position) vec4f {let p=array<vec2f,3>(vec2f(-1,-1),vec2f(3,-1),vec2f(-1,3));return vec4f(p[id],0,1);}
@fragment fn fs()->@location(0) vec4f{return textureLoad(image,vec2i(0),0);}`});
const pipeline=device.createRenderPipeline({layout:'auto',vertex:{module,entryPoint:'vs'},fragment:{module,entryPoint:'fs',targets:[{format:'rgba8unorm'}]}});
const descriptor={address:4096,width:1,height:1,depth:1,levels:1,kind:1,shadow:0,format:'bgra8unorm',version:'1'};
const upload=bytes=>[{level:0,face:0,width:1,height:1,depth:1,rowPitch:4,bytes:Uint8Array.from(bytes)}];
const encoder=device.createCommandEncoder();
const draw=(view,x,loadOp)=>{const pass=encoder.beginRenderPass({colorAttachments:[{view:output.createView(),loadOp,storeOp:'store'}]});pass.setPipeline(pipeline);pass.setBindGroup(0,device.createBindGroup({layout:pipeline.getBindGroupLayout(0),entries:[{binding:0,resource:view}]}));pass.setScissorRect(x,0,2,2);pass.draw(3);pass.end();};
if(!textures.needsUpload(descriptor))throw new Error('Initial upload was not requested');
const red=textures.bind(encoder,descriptor,upload([0,0,255,255]),Array(32).fill(0));draw(red.view,0,'clear');
if(textures.needsUpload(descriptor))throw new Error('Unchanged revision requested upload');
const changed={...descriptor,version:'2'};
if(!textures.needsUpload(changed))throw new Error('Updated pixels were ignored');
const green=textures.bind(encoder,changed,upload([0,255,0,255]),Array(32).fill(0));draw(green.view,2,'load');
if(red.texture!==green.texture)throw new Error('Revision update recreated the texture');
textures.bind(encoder,changed,[],Array(32).fill(0)); // unchanged: no transfer required
const read=device.createBuffer({size:512,usage:GPUBufferUsage.COPY_DST|GPUBufferUsage.MAP_READ});encoder.copyTextureToBuffer({texture:output},{buffer:read,bytesPerRow:256},[4,2]);device.queue.submit([encoder.finish()]);await textures.submitted();await read.mapAsync(GPUMapMode.READ);
const pixels=new Uint8Array(read.getMappedRange());for(let y=0;y<2;y++)for(let x=0;x<4;x++){const actual=Array.from(pixels.slice(y*256+x*4,y*256+x*4+4)),expected=x<2?[255,0,0,255]:[0,255,0,255];if(String(actual)!==String(expected))throw new Error(`Ordered texture pixel ${x},${y}: ${actual}`);}
read.unmap();const error=await device.popErrorScope();if(error)throw new Error(error.message);
textures.destroy();targets.destroy();read.destroy();output.destroy();device.destroy();
console.log('Real WebGPU: texture updates preserve draw order, reuse allocation and skip unchanged revisions');
