#pragma once
#include <atomic>
#include <cstdint>
namespace webdisplay {
inline std::atomic<bool> synchronizeFrames{false};
inline std::atomic<uint64_t> output{(uint64_t(640)<<32)|480};
}
