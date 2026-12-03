// Actual browser + real ISO range server. Verifies OPFS survives a navigation.
import {pathToFileURL} from 'node:url';
import {resolve} from 'node:path';
const {chromium}=await import(pathToFileURL(resolve(process.env.BLACK_PLAYWRIGHT_MODULE)).href);
const browser=await chromium.launch({executablePath:process.env.BLACK_CHROME,headless:false});
try{
 const page=await browser.newPage();let reads=0,received=0;
 page.on('response',response=>{if(response.url().includes('/disc/Black.iso')&&response.request().method()==='GET'){if(response.status()!==206)throw new Error('Non-range ISO response');++reads;received+=Number(response.headers()['content-length']);}});
 const url=process.argv[2]||'http://localhost:8104/?isoProbe=cache';await page.goto(url);
 const inspect=()=>page.evaluate(async()=>{
  const {loadRemoteDisc}=await import('./remote-disc.mjs'),{XboxDisc}=await import('./disc.mjs');
  const file=await loadRemoteDisc('/disc/Black.iso'),disc=await new XboxDisc(file).open(),{xbe}=await disc.inspectBlack();
  const bytes=await disc.read(xbe.offset,xbe.size);
  return {size:file.size,hash:[...new Uint8Array(await crypto.subtle.digest('SHA-1',bytes))].map(x=>x.toString(16).padStart(2,'0')).join('')};
 });
 const first=await inspect(),initialReads=reads;
 if(!initialReads||received>=first.size)throw new Error('Expected a partial ISO read');
 await page.reload();const second=await inspect();
 if(first.hash!==second.hash||reads!==initialReads)throw new Error('Persistent cache did not serve identical data without GET requests');
 console.log(JSON.stringify({firstReadRequests:initialReads,bytesReceived:received,discBytes:first.size,reloadGetRequests:reads-initialReads,xbeSha1:second.hash}));
}finally{await browser.close();}
