import {attachLanguage} from './i18n.mjs';
attachLanguage();
import {attachMatchMusic} from './match-music.mjs';
import {attachMultiplayer} from './multiplayer.mjs';
import {loadRemoteDisc} from './remote-disc.mjs';
import {attachDisplay} from './display.mjs';
import {attachInput} from './input.mjs';
import { recordDiagnostic, logSession } from './telemetry.mjs';
import { requireMemory64, supportsMemory64 } from './features.mjs';
import { XboxDisc } from './disc.mjs';
import { normalizeXbe, sha1, EUROPE_SHA1 } from './xbe.mjs';
import { readStoredSaves, writeStoredSaves, zipFiles, unzipFiles } from './saves.mjs';
import {resolveSessionTicket} from './auth-bridge.mjs';
import {ensureAnonymousIdentity} from './identity.mjs';

const statusEl = document.querySelector('#status');
const runtimeStatusEl = document.querySelector('#runtime');
const filesListEl = document.querySelector('#files');
let canvas = document.querySelector('#screen');
const statsEl = document.querySelector('#stats');
const logEl = document.querySelector('#log-console');
const isoInput = document.querySelector('#iso');
const graphicsEl = document.querySelector('#graphics');

setInterval(() => {
  if (worker) recordDiagnostic('heartbeat', {runtime: runtimeStatusEl.textContent, stats: statsEl.textContent, visibility: document.visibilityState});
}, 2000);

let worker = null;
let controls=null;
let offscreenCanvas = null;
// Phones/tablets: a coarse primary pointer (or ?mobile=1/0 to force). Re-evaluated
// live, so a convertible or an emulated device switches policy without a reload.
const mobileParam=new URLSearchParams(location.search).get('mobile');
const coarsePointer=matchMedia('(pointer: coarse)');
const isMobile=()=>mobileParam==='1'||(mobileParam!=='0'&&coarsePointer.matches);
// Mobile GPUs are fill-rate bound: the backing store stops at 2 device pixels per
// CSS pixel (a 3x phone draws 56% fewer pixels) unless the player picks "native".
const MOBILE_MAX_DENSITY=2;
const renderDensity=()=>{const dpr=devicePixelRatio||1;return isMobile()&&qualityEl.value!=='native'?Math.min(dpr,MOBILE_MAX_DENSITY):dpr;};
const online=attachMultiplayer(message=>worker?.postMessage(message),{releasePointer:()=>controls?.releasePointer(),blockInput:value=>controls?.setBlocked(value),resumePointer:()=>controls?.capturePointer(),density:renderDensity});
let displaySize = null,rawDisplaySize=null;
// display.mjs measures in real device pixels; scale them to the chosen density.
function scaledDisplay(){
  if(!rawDisplaySize)return null;
  const k=renderDensity()/(devicePixelRatio||1);
  return k>=1?rawDisplaySize:{width:Math.max(1,Math.round(rawDisplaySize.width*k)),height:Math.max(1,Math.round(rawDisplaySize.height*k))};
}
function sendDisplay(force=false){
  const size=scaledDisplay();if(!size||!force&&size.width===displaySize?.width&&size.height===displaySize?.height)return;
  displaySize=size;worker?.postMessage({type:'display-resize',...size});
}
const display = attachDisplay(document.querySelector('#game-display'), size => {rawDisplaySize=size;sendDisplay(true);}, {onError:error=>appendLog(`Tela cheia: ${error.message}`,true)});
document.querySelector('#fullscreen').addEventListener('click',async event=>{
  event.currentTarget.blur();await display.fullscreen();
  // Phones: keep the game landscape while fullscreen (only allowed in fullscreen).
  if(document.fullscreenElement&&matchMedia('(pointer: coarse)').matches)screen.orientation?.lock?.('landscape').catch(()=>{});
});
document.querySelector('#online-menu').addEventListener('click',event=>event.currentTarget.blur());
const QUALITY={auto:{percent:100,maxHeight:1080},native:{percent:100,maxHeight:0},75:{percent:75,maxHeight:0},50:{percent:50,maxHeight:0}};
// "Auto" on a phone/tablet renders the 3D scene at up to 720 lines (the game's assets are 480p).
const MOBILE_AUTO={percent:100,maxHeight:720};
const qualityEl=document.querySelector('#render-quality');
const progressEl=document.querySelector('#disc-progress').parentElement;
let storedQuality=null;try{storedQuality=localStorage.getItem('black-quality');}catch{}
function registerQuality(percent){
  percent=Number(percent);if(!Number.isInteger(percent)||percent<25||percent>100||percent%5)return null;
  const key=String(percent);QUALITY[key]={percent,maxHeight:0};
  if(!qualityEl.querySelector(`option[value="${key}"]`))qualityEl.add(new Option(`${percent}%`,key));
  return key;
}
if(!QUALITY[storedQuality]&&storedQuality!==null)registerQuality(storedQuality);
qualityEl.value=QUALITY[storedQuality]?storedQuality:'auto';
const qualitySettings=()=>qualityEl.value==='auto'&&isMobile()?MOBILE_AUTO:QUALITY[qualityEl.value];
function sendQuality(){worker?.postMessage({type:'render-quality',...qualitySettings()});}
function applyRenderPolicy(){
  qualityEl.querySelector('option[value="auto"]').textContent=isMobile()?'Auto (até 720p)':'Auto (até 1080p)';
  sendQuality();sendDisplay();
}
qualityEl.addEventListener('change',()=>{try{localStorage.setItem('black-quality',qualityEl.value);}catch{}applyRenderPolicy();qualityEl.blur();});
coarsePointer.addEventListener('change',applyRenderPolicy);
applyRenderPolicy();
const music=attachMatchMusic({
  volumeInput:document.querySelector('#music-volume'),
  enabledInput:document.querySelector('#music-enabled'),
  combatInput:document.querySelector('#music-combat'),
  soundsInput:document.querySelector('#mp-sounds-enabled'),
  nextButton:document.querySelector('#music-next'),
  onChange:settings=>worker?.postMessage({type:'music-options',...settings}),
});
const audioDialog=document.querySelector('#audio-dialog');
document.querySelector('#audio-open').addEventListener('click',()=>{controls?.releasePointer();controls?.setBlocked(true);audioDialog.showModal();});
audioDialog.addEventListener('close',()=>controls?.setBlocked(document.querySelector('#online').dataset.uiBlocked==='true'));
const connectionEl=document.querySelector('#connection-status');
let lastFile=null,launchSequence=0,connectionError='';
function connectionStatus(text){if(connectionEl.textContent!==text)connectionEl.textContent=text;}
function stopRuntime(){
  for(const dialog of document.querySelectorAll('dialog[open]'))dialog.close();
  music.reset();online?.reset?.();controls?.dispose();controls=null;
  worker?.terminate();worker=null;audioWorkletNode?.port.postMessage({type:'reset'});
  document.body.classList.remove('game-running');canvas.hidden=true;
  connectionError='';connectionStatus('Desconectado');
}
function failLaunch(error){
  stopRuntime();progressEl.classList.remove('done');progressEl.classList.add('failed');
  statusEl.textContent='Não foi possível iniciar o jogo.';
  runtimeStatusEl.textContent=String(error.message||error);
  document.querySelector('#launch-error').hidden=false;
  document.querySelector('#launch-error-message').textContent=String(error.message||error);
  document.querySelector('#disc-controls').open=true;
  document.querySelector('#play-online').disabled=false;
  appendLog(String(error.message||error),true);
}
async function preflight(){
  requireMemory64();
  if(!window.isSecureContext)throw new Error('Abra o jogo pelo endereço HTTPS ou por localhost.');
  if(!window.crossOriginIsolated||typeof SharedArrayBuffer==='undefined')throw new Error('Abra o jogo diretamente no navegador, fora de aplicativos como Instagram ou WhatsApp. Se persistir, o servidor precisa habilitar o isolamento da página.');
  if(!navigator.gpu||!await navigator.gpu.requestAdapter())throw new Error('Não foi possível usar a placa de vídeo. Verifique a aceleração gráfica e abra em um navegador com WebGPU.');
}
let audioCtx = null;
let audioWorkletNode = null;

// Saves: kept in IndexedDB by the game worker; exported/imported here as a .zip.
const savesDialog=document.querySelector('#saves-dialog'),savesStatus=document.querySelector('#saves-status');
const describeSaves=files=>{const n=Object.keys(files).length,bytes=Object.values(files).reduce((t,d)=>t+d.length,0);return n?`${n} arquivo(s) de save guardados neste navegador (${(bytes/1024).toFixed(0)} KiB).`:'Nenhum save guardado neste navegador ainda.';};
async function refreshSaves(){try{savesStatus.textContent=describeSaves(await readStoredSaves());}catch(error){savesStatus.textContent=`Armazenamento indisponível: ${error.message}`;}}
document.querySelector('#saves-open').addEventListener('click',event=>{event.currentTarget.blur();controls?.releasePointer();refreshSaves();savesDialog.showModal();});
document.querySelector('#saves-export').addEventListener('click',async()=>{
  try{
    const files=await readStoredSaves();
    if(!Object.keys(files).length){savesStatus.textContent='Ainda não há saves para exportar. Jogue e salve no jogo primeiro.';return;}
    const url=URL.createObjectURL(zipFiles(files)),link=document.createElement('a');
    link.href=url;link.download=`black-saves-${new Date().toISOString().slice(0,10)}.zip`;document.body.append(link);link.click();link.remove();
    setTimeout(()=>URL.revokeObjectURL(url),10000);
    savesStatus.textContent=`Exportado: ${describeSaves(files)}`;
  }catch(error){savesStatus.textContent=`Falha ao exportar: ${error.message}`;}
});
document.querySelector('#saves-import').addEventListener('change',async event=>{
  const input=event.currentTarget,file=input.files[0];input.value='';
  if(!file)return;
  try{
    const files=await unzipFiles(await file.arrayBuffer());
    if(!confirm(`Substituir os saves deste navegador por ${Object.keys(files).length} arquivo(s) de "${file.name}"?`))return;
    if(worker){
      // The running game owns the copy in memory: it writes the files and stores them.
      await new Promise((resolve,reject)=>{
        const listen=({data})=>{if(data.type==='saves-replaced'||data.type==='saves-error'){worker.removeEventListener('message',listen);data.type==='saves-error'?reject(new Error(data.message)):resolve();}};
        worker.addEventListener('message',listen);worker.postMessage({type:'saves-replace',files});
      });
      savesStatus.textContent='Saves importados. Recarregue a página para o jogo carregá-los desde o início.';
    }else{await writeStoredSaves(files);savesStatus.textContent=`Saves importados: ${describeSaves(files)}`;}
  }catch(error){savesStatus.textContent=`Falha ao importar: ${error.message}`;}
});

// Engine lines arrive in bursts: keep the last 300 off-DOM and only build/scroll
// the console (one layout) per frame while the diagnostics drawer is open.
const LOG_LIMIT=300,pendingLog=[],diagnosticsEl=document.querySelector('#diagnostics');
let logFrame=0;
function flushLog(){
  logFrame=0;if(!logEl||!pendingLog.length||!diagnosticsEl?.open)return;
  const fragment=document.createDocumentFragment();
  for(const [text,isErr] of pendingLog.splice(0)){
    const line=document.createElement('div');line.className=isErr?'log-err':'log-info';line.textContent=text;fragment.append(line);
  }
  logEl.append(fragment);
  for(let extra=logEl.childElementCount-LOG_LIMIT;extra>0;--extra)logEl.firstChild.remove();
  logEl.scrollTop=logEl.scrollHeight;
}
diagnosticsEl?.addEventListener('toggle',()=>{if(diagnosticsEl.open&&!logFrame)logFrame=requestAnimationFrame(flushLog);});
function appendLog(text, isErr = false) {
  recordDiagnostic(isErr ? 'kernel-stderr' : 'kernel', String(text).slice(0, 16000));
  pendingLog.push([String(text),isErr]);
  if(pendingLog.length>LOG_LIMIT)pendingLog.splice(0,pendingLog.length-LOG_LIMIT);
  if(!logFrame&&diagnosticsEl?.open)logFrame=requestAnimationFrame(flushLog);
}

async function inspectEnv() {
  const m64 = supportsMemory64();
  recordDiagnostic('capabilities', {memory64: m64, gpuAPI: !!navigator.gpu});
  let gpuOk = false;
  let adapterName = 'indisponível';
  try {
    const adapter = await navigator.gpu?.requestAdapter();
    if (adapter) {
      gpuOk = true;
      adapterName = adapter.info?.name || adapter.info?.description || 'disponível';
    }
  } catch {}
  graphicsEl.textContent = gpuOk && m64 ? 'Recursos gráficos disponíveis neste navegador.' : 'Este navegador não oferece todos os recursos necessários para jogar.';
  recordDiagnostic('graphics-adapter',adapterName);
  if (!gpuOk) {
    statusEl.textContent = 'Atenção: Adaptador WebGPU não encontrado. Verifique se o navegador suporta WebGPU e se a aceleração de hardware está ativada.';
  }
}
inspectEnv();

async function initWebAudio(targetWorker) {
  try {
    if (audioCtx) {
      if (audioCtx.state === 'suspended') await audioCtx.resume();
      targetWorker.postMessage({type:'audio-init'});
      return;
    }
    audioCtx = new (window.AudioContext || window.webkitAudioContext)({
      sampleRate: 48000,
      latencyHint: 'interactive'
    });
    await audioCtx.audioWorklet.addModule('./black-audio-processor.mjs');
    audioWorkletNode = new AudioWorkletNode(audioCtx, 'black-audio-processor', { outputChannelCount: [2] });
    audioWorkletNode.connect(audioCtx.destination);
    music.context(audioCtx);
    if(targetWorker!==worker)return;
    targetWorker.postMessage({ type: 'audio-init' });
  } catch (err) {
    audioWorkletNode?.disconnect();audioWorkletNode=null;
    audioCtx?.close().catch(()=>{});audioCtx=null;
    console.warn('Web Audio opcional não inicializado:', err.message);
  }
}

async function loadGameFile(file) {
  if (!file) return;
  const sequence=++launchSequence;lastFile=file;stopRuntime();
  progressEl.classList.remove('failed','done');document.querySelector('#launch-error').hidden=true;
  document.querySelector('#play-online').disabled=true;

  statusEl.textContent = `Lendo ISO (${(file.size / 1024 ** 3).toFixed(2)} GiB)...`;
  runtimeStatusEl.textContent = 'Analisando estrutura do disco de Xbox...';
  filesListEl.replaceChildren();

  try {
    await preflight();
    if(sequence!==launchSequence)return;
    const disc = await new XboxDisc(file).open();
    const { xbe } = await disc.inspectBlack();

    for (const entry of disc.root) {
      const item = document.createElement('li');
      item.textContent = `${entry.directory ? 'Pasta' : 'Arquivo'} · ${entry.name} · ${entry.size.toLocaleString('pt-BR')} bytes`;
      filesListEl.append(item);
    }

    runtimeStatusEl.textContent = 'Lendo e verificando o default.xbe...';
    const original = await disc.read(xbe.offset, xbe.size);

    let patch = null;
    if (await sha1(original) === EUROPE_SHA1) {
      runtimeStatusEl.textContent = 'ISO Europeia detectada. Baixando patch de compatibilidade...';
      const res = await fetch('./europe.patch');
      if (!res.ok) throw new Error('europe.patch não encontrado.');
      patch = new Uint8Array(await res.arrayBuffer());
    }

    const { bytes: xbeBytes, release } = await normalizeXbe(original, patch);
    if(sequence!==launchSequence)return;
    statusEl.textContent = `Disco BLACK (${release}) validado!`;
    runtimeStatusEl.textContent = 'Iniciando worker do jogo e WebGPU com renderizador otimizado...';

    canvas.hidden = false;
    canvas.setAttribute('data-input-mode', 'menu');

    // A canvas can hand its control to a worker only once: every start gets a fresh element.
    if (offscreenCanvas) {
      const fresh = canvas.cloneNode(false);
      canvas.replaceWith(fresh);
      canvas = fresh;
    }
    offscreenCanvas = canvas.transferControlToOffscreen();

    controls?.dispose();
    if (worker) {
      worker.terminate();
    }
    worker = new Worker(new URL('./game-worker.mjs', import.meta.url), { type: 'module' });

    const currentWorker=worker;
    worker.onmessage = ({ data }) => {
      if(worker!==currentWorker)return;
      if(data.type==='identity-ticket-request'){
        let nickname='Operator';try{nickname=JSON.parse(localStorage.getItem('black-online')||'{}').name||nickname;}catch{}
        resolveSessionTicket({...data,nickname}).then(ticket=>{
          if(worker===currentWorker)currentWorker.postMessage({type:'identity-ticket-response',id:data.id,ticket});
        }).catch(error=>{
          if(worker===currentWorker)currentWorker.postMessage({type:'identity-ticket-response',id:data.id,error:error.message});
        });
      }
      else if(data.type==='network-ready'){
        online.ready();worker?.postMessage({type:'music-options',...music.getSettings()});
        let nickname='Operator';try{nickname=JSON.parse(localStorage.getItem('black-online')||'{}').name||nickname;}catch{}
        ensureAnonymousIdentity({nickname}).catch(()=>{});
      }
      else if(data.type==='network-status'||data.type==='network-transport'){
        online.update(data);recordDiagnostic(data.type,data);
        if(data.type==='network-status'){
          music.update(data);if(data.connected)connectionError='';
          connectionStatus(data.connected?(data.canPlay?'Em partida':data.matchPhase===3?'Resultado da partida':data.matchPhase===1?'Preparando a partida':'Aguardando jogadores'):(connectionError||'Desconectado'));
        }else if(data.state==='transport-open'){connectionError='';connectionStatus('Conectando ao servidor…');}
        else if(data.state==='transport-error'||data.state==='transport-closed'){music.reset();connectionError='Conexão perdida · F10 para reconectar';connectionStatus(connectionError);}
      }
      else if(data.type==='network-error'){online.error(data.message);music.reset();connectionError=`${data.message} · F10 para reconectar`;connectionStatus(connectionError);recordDiagnostic('network-error',data.message);}
      else if(data.type==='release-pointer'){controls?.releasePointer();}
      else if(data.type==='saves-ready'){appendLog(data.restored?`Saves restaurados deste navegador: ${data.restored} arquivo(s).`:'Nenhum save anterior neste navegador.');}
      else if(data.type==='saves-stored'){recordDiagnostic('saves-stored',data);}

      else if(data.type==='native-render-quality'){
        const key=registerQuality(data.percent);if(key){qualityEl.value=key;try{localStorage.setItem('black-quality',key);}catch{}}
      }
      else if(data.type==='native-binding'){online.binding(data);}
      else if(data.type==='native-options'){online.options(data);}
      else if(data.type==='native-music-options'){music.applySettings(data);}
      else if(data.type==='native-music-next'){music.nextTrack();}
      else if(data.type==='native-preferences'){online.preferences(data);}
      else if(data.type==='native-probe-server'){online.probe(data.address||'');}
      else if(data.type==='native-ui-state'){online.state(data);}
      // the game's "copy" (a room code): the worker has no clipboard, the page writes it
      else if(data.type==='native-clipboard'){navigator.clipboard?.writeText(String(data.text||'').slice(0,4096)).catch(()=>{});}
      else if(data.type==='text-entry'){online.textEntry(data.enabled,data.team);}
      else if(data.type==='disc-stream'){recordDiagnostic('disc-stream',data);statusEl.textContent=`ISO sob demanda · ${(data.downloaded/1024**2).toFixed(1)} MiB recebidos · ${data.cacheHits} blocos reutilizados`;}
      else if (data.type === 'input-mode') {
        controls?.setPlay(data.play,data.level);
        canvas.setAttribute('data-input-mode', data.play ? 'play' : 'menu');
      } else if(data.type==='render-size'){
        document.querySelector('#render-size').textContent=`Renderização interna: ${data.width} × ${data.height}`;
        recordDiagnostic('render-size',data);
      } else if (data.type === 'display-size') {
        online.resize(data);
        document.querySelector('#display-size').textContent = `Saída: ${data.width} × ${data.height} · proporção adaptativa`;
      } else if (data.type === 'status') {
        if(data.message.startsWith('BLACK em execução')){progressEl.classList.add('done');document.body.classList.add('game-running');document.querySelector('#disc-controls').open=false;display.refresh();canvas.focus({preventScroll:true});}
        recordDiagnostic('status', data.message);
        runtimeStatusEl.textContent = data.message;
      } else if (data.type === 'draw-error') {
        recordDiagnostic('draw-error', data);
        appendLog(data.message, true);
      } else if (data.type === 'stats') {
        recordDiagnostic('stats', data);
        // Only touch the DOM when the text changes (and never while the page is hidden).
        if(!document.hidden){const text=`${data.fps} FPS`;if(statsEl.textContent!==text){statsEl.textContent=text;statsEl.title=`Draws WebGPU: ${data.draws} · Quadros: ${data.presents}`;}}
      } else if (data.type === 'log') {
        appendLog(data.text);
      } else if (data.type === 'log-err') {
        appendLog(data.text, true);
      } else if (data.type === 'audio-ready') {
        if (audioWorkletNode) {
          audioWorkletNode.port.postMessage({
            type: 'init',
            buffer: data.buffer,
            offset: data.offset
          });
        }
      } else if (data.type === 'error') {
        failLaunch(new Error(data.message));
      }
    };

    worker.onerror = (err) => {
      if(worker!==currentWorker)return;
      recordDiagnostic('worker-error', {message: err.message, filename: err.filename, line: err.lineno});
      failLaunch(new Error(err.message||'O jogo parou. Tente iniciar novamente.'));
    };

    worker.postMessage({
      type: 'start',
      authRequired: document.querySelector('meta[name="black-f4-auth"]')?.content === '1',
      file:file.remote?{remote:true,url:file.url,size:file.size,tag:file.tag,name:file.name}:file,
      canvas: offscreenCanvas,
      xbeBytes,
      displaySize,
      // Mirroring every engine line to the console costs phones; dev hosts and ?log=1 keep it.
      consoleLogs:['localhost','127.0.0.1','[::1]'].includes(location.hostname)||new URLSearchParams(location.search).has('log'),
      isoProbe: new URLSearchParams(location.search).get('isoProbe'),
      backend: new URLSearchParams(location.search).get('backend') || 'wasm',
    }, [offscreenCanvas]);

    sendQuality();
    appendLog(`Captura local de logs: ${logSession}`);
    display.refresh();
    controls=attachInput(worker,canvas);
    initWebAudio(worker);

  } catch (err) {
    if(sequence===launchSequence)failLaunch(err);
  } finally {
    if(file.remote)file.close?.();
  }
}
let remoteDownload=null;
isoInput.addEventListener('change',()=>{remoteDownload?.abort();loadGameFile(isoInput.files[0]);isoInput.value='';});
const remoteDisc=new URLSearchParams(location.search).get('disc')||document.querySelector('meta[name="black-disc"]')?.content;
async function startOnline(){
  remoteDownload?.abort();const controller=new AbortController();remoteDownload=controller;
  ++launchSequence;stopRuntime();lastFile=null;
  document.querySelector('#launch-error').hidden=true;progressEl.classList.remove('failed','done');
  document.querySelector('#play-online').disabled=true;statusEl.textContent='Verificando o navegador…';
  try{
    await preflight();if(controller.signal.aborted)return;
    if(!remoteDisc)throw new Error('Selecione sua ISO local para jogar.');
    statusEl.textContent='Conectando ao disco…';
    const file=await loadRemoteDisc(remoteDisc,{signal:controller.signal,onProgress:({downloaded,cacheHits})=>{
      if(controller.signal.aborted)return;
      statusEl.textContent=`Lendo disco · ${(downloaded/1024**2).toFixed(1)} MiB recebidos · ${cacheHits} blocos reutilizados`;
    }});
    if(controller.signal.aborted){file.close?.();return;}
    await loadGameFile(file);
  }catch(error){
    if(controller.signal.aborted||error.name==='AbortError')return;
    if(error.status===401||error.status===403)error=new Error('O disco online não está disponível para seu acesso. Selecione sua ISO local; ela não será enviada ao servidor.');
    else if(error.status===404)error=new Error('O disco online não foi encontrado. Tente novamente ou selecione sua ISO local.');
    failLaunch(error);
  }
}
document.querySelector('#play-online').addEventListener('click',startOnline);
document.querySelector('#retry-launch').addEventListener('click',()=>lastFile&&!lastFile.remote?loadGameFile(lastFile):startOnline());
if(new URLSearchParams(location.search).get('autostart')==='1')startOnline();
else{statusEl.textContent='Pronto para jogar.';runtimeStatusEl.textContent='Clique em Jogar online ou selecione sua ISO local.';}
document.addEventListener('visibilitychange',()=>{if(document.hidden)music.stop();else music.resume();});

// Desbloqueia áudio no primeiro clique ou tecla
// Browsers start audio suspended until a user gesture; resume on any later gesture.
for (const type of ['pointerdown', 'keydown']) window.addEventListener(type, () => { if (audioCtx?.state === 'suspended') audioCtx.resume().then(() => music.resume()).catch(() => {}); }, true);
