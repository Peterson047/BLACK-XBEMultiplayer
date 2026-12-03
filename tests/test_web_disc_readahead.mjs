// The remote ISO's read-ahead (web/remote-disc.mjs), with a fake fetch and no OPFS.
// Run: node tests/test_web_disc_readahead.mjs ../web/remote-disc.mjs
// read-ahead check with a fake fetch and no OPFS: reading block 0 starts 1..4, reading 1 is then a hit
const N=1024*1024,size=20*N,fetched=[];
Object.defineProperty(globalThis,'navigator',{value:{storage:{getDirectory:async()=>{throw new Error('no opfs');}}},configurable:true});
globalThis.fetch=async(url,{headers})=>{const [a,b]=headers.Range.slice(6).split('-').map(Number);fetched.push(a/N);
  return {status:206,headers:{get:h=>h==='content-range'?`bytes ${a}-${b}/${size}`:h==='etag'?'"t"':null},arrayBuffer:async()=>new ArrayBuffer(b-a+1),body:null};};
const {createDiscReader}=await import(process.argv[2]||'../web/remote-disc.mjs');
const read=await createDiscReader({url:'x',size,tag:'"t"'});
await read(0,10);await new Promise(r=>setTimeout(r,20));
const after0=[...fetched];await read(N,10);await new Promise(r=>setTimeout(r,20));
console.log('after block 0:',after0.join(','),'| after block 1:',fetched.join(','));
if(!(after0.includes(1)&&after0.length>=5&&fetched.filter(i=>i===1).length===1))process.exit(1);
console.log('read-ahead ok');
