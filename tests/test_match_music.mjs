import assert from 'node:assert/strict';
import {attachMatchMusic, desiredMusicChannel, musicCue, pickNextTrackIndex} from '../web/match-music.mjs';

const state={connected:true,epoch:1,matchId:1,matchPhase:0,playerId:2,teamBased:true,players:[{id:2,team:1}]};
const countdown={...state,matchPhase:1};
assert.equal(musicCue(null,countdown),null); // late join never replays old start
assert.equal(musicCue(state,countdown),'start');
assert.equal(musicCue(countdown,countdown),null);
const playing={...state,matchPhase:2};
assert.equal(musicCue(countdown,playing),null);
assert.equal(musicCue(playing,{...playing,matchPhase:3,winner:2}),'victory');
assert.equal(musicCue(playing,{...playing,matchPhase:3,winner:1}),'defeat');
assert.equal(musicCue(playing,{...playing,matchPhase:3,winner:0}),'draw');
assert.equal(musicCue(playing,{...playing,matchPhase:3,winner:2,matchEnd:3}),null);
assert.equal(musicCue(playing,{...playing,matchPhase:3,winner:2,epoch:2}),null);
assert.equal(musicCue(playing,{...playing,matchPhase:3,winner:2,connected:false}),null);

// Channel routing: lobby/results -> mini loops, combat -> full tracks (if enabled), offline/campaign -> none
assert.equal(desiredMusicChannel(state, {enabled: true, combatMusic: true}), 'loop');
assert.equal(desiredMusicChannel(countdown, {enabled: true, combatMusic: true}), 'none');
assert.equal(desiredMusicChannel(playing, {enabled: true, combatMusic: true}), 'combat');
assert.equal(desiredMusicChannel(playing, {enabled: true, combatMusic: false}), 'none');
assert.equal(desiredMusicChannel({...playing, matchPhase: 3}, {enabled: true, combatMusic: false}), 'loop');
assert.equal(desiredMusicChannel({...playing, connected: false}, {enabled: true, combatMusic: true}), 'none');
assert.equal(desiredMusicChannel(playing, {enabled: false, combatMusic: true}), 'none');

// Track rotation never repeats immediately when count > 1
for (let cur = 0; cur < 8; ++cur) {
  assert.notEqual(pickNextTrackIndex(8, cur, () => cur / 8), cur);
}
assert.equal(pickNextTrackIndex(1, 0), 0);
assert.equal(pickNextTrackIndex(0, -1), -1);

// Streaming manifest, lazy fetch, F10 sync (applySettings), nextTrack, disable & disconnect isolation
const store = new Map();
const storage = {
  getItem: k => (store.has(k) ? store.get(k) : null),
  setItem: (k, v) => store.set(k, String(v)),
};
let fetches = 0;
const manifest = {
  attribution: 'Music by DavidKBD',
  tracks: [
    {file: "DavidKBD-01 - Grave Rot Requiem (1).ogg", title: 'Grave Rot Requiem'},
    {file: "DavidKBD-03 - Mutilation's Melody.ogg", title: "Mutilation's Melody"},
  ],
  loops: [
    {file: 'DavidKBD-Mini Loop 01.ogg', title: 'Mini Loop 01'},
    {file: 'DavidKBD-Mini Loop 02.ogg', title: 'Mini Loop 02'},
  ],
};
const fetchImpl = async () => {
  ++fetches;
  return {ok: true, json: async () => manifest};
};
const createdAudio = [];
const createAudio = () => {
  const el = {
    src: '',
    loop: false,
    paused: true,
    volume: 1,
    playCalls: 0,
    pauseCalls: 0,
    listeners: {},
    addEventListener(type, fn) { this.listeners[type] = fn; },
    play() { this.paused = false; ++this.playCalls; return Promise.resolve(); },
    pause() { this.paused = true; ++this.pauseCalls; },
  };
  createdAudio.push(el);
  return el;
};

let onChangeCount = 0;
const music = attachMatchMusic({
  storage,
  fetchImpl,
  createAudio,
  onChange: () => { ++onChangeCount; },
});
assert.equal(fetches, 0, 'manifest must not be fetched at page boot');

// Connecting to TDM lobby triggers lazy manifest load and starts a mini loop
music.update(state);
await new Promise(r => setTimeout(r, 10));
assert.equal(fetches, 1);
assert.equal(createdAudio.length, 1);
const el = createdAudio[0];
assert.equal(el.paused, false);
assert.equal(el.loop, true);
assert.match(el.src, /^\.\/assets\/audio\/music\/DavidKBD-Mini%20Loop%200[12]\.ogg$/);

// Transition to active combat switches to full track without loop
music.update(playing);
assert.equal(el.loop, false);
assert.equal(el.paused, false);
assert.match(el.src, /DavidKBD-0[13]/);
const firstCombatSrc = el.src;

// Next track switches immediately to the other track
music.nextTrack();
assert.notEqual(el.src, firstCombatSrc);

// Disabling combat music from F10 stops combat stream without triggering feedback loop
music.applySettings({enabled: true, volume: 0.4, combatMusic: false, soundsEnabled: false});
assert.equal(onChangeCount, 0);
assert.equal(el.paused, true);
assert.deepEqual(music.getSettings(), {enabled: true, volume: 0.4, combatMusic: false, soundsEnabled: false});
assert.equal(JSON.parse(storage.getItem('black-music')).soundsEnabled, false);

// Re-enabling combat music resumes streaming; disconnecting (or co-op/solo) stops immediately
music.applySettings({combatMusic: true});
assert.equal(el.paused, false);
music.update({...playing, connected: false});
assert.equal(el.paused, true);

console.log('Match music: transitions, teams, draw, late join, disconnect, streaming, F10 sync and epoch isolation passed.');
