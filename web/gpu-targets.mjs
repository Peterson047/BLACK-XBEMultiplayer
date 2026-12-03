// Device-owned guest render targets. No canvas/swapchain lifetime in this cache.
export class GuestTargets {
  constructor(device) { this.device = device; this.targets = new Map(); this.pipelines = new Map(); }
  get({ address, width, height, format }) {
    if (!Number.isInteger(address) || address <= 0 || address > 0xffffffff) throw new Error('Invalid guest target address');
    if (![width, height].every(n => Number.isInteger(n) && n > 0 && n <= this.device.limits.maxTextureDimension2D)) throw new Error('Invalid guest target size');
    if (!['rgba8unorm', 'bgra8unorm', 'depth16unorm', 'depth24plus-stencil8', 'depth32float'].includes(format)) throw new Error(`Unsupported target format: ${format}`);
    const key = `${address}:${format}`;
    let target = this.targets.get(key);
    if (target && (target.width !== width || target.height !== height)) {
      (this.retiredTextures ??= []).push(target.texture); this.targets.delete(key); target = null;
    }
    if (!target) {
      const texture = this.device.createTexture({label: `guest:${address.toString(16)}`, size: [width, height], format,
        usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_SRC | GPUTextureUsage.COPY_DST});
      target = {address, width, height, format, texture, view: texture.createView()}; this.targets.set(key, target);
    }
    return target;
  }
  // Rectangles already expressed in guest target pixels. Matches native Vulkan's
  // full-target fallback when all supplied rectangles clip to empty.
  clear(encoder, {color = null, depth = null, flags, argb, z, stencil, rects}) {
    color = flags & 0xf0 ? color : null;
    depth = flags & 3 ? depth : null;
    if (!color && !depth) return;
    if (color && depth && (color.width !== depth.width || color.height !== depth.height)) throw new Error('Incompatible clear target extents');
    const {width, height} = color || depth;
    const clipped = (rects || []).map(([x0,y0,x1,y1]) => [
      Math.max(0, Math.min(width, Math.trunc(x0))), Math.max(0, Math.min(height, Math.trunc(y0))),
      Math.max(0, Math.min(width, Math.trunc(x1))), Math.max(0, Math.min(height, Math.trunc(y1))),
    ]).filter(([x0,y0,x1,y1]) => x1 > x0 && y1 > y0);
    if (!clipped.length) clipped.push([0,0,width,height]);
    const hasStencil = depth?.format === 'depth24plus-stencil8';
    const clearDepth = !!depth && !!(flags & 1), clearStencil = hasStencil && !!(flags & 2);
    const value = [((argb>>>16)&255)/255, ((argb>>>8)&255)/255, (argb&255)/255, (argb>>>24)/255];
    const whole = clipped.length === 1 && clipped[0].every((n,i) => n === [0,0,width,height][i]);
    const attachment = depth ? {view: depth.view, depthLoadOp: whole && clearDepth ? 'clear' : 'load', depthStoreOp: 'store', depthClearValue: Math.max(0,Math.min(1,z)),
      ...(hasStencil ? {stencilLoadOp: whole && clearStencil ? 'clear' : 'load', stencilStoreOp: 'store', stencilClearValue: stencil & 255} : {})} : undefined;
    const pass = encoder.beginRenderPass({colorAttachments: color ? [{view:color.view,loadOp:whole?'clear':'load',storeOp:'store',clearValue:value}] : [], depthStencilAttachment: attachment});
    if (!whole) {
      const key = `${color?.format}:${depth?.format}:${clearDepth}:${clearStencil}`;
      let pipeline = this.pipelines.get(key);
      if (!pipeline) {
        const code = `struct Params { color: vec4f, depth: vec4f }; @group(0) @binding(0) var<uniform> p: Params;
          @vertex fn vs(@builtin(vertex_index) i:u32) -> @builtin(position) vec4f {
            let xy = array<vec2f,3>(vec2f(-1,-1),vec2f(3,-1),vec2f(-1,3)); return vec4f(xy[i],0,1); }
          ${color || clearDepth ? `struct Out { ${color?'@location(0) color:vec4f,':''} ${clearDepth?'@builtin(frag_depth) depth:f32,':''} };` : ''}
          @fragment fn fs() ${color||clearDepth?'-> Out':''} { ${color||clearDepth?'var o:Out;':''} ${color?'o.color=p.color;':''} ${clearDepth?'o.depth=p.depth.x;':''} ${color||clearDepth?'return o;':''} }`;
        const module = this.device.createShaderModule({code});
        const face = {compare:'always',failOp:'keep',depthFailOp:'keep',passOp:clearStencil?'replace':'keep'};
        pipeline = this.device.createRenderPipeline({layout:'auto', vertex:{module,entryPoint:'vs'}, fragment:{module,entryPoint:'fs',targets:color?[{format:color.format}]:[]},
          primitive:{topology:'triangle-list'}, ...(depth?{depthStencil:{format:depth.format,depthWriteEnabled:clearDepth,depthCompare:'always',stencilFront:face,stencilBack:face,stencilWriteMask:clearStencil?255:0}}:{})});
        this.pipelines.set(key,pipeline);
      }
      pass.setPipeline(pipeline);
      // Stencil-only fragment shaders have no uniforms after dead-code elimination.
      if (color || clearDepth) {
        const data = new Float32Array([...value,Math.max(0,Math.min(1,z)),0,0,0]);
        const buffer = this.device.createBuffer({size:32,usage:GPUBufferUsage.UNIFORM,mappedAtCreation:true});
        new Float32Array(buffer.getMappedRange()).set(data); buffer.unmap();
        pass.setBindGroup(0,this.device.createBindGroup({layout:pipeline.getBindGroupLayout(0),entries:[{binding:0,resource:{buffer}}]}));
        // Destroy after submission completes, never while this encoder is pending.
        this.pendingBuffers ??= []; this.pendingBuffers.push(buffer);
      }
      if (clearStencil) pass.setStencilReference(stencil & 255);
      for (const [x0,y0,x1,y1] of clipped) { pass.setScissorRect(x0,y0,x1-x0,y1-y0); pass.draw(3); }
    }
    pass.end();
  }
  submitted() {
    const buffers = [...(this.pendingBuffers || []), ...(this.retiredTextures || [])]; this.pendingBuffers = []; this.retiredTextures = [];
    return this.device.queue.onSubmittedWorkDone().then(() => buffers.forEach(b => b.destroy()));
  }
  destroy() { for (const r of [...(this.pendingBuffers || []), ...(this.retiredTextures || [])]) r.destroy(); this.pendingBuffers = []; this.retiredTextures = []; for (const t of this.targets.values()) t.texture.destroy(); this.targets.clear(); this.pipelines.clear(); }
}
