import assert from 'node:assert/strict';
import {createWriteStream} from 'node:fs';
const {chromium}=await import(process.env.BLACK_PLAYWRIGHT_MODULE||'playwright');
const out=process.env.BLACK_REVIEW_OUT||'/tmp/black-web-refinement';
const {mkdir}=await import('node:fs/promises');await mkdir(out,{recursive:true});
const root=process.env.BLACK_WEB_URL||'http://localhost:8086/',bridge=process.env.BLACK_PROBE_BRIDGE||'ws://localhost:8786/black',log=createWriteStream(`${out}/match.jsonl`);
const browser=await chromium.launch({executablePath:process.env.BLACK_CHROME||'/usr/bin/google-chrome',headless:false,args:['--enable-unsafe-webgpu','--use-angle=vulkan','--enable-features=Vulkan','--disable-vulkan-surface','--ignore-gpu-blocklist','--autoplay-policy=no-user-gesture-required']});
const context=await browser.newContext({locale:"pt-BR",viewport:{width:1280,height:800}});
const status=p=>p.evaluate(()=>window.__states.at(-1));const pages=[];
async function client(name){
 const page=await context.newPage();pages.push(page);
 page.on('console',m=>log.write(JSON.stringify({name,text:m.text()})+'\n'));
 page.on('pageerror',e=>log.write(JSON.stringify({name,error:e.message})+'\n'));
 await page.addInitScript(()=>{window.__states=[];const Original=Worker;window.Worker=class extends Original{constructor(...args){super(...args);window.__w=this;this.addEventListener('message',({data})=>{if(data.type==='network-status')window.__states.push({...data,time:performance.now()});});}};});
 await page.addInitScript(({address,name})=>localStorage.setItem('black-online',JSON.stringify({address,name})),{address:bridge,name});
 await page.goto(root);await page.locator('#play-online').click();
 await page.waitForFunction(()=>document.querySelector('#runtime').textContent.includes('BLACK em execução'),null,{timeout:240000});
 await page.waitForFunction(()=>document.querySelector('#online').dataset.uiBlocked==='true');
 await page.screenshot({path:`${out}/server-browser-${name}.png`});
 // Keep transport/gameplay smoke independent of native menu layout.
 await page.evaluate(({address,name})=>{window.__w.postMessage({type:'network-panel',open:false});window.__w.postMessage({type:'network-join',address,name,password:''});},{address:bridge,name});
 await page.waitForFunction(()=>window.__states.at(-1)?.connected,null,{timeout:30000});return page;
}
try{
 const a=await client('RefineA'),b=await client('RefineB');
 await Promise.all(pages.map(p=>p.waitForFunction(()=>window.__states.at(-1)?.canPlay,null,{timeout:90000})));
 await a.bringToFront();await a.locator('#screen').focus();await a.waitForTimeout(500);
 let before=await status(a),key='w';
 await a.keyboard.down('Shift');await a.keyboard.down(key);await a.waitForTimeout(700);
 let takeoff=await status(a),groundDistance=Math.hypot(takeoff.position[0]-before.position[0],takeoff.position[2]-before.position[2]);
 if(groundDistance<.5){await a.keyboard.up(key);key='d';before=takeoff;await a.keyboard.down(key);await a.waitForTimeout(700);takeoff=await status(a);groundDistance=Math.hypot(takeoff.position[0]-before.position[0],takeoff.position[2]-before.position[2]);}
 assert.ok(groundDistance>.5,`No clear ground movement: ${JSON.stringify({before,takeoff})}`);
 const start=await a.evaluate(()=>performance.now());
 await a.keyboard.down('Space');await a.waitForTimeout(70);await a.keyboard.up('Space');await a.keyboard.up(key);await a.keyboard.up('Shift');
 await a.waitForTimeout(1700);
 const jump=await a.evaluate(t=>window.__states.filter(s=>s.time>=t),start),air=jump.filter(s=>s.airborne),after=await status(a);
 assert.ok(air.length>0,'No airborne state reported');
 const horizontal=Math.hypot(after.position[0]-takeoff.position[0],after.position[2]-takeoff.position[2]);
 const height=Math.max(...jump.map(s=>s.position[1]))-takeoff.position[1];
 assert.ok(horizontal>.5,`Jump lost momentum: ${JSON.stringify({takeoff,after,jump})}`);
 assert.ok(height>.2,`Jump has no vertical rise: ${JSON.stringify(jump)}`);
 await a.screenshot({path:`${out}/match-after-jump.png`});
 console.log('Moving jump actual browser:',{groundDistance,horizontal,height,airSamples:air.length,inputReleased:true});
 // Exercise the real page's worker error handler and restart its transferred canvas.
 await a.locator('#audio-open').click();await a.locator('#audio-dialog').waitFor({state:'visible'});
 await a.evaluate(()=>window.__w.dispatchEvent(new ErrorEvent('error',{message:'Controlled worker failure for recovery test'})));
 await a.locator('#launch-error').waitFor({state:'visible'});assert.equal(await a.locator('#screen').isVisible(),false);
 await a.locator('#retry-launch').click();
 await a.waitForFunction(()=>document.querySelector('#runtime').textContent.includes('BLACK em execução'),null,{timeout:240000});
 await a.waitForFunction(()=>document.querySelector('#online').dataset.uiBlocked==='true');
 assert.equal(await a.locator('#launch-error').isVisible(),false);
 console.log('Worker failure cleanup and restart with a fresh OffscreenCanvas passed.');
 console.log('Both connected clients',JSON.stringify(await status(b)));
}catch(error){for(let i=0;i<pages.length;i++)await pages[i].screenshot({path:`${out}/match-fail-${i}.png`}).catch(()=>{});throw error;}
finally{await browser.close();await new Promise(r=>log.end(r));}
