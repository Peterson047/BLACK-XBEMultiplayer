#pragma once

#include <cstdlib>

// Which application host the build uses.
//
// The default host, on Linux and on Windows, is src/common/main_sdl.cpp: an
// SDL3 window, the Vulkan renderer (src/d3d/vulkan.cpp) and SDL3 audio. The
// multiplayer is built and tested on it.
//
// -DBLACK_WIN32_HOST=ON (Windows only) brings back the original port's host:
// sdk/runtime/app/main.cpp with a Win32 window, D3D12 and XAudio2. It has no
// multiplayer start-up of its own. That build defines XBE_WIN32_HOST (set by
// sdk/cmake/XbeRecomp.cmake): code that talks to the window, the cursor, the
// keyboard or the monitors checks XBE_WIN32_HOST; code that only needs the
// operating system (sockets, threads, files) keeps checking _WIN32.

namespace host {

// setenv for both systems: the multiplayer passes its modes to the engine
// hooks through the environment.
inline void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

}  // namespace host
