import {createPacketTransport} from './network-transport.mjs';
import {authenticatedPacketTransport} from './auth-bridge.mjs';
import { requireMemory64 } from './features.mjs';
// The JS renderer (gpu-*.mjs) is only for ?backend=js: loaded on demand so the default
// native path does not fetch and parse it (noticeable on phones).

let runtime = null;
let blackGPU = null;
let active = false;
let isoProbe = null;
let lastInputMode=null;
let pendingDisplay=null,pendingQuality=null,audioWanted=false,audioAnnounced=false;
// The page may ask for audio before the runtime exists; answer once both are ready.
function announceAudio(){
  if(!audioWanted||audioAnnounced||!runtime?._black_get_audio_ring)return;
  audioAnnounced=true;
  self.postMessage({type:'audio-ready',buffer:runtime.HEAPU8.buffer,offset:Number(runtime._black_get_audio_ring())});
}
setInterval(()=>{
  if(!runtime?._black_web_input_mode)return;
  const mode=runtime._black_web_input_mode();  // 1 play, 2 in a level (a hint, an objective, the pause), 0 a menu
  if(mode!==lastInputMode){lastInputMode=mode;self.postMessage({type:'input-mode',play:mode===1,level:mode===2});}
},100);


self.addEventListener('error', event => {
  self.postMessage({type: 'error', message: String(event.error?.stack || event.message)});
});
self.addEventListener('unhandledrejection', event => {
  self.postMessage({type: 'error', message: String(event.reason?.stack || event.reason)});
});
self.onmessage = async (event) => {
  const data = event.data;
  if (!data) return;
  if(data.type==='identity-ticket-response')return;

  if(data.type==='interface-language'){runtime?._black_web_ui_language?.(data.language==='pt-BR'?1:0);return;}
  if(data.type==='music-options'){runtime?._black_web_music_options?.(data.enabled?1:0,Math.round(Math.max(0,Math.min(1,Number(data.volume??0.25)))*100),data.combatMusic===false?0:1,data.soundsEnabled===false?0:1);return;}
  if(data.type==='server-info'){if(runtime?._black_web_server_info)runtime.ccall('black_web_server_info',null,['number','string','string','number','number','number','number'],[data.online?1:0,data.name||'',data.map||'',data.players||0,data.maxPlayers||0,data.pingMs||0,data.flags||0]);return;}
  if(data.type==='native-ui-event'){runtime?._black_web_ui_event?.(data.kind,data.key||0,data.x||0,data.y||0);return;}
  if(data.type==='native-ui-text'){if(runtime?._black_web_ui_text)runtime.ccall('black_web_ui_text',null,['string'],[data.text]);return;}
  if(data.type?.startsWith('network-')){
    const leaveMultiplayer=()=>{
      runtime?._black_web_mp_leave?.();
      runtime?.blackPacketTransport?.close?.();
      if(runtime)runtime.blackPacketTransport=null;
      runtime?.blackCoopRelay?.close?.();
    };
    try {
      if(!runtime?._black_web_network_configure)throw new Error('Este runtime não inclui multiplayer.');
      if(data.type==='network-preferences'){
        const o=data.options||{};
        runtime._black_web_options(o.reloadBlur?1:0,o.sensitivity??1,o.invertMouse?1:0,o.holdAim===false?0:1,o.walkSpeed??50,o.fpsCap??0,o.vsync?1:0);
        for(const [id,keys]of Object.entries(data.bindings||{}))runtime.ccall('black_web_binding',null,['string','string'],[id,String(keys)]);
        runtime.ccall('black_web_mp_preferences',null,['string','string'],[data.address||'',data.name||'']);
      }
      else if(data.type==='network-join'){
        leaveMultiplayer();
        if(!runtime.blackOpenTransport){
          const makeTransport=runtime.blackRequireAuth?authenticatedPacketTransport:createPacketTransport;
          runtime.blackPacketTransport=makeTransport(runtime,data.address,info=>{self.postMessage({type:'network-transport',...info});if(info.state==='transport-closed')leaveMultiplayer();});
        }
        if(!runtime._black_web_network_configure())throw new Error('Não foi possível configurar o transporte.');
        if(!runtime.ccall('black_web_mp_join','number',['string','string','string'],[data.address,data.name,data.password]))throw new Error('O cliente nativo recusou a conexão.');
      }else if(data.type==='network-leave')leaveMultiplayer();
      else if(data.type==='network-panel')runtime._black_web_mp_panel(data.toggle?-1:data.open?1:0);
      else if(data.type==='network-chat-open')runtime._black_web_mp_chat_open(data.team?1:0);
      else if(data.type==='network-chat-close')runtime._black_web_mp_chat_close();
      else if(data.type==='network-loadout'){
        if(!runtime._black_web_mp_loadout(data.id))throw new Error('Seleção de arma indisponível neste momento.');
      }else if(data.type==='network-chat')runtime.ccall('black_web_mp_chat',null,['string','number'],[data.text,data.team?1:0]);
      else if(data.type==='network-armory')runtime._black_web_mp_armory();
      else if(data.type==='network-rematch')runtime._black_web_mp_rematch();
    }catch(error){
      if(data.type==='network-join')leaveMultiplayer();
      self.postMessage({type:'network-error',message:error.message});
    }
    return;
  }
  if(data.type==='saves-replace'){
    try{
      if(!runtime?.blackSaves)throw new Error('o jogo ainda não iniciou');
      await runtime.blackSaves.replace(data.files);self.postMessage({type:'saves-replaced'});
    }catch(error){self.postMessage({type:'saves-error',message:error.message});}
    return;
  }
  if(data.type==='render-quality'){
    pendingQuality={percent:data.percent,maxHeight:data.maxHeight};
    runtime?._black_web_render_quality?.(data.percent,data.maxHeight);
    return;
  }
  if(data.type==='display-resize'){
    pendingDisplay={width:data.width,height:data.height};
    runtime?._black_web_resize?.(data.width,data.height);
    return;
  }
  if (data.type === 'start') {
    if (active) return;
    active = true;
    const { file, canvas, xbeBytes } = data;

    try {
      if(data.backend !== 'js') {
        const {startNativeGame}=await import('./native-game-worker.mjs');
        runtime=await startNativeGame(data);
        const size=pendingDisplay||data.displaySize;
        if(size)runtime._black_web_resize(size.width,size.height);
        if(pendingQuality)runtime._black_web_render_quality?.(pendingQuality.percent,pendingQuality.maxHeight);
        announceAudio();
        return;
      }
      requireMemory64();

      self.postMessage({ type: 'status', message: 'Conectando ao WebGPU no worker...' });
      const adapter = await navigator.gpu?.requestAdapter();
      if (!adapter) throw new Error('Adaptador WebGPU não encontrado no worker.');

      const device = await adapter.requestDevice({
        requiredFeatures: ['texture-compression-bc'].filter(f => adapter.features.has(f)),
      });

      let gpuFailure = null;
      device.lost.then(info => {
        gpuFailure = new Error(`WebGPU device lost (${info.reason}): ${info.message}`);
        self.postMessage({type:'error',message:gpuFailure.message});
      });
      device.addEventListener('uncapturederror', (err) => {
        gpuFailure = err.error;
        console.error('WebGPU uncaptured error:', err.error.message);
        self.postMessage({ type: 'error', message: `WebGPU: ${err.error.message}` });
      });

      const context = canvas.getContext('webgpu');
      if (!context) throw new Error('Contexto WebGPU indisponível no OffscreenCanvas.');
      const format = navigator.gpu.getPreferredCanvasFormat();
      context.configure({ device, format, alphaMode: 'opaque' });

      self.postMessage({ type: 'status', message: 'Carregando compilador Slang (HLSL -> WGSL)...' });
      const [{ default: createSlang }, { createShaderCompiler }, { GuestRenderer }, { default: createRuntime }] = await Promise.all([
        import('./slang/slang-wasm.js'), import('./shader-compiler.mjs'), import('./gpu-renderer.mjs'), import('./black-boot-probe.mjs')]);
      const compiler = await createShaderCompiler(createSlang);
      const renderer = new GuestRenderer(device, compiler);

      let gpuDraws = 0, gpuPresents = 0;
      let lastReportTime = performance.now();
      let lastFpsPresents = 0;

      blackGPU = {
        resize(w, h) {
          canvas.width = w;
          canvas.height = h;
          return 1;
        },
        readbackBytes: (...args) => renderer.readbackBytes(...args),
        readback: (...args) => renderer.readback(...args),
        hasTarget: (...args) => renderer.hasTarget(...args),
        clearGuest: (...args) => renderer.clearGuest(...args),
        setGamma: (ramp) => renderer.setGamma(ramp),
        flush: () => { void renderer.flush(); },
        drawGuest(command) {
          try {
            if (gpuFailure) throw gpuFailure;
            renderer.drawGuest(command);
          }
          catch (error) {
            self.postMessage({type:'draw-error', message:String(error.stack || error),
              draw:{textures:command.textures.map(t=>({address:t.address,kind:t.kind,shadow:t.shadow,tss:Array.from(t.tss)})),
                rt:command.rt,zs:command.zs,viewport:command.viewport,rs:Array.from(command.rs)}});
            throw error;
          }
          gpuDraws++;
        },
        presentGuest(front) {
          void renderer.presentGuest(front, context.getCurrentTexture().createView(), format);
          gpuPresents++;
          const now = performance.now();
          isoProbe?.frame(now);
          if (now - lastReportTime >= 500) {
            const fps = Math.round((gpuPresents - lastFpsPresents) * 1000 / (now - lastReportTime));
            lastFpsPresents = gpuPresents;
            lastReportTime = now;
            self.postMessage({
              type: 'stats',
              draws: gpuDraws,
              presents: gpuPresents,
              fps,
            });
          }
        },
      };

      self.postMessage({ type: 'status', message: 'Carregando módulo Wasm64 do BLACK...' });
      runtime = await createRuntime({
        blackGPU,
        print: (text) => {
          console.log('[BLACK]', text);
          self.postMessage({ type: 'log', text });
        },
        onAbort: (reason) => self.postMessage({type: 'error', message: `Wasm abort: ${String(reason)}`}),
        printErr: (text) => {
          console.warn('[BLACK-ERR]', text);
          self.postMessage({ type: 'log-err', text });
        },
      });

      self.postMessage({ type: 'status', message: 'Montando ISO do Xbox via WORKERFS...' });
      runtime.FS.mkdir('/disc');
      runtime.FS.mkdir('/saves');
      runtime.FS.mount(runtime.WORKERFS, { blobs: [{ name: 'game.iso', data: file }] }, '/disc');
      if (data.isoProbe === 'direct' || data.isoProbe === 'cached') {
        const {installISOProbe} = await import('./iso-probe.mjs');
        let manifest;
        if (data.isoProbe === 'cached') {
          const response = await fetch('./iso-probe-manifest.json');
          if (!response.ok) throw new Error('Manifesto local do teste da ISO indisponível');
          manifest = await response.json();
        }
        isoProbe = await installISOProbe(runtime, file, data.isoProbe, manifest);
      }

      if (!runtime.ccall('black_disc_open', 'number', ['string'], ['/disc/game.iso'])) {
        throw new Error(runtime.UTF8ToString(runtime._black_disc_error()));
      }

      self.postMessage({ type: 'status', message: 'Iniciando kernel::Boot e threads do jogo...' });
      const pointer = runtime._malloc(xbeBytes.length);
      if (!pointer) throw new Error('Falha ao alocar memória para o XBE no heap do Wasm.');
      runtime.HEAPU8.set(xbeBytes, pointer);
      try {
        const ok = runtime._black_boot(pointer, xbeBytes.length);
        if (!ok) throw new Error('kernel::Boot retornou falha.');
      } finally {
        runtime._free(pointer);
      }

      self.postMessage({ type: 'status', message: 'BLACK em execução no navegador!' });

    } catch (err) {
      console.error(err);
      self.postMessage({ type: 'error', message: err.message || String(err) });
      active = false;
    }
  } else if (data.type === 'pad') {
    if (runtime) {
      runtime._black_web_host_actions?.(data.hostActions||0);
      runtime._black_web_keyboard_active?.(data.keyboardActive !== false ? 1 : 0);
      if (runtime._black_update_pad && data.analog) {
        runtime._black_update_pad(
          data.buttons || 0,
          data.analog[0] || 0, data.analog[1] || 0,
          data.analog[2] || 0, data.analog[3] || 0,
          data.analog[4] || 0, data.analog[5] || 0,
          data.analog[6] || 0, data.analog[7] || 0,
          data.lx || 0, data.ly || 0,
          data.rx || 0, data.ry || 0
        );
        if (data.dx || data.dy) runtime._black_web_mouse?.(data.dx || 0, data.dy || 0); // look deltas merged into the pad message
      } else if (runtime._black_set_pad) {
        runtime._black_set_pad(data.buttons || 0, data.analogA || 0);
      }
    }
  } else if (data.type === 'mouse') {
    runtime?._black_web_mouse?.(data.dx || 0,data.dy || 0);
  } else if (data.type === 'mouse-reset') {
    runtime?._black_web_reset_mouse?.();
  } else if (data.type === 'audio-init') {
    audioWanted=true;announceAudio();
  }
};
