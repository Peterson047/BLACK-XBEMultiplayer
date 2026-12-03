// Browser component test only: real DOM events, no guest/game rendering claimed.
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const {chromium}=await import(process.env.BLACK_PLAYWRIGHT_MODULE?pathToFileURL(process.env.BLACK_PLAYWRIGHT_MODULE).href:'playwright');
const browser=await chromium.launch({headless:true,executablePath:process.env.BLACK_CHROME||undefined});
try {
 const page=await browser.newPage();await page.goto(process.argv[2]);await page.waitForFunction(()=>window.ready);
 const last=()=>page.evaluate(()=>window.reports.filter(p=>p.type==='pad').at(-1));
 await page.keyboard.down('w');assert.equal((await last()).ly,32767);
 await page.keyboard.down('s');assert.equal((await last()).ly,0);
 await page.keyboard.up('s');assert.equal((await last()).ly,32767);
 await page.keyboard.up('w');assert.equal((await last()).ly,0);
 await page.keyboard.down('r');await page.keyboard.down('z');assert.equal((await last()).analog[0],255);assert.equal((await last()).analog[3],255);
 await page.keyboard.up('z');assert.equal((await last()).analog[0],255);await page.keyboard.up('r');
 await page.evaluate(()=>window.controls.setPlay(true));
 await page.locator('canvas').click();await page.waitForFunction(()=>document.pointerLockElement===document.querySelector('canvas'));
 await page.mouse.move(350,250);await page.waitForTimeout(40);
 assert.ok(await page.evaluate(()=>window.reports.some(p=>p.type==='mouse'&&(p.dx||p.dy))));
 await page.mouse.down();assert.equal((await last()).analog[7],255);await page.mouse.up();assert.equal((await last()).analog[7],0);
 await page.mouse.down({button:'right'});assert.ok((await last()).buttons&128);await page.mouse.up({button:'right'});assert.equal((await last()).buttons&128,0);
 await page.evaluate(()=>{window.unlockReportStart=window.reports.length;document.exitPointerLock();});
 await page.waitForFunction(()=>!document.pointerLockElement&&window.reports.slice(window.unlockReportStart).some(p=>p.type==='pad'&&(p.buttons&16)));
 await page.waitForFunction(()=>!(window.reports.filter(p=>p.type==='pad').at(-1).buttons&16));
 await page.keyboard.down('w');await page.evaluate(()=>window.dispatchEvent(new Event('blur')));assert.equal((await last()).ly,0);
 await page.evaluate(()=>window.controls.dispose());
 console.log('Browser input component: opposing keys, distinct native actions, pointer lock, relative motion, fire/aim release and blur reset passed.');
} finally {await browser.close();}
