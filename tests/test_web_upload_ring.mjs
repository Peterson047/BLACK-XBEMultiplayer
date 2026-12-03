// Actual Wasm64 ring -> WebGPU copy -> mapped readback, in a fresh browser.
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const {chromium}=await import(process.env.BLACK_PLAYWRIGHT_MODULE?pathToFileURL(process.env.BLACK_PLAYWRIGHT_MODULE).href:'playwright');
const browser=await chromium.launch({headless:false,executablePath:process.env.BLACK_CHROME||undefined,args:['--enable-gpu','--enable-unsafe-webgpu']});
try {
 const page=await browser.newPage();await page.goto(process.argv[2]);
 await page.waitForFunction(()=>window.ringResult&&window.ringResult.status!=='pending');
 const result=await page.evaluate(()=>window.ringResult);assert.equal(result.status,'passed',result.message);
 console.log('Actual Wasm64/WebGPU upload ring: identical reuse, changed data isolation, separate domains, chunk growth, slot invalidation and mapped GPU bytes passed.');
} finally {await browser.close();}
