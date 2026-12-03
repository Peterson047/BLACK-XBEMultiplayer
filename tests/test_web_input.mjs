import assert from 'node:assert/strict';
import {keyboardReport,gamepadReport,blockedPassThroughCodes,isMenuCloseGuarded} from '../web/input.mjs';
const keys=(...items)=>new Set(items);
let p=keyboardReport(keys('KeyW','KeyS','KeyA','KeyD'),true);assert.equal(p.lx,0);assert.equal(p.ly,0);
p=keyboardReport(keys('KeyS','KeyD'),true);assert.equal(p.ly,-32767);assert.equal(p.lx,32767);
p=keyboardReport(keys('KeyW','AltLeft'),true);assert.equal(p.ly,16384);
p=keyboardReport(keys('KeyR','KeyZ','KeyF','KeyV','KeyG','Mouse0','Mouse2'),true);
assert.deepEqual(p.analog.slice(0,4),[255,255,255,255]);assert.equal(p.analog[6],255);assert.equal(p.analog[7],255);assert.ok(p.buttons&128);
assert.equal(keyboardReport(keys('KeyE'),true).buttons,8);assert.equal(keyboardReport(keys('KeyQ'),true).buttons,4);
assert.equal(keyboardReport(keys('Space'),true).analog[0],0); // Campaign has no native jump button.
assert.equal(keyboardReport(keys('Space'),false).analog[0],255);
assert.equal(keyboardReport(keys('ArrowUp'),false).buttons,1);assert.equal(keyboardReport(keys('ArrowUp'),true).ry,32767);
assert.equal(keyboardReport(keys('Escape'),true,false).buttons,16);
assert.equal(keyboardReport(keys('Escape'),false,false).buttons,16); // Same press must not back out of a new pause menu.
assert.equal(keyboardReport(keys('Escape'),false,true).analog[1],255);
assert.equal(keyboardReport(keys('WheelUp'),false).buttons,0);
const gamepad={connected:true,mapping:'standard',axes:[.8,-.9,.1,-.4],buttons:Array.from({length:16},()=>({pressed:false,value:0}))};
gamepad.buttons[7]={pressed:true,value:.5};gamepad.buttons[9]={pressed:true,value:1};
p=gamepadReport(gamepad);assert.equal(p.analog[7],128);assert.equal(p.buttons,16);assert.equal(p.ly,29490);assert.equal(p.rx,0);assert.equal(p.ry,13107);
assert.deepEqual(gamepadReport(null),{buttons:0,analog:Array(8).fill(0),lx:0,ly:0,rx:0,ry:0});
console.log('Native campaign bindings, opposing keys, pause edge, menu/game differences and gamepad report passed.');
// In the front end Space is A and Start; in a level's page (a hint, an objective) only A:
// Start there opened the pause menu over the hint.
{const menu=keyboardReport(keys('Space'),false);assert.equal(menu.analog[0],255);assert.equal(menu.buttons&0x10,0x10);}
{const hint=keyboardReport(keys('Space'),false,false,true);assert.equal(hint.analog[0],255);assert.equal(hint.buttons&0x10,0);}
// INP-01: remapped armory/scoreboard pass-through and menu-close fire/jump guard
{
  const remapped = blockedPassThroughCodes([{id:'armory',codes:['KeyM']},{id:'scoreboard',codes:['Backquote']},{id:'jump',codes:['Space']}]);
  assert.equal(remapped.has('KeyM'), true);
  assert.equal(remapped.has('Backquote'), true);
  assert.equal(remapped.has('KeyB'), false);
  assert.equal(isMenuCloseGuarded('Mouse0', 100, 240), true);
  assert.equal(isMenuCloseGuarded('Space', 100, 240), true);
  assert.equal(isMenuCloseGuarded('Enter', 100, 240), true);
  assert.equal(isMenuCloseGuarded('KeyW', 100, 240), false);
  assert.equal(isMenuCloseGuarded('Mouse0', 250, 240), false);
}
