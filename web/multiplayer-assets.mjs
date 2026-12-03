import {XboxDisc} from './disc.mjs';
const prefixes=['pst','mgn','gk1','smg','sm3','p90','mp1','ak1','asr','m16','snr'];
// Same first complete retail resource pair as tools/prepare_pvp_weapons.py.
// Blob slices keep the original ISO as backing; no complete disc extraction.
export async function nativeArsenal(file){
  const disc=await new XboxDisc(file).open();
  const directory=entry=>disc.directory((entry.offset-disc.base)/2048,entry.size,{sort:false});
  const levels=disc.root.find(e=>e.directory&&e.name.toLowerCase()==='levels');
  if(!levels)throw new Error('Diretório levels ausente da ISO.');
  const remaining=new Set(prefixes),result=[];
  for(const level of await directory(levels)){
    if(!level.directory)continue;
    const guns=(await directory(level)).find(e=>e.directory&&e.name.toLowerCase()==='fpguns');
    if(!guns)continue;
    const entries=await directory(guns);
    for(const prefix of [...remaining]){
      const pair=['db','wdd'].map(extension=>entries.find(e=>!e.directory&&e.name.toLowerCase()===`bg1_${prefix}.${extension}`));
      if(!pair.every(Boolean))continue;
      for(const entry of pair){
        if(!entry.size||entry.size>64*1024*1024)throw new Error(`Recurso de arma inválido: ${entry.name}`);
        const slice=file.slice(entry.offset,entry.offset+entry.size);
        result.push({name:entry.name.toLowerCase(),data:file.remote?new Blob([await slice.arrayBuffer()]):slice});
      }
      remaining.delete(prefix);
    }
    if(!remaining.size)break;
  }
  if(remaining.size)throw new Error(`Armas ausentes na ISO: ${[...remaining].join(', ')}`);
  return result;
}
export async function mountMultiplayerAssets(runtime,file){
  const arsenal=await nativeArsenal(file);
  // The same pairs in every TDM map's level folder: the cemetery (level 5) ships only half
  // of the arsenal's guns on the disc, and buying a missing one (M16, P90, MP5, MAC10, Glock,
  // Magnum) was the game's "dirty disc" screen. The host folder wins over the disc.
  for(const level of ['level_mp00','level_05']){
    runtime.FS.mkdirTree(`/game/levels/${level}/fpguns`);
    runtime.FS.mount(runtime.WORKERFS,{blobs:arsenal},`/game/levels/${level}/fpguns`);
  }
  const animation=await fetch('./assets/anim/body.bca');
  if(!animation.ok)throw new Error('Biblioteca de animação multiplayer ausente do build web.');
  const bytes=new Uint8Array(await animation.arrayBuffer());
  runtime.FS.mkdirTree('/assets/anim');runtime.FS.writeFile('/assets/anim/body.bca',bytes);
  // The kill announcer and effects: the native loader reads /assets/sounds/kill (mp_announcer.cpp).
  try{
    const list=await fetch('./assets/sounds/kill/index.json');
    if(list.ok){
      runtime.FS.mkdirTree('/assets/sounds/kill');
      await Promise.all((await list.json()).filter(name=>/^[a-z0-9_]+\.wav$/.test(name)).map(async name=>{
        const response=await fetch('./assets/sounds/kill/'+name);
        if(response.ok)runtime.FS.writeFile('/assets/sounds/kill/'+name,new Uint8Array(await response.arrayBuffer()));
      }));
    }
  }catch(error){console.warn('Sons de abate indisponíveis:',error.message);}
  // TDM voice callouts: the native VoiceBank looks next to the game (ExeDir is /) for
  // config/tdm/voice_catalog.csv and for an .iso under assets/, as on desktop.
  try{
    const catalog=await fetch('./config/tdm/voice_catalog.csv');
    if(!catalog.ok)throw new Error(`HTTP ${catalog.status}`);
    runtime.FS.mkdirTree('/config/tdm');runtime.FS.writeFile('/config/tdm/voice_catalog.csv',new Uint8Array(await catalog.arrayBuffer()));
    try{runtime.FS.symlink('/disc/game.iso','/assets/Black.iso');}catch(error){if(error?.errno!==20)throw error;}
  }catch(error){console.warn('Vozes do TDM indisponíveis:',error.message);}
  return arsenal.map(({name,data})=>({name,size:data.size}));
}
