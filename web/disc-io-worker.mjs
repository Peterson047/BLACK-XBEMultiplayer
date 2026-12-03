import {createDiscReader} from './remote-disc.mjs';
let read,state,bytes;
self.onmessage=async({data})=>{
  if(data.type==='init'){
    try{state=new Int32Array(data.shared,0,4);bytes=new Uint8Array(data.shared,16);
      read=await createDiscReader(data.descriptor,{onProgress:details=>self.postMessage({type:'disc-stream',...details})});self.postMessage({type:'ready'});
    }catch(error){self.postMessage({type:'error',message:error.message});}return;
  }
  if(data.type==='read'){
    try{const result=await read(data.offset,data.length);bytes.set(result);Atomics.store(state,1,result.length);Atomics.store(state,0,1);}
    catch(error){const message=new TextEncoder().encode(error.message).subarray(0,bytes.length);bytes.set(message);Atomics.store(state,1,message.length);Atomics.store(state,0,-1);}
    Atomics.notify(state,0,1);
  }
};
