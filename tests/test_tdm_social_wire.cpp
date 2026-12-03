#include "net/tdm/social_wire.h"
#include <cassert>
#include <cstdio>
using namespace net::tdm;
namespace wire=net::tdm::social_wire;
namespace {
ServerRunId Run(){ServerRunId run;run.bytes[0]=1;return run;}
ParticipantRef Owner(uint8_t slot){return {Run(),uint64_t(slot)+1,slot};}
void Put64(auto& bytes,size_t at,uint64_t value){for(unsigned i=0;i<8;++i)bytes[at+i]=uint8_t(value>>(8*i));}
}
int main(){
    social::ChatRequest request{0x0807060504030201ULL,2,social::Channel::Team,"Olá equipe"};
    const auto chat=*wire::EncodeChatRequest(request);assert(chat.size()==275&&chat[0]==1&&chat[7]==8&&chat[16]==1);
    assert(wire::DecodeChatRequest(chat)==request);
    {auto bad=chat;bad.back()=1;assert(!wire::DecodeChatRequest(bad));bad=chat;bad[16]=2;assert(!wire::DecodeChatRequest(bad));bad=chat;bad[17]=0;bad[18]=0;assert(!wire::DecodeChatRequest(bad));bad=chat;bad[19]=0x1b;assert(!wire::DecodeChatRequest(bad));}
    for(const std::string& text:{std::string(257,'x'),std::string("bad\nline"),std::string("\xc0\xaf"),std::string("\xe2\x80\xae")}){auto bad=request;bad.text=text;assert(!wire::EncodeChatRequest(bad));}
    auto maximum=request;maximum.text=std::string(256,'x');assert(wire::DecodeChatRequest(*wire::EncodeChatRequest(maximum))==maximum);
    social::MessageId id{Run(),1,3};wire::ChatAck ack{2,{social::ChatStatus::Accepted,id,true}};
    auto ack_bytes=*wire::EncodeChatAck(ack);auto ack_decoded=wire::DecodeChatAck(ack_bytes);assert(ack_decoded&&ack_decoded->request_sequence==2&&ack_decoded->ack.message==id&&ack_decoded->ack.duplicate);
    {auto bad=ack_bytes;bad[9]=2;assert(!wire::DecodeChatAck(bad));bad=ack_bytes;bad[8]=255;assert(!wire::DecodeChatAck(bad));}
    ack.ack.status=social::ChatStatus::RateLimited;assert(!wire::EncodeChatAck(ack));ack.ack.message.reset();ack.ack.duplicate=false;assert(wire::EncodeChatAck(ack));
    social::Message message;message.id=id;message.sender=Owner(2);message.sender_name="Player 3";message.text="Team only";message.channel=social::Channel::Team;message.team=combat::Team::SeventhWave;message.recipients[1]=Owner(1);
    const auto delivery=*wire::EncodeChatMessage(message);assert(delivery.size()==382);auto delivered=wire::DecodeChatMessage(delivery);assert(delivered&&delivered->id==id&&delivered->sender==message.sender&&delivered->text==message.text&&delivered->team==message.team);
    for(const auto& recipient:delivered->recipients)assert(!recipient); // Recipient selection stays server-side.
    {auto bad=delivery;bad[58]=255;assert(!wire::DecodeChatMessage(bad));bad=delivery;bad[62+message.sender_name.size()]=1;assert(!wire::DecodeChatMessage(bad));bad=delivery;bad.back()=1;assert(!wire::DecodeChatMessage(bad));bad=delivery;bad[32]=2;assert(!wire::DecodeChatMessage(bad));}
    message.channel=social::Channel::Global;assert(!wire::EncodeChatMessage(message));message.team.reset();assert(wire::EncodeChatMessage(message));
    assert(wire::DecodeReceipt(*wire::EncodeReceipt(id))==id);id.sequence=0;assert(!wire::EncodeReceipt(id));id.sequence=3;
    social::AdminRequest admin{1,2,social::AdminKind::StageRules,{600,50},3,4};const auto admin_bytes=*wire::EncodeAdminRequest(admin);assert(admin_bytes.size()==41&&wire::DecodeAdminRequest(admin_bytes)==admin);
    {auto bad=admin;bad.expected_revision=0;assert(!wire::EncodeAdminRequest(bad));bad=admin;bad.kind=social::AdminKind::Reset;assert(!wire::EncodeAdminRequest(bad));bad.rules={};assert(wire::EncodeAdminRequest(bad));bad=admin;bad.rules.duration_seconds=0;assert(!wire::EncodeAdminRequest(bad));auto bytes=admin_bytes;bytes[16]=255;assert(!wire::DecodeAdminRequest(bytes));}
    wire::AdminReply admin_reply{2,{social::AdminStatus::Applied,3,4,true}};const auto admin_reply_bytes=*wire::EncodeAdminReply(admin_reply);const auto admin_decoded=wire::DecodeAdminReply(admin_reply_bytes);assert(admin_decoded&&admin_decoded->request_id==2&&admin_decoded->ack.status==social::AdminStatus::Applied&&admin_decoded->ack.match==3&&admin_decoded->ack.revision==4&&admin_decoded->ack.duplicate);
    {auto bad=admin_reply_bytes;bad[8]=255;assert(!wire::DecodeAdminReply(bad));bad=admin_reply_bytes;bad[9]=2;assert(!wire::DecodeAdminReply(bad));}
    wire::TeamRequest team{1,2,combat::Team::SeventhWave};const auto team_bytes=*wire::EncodeTeamRequest(team);const auto team_decoded=wire::DecodeTeamRequest(team_bytes);assert(team_decoded&&team_decoded->epoch==1&&team_decoded->request_id==2&&team_decoded->team==team.team);
    wire::TeamReply team_reply{2,1,wire::TeamStatus::Queued,team.team};const auto team_reply_bytes=*wire::EncodeTeamReply(team_reply);assert(wire::DecodeTeamReply(team_reply_bytes)->pending==team.team);
    {auto bad=team_reply;bad.pending.reset();assert(!wire::EncodeTeamReply(bad));bad=team_reply;bad.status=wire::TeamStatus::RateLimited;assert(wire::EncodeTeamReply(bad));bad.pending.reset();assert(wire::DecodeTeamReply(*wire::EncodeTeamReply(bad)));auto bytes=team_reply_bytes;bytes[16]=255;assert(!wire::DecodeTeamReply(bytes));}
    wire::MatchState state;state.run=Run();state.epoch=3;state.revision=4;state.phase=match::Phase::Playing;state.elapsed_ms=123;state.remaining_ms=state.active.duration_ms-123;state.score={2,3};
    state.entries[0]=wire::MatchEntry{Owner(5),combat::Team::SeventhWave,3,2,combat::Team::BlackOps,false,4,3000,0,true};
    state.entries[7]=wire::MatchEntry{Owner(1),combat::Team::BlackOps,2,3,{},true,5,0,2000,false};
    const auto match_bytes=*wire::EncodeMatchState(state);assert(match_bytes.size()==512&&match_bytes[87]==2&&match_bytes[88+24]==1&&match_bytes[141+24]==5);
    const auto match_decoded=wire::DecodeMatchState(match_bytes);assert(match_decoded&&match_decoded->entries[1]&&match_decoded->entries[5]&&match_decoded->entries[5]->admin&&match_decoded->entries[5]->respawn_remaining_ms==3000&&match_decoded->score==state.score);
    assert(wire::EncodeMatchState(*match_decoded)==match_bytes);
    for(size_t at:{size_t(56),size_t(57),size_t(58),size_t(87),size_t(88+25),size_t(88+34),size_t(88+35),size_t(88+52)}){auto bad=match_bytes;bad[at]=254;assert(!wire::DecodeMatchState(bad));}
    {auto bad=match_bytes;bad.back()=1;assert(!wire::DecodeMatchState(bad));bad=match_bytes;bad[141+24]=1;assert(!wire::DecodeMatchState(bad));bad=match_bytes;Put64(bad,16,0);assert(!wire::DecodeMatchState(bad));}
    wire::MatchState full;full.run=Run();full.epoch=full.revision=1;for(uint8_t slot=0;slot<8;++slot)full.entries[slot]=wire::MatchEntry{Owner(slot),combat::Team::BlackOps,0,0,{},true,1,0,0,false};assert(wire::DecodeMatchState(*wire::EncodeMatchState(full)));
    {
        match::View view;view.epoch=4;view.phase=match::Phase::Countdown;view.countdown_ms=10000;view.players[0]=match::Player{Owner(0),{},combat::Team::BlackOps,0,0,1,true,0,10000,{}};
        std::array<bool,8> admins{};admins[0]=true;
        auto projected=wire::FromView(view,Run(),5,12500,admins);assert(projected&&projected->countdown_remaining_ms==2500&&projected->remaining_ms==0&&projected->elapsed_ms==0&&projected->entries[0]->admin);
        assert(!wire::FromView(view,Run(),5,9999,admins));
        view.phase=match::Phase::Playing;view.started_ms=15000;projected=wire::FromView(view,Run(),5,15100,admins);assert(projected&&projected->elapsed_ms==100&&projected->remaining_ms==599900&&projected->countdown_remaining_ms==0);
        view.players[0]->alive=false;view.players[0]->died_ms=15100;projected=wire::FromView(view,Run(),5,16000,admins);assert(projected&&projected->entries[0]->respawn_remaining_ms==2100&&projected->entries[0]->protection_remaining_ms==0);
        view.phase=match::Phase::Finished;view.reason=match::EndReason::KillLimit;view.winner=match::Winner::BlackOps;projected=wire::FromView(view,Run(),5,17000,admins);assert(projected&&projected->remaining_ms==0&&projected->countdown_remaining_ms==0&&projected->entries[0]->respawn_remaining_ms==0);
        // Two servers with shifted clock origins produce identical relative timing fields.
        auto shifted=view;shifted.started_ms+=100000;shifted.players[0]->died_ms+=100000;const auto shifted_state=wire::FromView(shifted,Run(),5,117000,admins);assert(shifted_state&&wire::EncodeMatchState(*shifted_state)==wire::EncodeMatchState(*projected));
    }
    std::puts("TDM social wire: bounded chat/Admin/team codecs, strict identities and relative match snapshots passed");
}
