// Same Europe -> US normalization as src/common/game_files.cpp.
export const EUROPE_SHA1 = '796ad8369354e48aa15644d4707dd70bd3bc3b4c';
export const US_SHA1 = 'c5bfed25449c8212d7a976f15246e87ead57713f';
export async function sha1(bytes) {
  return Array.from(new Uint8Array(await crypto.subtle.digest('SHA-1', bytes)), b => b.toString(16).padStart(2, '0')).join('');
}
export async function normalizeXbe(bytes, patch) {
  const originalHash = await sha1(bytes);
  if (originalHash === US_SHA1) return { bytes, release: 'USA', originalHash };
  if (originalHash !== EUROPE_SHA1) throw new Error(`Edição XBE incompatível com o recomp: ${originalHash}`);
  if (!patch) throw new Error('A edição europeia requer europe.patch.');
  let at = 0, read = 0, total = 0;
  const chunks = [];
  function byte() { if (at >= patch.length) throw new Error('Patch truncado.'); return patch[at++]; }
  function number() {
    let n = 0, multiplier = 1;
    for (let i = 0; i < 8; i++) {
      const b = byte(); n += (b & 127) * multiplier;
      if (!Number.isSafeInteger(n)) throw new Error('Número inválido no patch.');
      if (b < 128) return n;
      multiplier *= 128;
    }
    throw new Error('Número excessivo no patch.');
  }
  while (at < patch.length) {
    const copy = number();
    if (read + copy > bytes.length || total + copy > 64 * 1024 * 1024) throw new Error('Cópia inválida no patch.');
    const block = bytes.slice(read, read + copy);
    const changes = number();
    let position = 0;
    if (changes > copy) throw new Error('Alterações inválidas no patch.');
    for (let i = 0; i < changes; i++) {
      position += number();
      if (position >= copy) throw new Error('Alteração fora do bloco.');
      block[position++] += byte();
    }
    const added = number();
    if (at + added > patch.length || total + copy + added > 64 * 1024 * 1024) throw new Error('Adição inválida no patch.');
    chunks.push(block, patch.slice(at, at + added));
    total += copy + added; at += added;
    const move = number();
    read += copy + (move % 2 ? -Math.floor(move / 2) - 1 : Math.floor(move / 2));
    if (read < 0 || read > bytes.length) throw new Error('Posição inválida no patch.');
  }
  const output = new Uint8Array(total);
  let offset = 0;
  for (const chunk of chunks) { output.set(chunk, offset); offset += chunk.length; }
  if (await sha1(output) !== US_SHA1) throw new Error('O resultado do patch não corresponde à edição USA esperada.');
  return { bytes: output, release: 'Europe → USA', originalHash };
}
