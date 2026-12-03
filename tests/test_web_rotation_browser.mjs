import assert from 'node:assert/strict';
import {mkdir,writeFile,createWriteStream} from 'node:fs';
import {promisify} from 'node:util';
const {chromium}=await import(process.env.BLACK_PLAYWRIGHT_MODULE||'playwright');
const root=process.env.BLACK_WEB_URL,bridge=process.env.BLACK_PROBE_BRIDGE;
if(!root||!bridge)throw new Error('Set BLACK_WEB_URL and BLACK_PROBE_BRIDGE to the isolated acceptance server');
const output=process.env.BLACK_REVIEW_OUT||'/tmp/black-rotation-review';await promisify(mkdir)(output,{recursive:true});
const events=createWriteStream(`${output}/events.jsonl`),report={result:'running',scope:'two browser clients, actual F6, alternating two maps, timeout fallback',rounds:[]};
const browser=await chromium.launch({executablePath:process.env.BLACK_CHROME||'/usr/bin/google-chrome',headless:false,args:['--enable-unsafe-webgpu','--use-angle=vulkan','--enable-features=Vulkan','--disable-vulkan-surface','--ignore-gpu-blocklist','--autoplay-policy=no-user-gesture-required']});
const context=await browser.newContext({locale:'pt-BR',viewport:{width:1280,height:800}});const pages=[];
const latest=page=>page.evaluate(()=>window.__states.at(-1));
async function client(name){
 const page=await context.newPage();pages.push(page);
 page.on('console',m=>events.write(JSON.stringify({name,kind:'console',text:m.text()})+'\n'));
 page.on('pageerror',e=>events.write(JSON.stringify({name,kind:'error',text:e.message})+'\n'));
 await page.addInitScript(({address,name})=>{
  localStorage.setItem('black-language','pt-BR');localStorage.setItem('black-online',JSON.stringify({address,name}));window.__states=[];
  const Original=Worker;window.Worker=class extends Original{constructor(...args){super(...args);window.__w=this;this.addEventListener('message',({data})=>{if(data.type==='network-status')window.__states.push({...data,time:Date.now()});});}};
 },{address:bridge,name});
 await page.goto(root);await page.locator('#play-online').click();
 await page.waitForFunction(()=>document.body.classList.contains('game-running'),null,{timeout:240000});
 await page.waitForFunction(()=>document.querySelector('#online').dataset.uiBlocked==='true');
 await page.evaluate(({address,name})=>{window.__w.postMessage({type:'network-panel',open:false});window.__w.postMessage({type:'network-join',address,name,password:''});},{address:bridge,name});
 await page.waitForFunction(()=>window.__states.at(-1)?.connected,null,{timeout:30000});return page;
}
async function playing(expectedMap,afterEpoch=-1){
 await Promise.all(pages.map(page=>page.waitForFunction(({expectedMap,afterEpoch})=>{const s=window.__states.at(-1);return s?.connected&&s.canPlay&&s.matchPhase===2&&s.mapId===expectedMap&&s.epoch>afterEpoch;},{expectedMap,afterEpoch},{timeout:180000})));
 const states=await Promise.all(pages.map(latest));assert.equal(states[0].epoch,states[1].epoch);for(const state of states){assert.deepEqual(state.scores,[0,0]);assert.equal(state.players.length,2);assert.ok(state.localHealth>0);}
 events.write(JSON.stringify({kind:'playing',states})+'\n');return states[0];
}
async function finished(){
 await Promise.all(pages.map(page=>page.waitForFunction(()=>window.__states.at(-1)?.matchPhase===3,null,{timeout:120000})));
 const states=await Promise.all(pages.map(latest));assert.equal(states[0].matchEnd,states[1].matchEnd);assert.deepEqual(states[0].scores,states[1].scores);return states[0];
}
try{
 const a=await client('ReleaseQA1'),b=await client('ReleaseQA2');
 const first=await playing(1);const end1=await finished();
 await a.bringToFront();await a.locator('#screen').focus();await a.keyboard.press('F6');
 report.rounds.push({map:first.mapName,epoch:first.epoch,matchId:first.matchId,result:end1.matchEnd,advance:'F6'});
 const second=await playing(2,first.epoch);const end2=await finished();
 report.rounds.push({map:second.mapName,epoch:second.epoch,matchId:second.matchId,result:end2.matchEnd,advance:'timeout, no F6'});
 const third=await playing(1,second.epoch);
 report.rounds.push({map:third.mapName,epoch:third.epoch,matchId:third.matchId,verified:'returned to first map with both clients alive and zero scores'});
 await a.screenshot({path:`${output}/rotation-returned.png`});
 // Leave and reconnect after two map changes: a new peer must receive current epoch/map.
 await b.evaluate(()=>window.__w.postMessage({type:'network-leave'}));
 await b.waitForFunction(()=>window.__states.at(-1)?.connected===false);
 await b.evaluate(address=>window.__w.postMessage({type:'network-join',address,name:'ReleaseQA2-Rejoin',password:''}),bridge);
 await b.waitForFunction(epoch=>{const s=window.__states.at(-1);return s?.connected&&s.canPlay&&s.mapId===1&&s.epoch===epoch;},third.epoch,{timeout:90000});
 report.reconnect='passed';report.result='passed';console.log(JSON.stringify(report,null,2));
}catch(error){report.result='failed';report.error=String(error.stack||error);for(let i=0;i<pages.length;i++)await pages[i].screenshot({path:`${output}/failed-${i}.png`}).catch(()=>{});throw error;}
finally{await promisify(writeFile)(`${output}/acceptance.json`,JSON.stringify(report,null,2));await browser.close();await new Promise(resolve=>events.end(resolve));}
