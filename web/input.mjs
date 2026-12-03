import {walkingSpeed} from './web-bindings.mjs';
import {NATIVE_BINDINGS,HOST_BINDINGS} from './input-bindings.mjs';
import {attachTouch} from './touch.mjs';
const clamp=v=>Math.max(-32768,Math.min(32767,Math.round(v)));
const alias=code=>({ControlRight:'ControlLeft',AltRight:'AltLeft',ShiftRight:'ShiftLeft'})[code]||code;
export function blockedPassThroughCodes(bindings=HOST_BINDINGS) {
  const out=new Set();
  for(const b of bindings)if(b.id==='armory'||b.id==='scoreboard')for(const code of b.codes)out.add(code);
  return out;
}
export function isMenuCloseGuarded(code,now,guardUntil,nativeBindings=NATIVE_BINDINGS,hostBindings=HOST_BINDINGS) {
  if(!(now<guardUntil))return false;
  if(code==='Mouse0'||code==='Space'||code==='Enter')return true;
  for(const b of nativeBindings)if(b.id==='fire'&&b.codes.includes(code))return true;
  for(const b of hostBindings)if(b.id==='jump'&&b.codes.includes(code))return true;
  return false;
}
export function keyboardReport(keys,play,pauseBacks=!play,level=false) {
  const pad={buttons:0,analog:Array(8).fill(0),lx:0,ly:0,rx:0,ry:0};
  const sticks=Array(8).fill(0);let walk=false;
  for(const binding of NATIVE_BINDINGS) {
    if(!binding.codes.some(code=>keys.has(code)))continue;
    const b=binding.target;
    if(b===-3){walk=true;continue;}
    if(b>=20&&!play)continue;
    if(!play&&(binding.id==='weapon_up'||binding.id==='weapon_down')&&binding.codes.some(code=>code.startsWith('Wheel')&&keys.has(code)))continue;
    if(b>=16)sticks[b-16]=1;
    else if(b<8)pad.analog[b]=255;
    else if(b===12&&pauseBacks)pad.analog[1]=255;
    else pad.buttons|=1<<(b-8);
  }
  if(!play) {
    if(keys.has('Enter')||keys.has('Space')||keys.has('Mouse0')){
      pad.analog[0]=255;
      // Start too in the front end (its pages wait for Start); never in a level, where a
      // hint waits for A and Start opened the pause menu over it
      if(!level)pad.buttons|=0x10;
    }
    if(keys.has('Backspace')||keys.has('Mouse2'))pad.analog[1]=255;
    ['ArrowUp','ArrowDown','ArrowLeft','ArrowRight'].forEach((code,i)=>{if(keys.has(code))pad.buttons|=1<<i;});
  }
  const speed=walk?walkingSpeed():1;
  pad.lx=clamp((sticks[3]-sticks[2])*32767*speed);pad.ly=clamp((sticks[0]-sticks[1])*32767*speed);
  pad.rx=clamp((sticks[7]-sticks[6])*32767);pad.ry=clamp((sticks[4]-sticks[5])*32767);
  return pad;
}
export function gamepadReport(gamepad) {
  const pad={buttons:0,analog:Array(8).fill(0),lx:0,ly:0,rx:0,ry:0};
  if(!gamepad?.connected||gamepad.mapping!=='standard')return pad;
  [12,13,14,15,9,8,10,11].forEach((b,i)=>{if(gamepad.buttons[b]?.pressed)pad.buttons|=1<<i;});
  [0,1,2,3,5,4,6,7].forEach((b,i)=>pad.analog[i]=Math.round(Math.min(1,Math.max(0,gamepad.buttons[b]?.value||0))*255));
  const axis=i=>Math.abs(gamepad.axes[i]||0)>.15?gamepad.axes[i]:0;
  pad.lx=clamp(axis(0)*32767);pad.ly=clamp(-axis(1)*32767);pad.rx=clamp(axis(2)*32767);pad.ry=clamp(-axis(3)*32767);
  return pad;
}
const AXES=['lx','ly','rx','ry'];
const idle=pad=>!pad.buttons&&!pad.lx&&!pad.ly&&!pad.rx&&!pad.ry&&pad.analog.every(v=>!v);
// Field-by-field comparison: runs every frame, so no JSON.stringify per poll.
export function samePad(a,b) {
  if(!a||!b||a.buttons!==b.buttons||a.keyboardActive!==b.keyboardActive||a.hostActions!==b.hostActions)return false;
  for(const axis of AXES)if(a[axis]!==b[axis])return false;
  for(let i=0;i<8;++i)if(a.analog[i]!==b.analog[i])return false;
  return true;
}
export function attachInput(worker,canvas) {
  canvas.dataset.inputMode='menu';
  const abort=new AbortController(),options={signal:abort.signal};
  const held=new Set(),taps=new Map();let pauseBacks=false;let play=false,keyboardActive=true,focused=document.hasFocus(),blocked=false;
  let frame=0,mouseX=0,mouseY=0,lastPad=null,lastGamepad=null,wasLocked=false,level=false,unblockGuardUntil=0;
  // The frame poll only rebuilds the pad when something may have changed: an input
  // event marked it dirty, a gamepad is connected (no events for axes) or a tap expires.
  const countPads=()=>[...(navigator.getGamepads?.()||[])].filter(p=>p?.connected).length;
  let dirty=true,gamepads=countPads();
  // Touch overlay: its own held set so a physical keyup never releases a finger.
  const touchHeld=new Set(),touchStick={x:0,y:0};let touchAssist=false;
  const touch=attachTouch(canvas.parentElement,{
    press(code,down){
      if(blocked&&down)return;keyboardActive=!touchAssist;
      if(down&&code==='Escape'&&!touchHeld.has('Escape'))pauseBacks=!play;
      if(down)touchHeld.add(code);else touchHeld.delete(code);send();
    },
    look(dx,dy){if(!blocked&&play){if(keyboardActive===touchAssist){keyboardActive=!touchAssist;dirty=true;}mouseX+=dx;mouseY+=dy;}},
    // A finger moves many times per frame: the frame poll sends the latest position once.
    stick(x,y){touchStick.x=x;touchStick.y=y;keyboardActive=!touchAssist;dirty=true;},
    // Aim assist is the native controller path (keyboardActive=false).
    assist(on){touchAssist=on;keyboardActive=!on;send();},
    command(name){
      if(name==='servers')worker.postMessage({type:'network-panel',toggle:true});
      else if(name==='fullscreen')document.querySelector('#fullscreen')?.click();
      else if(name==='audio')document.querySelector('#audio-open')?.click();
    },
  });
  if(touch.enabled){touchAssist=touch.assist;keyboardActive=!touchAssist;}
  const touchMode=()=>touch.setMode(blocked?'ui':play?'play':'menu');
  const relevant=new Set([...NATIVE_BINDINGS,...HOST_BINDINGS].flatMap(b=>b.codes).concat(['Enter','Space','Backspace']));
  window.addEventListener('black-bindings',()=>{relevant.clear();for(const binding of [...NATIVE_BINDINGS,...HOST_BINDINGS])for(const code of binding.codes)relevant.add(code);for(const code of ['Enter','Space','Backspace'])relevant.add(code);reset();},options);
  const activeKeys=()=>{
    const keys=new Set(touchHeld),now=performance.now();
    for(const key of held)keys.add(alias(key));
    for(const [key,until] of taps){if(until>now)keys.add(key);else taps.delete(key);}
    return keys;
  };
  function send() {
    dirty=false;
    const gp=gamepads&&focused&&!blocked?[...(navigator.getGamepads?.()||[])].find(p=>p?.connected&&p.mapping==='standard'):null;
    const physical=gamepadReport(gp);
    if(!samePad(physical,lastGamepad)&&!idle(physical))keyboardActive=false;
    lastGamepad=physical;
    const active=blocked?new Set():activeKeys();
    const pad=keyboardReport(active,play,pauseBacks,level);
    pad.buttons|=physical.buttons;for(let i=0;i<8;++i)pad.analog[i]=Math.max(pad.analog[i],physical.analog[i]);
    for(const axis of AXES)if(physical[axis])pad[axis]=physical[axis];
    if(!blocked&&play&&(touchStick.x||touchStick.y)){pad.lx=clamp(touchStick.x*32767);pad.ly=clamp(touchStick.y*32767);}
    pad.keyboardActive=keyboardActive;
    // Native HUD actions remain usable while the engine freezes a waiting player.
    pad.hostActions=HOST_BINDINGS.reduce((bits,action,i)=>bits|((play||!['walk','sprint','jump'].includes(action.id))&&action.codes.some(code=>active.has(code))?1<<i:0),0);
    const changed=!samePad(pad,lastPad);if(changed)lastPad=pad;
    // One message per frame at most: look deltas ride along with a changed pad.
    if(changed&&(mouseX||mouseY)){worker.postMessage({type:'pad',...pad,dx:mouseX,dy:mouseY});mouseX=mouseY=0;}
    else if(changed)worker.postMessage({type:'pad',...pad});
    else flushMouse();
  }
  function flushMouse(){if(mouseX||mouseY){worker.postMessage({type:'mouse',dx:mouseX,dy:mouseY});mouseX=mouseY=0;}}
  function reset() {held.clear();taps.clear();touchHeld.clear();touchStick.x=touchStick.y=0;touch.reset();mouseX=mouseY=0;worker.postMessage({type:'mouse-reset'});lastPad=null;send();}
  function key(event,down) {
    if(event.target?.closest?.('dialog[open]'))return;
    const pass=blockedPassThroughCodes(),code=alias(event.code);
    if(event.defaultPrevented&&(!blocked||!pass.has(code)))return;
    if(blocked&&!pass.has(code))return;
    if(!relevant.has(code))return;
    if(/^(INPUT|TEXTAREA|SELECT)$/.test(event.target?.tagName)||event.target?.isContentEditable)return;
    event.preventDefault();
    if(down&&!blocked&&isMenuCloseGuarded(code,performance.now(),unblockGuardUntil))return;
    keyboardActive=true;
    if(down&&event.code==='Escape'&&!held.has('Escape'))pauseBacks=!play;
    if(down)held.add(event.code);else held.delete(event.code);
    send();
  }
  window.addEventListener('keydown',event=>key(event,true),options);
  window.addEventListener('keyup',event=>key(event,false),options);
  window.addEventListener('blur',()=>{focused=false;wasLocked=false;reset();},options);
  window.addEventListener('focus',()=>{focused=true;dirty=true;},options);
  window.addEventListener('gamepadconnected',()=>{gamepads=Math.max(1,countPads());dirty=true;},options);
  window.addEventListener('gamepaddisconnected',event=>{gamepads=countPads()-(event.gamepad?.connected?1:0);if(gamepads<0)gamepads=0;dirty=true;},options);
  document.addEventListener('visibilitychange',()=>{if(document.hidden){focused=false;wasLocked=false;reset();}},options);
  document.addEventListener('fullscreenchange',()=>{if(document.pointerLockElement!==canvas)wasLocked=false;reset();},options);
  document.addEventListener('pointerlockchange',()=>{
    const locked=document.pointerLockElement===canvas;
    if(!locked){
      for(const key of held)if(key.startsWith('Mouse'))held.delete(key);
      mouseX=mouseY=0;worker.postMessage({type:'mouse-reset'});
      // Chrome reserves Escape while locked. Translate a focused user unlock
      // into Start when the browser did not deliver the original key event.
      // Never inject Escape/Start when pointer lock was released to open an
      // internal UI overlay (such as F10 or loadouts).
      if(!blocked&&wasLocked&&play&&focused&&document.hasFocus()&&!held.has('Escape')){
        pauseBacks=false;keyboardActive=true;taps.set('Escape',performance.now()+150);
      }
      send();
    }
    wasLocked=locked;
  },options);
  canvas.addEventListener('mousedown',event=>{
    if(blocked)return;
    const mouseCode='Mouse'+event.button;
    if(isMenuCloseGuarded(mouseCode,performance.now(),unblockGuardUntil)){event.preventDefault();return;}
    keyboardActive=true;dirty=true;
    if((play||level)&&document.pointerLockElement!==canvas){
      Promise.resolve(canvas.requestPointerLock()).catch(error=>console.warn('Não foi possível capturar o mouse:',error.message));return;
    }
    held.add(mouseCode);event.preventDefault();send();
  },options);
  window.addEventListener('mouseup',event=>{held.delete('Mouse'+event.button);send();},options);
  canvas.addEventListener('contextmenu',event=>event.preventDefault(),options);
  window.addEventListener('mousemove',event=>{if(!blocked&&document.pointerLockElement===canvas){if(!keyboardActive){keyboardActive=true;dirty=true;}mouseX+=event.movementX;mouseY+=event.movementY;}},options);
  canvas.addEventListener('wheel',event=>{event.preventDefault();keyboardActive=true;taps.set(event.deltaY<0?'WheelUp':'WheelDown',performance.now()+80);send();},{...options,passive:false});
  touchMode();
  function poll(){frame=requestAnimationFrame(poll);if(dirty||gamepads||taps.size)send();else flushMouse();}frame=requestAnimationFrame(poll);
  return {
    setBlocked(value){value=!!value;if(blocked===value)return;if(blocked&&!value)unblockGuardUntil=performance.now()+140;blocked=value;reset();touchMode();},
    capturePointer(){canvas.focus();if(play&&!blocked)Promise.resolve(canvas.requestPointerLock()).catch(()=>{});},
    releasePointer(){wasLocked=false;reset();if(document.pointerLockElement===canvas)document.exitPointerLock();},
    // inLevel: the game stopped taking the mouse inside a level (an objective, a hint, the pause):
    // the pointer stays captured, so the next moment of play needs no click to take it back
    setPlay(value,inLevel=false){value=!!value;inLevel=!value&&!!inLevel;if(play===value&&level===inLevel)return;play=value;level=inLevel;canvas.dataset.inputMode=play?'play':'menu';mouseX=mouseY=0;worker.postMessage({type:'mouse-reset'});if(!play&&!level&&document.pointerLockElement===canvas)document.exitPointerLock();touchMode();send();},
    touch,
    dispose(){abort.abort();cancelAnimationFrame(frame);held.clear();taps.clear();touch.dispose();}
  };
}
