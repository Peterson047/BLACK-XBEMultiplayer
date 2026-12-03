#include "game/engine/mouse_look.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#define EMSCRIPTEN_KEEPALIVE
#endif
#ifdef BLACK_WEB_MULTIPLAYER
#include "multiplayer.h"
#include "common/options.h"
#endif
#include "kernel/kernel.h"
#include "game/engine/layout.h"
#include <atomic>
#include <chrono>
#include <mutex>
namespace {
std::mutex mouseMutex;
float pendingX=0,pendingY=0;
double lastTake=-1000;
std::atomic<bool> keyboardActive{true};
double Now(){return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();}
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_mouse(double dx,double dy){
 if(!std::isfinite(dx)||!std::isfinite(dy))return;
 std::lock_guard lock(mouseMutex);pendingX+=float(dx);pendingY+=float(dy);
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_reset_mouse(){std::lock_guard lock(mouseMutex);pendingX=pendingY=0;}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_keyboard_active(int active){keyboardActive.store(active!=0);}
// 1: the game takes the mouse (play). 2: in a level, the mouse not taken a moment - an objective,
// a tutorial hint, the pause menu: the page keeps the pointer and Space/Enter are only A, never
// Start (that opened the pause menu over a hint). 0: the front end, a real menu.
extern "C" EMSCRIPTEN_KEEPALIVE int black_web_input_mode(){
 {std::lock_guard lock(mouseMutex);if(Now()-lastTake<250)return 1;}
 const uint32_t game=kernel::R32(layout::kGame);
 return game&&kernel::R32(game+layout::kGameState)==game+0x20F78?2:0;
}
void MouseLook(X86Context&ctx,uint8_t*){
 float dx,dy;bool stale;
 {std::lock_guard lock(mouseMutex);const double now=Now();stale=now-lastTake>=250;lastTake=now;dx=pendingX;dy=pendingY;pendingX=pendingY=0;}
 if(!stale&&(dx||dy)){
#ifdef BLACK_WEB_MULTIPLAYER
  game::MultiplayerManager::Get().CaptureLocalLook(dx,dy);
#endif
#ifdef BLACK_WEB_MULTIPLAYER
  dx*=game::Opt().mouse_sensitivity;dy*=game::Opt().mouse_sensitivity*(game::Opt().invert_mouse?-1.f:1.f);
#endif
  game::mouse::ApplyLook(ctx,dx,dy);
 }
}
namespace input { bool KeyboardActive(){return keyboardActive.load();} }  // prompts.cpp: keyboard legends
bool AimAssist(X86Context&,uint8_t*){return !keyboardActive.load();}
void HoldAim(X86Context&ctx,uint8_t*){
 if(keyboardActive.load()
#ifdef BLACK_WEB_MULTIPLAYER
 &&game::Opt().hold_aim
#endif
 )kernel::G<uint8_t>(ctx.ebx+0x45)=kernel::G<uint8_t>(ctx.ebx+0x104);
}
