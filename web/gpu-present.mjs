export class GuestPresenter {
  constructor(device) {
    this.device = device;
    this.pipelines = new Map();
    this.sampler = device.createSampler({ magFilter: 'linear', minFilter: 'linear' });
    this.lutBuffer = device.createBuffer({ size: 4096, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.ramp = Uint8Array.from({ length: 768 }, (_, i) => i % 256);
    this.lutDirty = true;
    this.lutValues = new Float32Array(1024);
    this.bindGroups = new WeakMap();
  }
  setGamma(ramp) {
    if (ramp.length !== 768) throw new Error('Invalid Xbox gamma ramp');
    let changed = false;
    for (let i = 0; i < 768; i++) {
      if (this.ramp[i] !== ramp[i]) { changed = true; break; }
    }
    if (changed) {
      this.ramp.set(ramp);
      this.lutDirty = true;
    }
  }
  updateLut() {
    if (!this.lutDirty) return;
    for (let i = 0; i < 256; i++) {
      this.lutValues[i * 4] = this.ramp[i] / 255;
      this.lutValues[i * 4 + 1] = this.ramp[256 + i] / 255;
      this.lutValues[i * 4 + 2] = this.ramp[512 + i] / 255;
      this.lutValues[i * 4 + 3] = 1;
    }
    this.device.queue.writeBuffer(this.lutBuffer, 0, this.lutValues);
    this.lutDirty = false;
  }
  present(encoder, source, output, format) {
    this.updateLut();
    let pipeline = this.pipelines.get(format);
    if (!pipeline) {
      const module = this.device.createShaderModule({
        code: `struct V { @builtin(position) pos:vec4f, @location(0) uv:vec2f };
@vertex fn vs(@builtin(vertex_index) id:u32)->V {let xy=array<vec2f,3>(vec2f(-1,-1),vec2f(3,-1),vec2f(-1,3));var o:V;o.pos=vec4f(xy[id],0,1);o.uv=vec2f((xy[id].x+1)*0.5,(1-xy[id].y)*0.5);return o;}
@group(0) @binding(0) var image:texture_2d<f32>;
@group(0) @binding(1) var smp:sampler;
@group(0) @binding(2) var<uniform> gamma:array<vec4f,256>;
@fragment fn fs(i:V)->@location(0) vec4f {
 let c=clamp(textureSampleLevel(image,smp,i.uv,0).rgb,vec3f(0),vec3f(1))*255;
 let lo=vec3u(floor(c));let hi=min(lo+vec3u(1),vec3u(255));let f=fract(c);
 return vec4f(mix(vec3f(gamma[lo.r].r,gamma[lo.g].g,gamma[lo.b].b),vec3f(gamma[hi.r].r,gamma[hi.g].g,gamma[hi.b].b),f),1);
}`
      });
      pipeline = this.device.createRenderPipeline({
        layout: 'auto',
        vertex: { module, entryPoint: 'vs' },
        fragment: { module, entryPoint: 'fs', targets: [{ format }] }
      });
      this.pipelines.set(format, pipeline);
    }
    let bgEntry = this.bindGroups.get(source.view);
    if (!bgEntry || bgEntry.format !== format) {
      const bindings = this.device.createBindGroup({
        layout: pipeline.getBindGroupLayout(0),
        entries: [
          { binding: 0, resource: source.view },
          { binding: 1, resource: this.sampler },
          { binding: 2, resource: { buffer: this.lutBuffer } }
        ]
      });
      bgEntry = { bindings, format };
      this.bindGroups.set(source.view, bgEntry);
    }
    const pass = encoder.beginRenderPass({
      colorAttachments: [{ view: output, loadOp: 'clear', storeOp: 'store', clearValue: [0, 0, 0, 1] }]
    });
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, bgEntry.bindings);
    pass.draw(3);
    pass.end();
  }
  submitted() {
    return Promise.resolve();
  }
  destroy() {
    this.lutBuffer.destroy();
    this.pipelines.clear();
  }
}
