// Synthetic resources exercise actual Wasm64 draw capture, not GPU rendering.
// Build from repository root with the pinned Emscripten environment active:
// em++ -sMEMORY64=1 -std=c++20 -O2 -fexceptions -pthread \
//   -ffunction-sections -fdata-sections -DBLACK_WEB_MEMORY=1 \
//   -DBLACK_WEB_GAME_RENDERER=1 -DXBE_RAW_VERTICES=0 \
//   -Isdk/runtime -Isrc/web -Isrc tests/web_draw_batch_fixture.cpp \
//   src/web/address_space.cpp src/web/draw.cpp src/web/webgpu.cpp \
//   sdk/runtime/kernel/memory.cpp sdk/runtime/gpu/vertex.cpp \
//   sdk/runtime/gpu/texture.cpp sdk/runtime/gpu/shaders.cpp sdk/runtime/core/log.cpp \
//   -Wl,--gc-sections --no-entry -sINITIAL_MEMORY=33554432 -sSTACK_SIZE=16777216 \
//   -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=8589934592 -sMODULARIZE=1 \
//   -sEXPORT_ES6=1 -sENVIRONMENT=node -sEXPORTED_FUNCTIONS='["_black_batch_fixture"]' \
//   -o /tmp/black-batch-fixture.mjs
// Then Node 24+: node tests/test_web_draw_batch.mjs /tmp/black-batch-fixture.mjs
#include "gpu/backend.h"
#include "gpu/shaders.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "address_space.h"
#include "target_registry.h"
#include <emscripten/emscripten.h>
#include <cassert>
#include <cstddef>
#include <cstring>

static_assert(sizeof(void*) == 8, "Batch fixture requires the actual Wasm64 ABI");
namespace {
constexpr uint32_t kVb=0x10000, kTexture=0x10100, kTarget=0x10200;
constexpr uint32_t kVertices=0x80100000, kTexels=0x80110000, kPixels=0x80120000;
struct Vertex { float x,y,z,w; uint32_t color; float u,v; };
void Checkpoint(unsigned stage) { EM_ASM({Module.blackBatchCheckpoint($0);},stage); }
void SetFrame(gpu::State& state, unsigned marker) {
    Vertex vertices[]={{float(marker),0,0.5f,1,0xffffffff,0,0},
                       {8,0,0.5f,1,0xffffffff,1,0},{0,8,0.5f,1,0xffffffff,0,1}};
    std::memcpy(kernel::GuestPointer(kVertices,sizeof(vertices)),vertices,sizeof(vertices));
    std::memset(kernel::GuestPointer(kTexels,128),marker,128);
    state.simple.back()=marker;state.rs[0]=marker;state.tss[0].back()=marker;
    state.vsc[0][0]=float(marker);
    state.rs[gpu::kRsFogColor]=0xff000000u|(marker<<16);
    state.viewport.x=marker;
}
}
extern "C" EMSCRIPTEN_KEEPALIVE int black_batch_fixture() {
    assert(mem::Init());web::MapMemory(0x10000,4096);
    kernel::W32(kVb+4,mem::PhysicalFromVirtual(kVertices));
    kernel::W32(kTexture,0x40000);kernel::W32(kTexture+4,mem::PhysicalFromVirtual(kTexels));
    kernel::W32(kTexture+12,0x00011220);kernel::W32(kTexture+16,1|(1<<12));
    kernel::W32(kTarget,0x50000);kernel::W32(kTarget+4,mem::PhysicalFromVirtual(kPixels));
    kernel::W32(kTarget+12,0x00011220);kernel::W32(kTarget+16,7|(7<<12));
    auto stateOwner=std::make_unique<gpu::State>();auto& state=*stateOwner;state.vs_handle=0x144; // XYZRHW + diffuse + one float2 UV.
    state.streams[0]={kVb,sizeof(Vertex)};state.textures[0]=kTexture;
    state.rt={kTarget,mem::PhysicalFromVirtual(kPixels),0x00011220,7|(7<<12)};
    state.viewport={0,0,8,8,0,1};
    state.simple[0x358/4]=0x01010101;
    EM_ASM({Module.blackBatchLayout=({fogColor:$0,drawConstants:$1});},
           offsetof(gpu::DrawConstants,fog_color),sizeof(gpu::DrawConstants));
    auto backend=gpu::CreateBackend();
    // Zero-count draws cannot create a target in the CPU registry or JS.
    auto empty=std::make_unique<gpu::State>(state);empty->rt.data=0x130000;
    backend->Draw(*empty,5,0,0,nullptr);
    assert(!gpu::webtarget::HasTarget(0x80130000,false));
    for(unsigned boundary=0;boundary<3;++boundary) {
        for(unsigned i=0;i<2;++i) {
            SetFrame(state,11+boundary*22+i*11);
            backend->Draw(state,5,0,3,nullptr);
        }
        // Reuse and overwrite every original source before crossing a boundary.
        SetFrame(state,99);
        Checkpoint(boundary*2);
        if(boundary==0)backend->Flush();
        if(boundary==1)backend->Clear(state,0,nullptr,gpu::kClearTarget,0xff010203,1,0);
        if(boundary==2)backend->Present(state.rt);
        Checkpoint(boundary*2+1);
    }
    // Copies delivered to JS remain valid after the producer overwrites RAM.
    std::memset(kernel::GuestPointer(kVertices,sizeof(Vertex)*3),0,sizeof(Vertex)*3);
    std::memset(kernel::GuestPointer(kTexels,128),0,128);
    Checkpoint(6);
    return 1;
}
