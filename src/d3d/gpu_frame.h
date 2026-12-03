#pragma once
#include <atomic>
#include <cstdint>
#include <memory>

namespace gpu {
class Backend;
// The dedicated server draws nothing: set before the window and the renderer
// exist, it makes CreateBackend return the null backend (null_backend.cpp),
// which records nothing and only runs the UI callback once a frame (the
// server's network, console and match ticks), paced by the frame rate cap.
inline std::atomic<bool> g_null_renderer{false};
std::unique_ptr<Backend> CreateNullBackend();
// until the GPU has drawn present number n, counted from 0; any thread
void WaitGpuFrame(uint64_t n);
// An RGBA8 picture (rows top to bottom, w*h*4 bytes) the ImGui layer can draw:
// its ImTextureID, or 0 where the backend has none. Only from the UI callback,
// which runs on the render thread inside the present; it lives until shutdown.
uint64_t CreateUiImage(const void* rgba, uint32_t w, uint32_t h);
}  // namespace gpu
