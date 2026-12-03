// Bounded Node probe of the actual stock entry point. Never reports a menu or
// gameplay success merely because the Boot call returned.
import { readFile, writeFile } from 'node:fs/promises';
import { resolve, dirname, basename } from 'node:path';
import { pathToFileURL } from 'node:url';
const modulePath=resolve(process.env.BLACK_WEB_BOOT_MODULE || 'out/web64-boot/black-boot-probe.mjs');
const probeDirectory=dirname(modulePath);
const { default: createRuntime } = await import(pathToFileURL(modulePath));
if (!process.argv[2]) throw new Error('Usage: node web/run-boot-probe.mjs /path/Black.iso');
const iso = resolve(process.argv[2]);
let blackGPU;
let gpuDraws=0,gpuPresents=0;
let uploadBytes=0,textureBindings=0,payloadFreeBindings=0,textureUpdates=0;
const textureVersions=new Map();
if(process.env.BLACK_WEBGPU_MODULE){
  const {create,globals}=await import(process.env.BLACK_WEBGPU_MODULE);Object.assign(globalThis,globals);
  const gpu=create(['backend=vulkan']);const adapter=await gpu.requestAdapter();if(!adapter)throw new Error('No WebGPU Vulkan adapter');
  console.log('Probe GPU adapter:',JSON.stringify({vendor:adapter.info?.vendor,architecture:adapter.info?.architecture,device:adapter.info?.device,description:adapter.info?.description}));
  const device=await adapter.requestDevice({requiredFeatures:['texture-compression-bc'].filter(f=>adapter.features.has(f))});
  device.addEventListener('uncapturederror',event=>{console.error('Actual WebGPU validation error:',event.error.message);process.exitCode=2;});
  const {default:createSlang}=await import(pathToFileURL(resolve('out/web-tools/slang-2026.21/slang-wasm.js')));
  const {createShaderCompiler}=await import('./shader-compiler.mjs');const compiler=await createShaderCompiler(createSlang,{wasmBinary:await readFile('out/web-tools/slang-2026.21/slang-wasm.wasm')});
  const {GuestRenderer}=await import('./gpu-renderer.mjs');const renderer=new GuestRenderer(device,compiler);
  let output;
  let totalDrawMs = 0, totalPresentMs = 0;
  let lastPresentTime = performance.now();
  blackGPU={
    gpu, // Dawn requires its create() owner to remain reachable while devices are used.
    async capture(){
      const width=output.width,height=output.height,pitch=Math.ceil(width*4/256)*256;
      const buffer=device.createBuffer({size:pitch*height,usage:GPUBufferUsage.COPY_DST|GPUBufferUsage.MAP_READ});
      const encoder=device.createCommandEncoder();encoder.copyTextureToBuffer({texture:output},{buffer,bytesPerRow:pitch},[width,height]);device.queue.submit([encoder.finish()]);await buffer.mapAsync(GPUMapMode.READ);
      const mapped=new Uint8Array(buffer.getMappedRange()),pixels=new Uint8Array(width*height*4);
      for(let y=0;y<height;y++)pixels.set(mapped.subarray(y*pitch,y*pitch+width*4),y*width*4);
      await writeFile(resolve(probeDirectory,'last-frame.rgba'),pixels);await writeFile(resolve(probeDirectory,'last-frame.json'),JSON.stringify({width,height,draws:gpuDraws,presents:gpuPresents}));buffer.unmap();buffer.destroy();
      const colors=new Set();for(let i=0;i<pixels.length;i+=4)colors.add(`${pixels[i]},${pixels[i+1]},${pixels[i+2]}`);
      console.log('Actual presented frame readback:',width,height,'distinct RGB values:',colors.size);
    },
    resize(w,h){output?.destroy();output=device.createTexture({size:[w,h],format:'rgba8unorm',usage:GPUTextureUsage.RENDER_ATTACHMENT|GPUTextureUsage.COPY_SRC});return 1;},
    readbackBytes:(...args)=>renderer.readbackBytes(...args),readback:(...args)=>renderer.readback(...args),
    hasTarget:(...args)=>renderer.hasTarget(...args),
    clearGuest:(...args)=>renderer.clearGuest(...args),setGamma:ramp=>renderer.setGamma(ramp),flush:()=>{void renderer.flush();},
    drawGuest(command){
      for(const t of command.textures){
        if(!t.address)continue;
        textureBindings++;
        if(!t.uploads.length)payloadFreeBindings++;
        for(const level of t.uploads)uploadBytes+=level.bytes.byteLength;
        if(t.version!==undefined){const previous=textureVersions.get(t.address);if(previous!==undefined&&previous!==t.version)textureUpdates++;textureVersions.set(t.address,t.version);}
      }
      const t0 = performance.now();
      try { renderer.drawGuest(command); }
      catch(error) {
        console.error('Failed real guest draw:',JSON.stringify({textures:command.textures.map(t=>({address:t.address,kind:t.kind,shadow:t.shadow,tss:t.tss})),rt:command.rt,zs:command.zs,rs:command.rs}));
        throw error;
      }
      totalDrawMs += (performance.now() - t0);
      gpuDraws++;
      if(gpuDraws<=3)console.log('Actual BLACK WebGPU draw submitted to encoder:',gpuDraws,command.vertexCount,command.indices.length);
    },
    presentGuest(front){
      const t0 = performance.now();
      const frameDelta = t0 - lastPresentTime;
      lastPresentTime = t0;
      void renderer.presentGuest(front,output.createView(),'rgba8unorm');
      totalPresentMs += (performance.now() - t0);
      gpuPresents++;
      if (gpuPresents % 10 === 0) {
        console.log(`[GPU PROFILE] Frame ${gpuPresents}: frameDelta=${frameDelta.toFixed(1)}ms (${(1000/frameDelta).toFixed(1)} FPS) | totalDrawMs=${totalDrawMs.toFixed(1)}ms | totalPresentMs=${totalPresentMs.toFixed(1)}ms`);
      }
    },
  };
}
const runtime = await createRuntime({blackGPU});
runtime.FS.mkdir('/disc'); runtime.FS.mkdir('/saves');
runtime.FS.mount(runtime.NODEFS, { root: dirname(iso) }, '/disc');
if (!runtime.ccall('black_disc_open', 'number', ['string'], ['/disc/' + basename(iso)]))
  throw new Error(runtime.UTF8ToString(runtime._black_disc_error()));
const bytes = await readFile(new URL('../out/web-private/default.xbe', import.meta.url));
const pointer = runtime._malloc(bytes.length);
runtime.HEAPU8.set(bytes, pointer);
try { console.log('kernel::Boot returned:', runtime._black_boot(pointer, bytes.length)); }
finally { runtime._free(pointer); }
// Explicit diagnostic input only; normal browser/boot never skips on its own.
if (process.env.BLACK_WEB_PROBE_INPUT === '1') {
  if (!runtime._black_update_pad) throw new Error('Complete controller export missing.');
  let pulses = 0;
  setInterval(() => {
    const confirm = process.env.BLACK_WEB_PROBE_CONFIRM === '1' && ++pulses > 3;
    const exercise=process.env.BLACK_WEB_PROBE_WALK==='1'&&pulses>25;
    const forward=exercise&&pulses%10>=2&&pulses%10<5?16384:0;
    const turn=exercise&&pulses%10===5?8192:0;
    runtime._black_update_pad(confirm ? 0 : 0x10, confirm ? 255 : 0, 0, 0, 0, 0, 0, 0, 0, 0, forward, turn, 0);
    console.log('Diagnostic controller:', confirm ? 'A pressed' : 'Start pressed');
    setTimeout(() => {
      runtime._black_update_pad(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
      console.log('Diagnostic Start: released');
    }, Number(process.env.BLACK_WEB_PROBE_PRESS_MS || 50));
  }, 2000);
}
setTimeout(async () => { if(blackGPU)await blackGPU.capture(); console.log('Texture payload profile:',JSON.stringify({uploadBytes,textureBindings,payloadFreeBindings,textureUpdates})); console.log('Probe time budget ended; actual draw commands:',gpuDraws,'present commands:',gpuPresents,'; rendering/gameplay acceptance remains pending.'); process.exit(process.exitCode || 0); }, Number(process.env.BLACK_WEB_PROBE_MS || 20000));
