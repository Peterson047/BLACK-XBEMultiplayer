#include "gpu/backend.h"
#include "gpu/draw_constants.h"
#include "gpu/vertex.h"
#include "shader_cache.h"
#include "target_registry.h"
#ifdef BLACK_WASM_WEBGPU_NATIVE
#include "native_gpu.h"
#endif
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include <emscripten.h>
#include <array>
#include <algorithm>
#include <charconv>
#include <type_traits>
#include <map>
#include <unordered_map>
#include <mutex>
#include <stdexcept>
#ifdef BLACK_WEB_PROFILE
#include "core/log.h"
#ifdef BLACK_WEB_MEMORY_PROFILE
extern "C" void black_web_memory_profile(uint64_t*, uint32_t);
#endif
#endif

namespace gpu {
void FlushWebDraws();
void FlushAndPresentWebDraws(const Surface& front);
void NotePresent();
namespace {
// This packet contains only fixed JSON keys and numeric metadata. Locale-aware
// iostream formatting is expensive in Wasm; to_chars preserves numeric values.
class JsonBuffer {
    std::string data_;
public:
    JsonBuffer() { data_.reserve(2048); }
    JsonBuffer& operator<<(const char* text) { data_ += text; return *this; }
    JsonBuffer& operator<<(char value) { data_ += value; return *this; }
    template<class T> requires std::is_arithmetic_v<T>
    JsonBuffer& operator<<(T value) {
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
        if (result.ec != std::errc{}) throw std::runtime_error("WebGPU numeric metadata formatting failed");
        data_.append(buffer, result.ptr);
        return *this;
    }
    std::string str() { return std::move(data_); }
};
#ifdef BLACK_WEB_PROFILE
// Backend commands_ serializes DrawWebGPU across guest threads. Timings include
// synchronous proxy waits; the JS renderer's own profile excludes those waits.
struct DrawProfile {
    double since=emscripten_get_now();
    double total=0, assemble=0, textures=0, compare=0, decode=0, hlsl=0, json=0;
    double targetProxy=0, drawProxy=0;
    uint64_t calls=0, submitted=0, vertices=0, compareBytes=0, decodedBytes=0;
    uint64_t compareCalls=0, decodeCalls=0, targetCalls=0;
};
DrawProfile& Profile() { static DrawProfile profile; return profile; }
struct ProfileDraw {
    double start=emscripten_get_now();
    ~ProfileDraw() {
        auto& p=Profile(); const double now=emscripten_get_now();
        p.total+=now-start; ++p.calls;
        if(now-p.since<1000)return;
        LOGI("web draw CPU interval_ms=%.1f calls=%llu submitted=%llu vertices=%llu "
             "total_ms=%.2f assemble_ms=%.2f textures_ms=%.2f compare_ms=%.2f decode_ms=%.2f "
             "hlsl_ms=%.2f json_ms=%.2f target_proxy_ms=%.2f draw_proxy_ms=%.2f "
             "compare_calls=%llu compare_bytes=%llu decode_calls=%llu decoded_bytes=%llu target_calls=%llu",
             now-p.since, (unsigned long long)p.calls, (unsigned long long)p.submitted,
             (unsigned long long)p.vertices, p.total,p.assemble,p.textures,p.compare,p.decode,
             p.hlsl,p.json,p.targetProxy,p.drawProxy,(unsigned long long)p.compareCalls,
             (unsigned long long)p.compareBytes,(unsigned long long)p.decodeCalls,
             (unsigned long long)p.decodedBytes,(unsigned long long)p.targetCalls);
#ifdef BLACK_WEB_MEMORY_PROFILE
        uint64_t memory[3];black_web_memory_profile(memory,1);
        LOGI("web memory hits=%llu misses=%llu invalidations=%llu",
            (unsigned long long)memory[0],(unsigned long long)memory[1],(unsigned long long)memory[2]);
#endif
        p=DrawProfile{};
    }
};
#endif
struct DrawStages {
    TexInfo info[4]{};
    bool rt[4]{}; float wide[4]{}; bool blur[4]{};
};
#ifdef BLACK_WASM_WEBGPU_NATIVE
using LevelUpload=native::LevelUpload;
using TextureUpload=native::TextureUpload;
using PendingDraw=native::DrawPacket;
#else
struct LevelUpload { uint32_t level, face, width, height, depth, row_pitch; std::vector<uint8_t> bytes; };
struct TextureUpload { TextureDesc d; std::vector<LevelUpload> levels; const char* format; uint64_t version=0; };
struct PendingDraw {
    std::string metadata;
    std::shared_ptr<const webshader::ShaderSource> vertex, fragment;
    Assembled assembled;
    std::array<TextureUpload,4> textures;
    decltype(State::simple) simple;
    decltype(State::rs) rs;
    decltype(State::tss) tss;
    decltype(State::vsc) vertexConstants;
    DrawConstants constants;
};
#endif
std::vector<std::unique_ptr<PendingDraw>> pendingDraws;
size_t pendingBytes=0;
constexpr size_t kBatchBytes=32u*1024*1024;
constexpr size_t kBatchDraws=4096;

// Whole-texture compare, 8 bytes at a time (the Wasm libc memcmp goes byte by
// byte). A sampled compare missed textures whose bytes changed between the
// samples: a gun's texture seen while its file was still loading kept the
// half-written copy on the GPU for good (chrome guns on the cemetery).
static inline bool QuickCompare(const uint8_t* a, const uint8_t* b, size_t total) {
    size_t i = 0;
    for (; i + 32 <= total; i += 32) {
        uint64_t x0, x1, x2, x3, y0, y1, y2, y3;
        std::memcpy(&x0, a + i, 8); std::memcpy(&y0, b + i, 8);
        std::memcpy(&x1, a + i + 8, 8); std::memcpy(&y1, b + i + 8, 8);
        std::memcpy(&x2, a + i + 16, 8); std::memcpy(&y2, b + i + 16, 8);
        std::memcpy(&x3, a + i + 24, 8); std::memcpy(&y3, b + i + 24, 8);
        if ((x0 ^ y0) | (x1 ^ y1) | (x2 ^ y2) | (x3 ^ y3)) return false;
    }
    return std::memcmp(a + i, b + i, total - i) == 0;
}

std::atomic<uint64_t> g_currentDrawFrame{1};

struct TextureSnapshot {
    std::vector<uint8_t> source;
    std::array<uint32_t,256> palette{};
    bool hasPalette=false;
    uint64_t version=0, used=0, lastFrameChecked=0;
    uint32_t stableFrames=0;
};

struct SnapshotKeyHash {
    size_t operator()(const std::array<uint32_t, 9>& a) const noexcept {
        uint64_t h = 14695981039346656037ull;
        for (uint32_t x : a) {
            h ^= x;
            h *= 1099511628211ull;
        }
        return size_t(h);
    }
};

// Compare all source bytes, including writes that bypass Lock/MarkDirty. This
// also distinguishes reused guest addresses; a descriptor alone is not identity.
std::unordered_map<std::array<uint32_t,9>,TextureSnapshot,SnapshotKeyHash> textureSnapshots;
std::mutex snapshotLock;
size_t snapshotBytes=0;
uint64_t textureVersion=0, snapshotUse=0;
constexpr size_t kSnapshotBudget=256u*1024*1024;
constexpr size_t kSnapshotEntries=4096;
struct TextureMruEntry {
    std::array<uint32_t, 9> key{};
    uint64_t lastFrameChecked = 0;
    uint64_t version = 0;
};
static thread_local std::array<TextureMruEntry, 8> t_textureMru{};

bool TextureChanged(const TextureDesc& d,const uint8_t* source,const uint32_t* palette,uint64_t& version) {
    const std::array<uint32_t,9> key={d.data,d.format,d.width,d.height,d.depth,d.levels,d.pitch,uint32_t(d.cube),uint32_t(d.linear)};
    const uint64_t curFrame = g_currentDrawFrame.load(std::memory_order_relaxed);

    for (size_t i = 0; i < t_textureMru.size(); ++i) {
        if (t_textureMru[i].key == key && t_textureMru[i].lastFrameChecked == curFrame) {
            version = t_textureMru[i].version;
            if (i > 0) std::swap(t_textureMru[0], t_textureMru[i]);
            return false;
        }
    }

    const auto bytes=TotalSize(d);
    auto it=textureSnapshots.find(key);
    if(it!=textureSnapshots.end()){
        auto& cached=it->second;cached.used=++snapshotUse;
        if(cached.lastFrameChecked==curFrame){
            version=cached.version;
            for (size_t j = t_textureMru.size() - 1; j > 0; --j) t_textureMru[j] = t_textureMru[j - 1];
            t_textureMru[0] = {key, curFrame, version};
            return false;
        }
        cached.lastFrameChecked=curFrame;
        if(cached.source.size()==bytes && cached.hasPalette==bool(palette) &&
           (!palette || std::memcmp(cached.palette.data(),palette,sizeof(cached.palette))==0)) {
#ifdef BLACK_WEB_PROFILE
            const double compareStart=emscripten_get_now();
            ++Profile().compareCalls; Profile().compareBytes+=bytes;
#endif
            bool same = false;
            if (cached.stableFrames >= 4) {
                const size_t checkLen = std::min<size_t>(32, bytes);
                if (std::memcmp(cached.source.data(), source, checkLen) == 0 &&
                    std::memcmp(cached.source.data() + bytes - checkLen, source + bytes - checkLen, checkLen) == 0) {
                    // the whole texture every 16 frames, spread over the frames by address
                    if (((curFrame + (d.data >> 8)) & 15) == 0) {
                        same = QuickCompare(cached.source.data(), source, bytes);
                    } else {
                        same = true;
                    }
                }
            } else {
                same = QuickCompare(cached.source.data(), source, bytes);
            }
#ifdef BLACK_WEB_PROFILE
            Profile().compare+=emscripten_get_now()-compareStart;
#endif
            if(same){
                cached.stableFrames++;
                version=cached.version;
                for (size_t j = t_textureMru.size() - 1; j > 0; --j) t_textureMru[j] = t_textureMru[j - 1];
                t_textureMru[0] = {key, curFrame, version};
                return false;
            }
            cached.stableFrames = 0;
        }
        snapshotBytes-=cached.source.size();textureSnapshots.erase(it);
    }
    version=++textureVersion;
    if(bytes>kSnapshotBudget)return true;
    while((snapshotBytes+bytes>kSnapshotBudget || textureSnapshots.size()>=kSnapshotEntries) && !textureSnapshots.empty()){
        auto oldest=std::min_element(textureSnapshots.begin(),textureSnapshots.end(),[](const auto& a,const auto& b){return a.second.used<b.second.used;});
        snapshotBytes-=oldest->second.source.size();textureSnapshots.erase(oldest);
    }
    TextureSnapshot cached;cached.source.assign(source,source+bytes);cached.hasPalette=bool(palette);
    if(palette)std::memcpy(cached.palette.data(),palette,sizeof(cached.palette));
    cached.version=version;cached.used=++snapshotUse;cached.lastFrameChecked=curFrame;snapshotBytes+=bytes;
    textureSnapshots.emplace(key,std::move(cached));return true;
}
const char* HostFormat(Host host) {
    switch(host) {
        case Host::BGRA8:return "bgra8unorm";case Host::BC1:return "bc1-rgba-unorm";
        case Host::BC2:return "bc2-rgba-unorm";case Host::BC3:return "bc3-rgba-unorm";
        case Host::R32F:return "r32float";case Host::R16Unorm:return "r16unorm";
        default:throw std::runtime_error("WebGPU texture format not ported");
    }
}
void SurfaceJson(JsonBuffer& out,const Surface& s) {
    out<<"{\"header\":"<<s.header<<",\"data\":"<<s.data<<",\"format\":"<<s.format<<",\"size\":"<<s.size<<'}';
}

}
bool DrawWebGPU(const State& s,uint32_t prim,uint32_t start,uint32_t count,const uint8_t* indices) {
    if(!count||(!s.rt.data&&!s.zs.data))return false;
#ifdef BLACK_WEB_PROFILE
    ProfileDraw profileDraw;
    const double assembleStart=emscripten_get_now();
#endif
#ifdef BLACK_WASM_WEBGPU_NATIVE
    auto packet = native::AcquireDrawPacket();
    Assembled& a = packet->assembled;
    a.vertices.clear();
    a.indices.clear();
    for (auto& g : a.gathered) g.clear();
    packet->indexBytes.clear();
#else
    Assembled a;
#endif
    bool assembled=Assemble(s,prim,start,count,indices,a);
#ifdef BLACK_WASM_WEBGPU_NATIVE
    if(assembled&&!native::VertexLayoutSupported(a))assembled=AssembleConverted(s,prim,start,count,indices,a);
    if(!assembled){
        native::ReleaseDrawPacket(std::move(packet));
        return false;
    }
#else
    if(!assembled)return false;
#endif
#ifdef BLACK_WEB_PROFILE
    Profile().assemble+=emscripten_get_now()-assembleStart;
    Profile().vertices+=a.vertex_count;
#endif
    #ifndef BLACK_WASM_WEBGPU_NATIVE
    if(a.decode||a.buffer_count!=1||a.vertices.empty())throw std::runtime_error("WebGPU needs Assemble's converted vertex path");
#endif
#ifdef BLACK_WEB_PROFILE
    const double textureStart=emscripten_get_now();
    const double priorTargetProxy=Profile().targetProxy;
#endif
    DrawStages stages;std::array<TextureUpload,4> textures;
    std::array<uint32_t,8> targetQueries{};
    uint32_t validTextures=0;
    const uint64_t curFrame = g_currentDrawFrame.load(std::memory_order_relaxed);
    static thread_local uint64_t s_prevFrame = 0;
    static thread_local std::array<uint32_t, 4> s_prevTextures{};
    static thread_local uint32_t s_prevValidTextures=0;
    static thread_local uint32_t s_prevTargetMask=0;
    static thread_local std::array<uint32_t, 8> s_prevTargetQueries{};
    static thread_local std::array<TextureDesc, 4> s_prevDescs{};
    static thread_local std::array<TexInfo, 4> s_prevStageInfos{};
    static thread_local std::array<const char*, 4> s_prevFormats{};
    static thread_local std::array<uint64_t, 4> s_prevVersions{};

    const bool sameTextures = (curFrame == s_prevFrame) && (s.textures == s_prevTextures);
    s_prevFrame = curFrame;
    uint32_t targetMask=0;
    if (sameTextures) {
        validTextures = s_prevValidTextures;
        targetMask = s_prevTargetMask;
        for (unsigned i = 0; i < 4; ++i) {
            if (validTextures & (1u << i)) {
                textures[i].d = s_prevDescs[i];
                stages.info[i] = s_prevStageInfos[i];
                stages.rt[i] = (targetMask & (1u << i)) != 0;
                textures[i].format = s_prevFormats[i];
                textures[i].version = s_prevVersions[i];
            } else {
                auto& d = textures[i].d;
                d.width=d.height=d.depth=d.levels=1;d.data=0;textures[i].format="bgra8unorm";
                textures[i].levels.clear();
            }
        }
    } else {
        for(unsigned i=0;i<4;i++)if(s.textures[i]&&Describe(s.textures[i],textures[i].d)) {
            validTextures|=1u<<i;
            targetQueries[i*2]=textures[i].d.data;
            targetQueries[i*2+1]=Format(textures[i].d.format).depth;
        }
        if(validTextures) {
#ifdef BLACK_WEB_PROFILE
            const double targetStart=emscripten_get_now();
            ++Profile().targetCalls;
#endif
            for(unsigned i=0;i<4;i++)if((validTextures&(1u<<i))&&webtarget::HasTarget(targetQueries[i*2],targetQueries[i*2+1]))targetMask|=1u<<i;
#ifdef BLACK_WEB_PROFILE
            Profile().targetProxy+=emscripten_get_now()-targetStart;
#endif
        }
        s_prevTextures = s.textures;
        s_prevValidTextures = validTextures;
        s_prevTargetMask = targetMask;
        s_prevTargetQueries = targetQueries;
        for (unsigned i = 0; i < 4; ++i) s_prevDescs[i] = textures[i].d;

        for(unsigned i=0;i<4;i++){
            auto& upload=textures[i];auto& d=upload.d;
            if(!(validTextures&(1u<<i))) {
                d.width=d.height=d.depth=d.levels=1;d.data=0;upload.format="bgra8unorm";
                upload.levels.clear();continue;
            }
            const auto& f=Format(d.format);
            stages.info[i].kind=d.cube?kTexCube:d.depth>1?kTex3D:kTex2D;
            stages.info[i].rect=d.linear;stages.info[i].shadow=f.depth?((d.format==0x2c||d.format==0x30)?2:1):0;
            stages.rt[i]=(targetMask&(1u<<i))!=0;
            upload.format=stages.rt[i]?(f.depth?"depth24plus-stencil8":"bgra8unorm"):HostFormat(f.host);
            if(stages.rt[i])continue;
            std::array<uint32_t,256> palette{};const uint32_t* colours=nullptr;
            if(s.palettes[i]){
                const auto h=s.palettes[i];const auto data=mem::VirtualFromPhysical(kernel::R32(h+4));
                const auto size=(256u>>(kernel::R32(h)>>30))*sizeof(uint32_t);
                std::memcpy(palette.data(),kernel::GuestPointer(data,size),size);colours=palette.data();
            }
            const auto* source=static_cast<const uint8_t*>(kernel::GuestPointer(d.data,TotalSize(d)));
            if(!TextureChanged(d,source,colours,upload.version))continue;
            for(unsigned face=0;face<(d.cube?6u:1u);face++)for(unsigned level=0;level<d.levels;level++){
                LevelUpload item{level,face,std::max(1u,d.width>>level),std::max(1u,d.height>>level),std::max(1u,d.depth>>level),0,{}};
#ifdef BLACK_WEB_PROFILE
                const double decodeStart=emscripten_get_now();
#endif
                DecodeLevel(d,level,face,source,colours,item.bytes,item.row_pitch);
#ifdef BLACK_WEB_PROFILE
                Profile().decode+=emscripten_get_now()-decodeStart;
                ++Profile().decodeCalls; Profile().decodedBytes+=item.bytes.size();
#endif
                if(item.bytes.empty())throw std::runtime_error("WebGPU texture decode produced no data");
                upload.levels.push_back(std::move(item));
            }
        }
        for (unsigned i = 0; i < 4; ++i) {
            s_prevStageInfos[i] = stages.info[i];
            s_prevFormats[i] = textures[i].format;
            s_prevVersions[i] = textures[i].version;
        }
    }
#ifdef BLACK_WEB_PROFILE
    Profile().textures+=emscripten_get_now()-textureStart-(Profile().targetProxy-priorTargetProxy);
    const double hlslStart=emscripten_get_now();
#endif
    const bool prog=(s.vs_handle&1)&&s.vs&&!s.vs->program.empty();
    const auto vs=webshader::Vertex(s,a);
    const auto ps=webshader::Pixel(MakePixelKey(s,stages.info));
#ifdef BLACK_WEB_PROFILE
    Profile().hlsl+=emscripten_get_now()-hlslStart;
#endif
    uint32_t w,h;SurfaceSize(s.rt.data?s.rt:s.zs,w,h);
    DrawConstants constants{};draw::FillSurfaceConstants(s,{w,h},constants);draw::FillFogConstants(s,constants);
    draw::FillCombinerConstants(s,constants);draw::FillTextureConstants(s,stages,textures,validTextures,constants);
    if(!prog&&!a.pretransformed){auto fixed=MakeFixedKey(s);draw::FillTransformConstants(s,{w,h},constants);draw::FillLightConstants(s,fixed,constants);}
#ifdef BLACK_WEB_PROFILE
    const double jsonStart=emscripten_get_now();
#endif
#ifndef BLACK_WASM_WEBGPU_NATIVE
    JsonBuffer json;
    json<<"{\"rt\":";SurfaceJson(json,s.rt);json<<",\"zs\":";SurfaceJson(json,s.zs);
    json<<",\"viewport\":{\"x\":"<<s.viewport.x<<",\"y\":"<<s.viewport.y<<",\"w\":"<<s.viewport.w<<",\"h\":"<<s.viewport.h<<'}';
    if(s.scissor_count){json<<",\"scissor\": ["<<s.scissors[0]<<','<<s.scissors[1]<<','<<s.scissors[2]<<','<<s.scissors[3]<<']';}
    json<<",\"vertexShaderId\":"<<vs->id<<",\"fragmentShaderId\":"<<ps->id;
    json<<",\"regs\":"<<a.regs<<",\"stride\":"<<a.buffers[0].stride<<",\"vertexCount\":"<<a.vertex_count;
    const char* topology=a.topology==Topology::Points?"point-list":a.topology==Topology::Lines?(a.strip?"line-strip":"line-list"):(a.strip?"triangle-strip":"triangle-list");
    json<<",\"topology\":\""<<topology<<"\",\"textures\":[";
    for(unsigned i=0;i<4;i++){
        if(i)json<<',';const auto& upload=textures[i];const auto& d=upload.d;
        json<<"{\"address\":"<<d.data<<",\"width\":"<<d.width<<",\"height\":"<<d.height<<",\"depth\":"<<d.depth<<",\"levels\":"<<d.levels<<",\"kind\":"<<unsigned(stages.info[i].kind)<<",\"shadow\":"<<unsigned(stages.info[i].shadow)<<",\"format\":\""<<upload.format<<"\",\"version\":\""<<upload.version<<"\",\"uploads\":[";
        bool first=true;for(const auto& level:upload.levels){if(!first)json<<',';first=false;
            json<<"{\"level\":"<<level.level<<",\"face\":"<<level.face<<",\"width\":"<<level.width<<",\"height\":"<<level.height<<",\"depth\":"<<level.depth<<",\"rowPitch\":"<<level.row_pitch<<",\"pointer\":"<<reinterpret_cast<uintptr_t>(level.bytes.data())<<",\"length\":"<<level.bytes.size()<<'}';}
        json<<"]}";
    }
    float bias=0,slope=0;if(s.zs.data&&a.topology==Topology::Triangles&&s.simple[kMSolidOffsetEnable/4]){
        bias=std::round(draw::Bits(s.simple[kMDepthOffset/4])*16777215.0f/s.zscale);slope=draw::Bits(s.simple[kMSlopeScale/4]);}
    json<<"],\"depthBias\":"<<bias<<",\"depthSlope\":"<<slope<<'}';
    const auto metadata=json.str();
#endif
#ifdef BLACK_WEB_PROFILE
    Profile().json+=emscripten_get_now()-jsonStart;
    const double drawProxyStart=emscripten_get_now();
#endif
#ifndef BLACK_WASM_WEBGPU_NATIVE
    auto packet=std::unique_ptr<PendingDraw>(new PendingDraw);
#endif
#ifdef BLACK_WASM_WEBGPU_NATIVE
    packet->rt=s.rt;packet->zs=s.zs;packet->viewport=s.viewport;
    packet->clipped=s.scissor_count!=0;
    std::copy_n(s.scissors.begin(),4,packet->scissor.begin());
    if(s.zs.data&&a.topology==Topology::Triangles&&s.simple[kMSolidOffsetEnable/4]){
        packet->depthBias=std::round(draw::Bits(s.simple[kMDepthOffset/4])*16777215.0f/s.zscale);
        packet->depthSlope=draw::Bits(s.simple[kMSlopeScale/4]);
    }
    for(unsigned i=0;i<4;++i){textures[i].kind=stages.info[i].kind;textures[i].shadow=stages.info[i].shadow;}
#else
    packet->metadata=metadata;
#endif
    packet->vertex=vs;packet->fragment=ps;
    #ifdef BLACK_WASM_WEBGPU_NATIVE
    // Guest memory can change as soon as capture returns. Retain actual bytes,
    // including dense streams and original uint16 indices, through async encoding.
    packet->vertexOrigin.fill(nullptr);
    if(a.vertices.empty())for(uint32_t i=0;i<a.buffer_count;++i){
        if(a.gathered[i].data()!=a.buffers[i].src){
            packet->vertexOrigin[i]=a.buffers[i].src;
            a.gathered[i].assign(a.buffers[i].src,a.buffers[i].src+a.buffers[i].bytes);
        }
        a.buffers[i].src=a.gathered[i].data();
    }
    if(a.index_count&&a.index16){const auto* data=static_cast<const uint8_t*>(a.index_src);
        packet->indexBytes.assign(data,data+size_t(a.index_count)*(a.index16?2:4));}
#else
    packet->assembled=std::move(a);
#endif
    packet->textures=std::move(textures);
#ifdef BLACK_WASM_WEBGPU_NATIVE
    for(size_t i=0;i<native::kPacketSimpleMethods.size();++i)packet->simple[i]=s.simple[native::kPacketSimpleMethods[i]/4];
    packet->rs=s.rs;packet->tss=s.tss;
    // Packets reach the renderer in capture order (Backend::commands_ serializes
    // capture), so an unchanged vsc_version needs no second 3 KiB copy.
    static uint64_t s_lastPacketVsc=0;
    packet->vsc_version=s.vsc_version;
    packet->vscFresh=s.vsc_version!=s_lastPacketVsc;
    if(packet->vscFresh){packet->vertexConstants=s.vsc;s_lastPacketVsc=s.vsc_version;}
    packet->constants=constants;
#else
    packet->simple=s.simple;packet->rs=s.rs;packet->tss=s.tss;
    packet->vertexConstants=s.vsc;packet->constants=constants;
#endif
    pendingBytes+=sizeof(PendingDraw)
#ifndef BLACK_WASM_WEBGPU_NATIVE
        +packet->metadata.capacity()
#endif
        +packet->assembled.vertices.capacity()*sizeof(float)+packet->assembled.indices.capacity()*sizeof(uint32_t);
#ifdef BLACK_WASM_WEBGPU_NATIVE
    pendingBytes+=packet->indexBytes.capacity();
    for(const auto& bytes:packet->assembled.gathered)pendingBytes+=bytes.capacity();
#endif
    for(const auto& texture:packet->textures)for(const auto& level:texture.levels)pendingBytes+=level.bytes.capacity();
    pendingDraws.push_back(std::move(packet));
    if(pendingBytes>=kBatchBytes||pendingDraws.size()>=kBatchDraws)FlushWebDraws();
#ifdef BLACK_WEB_PROFILE
    Profile().drawProxy+=emscripten_get_now()-drawProxyStart;
    ++Profile().submitted;
#endif
    return true;
}

void ClearWebGPU(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t c, float z, uint32_t stencil) {
    if (flags & 0x100) return;
#ifdef BLACK_WASM_WEBGPU_NATIVE
    auto packet = native::AcquireDrawPacket();
    packet->isClear = true;
    packet->clear.state = {s.rt, s.zs, s.viewport};
    packet->clear.flags = flags;
    packet->clear.color = c;
    packet->clear.depth = z;
    packet->clear.stencil = stencil;
    packet->clear.count = count;
    if (count && rects) {
        packet->clear.rects.assign(rects, rects + count * 16);
    } else {
        packet->clear.rects.clear();
    }
    pendingBytes += sizeof(PendingDraw) + packet->clear.rects.capacity();
    pendingDraws.push_back(std::move(packet));
    if (pendingBytes >= kBatchBytes || pendingDraws.size() >= kBatchDraws) FlushWebDraws();
#else
    FlushWebDraws();
    native::Clear(s, count, rects, flags, c, z, stencil);
#endif
}

// Backend::commands_ serializes all producers and ordering boundaries. Every
// referenced byte belongs to this batch until the synchronous transfer returns.
void FlushWebDraws() {
    if(pendingDraws.empty())return;
    std::vector<std::unique_ptr<PendingDraw>> batch;
    batch.swap(pendingDraws);pendingBytes=0;
#ifdef BLACK_WASM_WEBGPU_NATIVE
    native::DrawBatch(batch);
#else
    using Wire=std::array<uint64_t,17>;
    static_assert(sizeof(Wire)==136);
    std::vector<Wire> records;records.reserve(batch.size());
    for(const auto& owned:batch){
        const auto& p=*owned;
        records.push_back({reinterpret_cast<uintptr_t>(p.metadata.c_str()),
            reinterpret_cast<uintptr_t>(p.vertex->c_str()),reinterpret_cast<uintptr_t>(p.fragment->c_str()),
            reinterpret_cast<uintptr_t>(p.assembled.vertices.data()),p.assembled.vertices.size()*sizeof(float),
            reinterpret_cast<uintptr_t>(p.assembled.indices.data()),p.assembled.indices.size()*sizeof(uint32_t),
            reinterpret_cast<uintptr_t>(p.vertexConstants.data()),reinterpret_cast<uintptr_t>(&p.constants),sizeof(p.constants),
            reinterpret_cast<uintptr_t>(p.simple.data()),sizeof(p.simple),reinterpret_cast<uintptr_t>(p.rs.data()),sizeof(p.rs),
            reinterpret_cast<uintptr_t>(p.tss.data()),sizeof(p.tss[0]),p.metadata.size()});
    }
    MAIN_THREAD_EM_ASM({
        const view=new DataView(HEAPU8.buffer);const base=Number($0);const count=Number($1);
        for(let draw=0;draw<count;draw++){
            const args=Array.from({length:17},(_,i)=>Number(view.getBigUint64(base+draw*136+i*8,true)));
        // Borrow immutable batch-owned bytes only during this synchronous call.
        // GuestRenderer consumes them into its staging/GPU buffers before return;
        // consumers must not retain these views beyond drawGuest.
        const bridge=Module.blackDrawBridge??=(()=>{
            const sources=new Map();let retainedBytes=0;
            const decoder=new TextDecoder('utf-8',{fatal:true});
            return {
                metadata(ptr,bytes){
                    return JSON.parse(decoder.decode(new Uint8Array(HEAPU8.buffer,Number(ptr),Number(bytes))));
                },
                words:(ptr,bytes)=>new Uint32Array(HEAPU8.buffer,Number(ptr),Number(bytes)/4),
                shader(id,ptr){
                    const cached=sources.get(id);
                    if(cached!==undefined){sources.delete(id);sources.set(id,cached);return cached;}
                    const text=UTF8ToString(ptr),bytes=text.length*2;
                    if(bytes<=16*1024*1024){
                        while(sources.size&&(sources.size>=512||retainedBytes+bytes>16*1024*1024)){
                            const oldest=sources.keys().next().value;retainedBytes-=sources.get(oldest).length*2;sources.delete(oldest);
                        }
                        sources.set(id,text);retainedBytes+=bytes;
                    }
                    return text;
                }
            };
        })();
        // Metadata is generated ASCII/numeric JSON with an explicit byte
        // length. Decode the immutable shared view without a NUL scan/copy.
        const command=bridge.metadata(args[0],args[16]);
        command.simple=bridge.words(args[10],args[11]);command.rs=bridge.words(args[12],args[13]);
        command.textures.forEach((texture,i)=>texture.tss=bridge.words(Number(args[14])+i*Number(args[15]),args[15]));
        command.vertexShader=bridge.shader(command.vertexShaderId,args[1]);command.fragmentShader=bridge.shader(command.fragmentShaderId,args[2]);
        command.vertices=new Uint8Array(HEAPU8.buffer,Number(args[3]),Number(args[4]));
        command.indices=new Uint32Array(HEAPU8.buffer,Number(args[5]),Number(args[6])/4);
        command.vertexConstants=new Uint8Array(HEAPU8.buffer,Number(args[7]),3072);
        command.drawConstants=new Uint8Array(HEAPU8.buffer,Number(args[8]),Number(args[9]));
        for(const texture of command.textures)for(const level of texture.uploads)level.bytes=new Uint8Array(HEAPU8.buffer,level.pointer,level.length);
        Module.blackGPU.drawGuest(command);

        }
    },records.data(),records.size());
#endif
}
void FlushAndPresentWebDraws(const Surface& front) {
    std::vector<std::unique_ptr<PendingDraw>> batch;
    batch.swap(pendingDraws);
    pendingBytes = 0;
#ifdef BLACK_WASM_WEBGPU_NATIVE
    native::PresentBatch(std::move(batch), front);
#else
    if (!batch.empty()) {
        FlushWebDraws();
    }
#endif
}
void NotePresent() {
    g_currentDrawFrame.fetch_add(1, std::memory_order_relaxed);
}
} // namespace gpu
