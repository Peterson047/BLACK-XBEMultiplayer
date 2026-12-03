#include "tdm_menu.h"
#include "common/version.h"
#include "net/tdm/map_catalog.h"
#include "imgui.h"

#if defined(BLACK_TDM_TLS)
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <memory>
#include <utility>

namespace game::tdm::menu {
namespace {
namespace lan=net::tdm::discovery;
using Clock=std::chrono::steady_clock;
struct Row {lan::Result result;Clock::time_point received;};
struct State {
    Options options;
    std::unique_ptr<lan::Browser> browser;
    std::unique_ptr<lan::Favorites> favorites;
    std::vector<Row> rows;
    std::optional<lan::Endpoint> selected;
    std::array<char,96> address{};
    std::array<char,32> name{},password{};
    std::array<char,1024> config{};
    std::string error,notice;
    bool started=false,initialized=false;
};
State state;
std::string Label(const lan::Endpoint& endpoint){return endpoint.address+":"+std::to_string(endpoint.port);}
std::optional<lan::Endpoint> Parse(const char* text){
    const std::string value=text;
    const auto colon=value.rfind(':');
    if(colon==std::string::npos || colon==0 || colon+1==value.size())return std::nullopt;
    unsigned port=0;
    const auto begin=value.data()+colon+1,end=value.data()+value.size();
    const auto parsed=std::from_chars(begin,end,port);
    if(parsed.ec!=std::errc{} || parsed.ptr!=end || !port || port>65535)return std::nullopt;
    return lan::Normalize({value.substr(0,colon),static_cast<uint16_t>(port)});
}
// A LAN answer comes from the discovery port: the game port is in its metadata.
lan::Endpoint GameEndpoint(const lan::Result& result){
    lan::Endpoint endpoint=result.endpoint;
    if(result.metadata.game_port)endpoint.port=result.metadata.game_port;
    return endpoint;
}
void Select(const lan::Endpoint& endpoint){
    state.selected=endpoint;
    const auto label=Label(endpoint);
    std::fill(state.address.begin(),state.address.end(),'\0');
    std::copy_n(label.data(),std::min(label.size(),state.address.size()-1),state.address.data());
}
bool Favorite(const lan::Endpoint& endpoint){
    if(!state.favorites)return false;
    const auto& entries=state.favorites->Entries();
    return std::find(entries.begin(),entries.end(),endpoint)!=entries.end();
}
void Refresh(){
    state.error.clear();state.notice.clear();
    if(!state.started || !state.browser){state.error="LAN discovery is unavailable.";return;}
    if(!state.browser->Query({"255.255.255.255",state.options.discovery_port},true))state.error="Could not start LAN discovery.";
    else state.notice="Searching for LAN servers...";
    if(state.favorites)for(const auto& endpoint:state.favorites->Entries())state.browser->Query(endpoint);
}
void Receive(){
    if(!state.browser)return;
    const auto now=Clock::now();
    for(unsigned i=0;i<32;++i){
        auto result=state.browser->Poll();if(!result)break;
        auto found=std::find_if(state.rows.begin(),state.rows.end(),[&](const Row& row){return row.result.endpoint==result->endpoint;});
        if(found!=state.rows.end())*found={std::move(*result),now};
        else if(state.rows.size()<128)state.rows.push_back({std::move(*result),now});
        else {
            auto oldest=std::min_element(state.rows.begin(),state.rows.end(),[](const Row& a,const Row& b){return a.received<b.received;});
            *oldest={std::move(*result),now};
        }
    }
    for(auto& row:state.rows)if(now-row.received>=std::chrono::seconds(5))row.result.expired=true;
}
void Connect(const lan::Endpoint& endpoint){
    state.error.clear();state.notice.clear();
    if(!state.config[0]){
        if(!state.options.on_connect_direct){state.error="Direct connections are unavailable in this session.";return;}
        // the progress and a timeout come back through on_status
        if(!state.options.on_connect_direct(endpoint,state.name.data(),state.password.data()))state.error="Could not connect (already in a match?).";
        return;
    }
    if(!state.options.on_connect){state.error="TDM connections are unavailable in this session.";return;}
    std::string error;
    if(!state.options.on_connect(endpoint,state.config.data(),error))state.error=error.empty()?"Could not start the connection.":std::move(error);
    else state.notice="Connection requested.";
}
}
void Shutdown(){
    if(state.browser)state.browser->Stop();
    state=State{};
}
void Init(Options options){
    Shutdown();state.options=std::move(options);state.initialized=true;
    state.browser=std::make_unique<lan::Browser>();
    state.started=state.browser->Start(state.error);
    if(!state.options.favorites_path.empty()){
        state.favorites=std::make_unique<lan::Favorites>(state.options.favorites_path);
        std::error_code error;
        if(std::filesystem::exists(state.options.favorites_path,error)){
            std::string detail;
            if(!state.favorites->Load(detail))state.error="Could not load favorites: "+detail;
        }else if(error)state.error="Could not read favorites: "+error.message();
    }
    const std::string direct=Parse(state.options.last_server.c_str())?state.options.last_server:"127.0.0.1:1508";
    std::copy_n(direct.begin(),std::min(direct.size(),state.address.size()-1),state.address.begin());
    const std::string name=state.options.player_name.empty()?"Player":state.options.player_name;
    std::copy_n(name.begin(),std::min(name.size(),state.name.size()-1),state.name.begin());
}
bool Enabled(){return state.initialized;}
namespace {
// The official server is always listed, queried like a favorite.
const lan::Endpoint kOfficial{"189.126.105.191",1508};
Clock::time_point last_refresh{};
bool hide_empty=false,hide_full=false;
struct Listed {lan::Endpoint game;const lan::Result* result;bool official,favorite;};
const lan::Result* Answer(const lan::Endpoint& game){
    for(const auto& row:state.rows)if(GameEndpoint(row.result)==game||row.result.endpoint==game)return &row.result;
    return nullptr;
}
void QueryKnown(){
    if(!state.browser)return;
    state.browser->Query(kOfficial);
    if(state.favorites)for(const auto& endpoint:state.favorites->Entries())state.browser->Query(endpoint);
}
std::vector<Listed> Collect(){
    std::vector<Listed> out;
    auto add=[&](const lan::Endpoint& game,const lan::Result* result,bool official){
        for(const auto& l:out)if(l.game==game)return;
        out.push_back({game,result,official,Favorite(game)});
    };
    add(kOfficial,Answer(kOfficial),true);
    if(state.favorites)for(const auto& e:state.favorites->Entries())add(e,Answer(e),false);
    for(const auto& row:state.rows)add(GameEndpoint(row.result),&row.result,false);
    return out;
}
void Footer(const Status& status){
    ImGui::Separator();
    if(!status.message.empty())ImGui::TextWrapped("%s",status.message.c_str());
    if(!state.error.empty())ImGui::TextColored(ImVec4(1,.45f,.35f,1),"%s",state.error.c_str());
    else if(!state.notice.empty())ImGui::TextDisabled("%s",state.notice.c_str());
}
void ToggleFavorite(const lan::Endpoint& endpoint){
    if(!state.favorites)return;
    state.error.clear();state.notice.clear();
    const bool saved=Favorite(endpoint);
    const bool changed=saved?state.favorites->Remove(endpoint):state.favorites->Add(endpoint);
    if(!changed)state.error="Could not update favorites.";
    else if(!state.favorites->Save(state.error))state.error="Could not save favorites: "+state.error;
    else state.notice=saved?"Favorite removed.":"Favorite saved.";
}
void ServersTab(const Status& status){
    if(ImGui::Button("Refresh")){Refresh();QueryKnown();last_refresh=Clock::now();}
    ImGui::SameLine();ImGui::Checkbox("Hide empty",&hide_empty);
    ImGui::SameLine();ImGui::Checkbox("Hide full",&hide_full);
    const auto listed=Collect();
    const float table_h=std::max(160.0f,ImGui::GetContentRegionAvail().y-120.0f);
    if(ImGui::BeginTable("tdm_servers",5,ImGuiTableFlags_Borders|ImGuiTableFlags_RowBg|ImGuiTableFlags_SizingStretchProp|ImGuiTableFlags_ScrollY,ImVec2(0,table_h))){
        ImGui::TableSetupScrollFreeze(0,1);
        ImGui::TableSetupColumn("Server",ImGuiTableColumnFlags_WidthStretch,3.0f);
        ImGui::TableSetupColumn("Players",ImGuiTableColumnFlags_WidthStretch,0.8f);
        ImGui::TableSetupColumn("Map",ImGuiTableColumnFlags_WidthStretch,1.0f);
        ImGui::TableSetupColumn("Ping",ImGuiTableColumnFlags_WidthStretch,0.7f);
        ImGui::TableSetupColumn("Address",ImGuiTableColumnFlags_WidthStretch,1.6f);
        ImGui::TableHeadersRow();
        int shown=0;
        for(size_t i=0;i<listed.size();++i){
            const auto& l=listed[i];
            const bool live=l.result&&!l.result->expired;
            if(live&&hide_empty&&l.result->metadata.players==0&&!l.official)continue;
            if(live&&hide_full&&l.result->metadata.players>=l.result->metadata.capacity)continue;
            ++shown;
            ImGui::PushID(static_cast<int>(i));ImGui::TableNextRow();ImGui::TableNextColumn();
            // Advertisement data is text only, never a formatting string.
            std::string name=l.result?l.result->metadata.name:(l.official?std::string("BLACK Official Server"):Label(l.game));
            if(l.official)name="[OFFICIAL] "+name;
            else if(l.favorite)name="* "+name;
            const bool selected=state.selected&&*state.selected==l.game;
            if(!live)ImGui::PushStyleColor(ImGuiCol_Text,ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            if(ImGui::Selectable(name.c_str(),selected,ImGuiSelectableFlags_SpanAllColumns|ImGuiSelectableFlags_AllowDoubleClick)){
                Select(l.game);
                if(ImGui::IsMouseDoubleClicked(0)&&!status.connecting)Connect(l.game);
            }
            ImGui::TableNextColumn();
            if(live)ImGui::Text("%u / %u",unsigned(l.result->metadata.players),unsigned(l.result->metadata.capacity));else ImGui::TextUnformatted("-");
            ImGui::TableNextColumn();
            if(!l.result)ImGui::TextUnformatted("-");
            else ImGui::TextUnformatted(net::tdm::MapName(l.result->metadata.map));
            ImGui::TableNextColumn();
            if(live)ImGui::Text("%u ms",l.result->ping_ms);else ImGui::TextUnformatted(l.result?"no reply":"...");
            ImGui::TableNextColumn();ImGui::TextUnformatted(Label(l.game).c_str());
            if(!live)ImGui::PopStyleColor();
            ImGui::PopID();
        }
        if(!shown){ImGui::TableNextRow();ImGui::TableNextColumn();ImGui::TextDisabled("No servers match the filters.");}
        ImGui::EndTable();
    }
    ImGui::TextDisabled("Double-click a server to join. * marks a favorite.");
    const auto endpoint=state.selected;
    ImGui::SetNextItemWidth(220);
    ImGui::InputText("Password",state.password.data(),state.password.size(),ImGuiInputTextFlags_Password);
    ImGui::SameLine();ImGui::TextDisabled("(only if the server asks)");
    ImGui::BeginDisabled(!endpoint||status.connecting);
    if(ImGui::Button(status.connecting?"Connecting...":"Join server",ImVec2(160,30))&&endpoint)Connect(*endpoint);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!endpoint||!state.favorites||(endpoint&&*endpoint==kOfficial));
    if(ImGui::Button(endpoint&&Favorite(*endpoint)?"Remove favorite":"Add to favorites",ImVec2(160,30))&&endpoint)ToggleFavorite(*endpoint);
    ImGui::EndDisabled();
}
void DirectTab(const Status& status){
    ImGui::TextWrapped("Join a server by its address: a friend's server, or one that is not in the list.");
    ImGui::Spacing();
    ImGui::SetNextItemWidth(260);
    if(ImGui::InputText("IP and port",state.address.data(),state.address.size()))state.selected.reset();
    const auto endpoint=Parse(state.address.data());
    if(!endpoint)ImGui::TextDisabled("For example 192.168.1.20:1508");
    ImGui::SetNextItemWidth(260);
    ImGui::InputText("Password##direct",state.password.data(),state.password.size(),ImGuiInputTextFlags_Password);
    ImGui::SameLine();ImGui::TextDisabled("(only if the server asks)");
    ImGui::Spacing();
    ImGui::BeginDisabled(!endpoint||status.connecting);
    if(ImGui::Button(status.connecting?"Connecting...":"Connect",ImVec2(160,30))&&endpoint)Connect(*endpoint);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!endpoint||!state.favorites);
    if(ImGui::Button(endpoint&&Favorite(*endpoint)?"Remove favorite":"Add to favorites",ImVec2(160,30))&&endpoint)ToggleFavorite(*endpoint);
    ImGui::EndDisabled();
    if(const auto last=Parse(state.options.last_server.c_str())){
        ImGui::Spacing();ImGui::TextDisabled("Last server:");ImGui::SameLine();
        if(ImGui::SmallButton(Label(*last).c_str()))Select(*last);
    }
    ImGui::Spacing();
    if(ImGui::TreeNode("Advanced: secure session (TLS)")){
        ImGui::InputText("Identity (.toml)",state.config.data(),state.config.size());
        ImGui::TextWrapped("Only for TLS TDM servers: the file holds your certificate and key, the certificate authority, and the expected server identity. Leave it empty to join a dedicated server or a host by IP.");
        ImGui::TreePop();
    }
}
}
void Draw(){
    Receive();
    const Status status=state.options.on_status?state.options.on_status():Status{};
    // the list stays fresh while the menu is open
    if(state.started&&Clock::now()-last_refresh>std::chrono::seconds(15)){
        last_refresh=Clock::now();
        if(state.browser)state.browser->Query({"255.255.255.255",state.options.discovery_port},true);
        QueryKnown();
    }
    ImGui::TextColored(ImVec4(.86f,.69f,.34f,1),"TEAM DEATHMATCH");
    ImGui::SameLine();ImGui::TextDisabled("Black Ops vs Seventh Wave  |  v%s",game::kModVersion);
    ImGui::SetNextItemWidth(220);
    ImGui::InputText("Player name",state.name.data(),state.name.size());
    ImGui::SameLine();ImGui::TextDisabled("(shown to other players)");
    ImGui::Spacing();
    if(ImGui::BeginTabBar("tdm_tabs")){
        if(ImGui::BeginTabItem("Servers")){ServersTab(status);ImGui::EndTabItem();}
        if(ImGui::BeginTabItem("Direct connect")){DirectTab(status);ImGui::EndTabItem();}
        ImGui::EndTabBar();
    }
    Footer(status);
}
}
#else
namespace game::tdm::menu {
void Init(Options){}
bool Enabled(){return false;}
void Shutdown(){}
void Draw(){ImGui::TextWrapped("TDM multiplayer is unavailable in this build.");}
}
#endif
