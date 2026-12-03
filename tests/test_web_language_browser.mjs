import assert from 'node:assert/strict';
const {chromium}=await import(process.env.BLACK_PLAYWRIGHT_MODULE||'playwright');
const browser=await chromium.launch({executablePath:process.env.BLACK_CHROME||'/usr/bin/google-chrome',headless:true});
const root=process.env.BLACK_WEB_URL||'http://localhost:8086/';
try{
 for(const [locale,label,language] of [['en-US','Play online','en'],['pt-BR','Jogar online','pt-BR'],['de-DE','Play online','en']]){
  const context=await browser.newContext({locale,viewport:{width:390,height:844}}),page=await context.newPage();
  const errors=[];page.on('pageerror',e=>errors.push(e.message));
  await page.goto(root);await page.waitForFunction(lang=>document.documentElement.lang===lang,language);
  assert.equal(await page.locator('#play-online').textContent(),label);
  await page.evaluate(()=>document.querySelector('#connection-status').textContent='Conectando ao servidor…');
  await page.waitForFunction(text=>document.querySelector('#connection-status').textContent===text,language==='en'?'Connecting to the server…':'Conectando ao servidor…');
  await page.selectOption('#site-language','pt-BR');await page.waitForFunction(()=>document.querySelector('#play-online').textContent==='Jogar online');
  await page.reload();await page.waitForFunction(()=>document.documentElement.lang==='pt-BR');
  assert.equal(await page.locator('#site-language').inputValue(),'pt-BR');
  await page.selectOption('#site-language','en');await page.waitForFunction(()=>document.querySelector('#play-online').textContent==='Play online');
  assert.equal(await page.locator('#audio-open').getAttribute('title'),'Match volume and music');
  assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),'Mobile page overflows horizontally');
  assert.deepEqual(errors,[]);await context.close();
 }
 const context=await browser.newContext({locale:'en-US'}),page=await context.newPage();
 await page.addInitScript(()=>{Storage.prototype.getItem=()=>{throw new DOMException('Blocked','SecurityError');};Storage.prototype.setItem=()=>{throw new DOMException('Blocked','SecurityError');};});
 await page.goto(root);await page.waitForFunction(()=>document.querySelector('#play-online').textContent==='Play online');
 await page.selectOption('#site-language','pt-BR');await page.waitForFunction(()=>document.documentElement.lang==='pt-BR');await context.close();
 console.log('Language: browser preferences, English fallback, live status, manual switching, persistence, mobile width and blocked storage passed.');
}finally{await browser.close();}
