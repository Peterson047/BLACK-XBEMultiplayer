// Touch controls for phones and tablets (Android Chrome). The overlay only
// produces the same key codes, stick and look deltas that input.mjs already
// turns into the native pad, so the game sees one input path.

const SVG=body=>`<svg viewBox="0 0 24 24" aria-hidden="true">${body}</svg>`;
const ICONS={
  audio:SVG('<path d="M3 9h4l5-4v14l-5-4H3zM15 7a7 7 0 0 1 0 10l-1.5-1.5a5 5 0 0 0 0-7z"/>'),
  bullet:SVG('<path d="M12 2c2 2 3 4.5 3 7v9H9V9c0-2.5 1-5 3-7z"/><rect x="8.5" y="19" width="7" height="3" rx=".6"/>'),
  hand:SVG('<path d="M7 11V5.5a1.5 1.5 0 0 1 3 0V10h.5V3.5a1.5 1.5 0 0 1 3 0V10h.5V4.5a1.5 1.5 0 0 1 3 0V11h.5V7.5a1.5 1.5 0 0 1 3 0V15c0 4-2.5 7-6.5 7h-1c-2.4 0-4-1.2-5.3-3L4.4 14.2a1.5 1.5 0 0 1 2.4-1.8z"/>'),
  mode:SVG('<rect x="5" y="4" width="3" height="16" rx="1"/><rect x="10.5" y="4" width="3" height="16" rx="1"/><rect x="16" y="4" width="3" height="16" rx="1"/>'),
  aim:SVG('<circle cx="12" cy="12" r="7" fill="none" stroke="currentColor" stroke-width="2"/><path d="M11 1h2v6h-2zM11 17h2v6h-2zM1 11h6v2H1zM17 11h6v2h-6z"/><circle cx="12" cy="12" r="1.6"/>'),
  knife:SVG('<path d="M19.5 2.5 8 14l2 2L21 5c.5-1 .2-2-1.5-2.5z"/><path d="M7 15l2 2-4.5 4.5a1.4 1.4 0 0 1-2-2z"/>'),
  suppressor:SVG('<rect x="9" y="2" width="6" height="14" rx="1.5"/><path d="M10.5 16h3v6h-3z"/>'),
  grenade:SVG('<path d="M10 3h4v2.2A7 7 0 1 1 10 5.2z"/><path d="M14 3.5l3-1.5 1 1.8-3 1.4z"/>'),
  reload:SVG('<path d="M12 4a8 8 0 0 1 7.4 5H22l-3.6 4.5L14.8 9h2.4A5.6 5.6 0 0 0 6.4 10L4.2 9.2A8 8 0 0 1 12 4zM4.6 20 2 15.5 5.6 11l3.6 4.5H6.8a5.6 5.6 0 0 0 10.8-1.5l2.2.8A8 8 0 0 1 4.6 20z" transform="translate(0 -1.5)"/>'),
  crouch:SVG('<circle cx="13" cy="4" r="2.4"/><path d="M11 7.5h4l1.5 6.5-3 1 1.5 6h-2.4l-2-6.8 1-3.2-3.2 2.4-1.9-1.6z"/>'),
  swap:SVG('<path d="M4 8h12V5l5 4.5-5 4.5v-3H4zM20 16H8v3l-5-4.5L8 10v3h12z"/>'),
  health:SVG('<path d="M9.5 3h5v6.5H21v5h-6.5V21h-5v-6.5H3v-5h6.5z"/>'),
  pause:SVG('<rect x="6" y="4" width="4.2" height="16" rx="1"/><rect x="13.8" y="4" width="4.2" height="16" rx="1"/>'),
  servers:SVG('<rect x="3" y="3" width="18" height="7" rx="1.5"/><rect x="3" y="14" width="18" height="7" rx="1.5"/><circle cx="7" cy="6.5" r="1.2" fill="#111"/><circle cx="7" cy="17.5" r="1.2" fill="#111"/>'),
  fullscreen:SVG('<path d="M3 3h7v2.5H5.5V10H3zM14 3h7v7h-2.5V5.5H14zM3 14h2.5v4.5H10V21H3zM18.5 14H21v7h-7v-2.5h4.5z"/>'),
  armory:SVG('<path d="M2 9h15l2-2h3v4h-3l-1 1H11l-1 4H6l1-4H2z"/><path d="M10 12h3l-1 3h-2.5z"/>'),
  map:SVG('<path d="M3 5.5 8.5 3l7 2.5L21 3v15.5L15.5 21l-7-2.5L3 21zm6.5-.2v11.9l5 1.8V7.1z"/>'),
  assist:SVG('<path d="M12 4a8 8 0 0 1 7.7 6H22l-3.5 4-3.5-4h2.3A5.6 5.6 0 0 0 6.6 9.3L4.4 8.6A8 8 0 0 1 12 4zm-7.5 6 3.5 4H5.7a5.6 5.6 0 0 0 11.1.8l2.3.7A8 8 0 0 1 3.3 14H1z"/>'),
  sprint:SVG('<circle cx="15" cy="4" r="2.3"/><path d="M8 8.5 12 7l3.6 3 3 .6-.5 2-3.7-.8-1.6-1.2-1.2 3.7 3 2.4V22h-2.2v-4.3l-3-2.2-1.4 3.2L4 17.6l2.5-5.4 1.2-1.4-1.5.5-1.3 2.7-1.9-.9 1.7-3.5z"/>'),
  up:SVG('<path d="M12 5l7 9H5z"/>'),down:SVG('<path d="M12 19l7-9H5z"/>'),left:SVG('<path d="M5 12l9-7v14z"/>'),right:SVG('<path d="M19 12l-9-7v14z"/>'),
};

// Layout copied from the requested mobile map. x/y are the button centres as a
// fraction of the game area; size is in design pixels of a 434 px tall screen.
// `look` buttons also steer the camera while held, like the right fire button.
export const PLAY_BUTTONS=[
  {id:'fire_left',code:'Mouse0',icon:'bullet',x:.08,y:.47,size:62,label:'Atirar'},
  {id:'assist',toggle:'assist',icon:'assist',x:.44,y:.10,size:40,small:true,label:'Mira assistida'},
  {id:'scoreboard',code:'Tab',icon:'map',x:.49,y:.10,size:40,small:true,label:'Placar / objetivos'},
  {id:'pause',code:'Escape',icon:'pause',x:.54,y:.10,size:40,small:true,label:'Pausar'},
  {id:'armory',code:'KeyB',icon:'armory',x:.62,y:.10,size:40,small:true,label:'Arsenal'},
  {id:'servers',command:'servers',icon:'servers',x:.67,y:.10,size:40,small:true,label:'Servidores'},
  {id:'audio',command:'audio',icon:'audio',x:.77,y:.10,size:40,small:true,label:'Áudio'},
  {id:'fullscreen',command:'fullscreen',icon:'fullscreen',x:.72,y:.10,size:40,small:true,label:'Tela cheia'},
  {id:'interact',code:'KeyF',icon:'hand',x:.80,y:.36,size:46,label:'Interagir'},
  {id:'firing_mode',code:'KeyX',icon:'mode',x:.895,y:.36,size:44,label:'Modo de tiro'},
  {id:'aim',code:'Mouse2',aim:true,icon:'aim',x:.955,y:.36,size:50,label:'Mirar'},
  {id:'suppressor',code:'KeyZ',icon:'suppressor',x:.725,y:.53,size:38,label:'Supressor'},
  {id:'melee',code:'KeyV',icon:'knife',x:.855,y:.51,size:46,label:'Coronhada'},
  {id:'fire',code:'Mouse0',look:true,icon:'bullet',x:.925,y:.62,size:84,label:'Atirar'},
  {id:'grenade',code:'KeyG',icon:'grenade',x:.80,y:.65,size:42,label:'Granada'},
  {id:'jump',code:'Space',icon:'up',x:.725,y:.80,size:42,label:'Pular'},
  {id:'reload',code:'KeyR',icon:'reload',x:.86,y:.80,size:44,label:'Recarregar'},
  {id:'crouch',code:'KeyC',icon:'crouch',x:.955,y:.82,size:42,label:'Agachar'},
  {id:'sprint',toggle:'sprint',icon:'sprint',x:.30,y:.88,size:40,label:'Correr'},
  {id:'weapon',code:'KeyE',icon:'swap',x:.55,y:.90,size:42,label:'Trocar arma'},
  {id:'health',code:'KeyH',icon:'health',x:.605,y:.90,size:42,label:'Kit médico'},
];
// Original game menus are pad driven: a D-pad plus confirm/back.
export const MENU_BUTTONS=[
  {id:'menu_up',code:'ArrowUp',icon:'up',x:.12,y:.58,size:52,label:'Cima'},
  {id:'menu_down',code:'ArrowDown',icon:'down',x:.12,y:.86,size:52,label:'Baixo'},
  {id:'menu_left',code:'ArrowLeft',icon:'left',x:.055,y:.72,size:52,label:'Esquerda'},
  {id:'menu_right',code:'ArrowRight',icon:'right',x:.185,y:.72,size:52,label:'Direita'},
  {id:'menu_back',code:'Backspace',text:'B',x:.84,y:.80,size:58,label:'Voltar'},
  {id:'menu_ok',code:'Enter',text:'A',x:.93,y:.66,size:64,label:'Confirmar'},
  {id:'menu_servers',command:'servers',icon:'servers',x:.67,y:.10,size:40,small:true,label:'Servidores'},
  {id:'menu_audio',command:'audio',icon:'audio',x:.77,y:.10,size:40,small:true,label:'Áudio'},
  {id:'menu_fullscreen',command:'fullscreen',icon:'fullscreen',x:.72,y:.10,size:40,small:true,label:'Tela cheia'},
  {id:'menu_pause',code:'Escape',icon:'pause',x:.54,y:.10,size:40,small:true,label:'Pausar'},
];
const STICK={x:.14,y:.76,size:132};

// Pure helpers (tested in tests/test_web_touch.mjs).
export function stickVector(dx,dy,radius,dead=.12) {
  const length=Math.hypot(dx,dy);if(!radius||length<=radius*dead)return {x:0,y:0,length:0};
  const scale=Math.min(1,length/radius),k=scale/length;
  return {x:dx*k,y:-dy*k,length:scale}; // Screen down is game back.
}
export function lookDelta(dx,dy,sensitivity) {return {dx:dx*sensitivity,dy:dy*sensitivity};}

const read=(key,fallback)=>{try{const v=localStorage.getItem(key);return v===null?fallback:JSON.parse(v);}catch{return fallback;}};
const write=(key,value)=>{try{localStorage.setItem(key,JSON.stringify(value));}catch{}};

export function wantsTouch(search=location.search) {
  const forced=new URLSearchParams(search).get('touch');
  if(forced==='1'||forced==='0')return forced==='1';
  return matchMedia('(pointer: coarse)').matches||navigator.maxTouchPoints>0;
}

export function attachTouch(container,{press,look,stick,assist,command=()=>{}}) {
  const root=document.createElement('div');
  root.id='touch-controls';root.className='touch-controls';root.dataset.mode='off';
  root.setAttribute('aria-hidden','true');
  const abort=new AbortController(),options={signal:abort.signal};
  const pointers=new Map(); // pointerId -> {kind, code?, x, y, ...}
  const state={assist:!!read('black-touch-assist',false),sprint:false,aimLatched:false};
  let sensitivity=Number(read('black-touch-sensitivity',1.6))||1.6,mode='off',enabled=false;

  const look_=document.createElement('div');look_.className='touch-look';root.append(look_);
  const move=document.createElement('div');move.className='touch-move';root.append(move);
  const base=document.createElement('div');base.className='touch-stick';
  base.style.cssText=`--x:${STICK.x};--y:${STICK.y};--size:${STICK.size}`;
  const knob=document.createElement('div');knob.className='touch-knob';base.append(knob);
  base.insertAdjacentHTML('beforeend','<span class="touch-arrow up"></span><span class="touch-arrow down"></span><span class="touch-arrow left"></span><span class="touch-arrow right"></span>');
  root.append(base);

  const buttons=new Map();
  function makeButton(spec,group) {
    const el=document.createElement('div');
    el.className=`touch-button ${group}${spec.small?' small':''}`;el.dataset.id=spec.id;
    el.style.cssText=`--x:${spec.x};--y:${spec.y};--size:${spec.size}`;
    el.innerHTML=spec.icon?ICONS[spec.icon]:`<b>${spec.text}</b>`;
    if(spec.toggle)el.insertAdjacentHTML('beforeend','<i class="touch-flag"></i>');
    root.append(el);buttons.set(el,spec);return el;
  }
  PLAY_BUTTONS.forEach(spec=>makeButton(spec,'play'));
  MENU_BUTTONS.forEach(spec=>makeButton(spec,'menu'));
  const flag=id=>root.querySelector(`[data-id="${id}"] .touch-flag`);
  function paintToggles() {
    flag('assist').textContent=state.assist?'ON':'OFF';
    root.querySelector('[data-id="assist"]').classList.toggle('on',state.assist);
    flag('sprint').textContent=state.sprint?'ON':'OFF';
    root.querySelector('[data-id="sprint"]').classList.toggle('on',state.sprint);
    root.querySelector('[data-id="aim"]').classList.toggle('on',state.aimLatched);
  }
  paintToggles();
  container.append(root);

  const buzz=()=>{try{navigator.vibrate?.(8);}catch{}};
  // Geometry is read once when a finger lands (a layout read per move would force
  // style/layout after every knob write); the knob is painted once per frame.
  let origin={x:0,y:0,radius:0},knobFrame=0,knobX=0,knobY=0;
  function measureStick() {const r=base.getBoundingClientRect();origin={x:r.left+r.width/2,y:r.top+r.height/2,radius:r.width/2};}
  function paintKnob() {knobFrame=0;knob.style.transform=knobX||knobY?`translate(calc(-50% + ${knobX}px), calc(-50% + ${knobY}px))`:'';}
  function setStick(dx,dy) {
    const radius=origin.radius,v=stickVector(dx,dy,radius);
    knobX=v.x*radius;knobY=-v.y*radius;if(!knobFrame)knobFrame=requestAnimationFrame(paintKnob);
    stick(v.x,v.y);
  }

  function down(event) {
    if(!enabled||mode==='off'||mode==='ui')return;
    event.preventDefault();event.stopPropagation();
    const target=event.target.closest?.('.touch-button,.touch-move,.touch-stick,.touch-look');if(!target)return;
    try{target.setPointerCapture(event.pointerId);}catch{}
    const entry={x:event.clientX,y:event.clientY};
    if(target.classList.contains('touch-button')) {
      const spec=buttons.get(target);entry.kind='button';entry.el=target;entry.spec=spec;buzz();
      target.classList.add('pressed');
      if(spec.command){} // Runs on release: touch pointerdown is not a user activation (fullscreen).
      else if(spec.toggle){if(spec.toggle==='assist'&&state.aimLatched){state.aimLatched=false;press('Mouse2',false);}state[spec.toggle]=!state[spec.toggle];if(spec.toggle==='assist'){write('black-touch-assist',state.assist);assist(state.assist);}if(spec.toggle==='sprint')press('ShiftLeft',state.sprint);paintToggles();}
      else if(spec.aim&&!state.assist){
        // Keyboard aim is "hold"; on a touch screen a tap latches it instead.
        state.aimLatched=!state.aimLatched;press(spec.code,state.aimLatched);paintToggles();
      }
      else press(spec.code,true);
    }else if(mode==='play'&&(target.classList.contains('touch-move')||target.classList.contains('touch-stick'))) {
      if([...pointers.values()].some(p=>p.kind==='stick'))return;
      entry.kind='stick';measureStick();setStick(event.clientX-origin.x,event.clientY-origin.y);base.classList.add('active');
    }else if(mode==='play')entry.kind='look';
    else return;
    pointers.set(event.pointerId,entry);
  }
  function moved(event) {
    const entry=pointers.get(event.pointerId);if(!entry)return;
    event.preventDefault();
    if(entry.kind==='stick')setStick(event.clientX-origin.x,event.clientY-origin.y);
    else if(entry.kind==='look'||entry.spec?.look){
      const d=lookDelta(event.clientX-entry.x,event.clientY-entry.y,sensitivity);if(d.dx||d.dy)look(d.dx,d.dy);
    }
    entry.x=event.clientX;entry.y=event.clientY;
  }
  function up(event) {
    const entry=pointers.get(event.pointerId);if(!entry)return;
    pointers.delete(event.pointerId);event.preventDefault();
    if(entry.kind==='stick'){setStick(0,0);base.classList.remove('active');}
    if(entry.kind==='button'){
      entry.el.classList.remove('pressed');
      const spec=entry.spec;if(spec.command&&event.type==='pointerup')command(spec.command);
      if(spec.code&&!spec.toggle&&!(spec.aim&&!state.assist))press(spec.code,false);
    }
  }
  function releaseAll() {
    for(const [id,entry] of pointers){pointers.delete(id);if(entry.kind==='stick'){setStick(0,0);base.classList.remove('active');}if(entry.kind==='button'){entry.el.classList.remove('pressed');if(entry.spec.code&&!entry.spec.toggle&&!(entry.spec.aim&&!state.assist))press(entry.spec.code,false);}}
  }
  root.addEventListener('pointerdown',down,options);
  root.addEventListener('pointermove',moved,options);
  root.addEventListener('pointerup',up,options);
  root.addEventListener('pointercancel',up,options);
  root.addEventListener('lostpointercapture',up,options);
  root.addEventListener('contextmenu',e=>e.preventDefault(),options);

  function apply() {
    const shown=enabled?mode:'off';root.dataset.mode=shown;
    if(shown!=='play'){
      releaseAll();
      let changed=false;
      if(state.aimLatched){state.aimLatched=false;press('Mouse2',false);changed=true;}
      if(state.sprint){state.sprint=false;press('ShiftLeft',false);changed=true;}
      if(changed)paintToggles();
    }
  }
  // Any real touch turns the overlay on, even on devices that report a fine pointer.
  window.addEventListener('touchstart',()=>{if(!enabled&&new URLSearchParams(location.search).get('touch')!=='0'){enabled=true;assist(state.assist);apply();}},{...options,passive:true,capture:true});
  enabled=wantsTouch();
  return {
    get enabled(){return enabled;},
    get assist(){return state.assist;},
    // play: in-game; menu: original pad menus; ui: native ImGui owns taps.
    setMode(value){if(mode===value)return;mode=value;apply();},
    reset(){pointers.clear();base.classList.remove('active');cancelAnimationFrame(knobFrame);knobFrame=0;knobX=knobY=0;knob.style.transform='';root.querySelectorAll('.pressed').forEach(el=>el.classList.remove('pressed'));state.aimLatched=false;state.sprint=false;paintToggles();},
    setSensitivity(value){sensitivity=Math.max(.2,Math.min(6,Number(value)||1.6));write('black-touch-sensitivity',sensitivity);},
    dispose(){abort.abort();cancelAnimationFrame(knobFrame);root.remove();},
  };
}
