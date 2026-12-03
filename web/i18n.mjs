import {chooseLanguage,translate} from './locales.mjs';
let interfaceLanguage='en';
export function getInterfaceLanguage(){return interfaceLanguage;}
// Preserve authored source text so changing language also updates messages
// already on screen. Observe only site DOM; native UI, chat and logs are untouched.
export function attachLanguage(){
 const selector=document.querySelector('#site-language'),sources=new WeakMap();let language='en';
 function ignored(node){return node.parentElement?.closest('script,style,textarea,#log-console,#files,#site-language');}
 function renderText(node){
  if(ignored(node))return;
  const previous=sources.get(node),current=node.nodeValue;
  const source=previous&&current===previous.rendered?previous.source:current;
  const rendered=translate(source,language);sources.set(node,{source,rendered});
  if(current!==rendered)node.nodeValue=rendered;
 }
 function render(root){
  if(root.nodeType===Node.TEXT_NODE){renderText(root);return;}
  const walker=document.createTreeWalker(root,NodeFilter.SHOW_TEXT);let node;
  while(node=walker.nextNode())renderText(node);
  for(const element of root.querySelectorAll?.('[title],[aria-label],[placeholder]')||[]){
   for(const attr of ['title','aria-label','placeholder'])if(element.hasAttribute(attr)){
    let saved=sources.get(element);if(!saved){saved={};sources.set(element,saved);}
    const value=element.getAttribute(attr),previous=saved[attr],source=previous&&value===previous.rendered?previous.source:value;
    const rendered=translate(source,language);saved[attr]={source,rendered};if(value!==rendered)element.setAttribute(attr,rendered);
   }
  }
 }
 let stored='auto';try{stored=localStorage.getItem('black-language')||'auto';}catch{}
 selector.value=['auto','en','pt-BR'].includes(stored)?stored:'auto';
 function apply(){language=chooseLanguage(selector.value,navigator.languages?.length?navigator.languages:[navigator.language].filter(Boolean));document.documentElement.lang=language;render(document.documentElement);interfaceLanguage=language;window.dispatchEvent(new CustomEvent('black-interface-language',{detail:{language}}));}
 selector.addEventListener('change',()=>{try{localStorage.setItem('black-language',selector.value);}catch{}apply();selector.blur();});
 window.addEventListener('languagechange',()=>{if(selector.value==='auto')apply();});
 apply();
 new MutationObserver(records=>{for(const record of records){if(record.type==='characterData')renderText(record.target);else for(const node of record.addedNodes)render(node);}}).observe(document.body,{subtree:true,childList:true,characterData:true});
}
