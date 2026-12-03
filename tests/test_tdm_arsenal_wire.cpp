#include "net/tdm/arsenal_wire.h"
#include <cassert>
#include <iostream>
using namespace net::tdm;
int main(){
    namespace aw=arsenal_wire;
    aw::Request request{{{2},3},9,aw::Action::Select,14};
    auto bytes=aw::EncodeRequest(request);assert(bytes&&bytes->size()==29&&(*bytes)[25]==14);
    assert(aw::DecodeRequest(*bytes)->sequence==9);
    (*bytes)[24]=255;assert(!aw::DecodeRequest(*bytes));
    request.weapon=7;assert(!aw::EncodeRequest(request));request.weapon=240;assert(!aw::EncodeRequest(request));
    request.action=aw::Action::Fire;request.weapon=1;assert(!aw::EncodeRequest(request));
    aw::Reply reply{9,arsenal::Status::Committed,aw::Inventory{{{2},3},14,8,32,2,100,0,9}};
    auto encoded=aw::EncodeReply(reply);assert(encoded&&aw::DecodeReply(*encoded)->inventory->magazine==8);
    for(size_t n=0;n<encoded->size();++n)assert(!aw::DecodeReply(std::span{*encoded}.first(n)));
    (*encoded)[9]=0;assert(!aw::DecodeReply(*encoded));
    reply.inventory.reset();encoded=aw::EncodeReply(reply);assert(encoded&&aw::DecodeReply(*encoded));
    (*encoded)[8]=255;assert(!aw::DecodeReply(*encoded));
    for(auto kind:{gameplay::Kind::ArsenalRequest,gameplay::Kind::ArsenalReply,gameplay::Kind::InventoryRequest,gameplay::Kind::InventoryReply}){
        assert(gameplay::PayloadSize(kind)>0&&gameplay::PayloadSize(kind)<=gameplay::kPayloadBytes);
    }
    std::cout<<"TDM arsenal wire: bounded intents, inventory, reserved tails and verified identities passed\n";
}
