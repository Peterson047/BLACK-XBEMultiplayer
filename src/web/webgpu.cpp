// First slice of gpu::Backend for the browser. Unsupported work fails loudly;
// it must never be mistaken for a renderer capable of running the title.
#include "gpu/backend.h"
#include "target_registry.h"
#include <stdexcept>
#include <string>
#include <algorithm>
#include <mutex>
#include <atomic>
#include <cmath>
#include <emscripten/threading.h>
#ifdef BLACK_WEB_GAME_RENDERER
#include "kernel/kernel.h"
#include "kernel/memory.h"
#endif
#include "core/log.h"
#include <emscripten/emscripten.h>

int WebGpuReady(unsigned width, unsigned height) { return MAIN_THREAD_EM_ASM_INT({
    return Module.blackGPU ? Module.blackGPU.resize($0, $1) : 0;} , width, height); }
void WebGpuClear(unsigned color) { MAIN_THREAD_EM_ASM({ Module.blackGPU.clear($0); } , color); }
void WebGpuClearGuest(unsigned rh, unsigned rd, unsigned rf, unsigned rs,
    unsigned dh, unsigned dd, unsigned df, unsigned ds, unsigned vx, unsigned vy, unsigned vw, unsigned vh,
    unsigned count, const unsigned char* rects, unsigned flags, unsigned color, float z, unsigned stencil) {
    const unsigned viewport[]={vx,vy,vw,vh};
    MAIN_THREAD_EM_ASM({
        if (!Module.blackGPU) throw new Error('WebGPU backend absent');
        const view=new DataView(HEAPU8.buffer); const p=Number($8);
        const viewport=({x:view.getUint32(p,true),y:view.getUint32(p+4,true),w:view.getUint32(p+8,true),h:view.getUint32(p+12,true)});
        const rectangles=[]; const ptr=Number($10);
        for(let i=0;i<$9;i++)rectangles.push([0,4,8,12].map(off=>view.getInt32(ptr+i*16+off,true)));
        Module.blackGPU.clearGuest({header:$0,data:$1,format:$2,size:$3},{header:$4,data:$5,format:$6,size:$7},viewport,rectangles,$11,$12,$13,$14);
    },rh,rd,rf,rs,dh,dd,df,ds,viewport,count,rects,flags,color,z,stencil);
}
void WebGpuFlush() { MAIN_THREAD_EM_ASM({ Module.blackGPU.flush(); }); }
void WebGpuGamma(const uint8_t* ramp) { MAIN_THREAD_EM_ASM({ Module.blackGPU.setGamma(HEAPU8.slice(Number($0),Number($0)+768)); },ramp); }
void WebGpuPresentGuest(const gpu::Surface& s) { MAIN_THREAD_EM_ASM({ Module.blackGPU.presentGuest({header:$0,data:$1,format:$2,size:$3}); },s.header,s.data,s.format,s.size); }
void WebGpuPresent() { MAIN_THREAD_EM_ASM({ Module.blackGPU.present(); }); }
namespace gpu {
#ifdef BLACK_WEB_GAME_RENDERER
bool DrawWebGPU(const State&,uint32_t,uint32_t,uint32_t,const uint8_t*);
void FlushWebDraws();
void NotePresent();
#endif
namespace {
[[noreturn]] void Unsupported(const char* operation) { throw std::runtime_error(std::string("WebGPU operation not ported: ") + operation); }
class WebGpuBackend final : public Backend {
    std::mutex commands_;
    void FlushPendingDraws() {
#ifdef BLACK_WEB_GAME_RENDERER
        FlushWebDraws();
#endif
    }
public:
    bool Init(uint32_t width, uint32_t height) override { return WebGpuReady(width, height); }
    void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z, uint32_t stencil) override {
        std::lock_guard lock(commands_);
        if (flags & 0x100) return; // Same occlusion-clear handling as Vulkan; reports are separate.
        FlushPendingDraws();
        const auto& r = s.rt; const auto& d = s.zs; const auto& v = s.viewport;
        if (!r.header && !r.data && !d.header && !d.data) {
            // Bootstrap probe owns no guest surface. This is not a game draw.
            if (!count && flags == kClearTarget) { WebGpuClear(color); return; }
        }
        WebGpuClearGuest(r.header,r.data,r.format,r.size,d.header,d.data,d.format,d.size,
            v.x,v.y,v.w,v.h,rects ? count : 0,rects,flags,color,std::clamp(z,0.0f,1.0f),stencil);
        if (flags & 0xf0) webtarget::Note(r, false);
        if (flags & 3) webtarget::Note(d, true);
    }
    void Present(const Surface& front) override {
        std::lock_guard lock(commands_);
        FlushPendingDraws();
#ifdef BLACK_WEB_GAME_RENDERER
        NotePresent();
#endif
        if (front.header || front.data) { WebGpuPresentGuest(front); webtarget::Note(front, false); return; }
        WebGpuPresent();
    }
    void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) override {
        std::lock_guard lock(commands_);
#ifdef BLACK_WEB_GAME_RENDERER
        if (DrawWebGPU(s,prim,start,count,indices)) {
            // Pending draws will create these targets in order before a later
            // draw samples them. Early returns/exceptions must not add entries.
            webtarget::Note(s.rt, false);
            if (s.rs[143] || s.rs[144]) webtarget::Note(s.zs, true);
        }
#else
        Unsupported("Draw(bootstrap-only build)");
#endif
    }
    void Copy(const Surface&, const Surface&, uint32_t, uint32_t, uint32_t) override {
        std::lock_guard lock(commands_); FlushPendingDraws(); Unsupported("Copy");
    }
    void Sync(uint32_t data, uint32_t) override {
#ifdef BLACK_WEB_GAME_RENDERER
        std::lock_guard lock(commands_);
        FlushPendingDraws();
        const auto address=mem::VirtualFromPhysical(data);
        const auto bytes=MAIN_THREAD_EM_ASM_INT({return Module.blackGPU.readbackBytes($0);},address);
        if(!bytes)return;
        if(emscripten_is_main_runtime_thread())throw std::runtime_error("GPU readback must run from the guest worker");
        auto* destination=kernel::GuestPointer(address,bytes);
        std::atomic<int> done{0};
        MAIN_THREAD_EM_ASM({
            const destination=Number($1);const status=Number($2)/4;
            Module.blackGPU.readback($0).then(result=>{
                if(result){if(result.bytes.length>$3)throw new Error('GPU readback exceeds validated guest span');
                    for(let y=0;y<result.height;y++)HEAPU8.set(result.bytes.subarray(y*result.guestPitch,y*result.guestPitch+result.width*4),destination+y*result.guestPitch);}
                Atomics.store(HEAP32,status,1);Atomics.notify(HEAP32,status);
            }).catch(error=>{console.error('GPU readback failed:',error);Atomics.store(HEAP32,status,-1);Atomics.notify(HEAP32,status);});
        },address,destination,&done,bytes);
        while(done.load(std::memory_order_acquire)==0)emscripten_futex_wait(&done,0,INFINITY);
        if(done.load()<0)throw std::runtime_error("WebGPU readback failed");
#else
        Unsupported("Sync(bootstrap-only build)");
#endif
    }
    void SyncLate(uint32_t) override { std::lock_guard lock(commands_); FlushPendingDraws(); Unsupported("SyncLate"); }
    void Flush() override { std::lock_guard lock(commands_); FlushPendingDraws(); WebGpuFlush(); }
    void SetGamma(const uint8_t* ramp) override { std::lock_guard lock(commands_); FlushPendingDraws(); WebGpuGamma(ramp); }
    void ClearReport() override { std::lock_guard lock(commands_); FlushPendingDraws(); Unsupported("ClearReport"); }
    void GetReport(uint32_t) override { std::lock_guard lock(commands_); FlushPendingDraws(); Unsupported("GetReport"); }
};
}
std::unique_ptr<Backend> CreateBackend() { return std::make_unique<WebGpuBackend>(); }
}
extern "C" EMSCRIPTEN_KEEPALIVE int black_gpu_probe() {
    auto backend = gpu::CreateBackend();
    if (!backend->Init(640, 480)) return 0;
    // Real Backend -> Wasm -> WebGPU render pass, not a captured game frame.
    auto state = std::make_unique<gpu::State>();
    backend->Clear(*state, 0, nullptr, gpu::kClearTarget, 0xff1b2414, 1, 0);
    backend->Present({});
    return 1;
}
