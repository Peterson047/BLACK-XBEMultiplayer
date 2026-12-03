import {NATIVE_BINDINGS,HOST_BINDINGS} from './input-bindings.mjs';
const names={comma:'Comma',space:'Space',ctrl:'ControlLeft',alt:'AltLeft',shift:'ShiftLeft',escape:'Escape',esc:'Escape',tab:'Tab',enter:'Enter',backspace:'Backspace',up:'ArrowUp',down:'ArrowDown',left:'ArrowLeft',right:'ArrowRight',lmb:'Mouse0',rmb:'Mouse2',mmb:'Mouse1',mouse4:'Mouse3',mouse5:'Mouse4','wheel up':'WheelUp','wheel down':'WheelDown',pageup:'PageUp',pagedown:'PageDown',home:'Home',end:'End',insert:'Insert',delete:'Delete',';':'Semicolon','=':'Equal','-':'Minus','.':'Period','/':'Slash','`':'Backquote','[':'BracketLeft',']':'BracketRight','\\':'Backslash',"'":'Quote'};
export function applyBinding(id,keys){
 const codes=String(keys).split(',').map(s=>s.trim()).filter(Boolean).map(key=>names[key.toLowerCase()]||(/^[a-z]$/i.test(key)?`Key${key.toUpperCase()}`:/^[0-9]$/.test(key)?`Digit${key}`:/^F(?:[1-9]|1[0-2])$/.test(key)?key:null)).filter(Boolean);
 for(const binding of [...NATIVE_BINDINGS,...HOST_BINDINGS])if(binding.id===id){binding.codes=codes;if('keys'in binding)binding.keys=keys;}
 window.dispatchEvent(new Event('black-bindings'));
}
let walkSpeed=.5;
export const walkingSpeed=()=>walkSpeed;
export function applyInputOptions(options){walkSpeed=Math.min(1,Math.max(.1,(Number(options?.walkSpeed)||50)/100));window.dispatchEvent(new Event('black-bindings'));}
