// Run with Node and the official Dawn node-webgpu package installed externally.
const {create,globals}=await import(process.env.BLACK_WEBGPU_MODULE || 'webgpu');
Object.assign(globalThis,globals);
const gpu=create(['backend=vulkan']);
const adapter=await gpu.requestAdapter();
if(!adapter) throw new Error('No Vulkan adapter');
console.log(adapter.info);
const device=await adapter.requestDevice();
device.pushErrorScope('validation');
const {GuestTargets}=await import('../web/gpu-targets.mjs');
const targets=new GuestTargets(device);
const color=targets.get({address:4096,width:4,height:4,format:'rgba8unorm'});
const depth=targets.get({address:8192,width:4,height:4,format:'depth24plus-stencil8'});
const enc=device.createCommandEncoder();
targets.clear(enc,{color,depth,flags:243,argb:0xff0000ff,z:1,stencil:7});
targets.clear(enc,{color,depth,flags:243,argb:0xffff0000,z:0.25,stencil:3,rects:[[1,1,3,3]]});
// Stencil-only partial clear must keep depth and color; depth-only must keep stencil.
targets.clear(enc,{color,depth,flags:2,argb:0,z:0,stencil:9,rects:[[1,1,2,2]]});
targets.clear(enc,{color,depth,flags:1,argb:0,z:0.75,stencil:0,rects:[[2,2,3,3]]});
const stencilRead=device.createBuffer({size:1024,usage:GPUBufferUsage.COPY_DST|GPUBufferUsage.MAP_READ});
enc.copyTextureToBuffer({texture:depth.texture,aspect:'stencil-only'},{buffer:stencilRead,bytesPerRow:256},[4,4]);
const result=device.createBuffer({size:64,usage:GPUBufferUsage.STORAGE|GPUBufferUsage.COPY_SRC});
const depthRead=device.createBuffer({size:64,usage:GPUBufferUsage.COPY_DST|GPUBufferUsage.MAP_READ});
const module=device.createShaderModule({code:`@group(0) @binding(0) var d:texture_depth_2d;
@group(0) @binding(1) var<storage,read_write> output:array<f32>;
@compute @workgroup_size(4,4) fn main(@builtin(global_invocation_id) id:vec3u) {output[id.y*4+id.x]=textureLoad(d,vec2i(id.xy),0);}`});
const pipeline=device.createComputePipeline({layout:'auto',compute:{module,entryPoint:'main'}});
const compute=enc.beginComputePass(); compute.setPipeline(pipeline);
compute.setBindGroup(0,device.createBindGroup({layout:pipeline.getBindGroupLayout(0),entries:[
{binding:0,resource:depth.texture.createView({aspect:'depth-only'})},{binding:1,resource:{buffer:result}}]}));
compute.dispatchWorkgroups(1);compute.end();enc.copyBufferToBuffer(result,0,depthRead,0,64);
const read=device.createBuffer({size:1024,usage:GPUBufferUsage.COPY_DST|GPUBufferUsage.MAP_READ});
enc.copyTextureToBuffer({texture:color.texture},{buffer:read,bytesPerRow:256},[4,4]);
device.queue.submit([enc.finish()]); await targets.submitted();
await read.mapAsync(GPUMapMode.READ);
const pixels=new Uint8Array(read.getMappedRange());
for(let y=0;y<4;y++)for(let x=0;x<4;x++){
 const actual=Array.from(pixels.slice(y*256+x*4,y*256+x*4+4));
 const expected=x>=1&&x<3&&y>=1&&y<3?[255,0,0,255]:[0,0,255,255];
 if(String(actual)!==String(expected)) throw new Error(`Pixel ${x},${y}: ${actual} expected ${expected}`);
}
read.unmap();
await stencilRead.mapAsync(GPUMapMode.READ);await depthRead.mapAsync(GPUMapMode.READ);
const ss=new Uint8Array(stencilRead.getMappedRange()), zz=new Float32Array(depthRead.getMappedRange());
for(let y=0;y<4;y++)for(let x=0;x<4;x++){
 const inside=x>=1&&x<3&&y>=1&&y<3;
 const expectedStencil=x===1&&y===1?9:inside?3:7;
 const expectedDepth=x===2&&y===2?0.75:inside?0.25:1;
 if(ss[y*256+x]!==expectedStencil)throw new Error(`Stencil ${x},${y}: ${ss[y*256+x]}`);
 if(Math.abs(zz[y*4+x]-expectedDepth)>0.00001)throw new Error(`Depth ${x},${y}: ${zz[y*4+x]}`);
}
stencilRead.unmap();depthRead.unmap();stencilRead.destroy();depthRead.destroy();result.destroy();
const error=await device.popErrorScope(); if(error)throw new Error(error.message);
console.log('Actual WebGPU color readback and depth/stencil clear validation passed');
targets.destroy();read.destroy();device.destroy();
