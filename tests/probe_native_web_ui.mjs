// Real desktop ImGui UI on WebGPU: observe worker diagnostics, drive browser input.
// No exported join/loadout/chat function is called directly by this test.
import {createWriteStream} from 'node:fs';
import {resolve} from 'node:path';
import {pathToFileURL} from 'node:url';
const [mode,url,iso,output]=process.argv.slice(2);
if(!['direct','remote'].includes(mode)||!url||!iso||!output)throw new Error('Usage: node tests/probe_native_web_ui.mjs direct|remote URL ISO OUTPUT');
const {chromium}=await import(process.env.BLACK_PLAYWRIGHT_MODULE?pathToFileURL(resolve(process.env.BLACK_PLAYWRIGHT_MODULE)).href:'playwright');
const log=createWriteStream(output+'.jsonl'),record=(kind,value)=>log.write(JSON.stringify({time:new Date().toISOString(),kind,value})+'\n');
const browser=await chromium.launch({executablePath:process.env.BLACK_CHROME||undefined,headless:false,args:['--enable-gpu','--enable-unsafe-webgpu']});
const pages=[],errors=[],rifles=new WeakSet();
const latest=page=>page.evaluate(()=>window.__blackMessages.findLast(m=>m.type==='network-status'));
const wait=async(page,condition,timeout=60000)=>page.waitForFunction(condition,null,{timeout});
async function createClient(name){
 const page=await browser.newPage({viewport:{width:1280,height:900}});pages.push(page);
 page.on('pageerror',error=>{errors.push(String(error));record('pageerror',String(error));});
 page.on('console',message=>{const text=message.text();record(name,text);if(/loadout result=equipped .*weapon=6\b/.test(text))rifles.add(page);if(/WebGPU:|Wasm abort|Owner .*exception/.test(text))errors.push(text);});
 await page.addInitScript(()=>{
  window.__blackMessages=[];const Original=Worker;
  window.Worker=class extends Original{constructor(...args){super(...args);this.addEventListener('message',({data})=>{
   if(['network-status','native-ui-state','native-ui-assets','error','display-size','render-size','stats'].includes(data.type)){
    window.__blackMessages.push(data);if(window.__blackMessages.length>2000)window.__blackMessages.shift();
   }
  });}};
 });
 const target=new URL(url);target.searchParams.set('isoProbe',mode);
 await page.goto(target.href);await page.bringToFront();
 const gpu=await page.evaluate(async()=>{const a=await navigator.gpu?.requestAdapter();return a?{...a.info.toJSON?.(),vendor:a.info.vendor,architecture:a.info.architecture,fallback:a.isFallbackAdapter}:null;});
 record('gpu',gpu);if(!gpu||gpu.fallback||/swiftshader|llvmpipe/i.test(JSON.stringify(gpu)))throw new Error('Hardware WebGPU required');
 if(mode==='direct')await page.locator('#iso').setInputFiles(iso);
 await wait(page,()=>document.querySelector('#runtime').textContent.includes('BLACK em execução'),180000);
 await page.locator('#screen').focus();await page.keyboard.press('F10');
 await wait(page,()=>document.querySelector('#online').dataset.uiBlocked==='true');
 await page.waitForTimeout(300);
 // ImGui window at (8,8), default desktop font, first input beneath heading.
 await page.locator('#screen').click({position:{x:120,y:85}});
 await wait(page,()=>document.querySelector('#online').dataset.textEntry==='true');
 await page.keyboard.press('Control+a');await page.keyboard.type(name);
 await page.keyboard.press('Tab');await page.keyboard.press('Control+a');
 await page.keyboard.type(process.env.BLACK_PROBE_BRIDGE||'ws://127.0.0.1:8765/black');
 await page.keyboard.press('Tab');await page.keyboard.press('Tab');await page.keyboard.press('Enter');
 await wait(page,()=>window.__blackMessages.findLast(m=>m.type==='network-status')?.connected,15000);
 record('joined',await latest(page));
 return page;
}
async function equip(page,name){
 await page.bringToFront();
 await wait(page,()=>{const m=window.__blackMessages.findLast(m=>m.type==='network-status');return m?.generation>0;},90000);
 await wait(page,()=>document.querySelector('#online').dataset.arsenal==='true');
 await page.waitForTimeout(300);
 await page.screenshot({path:output+'-'+name+'-arsenal.png'});
 const box=await page.locator('#screen').boundingBox();
 // First rifle card in the existing native three-column arsenal.
 const left=(box.width-Math.min(1000,box.width-32))/2,top=(box.height-Math.min(580,box.height-32))/2;
 await page.locator('#screen').click({position:{x:left+790,y:top+150}});
 await page.waitForTimeout(1500);
 if(!rifles.has(page)){
  await page.screenshot({path:output+'-'+name+'-after-selection.png'});
  throw new Error('Native rifle equip was not confirmed after clicking its card');
 }
 await wait(page,()=>document.querySelector('#online').dataset.arsenal==='false',20000);
 record('equipped',await latest(page));

}

try{
 const first=await createClient('Native-WebGPU-A');
 const peer=process.env.BLACK_PROBE_PEER==='0'?null:await createClient('Native-WebGPU-B');
 if(peer){
  await wait(first,()=>window.__blackMessages.findLast(m=>m.type==='network-status')?.matchPhase===2,90000);
  await first.waitForTimeout(500); // Let the native round-start armory reset arrive.
  // Open both native armories before the server's five-second buy window ends.
  for(const page of pages){await page.bringToFront();await page.locator('#screen').focus();await page.keyboard.press('b');}
  for(let i=0;i<pages.length;i++)await equip(pages[i],'client-'+i);
  for(const page of pages){await wait(page,()=>window.__blackMessages.findLast(m=>m.type==='network-status')?.canPlay,90000);record('playable',await latest(page));}
 }
 await first.bringToFront();await first.locator('#screen').focus();await first.keyboard.press('t');
 await wait(first,()=>document.querySelector('#online').dataset.textEntry==='true');
 await first.keyboard.type('native-imgui-webgpu-test');await first.keyboard.press('Enter');
 for(const page of pages)await wait(page,()=>window.__blackMessages.findLast(m=>m.type==='network-status')?.chat.some(m=>m.message.includes('native-imgui-webgpu-test')),10000);
 record('native-chat','message reached every client through original protocol');
 await first.keyboard.down('Tab');await first.waitForTimeout(300);await first.screenshot({path:output+'-scoreboard.png'});await first.keyboard.up('Tab');
 await first.keyboard.press('F10');await wait(first,()=>document.querySelector('#online').dataset.uiBlocked==='true');
 await first.locator('#fullscreen').click();await wait(first,()=>document.fullscreenElement?.id==='game-display');
 await first.waitForTimeout(1000);await first.screenshot({path:output+'-f10-fullscreen.png'});
 await first.evaluate(()=>document.exitFullscreen());await first.keyboard.press('F10');
 for(const size of [{width:1440,height:900},{width:900,height:1200},{width:1280,height:720}]){
  await first.setViewportSize(size);await first.waitForTimeout(1500);
  const result=await first.evaluate(()=>{const box=document.querySelector('#screen').getBoundingClientRect();return {w:box.width,h:box.height,dpr:devicePixelRatio,display:window.__blackMessages.findLast(m=>m.type==='display-size'),render:window.__blackMessages.findLast(m=>m.type==='render-size')};});
  record('resize',result);
  if(result.display.width!==Math.round(result.w*result.dpr)||result.display.height!==Math.round(result.h*result.dpr))throw new Error('Canvas backing size mismatch');
  await first.screenshot({path:output+'-resize-'+size.width+'.png'});
 }
 const observed=await first.evaluate(()=>window.__blackMessages.filter(m=>m.type==='error'));
 if(errors.length||observed.length)throw new Error(JSON.stringify({errors,observed}));
 if(await first.locator('#arsenal,#chat-form,#online-panel,#match-hud').count())throw new Error('Duplicated HTML game interface remains');
 record('passed','native ImGui join, weapon selection, chat, scoreboard, fullscreen and resize');console.log('Native ImGui integration passed.');
}catch(error){
 for(let i=0;i<pages.length;i++){try{await pages[i].screenshot({path:output+'-failure-'+i+'.png'});record('failure-state',await latest(pages[i]));}catch{}}
 throw error;
}finally{await browser.close();await new Promise(resolve=>log.end(resolve));}
