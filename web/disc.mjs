// XDVDFS layout shared with sdk/runtime/kernel/disc.cpp.
const SECTOR = 2048;
const MAGIC = 'MICROSOFT*XBOX*MEDIA';
const decoder = new TextDecoder('windows-1252');
export class XboxDisc {
  constructor(file) { this.file = file; this.base = 0; }
  async read(offset, size) {
    if (!Number.isSafeInteger(offset) || !Number.isSafeInteger(size) || offset < 0 || size < 0 || offset + size > this.file.size)
      throw new Error('Leitura fora dos limites da ISO.');
    const bytes = new Uint8Array(await this.file.slice(offset, offset + size).arrayBuffer());
    if (bytes.length !== size) throw new Error('ISO truncada.');
    return bytes;
  }
  async open() {
    for (const base of [0, 0x18300000]) {
      if (base + 33 * SECTOR > this.file.size) continue;
      const bytes = await this.read(base + 32 * SECTOR, SECTOR);
      const text = at => String.fromCharCode(...bytes.subarray(at, at + MAGIC.length));
      if (text(0) !== MAGIC || text(0x7ec) !== MAGIC) continue;
      this.base = base;
      const view = new DataView(bytes.buffer);
      this.root = await this.directory(view.getUint32(0x14, true), view.getUint32(0x18, true));
      return this;
    }
    throw new Error('Formato não reconhecido. Selecione uma XISO ou dump original de Xbox compatível.');
  }
  async directory(sector, size, {sort=true}={}) {
    if (size > 16 * 1024 * 1024) throw new Error('Tabela de diretório excede o limite de 16 MiB.');
    if (!size) return [];
    const bytes = await this.read(this.base + sector * SECTOR, size);
    const view = new DataView(bytes.buffer);
    const seen = new Set(), todo = [0], entries = [];
    while (todo.length) {
      const at = todo.pop();
      if (seen.has(at)) throw new Error('Árvore de diretório cíclica ou inválida.');
      seen.add(at);
      if (at + 14 > size) throw new Error('Entrada de diretório truncada.');
      const left = view.getUint16(at, true), right = view.getUint16(at + 2, true);
      if (left === 0xffff) continue;
      const length = bytes[at + 13];
      if (!length || at + 14 + length > size) throw new Error('Nome de arquivo inválido.');
      if (left) todo.push(left * 4);
      if (right) todo.push(right * 4);
      const entry = { name: decoder.decode(bytes.subarray(at + 14, at + 14 + length)),
        offset: this.base + view.getUint32(at + 4, true) * SECTOR,
        size: view.getUint32(at + 8, true), directory: Boolean(bytes[at + 12] & 0x10) };
      if (entry.offset + entry.size > this.file.size) throw new Error('Arquivo aponta para fora da ISO.');
      entries.push(entry);
    }
    return sort ? entries.sort((a, b) => a.name.localeCompare(b.name)) : entries;
  }
  async inspectBlack() {
    const xbe = this.root.find(e => e.name.toLowerCase() === 'default.xbe' && !e.directory);
    const data = this.root.find(e => e.name.toLowerCase() === 'globdata.bin' && !e.directory);
    if (!xbe || !data) throw new Error('A raiz precisa conter default.xbe e GlobData.bin do BLACK.');
    if (xbe.size < 0x180 || xbe.size > 64 * 1024 * 1024) throw new Error('Tamanho de XBE inválido.');
    const header = await this.read(xbe.offset, 0x180);
    const view = new DataView(header.buffer);
    if (view.getUint32(0, true) !== 0x48454258) throw new Error('Assinatura XBE inválida.');
    const certificate = view.getUint32(0x118, true) - view.getUint32(0x104, true);
    if (certificate < 0 || certificate + 12 > xbe.size) throw new Error('Certificado XBE inválido.');
    const cert = await this.read(xbe.offset + certificate, 12);
    const titleId = new DataView(cert.buffer).getUint32(8, true);
    if (titleId !== 0x45410083) throw new Error('O executável não corresponde ao Title ID do BLACK (45410083).');
    return { xbe, titleId };
  }
}
