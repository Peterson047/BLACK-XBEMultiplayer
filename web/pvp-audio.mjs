// Browser port of tools/prepare_pvp_audio.py: builds the PvP weapon audio bank
// (arsenal.bin + arsenal.awd) from the player's own ISO. Nothing is shipped.
// Keep in step with the Python tool; tests/test_web_pvp_audio.mjs compares both.
import {XboxDisc} from './disc.mjs';

const WEAPONS = [[1,'pst','00'],[4,'smg','00'],[6,'ak1','00'],[5,'asr','03'],[3,'snr','03'],[10,'p90','03'],
  [16,'mp1','04'],[9,'sm3','06'],[13,'m16','07'],[12,'mgn','08']];
// (min_dist, max_dist, crossover, vol_scale, distant_sample_name)
const PROFILES = {1:[10,250,250,.6,'PstlDst0'],3:[25,360,360,1.5,'MgnDst0'],4:[12,270,270,1,'MgnDst0'],
  5:[20,320,320,.8,'MgnDst0'],6:[22,320,320,1.3,'MgnDst0'],9:[12,270,270,1,'MgnDst0'],10:[14,270,270,.7,'MgnDst0'],
  12:[18,290,290,1.1,'MgnDst0'],13:[20,320,320,.8,'MgnDst0'],15:[10,250,250,.6,'PstlDst0'],16:[14,270,270,.9,'MgnDst0']};
const PRIMARY = {1:'Pstl0',3:'CarrieSnpr',4:'E_Uzi_E0',5:'E_KarlDH_E0',6:'E_BlackHd_E0',9:'E_Mac10_E0',
  10:'E_AliasE0',12:'PvpMagnum0',13:'E_Navy_E0',15:'PvpGlock0',16:'E_Rock_E0'};

const u32 = (d, at) => new DataView(d.buffer, d.byteOffset, d.byteLength).getUint32(at, true);
const i32 = (d, at) => new DataView(d.buffer, d.byteOffset, d.byteLength).getInt32(at, true);
const put32 = (d, at, v) => new DataView(d.buffer, d.byteOffset, d.byteLength).setUint32(at, v >>> 0, true);
const putF32 = (d, at, v) => new DataView(d.buffer, d.byteOffset, d.byteLength).setFloat32(at, v, true);
const hex = b => Array.from(b, x => x.toString(16).padStart(2, '0')).join('');
const ascii = s => new TextEncoder().encode(s);
const fail = message => { throw new Error(`Áudio PvP: ${message}`); };

export function keyOf(name) {
  const mask = (1n << 64n) - 1n;
  let value = 0n;
  for (const c of name.toUpperCase()) {
    let digit = {'-': 1, '/': 2, '_': 39}[c];
    if (digit === undefined) digit = c >= '0' && c <= '9' ? c.charCodeAt(0) - 45 : c >= 'A' && c <= 'Z' ? c.charCodeAt(0) - 52 : 0;
    value = (value * 40n + BigInt(digit)) & mask;
  }
  for (let i = name.length; i < 12; i++) value = (value * 40n) & mask;
  const out = new Uint8Array(8);
  new DataView(out.buffer).setBigUint64(0, value, true);
  return out;
}

export function samplesOf(data) {
  if (u32(data, 0) !== 0x809) fail('versão AWD inesperada');
  const payload = u32(data, 8), head = u32(data, 12) + 12, samples = new Map(), seen = new Set();
  let node = u32(data, head + 4);
  while (node !== head) {
    if (seen.has(node) || seen.size >= 128 || node + 16 > payload) fail('lista de amostras AWD inválida');
    seen.add(node);
    const descriptor = u32(data, node + 8);
    if (descriptor + 0x5C > payload) fail('descritor AWD inválido');
    const desc = data.slice(descriptor, descriptor + 0x5C);
    const nameAt = u32(desc, 4), end = data.indexOf(0, nameAt);
    if (end < 0 || end > payload) fail('nome de amostra inválido');
    const name = String.fromCharCode(...data.subarray(nameAt, end));
    const size = u32(desc, 0x18), offset = u32(desc, 0x4C), rate = u32(desc, 0x10);
    if (u32(desc, 0x14) !== 1 || rate < 8000 || rate > 48000 || !size || size % 2) fail(`formato de amostra não suportado: ${name}`);
    const pcm = data.slice(payload + offset, payload + offset + size);
    if (pcm.length !== size) fail(`amostra PCM truncada: ${name}`);
    samples.set(hex(keyOf(name)), {name, desc, pcm});
    node = u32(data, node + 4);
  }
  return samples;
}

function variantOf(stage, prefix) {
  const table = u32(stage, 4), count = u32(stage, 8);
  for (let i = 0; i < count; i++) {
    const entry = table + 40 * i;
    const raw = stage.subarray(entry, entry + 16), zero = raw.indexOf(0);
    const name = String.fromCharCode(...raw.subarray(0, zero < 0 ? 16 : zero));
    if (!name.endsWith('bg1_' + prefix)) continue;
    let offset = i32(stage, entry + 0x18);
    if (!u32(stage, entry + 0x20)) {
      offset = i32(stage, entry + 0x1C);
      if (!u32(stage, entry + 0x24)) fail(`sem variante de áudio: ${name}`);
    }
    const at = entry + offset, variant = stage.slice(at, at + 0xB0);
    if (variant.length !== 0xB0) fail('variante truncada');
    return {key: stage.slice(entry + 16, entry + 24), variant};
  }
  fail(`definição de arma ausente: ${prefix}`);
}

function requiredKeys(variant) {
  const count = u32(variant, 0x90);
  if (count < 1 || count > 10) fail('contagem de amostras inválida');
  const offsets = [...Array(count)].map((_, i) => 0x18 + 8 * i).concat([0x78, 0x80]);
  if (variant[0xAC]) offsets.push(0x68, 0x70);
  const keys = new Set();
  for (const o of offsets) { const k = variant.subarray(o, o + 8); if (k.some(Boolean)) keys.add(hex(k)); }
  return keys;
}

// Low-pass 48 kHz mono PCM to 24 kHz; other rates unchanged (same 31-tap FIR as the tool).
function compactSample(sample) {
  if (u32(sample.desc, 0x10) !== 48000) return sample;
  const source = new Int16Array(sample.pcm.buffer.slice(sample.pcm.byteOffset, sample.pcm.byteOffset + sample.pcm.length));
  let taps = [];
  for (let n = -15; n <= 15; n++) {
    const sinc = n === 0 ? .5 : Math.sin(Math.PI * .5 * n) / (Math.PI * n);
    taps.push(sinc * (.54 + .46 * Math.cos(Math.PI * n / 15)));
  }
  const gain = taps.reduce((a, b) => a + b, 0); taps = taps.map(t => t / gain);
  const output = new Int16Array(Math.ceil(source.length / 2)), last = source.length - 1;
  for (let at = 0, o = 0; at < source.length; at += 2, o++) {
    let value = 0;
    for (let n = 0; n < 31; n++) value += taps[n] * source[Math.min(last, Math.max(0, at + n - 15))];
    output[o] = Math.max(-32768, Math.min(32767, Math.round(value)));
  }
  const pcm = new Uint8Array(output.buffer), desc = sample.desc.slice();
  for (const o of [0x10, 0x2C]) put32(desc, o, 24000);
  for (const o of [0x18, 0x34]) put32(desc, o, pcm.length);
  return {name: sample.name, desc, pcm};
}

class Bytes {
  constructor() { this.data = new Uint8Array(1 << 16); this.length = 0; }
  reserve(n) { if (this.length + n <= this.data.length) return; const d = new Uint8Array(Math.max(this.data.length * 2, this.length + n)); d.set(this.data.subarray(0, this.length)); this.data = d; }
  push(bytes) { this.reserve(bytes.length); this.data.set(bytes, this.length); this.length += bytes.length; }
  pad(align) { const n = (align - this.length % align) % align; this.reserve(n); this.data.fill(0, this.length, this.length + n); this.length += n; }
  view() { return this.data.subarray(0, this.length); }
}

function buildBank(template, samples) {
  const data = new Bytes(), payload = new Bytes(), nodes = [];
  data.push(template.subarray(0, 0x5C));
  for (const key of [...samples.keys()].sort()) {
    const {name, desc: original, pcm} = samples.get(key);
    data.pad(4);
    const descriptor = data.length, desc = original.slice(), node = descriptor + 0x5C, nameAt = node + 16;
    put32(desc, 0, 0); put32(desc, 4, nameAt); put32(desc, 8, 0);
    for (const o of [0x20, 0x3C, 0x48, 0x50]) put32(desc, o, 0);
    payload.pad(256);
    put32(desc, 0x4C, payload.length);
    payload.push(pcm);
    data.push(desc);
    const link = new Uint8Array(16); put32(link, 8, descriptor); data.push(link);
    data.push(ascii(name)); data.push(new Uint8Array(1));
    nodes.push(node);
  }
  const head = 0x38, d = data.view();
  nodes.forEach((node, i) => { put32(d, node, i ? nodes[i - 1] : head); put32(d, node + 4, i + 1 < nodes.length ? nodes[i + 1] : head); });
  put32(d, head, nodes.at(-1)); put32(d, head + 4, nodes[0]);
  data.pad(2048);
  put32(data.data, 8, data.length);
  put32(data.data, 20, payload.length);
  data.push(payload.view());
  data.pad(2048);
  if (samples.size > 120) fail('capacidade do banco nativo excedida');
  const bank = data.view().slice();
  const reparsed = samplesOf(bank);
  if (reparsed.size !== samples.size || [...samples].some(([k, s]) => !reparsed.has(k) || hex(reparsed.get(k).pcm) !== hex(s.pcm))) fail('verificação do AWD gerado falhou');
  return bank;
}

function riffPcm(bytes) {
  if (String.fromCharCode(...bytes.subarray(0, 4)) !== 'RIFF' || String.fromCharCode(...bytes.subarray(8, 12)) !== 'WAVE') fail('RIFF da Glock inválido');
  let at = 12, format = null;
  while (at + 8 <= bytes.length) {
    const id = String.fromCharCode(...bytes.subarray(at, at + 4)), size = u32(bytes, at + 4), body = at + 8;
    if (id === 'fmt ') format = {channels: new DataView(bytes.buffer, bytes.byteOffset).getUint16(body + 2, true), rate: u32(bytes, body + 4), bits: new DataView(bytes.buffer, bytes.byteOffset).getUint16(body + 14, true)};
    else if (id === 'data') {
      if (!format || format.channels !== 1 || format.bits !== 16) fail('formato da Glock inesperado');
      // The declared data size overruns the RIFF container; like Python's wave
      // module, stop at the container's end.
      const end = Math.min(body + size, 8 + u32(bytes, 4), bytes.length);
      return {rate: format.rate, pcm: bytes.slice(body, body + ((end - body) & ~1))};
    }
    at = body + size + (size & 1);
  }
  fail('dados da Glock ausentes');
}

export async function buildPvpAudio(file) {
  const disc = await new XboxDisc(file).open();
  const listings = new Map();
  async function entry(parts) {
    let entries = disc.root, found = null, path = '';
    for (const part of parts) {
      found = entries.find(e => e.name.toLowerCase() === part.toLowerCase());
      if (!found) fail(`recurso ausente na ISO: ${parts.join('/')}`);
      path += '/' + part.toLowerCase();
      if (found.directory) {
        if (!listings.has(path)) listings.set(path, await disc.directory((found.offset - disc.base) / 2048, found.size, {sort: false}));
        entries = listings.get(path);
      }
    }
    if (found.directory) fail(`esperava arquivo: ${parts.join('/')}`);
    return found;
  }
  const read = async parts => { const e = await entry(parts); return disc.read(e.offset, e.size); };

  const template = await read(['levels', 'level_00', 'stg_0001', 'AIWpns.awd']);
  const samples = samplesOf(template);
  for (const [, , level] of WEAPONS)
    for (const [k, s] of samplesOf(await read(['levels', 'level_' + level, 'stg_0001', 'AIWpns.awd']))) if (!samples.has(k)) samples.set(k, s);
  const firstDesc = () => samples.values().next().value.desc;
  const synth = (name, rate, pcm) => {
    const desc = firstDesc().slice(); put32(desc, 4, 0);
    for (const o of [0x10, 0x2C]) put32(desc, o, rate);
    for (const o of [0x18, 0x34]) put32(desc, o, pcm.length);
    samples.set(hex(keyOf(name)), {name, desc, pcm});
  };
  // Glock: its own first-person shot, RIFF embedded at u32(+0x38) of its DB.
  const glock = await read(['levels', 'level_04', 'fpguns', 'bg1_gk1.db']);
  const g = riffPcm(glock.subarray(u32(glock, 0x38)));
  synth('PvpGlock0', g.rate, g.pcm);
  // Magnum .44: unsuppressed shot from level 08.
  const mgn = await read(['levels', 'level_08', 'fpguns', 'bg1_mgn.db']);
  const tag = mgn.indexOf(0x64, 713728); // 'd'
  let dataAt = -1;
  for (let at = tag; at >= 0 && at + 8 <= mgn.length; at = mgn.indexOf(0x64, at + 1))
    if (mgn[at + 1] === 0x61 && mgn[at + 2] === 0x74 && mgn[at + 3] === 0x61) { dataAt = at; break; }
  if (dataAt < 0) fail('amostra da Magnum ausente');
  synth('PvpMagnum0', 48000, mgn.slice(dataAt + 8, dataAt + 8 + u32(mgn, dataAt + 4)));

  const tune = (variant, wire) => {
    const [min, max, cross, vol, distant] = PROFILES[wire];
    putF32(variant, 0x9C, min); putF32(variant, 0xA0, max); putF32(variant, 0xA4, cross); putF32(variant, 0xA8, vol);
    variant[0xAC] = 0;                                   // single-shot (has_tail = 0)
    variant.set(keyOf(PRIMARY[wire]), 0x18);
    variant.fill(0, 0x20, 0x68);
    put32(variant, 0x90, 1);
    variant.set(keyOf(distant), 0x78); variant.set(keyOf(distant), 0x80);
    for (const k of requiredKeys(variant)) if (!samples.has(k)) fail(`amostra não resolvida ${k} (arma ${wire})`);
    return variant;
  };
  const variants = [];
  for (const [wire, prefix, level] of WEAPONS) {
    const stage = await read(['levels', 'level_' + level, 'stg_0001', 'StLevel.bin']);
    const {key, variant} = variantOf(stage, prefix);
    variants.push({wire, key, variant: tune(variant, wire)});
  }
  variants.push({wire: 15, key: glock.slice(0x10, 0x18), variant: tune(variants[0].variant.slice(), 15)});

  const needed = new Set(variants.flatMap(v => [...requiredKeys(v.variant)]));
  const chosen = new Map([...needed].map(k => [k, compactSample(samples.get(k))]));
  const bank = buildBank(template, chosen);
  if (((u32(bank, 20) + 2047) & ~2047) > 634880) fail('áudio excede a reserva da arena nativa');
  const metadata = new Bytes(), header = new Uint8Array(16);
  header.set(ascii('PVA1')); put32(header, 4, 1); put32(header, 8, variants.length); put32(header, 12, 0xBC);
  metadata.push(header);
  for (const v of variants.sort((a, b) => a.wire - b.wire)) {
    const wire = new Uint8Array(4); put32(wire, 0, v.wire);
    metadata.push(wire); metadata.push(v.key); metadata.push(v.variant);
  }
  return {bin: metadata.view().slice(), awd: bank};
}

export async function mountPvpAudio(runtime, file) {
  const {bin, awd} = await buildPvpAudio(file);
  runtime.FS.mkdirTree('/game/pvp_audio');
  runtime.FS.writeFile('/game/pvp_audio/arsenal.bin', bin);
  runtime.FS.writeFile('/game/pvp_audio/arsenal.awd', awd);
  return {bin: bin.length, awd: awd.length};
}
