// Browser host for the existing 0.4.1 host/guest TDM implementation.
#include "multiplayer.h"
#include "mp_adapter.h"
#include "mp_match.h"
#include "mp_jump.h"
#include "mp_map_registry.h"
#include "mp_voice_manager.h"
#include "input_actions.h"
#include "mp_loadout_pure.h"
#include "mp_mode_manager.h"
#include "game/seamless/coop.h"
#include "game/seamless/coop_life.h"
#include "audio/output.h"
#include "net/coop_protocol.h"
#include "common/menu.h"
#include "common/translations.h"
#include "common/mouse_keyboard.h"
#include "app/app.h"
#include <emscripten.h>
#include <atomic>
#include <mutex>
#include <chrono>
#include <sstream>
#include "display_state.h"
namespace gpu::native { extern "C" void black_web_render_quality(uint32_t,uint32_t); }
namespace audio { bool IsSurround(){return false;} void SetOutputMode(uint32_t){} } // Browser host uses stereo output.
namespace game { Options& Opt(){static Options options;return options;} }
namespace app {
void ApplyDisplay(){} // Browser display sizing is managed by the page.
void ApplyRenderQuality(uint32_t percent){
 gpu::native::black_web_render_quality(percent,0);
 EM_ASM({self.postMessage({type:'native-render-quality',percent:$0});},percent);
}
void RequestNextMusicTrack(){
 EM_ASM({self.postMessage({type:'native-music-next'});});
}
void Save(){
 webdisplay::synchronizeFrames.store(app::Get().vsync||app::Get().fps_cap==1,std::memory_order_relaxed);
 const auto& options=game::Opt();
 EM_ASM({self.postMessage({type:'native-options',options:{reloadBlur:!!$0,sensitivity:$1,invertMouse:!!$2,holdAim:!!$3,walkSpeed:$4,fpsCap:$5,vsync:!!$6}});},options.reload_blur,options.mouse_sensitivity,options.invert_mouse,options.hold_aim,options.walk_speed,app::Get().fps_cap,app::Get().vsync);
 EM_ASM({self.postMessage({type:'native-music-options',enabled:!!$0,volume:$1/100,combatMusic:!!$2,soundsEnabled:!!$3});},options.mp_music_enabled,options.mp_music_volume,options.mp_combat_music,options.mp_sounds_enabled);
 const auto colon=options.last_server.rfind(':');
 const std::string address=colon==std::string::npos?options.last_server:options.last_server.substr(0,colon);
 EM_ASM({self.postMessage({type:'native-preferences',name:UTF8ToString($0),address:UTF8ToString($1)});},options.player_name.c_str(),address.c_str());
}
std::filesystem::path ExeDir(){return "/";}
int Instance(){return 0;}  // one copy a page
std::recursive_mutex& UiLock(){static std::recursive_mutex m;return m;}
}
namespace input {
std::atomic<bool> crouch{false};
std::atomic<uint32_t> held{0},pressed{0};
uint32_t Mask(std::string_view id){for(size_t i=0;i<webinput::hostActions.size();++i)if(webinput::hostActions[i].id==id)return 1u<<i;return 0;}
bool CrouchHeld(){return crouch.load();}
bool ActionDown(std::string_view id){return (held.load()&Mask(id))!=0;}
bool ActionPressed(std::string_view id){const auto mask=Mask(id);return (pressed.fetch_and(~mask)&mask)!=0;}
bool SprintHeld(){return ActionDown("sprint")&&!ActionDown("walk");}
bool JumpHeld(){return ActionDown("jump");}
bool TakeJumpPress(){return ActionPressed("jump");}
std::string ActionKeys(std::string_view id){const auto found=game::Opt().keys.find(std::string(id));if(found!=game::Opt().keys.end())return found->second;for(const auto& a:webinput::hostActions)if(a.id==id)return std::string(a.keys);return {};}
void ReleaseCursor(){EM_ASM({self.postMessage({type:'release-pointer'});});}
void SetTextEntry(bool on){EM_ASM({self.postMessage({type:'text-entry',enabled:!!$0,team:!!$1});},on,game::MultiplayerManager::Get().IsChatTeamOnly());}
}
static void EnsureMultiplayer(){static bool initialized=false;if(!initialized){
 game::MultiplayerManager::Get().Init();
 // the campaign co-op: a page has no command line; the nickname is the multiplayer name
 if(game::Opt().coop_nickname=="Player"&&!game::Opt().player_name.empty())game::Opt().coop_nickname=::coop::CleanNickname(game::Opt().player_name);
 ::coop::Init();
 initialized=true;}}
namespace game { void TeardownMultiplayerSession(); }
extern "C" EMSCRIPTEN_KEEPALIVE int black_web_mp_join(const char* address,const char* name,const char* password){
 EnsureMultiplayer();
 return game::MultiplayerManager::Get().ConnectDirect(address,net::kDefaultPort,name,password);
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_mp_leave(){
 game::TeardownMultiplayerSession();
 ::coop::RequestStop();
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_mp_tick(){
 EnsureMultiplayer();
 using clock=std::chrono::steady_clock;static auto last=clock::now();const auto now=clock::now();
 const float dt=std::min(1.f,std::chrono::duration<float>(now-last).count());last=now;
 game::coop::Adapter::Get().Tick(dt);game::MultiplayerManager::Get().Update(dt);



}
static std::string Quote(std::string_view value){
 std::string out="\"";
 for(unsigned char c:value){if(c=='"'||c=='\\'){out+='\\';out+=char(c);}else if(c<32){static constexpr char hex[]="0123456789abcdef";out+="\\u00";out+=hex[c>>4];out+=hex[c&15];}else out+=char(c);}
 return out+'"';
}
extern "C" EMSCRIPTEN_KEEPALIVE const char* black_web_mp_status(){
 static std::string output;auto& net=net::NetworkManager::Get();std::ostringstream text;
 const auto match=game::mp::match::MatchStatus();
 const auto motion=game::coop::jump::MotionSnapshot();
 const auto* activeMap=game::mp::map::ActiveMap();
 const auto mode=game::mp::ActiveMode();const auto local=net.GetLocalPlayerId();
 bool headshot=false;uint32_t hitAge=0;const bool hit=game::mp::match::LastHit(&headshot,&hitAge);
 text<<"{\"connected\":"<<(net.IsConnected()?"true":"false")<<",\"playerId\":"<<unsigned(net.GetLocalPlayerId())<<",\"ping\":"<<net.GetPing()<<",\"phase\":"<<unsigned(game::coop::Adapter::Get().Session().GetPhase())
 <<",\"matchPhase\":"<<match.phase<<",\"canPlay\":"<<(game::mp::match::CanPlay()?"true":"false")
 <<",\"position\":["<<motion.x<<','<<motion.y<<','<<motion.z<<"],\"airborne\":"<<(motion.airborne?"true":"false")
 <<",\"mapId\":"<<unsigned(activeMap?activeMap->id:0)<<",\"mapName\":"<<Quote(activeMap?activeMap->name:"")
 <<",\"matchId\":"<<match.id<<",\"epoch\":"<<game::coop::Adapter::Get().Session().GetStartEpoch()
 <<",\"winner\":"<<match.winner<<",\"matchEnd\":"<<match.end
 <<",\"speechActive\":"<<(game::mp::audio::VoiceManager::Get().SpeechActive()?"true":"false")
 <<",\"generation\":"<<game::mp::match::Generation(net.GetLocalPlayerId())
 <<",\"remainingMs\":"<<match.remaining_ms<<",\"fragLimit\":"<<match.frag_limit
 <<",\"scores\":["<<match.frags[0]<<','<<match.frags[1]<<"],\"teamNames\":["<<Quote(mode->GetTeamName(0))<<','<<Quote(mode->GetTeamName(1))<<']'
 <<",\"teamBased\":"<<(mode->IsTeamBased()?"true":"false")
 <<",\"localHealth\":"<<int(game::mp::match::Health(local))
 <<",\"protectionMs\":"<<game::mp::match::ProtectionRemaining(local)<<",\"armoryMs\":"<<game::mp::match::ArmoryRemaining()
 <<",\"hitAge\":"<<(hit?hitAge:UINT32_MAX)<<",\"headshot\":"<<(headshot?"true":"false")
 <<",\"message\":"<<Quote(game::MultiplayerManager::Get().DirectJoinStatus())
 <<",\"arsenal\":"<<(game::mp::match::ChoosingLoadout()?"true":"false")<<",\"loadoutStage\":"<<game::mp::match::LoadoutStage()<<",\"players\":[";
 bool first=true;
 for(const auto& player:net.GetPlayers()){
  if(!first)text<<',';first=false;
  text<<"{\"id\":"<<unsigned(player.id)<<",\"name\":"<<Quote(player.name)<<",\"team\":"<<unsigned(mode->GetTeam(player.id))<<",\"teamName\":"<<Quote(mode->GetTeamName(mode->GetTeam(player.id)))<<",\"kills\":"<<game::mp::match::Kills(player.id)<<",\"deaths\":"<<game::mp::match::Deaths(player.id)<<'}';
 }
 text<<"],\"weapons\":[";first=true;
 for(const auto& spec:game::coop::pvp::kLoadoutWeapons){if(!first)text<<',';first=false;text<<"{\"id\":"<<spec.id<<",\"name\":"<<Quote(spec.name)<<'}';}
 text<<"],\"chat\":[";first=true;
 const auto messages=net.GetChatMessages();const size_t begin=messages.size()>30?messages.size()-30:0;
 for(size_t i=begin;i<messages.size();++i){if(!first)text<<',';first=false;text<<"{\"name\":"<<Quote(messages[i].sender_name)<<",\"message\":"<<Quote(messages[i].message)<<'}';}
 text<<"],\"killfeed\":[";first=true;
 for(const auto& entry:game::mp::match::KillFeedSnapshot()){
  if(!first)text<<',';first=false;
  text<<"{\"killer\":"<<Quote(entry.killer_name)<<",\"victim\":"<<Quote(entry.victim_name)<<",\"weapon\":"<<Quote(entry.weapon_name)<<",\"headshot\":"<<(entry.is_headshot?"true":"false")<<",\"remaining\":"<<entry.time_remaining<<'}';
 }
 text<<"]}";output=text.str();return output.c_str();
}
extern "C" EMSCRIPTEN_KEEPALIVE int black_web_mp_loadout(uint32_t id){return game::mp::match::SelectLoadout(id);}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_mp_chat(const char* text,int team){
 if(!text||!net::NetworkManager::Get().IsConnected())return;
 net::NetworkManager::Get().SendChatMessage(team?std::string("[TEAM] ")+text:std::string(text));
 game::MultiplayerManager::Get().CloseChat();
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_mp_chat_open(int team){game::MultiplayerManager::Get().OpenChat(team!=0);}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_mp_chat_close(){game::MultiplayerManager::Get().CloseChat();}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_mp_preferences(const char* address,const char* name){EnsureMultiplayer();game::MultiplayerManager::Get().SetWebPreferences(address,name);}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_server_info(int online,const char* name,const char* map,int players,int max_players,int ping_ms,int flags){
 EnsureMultiplayer();
 game::MultiplayerManager::Get().SetWebServerInfo(online!=0,name?name:"",map?map:"",uint8_t(std::clamp(players,0,255)),uint8_t(std::clamp(max_players,0,255)),uint32_t(std::max(0,ping_ms)),uint8_t(flags&0xFF));
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_mp_panel(int open){if(open>0)app::OpenMultiplayerMenu();else if(open<0||app::MenuOpen())app::ToggleMenu();}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_mp_armory(){game::mp::match::RequestArmory();}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_mp_rematch(){game::mp::match::RequestRematch();}

extern "C" EMSCRIPTEN_KEEPALIVE void black_web_host_actions(uint32_t bits){
 const auto old=input::held.exchange(bits);input::pressed.fetch_or(bits&~old);
}
void WebMultiplayerPad(input::Pad& pad){
 input::crouch=(pad.buttons&0x40)!=0;
 // the campaign co-op: L3 + R3 held a second brings this player to the partner; A or Space, down, watches the next
 if(::coop::Networked()&&!game::coop::pvp::Enabled()&&!app::MenuOpen()){
  ::coop::SetLocalUseHeld(pad.analog[2]>128);
  ::coop::PadRescue(0,pad.buttons);
  ::coop::life::PadWatch(0,uint16_t(pad.buttons|(input::JumpHeld()?0x1000:0)));
 } else {
  ::coop::SetLocalUseHeld(false);
 }
 if(!game::coop::Adapter::Get().IsEnabled())return;
 if(app::MenuOpen()||game::MultiplayerManager::Get().IsChatOpen()){
  pad=input::Pad{.connected=pad.connected};
  game::MultiplayerManager::Get().CaptureLocalPad(0,0,0);return;
 }
 uint16_t buttons=0;
 if(pad.analog[7])buttons|=net::coop::kInputFire;
 if(pad.buttons&0x80)buttons|=net::coop::kInputAim;
 if(pad.buttons&0x40)buttons|=net::coop::kInputCrouch;
 if(pad.analog[2])buttons|=net::coop::kInputUse;
 if(input::JumpHeld())buttons|=net::coop::kInputJump;
 if(game::coop::pvp::Enabled())pad.buttons&=~uint16_t(0x20);
 if(std::abs(int(pad.lx))>8000||std::abs(int(pad.ly))>8000)game::coop::pvp::ArmoryMovement();
 const auto id=net::NetworkManager::Get().GetLocalPlayerId();
 const bool allowed=game::coop::pvp::Enabled()&&game::coop::pvp::Ready()&&game::coop::pvp::CanPlay()&&game::coop::pvp::Health(id)>0;
 if(game::coop::pvp::Enabled()&&!allowed){pad=input::Pad{.connected=pad.connected};buttons=0;}
 game::coop::jump::CaptureInput(input::TakeJumpPress(),(buttons&net::coop::kInputCrouch)!=0,allowed);
 static bool previousMelee=false;const bool melee=pad.analog[1]>128;
 if(melee&&!previousMelee&&allowed)game::mp::match::LocalMelee();previousMelee=melee&&allowed;
 game::MultiplayerManager::Get().CaptureLocalPad(pad.lx,pad.ly,buttons);
}

extern "C" EMSCRIPTEN_KEEPALIVE void black_web_ui_language(int portuguese){app::SetInterfaceLanguage(portuguese==1);}
