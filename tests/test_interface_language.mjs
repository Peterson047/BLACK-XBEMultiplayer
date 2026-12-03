import assert from 'node:assert/strict';
import {chooseLanguage} from '../web/locales.mjs';
import {getInterfaceLanguage} from '../web/i18n.mjs';
assert.equal(getInterfaceLanguage(),'en');
for(const [preference,languages,expected] of [
 ['auto',[],'en'],['auto',['de-DE'],'en'],['auto',['pt-BR'],'pt-BR'],
 ['auto',['pt-PT'],'pt-BR'],['auto',['en-US','pt-BR'],'en'],
 ['auto',['de-DE','pt-BR'],'pt-BR'],['en',['pt-BR'],'en'],
 ['pt-BR',['en-US'],'pt-BR'],['invalid',['en-GB'],'en'],
]) assert.equal(chooseLanguage(preference,languages),expected);
console.log('Interface language: browser priority, manual override and English fallback passed');
