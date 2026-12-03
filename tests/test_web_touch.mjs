import assert from 'node:assert/strict';
import {stickVector,lookDelta,PLAY_BUTTONS,MENU_BUTTONS} from '../web/touch.mjs';
import {NATIVE_BINDINGS,HOST_BINDINGS} from '../web/input-bindings.mjs';
import {keyboardReport,samePad} from '../web/input.mjs';
let v=stickVector(0,-60,60);assert.equal(v.x,0);assert.equal(v.y,1); // Finger up = forward.
v=stickVector(120,0,60);assert.equal(v.x,1);assert.equal(v.y,-0); // Clamped to the rim.
v=stickVector(3,3,60);assert.deepEqual(v,{x:0,y:0,length:0}); // Dead zone.
v=stickVector(30,0,60);assert.equal(v.x,.5);
assert.deepEqual(lookDelta(2,-3,1.5),{dx:3,dy:-4.5});
// Every touch key is a code the keyboard path already understands.
const known=new Set([...NATIVE_BINDINGS,...HOST_BINDINGS].flatMap(b=>b.codes).concat(['Enter','Backspace','ArrowUp','ArrowDown','ArrowLeft','ArrowRight']));
for(const b of [...PLAY_BUTTONS,...MENU_BUTTONS]){
  assert.ok(b.code||b.toggle||b.command,b.id);
  if(b.code)assert.ok(known.has(b.code),`${b.id}: ${b.code}`);
  assert.ok(b.x>0&&b.x<1&&b.y>0&&b.y<1,b.id);
}
// The touch codes reach the expected native pad slots.
const has=id=>PLAY_BUTTONS.find(b=>b.id===id).code;
assert.equal(keyboardReport(new Set([has('fire')]),true).analog[7],255);
assert.equal(keyboardReport(new Set([has('reload')]),true).analog[0],255);
assert.equal(keyboardReport(new Set([has('grenade')]),true).analog[6],255);
assert.equal(has('jump'),'Space');
assert.ok(keyboardReport(new Set([has('crouch')]),true).buttons&64);
assert.equal(keyboardReport(new Set(['Enter']),false).analog[0],255);
assert.equal(keyboardReport(new Set(['ArrowLeft']),false).buttons,4);
// Per-frame change detection (replaces JSON.stringify): equal reports match, any field change does not.
const base=()=>({...keyboardReport(new Set(['KeyW']),true),keyboardActive:true,hostActions:0});
assert.ok(samePad(base(),base()));
assert.ok(!samePad(base(),null));
for(const change of [p=>p.buttons|=1,p=>p.analog[3]=255,p=>p.lx=1,p=>p.ry=-1,p=>p.keyboardActive=false,p=>p.hostActions=2]){const p=base();change(p);assert.ok(!samePad(base(),p),String(change));}
console.log('Touch stick, look scaling, button codes, pad mapping and pad change detection passed.');
