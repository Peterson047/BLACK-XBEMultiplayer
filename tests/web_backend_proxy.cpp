// Verify the actual Wasm64 pthread -> device-owner bridge (not a JS-only call).
#include "gpu/backend.h"
#include <atomic>
#include <cstring>
#include <thread>
#include <emscripten.h>
#ifdef BLACK_WEB_GAME_RENDERER
#include "address_space.h"
#include "kernel/kernel.h"
#endif
static_assert(sizeof(void*)==8);
static std::atomic<int> status{0};
extern "C" EMSCRIPTEN_KEEPALIVE void black_test_backend() {
    std::thread([]{
        try {
#ifdef BLACK_WEB_GAME_RENDERER
            web::MapPhysical(64*1024*1024);
            std::memset(kernel::GuestPointer(0x80001000,256),0x7e,256);
#endif
            auto backend=gpu::CreateBackend();
            if(!backend->Init(4,4)){status=-1;return;}
            auto s=std::make_unique<gpu::State>();s->rt={4096,4096,0x1200,3|(3<<12)};s->zs={8192,8192,0x2e00,3|(3<<12)};
            s->viewport={0,0,4,4,0,1};
            backend->Clear(*s,0,nullptr,0xf3,0xff0000ff,0.5f,7);
            const int32_t rect[]={1,1,3,3};
            backend->Clear(*s,1,reinterpret_cast<const uint8_t*>(rect),0xf0,0xffff0000,1,0);
#ifdef BLACK_WEB_GAME_RENDERER
            backend->Sync(4096,256);
            for(unsigned y=0;y<4;y++)for(unsigned x=0;x<4;x++){
                const auto* p=kernel::GuestPointer(0x80001000+y*64+x*4,4);
                const bool red=x>=1&&x<3&&y>=1&&y<3;
                if(p[0]!=(red?0:255)||p[1]!=0||p[2]!=(red?255:0)||p[3]!=255){status=-3;return;}
            }
            if(*kernel::GuestPointer(0x80001000+16,1)!=0x7e){status=-4;return;}
#endif
            std::array<uint8_t,768> gamma;for(unsigned i=0;i<gamma.size();i++)gamma[i]=i%256;
            backend->SetGamma(gamma.data());backend->Present(s->rt);status=1;
        }catch(...){status=-2;}
    }).detach();
}
extern "C" EMSCRIPTEN_KEEPALIVE int black_test_backend_status(){return status.load();}
