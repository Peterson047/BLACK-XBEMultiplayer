// Platform adapters for the shared recomp settings/menu implementation.
#include "common/mouse_keyboard.h"
#include "common/monitor.h"
#include "common/options.h"
#include "mp_voice_manager.h"
#include "input_actions.h"
#include "display_state.h"
#include <emscripten.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>
namespace game {
std::vector<Display> Displays(){return {{"browser",1,app::Output(),true}};}
}
namespace input {
namespace {
std::array<std::atomic<bool>,256> keys{};
std::string KeyName(int vk){
 if((vk>='A'&&vk<='Z')||(vk>='0'&&vk<='9'))return std::string(1,char(vk));
 if(vk>=0x70&&vk<=0x7B)return "F"+std::to_string(vk-0x6F);
 switch(vk){
 case 1:return "LMB";case 2:return "RMB";case 4:return "MMB";case 5:return "Mouse4";case 6:return "Mouse5";
 case 8:return "Backspace";case 9:return "Tab";case 13:return "Enter";case 16:return "Shift";case 17:return "Ctrl";case 18:return "Alt";
 case 27:return "Escape";case 32:return "Space";case 33:return "PageUp";case 34:return "PageDown";case 35:return "End";case 36:return "Home";
 case 37:return "Left";case 38:return "Up";case 39:return "Right";case 40:return "Down";case 45:return "Insert";case 46:return "Delete";
 case 186:return ";";case 187:return "=";case 188:return "Comma";case 189:return "-";case 190:return ".";case 191:return "/";case 192:return "`";case 219:return "[";case 220:return "\\";case 221:return "]";case 222:return "'";
 default:return {};
 }
}
void Publish(size_t index){const auto& a=webinput::bindingActions[index];const auto value=Binding(index);EM_ASM({self.postMessage({type:'native-binding',id:UTF8ToString($0),keys:UTF8ToString($1)});},a.id,value.c_str());}
}
void WebKey(int key,bool down){if(key<0){for(auto& state:keys)state=false;}else if(key<256)keys[size_t(key)]=down;}
int PressedKey(){for(int i=1;i<256;++i)if(keys[size_t(i)].load())return i;return 0;}
const Action* Actions(size_t* count){
 static const auto actions=[] {std::vector<Action> out;for(const auto& a:webinput::bindingActions)out.push_back({a.id,a.label,a.keys});return out;}();
 *count=actions.size();return actions.data();
}
std::string Binding(size_t index){
 if(index>=webinput::bindingActions.size())return {};
 const auto& a=webinput::bindingActions[index];const auto it=game::Opt().keys.find(a.id);
 return it==game::Opt().keys.end()?a.keys:it->second;
}
void Bind(size_t index,int vk,int slot){
 if(index>=webinput::bindingActions.size()||slot<0||slot>1)return;
 const auto value=Binding(index);const auto comma=value.find(',');
 std::string first=value.substr(0,comma),second=comma==std::string::npos?"":value.substr(comma+1);
 while(!second.empty()&&second.front()==' ')second.erase(second.begin());
 const auto next=vk?KeyName(vk):std::string{};if(vk&&next.empty())return;
 if(slot==0){first=next;if(second==first)second.clear();}else{second=next;if(first==second)first.clear();}
 const auto combined=first.empty()?second:second.empty()?first:first+","+second;
 const auto& a=webinput::bindingActions[index];if(std::string_view(a.id)=="settings_panel"&&combined.empty())return;
 game::Opt().keys[a.id]=combined;Publish(index);app::Save();
}
void ResetBindings(){game::Opt().keys.clear();for(size_t i=0;i<webinput::bindingActions.size();++i)Publish(i);app::Save();}
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_binding(const char* id,const char* value){
 if(!id||!value||std::char_traits<char>::length(value)>80)return;
 for(const auto& action:webinput::bindingActions)if(std::string_view(action.id)==id){
  if(std::string_view(id)=="settings_panel"&&!value[0])return;
  game::Opt().keys[id]=value;return;
 }
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_options(int blur,double sensitivity,int invert,int hold,int walk,int fps,int vsync){
 auto& o=game::Opt();o.reload_blur=blur!=0;o.mouse_sensitivity=std::isfinite(sensitivity)?float(std::clamp(sensitivity,.1,5.)):1.f;
 o.invert_mouse=invert!=0;o.hold_aim=hold!=0;o.walk_speed=std::clamp(walk,10,100);app::Get().fps_cap=std::clamp(fps,0,360);app::Get().vsync=vsync!=0;
 webdisplay::synchronizeFrames.store(app::Get().vsync||app::Get().fps_cap==1,std::memory_order_relaxed);
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_music_options(int enabled,int volume_percent,int combat_music,int sounds_enabled){
 auto& o=game::Opt();
 o.mp_music_enabled=enabled!=0;
 o.mp_music_volume=uint32_t(std::clamp(volume_percent,0,100));
 o.mp_combat_music=combat_music!=0;
 o.mp_sounds_enabled=sounds_enabled!=0;
 game::mp::audio::VoiceManager::Get().SetSoundsEnabled(o.mp_sounds_enabled);
}
