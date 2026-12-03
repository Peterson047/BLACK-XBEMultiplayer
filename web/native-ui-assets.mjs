// Another thread may grow the shared Wasm memory; Module.HEAPU8 then still views the old, shorter buffer.
const heapU8=runtime=>runtime.wasmMemory?new Uint8Array(runtime.wasmMemory.buffer):runtime.HEAPU8;
// Decode the existing desktop HUD images; their placement and behavior stay native.
export async function loadNativeUiAssets(runtime) {
  const response=await fetch('./assets/mark/index.json');
  if(!response.ok)throw new Error(`HUD image manifest: HTTP ${response.status}`);
  const manifest=await response.json();let loaded=0;
  for(const image of manifest){
    const result=await fetch(new URL(image.url,import.meta.url));
    if(!result.ok)throw new Error(`HUD image ${image.name}: HTTP ${result.status}`);
    const bitmap=await createImageBitmap(new Blob([await result.arrayBuffer()],{type:'image/png'}));
    try{
      const canvas=new OffscreenCanvas(bitmap.width,bitmap.height),ctx=canvas.getContext('2d',{willReadFrequently:true});
      ctx.drawImage(bitmap,0,0);const pixels=ctx.getImageData(0,0,bitmap.width,bitmap.height).data;
      const pointer=runtime._malloc(pixels.byteLength);if(!pointer)throw new Error('HUD image allocation failed');
      try{heapU8(runtime).set(pixels,pointer);if(!runtime.ccall('black_web_ui_image','number',['string','number','number','number'],[image.name,pointer,bitmap.width,bitmap.height]))throw new Error(`HUD image rejected: ${image.name}`);++loaded;}
      finally{runtime._free(pointer);}
    }finally{bitmap.close();}
  }
  return loaded;
}
