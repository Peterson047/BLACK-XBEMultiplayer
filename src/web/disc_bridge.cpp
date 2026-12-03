// Connect the SDK's actual Disc implementation to a local WORKERFS file.
#include "kernel/disc.h"
#include <emscripten/emscripten.h>
#include <exception>
#include <string>
#include <vector>
namespace {
std::string error;
std::vector<uint8_t> executable;
}
extern "C" {
EMSCRIPTEN_KEEPALIVE void black_disc_close() {
    kernel::MountDisc(nullptr);
    std::vector<uint8_t>().swap(executable);
    error.clear();
}
EMSCRIPTEN_KEEPALIVE const char* black_disc_error() { return error.c_str(); }
EMSCRIPTEN_KEEPALIVE int black_disc_open(const char* path) {
    black_disc_close();
    try {
        auto disc = std::make_unique<kernel::Disc>();
        if (!disc->Open(path, error)) return 0;
        const auto* xbe = disc->Find("default.xbe");
        const auto* global = disc->Find("GlobData.bin");
        if (!xbe || xbe->dir || !xbe->size || xbe->size > (64u << 20) || !global || global->dir) {
            error = "Disc lacks a bounded default.xbe or GlobData.bin";
            return 0;
        }
        if (!disc->Load("default.xbe", executable)) { error = "Cannot read default.xbe"; return 0; }
        kernel::MountDisc(std::move(disc));
        return 1;
    } catch (const std::exception& ex) { error = ex.what(); return 0; }
}
EMSCRIPTEN_KEEPALIVE const uint8_t* black_disc_xbe() { return executable.data(); }
EMSCRIPTEN_KEEPALIVE uint32_t black_disc_xbe_size() { return uint32_t(executable.size()); }
EMSCRIPTEN_KEEPALIVE uint32_t black_disc_read(const char* path, uint32_t offset, uint8_t* output, uint32_t size) {
    const auto* disc = kernel::MountedDisc();
    if (!disc) return 0;
    const auto* file = disc->Find(path);
    return file ? disc->Read(*file, offset, output, size) : 0;
}
}
