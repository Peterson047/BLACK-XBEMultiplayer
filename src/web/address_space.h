#pragma once
#include <cstdint>
namespace web {
void ResetMemory();
void MapMemory(uint32_t address, uint32_t size);
void ReserveMemory(uint32_t address, uint32_t size);
void CommitMemory(uint32_t address, uint32_t size);
void DecommitMemory(uint32_t address, uint32_t size);
void ReleaseMemory(uint32_t address);
void MapPhysical(uint32_t size);
}
// Legacy/kernel entry point. BLACK_WASM_TARGET CPU helpers use the inline
// checked ABI in wasm_memory.h; both paths share backing and invalidation.
uint8_t* x86_guest_pointer(uint32_t address, uint32_t size);
