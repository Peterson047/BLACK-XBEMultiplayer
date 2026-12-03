#pragma once
// Native Wasm renderer boundary: owned C++ data, never a serialized JS command.
#include "gpu/state.h"
#include "gpu/vertex.h"
#include "gpu/texture.h"
#include "gpu/draw_constants.h"
#include "shader_cache.h"
#include <array>
#include <memory>
#include <vector>
namespace gpu::native {
struct LevelUpload {uint32_t level,face,width,height,depth,row_pitch;std::vector<uint8_t> bytes;};
struct TextureUpload {TextureDesc d;std::vector<LevelUpload> levels;const char* format;uint64_t version=0;uint8_t kind=0,shadow=0;};
// Clear reads only the bound surfaces and viewport. A full State (~45 KiB with
// transforms/lights) in every pooled packet was copied per clear and kept
// thousands of pooled packets large.
struct ClearTargets {Surface rt,zs;Viewport viewport;};
struct ClearParams {
    ClearTargets state;
    std::vector<uint8_t> rects;
    uint32_t count=0,flags=0,color=0,stencil=0;
    float depth=1.0f;
};
// Simple render states read by the WebGPU encoder, by method offset. Only these
// cross the capture boundary instead of the full 8 KiB State::simple block.
// The first twelve form the pipeline key, in this order.
inline constexpr std::array<uint32_t,15> kPacketSimpleMethods={
 0x358,0x304,0x344,0x348,0x350,0x35c,0x354,0x364,0x374,0x378,0x36c,0x360,0x34c,0x368,0x17cc};
consteval size_t PacketSimpleSlot(uint32_t method){
 for(size_t i=0;i<kPacketSimpleMethods.size();++i)if(kPacketSimpleMethods[i]==method)return i;
 throw "render state not captured in DrawPacket::simple";
}
struct DrawPacket {
 bool isClear=false;
 ClearParams clear;
 std::shared_ptr<const webshader::ShaderSource> vertex,fragment;
 Assembled assembled;
 std::vector<uint8_t> indexBytes;
 // Guest address of each stream copied straight from guest memory (null for
 // converted or gathered streams). Only a lookup hint for the GPU vertex cache;
 // reuse always requires identical bytes.
 std::array<const uint8_t*,16> vertexOrigin{};
 std::array<TextureUpload,4> textures;
 std::array<uint32_t,kPacketSimpleMethods.size()> simple{};
 decltype(State::rs) rs;
 decltype(State::tss) tss;
 // Vertex constants are copied only when vsc_version differs from the previous
 // captured draw (vscFresh); the renderer keeps the current block across packets.
 decltype(State::vsc) vertexConstants;
 uint64_t vsc_version=0;bool vscFresh=false;
 DrawConstants constants;
 Surface rt,zs;Viewport viewport;
 std::array<uint32_t,4> scissor{};bool clipped=false;
 float depthBias=0,depthSlope=0;
};
std::unique_ptr<DrawPacket> AcquireDrawPacket();
void ReleaseDrawPacket(std::unique_ptr<DrawPacket> p);
void ReleaseDrawPackets(std::vector<std::unique_ptr<DrawPacket>>& batch);
bool VertexLayoutSupported(const Assembled&);
void DrawBatch(const std::vector<std::unique_ptr<DrawPacket>>&);
bool Resize(uint32_t,uint32_t);
void Clear(const State&,uint32_t,const uint8_t*,uint32_t,uint32_t,float,uint32_t);
void Present(const Surface&);
void PresentBatch(std::vector<std::unique_ptr<DrawPacket>> batch, const Surface& front);
void Flush();
void Sync(uint32_t);
void Gamma(const uint8_t*);
}
