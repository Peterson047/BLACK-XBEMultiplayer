import assert from 'node:assert/strict';
import {IDENTITY_STORAGE_KEY, ensureAnonymousIdentity, parseBkarFrame, BKAR_MAGIC} from '../web/identity.mjs';
import {resolveSessionTicket, deferredTransport, ticketRequester} from '../web/auth-bridge.mjs';

function memoryStorage() {
  const values = new Map();
  return {getItem:key => values.get(key) || null, setItem:(key,value) => values.set(key,value), removeItem:key => values.delete(key)};
}
const authBody = (publicId='blk_test', token='refresh-one') => ({access_token:'access-token',refresh_token:token,expires_in:3600,profile:{public_id:publicId,nickname:'Operator'}});
const response = body => ({ok:true, json:async () => body});

// Expiration rotates credentials for the same principal and simultaneous callers
// share a refresh, rather than creating a second player or replaying the token.
{
  const storage = memoryStorage(), apiBase='/releases/test-refresh/api/v1';
  const key=`${IDENTITY_STORAGE_KEY}:${apiBase}`;
  storage.setItem(key, JSON.stringify({accessToken:'expired',refreshToken:'old-secret',publicId:'blk_same',nickname:'Operator',expiresAt:1}));
  const calls=[];
  const fetchImpl=async (url,options) => {
    calls.push([url,JSON.parse(options.body)]);
    await new Promise(resolve=>setTimeout(resolve,5));
    return response(authBody('blk_same','rotated-secret'));
  };
  const [a,b]=await Promise.all([ensureAnonymousIdentity({storage,apiBase,fetchImpl}),ensureAnonymousIdentity({storage,apiBase,fetchImpl})]);
  assert.equal(a.publicId,'blk_same'); assert.equal(b.refreshToken,'rotated-secret');
  assert.deepEqual(calls,[[`${apiBase}/auth/refresh`,{refresh_token:'old-secret'}]]);
  assert.equal(JSON.parse(storage.getItem(key)).refreshToken,'rotated-secret');
}

// An unavailable or revoked refresh never silently replaces the saved account.
{
  const storage=memoryStorage(),apiBase='/releases/test-failure/api/v1',key=`${IDENTITY_STORAGE_KEY}:${apiBase}`;
  const original=JSON.stringify({accessToken:'expired',refreshToken:'preserve',publicId:'blk_original',expiresAt:1});
  storage.setItem(key,original);
  const calls=[];
  await assert.rejects(ensureAnonymousIdentity({storage,apiBase,fetchImpl:async url=>{calls.push(url);return {ok:false,status:503};}}),/preserved/);
  assert.equal(storage.getItem(key),original);
  assert.deepEqual(calls,[`${apiBase}/auth/refresh`]);
}

// Blocked storage still keeps the identity for this page's lifetime.
{
  const storage={getItem(){throw new Error('blocked');},setItem(){throw new Error('blocked');}};
  let calls=0;
  const options={storage,apiBase:'/releases/blocked/api/v1',fetchImpl:async()=>{calls++;return response(authBody('blk_volatile'));}};
  assert.equal((await ensureAnonymousIdentity(options)).publicId,'blk_volatile');
  assert.equal((await ensureAnonymousIdentity(options)).publicId,'blk_volatile');
  assert.equal(calls,1);
}

// Select the correct mode and instance, keep all auth calls within the release,
// and refuse to send this identity's ticket to another host/candidate gateway.
{
  const calls=[],apiBase='/releases/rc-test/api/v1',base='https://game.example/releases/rc-test/';
  const fetchImpl=async (url,options={})=>{
    calls.push([url,options]);
    if(url.endsWith('/servers/status'))return response({servers:[
      {server_id:'tdm',instance_id:'instance-tdm',mode:'tdm',available:true},
      {server_id:'coop',instance_id:'instance-coop',mode:'coop',available:true},
    ]});
    if(url.endsWith('/auth/anonymous'))return response(authBody());
    if(url.endsWith('/sessions/join-ticket'))return response({ticket:'single-use-ticket'});
    throw new Error(`Unexpected URL ${url}`);
  };
  const options={apiBase,base,storage:memoryStorage(),fetchImpl};
  assert.equal(await resolveSessionTicket({mode:'coop',roomAction:'coop_join',roomCode:'ABC123'},options),'single-use-ticket');
  const body=JSON.parse(calls.find(([url])=>url.endsWith('/sessions/join-ticket'))[1].body);
  assert.equal(body.server_instance_id,'instance-coop');assert.equal(body.room_code,'ABC123');
  assert.ok(calls.every(([url])=>url.startsWith(apiBase)));
  const before=calls.length;
  await assert.rejects(resolveSessionTicket({mode:'tdm',address:'wss://evil.example/black'},options),/own gateway/);
  await assert.rejects(resolveSessionTicket({mode:'tdm',address:'wss://game.example/releases/old/black'},options),/candidate/);
  assert.equal(calls.length,before);
}

// Leaving during authentication prevents a late ticket from opening a session.
{
  let finish,opens=0;
  const transport=deferredTransport(()=>new Promise(resolve=>{finish=resolve;}),()=>({open(){opens++;return true;},close(){}}),()=>{});
  assert.equal(transport.open({mode:'tdm'}),true);
  await Promise.resolve();transport.close();finish('late-ticket');
  await new Promise(resolve=>setTimeout(resolve,0));
  assert.equal(opens,0);
}

// Workers correlate individual responses and receive only the short-lived ticket.
{
  let listen;const messages=[];
  const scope={addEventListener(type,fn){listen=fn;},postMessage(message){messages.push(message);}};
  const request=ticketRequester(scope);
  const first=request({mode:'tdm'}), second=request({mode:'coop'});
  listen({data:{type:'identity-ticket-response',id:messages[1].id,ticket:'coop-ticket'}});
  listen({data:{type:'identity-ticket-response',id:messages[0].id,error:'Banned'}});
  assert.equal(await second,'coop-ticket');await assert.rejects(first,/Banned/);
  assert.equal('accessToken' in messages[0],false);
}

// uint64 connection IDs must not lose precision at the browser boundary.
{
  const bytes=new Uint8Array(48),view=new DataView(bytes.buffer);
  view.setUint32(0,BKAR_MAGIC,true);view.setBigUint64(8,9007199254740993n,true);
  assert.equal(parseBkarFrame(bytes).connectionId,'9007199254740993');
}
console.log('Player identity refresh, candidate isolation, ticket RPC and auth teardown passed.');
