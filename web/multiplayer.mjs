import {getInterfaceLanguage} from './i18n.mjs';
import {HOST_BINDINGS} from './input-bindings.mjs';
import {applyBinding,applyInputOptions} from './web-bindings.mjs';
import {probeServer} from './server-probe.mjs';
import {fetchPublicServersStatus} from './identity.mjs';
// Browser platform input only. Menus, arsenal, chat and HUD are the desktop ImGui code.
// density(): device pixels per CSS pixel of the backing store (the page may cap it below devicePixelRatio on phones).
export function attachMultiplayer(send,{releasePointer=()=>{},blockInput=()=>{},density:backingDensity=()=>devicePixelRatio||1}={}) {
  const screen=()=>document.querySelector('#screen'),display=document.querySelector('#game-display'),root=document.querySelector('#online');
  const onCanvas=e=>e.target===screen();
  const ime=document.querySelector('#native-text-input');
  let blocked=false,text=false,capturing=false,output=null,languageReady=false,connected=false;
  let serverAddress='',probeInFlight=false,probeTimer=0;
  const isF4AuthEnabled=()=>document.querySelector('meta[name="black-f4-auth"]')?.content==='1'||globalThis.BLACK_WEB_F4_AUTH===true;
  async function runProbe(overrideAddress=''){
    const target=(overrideAddress||serverAddress||'').trim();
    if(!target||probeInFlight||!languageReady)return;
    probeInFlight=true;
    try{
      const info=isF4AuthEnabled()?await fetchPublicServersStatus():await probeServer(target);
      if(languageReady)send({type:'server-info',online:!!info.online,name:info.name||'',map:info.map||'',players:info.players||0,maxPlayers:info.maxPlayers||0,pingMs:info.pingMs||0,flags:info.flags||0});
    }finally{probeInFlight=false;}
  }
  function updateProbePolling(){
    if(blocked&&!connected&&languageReady&&serverAddress){
      if(!probeTimer)probeTimer=setInterval(()=>{if(blocked&&!connected)runProbe();},8000);
    }else if(probeTimer){clearInterval(probeTimer);probeTimer=0;}
  }
  const sendLanguage=()=>send({type:'interface-language',language:getInterfaceLanguage()});
  window.addEventListener('black-interface-language',()=>{if(languageReady)sendLanguage();});
  const event=(kind,key=0,x=0,y=0)=>send({type:'native-ui-event',kind,key,x,y});
  function ratio(){event(5,0,backingDensity());}
  window.addEventListener('resize',ratio);
  function position(e){const rect=screen().getBoundingClientRect(),density=backingDensity();event(0,0,(e.clientX-rect.left)*(output?output.width/rect.width/density:1),(e.clientY-rect.top)*(output?output.height/rect.height/density:1));}
  window.addEventListener('mousemove',e=>{if(!document.pointerLockElement)position(e);});
  display.addEventListener('mousedown',e=>{if(!onCanvas(e))return;position(e);event(1,[0,2,1,3,4][e.button]??-1,1);if(blocked){e.preventDefault();if(text)ime.focus({preventScroll:true});}});
  window.addEventListener('mouseup',e=>event(1,[0,2,1,3,4][e.button]??-1,0));
  display.addEventListener('wheel',e=>{if(onCanvas(e)&&blocked){e.preventDefault();event(2,0,-Math.sign(e.deltaX),-Math.sign(e.deltaY));}},{passive:false});
  const isPanelKey=code=>{const codes=HOST_BINDINGS.find(b=>b.id==='settings_panel')?.codes;return codes?.length?codes.includes(code):code==='F10';};
  window.addEventListener('keydown',e=>{
    if(isPanelKey(e.code)&&!capturing){e.preventDefault();if(!e.repeat)send({type:'network-panel',toggle:true});return;}
    if(/^(INPUT|SELECT|TEXTAREA)$/.test(e.target?.tagName)&&e.target!==ime)return;
    // Ctrl/Cmd+V in a text field is the browser's paste (below): the game never sees it as keys
    if(text&&(e.ctrlKey||e.metaKey)&&e.code==='KeyV')return;
    event(3,e.keyCode,1);
    if(blocked){
      // A real hidden text control supplies Unicode, composition and paste.
      if(e.target!==ime||!text||e.key.length!==1&&!['KeyV','KeyC','KeyX'].includes(e.code))e.preventDefault();
    }
  },true);
  window.addEventListener('keyup',e=>{event(3,e.keyCode,0);if(blocked||isPanelKey(e.code))e.preventDefault();},true);
  window.addEventListener('blur',()=>event(4,0,0));
  window.addEventListener('focus',()=>event(4,0,1));
  // A paste goes in as typed text, with Ctrl and Cmd let go first: the game's text field drops
  // characters that come with Ctrl held.
  ime.addEventListener('paste',e=>{
    const pasted=(e.clipboardData?.getData('text')||'').replace(/[\r\n\t]+/g,' ').slice(0,512);
    e.preventDefault();
    if(!pasted)return;
    event(3,17,0);event(3,91,0);event(3,93,0);
    send({type:'native-ui-text',text:pasted});
  });
  ime.addEventListener('input',e=>{if(e.isComposing)return;if(ime.value)send({type:'native-ui-text',text:ime.value});ime.value='';});
  document.querySelector('#online-menu').addEventListener('click',()=>send({type:'network-panel',open:true}));
  return {
    ready(){
      languageReady=true;sendLanguage();
      ratio();
      let saved=null;try{saved=JSON.parse(localStorage.getItem('black-online')||'null');}catch{}
      const bridge=document.querySelector('meta[name="black-bridge"]')?.content;
      const fallback=bridge?new URL(bridge,location.href).href.replace(/^http/,'ws'):'';
      // This site's own server (/black, /releases/<id>/black) is always the one
      // this page names: a saved one may be an older release's, which is gone
      // or still runs the older server. Addresses of other hosts are kept.
      const own=address=>{try{const url=new URL(address,location.href);return url.host===location.host&&/^(\/releases\/[^/]+)?\/black$/.test(url.pathname);}catch{return false;}};
      const address=saved?.address&&!(fallback&&own(saved.address))?saved.address:fallback;
      serverAddress=address||'';
      if(saved||fallback)send({type:'network-preferences',name:saved?.name||'',address,options:saved?.options,bindings:saved?.bindings});
      applyInputOptions(saved?.options);for(const [id,keys]of Object.entries(saved?.bindings||{}))applyBinding(id,keys);
      runProbe();
    },
    probe(address=''){if(address)serverAddress=address;runProbe(address);},
    reset(){
      if(probeTimer){clearInterval(probeTimer);probeTimer=0;}
      blocked=false;text=false;capturing=false;output=null;languageReady=false;connected=false;probeInFlight=false;
      blockInput(false);
      screen().style.cursor='';
      ime.value='';
      if(document.activeElement===ime){ime.blur();screen().focus({preventScroll:true});}
      for(const key of Object.keys(root.dataset))delete root.dataset[key];
    },
    resize(data){output=data;ratio();},
    preferences(data){
      if(data.address)serverAddress=data.address;
      try{const previous=JSON.parse(localStorage.getItem('black-online')||'{}');localStorage.setItem('black-online',JSON.stringify({...previous,name:data.name,address:data.address||previous.address}));}catch{}
    },
    binding(data){
      applyBinding(data.id,data.keys);
      try{const previous=JSON.parse(localStorage.getItem('black-online')||'{}');localStorage.setItem('black-online',JSON.stringify({...previous,bindings:{...previous.bindings,[data.id]:data.keys}}));}catch{}
    },
    options(data){
      applyInputOptions(data.options);
      try{const previous=JSON.parse(localStorage.getItem('black-online')||'{}');localStorage.setItem('black-online',JSON.stringify({...previous,options:data.options}));}catch{}
    },
    error(message){console.error('Multiplayer:',message);},
    textEntry(){}, // Native ImGui WantTextInput drives the platform text control.
    state(data){
      ratio();const wasBlocked=blocked;blocked=!!data.blocked;text=!!data.text;capturing=!!data.capturing;
      blockInput(blocked);if(blocked)releasePointer();
      screen().style.cursor=blocked?'default':'';
      if(text){ime.focus({preventScroll:true});}else if(document.activeElement===ime){ime.blur();screen().focus({preventScroll:true});}
      if(root.dataset.uiBlocked!==String(blocked))root.dataset.uiBlocked=String(blocked);
      if(root.dataset.textEntry!==String(text))root.dataset.textEntry=String(text);
      if(blocked&&!wasBlocked&&!connected)runProbe();
      updateProbePolling();
    },
    update(data){
      if(data.type==='network-transport')return;
      connected=!!data.connected;
      updateProbePolling();
      // Arrives every 250 ms: only write attributes that changed (each write invalidates style).
      const set=(key,value)=>{value=String(value);if(root.dataset[key]!==value)root.dataset[key]=value;};
      set('canPlay',!!data.canPlay);set('generation',data.generation||0);set('matchPhase',data.matchPhase??0);
      set('connected',!!data.connected);set('arsenal',!!data.arsenal);set('loadoutStage',data.loadoutStage||0);
    }
  };
}
