// Draw executor for the converted float4 vertex path of gpu::Assemble.
// Command payloads are copied before returning to a guest pthread.
const compare = v => ['never','less','equal','less-equal','greater','not-equal','greater-equal','always'][v-0x200] || 'less-equal';
const operation = v => ({32778:'subtract',32779:'reverse-subtract',32775:'min',32776:'max'}[v] || 'add');
const stencilOp = v => ({0:'zero',7681:'replace',7682:'increment-clamp',7683:'decrement-clamp',5386:'invert',34055:'increment-wrap',34056:'decrement-wrap'}[v] || 'keep');
function factor(v, alpha) {
  return ({0:'zero',1:'one',768:alpha?'src-alpha':'src',769:alpha?'one-minus-src-alpha':'one-minus-src',770:'src-alpha',771:'one-minus-src-alpha',772:'dst-alpha',773:'one-minus-dst-alpha',774:alpha?'dst-alpha':'dst',775:alpha?'one-minus-dst-alpha':'one-minus-dst',776:'src-alpha-saturated',32769:'constant',32771:'constant',32770:'one-minus-constant',32772:'one-minus-constant'})[v] || 'one';
}

class RingBuffer {
  constructor(device, size, usage, alignment = 4) {
    this.device = device;
    this.defaultSize = size;
    this.usage = usage;
    this.alignment = alignment;
    this.buffers = [
      device.createBuffer({ size, usage }),
      device.createBuffer({ size, usage }),
      device.createBuffer({ size, usage })
    ];
    this.slot = 0;
    this.offset = 0;
    this.retired = [];
    this.staging = new Map();
    this.dirty = new Map();
  }
  stage(buffer, offset, data) {
    let bytes=this.staging.get(buffer);
    if(!bytes){bytes=new Uint8Array(buffer.size);this.staging.set(buffer,bytes);}
    bytes.set(new Uint8Array(data.buffer,data.byteOffset,data.byteLength),offset);
    this.dirty.set(buffer,Math.max(this.dirty.get(buffer)||0,offset+data.byteLength));
  }
  flushUploads() {
    for(const [buffer,length] of this.dirty)this.device.queue.writeBuffer(buffer,0,this.staging.get(buffer),0,length);
    this.dirty.clear();
  }
  write(data) {
    let toWrite = data;
    if (data.byteLength % 4 !== 0) {
      const padded = new Uint8Array(Math.ceil(data.byteLength / 4) * 4);
      padded.set(data instanceof Uint8Array ? data : new Uint8Array(data.buffer, data.byteOffset, data.byteLength));
      toWrite = padded;
    }
    const bytes = toWrite.byteLength;
    if (bytes === 0) return null;
    const aligned = Math.ceil(this.offset / this.alignment) * this.alignment;
    let buf = this.buffers[this.slot];
    if (aligned + bytes <= buf.size) {
      this.stage(buf, aligned, toWrite);
      this.offset = aligned + bytes;
      return { buffer: buf, offset: aligned, size: bytes };
    }
    const newSize = Math.max(buf.size * 2, Math.ceil((aligned + bytes) / 65536 + 1) * 65536);
    const newBuf = this.device.createBuffer({ size: newSize, usage: this.usage });
    this.retired.push(buf);
    this.buffers[this.slot] = newBuf;
    this.stage(newBuf, 0, toWrite);
    this.offset = bytes;
    return { buffer: newBuf, offset: 0, size: bytes };
  }
  submitted() {
    this.slot = (this.slot + 1) % this.buffers.length;
    this.offset = 0;
    if (this.retired.length > 0) {
      const old = this.retired;
      this.retired = [];
      return this.device.queue.onSubmittedWorkDone().then(() => old.forEach(b => {b.destroy();this.staging.delete(b);}));
    }
    return Promise.resolve();
  }
  destroy() {
    for (const b of this.buffers) b.destroy();
    for (const b of this.retired) b.destroy();
    this.retired = [];
    this.staging.clear();this.dirty.clear();
  }
}

export class GuestDraws {
  constructor(device, compiler) {
    this.device = device;
    this.compiler = compiler;
    this.pipelines = new Map();
    this.compiledShaders = new Map();
    this.maxCompiledShaders = 512;
    this.bindGroups = new Map();
    this.resourceIds = new WeakMap();
    this.nextResourceId = 1;
    this.maxBindGroups = 2048;
    this.pending = [];
    this.vertexRing = new RingBuffer(device, 4 * 1024 * 1024, GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST, 16);
    this.indexRing = new RingBuffer(device, 2 * 1024 * 1024, GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST, 4);
    this.uniformRing = new RingBuffer(device, 4 * 1024 * 1024, GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST, 256);
    this.currentPass = null;
    this.currentPassColor = null;
    this.currentPassDepth = null;
    this.currentEncoder = null;
  }
  compileShader(source,stage,sourceId) {
    const compile=()=>this.compiler.compile(source,stage,stage==='fragment'?{samplerBias:true}:{});
    if(sourceId===undefined)return compile();
    // C++ source IDs are globally unique per generation, including eviction.
    // Fixtures/legacy callers without IDs retain content-keyed compilation.
    const key=`${stage}:${sourceId}`;
    let compiled=this.compiledShaders.get(key);
    if(compiled){
      this.compiledShaders.delete(key);this.compiledShaders.set(key,compiled);
    }else{
      compiled=compile();this.compiledShaders.set(key,compiled);
      if(this.compiledShaders.size>this.maxCompiledShaders)this.compiledShaders.delete(this.compiledShaders.keys().next().value);
    }
    return compiled;
  }
  resourceId(resource) {
    let id=this.resourceIds.get(resource);
    if(id===undefined){
      if(this.nextResourceId>Number.MAX_SAFE_INTEGER)throw new Error('WebGPU resource IDs exhausted');
      id=this.nextResourceId++;this.resourceIds.set(resource,id);
    }
    return id;
  }
  flushUploads() {
    this.vertexRing.flushUploads();this.indexRing.flushUploads();this.uniformRing.flushUploads();
  }
  endPass() {
    if (this.currentPass) {
      this.currentPass.end();
      this.currentPass = null;
      this.currentPassColor = null;
      this.currentPassDepth = null;
      this.currentEncoder = null;
    }
  }
  buffer(data, usage) {
    if (usage === GPUBufferUsage.VERTEX) return this.vertexRing.write(data);
    if (usage === GPUBufferUsage.INDEX) return this.indexRing.write(data);
    if (usage === GPUBufferUsage.UNIFORM) return this.uniformRing.write(data);
    const buffer = this.device.createBuffer({ size: Math.max(4, Math.ceil(data.byteLength / 4) * 4), usage, mappedAtCreation: true });
    new Uint8Array(buffer.getMappedRange()).set(data);
    buffer.unmap();
    this.pending.push(buffer);
    return { buffer, offset: 0, size: data.byteLength };
  }
  draw(encoder, command, color, depth, textures) {
    const {simple:m,rs,regs,stride,topology}=command;
    const state=method=>m[method/4] || 0;
    if(!color&&!depth)return;
    if(topology==='point-list')throw new Error('WebGPU: Xbox point expansion not ported');
    if(rs[139]===0x1b01)throw new Error('WebGPU: Xbox wireframe not ported');
    if(state(0x17cc))throw new Error('WebGPU: occlusion-counted draws not ported');
    const [w,h]=[color||depth].map(t=>[t.width,t.height])[0];
    const v=command.viewport;let [x0,y0,x1,y1]=[v.x,v.y,v.x+v.w,v.y+v.h];
    if(command.scissor){const s=command.scissor;x0=Math.max(x0,s[0]);y0=Math.max(y0,s[1]);x1=Math.min(x1,s[2]);y1=Math.min(y1,s[3]);}
    x0=Math.max(0,Math.min(w,x0));y0=Math.max(0,Math.min(h,y0));x1=Math.max(x0,Math.min(w,x1));y1=Math.max(y0,Math.min(h,y1));
    if(x1===x0||y1===y0)return;

    const vs=this.compileShader(command.vertexShader,'vertex',command.vertexShaderId);
    const fs=this.compileShader(command.fragmentShader,'fragment',command.fragmentShaderId);
    const attributes=[];let location=0;
    for(let r=0;r<16;r++)if(regs>>r&1)attributes.push({shaderLocation:r,offset:location++*16,format:'float32x4'});
    const cw=state(0x358),writeMask=((cw>>>16)&1)|(((cw>>>8)&1)<<1)|((cw&1)<<2)|(((cw>>>24)&1)<<3);
    const blend=state(0x304)?{color:{srcFactor:factor(state(0x344),false),dstFactor:factor(state(0x348),false),operation:operation(state(0x350))},alpha:{srcFactor:factor(state(0x344),true),dstFactor:factor(state(0x348),true),operation:operation(state(0x350))}}:undefined;
    const stencil=rs[144]?{compare:compare(state(0x364)),failOp:stencilOp(rs[145]),depthFailOp:stencilOp(state(0x374)),passOp:stencilOp(state(0x378))}:{compare:'always',failOp:'keep',depthFailOp:'keep',passOp:'keep'};
    const primitive={topology,cullMode:rs[147]&&topology==='triangle-list'?'back':'none',frontFace:rs[147]===0x900?'ccw':'cw'};
    if(topology.endsWith('strip'))primitive.stripIndexFormat='uint32';
    const descriptor={primitive,buffers:[{arrayStride:stride,attributes}],targets:color?[{format:color.format,writeMask,blend}]:[],
      depthStencil:depth?{format:depth.format,depthWriteEnabled:!!rs[143]&&!!state(0x35c),depthCompare:rs[143]?compare(state(0x354)):'always',stencilFront:stencil,stencilBack:stencil,stencilReadMask:rs[144]?state(0x36c)&255:255,stencilWriteMask:rs[144]?state(0x360)&255:0,depthBias:command.depthBias||0,depthBiasSlopeScale:command.depthSlope||0}:undefined};
    const key=JSON.stringify([vs.id??vs.code,fs.id??fs.code,descriptor,textures.map(t=>[t.kind,t.shadow])]);
    let cached=this.pipelines.get(key);
    if(!cached){
      const entries=[{binding:0,visibility:GPUShaderStage.VERTEX|GPUShaderStage.FRAGMENT,buffer:{type:'uniform',hasDynamicOffset:true}},{binding:1,visibility:GPUShaderStage.VERTEX|GPUShaderStage.FRAGMENT,buffer:{type:'uniform',hasDynamicOffset:true}}];
      entries.push({binding:10,visibility:GPUShaderStage.FRAGMENT,buffer:{type:'uniform',hasDynamicOffset:true}});
      textures.forEach((t,i)=>{
        entries.push({binding:2+i,visibility:GPUShaderStage.FRAGMENT,texture:{sampleType:t.shadow?'depth':'float',viewDimension:t.kind===3?'cube':t.kind===2?'3d':'2d'}});
        entries.push({binding:6+i,visibility:GPUShaderStage.FRAGMENT,sampler:{type:t.shadow?'comparison':'filtering'}});
      });
      const bindings=this.device.createBindGroupLayout({entries});
      const layout=this.device.createPipelineLayout({bindGroupLayouts:[bindings]});
      const pipeline=this.device.createRenderPipeline({layout,vertex:{module:this.device.createShaderModule({code:vs.code}),entryPoint:'main',buffers:descriptor.buffers},fragment:{module:this.device.createShaderModule({code:fs.code}),entryPoint:'main',targets:descriptor.targets},primitive,depthStencil:descriptor.depthStencil});
      cached={pipeline,bindings};this.pipelines.set(key,cached);
    }
    const vb=this.vertexRing.write(command.vertices);
    const ib=command.indices&&command.indices.length?this.indexRing.write(command.indices):null;
    const vc=this.uniformRing.write(command.vertexConstants);
    const dc=this.uniformRing.write(command.drawConstants);
    const bias=this.uniformRing.write(new Uint8Array(Float32Array.from(textures,t=>t.lodBias||0).buffer));
    // Buffer objects and binding ranges identify a group; per-draw uniform
    // offsets are dynamic. Object IDs never depend on addresses/content hashes,
    // so ring growth and replacement texture views cannot reuse a stale group.
    const bindKey=[this.resourceId(cached.bindings),
      this.resourceId(vc.buffer),vc.size,this.resourceId(dc.buffer),dc.size,
      this.resourceId(bias.buffer),bias.size,
      ...textures.flatMap(t=>[this.resourceId(t.view),this.resourceId(t.sampler)])].join(':');
    let bindGroup=this.bindGroups.get(bindKey);
    if(bindGroup){
      this.bindGroups.delete(bindKey);this.bindGroups.set(bindKey,bindGroup);
    }else{
      const entries=[{binding:0,resource:{buffer:vc.buffer,offset:0,size:vc.size}},
        {binding:1,resource:{buffer:dc.buffer,offset:0,size:dc.size}},
        {binding:10,resource:{buffer:bias.buffer,offset:0,size:bias.size}}];
      textures.forEach((t,i)=>{entries.push({binding:2+i,resource:t.view},{binding:6+i,resource:t.sampler});});
      bindGroup=this.device.createBindGroup({layout:cached.bindings,entries});
      this.bindGroups.set(bindKey,bindGroup);
      if(this.bindGroups.size>this.maxBindGroups)this.bindGroups.delete(this.bindGroups.keys().next().value);
    }

    if(this.currentPass&&(this.currentEncoder!==encoder||this.currentPassColor!==color?.view||this.currentPassDepth!==depth?.view)){
      this.endPass();
    }
    if(!this.currentPass){
      this.currentEncoder=encoder;
      this.currentPassColor=color?.view;
      this.currentPassDepth=depth?.view;
      this.currentPass=encoder.beginRenderPass({
        colorAttachments:color?[{view:color.view,loadOp:'load',storeOp:'store'}]:[],
        depthStencilAttachment:depth?{view:depth.view,depthLoadOp:'load',depthStoreOp:'store',stencilLoadOp:'load',stencilStoreOp:'store'}:undefined
      });
    }
    const pass=this.currentPass;
    pass.setPipeline(cached.pipeline);
    // Dynamic offsets are ordered by binding number: 0, 1, then 10.
    pass.setBindGroup(0,bindGroup,[vc.offset,dc.offset,bias.offset]);
    pass.setVertexBuffer(0,vb.buffer,vb.offset,vb.size);
    pass.setViewport(0,0,w,h,0,1);
    pass.setScissorRect(x0,y0,x1-x0,y1-y0);
    const bc=state(0x34c);
    pass.setBlendConstant([((bc>>>16)&255)/255,((bc>>>8)&255)/255,(bc&255)/255,(bc>>>24)/255]);
    pass.setStencilReference(state(0x368)&255);
    if(ib){pass.setIndexBuffer(ib.buffer,'uint32',ib.offset,ib.size);pass.drawIndexed(command.indices.length);}else pass.draw(command.vertexCount);
  }
  submitted() {
    this.endPass();
    const retired = this.pending;
    this.pending = [];
    return Promise.all([
      this.vertexRing.submitted(),
      this.indexRing.submitted(),
      this.uniformRing.submitted(),
      retired.length ? this.device.queue.onSubmittedWorkDone().then(() => retired.forEach(b => b.destroy())) : Promise.resolve()
    ]);
  }
  destroy() {
    this.endPass();
    this.vertexRing.destroy();
    this.indexRing.destroy();
    this.uniformRing.destroy();
    this.pending.forEach(b => b.destroy());
    this.pending = [];
    this.pipelines.clear();
    this.compiledShaders.clear();
    this.bindGroups.clear();
  }
}
