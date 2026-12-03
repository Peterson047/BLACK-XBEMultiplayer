// Extract only the local executable required by the native static recompiler.
import { open, mkdir, writeFile, readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { createHash } from 'node:crypto';
import { XboxDisc } from './disc.mjs';
import { normalizeXbe } from './xbe.mjs';
if (!process.argv[2]) throw new Error('Uso: node web/prepare-recomp.mjs /caminho/Black.iso');
const handle = await open(process.argv[2], 'r');
try {
  const { size } = await handle.stat();
  const source = { size, slice(at, end) { return { async arrayBuffer() {
    const result = Buffer.alloc(end - at);
    let done = 0;
    while (done < result.length) {
      const { bytesRead } = await handle.read(result, done, result.length - done, at + done);
      if (!bytesRead) throw new Error('ISO truncada.');
      done += bytesRead;
    }
    return result.buffer.slice(result.byteOffset, result.byteOffset + result.byteLength);
  } }; } };
  const disc = await new XboxDisc(source).open();
  const { xbe } = await disc.inspectBlack();
  const original = await disc.read(xbe.offset, xbe.size);
  const { bytes, release } = await normalizeXbe(original, new Uint8Array(await readFile(new URL('../src/common/europe.patch', import.meta.url))));
  console.log(`Edição: ${release}`);
  const folder = resolve('out/web-private');
  await mkdir(folder, { recursive: true });
  await writeFile(resolve(folder, 'default.xbe'), bytes);
  await writeFile(resolve(folder, 'input.json'), JSON.stringify({ titleId: '45410083', sha1: createHash('sha1').update(bytes).digest('hex') }, null, 2));
  console.log(`XBE local: ${folder}/default.xbe; SHA-1: ${createHash('sha1').update(bytes).digest('hex')}`);
} finally { await handle.close(); }
