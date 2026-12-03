#include "game/engine/mouse_look.h"
#include "address_space.h"
#include <cassert>
#include <chrono>
#include <thread>
extern "C" void black_web_mouse(double,double);
extern "C" void black_web_reset_mouse();
extern "C" void black_web_keyboard_active(int);
extern "C" int black_web_input_mode();
void MouseLook(X86Context&,uint8_t*);
bool AimAssist(X86Context&,uint8_t*);
void HoldAim(X86Context&,uint8_t*);
int main(){
 web::ResetMemory();web::MapMemory(0x10000,0x1000);
 X86Context c{};c.esi=c.ebx=0x10000;c.xmm[2].f[0]=2;
 assert(!black_web_input_mode());MouseLook(c,nullptr);assert(black_web_input_mode());
 black_web_mouse(40,-20);MouseLook(c,nullptr);
 assert(kernel::G<float>(0x10018)==-4);assert(kernel::G<float>(0x1001c)==-2);
 MouseLook(c,nullptr);assert(kernel::G<float>(0x10018)==-4); // Counts consumed exactly once.
 black_web_mouse(100,100);black_web_reset_mouse();MouseLook(c,nullptr);assert(kernel::G<float>(0x10018)==-4);
 black_web_keyboard_active(1);assert(!AimAssist(c,nullptr));kernel::G<uint8_t>(0x10104)=1;HoldAim(c,nullptr);assert(kernel::G<uint8_t>(0x10045)==1);
 kernel::G<uint8_t>(0x10104)=0;HoldAim(c,nullptr);assert(kernel::G<uint8_t>(0x10045)==0);
 black_web_keyboard_active(0);assert(AimAssist(c,nullptr));kernel::G<uint8_t>(0x10104)=1;HoldAim(c,nullptr);assert(kernel::G<uint8_t>(0x10045)==0);
 std::this_thread::sleep_for(std::chrono::milliseconds(260));assert(!black_web_input_mode());
 black_web_mouse(100,100);MouseLook(c,nullptr);assert(kernel::G<float>(0x10018)==-4); // No stale burst after menus.
}
