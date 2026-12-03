import {buildCoopAuthFrame} from './identity.mjs';
// The campaign co-op's relay (server/web_bridge.py, ./coop beside this page): a browser cannot open a UDP port, so
// a co-op room is a relay room. The host's page creates it and gets a code; a joining page names the code.
// Binary frames carry one game datagram after a 4-byte little-endian peer id (the target's going out, the
// sender's coming in); text frames are the relay's JSON words. The game's side is src/game/seamless/coop_relay.cpp.
const heapU8=runtime=>runtime.wasmMemory?new Uint8Array(runtime.wasmMemory.buffer):runtime.HEAPU8;

export function relayURL(base=globalThis.location?.href){
  const url=new URL('./coop',base);url.protocol=url.protocol==='https:'?'wss:':'ws:';url.search='';url.hash='';
  return url;
}

export function createCoopRelay(runtime,notify=()=>{}){
  let socket=null;
  const event=(kind,peer,text)=>{
    const bytes=new TextEncoder().encode(String(text||'').slice(0,200)+'\0'),pointer=runtime._malloc(bytes.length);
    if(!pointer)return;
    try{heapU8(runtime).set(bytes,pointer);runtime._black_web_coop_event(kind,peer>>>0,pointer);}finally{runtime._free(pointer);}
  };
  return {
    open(host,room,build,{joinTicket='',visibility='private'}={}){
      this.close();
      const url=relayURL();
      if(!joinTicket){
        url.searchParams.set('role',host?'host':'join');url.searchParams.set('build',build);
        if(!host)url.searchParams.set('room',String(room||'').trim().toUpperCase());
      }
      const current=new WebSocket(url.href,'black-coop-v1');socket=current;current.binaryType='arraybuffer';
      current.onopen=()=>{
        if(socket!==current||!joinTicket)return;
        current.send(buildCoopAuthFrame({ticket:joinTicket,build,visibility}));
      };
      current.onmessage=({data})=>{
        if(socket!==current)return;
        if(typeof data==='string'){
          let word;try{word=JSON.parse(data);}catch{return;}
          if(word.type==='room'){event(1,word.peer,word.room);notify({state:'coop-room',room:word.room,host});}
          else if(word.type==='peer')event(word.event==='join'?2:3,word.peer,'');
          else if(word.type==='error'){event(4,0,word.message);notify({state:'coop-error',message:word.message});}
          return;
        }
        if(!(data instanceof ArrayBuffer)||data.byteLength<16||data.byteLength>2052)return;
        const bytes=new Uint8Array(data),pointer=runtime._malloc(bytes.length);if(!pointer)return;
        try{heapU8(runtime).set(bytes,pointer);runtime._black_web_coop_receive(pointer,bytes.length);}finally{runtime._free(pointer);}
      };
      current.onclose=({code,reason})=>{if(socket!==current)return;socket=null;event(4,0,reason||'The co-op relay closed the room.');notify({state:'coop-closed',code});};
      current.onerror=()=>{if(socket===current)notify({state:'coop-error',message:'The co-op relay could not be reached.'});};
      return true;
    },
    send(bytes){if(socket?.readyState!==WebSocket.OPEN||socket.bufferedAmount+bytes.byteLength>262144)return false;socket.send(bytes);return true;},
    close(){const old=socket;socket=null;old?.close(1000,'left');}
  };
}
