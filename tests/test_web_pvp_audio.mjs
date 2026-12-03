// Byte parity of web/pvp-audio.mjs with tools/prepare_pvp_audio.py on a real ISO.
// Usage: python3 tools/prepare_pvp_audio.py --iso ISO --output DIR
//        node tests/test_web_pvp_audio.mjs ISO DIR
import {openAsBlob} from 'node:fs';
import {readFile} from 'node:fs/promises';
import {buildPvpAudio} from '../web/pvp-audio.mjs';
const [iso, reference] = process.argv.slice(2);
if (!iso || !reference) throw new Error('Usage: node tests/test_web_pvp_audio.mjs ISO REFERENCE_DIR');
const {bin, awd} = await buildPvpAudio(await openAsBlob(iso));
for (const [name, ours] of [['arsenal.bin', bin], ['arsenal.awd', awd]]) {
  const theirs = new Uint8Array(await readFile(`${reference}/${name}`));
  let diff = -1;
  for (let i = 0; i < Math.max(ours.length, theirs.length); i++) if (ours[i] !== theirs[i]) { diff = i; break; }
  if (diff >= 0) throw new Error(`${name}: differs at byte ${diff} (web ${ours.length} B, tool ${theirs.length} B)`);
  console.log(`${name}: identical (${ours.length} bytes)`);
}
