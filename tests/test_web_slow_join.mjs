// A late joiner on a slow link and a cold disc cache must get into a running
// match instead of being dropped while it reads the level (v0.5 launch bug).
// The client can recover from a drop without noticing it, so the verdict is
// the server's log: no "timed out: SlowQA" line, and "SlowQA joined the game".
import {mkdir,writeFile} from 'node:fs/promises';
import {execFileSync} from 'node:child_process';
const {chromium}=await import(process.env.BLACK_PLAYWRIGHT_MODULE||'playwright');
const root=process.env.BLACK_WEB_URL,bridge=process.env.BLACK_PROBE_BRIDGE;
if(!root||!bridge)throw new Error('Set BLACK_WEB_URL and BLACK_PROBE_BRIDGE');
const kbps=Number(process.env.BLACK_SLOW_KBPS||8000),cpu=Number(process.env.BLACK_SLOW_CPU||6),output=process.env.BLACK_REVIEW_OUT||'/tmp/black-slow-join';
await mkdir(output,{recursive:true});
const browser=await chromium.launch({executablePath:process.env.BLACK_CHROME||'/usr/bin/google-chrome',headless:false,args:['--enable-unsafe-webgpu','--use-angle=vulkan','--enable-features=Vulkan','--disable-vulkan-surface','--ignore-gpu-blocklist','--autoplay-policy=no-user-gesture-required']});
const freezeMs=Number(process.env.BLACK_FREEZE_MS||25000);
const report={freezeMs,kbps,cpu,result:'running'},pages=[];
const window_state=s=>s&&{phase:s.phase,matchPhase:s.matchPhase,canPlay:s.canPlay};
let slowBrowser=null;const slowProfile=`${output}/slow-profile-${process.pid}`;
// Freezes the slow browser's renderers: the game worker stops sending, as a
// browser does while it reads a level on a slow machine.
function renderers(owner){
 const rows=execFileSync('ps',['-eo','pid=,ppid=,args='],{encoding:'utf8'}).trim().split('\n').map(l=>l.trim().match(/^(\d+)\s+(\d+)\s+(.*)$/)).filter(Boolean);
 const tree=new Set(rows.filter(([,,,args])=>args.includes(owner)&&!args.includes('--type=')).map(([,pid])=>pid));let grew=true;
 while(grew){grew=false;for(const [,pid,ppid] of rows)if(tree.has(ppid)&&!tree.has(pid)){tree.add(pid);grew=true;}}
 return rows.filter(([,pid,,args])=>tree.has(pid)&&args.includes('--type=renderer')).map(([,pid])=>pid);
}
async function client(name,slow){
 // Separate contexts: the slow one starts with an empty OPFS disc cache.
 const options={locale:'pt-BR',viewport:{width:1280,height:800}};
 const context=slow===true?await chromium.launchPersistentContext(slowProfile,{...options,executablePath:process.env.BLACK_CHROME||'/usr/bin/google-chrome',headless:false,args:['--enable-unsafe-webgpu','--use-angle=vulkan','--enable-features=Vulkan','--disable-vulkan-surface','--ignore-gpu-blocklist','--autoplay-policy=no-user-gesture-required']}):await browser.newContext(options);
 if(slow===true)slowBrowser=context;const page=await context.newPage();pages.push(page);
  await page.addInitScript(({address,name})=>{
  localStorage.setItem('black-language','pt-BR');localStorage.setItem('black-online',JSON.stringify({address,name}));window.__states=[];
  const Original=Worker;window.Worker=class extends Original{constructor(...args){super(...args);window.__w=this;this.addEventListener('message',({data})=>{if(data.type==='network-status')window.__states.push({...data,time:Date.now()});});}};
 },{address:bridge,name});
 const started=Date.now();
 await page.goto(root);await page.locator('#play-online').click();
 await page.waitForFunction(()=>document.body.classList.contains('game-running'),null,{timeout:600000});
 await page.waitForFunction(()=>document.querySelector('#online').dataset.uiBlocked==='true');
 // Slow only from the click on: a weaker machine on a slower link reading the level.
 if(slow===true){const cdp=await context.newCDPSession(page);await cdp.send('Network.enable');await cdp.send('Network.emulateNetworkConditions',{offline:false,latency:80,downloadThroughput:kbps*1000/8,uploadThroughput:2_000_000/8});await cdp.send('Emulation.setCPUThrottlingRate',{rate:cpu});}
 const joinAt=Date.now();
 await page.evaluate(({address,name})=>{window.__w.postMessage({type:'network-panel',open:false});window.__w.postMessage({type:'network-join',address,name,password:''});},{address:bridge,name});
 // Frozen once connected, before the level is up: the server sees a joined
 // client that stays silent while it loads.
 if(slow===true&&freezeMs>0){await page.waitForFunction(()=>window.__states.at(-1)?.connected===true,null,{timeout:60000,polling:20});report.frozenAt=window_state(await page.evaluate(()=>window.__states.at(-1)));const pids=renderers(slowProfile);report.frozen=pids.length;execFileSync('kill',['-STOP',...pids]);await new Promise(r=>setTimeout(r,freezeMs));execFileSync('kill',['-CONT',...pids]);report.frozenIndex=await page.evaluate(()=>window.__states.length);}
 // Alone, a TDM match does not start: the first client only needs to be in.
 await page.waitForFunction(alone=>{const s=window.__states.at(-1);return s?.connected&&(alone||(s.phase===3&&s.canPlay&&s.matchPhase===2));},slow==='alone',{timeout:180000});
 return {page,bootMs:joinAt-started,joinMs:Date.now()-joinAt};
}
try{
 // Two fast players start the match; the slow one joins it while it runs.
 const a=await client('FastQA1','alone'),a2=await client('FastQA2',false);report.fast={bootMs:a2.bootMs,joinMs:a2.joinMs};
 await a.page.waitForFunction(()=>{const s=window.__states.at(-1);return s?.phase===3&&s.matchPhase===2;},null,{timeout:60000});
 const b=await client('SlowQA',true);report.slow={bootMs:b.bootMs,joinMs:b.joinMs};
 // Still in after the level is up: not dropped right after loading either.
 await new Promise(r=>setTimeout(r,20000));
 const s=await b.page.evaluate(()=>window.__states.at(-1));
 if(!s?.connected||!s.canPlay)throw new Error('slow client dropped after joining');
 report.result='passed';
}catch(error){report.result='failed';report.last=await Promise.all(pages.map(p=>p.evaluate(()=>{const s=window.__states.at(-1);return s&&{connected:s.connected,phase:s.phase,matchPhase:s.matchPhase,canPlay:s.canPlay,mapId:s.mapId,count:window.__states.length};}).catch(e=>String(e))));report.error=String(error.stack||error);throw error;}
finally{await writeFile(`${output}/slow-join.json`,JSON.stringify(report,null,2));console.log(JSON.stringify(report));await browser.close();if(slowBrowser)await slowBrowser.close();}
