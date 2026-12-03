// Uses a fresh browser profile; never attaches to an existing user session.
import {createWriteStream} from 'node:fs';
import {resolve} from 'node:path';
import {pathToFileURL} from 'node:url';
const [mode, url, iso, output] = process.argv.slice(2);
if(process.env.BLACK_PROBE_DEBUG==='1')process.env.DEBUG=[process.env.DEBUG,'pw:browser'].filter(Boolean).join(',');
if (!['direct','cached','remote'].includes(mode) || !url || !iso || !output)
  throw new Error('Usage: node tests/probe_browser_iso.mjs direct|cached http://localhost:8090/ /path/game.iso /path/output-prefix');
// Online acceptance now exercises the native ImGui UI; no DOM game menus exist.
if(process.env.BLACK_PROBE_BRIDGE){await import('./probe_native_web_ui.mjs');process.exit(0);}
const {chromium} = await import(process.env.BLACK_PLAYWRIGHT_MODULE
  ? pathToFileURL(resolve(process.env.BLACK_PLAYWRIGHT_MODULE)).href : 'playwright');
const log = createWriteStream(output+'.jsonl');
const record = (kind,value) => log.write(JSON.stringify({time:new Date().toISOString(),kind,value})+'\n');
const browser = await chromium.launch({executablePath:process.env.BLACK_CHROME || undefined,
  headless:false,args:['--enable-gpu','--enable-unsafe-webgpu']});
try {
  const page = await browser.newPage();
  const ranges=[];
  page.on('response',response=>{
    if(response.url().includes('/disc/Black.iso'))ranges.push({method:response.request().method(),status:response.status(),range:response.request().headers()['range']||null,length:Number(response.headers()['content-length']||0)});
  });
  let peer;
  let nativeShots=0;
  page.on('crash',()=>record('page-crash','Renderer crashed'));
  browser.on('disconnected',()=>record('browser-disconnected','Browser connection closed'));
  page.on('console', message => {
    const text=message.text();record('console',text);
    if(text.includes('pvp: fire side=guest'))++nativeShots;
  });
  page.on('pageerror', error => record('pageerror',String(error.stack||error)));
  const target = new URL(url); target.searchParams.set('isoProbe',mode);
  await page.goto(target.href);
  await page.bringToFront();
  const gpu = await page.evaluate(async()=>{
    const adapter=await navigator.gpu?.requestAdapter({powerPreference:'high-performance'});
    return adapter?{vendor:adapter.info.vendor,architecture:adapter.info.architecture,
      description:adapter.info.description,fallback:adapter.isFallbackAdapter}:null;
  });
  record('gpu',gpu);
  if(!gpu || gpu.fallback || /google|swiftshader|llvmpipe/i.test(JSON.stringify(gpu)))
    throw new Error('Hardware WebGPU adapter required for this comparison');
  if(mode!=='remote')await page.locator('#iso').setInputFiles(iso);
  else await page.waitForFunction(()=>!document.querySelector('#screen').hidden,null,{timeout:600000});
  const canvas = page.locator('#screen');
  await canvas.waitFor({state: 'visible'});
  await canvas.click();
  await page.evaluate(() => {
    window.focus();
    const c = document.querySelector('#screen');
    if (c) { c.tabIndex = 0; c.focus(); }
  });
  if(process.env.BLACK_PROBE_BRIDGE){
    await page.waitForFunction(()=>!document.querySelector('#online fieldset').disabled,null,{timeout:120000});
    await page.keyboard.press('F10');
    await page.locator('#online-panel').waitFor({state:'visible'});
    await page.locator('[name=bridge]').fill(process.env.BLACK_PROBE_BRIDGE);
    await page.locator('[name=player]').fill('WebGPU-Integration');
    await page.locator('#online-connect button').click();
    record('network-join-requested',process.env.BLACK_PROBE_BRIDGE);
    await page.locator('#screen').click();
    await page.locator('#screen').focus();
    if(process.env.BLACK_PROBE_PEER==='1'){
      peer=await browser.newPage();
      peer.on('console',message=>record('peer-console',message.text()));
      peer.on('pageerror',error=>record('peer-pageerror',String(error.stack||error)));
      await peer.goto(target.href);
      await peer.bringToFront();
      await peer.locator('#iso').setInputFiles(iso);
      record('peer-iso-selected',await peer.locator('#iso').evaluate(e=>({files:e.files.length,status:document.querySelector('#runtime').textContent})));
      await peer.waitForFunction(()=>!document.querySelector('#online fieldset').disabled,null,{timeout:120000});
      await peer.keyboard.press('F10');
      await peer.locator('[name=bridge]').fill(process.env.BLACK_PROBE_BRIDGE);
      await peer.locator('[name=player]').fill('WebGPU-Peer');
      await peer.locator('#online-connect button').click();
      await page.bringToFront();
    }
  }
  const steps = Number(process.env.BLACK_PROBE_STEPS || 65);
  const armoryRequested=new WeakSet();
  for(let i=0;i<steps;i++) {
    const key = process.env.BLACK_PROBE_BRIDGE&&i>=3?null:'Enter';
    await page.waitForTimeout(1000);
    if(key)await page.keyboard.down(key);
    await page.waitForTimeout(500);
    if(key)await page.keyboard.up(key);
    if(i%5===0){record('state',await page.locator('#stats').textContent());
      if(process.env.BLACK_PROBE_BRIDGE)record('network-state',await page.locator('#online').innerText());
    }
    if(process.env.BLACK_PROBE_BRIDGE)for(const client of [page,peer].filter(Boolean)){
      if(process.env.BLACK_PROBE_WEAPON&&!armoryRequested.has(client)&&await client.locator('#online').getAttribute('data-match-phase')==='2'){
        await client.bringToFront();await client.locator('#screen').focus();await client.keyboard.press('b');armoryRequested.add(client);
      }
      if(await client.locator('#arsenal').isVisible()){
        const equip=client.locator('#arsenal button');
        if(await equip.isEnabled()){
          if(process.env.BLACK_PROBE_WEAPON)await client.locator('#arsenal select').selectOption(process.env.BLACK_PROBE_WEAPON);
          await equip.click();record(client===page?'loadout-select':'peer-loadout-select',process.env.BLACK_PROBE_WEAPON||'native catalogue default');
          await page.bringToFront();
        }
      }
    }
    const status=await page.locator('#runtime').textContent();
    if(status.startsWith('Erro:'))throw new Error(status);
  }
  if(process.env.BLACK_PROBE_BRIDGE){
    const online=await page.locator('#online [role=status]').textContent();
    record('network-final',online);
    if(!online.startsWith('Conectado'))throw new Error(`Native join not confirmed: ${online}`);
    if(process.env.BLACK_PROBE_PEER==='1'){
      for(const client of [page,peer]){
        const state=await client.locator('#online').evaluate(e=>({...e.dataset}));
        record('native-play-state',state);
        if(state.canPlay!=='true'||Number(state.generation)<=0)
          throw new Error(`Native playable spawn not confirmed: ${JSON.stringify(state)}`);
      }
    }
    await page.bringToFront();
    if(await page.locator('#online-panel').isHidden())await page.keyboard.press('F10');
    await page.locator('#online-panel').waitFor({state:'visible'});
    await page.locator('#fullscreen').click();
    await page.waitForFunction(()=>document.fullscreenElement?.id==='game-display');
    await page.locator('#online-panel').waitFor({state:'visible'});
    if(!await page.locator('#online-panel').evaluate(e=>document.fullscreenElement.contains(e)))throw new Error('F10 panel outside fullscreen');
    await page.screenshot({path:output+'-f10.png'});
    await page.keyboard.press('F10');
    await page.locator('#screen').focus();await page.keyboard.press('t');
    await page.locator('#chat-form').waitFor({state:'visible',timeout:10000});
    await page.locator('#chat-form input').fill('browser-native-integration');
    await page.keyboard.press('Enter');await page.waitForTimeout(1000);
    if(!await page.locator('#chat-messages').innerText().then(text=>text.includes('browser-native-integration')))
      throw new Error('Native chat acceptance absent');
    if(peer&&!await peer.locator('#chat-messages').innerText().then(text=>text.includes('browser-native-integration')))
      throw new Error('Native chat did not reach second browser');
    record('fullscreen-interface','F10 panel, T chat and native cross-client message passed');
    await page.keyboard.press('F10');
    await page.locator('#online-panel').waitFor({state:'visible'});
    await page.evaluate(()=>document.exitFullscreen());
    await page.keyboard.press('F10');
    await page.waitForTimeout(500);
  }
  if(process.env.BLACK_PROBE_RESIZE==='1') {
    for(const size of [{width:1440,height:900},{width:900,height:1200},{width:1280,height:720}]) {
      await page.setViewportSize(size);await page.waitForTimeout(1500);
      const result=await page.evaluate(()=>{
        const box=document.querySelector('#game-display').getBoundingClientRect();
        return {width:box.width,height:box.height,dpr:devicePixelRatio,output:document.querySelector('#display-size').textContent,render:document.querySelector('#render-size').textContent};
      });
      record('display-resize',result);
      if(!result.output.startsWith('Saída:'))throw new Error('Native display resize not acknowledged');
      const expected=`${Math.round(result.width*result.dpr)} × ${Math.round(result.height*result.dpr)}`;
      if(!result.output.includes(expected))throw new Error(`Backing resolution mismatch: expected ${expected}, got ${result.output}`);
      const aspect=Math.max(result.width/result.height,4/3),renderW=Math.min(result.width,result.height*aspect)*result.dpr,renderH=renderW/aspect;
      const expectedRender=`${Math.round(renderW)} × ${Math.round(renderH)}`;
      if(process.env.BLACK_PROBE_BRIDGE&&!result.render.includes(expectedRender))throw new Error(`Internal render resolution mismatch: expected ${expectedRender}, got ${result.render}`);
      await page.screenshot({path:output+`-resize-${size.width}.png`,fullPage:true});
    }
  }
  if(process.env.BLACK_PROBE_RESIZE==='1') {
    if(process.env.BLACK_PROBE_BRIDGE){await page.keyboard.press('F10');await page.locator('#online-panel').waitFor({state:'visible'});}
    await page.locator('#fullscreen').click();
    await page.waitForFunction(()=>document.fullscreenElement?.id==='game-display');
    await page.waitForTimeout(1500);
    record('fullscreen',await page.locator('#game-display').evaluate(e=>({width:e.getBoundingClientRect().width,height:e.getBoundingClientRect().height,fullscreen:document.fullscreenElement===e})));
    await page.screenshot({path:output+'-fullscreen.png'});
    await page.evaluate(()=>document.exitFullscreen());await page.waitForTimeout(1500);
    if(process.env.BLACK_PROBE_BRIDGE)await page.keyboard.press('F10');
  }
  if(process.env.BLACK_PROBE_TRACE_MS) {
    const cdp=await browser.newBrowserCDPSession();
    await cdp.send('Tracing.start',{categories:'-*,disabled-by-default-v8.cpu_profiler',transferMode:'ReturnAsStream'});
    record('profile-start',{durationMs:Number(process.env.BLACK_PROBE_TRACE_MS)});
    await page.waitForTimeout(Number(process.env.BLACK_PROBE_TRACE_MS));
    const complete=new Promise(resolve=>cdp.once('Tracing.tracingComplete',resolve));
    await cdp.send('Tracing.end');const {stream}=await complete;
    const trace=createWriteStream(output+'.trace.json');
    for(;;){const chunk=await cdp.send('IO.read',{handle:stream});trace.write(chunk.base64Encoded?Buffer.from(chunk.data,'base64'):chunk.data);if(chunk.eof)break;}
    await new Promise(resolve=>trace.end(resolve));await cdp.send('IO.close',{handle:stream});
    record('profile-end',await page.locator('#stats').textContent());await cdp.detach();
  }
  if(process.env.BLACK_PROBE_INPUT==='1') {
    const canvas=page.locator('#screen');
    if(await canvas.getAttribute('data-input-mode')!=='play')
      throw new Error('Native MouseLook hook did not enter gameplay; input acceptance not reached');
    await page.screenshot({path:output+'-before-input.png',fullPage:true});
    await page.evaluate(()=>{window.inputEvents=[];for(const type of ['keydown','keyup'])window.addEventListener(type,e=>window.inputEvents.push({type,code:e.code}));document.addEventListener('pointerlockchange',()=>window.inputEvents.push({type:'lock',locked:!!document.pointerLockElement,focus:document.hasFocus()}));});
    await page.bringToFront();
    await page.waitForFunction(()=>document.hasFocus());
    await canvas.click();
    await page.waitForFunction(()=>document.pointerLockElement===document.querySelector('#screen'));
    await page.mouse.move(500,300);await page.waitForTimeout(500);
    const beforeShots=nativeShots;
    await page.mouse.down();await page.waitForTimeout(500);await page.mouse.up();
    await page.mouse.down({button:'right'});await page.waitForTimeout(500);await page.mouse.up({button:'right'});
    await page.keyboard.down('w');await page.waitForTimeout(500);await page.keyboard.up('w');
    await page.waitForTimeout(1000);
    if(process.env.BLACK_PROBE_PEER==='1'&&nativeShots===beforeShots)
      throw new Error('Mouse fire did not reach native multiplayer shot capture');
    record('input-actions',{pointerLocked:await page.evaluate(()=>!!document.pointerLockElement),
      nativeShots:nativeShots-beforeShots,
      actions:['relative mouse','fire press/release','aim press/release','forward press/release']});
    // CDP's Escape does not trigger Chrome's reserved pointer unlock. Use the
    // browser API to exercise the same real pointerlockchange path once.
    await page.evaluate(()=>document.exitPointerLock());
    await page.waitForTimeout(5000);
    record('pause',{mode:await canvas.getAttribute('data-input-mode'),events:await page.evaluate(()=>window.inputEvents),locked:await page.evaluate(()=>!!document.pointerLockElement)});

  }
  await page.screenshot({path:output+'.png',fullPage:true});
  if(mode==='remote'){
    record('disc-ranges',ranges);
    const requests=ranges.filter(item=>item.range);
    if(!requests.length||requests.some(item=>item.status!==206))throw new Error('Remote disc did not use HTTP 206 ranges');
    if(ranges.some(item=>item.method==='GET'&&(!item.range||item.status!==206)))throw new Error('Remote disc attempted a complete download');
  }
  record('final',await page.locator('body').innerText());
} catch(error) {
  let index=0;
  for(const context of browser.contexts())for(const page of context.pages()){
    if(page.isClosed())continue;
    try{await page.screenshot({path:output+`-failure-${index++}.png`,fullPage:true});record('failure-state',await page.locator('body').innerText());}catch{}
  }
  throw error;
} finally {await browser.close();log.end();}
