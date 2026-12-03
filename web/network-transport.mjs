import {buildBkauFrame,parseBkarFrame,BKAR_BYTE_LENGTH,BKAR_MAGIC} from './identity.mjs';
// Another thread may grow the shared Wasm memory; Module.HEAPU8 then still views the old, shorter buffer.
const heapU8=runtime=>runtime.wasmMemory?new Uint8Array(runtime.wasmMemory.buffer):runtime.HEAPU8;
// Browser-compatible packet transport for the unchanged 0.4.1 UDP protocol (+ optional Phase F4 BKAU/BKAR first-frame auth).
export function bridgeURL(value,base=globalThis.location?.href) {
  const url=new URL(value,base);
  if(!['ws:','wss:'].includes(url.protocol)||url.username||url.password||url.href.length>2048)
    throw new Error('Informe o endereço ws:// ou wss:// da ponte do servidor.');
  if(globalThis.location?.protocol==='https:'&&url.protocol!=='wss:')
    throw new Error('Uma página HTTPS precisa de uma ponte wss://.');
  return url.href;
}
export function createPacketTransport(runtime,address,notify=()=>{},{joinTicket=''}={}) {
  const url=bridgeURL(address);let socket=null,authed=!joinTicket,pendingQueue=[];
  return {
    open(){
      this.close();
      authed=!joinTicket;pendingQueue=[];
      try {
        const current=new WebSocket(url,'black-udp-v1');socket=current;current.binaryType='arraybuffer';
        current.onopen=()=>{
          if(socket!==current)return;
          if(joinTicket){
            try{current.send(buildBkauFrame(joinTicket));}
            catch(err){notify({state:'transport-error',message:err.message});current.close(1008,'Invalid ticket');return;}
          }else{
            notify({state:'transport-open'});
          }
        };
        current.onmessage=({data})=>{
          if(socket!==current||!(data instanceof ArrayBuffer))return;
          if(!authed&&data.byteLength===BKAR_BYTE_LENGTH&&new DataView(data).getUint32(0,true)===BKAR_MAGIC){
            const ack=parseBkarFrame(data);
            if(!ack||!ack.ok){
              notify({state:'transport-error',message:`Handshake de autenticação recusado (${ack?.status??-1}).`});
              current.close(1008,'BKAR rejected');
              return;
            }
            authed=true;
            notify({state:'transport-open',connectionId:ack.connectionId,publicId:ack.publicId});
            while(pendingQueue.length&&current.readyState===WebSocket.OPEN){
              current.send(pendingQueue.shift());
            }
            return;
          }
          if(!authed){
            notify({state:'transport-error',message:'The gateway sent a packet before authentication completed.'});
            current.close(1008,'Authentication required');return;
          }
          if(data.byteLength<12||data.byteLength>2048)return;
          const bytes=new Uint8Array(data),pointer=runtime._malloc(bytes.length);
          if(!pointer){current.close(1011,'Memory unavailable');return;}
          try{heapU8(runtime).set(bytes,pointer);runtime._black_web_net_receive(pointer,bytes.length);}
          finally{runtime._free(pointer);}
        };
        current.onerror=()=>{if(socket===current)notify({state:'transport-error',message:'Não foi possível alcançar a ponte do servidor.'});};
        current.onclose=({code})=>{if(socket===current){socket=null;pendingQueue=[];notify({state:'transport-closed',code});}};
        return true;
      }catch(error){notify({state:'transport-error',message:error.message});return false;}
    },
    send(bytes){
      if(socket?.readyState!==WebSocket.OPEN||socket.bufferedAmount+bytes.byteLength>65536)return false;
      if(!authed){
        if(pendingQueue.length>=16)return false;
        pendingQueue.push(new Uint8Array(bytes));
        return true;
      }
      socket.send(bytes);return true;
    },
    close(){const old=socket;socket=null;pendingQueue=[];old?.close(1000,'Client disconnected');}
  };
}
