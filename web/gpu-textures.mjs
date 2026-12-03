// Uploads are encoded in draw order, rather than queue.writeTexture: later
// guest writes must not change the texture seen by an earlier unsubmitted draw.
export class GuestTextures {
  constructor(device, targets){this.device=device;this.targets=targets;this.cache=new Map();this.samplers=new Map();this.retired=[];this.targetViews=new WeakMap();}
  findTarget(address,shadow){
    // Preserve the map's first matching target without allocating an array for
    // each stage in both needsUpload and bind.
    for(const target of this.targets.targets.values())
      if(target.address===address&&target.format.startsWith('depth')===!!shadow)return target;
    return undefined;
  }
  needsUpload(descriptor){
    const d=descriptor;
    if(!d)return false;
    const existing=this.findTarget(d.address,d.shadow);
    if(existing)return false;
    const isDummy = (d.address === 0);
    const key = isDummy ? 'dummy_1x1' : `${d.address}:${d.width}:${d.height}:${d.depth}:${d.levels}:${d.kind}:${d.format}`;
    const cached=this.cache.get(key);
    return !cached || d.version===undefined || cached.version!==d.version;
  }
  bind(encoder, descriptor, levels, tss, attachments=[]){
    const d=descriptor;
    const existing=this.findTarget(d.address,d.shadow);
    let texture,view;
    if(existing){
      texture=existing.texture;
      if(attachments.includes(texture)){
        const snapshot=this.device.createTexture({size:[existing.width,existing.height],format:existing.format,usage:GPUTextureUsage.COPY_DST|GPUTextureUsage.TEXTURE_BINDING});
        encoder.copyTextureToTexture({texture},{texture:snapshot},[existing.width,existing.height]);this.retired.push(snapshot);texture=snapshot;
      }
      if(texture!==existing.texture){
        // Feedback snapshots are distinct per bind/draw and must keep seeing
        // the contents captured at that exact point in command order.
        view=texture.createView(d.shadow?{aspect:'depth-only'}:{});
      }else{
        let views=this.targetViews.get(texture);
        if(!views){views=new Map();this.targetViews.set(texture,views);}
        const aspect=d.shadow?'depth-only':'all';
        view=views.get(aspect);
        if(!view){
          view=d.shadow?texture.createView({aspect}):existing.view;
          views.set(aspect,view);
        }
      }
    }
    else {
      if(d.format.startsWith('bc')&&!this.device.features.has('texture-compression-bc'))throw new Error('WebGPU: texture-compression-bc unavailable');
      const isDummy = (d.address === 0);
      const key = isDummy ? 'dummy_1x1' : `${d.address}:${d.width}:${d.height}:${d.depth}:${d.levels}:${d.kind}:${d.format}`;
      let cached=this.cache.get(key);
      if(!cached){
        texture=this.device.createTexture({size:[d.width,d.height,d.kind===3?6:d.depth],dimension:d.kind===2?'3d':'2d',format:d.format,mipLevelCount:d.levels,usage:GPUTextureUsage.TEXTURE_BINDING|GPUTextureUsage.COPY_DST|GPUTextureUsage.COPY_SRC});
        view=texture.createView({dimension:d.kind===3?'cube':d.kind===2?'3d':'2d'});
        cached={texture,view};
        this.cache.set(key,cached);
      }
      if(d.version===undefined || cached.version!==d.version){
        if(!levels.length)throw new Error('Texture revision changed without upload data');
        ({texture,view}=cached);
        for(const level of levels){
          const compressed=d.format.startsWith('bc');const rows=compressed?Math.max(1,Math.ceil(level.height/4)):level.height;
          const alignedRow=Math.ceil(level.rowPitch/256)*256;
          const buffer=this.device.createBuffer({size:alignedRow*rows*level.depth,usage:GPUBufferUsage.COPY_SRC,mappedAtCreation:true});
          const mapped=new Uint8Array(buffer.getMappedRange());
          for(let z=0;z<level.depth;z++)for(let y=0;y<rows;y++)mapped.set(level.bytes.subarray((z*rows+y)*level.rowPitch,(z*rows+y+1)*level.rowPitch),(z*rows+y)*alignedRow);
          buffer.unmap();this.retired.push(buffer);
          encoder.copyBufferToTexture({buffer,bytesPerRow:alignedRow,rowsPerImage:rows},{texture,mipLevel:level.level,origin:[0,0,level.face]},[compressed?Math.ceil(level.width/4)*4:level.width,compressed?Math.ceil(level.height/4)*4:level.height,level.depth]);
        }
        cached.version=d.version;
      }
      ({texture,view}=cached);
    }
    const address=v=>{if(v===4)throw new Error('WebGPU: border addressing requires shader emulation');return v===2?'mirror-repeat':v===3||v===5?'clamp-to-edge':'repeat';};
    const lodBias = existing ? 0 : new Float32Array(Uint32Array.of(tss[6] || 0).buffer)[0];
    if(!Number.isFinite(lodBias) || lodBias < -16 || lodBias > 15.99)throw new Error(`WebGPU: sampler LOD bias outside supported range: ${lodBias}`);
    if(d.shadow)throw new Error('WebGPU: shadow border sampling requires shader translation');
    const filter=v=>v>=2?'linear':'nearest';
    const anisotropic=tss[3]===3||tss[4]===3;
    const desc={addressModeU:address(tss[0]),addressModeV:address(tss[1]),addressModeW:address(tss[2]),magFilter:filter(tss[3]),minFilter:filter(tss[4]),mipmapFilter:tss[5]===2?'linear':'nearest',lodMinClamp:tss[7]||0,lodMaxClamp:tss[5]?32:0,maxAnisotropy:anisotropic?Math.min(16,Math.max(1,tss[8])):1};
    const samplerKey=JSON.stringify(desc);let sampler=this.samplers.get(samplerKey);
    if(!sampler){sampler=this.device.createSampler(desc);this.samplers.set(samplerKey,sampler);}
    return {view,texture,sampler,kind:d.kind,shadow:d.shadow,lodBias};
  }
  submitted(){const retired=this.retired;this.retired=[];return this.device.queue.onSubmittedWorkDone().then(()=>retired.forEach(b=>b.destroy()));}
  destroy(){for(const {texture} of this.cache.values())texture.destroy();for(const b of this.retired)b.destroy();this.cache.clear();this.samplers.clear();this.retired=[];this.targetViews=new WeakMap();}
}
