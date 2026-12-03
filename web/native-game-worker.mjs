import {loadNativeUiAssets} from './native-ui-assets.mjs';
import {createPacketTransport} from './network-transport.mjs';
import {createCoopRelay} from './coop-relay.mjs';
import {authenticatedPacketTransport,authenticatedCoopRelay} from './auth-bridge.mjs';
import {mountMultiplayerAssets} from './multiplayer-assets.mjs';
import {mountPvpAudio} from './pvp-audio.mjs';
import {loadRemoteDisc,mountRemoteDisc} from './remote-disc.mjs';
import {attachSaves} from './saves.mjs';
// Browser integration for the dedicated Wasm64/C++ WebGPU target.
// GPU resources, pipelines, draws and frame submission belong to the Wasm backend.
import createRuntime from './black-boot-probe.mjs';
import {requireMemory64} from './features.mjs';
import {createShaderCompiler} from './shader-compiler.mjs';
export async function startNativeGame({file,canvas,xbeBytes,displaySize,consoleLogs=true,authRequired=true}) {
  let remoteReader=null;
  let runtime=null,fatal=null,disposed=false;
  const intervals=[];
  const dispose=()=>{
    if(disposed)return;
    disposed=true;
    while(intervals.length)clearInterval(intervals.pop());
    try{remoteReader?.close?.();}catch{}
    remoteReader=null;
    try{runtime?.blackSaves?.stop?.();}catch{}
    try{runtime?.blackDiscIO?.terminate?.();}catch{}
    if(runtime)runtime.blackDiscIO=null;
    try{runtime?.blackPacketTransport?.close?.();}catch{}
    try{runtime?.blackCoopRelay?.close?.();}catch{}
  };
  try{
    if(file.remote){
      const expected=file.tag;
      file=await loadRemoteDisc(file.url);
      remoteReader=file;
      if(file.tag!==expected)throw new Error('A versão da ISO mudou durante a inicialização. Recarregue a página.');
    }
    requireMemory64();
    const status=message=>self.postMessage({type:'status',message});
    status('Inicializando alvo Wasm64 com backend WebGPU C++...');
    const adapter=await navigator.gpu?.requestAdapter({powerPreference:'high-performance'});
    if(!adapter)throw new Error('Adaptador WebGPU indisponível');
    const device=await adapter.requestDevice({requiredLimits:Object.fromEntries(['maxVertexBuffers','maxVertexAttributes','maxVertexBufferArrayStride'].map(name=>[name,adapter.limits[name]])),requiredFeatures:['texture-compression-bc'].filter(f=>adapter.features.has(f))});
    const {default:createSlang}=await import('./slang/slang-wasm.js');
    const compiler=await createShaderCompiler(createSlang);
    const failure=message=>{
      fatal=message;console.error(message);
      dispose();
      if(runtime){runtime.blackGPUError=message;runtime._black_native_gpu_fail?.();}
      self.postMessage({type:'error',message});
    };
    device.lost.then(info=>failure(`WebGPU device lost (${info.reason}): ${info.message}`));
    device.addEventListener('uncapturederror',event=>failure(`WebGPU: ${event.error.message}`));
    runtime=await createRuntime({canvas,preinitializedWebGPUDevice:device,
      blackCompileShader:(source,fragment)=>compiler.compile(source,fragment?'fragment':'vertex',fragment?{samplerBias:true}:{}).code,
      // Every engine line already reaches the page; the console copy is for dev hosts / ?log=1.
      print:text=>{if(consoleLogs)console.log('[BLACK]',text);self.postMessage({type:'log',text});},
      printErr:text=>{if(consoleLogs)console.warn('[BLACK-ERR]',text);self.postMessage({type:'log-err',text});},
      onAbort:reason=>failure(`Wasm abort: ${reason}`),
    });
    runtime.blackDispose=dispose;
    runtime.blackRequireAuth=authRequired;
    if(fatal)throw new Error(fatal);
    if(!runtime._black_native_gpu_init)throw new Error('O módulo carregado não é o alvo WebGPU C++');
    if(!runtime._black_native_gpu_init())throw new Error('Falha ao inicializar o backend WebGPU C++');
    if(!runtime._black_web_resize)throw new Error('Runtime sem suporte a redimensionamento; atualize os artefatos Wasm.');
    if(displaySize)runtime._black_web_resize(displaySize.width,displaySize.height);
    runtime.FS.mkdir('/disc');runtime.FS.mkdir('/saves');
    runtime.blackSaves=await attachSaves(runtime.FS,(text,error)=>self.postMessage({type:error?'log-err':'log',text}));
    self.postMessage({type:'saves-ready',restored:runtime.blackSaves.restored});
    if(file.remote)await mountRemoteDisc(runtime,file);
    else runtime.FS.mount(runtime.WORKERFS,{blobs:[{name:'game.iso',data:file}]},'/disc');
    if(!runtime.ccall('black_disc_open','number',['string'],['/disc/game.iso']))throw new Error(runtime.UTF8ToString(runtime._black_disc_error()));
    if(runtime._black_web_network_configure){
      try{
        status('Preparando arsenal multiplayer a partir da sua ISO...');
        const assets=await mountMultiplayerAssets(runtime,file);
        if(runtime._black_web_ui_image)self.postMessage({type:"native-ui-assets",loaded:await loadNativeUiAssets(runtime)});
        self.postMessage({type:'multiplayer-assets',assets});
        // Remote players' gunshots: same bank tools/prepare_pvp_weapons.py builds on desktop.
        status('Preparando sons das armas a partir da sua ISO...');
        try{const bank=await mountPvpAudio(runtime,file);self.postMessage({type:'log',text:`Áudio PvP pronto (${bank.awd} bytes).`});}
        catch(error){self.postMessage({type:'log-err',text:`Áudio PvP indisponível: ${error.message}`});}
      }finally{
        remoteReader?.close?.();
        remoteReader=null;
      }
    }else{
      remoteReader?.close?.();
      remoteReader=null;
    }
    const ptr=runtime._malloc(xbeBytes.length);if(!ptr)throw new Error('Falha ao alocar XBE local');
    runtime.HEAPU8.set(xbeBytes,ptr);
    try {if(!runtime._black_boot(ptr,xbeBytes.length))throw new Error('kernel::Boot retornou falha');}
    finally {runtime._free(ptr);}
    let time=performance.now(),presents=0,blanks=runtime._black_web_vblank_count?.() ?? 0;
    intervals.push(setInterval(()=>{
      if(disposed)return;
      const now=performance.now(),frames=runtime._black_native_gpu_presents();
      const blankCount=runtime._black_web_vblank_count?.() ?? 0;
      const vblankHz=((blankCount-blanks)>>>0)*1000/(now-time);
      self.postMessage({type:'stats',heapBytes:runtime.HEAPU8.byteLength,vblankHz,vblankCount:blankCount,fps:Math.round(((frames-presents)>>>0)*1000/(now-time)),draws:runtime._black_native_gpu_draws(),presents:frames});
      time=now;presents=frames;blanks=blankCount;
    },500));
    if(runtime._black_web_network_configure){
      runtime.blackOpenTransport=address=>{
        runtime.blackPacketTransport?.close();
        const makeTransport=authRequired?authenticatedPacketTransport:createPacketTransport;
        runtime.blackPacketTransport=makeTransport(runtime,address,info=>{
          self.postMessage({type:'network-transport',...info});
          if(info.state==='transport-closed')runtime._black_web_mp_leave();
        });
        return runtime.blackPacketTransport.open();
      };
      runtime._black_web_network_configure();
      // the campaign co-op's rooms by code (src/game/seamless/coop_relay.cpp)
      if(runtime._black_web_coop_receive)runtime.blackCoopRelay=(authRequired?authenticatedCoopRelay:createCoopRelay)(runtime,info=>self.postMessage({type:'network-transport',...info}));
      intervals.push(setInterval(()=>{if(!disposed)runtime._black_web_mp_tick();},16));
      // The status JSON (players, chat, timers) is rebuilt every 250 ms; parse and post it only
      // when it changed, and at most once a second unless a field the page reacts to changed.
      let lastStatus='',lastKey='',lastPost=0;
      intervals.push(setInterval(()=>{
        if(disposed)return;
        const text=runtime.UTF8ToString(runtime._black_web_mp_status());if(text===lastStatus)return;
        const status=JSON.parse(text),now=performance.now();
        const key=`${status.connected}|${status.canPlay}|${status.generation}|${status.matchPhase}|${status.arsenal}|${status.loadoutStage}|${status.phase}|${status.matchId}|${status.epoch}|${status.speechActive}|${status.airborne}`;
        if(key===lastKey&&now-lastPost<1000)return; // a newer timer/score change goes out within 1 s
        lastStatus=text;lastKey=key;lastPost=now;self.postMessage({type:'network-status',...status});
      },250));
      self.postMessage({type:'network-ready'});
    }
    status('BLACK em execução: alvo Wasm64 / WebGPU C++');
    return runtime;
  }catch(error){
    dispose();
    throw error;
  }
}
