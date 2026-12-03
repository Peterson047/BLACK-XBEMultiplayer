#include "gpu/backend.h"
#include "native_gpu.h"
#include "target_registry.h"
#include "kernel/memory.h"
#include <emscripten.h>
#include <mutex>
#include <stdexcept>
namespace gpu {
bool DrawWebGPU(const State&,uint32_t,uint32_t,uint32_t,const uint8_t*);
void ClearWebGPU(const State&,uint32_t,const uint8_t*,uint32_t,uint32_t,float,uint32_t);
void FlushWebDraws();
void FlushAndPresentWebDraws(const Surface& front);
void NotePresent();
namespace {
class BrowserBackend final:public Backend {
 std::mutex commands;
 [[noreturn]] static void Missing(const char* op){throw std::runtime_error(std::string("Native WebGPU operation not implemented: ")+op);}
 public:
 bool Init(uint32_t w,uint32_t h)override{
  EM_ASM({ console.log("BrowserBackend::Init", $0, $1); }, w, h);
  try {
   return native::Resize(w,h);
  } catch(const std::exception& e) {
   EM_ASM({ console.error("BrowserBackend::Init exception:", UTF8ToString($0)); }, e.what());
   throw;
  }
 }
 void Draw(const State&s,uint32_t p,uint32_t start,uint32_t n,const uint8_t*i)override{
  std::lock_guard lock(commands);if(DrawWebGPU(s,p,start,n,i)){
   webtarget::Note(s.rt,false);if(s.rs[kRsZEnable]||s.rs[kRsStencilEnable])webtarget::Note(s.zs,true);
  }
 }
 void Clear(const State&s,uint32_t n,const uint8_t*r,uint32_t f,uint32_t c,float z,uint32_t stencil)override{
  std::lock_guard lock(commands);
  ClearWebGPU(s,n,r,f,c,z,stencil);
  if(f&0xf0)webtarget::Note(s.rt,false);if(f&3)webtarget::Note(s.zs,true);
 }
 void Present(const Surface&s)override{std::lock_guard lock(commands);NotePresent();FlushAndPresentWebDraws(s);webtarget::Note(s,false);}
 void Flush()override{std::lock_guard lock(commands);FlushWebDraws();native::Flush();}
 void Sync(uint32_t a,uint32_t)override{std::lock_guard lock(commands);FlushWebDraws();native::Sync(mem::VirtualFromPhysical(a));}
 void SetGamma(const uint8_t*r)override{std::lock_guard lock(commands);FlushWebDraws();native::Gamma(r);}
 void Copy(const Surface&,const Surface&,uint32_t,uint32_t,uint32_t)override{Missing("Copy");}
 void SyncLate(uint32_t)override{Missing("SyncLate");}
 void ClearReport()override{Missing("ClearReport");}
 void GetReport(uint32_t)override{Missing("GetReport");}
};
}
std::unique_ptr<Backend>CreateBackend(){return std::make_unique<BrowserBackend>();}
}
