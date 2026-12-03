// Actual Memory64 type, not a user-agent/version guess. The Wasm binary format
// version remains 1; Wasm 3.0 features are encoded in the module's types.
export function supportsMemory64() {
  return WebAssembly.validate(new Uint8Array([
    0, 97, 115, 109, 1, 0, 0, 0,
    5, 3, 1, 4, 0, // one memory, i64 address type, minimum zero pages
  ]));
}
export function requireMemory64() {
  if (!supportsMemory64()) throw new Error('Este navegador não suporta Memory64, necessário ao alvo WebAssembly 3.0 de 64 bits.');
}
