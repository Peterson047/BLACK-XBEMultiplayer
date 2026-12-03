import {GuestPresenter} from './gpu-present.mjs';
import {GuestTargets} from './gpu-targets.mjs';
import {GuestDraws} from './gpu-draw.mjs';
import {GuestTextures} from './gpu-textures.mjs';
// The same command owner runs in browser or native Dawn validation. Canvas
// presentation is owned by the browser adapter, not by guest render targets.
export class GuestRenderer {
  constructor(device,compiler){
    this.device=device;
    this.presenter=new GuestPresenter(device);
    this.targets=new GuestTargets(device);
    this.draws=new GuestDraws(device,compiler);
    this.textures=new GuestTextures(device,this.targets);
    this.encoder=null;
  }
  describe(surface,depth){
    if(!surface.header&&!surface.data)return null;
    const width=surface.size?(surface.size&4095)+1:2**((surface.format>>>20)&15);
    const height=surface.size?((surface.size>>>12)&4095)+1:2**((surface.format>>>24)&15);
    const data=surface.data>>>0;
    const address=data<64*1024*1024?(data|0x80000000)>>>0:data;
    return this.targets.get({address,width,height,format:depth?'depth24plus-stencil8':'bgra8unorm'});
  }
  hasTarget(address,depth){address>>>=0;return [...this.targets.targets.values()].some(t=>t.address===address&&t.format.startsWith('depth')===!!depth);}
  clearGuest(rt,zs,viewport,rects,flags,argb,z,stencil){
    this.draws.endPass();
    this.encoder??=this.device.createCommandEncoder();
    const target=flags&0xf0?this.describe(rt,false):null;
    this.targets.clear(this.encoder,{color:target,depth:flags&3?this.describe(zs,true):null,flags,argb,z,stencil,rects:rects.length?rects:[[viewport.x,viewport.y,viewport.x+viewport.w,viewport.y+viewport.h]]});
    if(target)target.writeEpoch=(target.writeEpoch||0)+1;
  }
  drawGuest(command){
    this.encoder??=this.device.createCommandEncoder();
    const color=this.describe(command.rt,false),depth=command.rs[143]||command.rs[144]?this.describe(command.zs,true):null;
    const hasUploads = command.textures.some(t => this.textures.needsUpload(t));
    const hasFeedback = command.textures.some(t => (color && t.address === color.address) || (depth && t.address === depth.address));
    if (hasUploads || hasFeedback) {
      this.draws.endPass();
    }
    const bound=command.textures.map(t=>this.textures.bind(this.encoder,t,t.uploads,t.tss,[color?.texture,depth?.texture]));
    this.draws.draw(this.encoder,command,color,depth,bound);
    if(color)color.writeEpoch=(color.writeEpoch||0)+1;
  }
  readbackBytes(address){
    address>>>=0;
    const target=this.targets.targets.get(`${address}:bgra8unorm`);
    if(target && (target.writeEpoch||0)!==(target.readEpoch||0))return Math.ceil(target.width*4/64)*64*target.height;
    if(this.hasTarget(address,true))throw new Error('WebGPU: depth readback not ported');
    return 0; // CPU-only resources have no GPU result to retrieve.
  }
  async readback(address){
    address>>>=0;
    const target=this.targets.targets.get(`${address}:bgra8unorm`);
    if(!target||(target.writeEpoch||0)===(target.readEpoch||0))return null;
    this.draws.endPass();
    const epoch=target.writeEpoch,pitch=Math.ceil(target.width*4/256)*256,guestPitch=Math.ceil(target.width*4/64)*64;
    const buffer=this.device.createBuffer({size:pitch*target.height,usage:GPUBufferUsage.COPY_DST|GPUBufferUsage.MAP_READ});
    try {
      this.encoder??=this.device.createCommandEncoder();
      this.encoder.copyTextureToBuffer({texture:target.texture},{buffer,bytesPerRow:pitch},[target.width,target.height]);
      await this.flush();await buffer.mapAsync(GPUMapMode.READ);
      const mapped=new Uint8Array(buffer.getMappedRange()),bytes=new Uint8Array(guestPitch*target.height);
      for(let y=0;y<target.height;y++)bytes.set(mapped.subarray(y*pitch,y*pitch+target.width*4),y*guestPitch);
      buffer.unmap();target.readEpoch=epoch;return {bytes,width:target.width,height:target.height,guestPitch};
    } finally {buffer.destroy();}
  }
  setGamma(ramp){this.presenter.setGamma(ramp);}
  presentGuest(front,output,format){
    this.draws.endPass();
    this.encoder??=this.device.createCommandEncoder();
    const source=this.describe(front,false);
    if(!source)throw new Error('Missing guest front buffer');
    this.presenter.present(this.encoder,source,output,format);
    return this.flush();
  }
  flush(){
    this.draws.endPass();
    if(!this.encoder)return Promise.resolve();
    this.draws.flushUploads();
    this.device.queue.submit([this.encoder.finish()]);this.encoder=null;
    return Promise.all([this.presenter.submitted(),this.targets.submitted(),this.draws.submitted(),this.textures.submitted()]);
  }
  destroy(){
    this.draws.endPass();
    this.presenter.destroy();
    this.draws.destroy();
    this.textures.destroy();
    this.targets.destroy();
  }
}
