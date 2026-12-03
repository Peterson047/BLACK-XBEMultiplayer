// Browser-native WebGPU backend. All resource and draw state lives in Wasm.
// Emdawnwebgpu supplies the standard webgpu.h bindings; JS only boots the app
// and compiles a previously unseen HLSL program through the existing Slang tool.
#include "native_gpu.h"
#include "vertex_input.h"
#include "display_state.h"
#ifdef BLACK_WEB_MULTIPLAYER
#include "common/aspect.h"
#include "native_ui.h"
#include "app/app.h"
#endif
#include "kernel/kernel.h"
#include <webgpu/webgpu_cpp.h>
#include <emscripten.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <unordered_map>
#include <stdexcept>
#include <string>

EM_JS_DEPS(black_canvas_target, "$specialHTMLTargets");

namespace gpu::native {
namespace {
using namespace wgpu;
std::atomic<uint32_t> drawCount{0},presentCount{0};
std::atomic<bool> gpuFailure{false};
std::atomic<uint64_t> requestedDisplay{0};
// Internal render budget: percent of the output height, capped to a maximum height
// (0 = uncapped). Mirrors the desktop render_percent so HiDPI windows stay affordable.
std::atomic<uint32_t> renderPercent{100},renderMaxHeight{1080};

static em_proxying_queue* GetProxyQueue() {
    static em_proxying_queue* q = em_proxying_queue_create();
    return q;
}

void Owner(std::function<void()> fn) {
 if(emscripten_is_main_runtime_thread()){
  try{fn();}
  catch(const std::exception& e){EM_ASM({console.error("Owner main thread exception:",UTF8ToString($0));},e.what());throw;}
  return;
 }
 auto* q = GetProxyQueue();
 struct Task {std::function<void()> fn;std::exception_ptr error;};Task task{std::move(fn),{}};
 const auto callback=+[](void* p){
  auto&t=*static_cast<Task*>(p);
  try{t.fn();}
  catch(const std::exception& e){EM_ASM({console.error("Owner callback exception:",UTF8ToString($0));},e.what());t.error=std::current_exception();}
  catch(...){EM_ASM({console.error("Owner callback unknown exception");});t.error=std::current_exception();}
 };
 if(!emscripten_proxy_sync(q,emscripten_main_runtime_thread_id(),callback,&task)){
  EM_ASM({console.error("Owner: emscripten_proxy_sync returned 0!");});
  throw std::runtime_error("WebGPU owner queue unavailable");
 }
 if(task.error)std::rethrow_exception(task.error);
}
CompareFunction Compare(uint32_t n){static constexpr CompareFunction values[]={CompareFunction::Never,CompareFunction::Less,CompareFunction::Equal,CompareFunction::LessEqual,CompareFunction::Greater,CompareFunction::NotEqual,CompareFunction::GreaterEqual,CompareFunction::Always};return n>=0x200&&n<=0x207?values[n-0x200]:CompareFunction::LessEqual;}
StencilOperation Stencil(uint32_t n){switch(n){case 0:return StencilOperation::Zero;case 7681:return StencilOperation::Replace;case 7682:return StencilOperation::IncrementClamp;case 7683:return StencilOperation::DecrementClamp;case 5386:return StencilOperation::Invert;case 34055:return StencilOperation::IncrementWrap;case 34056:return StencilOperation::DecrementWrap;default:return StencilOperation::Keep;}}
BlendOperation Operation(uint32_t n){switch(n){case 32778:return BlendOperation::Subtract;case 32779:return BlendOperation::ReverseSubtract;case 32775:return BlendOperation::Min;case 32776:return BlendOperation::Max;default:return BlendOperation::Add;}}
BlendFactor Factor(uint32_t n,bool alpha){switch(n){case 0:return BlendFactor::Zero;case 1:return BlendFactor::One;case 768:return alpha?BlendFactor::SrcAlpha:BlendFactor::Src;case 769:return alpha?BlendFactor::OneMinusSrcAlpha:BlendFactor::OneMinusSrc;case 770:return BlendFactor::SrcAlpha;case 771:return BlendFactor::OneMinusSrcAlpha;case 772:return BlendFactor::DstAlpha;case 773:return BlendFactor::OneMinusDstAlpha;case 774:return alpha?BlendFactor::DstAlpha:BlendFactor::Dst;case 775:return alpha?BlendFactor::OneMinusDstAlpha:BlendFactor::OneMinusDst;case 776:return BlendFactor::SrcAlphaSaturated;case 32769:case 32771:return BlendFactor::Constant;case 32770:case 32772:return BlendFactor::OneMinusConstant;default:return BlendFactor::One;}}
TextureFormat Format(const char* n){std::string_view s(n);if(s=="bgra8unorm")return TextureFormat::BGRA8Unorm;if(s=="bc1-rgba-unorm")return TextureFormat::BC1RGBAUnorm;if(s=="bc2-rgba-unorm")return TextureFormat::BC2RGBAUnorm;if(s=="bc3-rgba-unorm")return TextureFormat::BC3RGBAUnorm;if(s=="r32float")return TextureFormat::R32Float;throw std::runtime_error("Native WebGPU texture format not supported: "+std::string(s));}
struct NativeProfile {
    double since = emscripten_get_now();
    double batchMs = 0;
    double presentMs = 0;
    double clearMs = 0;
    uint32_t batches = 0;
    uint32_t presents = 0;
    uint32_t clears = 0;
    uint32_t drawCalls = 0;
    uint32_t passes = 0;
    uint32_t copies = 0;
    uint32_t transientGroups = 0;
#ifdef BLACK_WEB_PROFILE
    // Per-phase renderer CPU time (ms) inside Draw/Present.
    double bindMs = 0, pipeMs = 0, dataMs = 0, groupMs = 0, encodeMs = 0;
    double submitMs = 0, uiMs = 0, blitMs = 0;
    uint32_t pipeHits = 0, groupCreates = 0, setGroups = 0, setVb = 0;
    uint64_t uniformHits = 0, uniformMisses = 0, stagedBytes = 0, vertexCacheBytes = 0;
    double uploadMs = 0;
#endif
};
static NativeProfile g_natProf;
#ifdef BLACK_WEB_PROFILE
#define BLACK_PROF_MARK(name) const double name=emscripten_get_now()
#define BLACK_PROF_ADD(field,from) g_natProf.field+=emscripten_get_now()-(from)
#define BLACK_PROF_COUNT(field) ++g_natProf.field
#else
#define BLACK_PROF_MARK(name) do{}while(0)
#define BLACK_PROF_ADD(field,from) do{}while(0)
#define BLACK_PROF_COUNT(field) do{}while(0)
#endif
// libc memcmp in Wasm compares a byte per iteration; this compares 32 bytes per
// iteration with plain i64 loads. Equality only, every byte is still checked.
inline bool SameBytes(const void* left,const void* right,size_t n){
 const auto*a=static_cast<const uint8_t*>(left);const auto*b=static_cast<const uint8_t*>(right);size_t i=0;
 for(;i+32<=n;i+=32){uint64_t x[4],y[4];std::memcpy(x,a+i,32);std::memcpy(y,b+i,32);if((x[0]^y[0])|(x[1]^y[1])|(x[2]^y[2])|(x[3]^y[3]))return false;}
 for(;i+8<=n;i+=8){uint64_t x,y;std::memcpy(&x,a+i,8);std::memcpy(&y,b+i,8);if(x!=y)return false;}
 for(;i<n;++i)if(a[i]!=b[i])return false;
 return true;
}
struct Span {Buffer buffer;uint64_t offset,size;};
template<uint32_t Method> uint32_t St(const DrawPacket&p){return p.simple[PacketSimpleSlot(Method)];}
class Ring {
 struct Chunk {Buffer buffer;std::vector<uint8_t> bytes;size_t used=0;};
 Device device;BufferUsage usage;size_t capacity,slot=0,index=0;std::array<std::vector<Chunk>,4> frames;
 struct Cached {bool valid=false;size_t chunk=0;Span span{};uint64_t hash=0;};
 std::array<Cached,1024> dedupe{}; // VC, draw constants and sampler bias, hashed with their domain.
 public:
 Ring(Device d,BufferUsage u,size_t size):device(d),usage(u|BufferUsage::CopyDst),capacity(size){}
 Span Put(const void* data,size_t length,size_t alignment){
  auto& chunks=frames[slot];
  for(;;++index){
   if(index==chunks.size()){
    const auto size=std::max(capacity,(length+alignment+65535)&~size_t(65535));
    BufferDescriptor desc{};desc.size=size;desc.usage=usage;
    chunks.push_back({device.CreateBuffer(&desc),std::vector<uint8_t>(size),0});
   }
   // Alignment need not be a power of two: vertex streams align to their stride
   // so a draw can address them through firstVertex/baseVertex.
   auto& c=chunks[index];const auto at=(c.used+alignment-1)/alignment*alignment;
   if(at+length>c.bytes.size())continue;
   std::memcpy(c.bytes.data()+at,data,length);c.used=(at+length+3)&~size_t(3);return {c.buffer,at,length};
  }
 }
 // Uniform blocks repeat within a frame (same material/surface constants on
 // many draws, not only consecutive ones). Reuse an identical staged block of
 // this frame: the table is only a hint, every hit is confirmed byte for byte.
 Span PutCached(const void* data,size_t length,size_t alignment,size_t domain){
  const auto* bytes=static_cast<const uint8_t*>(data);
  uint64_t h=0x9e3779b97f4a7c15ull^length^(uint64_t(domain)<<56);
  size_t i=0;
  for(;i+8<=length;i+=8){uint64_t w;std::memcpy(&w,bytes+i,8);h=(h^w)*0xff51afd7ed558ccdull;h^=h>>29;}
  for(;i<length;++i)h=(h^bytes[i])*0x100000001b3ull;
  auto& e=dedupe[(h^(h>>32))&(dedupe.size()-1)];
  if(e.valid&&e.hash==h&&e.span.size==length&&e.span.offset%alignment==0&&e.chunk<frames[slot].size()&&
     SameBytes(frames[slot][e.chunk].bytes.data()+e.span.offset,data,length))
   {BLACK_PROF_COUNT(uniformHits);return e.span;}
  BLACK_PROF_COUNT(uniformMisses);
  auto span=Put(data,length,alignment);e={true,index,span,h};return span;
 }
 void Upload(Queue q){for(auto&c:frames[slot])if(c.used){q.WriteBuffer(c.buffer,0,c.bytes.data(),c.used);
#ifdef BLACK_WEB_PROFILE
  g_natProf.stagedBytes+=c.used;
#endif
 }}
 void Next(){dedupe.fill({});slot=(slot+1)%frames.size();index=0;for(auto&c:frames[slot])c.used=0;}
};
using vertex::InputFormat;
Limits vertexLimits{}; // Published before Boot starts the guest threads.
struct Target {Texture texture;TextureView view;uint32_t address,w,h,gw,gh;bool depth;uint64_t written=0,read=0;};
struct Image {Texture texture;TextureView view;uint64_t version=0;bool initialized=false;};
struct Bound {TextureView view;Sampler sampler;uint8_t kind;float bias;bool transient=false;};
struct Pipeline {RenderPipeline pipeline;BindGroupLayout bindings;uint64_t id=0;};

struct PipelineKey {
    std::array<uint64_t, 64> v;
    bool operator==(const PipelineKey& o) const noexcept { return v == o.v; }
};
struct PipelineKeyHash {
    size_t operator()(const PipelineKey& k) const noexcept {
        uint64_t h = 14695981039346656037ull;
        for (uint64_t x : k.v) {
            h ^= x;
            h *= 1099511628211ull;
        }
        return size_t(h);
    }
};

struct GroupKey {
    std::array<uint64_t, 12> v;
    bool operator==(const GroupKey& o) const noexcept { return v == o.v; }
};
struct GroupKeyHash {
    size_t operator()(const GroupKey& k) const noexcept {
        uint64_t h = 14695981039346656037ull;
        for (uint64_t x : k.v) {
            h ^= x;
            h *= 1099511628211ull;
        }
        return size_t(h);
    }
};

struct Array7Hash {
    size_t operator()(const std::array<uint32_t, 7>& a) const noexcept {
        uint64_t h = 14695981039346656037ull;
        for (uint32_t x : a) {
            h ^= x;
            h *= 1099511628211ull;
        }
        return size_t(h);
    }
};

struct Array9Hash {
    size_t operator()(const std::array<uint32_t, 9>& a) const noexcept {
        uint64_t h = 14695981039346656037ull;
        for (uint32_t x : a) {
            h ^= x;
            h *= 1099511628211ull;
        }
        return size_t(h);
    }
};


class Renderer {
 public:
 Device device;Queue queue;Instance instance;wgpu::Surface surface;
 CommandEncoder encoder;RenderPassEncoder pass;TextureView passColor,passDepth;
 void* lastPipeline = nullptr;
 void* lastPassBindGroup = nullptr;
 uint32_t lastPassOffsets[3] = {~0u, ~0u, ~0u};
 uint32_t lastVpW = 0, lastVpH = 0;
 uint32_t lastScissorX = ~0u, lastScissorY = ~0u, lastScissorW = 0, lastScissorH = 0;
 uint32_t lastBlend = ~0u;
 uint32_t lastStencilRef = ~0u;
 struct FeedbackCopy { Texture texture; TextureView view; uint32_t w = 0, h = 0; };
 std::unordered_map<uint64_t,Target> targets;
 std::unordered_map<uint64_t,FeedbackCopy> feedbackCopies;
 std::unordered_map<std::array<uint32_t,7>,Image,Array7Hash> images;
 std::unordered_map<std::array<uint32_t,9>,Sampler,Array9Hash> samplers;
 std::unordered_map<uint32_t,ShaderModule> shaders;
 std::unordered_map<PipelineKey,Pipeline,PipelineKeyHash> pipelines;
 PipelineKey lastPipelineKey{};
 Pipeline* lastPipelinePtr = nullptr;
 struct PipelineMruEntry { PipelineKey key; Pipeline* ptr = nullptr; };
 std::array<PipelineMruEntry, 8> pipelineMru{};
 std::unordered_map<GroupKey,BindGroup,GroupKeyHash> groups;
 GroupKey lastGroupKey{}; BindGroup lastGroup;
 struct GroupMruEntry { GroupKey key; BindGroup group; };
 std::array<GroupMruEntry, 8> groupMru{};
 std::array<std::array<uint32_t,9>, 4> lastSamplerKey{};
 std::array<Sampler, 4> lastSampler{};
 std::array<std::array<uint32_t,7>, 4> lastImageKey{};
 std::array<Image*, 4> lastImagePtr{};
 void* lastVbBuffer[16]{};
 uint64_t lastVbOffset[16]{};
 uint64_t lastVbSize[16]{};
 uint64_t lastVscVersion=0; Span lastVcSpan{};
 decltype(State::vsc) currentVsc{}; uint64_t currentVscVersion=0;
 void* lastIbBuffer=nullptr; IndexFormat lastIbFormat=IndexFormat::Undefined;
 std::unordered_map<uint32_t,Pipeline> clearPipelines;
 Ring vertices,indices,uniforms;
 // These resources belong to one encoder, not to the persistent texture cache.
 // Retire only after Submit: destroying them while merely encoded is invalid.
 std::vector<Buffer> transientUploads;
 std::vector<Texture> transientTextures;
 RenderPipeline presenter,readbackBlitter;Sampler presentSampler,defaultSampler;Buffer lut;std::array<uint8_t,768> ramp{};
 bool rampDirty=true;BindGroup presentGroup;TextureView presentSourceView;
 Texture dummyWhiteTexture;TextureView dummyWhiteView;
 uint32_t width=640,height=480;float renderScaleX=1,renderScaleY=1;uint64_t nextPipeline=1;
 Renderer():device(Device::Acquire(emscripten_webgpu_get_device())),queue(device.GetQueue()),instance(CreateInstance()),vertices(device,BufferUsage::Vertex,4<<20),indices(device,BufferUsage::Index,2<<20),uniforms(device,BufferUsage::Uniform,4<<20){
  // The rendering owner is a worker, so its transferred canvas has no DOM.
  // Register it through Emscripten's documented special event target table.
  EM_ASM({specialHTMLTargets['!black-canvas']=Module['canvas'];});
  if(!device.GetLimits(&vertexLimits))throw std::runtime_error("WebGPU device limits unavailable");
  EmscriptenSurfaceSourceCanvasHTMLSelector canvas{};canvas.selector="!black-canvas";
  SurfaceDescriptor desc{};desc.nextInChain=&canvas;surface=instance.CreateSurface(&desc);
  for(size_t i=0;i<ramp.size();++i)ramp[i]=i%256;
  BufferDescriptor b{};b.size=4096;b.usage=BufferUsage::Uniform|BufferUsage::CopyDst;lut=device.CreateBuffer(&b);
  SamplerDescriptor sd{};sd.magFilter=sd.minFilter=FilterMode::Linear;presentSampler=device.CreateSampler(&sd);defaultSampler=presentSampler;
  TextureDescriptor td{};td.size={1,1,1};td.dimension=TextureDimension::e2D;td.format=TextureFormat::BGRA8Unorm;td.usage=TextureUsage::TextureBinding|TextureUsage::CopyDst;
  dummyWhiteTexture=device.CreateTexture(&td);dummyWhiteView=dummyWhiteTexture.CreateView();
  uint32_t white=0xFFFFFFFF;TexelCopyTextureInfo to{};to.texture=dummyWhiteTexture;TexelCopyBufferLayout layout{};layout.bytesPerRow=256;layout.rowsPerImage=1;Extent3D size{1,1,1};
  queue.WriteTexture(&to,&white,4,&layout,&size);
 }
 void Check(){if(gpuFailure.load(std::memory_order_relaxed))throw std::runtime_error("Native WebGPU stopped after device/validation failure");}
 void Resize(uint32_t w,uint32_t h){
  webdisplay::output.store((uint64_t(w)<<32)|h);
#ifdef BLACK_WEB_MULTIPLAYER
  ++game::g_monitor_moves;
#endif
  EM_ASM({console.log("Renderer::Resize", $0, $1);}, w, h);
  width=w;height=h;EM_ASM({Module.canvas.width=$0;Module.canvas.height=$1;},w,h);SurfaceConfiguration cfg{};cfg.device=device;cfg.format=TextureFormat::BGRA8Unorm;cfg.width=w;cfg.height=h;cfg.usage=TextureUsage::RenderAttachment;cfg.alphaMode=CompositeAlphaMode::Opaque;surface.Configure(&cfg);
  EM_ASM({console.log("Renderer::Resize done");});
 }
 void Begin(){Check();if(!encoder)encoder=device.CreateCommandEncoder();}
 void End(){
  if(pass){pass.End();pass=nullptr;passColor=nullptr;passDepth=nullptr;}
  lastPipeline=nullptr;
  lastPassBindGroup=nullptr;
  lastPassOffsets[0]=~0u;lastPassOffsets[1]=~0u;lastPassOffsets[2]=~0u;
  lastVpW=0;lastVpH=0;
  lastScissorX=~0u;lastScissorY=~0u;lastScissorW=0;lastScissorH=0;
  lastBlend=~0u;
  lastStencilRef=~0u;
  for(size_t i=0;i<16;++i){lastVbBuffer[i]=nullptr;lastVbOffset[i]=~0ull;lastVbSize[i]=0;}
  lastIbBuffer=nullptr;lastIbFormat=IndexFormat::Undefined;
 }
 Target* Describe(const gpu::Surface& s,bool depth){
  if(!s.header&&!s.data)return nullptr;
  uint32_t w=s.size?(s.size&4095)+1:1u<<((s.format>>20)&15),h=s.size?((s.size>>12)&4095)+1:1u<<((s.format>>24)&15);
  const uint32_t address=s.data<64*1024*1024?s.data|0x80000000:s.data;
  if(!address||!w||!h||w>8192||h>8192)throw std::runtime_error("Invalid native guest render target");
  const uint32_t gw=w,gh=h;
  const float sx=std::min(renderScaleX,float(vertexLimits.maxTextureDimension2D)/gw),sy=std::min(renderScaleY,float(vertexLimits.maxTextureDimension2D)/gh);
  w=std::max(1u,uint32_t(std::lround(gw*sx)));h=std::max(1u,uint32_t(std::lround(gh*sy)));
  const uint64_t key=(uint64_t(address)<<1)|(depth?1:0);
  auto it=targets.find(key);
  if(it!=targets.end()&&(it->second.w!=w||it->second.h!=h)){End();groups.clear();lastGroup=BindGroup{};transientTextures.push_back(it->second.texture);feedbackCopies.erase(key);targets.erase(it);it=targets.end();}
  if(it==targets.end()){
   TextureDescriptor td{};td.size={w,h,1};td.dimension=TextureDimension::e2D;td.format=depth?TextureFormat::Depth24PlusStencil8:TextureFormat::BGRA8Unorm;td.usage=TextureUsage::RenderAttachment|TextureUsage::TextureBinding|TextureUsage::CopySrc|TextureUsage::CopyDst;
   auto texture=device.CreateTexture(&td);it=targets.emplace(key,Target{texture,texture.CreateView(),address,w,h,gw,gh,depth}).first;
  }
  return &it->second;
 }
 ShaderModule Module(std::string_view wgsl){ShaderSourceWGSL source{};source.code=wgsl;ShaderModuleDescriptor d{};d.nextInChain=&source;return device.CreateShaderModule(&d);}
 ShaderModule Shader(const std::shared_ptr<const webshader::ShaderSource>& source,bool fragment){
  if(auto it=shaders.find(source->id);it!=shaders.end())return it->second;
  const char* code=reinterpret_cast<char*>(EM_ASM_PTR({
   try{const text=Module.blackCompileShader(UTF8ToString($0),!!$1);const bytes=new TextEncoder().encode(text);const p=Number(_malloc(bytes.length+1));HEAPU8.set(bytes,p);HEAPU8[p+bytes.length]=0;return p;}
   catch(e){Module.blackGPUError=String(e.stack||e);console.error(e);return 0;}
  },source->c_str(),fragment));
  if(!code)throw std::runtime_error("Native WebGPU shader compilation failed");
  auto shader=Module(code);free(const_cast<char*>(code));if(shaders.size()>=512)shaders.erase(shaders.begin());shaders.emplace(source->id,shader);return shader;
 }
 std::array<uint32_t,7> ImageKey(const TextureUpload&t){return {t.d.data,t.d.width,t.d.height,t.d.depth,t.d.levels,t.kind,t.d.format};}
 bool UploadNeeded(const TextureUpload&t) noexcept {return t.d.data!=0&&!t.levels.empty();}
 Bound Bind(unsigned stage,const TextureUpload&t,const std::array<uint32_t,kTssCount>&ss,Target*color,Target*depth){
  if(t.d.data==0)return {dummyWhiteView,defaultSampler,0,0.0f,false};
  Texture texture;TextureView view;bool transient=false;
  auto rtIt=targets.find((uint64_t(t.d.data)<<1)|(t.shadow?1:0));
  const bool rt=(rtIt!=targets.end());
  if(rt){
   auto& target=rtIt->second;texture=target.texture;view=target.view;
   if((color&&texture.Get()==color->texture.Get())||(depth&&texture.Get()==depth->texture.Get())){
    End();
    const uint64_t fbKey=(uint64_t(target.address)<<1)|(target.depth?1:0);
    auto& fb=feedbackCopies[fbKey];
    if(!fb.texture||fb.w!=target.w||fb.h!=target.h){
     TextureDescriptor d{};d.size={target.w,target.h,1};d.dimension=TextureDimension::e2D;d.format=target.depth?TextureFormat::Depth24PlusStencil8:TextureFormat::BGRA8Unorm;d.usage=TextureUsage::CopyDst|TextureUsage::TextureBinding;
     fb.texture=device.CreateTexture(&d);
     fb.view=fb.texture.CreateView();
     fb.w=target.w;fb.h=target.h;
    }
    TexelCopyTextureInfo from{},to{};from.texture=texture;to.texture=fb.texture;Extent3D size{target.w,target.h,1};encoder.CopyTextureToTexture(&from,&to,&size);
    texture=fb.texture;view=fb.view;transient=false;++g_natProf.copies;
   }
   lastImagePtr[stage]=nullptr;
  }else{
   auto key=ImageKey(t);
   Image* imgPtr=nullptr;
   if(lastImagePtr[stage]&&lastImageKey[stage]==key){
    imgPtr=lastImagePtr[stage];
   }else{
    imgPtr=&images[key];
    lastImageKey[stage]=key;
    lastImagePtr[stage]=imgPtr;
   }
   auto& image=*imgPtr;
   if(!image.texture){TextureDescriptor d{};d.size={t.d.width,t.d.height,t.kind==3?6:t.d.depth};d.dimension=t.kind==2?TextureDimension::e3D:TextureDimension::e2D;d.format=Format(t.format);d.mipLevelCount=t.d.levels;d.usage=TextureUsage::TextureBinding|TextureUsage::CopyDst|TextureUsage::CopySrc;image.texture=device.CreateTexture(&d);TextureViewDescriptor vd{};vd.dimension=t.kind==3?TextureViewDimension::Cube:t.kind==2?TextureViewDimension::e3D:TextureViewDimension::e2D;image.view=image.texture.CreateView(&vd);}
   if(!image.initialized||image.version!=t.version){
    End();if(t.levels.empty())throw std::runtime_error("Native texture revision has no upload data");
    const bool compressed=std::string_view(t.format).starts_with("bc");
    for(const auto& level:t.levels){
     const uint32_t rows=compressed?std::max(1u,(level.height+3)/4):level.height,pitch=(level.row_pitch+255)&~255u;
     BufferDescriptor b{};b.size=uint64_t(pitch)*rows*level.depth;b.usage=BufferUsage::CopySrc;b.mappedAtCreation=true;auto upload=device.CreateBuffer(&b);auto* ptr=static_cast<uint8_t*>(upload.GetMappedRange());
     for(uint32_t z=0;z<level.depth;++z)for(uint32_t y=0;y<rows;++y)std::memcpy(ptr+(size_t(z)*rows+y)*pitch,level.bytes.data()+(size_t(z)*rows+y)*level.row_pitch,level.row_pitch);
     upload.Unmap();TexelCopyBufferInfo from{};from.buffer=upload;from.layout.bytesPerRow=pitch;from.layout.rowsPerImage=rows;
     TexelCopyTextureInfo to{};to.texture=image.texture;to.mipLevel=level.level;to.origin={0,0,level.face};Extent3D size{compressed?(level.width+3)&~3u:level.width,compressed?(level.height+3)&~3u:level.height,level.depth};encoder.CopyBufferToTexture(&from,&to,&size);transientUploads.push_back(upload);
    }
    image.version=t.version;image.initialized=true;
   }
   texture=image.texture;view=image.view;
  }
  float bias=rt?0:std::bit_cast<float>(ss[6]);if(!std::isfinite(bias)||bias< -16||bias>15.99f)throw std::runtime_error("Native sampler LOD bias outside range");
  if(t.shadow)throw std::runtime_error("Native shadow border sampling not implemented");
  std::array<uint32_t,9> key{};std::copy_n(ss.begin(),9,key.begin());key[6]=0;
  Sampler sampler;
  if(lastSampler[stage] && lastSamplerKey[stage]==key){
   sampler=lastSampler[stage];
  }else{
   auto it=samplers.find(key);
   if(it!=samplers.end()){
    sampler=it->second;
   }else{
    auto address=[](uint32_t n){if(n==4)throw std::runtime_error("Native border addressing not implemented");return n==2?AddressMode::MirrorRepeat:n==3||n==5?AddressMode::ClampToEdge:AddressMode::Repeat;};
    SamplerDescriptor d{};d.addressModeU=address(ss[0]);d.addressModeV=address(ss[1]);d.addressModeW=address(ss[2]);d.magFilter=ss[3]>=2?FilterMode::Linear:FilterMode::Nearest;d.minFilter=ss[4]>=2?FilterMode::Linear:FilterMode::Nearest;d.mipmapFilter=ss[5]==2?MipmapFilterMode::Linear:MipmapFilterMode::Nearest;d.lodMinClamp=ss[7];d.lodMaxClamp=ss[5]?32:0;d.maxAnisotropy=ss[3]==3||ss[4]==3?std::clamp(ss[8],1u,16u):1;
    sampler=device.CreateSampler(&d);
    samplers.emplace(key,sampler);
   }
   lastSamplerKey[stage]=key;lastSampler[stage]=sampler;
  }
  return {view,sampler,t.kind,bias,transient};
 }
 Pipeline& GetPipeline(const DrawPacket&p,Target*color,Target*depth,const std::array<Bound,4>&bound){
  PipelineKey key{};
  key.v[0]=p.vertex->id;key.v[1]=p.fragment->id;key.v[2]=p.assembled.regs;
  key.v[3]=p.assembled.buffers[0].stride;key.v[4]=uint64_t(p.assembled.topology);
  key.v[5]=p.assembled.strip;key.v[6]=bool(color);key.v[7]=bool(depth);
  key.v[8]=std::bit_cast<uint32_t>(p.depthBias);key.v[9]=std::bit_cast<uint32_t>(p.depthSlope);
  static constexpr uint32_t kSimpleIdx[]={0x358,0x304,0x344,0x348,0x350,0x35c,0x354,0x364,0x374,0x378,0x36c,0x360};
  static_assert(kPacketSimpleMethods[0]==kSimpleIdx[0]&&kPacketSimpleMethods[11]==kSimpleIdx[11]);
  for(size_t i=0;i<12;++i)key.v[10+i]=p.simple[i];
  key.v[22]=p.rs[143];key.v[23]=p.rs[144];key.v[24]=p.rs[145];key.v[25]=p.rs[147];
  for(size_t i=0;i<4;++i)key.v[26+i]=bound[i].kind;
  key.v[30]=p.assembled.buffer_count;key.v[31]=uint32_t(p.assembled.index16)|(uint32_t(p.assembled.index_count!=0)<<1);
  for(unsigned i=0;i<16;++i){key.v[32+i]=i<p.assembled.buffer_count?p.assembled.buffers[i].stride:0;
   if(p.assembled.regs&(1u<<i)){const auto&e=p.assembled.elements[i];key.v[48+i]=uint32_t(e.format)|(uint32_t(e.buffer)<<8)|(uint32_t(e.offset)<<16);}}
  if(lastPipelinePtr && lastPipelineKey==key)return *lastPipelinePtr;
  for(size_t i=0;i<8;++i){
   if(pipelineMru[i].ptr&&pipelineMru[i].key==key){
    lastPipelineKey=key;lastPipelinePtr=pipelineMru[i].ptr;
    if(i>0){
     auto hit=pipelineMru[i];
     for(size_t j=i;j>0;--j)pipelineMru[j]=pipelineMru[j-1];
     pipelineMru[0]=hit;
    }
    return *lastPipelinePtr;
   }
  }
  if(auto it=pipelines.find(key);it!=pipelines.end()){
   lastPipelineKey=key;lastPipelinePtr=&it->second;
   for(size_t j=7;j>0;--j)pipelineMru[j]=pipelineMru[j-1];
   pipelineMru[0]={key,lastPipelinePtr};
   return *lastPipelinePtr;
  }
  std::array<BindGroupLayoutEntry,11> entries{};entries[0].binding=0;entries[0].visibility=ShaderStage::Vertex|ShaderStage::Fragment;entries[0].buffer.type=BufferBindingType::Uniform;entries[0].buffer.hasDynamicOffset=true;entries[1]=entries[0];entries[1].binding=1;entries[2]=entries[0];entries[2].binding=10;entries[2].visibility=ShaderStage::Fragment;
  for(unsigned i=0;i<4;++i){auto&e=entries[3+i*2];e.binding=2+i;e.visibility=ShaderStage::Fragment;e.texture.sampleType=TextureSampleType::Float;e.texture.viewDimension=bound[i].kind==3?TextureViewDimension::Cube:bound[i].kind==2?TextureViewDimension::e3D:TextureViewDimension::e2D;auto&s=entries[4+i*2];s.binding=6+i;s.visibility=ShaderStage::Fragment;s.sampler.type=SamplerBindingType::Filtering;}
  BindGroupLayoutDescriptor bd{};bd.entryCount=entries.size();bd.entries=entries.data();auto bindings=device.CreateBindGroupLayout(&bd);PipelineLayoutDescriptor ld{};ld.bindGroupLayoutCount=1;ld.bindGroupLayouts=&bindings;auto layout=device.CreatePipelineLayout(&ld);
  std::array<std::vector<VertexAttribute>,16> attributes;
  std::array<VertexBufferLayout,16> vb{};
  for(unsigned r=0;r<16;++r)if((p.assembled.regs>>r)&1){const auto&e=p.assembled.elements[r];
   VertexAttribute attribute{};attribute.format=InputFormat(e.format).format;attribute.offset=e.offset;attribute.shaderLocation=r;attributes[e.buffer].push_back(attribute);}
  for(unsigned i=0;i<p.assembled.buffer_count;++i){vb[i].arrayStride=p.assembled.buffers[i].stride;vb[i].stepMode=VertexStepMode::Vertex;vb[i].attributeCount=attributes[i].size();vb[i].attributes=attributes[i].data();}
  const uint32_t cw=St<0x358>(p);BlendState blend{};blend.color={Operation(St<0x350>(p)),Factor(St<0x344>(p),false),Factor(St<0x348>(p),false)};blend.alpha={Operation(St<0x350>(p)),Factor(St<0x344>(p),true),Factor(St<0x348>(p),true)};
  ColorTargetState target{};target.format=TextureFormat::BGRA8Unorm;target.writeMask=ColorWriteMask(((cw>>16)&1)|(((cw>>8)&1)<<1)|((cw&1)<<2)|(((cw>>24)&1)<<3));target.blend=St<0x304>(p)?&blend:nullptr;
  FragmentState fs{};fs.module=Shader(p.fragment,true);fs.entryPoint="main";fs.targetCount=color?1:0;fs.targets=color?&target:nullptr;
  DepthStencilState ds{};ds.format=TextureFormat::Depth24PlusStencil8;ds.depthWriteEnabled=bool(p.rs[143]&&St<0x35c>(p));ds.depthCompare=p.rs[143]?Compare(St<0x354>(p)):CompareFunction::Always;
  ds.stencilFront.compare=p.rs[144]?Compare(St<0x364>(p)):CompareFunction::Always;ds.stencilFront.failOp=p.rs[144]?Stencil(p.rs[145]):StencilOperation::Keep;ds.stencilFront.depthFailOp=p.rs[144]?Stencil(St<0x374>(p)):StencilOperation::Keep;ds.stencilFront.passOp=p.rs[144]?Stencil(St<0x378>(p)):StencilOperation::Keep;ds.stencilBack=ds.stencilFront;ds.stencilReadMask=p.rs[144]?St<0x36c>(p)&255:255;ds.stencilWriteMask=p.rs[144]?St<0x360>(p)&255:0;ds.depthBias=p.assembled.topology==Topology::Triangles?int32_t(p.depthBias):0;ds.depthBiasSlopeScale=p.assembled.topology==Topology::Triangles?p.depthSlope:0;
  RenderPipelineDescriptor pd{};pd.layout=layout;pd.vertex.module=Shader(p.vertex,false);pd.vertex.entryPoint="main";pd.vertex.bufferCount=p.assembled.buffer_count;pd.vertex.buffers=vb.data();pd.fragment=&fs;pd.depthStencil=depth?&ds:nullptr;
  pd.primitive.topology=p.assembled.topology==Topology::Lines?(p.assembled.strip?PrimitiveTopology::LineStrip:PrimitiveTopology::LineList):(p.assembled.strip?PrimitiveTopology::TriangleStrip:PrimitiveTopology::TriangleList);pd.primitive.frontFace=p.rs[147]==0x900?FrontFace::CCW:FrontFace::CW;pd.primitive.cullMode=p.rs[147]&&p.assembled.topology==Topology::Triangles?CullMode::Back:CullMode::None;if(p.assembled.strip&&p.assembled.index_count)pd.primitive.stripIndexFormat=p.assembled.index16?IndexFormat::Uint16:IndexFormat::Uint32;
  if(pipelines.size()>=4096){groups.clear();lastGroup=BindGroup{};for(auto& m:groupMru)m={};pipelines.clear();lastPipelinePtr=nullptr;for(auto& m:pipelineMru)m={};}
  auto& created=pipelines.emplace(key,Pipeline{device.CreateRenderPipeline(&pd),bindings,nextPipeline++}).first->second;
  lastPipelineKey=key;lastPipelinePtr=&created;
  for(size_t j=7;j>0;--j)pipelineMru[j]=pipelineMru[j-1];
  pipelineMru[0]={key,&created};
  return created;
 }
 void Draw(const DrawPacket&p){
  // Absorb a fresh vertex-constant block before any early return: later packets
  // of the same vsc_version carry no copy of their own.
  if(p.vscFresh){currentVsc=p.vertexConstants;currentVscVersion=p.vsc_version;}
  else if(p.vsc_version!=currentVscVersion)throw std::runtime_error("Native WebGPU vertex constants out of capture order");
  Begin();
  if(p.assembled.topology==Topology::Points||p.rs[139]==0x1b01||St<0x17cc>(p))throw std::runtime_error("Native WebGPU point/wireframe/occlusion draw not implemented");
  Target*color=Describe(p.rt,false),*depth=p.rs[143]||p.rs[144]?Describe(p.zs,true):nullptr;if(!color&&!depth)return;
  auto&t=*(color?color:depth);uint32_t x0=p.viewport.x,y0=p.viewport.y,x1=x0+p.viewport.w,y1=y0+p.viewport.h;
  if(p.clipped){x0=std::max(x0,p.scissor[0]);y0=std::max(y0,p.scissor[1]);x1=std::min(x1,p.scissor[2]);y1=std::min(y1,p.scissor[3]);}
  x0=uint32_t(double(x0)*t.w/t.gw);x1=uint32_t(double(x1)*t.w/t.gw);y0=uint32_t(double(y0)*t.h/t.gh);y1=uint32_t(double(y1)*t.h/t.gh);
  x0=std::min(t.w,x0);y0=std::min(t.h,y0);x1=std::max(x0,std::min(t.w,x1));y1=std::max(y0,std::min(t.h,y1));if(x0==x1||y0==y1)return;
  BLACK_PROF_MARK(profBind);
  for(const auto&tex:p.textures)if(UploadNeeded(tex))End();
  std::array<Bound,4> bound;for(unsigned i=0;i<4;++i)bound[i]=Bind(i,p.textures[i],p.tss[i],color,depth);
  BLACK_PROF_ADD(bindMs,profBind);BLACK_PROF_MARK(profPipe);
  auto&pipeline=GetPipeline(p,color,depth,bound);std::array<Span,16> vb{};
  BLACK_PROF_ADD(pipeMs,profPipe);BLACK_PROF_MARK(profData);
  // A single stream is staged at a multiple of its stride and bound once per
  // ring chunk; the draw addresses it with firstVertex/baseVertex instead of a
  // SetVertexBuffer per draw. Several streams keep per-draw offsets.
  const uint32_t stride0=p.assembled.buffers[0].stride;
  for(unsigned i=0;i<p.assembled.buffer_count;++i){const auto&b=p.assembled.buffers[i];vb[i]=CachedVertices(p.vertexOrigin[i],b.src,b.bytes);}
  const bool packedVb=p.assembled.buffer_count==1&&!vb[0].buffer&&stride0&&stride0%4==0;
  for(unsigned i=0;i<p.assembled.buffer_count;++i)if(!vb[i].buffer){const auto&b=p.assembled.buffers[i];vb[i]=vertices.Put(b.src,b.bytes,packedVb?stride0:16);}
  const int64_t firstVertex=packedVb?int64_t(vb[0].offset/stride0):0;
  Span ib{};if(p.assembled.index_count)ib=indices.Put(p.indexBytes.empty()?p.assembled.index_src:p.indexBytes.data(),size_t(p.assembled.index_count)*(p.assembled.index16?2:4),4);
  Span vc;
  if(p.vsc_version&&p.vsc_version==lastVscVersion){vc=lastVcSpan;}
  else{vc=uniforms.PutCached(currentVsc.data(),sizeof(currentVsc),256,0);lastVscVersion=p.vsc_version;lastVcSpan=vc;}
  auto dc=uniforms.PutCached(&p.constants,sizeof(p.constants),256,1);
  std::array<float,4> bias;for(unsigned i=0;i<4;++i)bias[i]=bound[i].bias;auto bc=uniforms.PutCached(bias.data(),sizeof(bias),256,2);
  BLACK_PROF_ADD(dataMs,profData);BLACK_PROF_MARK(profGroup);
  GroupKey groupKey{};
  groupKey.v[0]=pipeline.id;
  groupKey.v[1]=uintptr_t(vc.buffer.Get());
  groupKey.v[2]=uintptr_t(dc.buffer.Get());
  groupKey.v[3]=uintptr_t(bc.buffer.Get());
  bool transient=false;
  for(unsigned i=0;i<4;++i){
   groupKey.v[4+i*2]=uintptr_t(bound[i].view.Get());
   groupKey.v[5+i*2]=uintptr_t(bound[i].sampler.Get());
   transient|=bound[i].transient;
  }
  BindGroup group;
  if(!transient){
   if(lastGroup&&lastGroupKey==groupKey){
    group=lastGroup;
   }else{
    for(size_t i=0;i<8;++i){
     if(groupMru[i].group&&groupMru[i].key==groupKey){
      group=groupMru[i].group;
      lastGroupKey=groupKey;
      lastGroup=group;
      if(i>0){
       auto hit=groupMru[i];
       for(size_t j=i;j>0;--j)groupMru[j]=groupMru[j-1];
       groupMru[0]=hit;
      }
      break;
     }
    }
    if(!group){
     auto it=groups.find(groupKey);
     if(it!=groups.end()){
      group=it->second;
      lastGroupKey=groupKey;
      lastGroup=group;
      for(size_t j=7;j>0;--j)groupMru[j]=groupMru[j-1];
      groupMru[0]={groupKey,group};
     }
    }
   }
  }
  if(!group){
   std::array<BindGroupEntry,11> entries{};entries[0].binding=0;entries[0].buffer=vc.buffer;entries[0].size=vc.size;entries[1].binding=1;entries[1].buffer=dc.buffer;entries[1].size=dc.size;entries[2].binding=10;entries[2].buffer=bc.buffer;entries[2].size=bc.size;
   for(unsigned i=0;i<4;++i){entries[3+i*2].binding=2+i;entries[3+i*2].textureView=bound[i].view;entries[4+i*2].binding=6+i;entries[4+i*2].sampler=bound[i].sampler;}
   BindGroupDescriptor d{};d.layout=pipeline.bindings;d.entryCount=entries.size();d.entries=entries.data();group=device.CreateBindGroup(&d);
   BLACK_PROF_COUNT(groupCreates);
   if(!transient){
    if(groups.size()>=8192){groups.clear();lastGroup=BindGroup{};for(auto& m:groupMru)m={};}
    groups.emplace(groupKey,group);
    lastGroupKey=groupKey;
    lastGroup=group;
    for(size_t j=7;j>0;--j)groupMru[j]=groupMru[j-1];
    groupMru[0]={groupKey,group};
   }else{
    ++g_natProf.transientGroups;
   }
  }
  BLACK_PROF_ADD(groupMs,profGroup);BLACK_PROF_MARK(profEncode);
  const auto cv=color?color->view:TextureView{},dv=depth?depth->view:TextureView{};
  if(pass&&(cv.Get()!=passColor.Get()||dv.Get()!=passDepth.Get()))End();
  if(!pass){RenderPassColorAttachment ca{};ca.view=cv;ca.loadOp=LoadOp::Load;ca.storeOp=StoreOp::Store;RenderPassDepthStencilAttachment da{};da.view=dv;da.depthLoadOp=da.stencilLoadOp=LoadOp::Load;da.depthStoreOp=da.stencilStoreOp=StoreOp::Store;da.depthClearValue=1.0f;da.stencilClearValue=0;RenderPassDescriptor d{};d.colorAttachmentCount=color?1:0;d.colorAttachments=color?&ca:nullptr;d.depthStencilAttachment=depth?&da:nullptr;pass=encoder.BeginRenderPass(&d);passColor=cv;passDepth=dv;++g_natProf.passes;}
  if(pipeline.pipeline.Get()!=lastPipeline){pass.SetPipeline(pipeline.pipeline);lastPipeline=pipeline.pipeline.Get();}
  uint32_t offsets[]={uint32_t(vc.offset),uint32_t(dc.offset),uint32_t(bc.offset)};
  if(group.Get()!=lastPassBindGroup||offsets[0]!=lastPassOffsets[0]||offsets[1]!=lastPassOffsets[1]||offsets[2]!=lastPassOffsets[2]){
   pass.SetBindGroup(0,group,3,offsets);BLACK_PROF_COUNT(setGroups);
   lastPassBindGroup=group.Get();
   lastPassOffsets[0]=offsets[0];lastPassOffsets[1]=offsets[1];lastPassOffsets[2]=offsets[2];
  }
  if(packedVb){
   if(vb[0].buffer.Get()!=lastVbBuffer[0]||lastVbOffset[0]!=0||lastVbSize[0]!=kWholeSize){
    pass.SetVertexBuffer(0,vb[0].buffer,0,kWholeSize);BLACK_PROF_COUNT(setVb);
    lastVbBuffer[0]=vb[0].buffer.Get();lastVbOffset[0]=0;lastVbSize[0]=kWholeSize;
   }
  }else for(unsigned i=0;i<p.assembled.buffer_count;++i){
   if(vb[i].buffer.Get()!=lastVbBuffer[i]||vb[i].offset!=lastVbOffset[i]||vb[i].size!=lastVbSize[i]){
    pass.SetVertexBuffer(i,vb[i].buffer,vb[i].offset,vb[i].size);BLACK_PROF_COUNT(setVb);
    lastVbBuffer[i]=vb[i].buffer.Get();
    lastVbOffset[i]=vb[i].offset;
    lastVbSize[i]=vb[i].size;
   }
  }
  if(t.w!=lastVpW||t.h!=lastVpH){pass.SetViewport(0,0,t.w,t.h,0,1);lastVpW=t.w;lastVpH=t.h;}
  const uint32_t sw=x1-x0,sh=y1-y0;
  if(x0!=lastScissorX||y0!=lastScissorY||sw!=lastScissorW||sh!=lastScissorH){pass.SetScissorRect(x0,y0,sw,sh);lastScissorX=x0;lastScissorY=y0;lastScissorW=sw;lastScissorH=sh;}
  const auto c=St<0x34c>(p);
  if(c!=lastBlend){Color blend{double((c>>16)&255)/255,double((c>>8)&255)/255,double(c&255)/255,double(c>>24)/255};pass.SetBlendConstant(&blend);lastBlend=c;}
  const uint32_t sref=St<0x368>(p)&255;
  if(sref!=lastStencilRef){pass.SetStencilReference(sref);lastStencilRef=sref;}
  if(ib.buffer){
   // Index ring chunks are bound once; each draw starts at its own firstIndex.
   const auto format=p.assembled.index16?IndexFormat::Uint16:IndexFormat::Uint32;const uint32_t indexBytes=p.assembled.index16?2:4;
   if(ib.buffer.Get()!=lastIbBuffer||format!=lastIbFormat){pass.SetIndexBuffer(ib.buffer,format,0,kWholeSize);lastIbBuffer=ib.buffer.Get();lastIbFormat=format;}
   const int64_t baseVertex=int64_t(p.assembled.base_vertex)+firstVertex;
   if(ib.offset%indexBytes||baseVertex<INT32_MIN||baseVertex>INT32_MAX)throw std::runtime_error("Native WebGPU index staging out of range");
   pass.DrawIndexed(p.assembled.index_count,1,uint32_t(ib.offset/indexBytes),int32_t(baseVertex));
  }else pass.Draw(p.assembled.draw_count?p.assembled.draw_count:p.assembled.vertex_count,1,uint32_t(firstVertex),0);
  if(color)++color->written;++drawCount;++g_natProf.drawCalls;
  BLACK_PROF_ADD(encodeMs,profEncode);
 }
 void Submit(){End();if(!encoder)return;BLACK_PROF_MARK(profSubmit);vertices.Upload(queue);indices.Upload(queue);uniforms.Upload(queue);BLACK_PROF_ADD(uploadMs,profSubmit);auto cmd=encoder.Finish();queue.Submit(1,&cmd);BLACK_PROF_ADD(submitMs,profSubmit);
  // Submitted work retains its native references until completion. Explicit
  // destroy releases allocations promptly without relying on JS heap pressure.
  for(auto& buffer:transientUploads)buffer.Destroy();transientUploads.clear();
  for(auto& texture:transientTextures)texture.Destroy();transientTextures.clear();
  encoder=nullptr;vertices.Next();indices.Next();uniforms.Next();lastVscVersion=0;}
 void Clear(const ClearTargets&s,uint32_t count,const uint8_t*rects,uint32_t flags,uint32_t c,float z,uint32_t stencil);
 Texture ReadbackTexture(const Target& target){
  if(target.w==target.gw&&target.h==target.gh)return target.texture;
  if(!readbackBlitter){
   auto module=Module(R"WGSL(
struct V{@builtin(position)p:vec4f,@location(0)uv:vec2f};
@vertex fn vs(@builtin(vertex_index)i:u32)->V{let p=array<vec2f,3>(vec2f(-1,-1),vec2f(3,-1),vec2f(-1,3));var o:V;o.p=vec4f(p[i],0,1);o.uv=vec2f((p[i].x+1)*.5,(1-p[i].y)*.5);return o;}
@group(0)@binding(0)var image:texture_2d<f32>;@group(0)@binding(1)var smp:sampler;
@fragment fn fs(i:V)->@location(0)vec4f{return textureSampleLevel(image,smp,i.uv,0);}
)WGSL");
   ColorTargetState ct{};ct.format=TextureFormat::BGRA8Unorm;FragmentState fs{};fs.module=module;fs.entryPoint="fs";fs.targetCount=1;fs.targets=&ct;
   RenderPipelineDescriptor pd{};pd.vertex.module=module;pd.vertex.entryPoint="vs";pd.fragment=&fs;pd.primitive.topology=PrimitiveTopology::TriangleList;readbackBlitter=device.CreateRenderPipeline(&pd);
  }
  TextureDescriptor td{};td.size={target.gw,target.gh,1};td.dimension=TextureDimension::e2D;td.format=TextureFormat::BGRA8Unorm;td.usage=TextureUsage::RenderAttachment|TextureUsage::CopySrc;
  auto texture=device.CreateTexture(&td);
  std::array<BindGroupEntry,2> entries{};entries[0].binding=0;entries[0].textureView=target.view;entries[1].binding=1;entries[1].sampler=presentSampler;
  BindGroupDescriptor bg{};bg.layout=readbackBlitter.GetBindGroupLayout(0);bg.entryCount=entries.size();bg.entries=entries.data();auto group=device.CreateBindGroup(&bg);
  RenderPassColorAttachment ca{};ca.view=texture.CreateView();ca.loadOp=LoadOp::Clear;ca.storeOp=StoreOp::Store;
  RenderPassDescriptor rd{};rd.colorAttachmentCount=1;rd.colorAttachments=&ca;auto down=encoder.BeginRenderPass(&rd);down.SetPipeline(readbackBlitter);down.SetBindGroup(0,group);down.Draw(3);down.End();transientTextures.push_back(texture);return texture;
 }
 void Present(const gpu::Surface& front);
 // Static guest vertex streams: most meshes are identical every frame, yet the
 // ring re-staged and re-uploaded them (megabytes per frame). A stream seen
 // with identical bytes on two captures gets its own GPU buffer; any byte
 // difference falls back to the ring and retires the buffer after Submit.
 struct VertexCacheEntry {Buffer buffer;std::vector<uint8_t> bytes;uint64_t lastFrame=0;uint32_t changes=0;bool dynamic=false,seen=false;};
 struct VertexCacheKey {const uint8_t* origin;size_t bytes;bool operator==(const VertexCacheKey&)const=default;};
 struct VertexCacheHash {size_t operator()(const VertexCacheKey&k)const noexcept{return std::hash<const void*>{}(k.origin)^(k.bytes*0x9e3779b97f4a7c15ull);}};
 std::unordered_map<VertexCacheKey,VertexCacheEntry,VertexCacheHash> vertexCache;
 size_t vertexCacheBytes=0;uint64_t frameNumber=1;
 static constexpr size_t kVertexCacheBudget=64u<<20,kVertexCacheEntries=4096,kVertexCacheMin=1024;
 void RetireVertexEntry(VertexCacheEntry& e){if(e.buffer){transientUploads.push_back(e.buffer);e.buffer=nullptr;}vertexCacheBytes-=e.bytes.size();e.bytes.clear();e.bytes.shrink_to_fit();}
 Span CachedVertices(const uint8_t* origin,const uint8_t* data,size_t bytes){
  if(!origin||bytes<kVertexCacheMin||bytes%4||bytes>kVertexCacheBudget/4)return {};
  // Keys seen once (transient addresses: dynamic rings, DrawUP data) also take
  // an entry; bound the table here, not only when a key comes back.
  if(vertexCache.size()>=kVertexCacheEntries&&!vertexCache.count(VertexCacheKey{origin,bytes}))EvictVertices(0);
  auto [it,inserted]=vertexCache.try_emplace(VertexCacheKey{origin,bytes});auto& e=it->second;
  e.lastFrame=frameNumber;
  if(e.dynamic)return {};
  if(!inserted&&e.bytes.size()==bytes&&SameBytes(e.bytes.data(),data,bytes)){
   if(!e.buffer){BufferDescriptor d{};d.size=bytes;d.usage=BufferUsage::Vertex|BufferUsage::CopyDst;e.buffer=device.CreateBuffer(&d);queue.WriteBuffer(e.buffer,0,data,bytes);}
#ifdef BLACK_WEB_PROFILE
   g_natProf.vertexCacheBytes+=bytes;
#endif
   return {e.buffer,0,bytes};
  }
  // A key seen once (often a transient address) costs no copy; on the second
  // capture remember the bytes; identical bytes on the third get a GPU buffer.
  if(inserted||!e.seen){e.seen=true;return {};}
  const bool changed=!e.bytes.empty();RetireVertexEntry(e);
  if(changed&&++e.changes>=3){e.dynamic=true;return {};} // rewritten repeatedly: not worth comparing
  if(vertexCacheBytes+bytes>kVertexCacheBudget||vertexCache.size()>kVertexCacheEntries)EvictVertices(bytes);
  e.bytes.assign(data,data+bytes);vertexCacheBytes+=bytes;return {};
 }
 void EvictVertices(size_t need){
  // Rare: drop entries unused for the longest time until the budget fits.
  std::vector<std::pair<uint64_t,VertexCacheKey>> order;order.reserve(vertexCache.size());
  for(auto& [key,entry]:vertexCache)if(entry.lastFrame!=frameNumber)order.push_back({entry.lastFrame,key});
  std::sort(order.begin(),order.end(),[](const auto&a,const auto&b){return a.first<b.first;});
  for(const auto& [frame,key]:order){
   if(vertexCacheBytes+need<=kVertexCacheBudget*3/4&&vertexCache.size()<=kVertexCacheEntries*3/4)break;
   auto it=vertexCache.find(key);RetireVertexEntry(it->second);vertexCache.erase(it);
  }
 }
};
std::unique_ptr<Renderer> renderer;
Renderer& GPU(){if(!renderer)throw std::runtime_error("Native WebGPU has not been initialized");return *renderer;}
void Renderer::Clear(const ClearTargets&s,uint32_t count,const uint8_t*rects,uint32_t flags,uint32_t argb,float z,uint32_t stencil){
 End();Begin();auto*color=flags&0xf0?Describe(s.rt,false):nullptr;auto*depth=flags&3?Describe(s.zs,true):nullptr;if(!color&&!depth)return;
 auto&t=*(color?color:depth);if(color&&depth&&(color->w!=depth->w||color->h!=depth->h))throw std::runtime_error("Native clear target extents differ");
 std::vector<std::array<uint32_t,4>> clipped;
 const auto sx=[&](double x){return uint32_t(std::clamp(x*t.w/t.gw,0.,double(t.w)));};
 const auto sy=[&](double y){return uint32_t(std::clamp(y*t.h/t.gh,0.,double(t.h)));};
 for(uint32_t i=0;i<count;++i){std::array<int32_t,4>r;std::memcpy(r.data(),rects+i*16,16);std::array<uint32_t,4>c{sx(r[0]),sy(r[1]),sx(r[2]),sy(r[3])};if(c[2]>c[0]&&c[3]>c[1])clipped.push_back(c);}
 if(!count){const auto&v=s.viewport;std::array<uint32_t,4>r{sx(v.x),sy(v.y),sx(double(v.x)+v.w),sy(double(v.y)+v.h)};if(r[2]>r[0]&&r[3]>r[1])clipped.push_back(r);}
 if(clipped.empty())clipped.push_back({0,0,t.w,t.h});
 bool whole=clipped.size()==1&&clipped[0]==std::array<uint32_t,4>{0,0,t.w,t.h},clearDepth=depth&&(flags&1),clearStencil=depth&&(flags&2);
 const float safeZ=(!std::isfinite(z)||!clearDepth)?1.0f:std::clamp(z,0.0f,1.0f);
 Color value{double((argb>>16)&255)/255,double((argb>>8)&255)/255,double(argb&255)/255,double(argb>>24)/255};
 RenderPassColorAttachment ca{};if(color){ca.view=color->view;ca.loadOp=whole?LoadOp::Clear:LoadOp::Load;ca.storeOp=StoreOp::Store;ca.clearValue=value;}
 RenderPassDepthStencilAttachment da{};if(depth){da.view=depth->view;da.depthLoadOp=whole&&clearDepth?LoadOp::Clear:LoadOp::Load;da.depthStoreOp=StoreOp::Store;da.depthClearValue=safeZ;da.stencilLoadOp=whole&&clearStencil?LoadOp::Clear:LoadOp::Load;da.stencilStoreOp=StoreOp::Store;da.stencilClearValue=stencil&255;}
 RenderPassDescriptor rd{};rd.colorAttachmentCount=color?1:0;rd.colorAttachments=color?&ca:nullptr;rd.depthStencilAttachment=depth?&da:nullptr;auto clearPass=encoder.BeginRenderPass(&rd);
 if(!whole){
  const uint32_t key=(uint32_t(bool(color))<<3)|(uint32_t(bool(depth))<<2)|(uint32_t(clearDepth)<<1)|uint32_t(clearStencil);
  auto it=clearPipelines.find(key);
  if(it==clearPipelines.end()){
   const std::string vs="@vertex fn vs(@builtin(vertex_index)i:u32)->@builtin(position)vec4f{let p=array<vec2f,3>(vec2f(-1,-1),vec2f(3,-1),vec2f(-1,3));return vec4f(p[i],0,1);}";
   std::string code=vs;
   if(color||clearDepth){code+="struct P{color:vec4f,depth:vec4f};@group(0)@binding(0)var<uniform>p:P;struct O{";if(color)code+="@location(0)color:vec4f,";if(clearDepth)code+="@builtin(frag_depth)depth:f32,";code+="};@fragment fn fs()->O{var o:O;";if(color)code+="o.color=p.color;";if(clearDepth)code+="o.depth=p.depth.x;";code+="return o;}";}else code+="@fragment fn fs(){}";
   auto module=Module(code);ColorTargetState ct{};ct.format=TextureFormat::BGRA8Unorm;FragmentState fs{};fs.module=module;fs.entryPoint="fs";fs.targetCount=color?1:0;fs.targets=color?&ct:nullptr;
   DepthStencilState ds{};ds.format=TextureFormat::Depth24PlusStencil8;ds.depthWriteEnabled=clearDepth;ds.depthCompare=CompareFunction::Always;ds.stencilFront.compare=CompareFunction::Always;ds.stencilFront.failOp=ds.stencilFront.depthFailOp=StencilOperation::Keep;ds.stencilFront.passOp=clearStencil?StencilOperation::Replace:StencilOperation::Keep;ds.stencilBack=ds.stencilFront;ds.stencilWriteMask=clearStencil?255:0;
   RenderPipelineDescriptor pd{};pd.vertex.module=module;pd.vertex.entryPoint="vs";pd.fragment=&fs;pd.depthStencil=depth?&ds:nullptr;pd.primitive.topology=PrimitiveTopology::TriangleList;
   it=clearPipelines.emplace(key,Pipeline{device.CreateRenderPipeline(&pd),{}}).first;
  }
  clearPass.SetPipeline(it->second.pipeline);
  if(color||clearDepth){const float data[]={float(value.r),float(value.g),float(value.b),float(value.a),safeZ,0,0,0};auto span=uniforms.Put(data,sizeof(data),256);BindGroupEntry entry{};entry.binding=0;entry.buffer=span.buffer;entry.offset=span.offset;entry.size=span.size;BindGroupDescriptor d{};d.layout=it->second.pipeline.GetBindGroupLayout(0);d.entryCount=1;d.entries=&entry;auto group=device.CreateBindGroup(&d);clearPass.SetBindGroup(0,group);}
  if(clearStencil)clearPass.SetStencilReference(stencil&255);
  for(const auto&r:clipped){clearPass.SetScissorRect(r[0],r[1],r[2]-r[0],r[3]-r[1]);clearPass.Draw(3);}
 }
 clearPass.End();if(color)++color->written;
}
void Renderer::Present(const gpu::Surface&front){
 End();
 const uint64_t requested=requestedDisplay.load(std::memory_order_acquire);
 if(requested){
  const double wantW=uint32_t(requested>>32),wantH=uint32_t(requested);
  const double factor=std::min(1.0,double(vertexLimits.maxTextureDimension2D)/std::max(wantW,wantH));
  const uint32_t w=std::max(1u,uint32_t(wantW*factor)),h=std::max(1u,uint32_t(wantH*factor));
  if(w!=width||h!=height){Submit();Resize(w,h);EM_ASM({self.postMessage({type:'display-size',width:$0,height:$1});},w,h);}
 }
 BLACK_PROF_MARK(profBlit);Begin();auto*source=Describe(front,false);if(!source)throw std::runtime_error("Native present has no front buffer");
 if(!presenter){
  auto module=Module(R"WGSL(
struct V{@builtin(position)pos:vec4f,@location(0)uv:vec2f};
@vertex fn vs(@builtin(vertex_index)id:u32)->V{let xy=array<vec2f,3>(vec2f(-1,-1),vec2f(3,-1),vec2f(-1,3));var o:V;o.pos=vec4f(xy[id],0,1);o.uv=vec2f((xy[id].x+1)*0.5,(1-xy[id].y)*0.5);return o;}
@group(0)@binding(0)var image:texture_2d<f32>;@group(0)@binding(1)var smp:sampler;@group(0)@binding(2)var<uniform>gamma:array<vec4f,256>;
@fragment fn fs(i:V)->@location(0)vec4f{let c=clamp(textureSampleLevel(image,smp,i.uv,0).rgb,vec3f(0),vec3f(1))*255;let lo=vec3u(floor(c));let hi=min(lo+vec3u(1),vec3u(255));let f=fract(c);return vec4f(mix(vec3f(gamma[lo.r].r,gamma[lo.g].g,gamma[lo.b].b),vec3f(gamma[hi.r].r,gamma[hi.g].g,gamma[hi.b].b),f),1);}
)WGSL");ColorTargetState ct{};ct.format=TextureFormat::BGRA8Unorm;FragmentState fs{};fs.module=module;fs.entryPoint="fs";fs.targetCount=1;fs.targets=&ct;RenderPipelineDescriptor pd{};pd.vertex.module=module;pd.vertex.entryPoint="vs";pd.fragment=&fs;pd.primitive.topology=PrimitiveTopology::TriangleList;presenter=device.CreateRenderPipeline(&pd);
 }
 if(rampDirty){
  std::array<float,1024>values;for(unsigned i=0;i<256;++i){values[i*4]=ramp[i]/255.f;values[i*4+1]=ramp[i+256]/255.f;values[i*4+2]=ramp[i+512]/255.f;values[i*4+3]=1;}queue.WriteBuffer(lut,0,values.data(),sizeof(values));
  rampDirty=false;
 }
 if(!presentGroup||presentSourceView.Get()!=source->view.Get()){
  std::array<BindGroupEntry,3>entries{};entries[0].binding=0;entries[0].textureView=source->view;entries[1].binding=1;entries[1].sampler=presentSampler;entries[2].binding=2;entries[2].buffer=lut;entries[2].size=4096;BindGroupDescriptor bg{};bg.layout=presenter.GetBindGroupLayout(0);bg.entryCount=entries.size();bg.entries=entries.data();presentGroup=device.CreateBindGroup(&bg);presentSourceView=source->view;
 }
 SurfaceTexture output;surface.GetCurrentTexture(&output);if(output.status!=SurfaceGetCurrentTextureStatus::SuccessOptimal&&output.status!=SurfaceGetCurrentTextureStatus::SuccessSuboptimal)throw std::runtime_error("Native canvas surface texture unavailable");
 RenderPassColorAttachment ca{};ca.view=output.texture.CreateView();ca.loadOp=LoadOp::Clear;ca.storeOp=StoreOp::Store;ca.clearValue={0,0,0,1};RenderPassDescriptor rd{};rd.colorAttachmentCount=1;rd.colorAttachments=&ca;auto final=encoder.BeginRenderPass(&rd);
#ifdef BLACK_WEB_MULTIPLAYER
 const float aspect=game::Aspect();
#else
 const float aspect=float(source->gw)/source->gh;
#endif
 const float frameW=std::min(float(width),height*aspect),frameH=frameW/aspect;
 final.SetViewport((width-frameW)*.5f,(height-frameH)*.5f,frameW,frameH,0,1);
 final.SetPipeline(presenter);final.SetBindGroup(0,presentGroup);final.Draw(3);
#ifdef BLACK_WEB_MULTIPLAYER
 BLACK_PROF_ADD(blitMs,profBlit);BLACK_PROF_MARK(profUi);
 webui::Draw(device,final,width,height);
 BLACK_PROF_ADD(uiMs,profUi);
#endif
 final.End();Submit();++presentCount;++frameNumber;
 static uint32_t reportedW=0,reportedH=0;
 if(source->w!=reportedW||source->h!=reportedH){reportedW=source->w;reportedH=source->h;EM_ASM({self.postMessage({type:'render-size',width:$0,height:$1});},reportedW,reportedH);}
 const uint32_t maxH=renderMaxHeight.load(std::memory_order_relaxed);
 const float budgetH=std::min(frameH*renderPercent.load(std::memory_order_relaxed)/100.f,maxH?float(maxH):frameH);
 const float budget=std::max(budgetH,1.f)/frameH;
 const float desiredX=std::clamp(frameW*budget/source->gw,.1f,8.f),desiredY=std::clamp(frameH*budget/source->gh,.1f,8.f);
 if(std::abs(desiredX-renderScaleX)>0.001f||std::abs(desiredY-renderScaleY)>0.001f){
  // Like the native Vulkan path, recreate render targets only between frames.
  renderScaleX=desiredX;renderScaleY=desiredY;presentGroup=nullptr;presentSourceView=nullptr;groups.clear();lastGroup=nullptr;
  for(auto& entry:groupMru)entry={};
  for(auto& [key,target]:targets)target.texture.Destroy();targets.clear();
  for(auto& [key,copy]:feedbackCopies)copy.texture.Destroy();feedbackCopies.clear();
 }
 // Web surfaces present when the event loop regains control; Surface::Present is native-only.
}
} // namespace

bool VertexLayoutSupported(const Assembled&a){return vertex::Fits(a,vertexLimits);}

void DrawBatch(const std::vector<std::unique_ptr<DrawPacket>>& batch){
    Owner([&]{
        const double start=emscripten_get_now();
        for(const auto&p:batch){
            if(p->isClear){
                GPU().Clear(p->clear.state,p->clear.count,p->clear.rects.data(),p->clear.flags,p->clear.color,p->clear.depth,p->clear.stencil);
            }else{
                GPU().Draw(*p);
            }
        }
        g_natProf.batchMs+=emscripten_get_now()-start;
        ++g_natProf.batches;
    });
}
bool Resize(uint32_t w,uint32_t h){Owner([&]{GPU().Resize(w,h);});return true;}
void Clear(const State&s,uint32_t n,const uint8_t*r,uint32_t f,uint32_t c,float z,uint32_t stencil){
    Owner([&]{
        const double start=emscripten_get_now();
        GPU().Clear(ClearTargets{s.rt,s.zs,s.viewport},n,r,f,c,z,stencil);
        g_natProf.clearMs+=emscripten_get_now()-start;
        ++g_natProf.clears;
    });
}
void Present(const gpu::Surface&s){
    Owner([&]{
    double t0 = emscripten_get_now();
    GPU().Present(s);
    g_natProf.presentMs += emscripten_get_now() - t0;
    ++g_natProf.presents;
    double now = emscripten_get_now();
    if (now - g_natProf.since >= 1000.0) {
        EM_ASM({
            console.warn("NATIVE GPU STATS: interval=" + $0.toFixed(1) + "ms, presents=" + $1 +
                         " (fps=" + ($1 * 1000.0 / $0).toFixed(1) +
                         "), batchMs=" + $2.toFixed(1) + "ms (" + ($2 / Math.max(1, $1)).toFixed(2) + "ms/frame)" +
                         ", presentMs=" + $3.toFixed(1) + "ms (" + ($3 / Math.max(1, $1)).toFixed(2) + "ms/frame)" +
                         ", clearMs=" + $4.toFixed(1) + "ms (" + ($4 / Math.max(1, $1)).toFixed(2) + "ms/frame)" + ", images=" + $5 + ", pipelines=" + $6 + ", bindGroups=" + $7 + ", targets=" + $8);
        }, now - g_natProf.since, g_natProf.presents, g_natProf.batchMs, g_natProf.presentMs, g_natProf.clearMs, GPU().images.size(), GPU().pipelines.size(), GPU().groups.size(), GPU().targets.size());
        g_natProf = NativeProfile{now};
    }
    });
}
static std::vector<std::unique_ptr<DrawPacket>> g_packetPool;
static std::mutex g_packetPoolMutex;
static thread_local std::vector<std::unique_ptr<DrawPacket>> t_localPacketPool;

static void CleanPacket(DrawPacket* p) {
    p->isClear = false;
    p->vertex.reset();
    p->fragment.reset();
    p->assembled.vertices.clear();
    p->assembled.indices.clear();
    for (auto& g : p->assembled.gathered) g.clear();
    p->indexBytes.clear();
    for (auto& t : p->textures) {
        for (auto& l : t.levels) l.bytes.clear();
        t.levels.clear();
    }
}

std::unique_ptr<DrawPacket> AcquireDrawPacket() {
    if (!t_localPacketPool.empty()) {
        auto p = std::move(t_localPacketPool.back());
        t_localPacketPool.pop_back();
        p->isClear = false;
        return p;
    }
    std::lock_guard lock(g_packetPoolMutex);
    if (!g_packetPool.empty()) {
        size_t count = std::min<size_t>(g_packetPool.size(), 64);
        t_localPacketPool.insert(t_localPacketPool.end(),
            std::make_move_iterator(g_packetPool.end() - count),
            std::make_move_iterator(g_packetPool.end()));
        g_packetPool.erase(g_packetPool.end() - count, g_packetPool.end());
        auto p = std::move(t_localPacketPool.back());
        t_localPacketPool.pop_back();
        p->isClear = false;
        return p;
    }
    return std::make_unique<DrawPacket>();
}

void ReleaseDrawPacket(std::unique_ptr<DrawPacket> p) {
    if (!p) return;
    CleanPacket(p.get());
    if (t_localPacketPool.size() < 128) {
        t_localPacketPool.push_back(std::move(p));
        return;
    }
    std::lock_guard lock(g_packetPoolMutex);
    if (g_packetPool.size() < 2048) {
        g_packetPool.push_back(std::move(p));
    }
}

void ReleaseDrawPackets(std::vector<std::unique_ptr<DrawPacket>>& batch) {
    if (batch.empty()) return;
    for (auto& p : batch) {
        if (p) CleanPacket(p.get());
    }
    std::lock_guard lock(g_packetPoolMutex);
    size_t allowed = 2048 > g_packetPool.size() ? (2048 - g_packetPool.size()) : 0;
    size_t toKeep = std::min(batch.size(), allowed);
    for (size_t i = 0; i < toKeep; ++i) {
        if (batch[i]) g_packetPool.push_back(std::move(batch[i]));
    }
    batch.clear();
}

struct FrameBatchTask {
    std::vector<std::unique_ptr<DrawPacket>> batch;
    gpu::Surface front;
};
static std::atomic<int> g_framesInFlight{0};
static std::mutex g_flightMutex;
static std::condition_variable g_flightCv;
static void ReleaseFrameSlot() {
    {std::lock_guard lock(g_flightMutex);g_framesInFlight.fetch_sub(1,std::memory_order_release);}
    g_flightCv.notify_one();
}
// Keep at most two frames in flight. VSync/Refresh rate release at a display
// refresh; Unlimited releases when GPU work completes, without an implicit 60 Hz cap.
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_frame_shown() { ReleaseFrameSlot(); }
static void ReleaseAtNextRefresh() {
    EM_ASM({
        // One slot let go per display refresh, oldest first: two frames waiting never leave
        // together, which would let the game draw two frames for one refresh.
        const q = Module.blackFrameReleases || (Module.blackFrameReleases = []);
        const hasRaf = typeof requestAnimationFrame === 'function';
        let done = false;
        const go = () => { if (done) return; done = true; const i = q.indexOf(go); if (i >= 0) q.splice(i, 1); Module._black_web_frame_shown(); };
        q.push(go);
        const tick = () => {
            Module.blackLastRefresh = performance.now();
            if (q.length) q[0]();
            if (q.length) requestAnimationFrame(tick); else Module.blackRafPending = false;
        };
        if (hasRaf && !Module.blackRafPending) { Module.blackRafPending = true; requestAnimationFrame(tick); }
        // refreshes arriving (visible tab): the timeout is only a safety net; none lately
        // (hidden tab, or no requestAnimationFrame in this worker): pace at about 60 FPS
        const refreshing = hasRaf && performance.now() - (Module.blackLastRefresh || 0) < 250;
        setTimeout(go, refreshing ? 100 : 16 * q.length);
    });
}
static void ReportFrameFailure(const char* message) {
    gpuFailure.store(true, std::memory_order_release);
    EM_ASM({
        const message=UTF8ToString($0);
        Module.blackGPUError=message;
        console.error(message);
        self.postMessage({type:'error',message});
    },message);
    g_flightCv.notify_all();
}

void PresentBatch(std::vector<std::unique_ptr<DrawPacket>> batch, const Surface& front) {
    if (emscripten_is_main_runtime_thread()) {
        double t0 = emscripten_get_now();
        for (const auto& p : batch) {
            if (p->isClear) {
                GPU().Clear(p->clear.state, p->clear.count, p->clear.rects.data(), p->clear.flags, p->clear.color, p->clear.depth, p->clear.stencil);
            } else {
                GPU().Draw(*p);
            }
        }
        GPU().Present(front);
        ReleaseDrawPackets(batch);
        double dur = emscripten_get_now() - t0;
        g_natProf.batchMs += dur;
        ++g_natProf.presents;
        double now = emscripten_get_now();
        if (now - g_natProf.since >= 1000.0) {
            EM_ASM({
                console.warn("NATIVE GPU STATS: interval=" + $0.toFixed(1) + "ms, presents=" + $1 +
                             " (fps=" + ($1 * 1000.0 / $0).toFixed(1) +
                             "), batchMs=" + $2.toFixed(1) + "ms (" + ($2 / Math.max(1, $1)).toFixed(2) + "ms/frame)" +
                             ", draws=" + $8 + " (" + ($8 / Math.max(1, $1)).toFixed(0) + "/frame)" +
                             ", passes=" + $9 + " (" + ($9 / Math.max(1, $1)).toFixed(1) + "/frame)" +
                             ", copies=" + $10 + ", trans=" + $11 +
                             ", img=" + $4 + ", pipe=" + $5 + ", bg=" + $6 + ", tgt=" + $7);
            }, now - g_natProf.since, g_natProf.presents, g_natProf.batchMs, g_natProf.presentMs,
               GPU().images.size(), GPU().pipelines.size(), GPU().groups.size(), GPU().targets.size(),
               g_natProf.drawCalls, g_natProf.passes, g_natProf.copies, g_natProf.transientGroups);
            g_natProf = NativeProfile{now};
        }
        return;
    }

    {
        std::unique_lock<std::mutex> lock(g_flightMutex);
        g_flightCv.wait(lock, [] { return gpuFailure.load(std::memory_order_acquire) || g_framesInFlight.load(std::memory_order_relaxed) < 2; });
        if(gpuFailure.load(std::memory_order_acquire))throw std::runtime_error("WebGPU frame queue stopped after a rendering failure");
        g_framesInFlight.fetch_add(1, std::memory_order_relaxed);
    }

    auto* task = new FrameBatchTask{std::move(batch), front};

    const auto callback = +[](void* p) {
        std::unique_ptr<FrameBatchTask> t(static_cast<FrameBatchTask*>(p));
        double t0 = emscripten_get_now();
        bool presented=false;
        try {
            for (const auto& draw : t->batch) {
                if (draw->isClear) {
                    BLACK_PROF_MARK(profClear);
                    GPU().Clear(draw->clear.state, draw->clear.count, draw->clear.rects.data(), draw->clear.flags, draw->clear.color, draw->clear.depth, draw->clear.stencil);
                    BLACK_PROF_ADD(clearMs,profClear);
                } else {
                    GPU().Draw(*draw);
                }
            }
            GPU().Present(t->front);
            presented=true;
        } catch (const std::exception& e) {
            ReportFrameFailure(e.what());
        } catch (...) {
            ReportFrameFailure("Unknown failure in the WebGPU frame queue");
        }
        ReleaseDrawPackets(t->batch);
        double dur = emscripten_get_now() - t0;
        g_natProf.batchMs += dur;
        if(presented)++g_natProf.presents;
        double now = emscripten_get_now();
        if (now - g_natProf.since >= 1000.0) {
            EM_ASM({
                console.warn("NATIVE GPU STATS: interval=" + $0.toFixed(1) + "ms, presents=" + $1 +
                             " (fps=" + ($1 * 1000.0 / $0).toFixed(1) +
                             "), batchMs=" + $2.toFixed(1) + "ms (" + ($2 / Math.max(1, $1)).toFixed(2) + "ms/frame)" +
                             ", draws=" + $8 + " (" + ($8 / Math.max(1, $1)).toFixed(0) + "/frame)" +
                             ", passes=" + $9 + " (" + ($9 / Math.max(1, $1)).toFixed(1) + "/frame)" +
                             ", copies=" + $10 + ", trans=" + $11 +
                             ", img=" + $4 + ", pipe=" + $5 + ", bg=" + $6 + ", tgt=" + $7);
            }, now - g_natProf.since, g_natProf.presents, g_natProf.batchMs, g_natProf.presentMs,
               GPU().images.size(), GPU().pipelines.size(), GPU().groups.size(), GPU().targets.size(),
               g_natProf.drawCalls, g_natProf.passes, g_natProf.copies, g_natProf.transientGroups);
#ifdef BLACK_WEB_PROFILE
            EM_ASM({
                console.warn("NATIVE GPU PROFILE: bind=" + $0.toFixed(1) + " pipe=" + $1.toFixed(1) + " data=" + $2.toFixed(1) +
                             " group=" + $3.toFixed(1) + " encode=" + $4.toFixed(1) + " submit=" + $5.toFixed(1) +
                             " ui=" + $6.toFixed(1) + " blit=" + $7.toFixed(1) + " clear=" + $8.toFixed(1) +
                             " groupCreates=" + $9 + " setGroups=" + $10 + " setVb=" + $11 +
                             " upload=" + $12.toFixed(1) + " stagedKB=" + ($13/1024).toFixed(0) + " uniHit=" + $14 + " uniMiss=" + $15);
            }, g_natProf.bindMs, g_natProf.pipeMs, g_natProf.dataMs, g_natProf.groupMs, g_natProf.encodeMs,
               g_natProf.submitMs, g_natProf.uiMs, g_natProf.blitMs, g_natProf.clearMs,
               g_natProf.groupCreates, g_natProf.setGroups, g_natProf.setVb,
               g_natProf.uploadMs, double(g_natProf.stagedBytes), double(g_natProf.uniformHits), double(g_natProf.uniformMisses));
            EM_ASM({console.warn("NATIVE GPU VCACHE: hitKB=" + ($0/1024).toFixed(0) + " entries=" + $1 + " MB=" + ($2/1048576).toFixed(1));},
               double(g_natProf.vertexCacheBytes), GPU().vertexCache.size(), double(GPU().vertexCacheBytes));
#endif
            g_natProf = NativeProfile{now};
        }

        const bool synchronized = webdisplay::synchronizeFrames.load(std::memory_order_relaxed);
        if(presented && synchronized)ReleaseAtNextRefresh();else if(!presented)ReleaseFrameSlot();
        if(presented) {
            GPU().queue.OnSubmittedWorkDone(CallbackMode::AllowSpontaneous,
                [synchronized](QueueWorkDoneStatus status,StringView message) {
                    if(!synchronized)ReleaseFrameSlot();
                    if(status!=QueueWorkDoneStatus::Success) {
                        const std::string failure(message.data,message.length);
                        ReportFrameFailure(failure.c_str());
                    }
                });
        }
    };

    auto* q = GetProxyQueue();
    if (!emscripten_proxy_async(q, emscripten_main_runtime_thread_id(), callback, task)) {
        EM_ASM({console.error("PresentBatch: emscripten_proxy_async failed!");});
        delete task;
        {
            std::lock_guard<std::mutex> lock(g_flightMutex);
            g_framesInFlight.fetch_sub(1, std::memory_order_release);
        }
        g_flightCv.notify_one();
        throw std::runtime_error("PresentBatch: emscripten_proxy_async failed");
    }
}
void Flush(){Owner([]{GPU().Submit();});}
void Gamma(const uint8_t*r){Owner([&]{std::copy_n(r,768,GPU().ramp.begin());GPU().rampDirty=true;});}
void Sync(uint32_t address){
 if(emscripten_is_main_runtime_thread())throw std::runtime_error("Native GPU Sync requires a guest thread");
 std::atomic<int> done{0};std::string failure;
 Owner([&]{
  auto&g=GPU();auto it=g.targets.find((uint64_t(address)<<1)|0);
  if(it==g.targets.end()){if(g.targets.contains((uint64_t(address)<<1)|1))throw std::runtime_error("Native depth readback not implemented");done.store(1);return;}
  auto&t=it->second;if(t.written==t.read){done.store(1);return;}
  g.End();g.Begin();const uint32_t pitch=(t.gw*4+255)&~255u,guestPitch=(t.gw*4+63)&~63u;const uint64_t epoch=t.written;
  const uint32_t w=t.gw,h=t.gh;const auto original=t.texture;
  auto*destination=static_cast<uint8_t*>(kernel::GuestPointer(address,guestPitch*h));BufferDescriptor bd{};bd.size=uint64_t(pitch)*h;bd.usage=BufferUsage::CopyDst|BufferUsage::MapRead;auto buffer=g.device.CreateBuffer(&bd);
  TexelCopyTextureInfo from{};TexelCopyBufferInfo to{};from.texture=g.ReadbackTexture(t);to.buffer=buffer;to.layout.bytesPerRow=pitch;Extent3D size{w,h,1};g.encoder.CopyTextureToBuffer(&from,&to,&size);g.Submit();
  buffer.MapAsync(MapMode::Read,0,bd.size,CallbackMode::AllowSpontaneous,[buffer,original,destination,pitch,guestPitch,w,h,epoch,address,&done,&failure](MapAsyncStatus status,StringView message){
   if(status==MapAsyncStatus::Success){const auto*data=static_cast<const uint8_t*>(buffer.GetConstMappedRange());for(uint32_t y=0;y<h;++y)std::memcpy(destination+y*guestPitch,data+y*pitch,w*4);buffer.Unmap();auto it=GPU().targets.find(uint64_t(address)<<1);if(it!=GPU().targets.end()&&it->second.texture.Get()==original.Get())it->second.read=epoch;done.store(1,std::memory_order_release);}
   else{failure.assign(message.data,message.length);done.store(-1,std::memory_order_release);}emscripten_futex_wake(&done,1);
  });
 });
 while(done.load(std::memory_order_acquire)==0)emscripten_futex_wait(&done,0,INFINITY);
 if(done.load()<0)throw std::runtime_error("Native WebGPU readback: "+failure);
}
extern "C" EMSCRIPTEN_KEEPALIVE int black_native_gpu_init(){
 try{
  EM_ASM({console.log("black_native_gpu_init starting...");});
  renderer=std::make_unique<Renderer>();
  EM_ASM({console.log("Renderer created, calling Resize(640,480)...");});
  renderer->Resize(640,480);
  EM_ASM({console.log("black_native_gpu_init completed successfully!");});
  return 1;
 }catch(const std::exception&e){
  EM_ASM({console.error('Native GPU init error:',UTF8ToString($0));},e.what());
  return 0;
 }catch(...){
  EM_ASM({console.error('Native GPU init unknown error');});
  return 0;
 }
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_resize(uint32_t w,uint32_t h){
 if(w&&h)requestedDisplay.store((uint64_t(w)<<32)|h,std::memory_order_release);
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_render_quality(uint32_t percent,uint32_t maxHeight){
 renderPercent.store(std::clamp(percent,25u,100u),std::memory_order_relaxed);
#ifdef BLACK_WEB_MULTIPLAYER
 app::Get().render_percent=std::clamp(percent,25u,100u);
#endif
 renderMaxHeight.store(maxHeight?std::clamp(maxHeight,240u,4320u):0u,std::memory_order_relaxed);
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_native_gpu_fail(){gpuFailure.store(true);g_flightCv.notify_all();}
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t black_native_gpu_draws(){return drawCount.load();}
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t black_native_gpu_presents(){return presentCount.load();}
} // namespace gpu::native
