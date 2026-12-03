#include "net/tdm/social_log.h"
#include <cassert>
#include <iostream>
#include <unistd.h>
using namespace net::tdm;
int main(){
    const auto root=std::filesystem::temp_directory_path()/("tdm-log-"+std::to_string(getpid()));
    std::filesystem::remove_all(root);
    social::LogRecord record;record.accepted_ms=42;record.actor.connection=7;record.actor.slot=2;
    record.actor_name="Player \"7\"";
    social::Message message;message.id.epoch=3;message.id.sequence=9;
    message.text="hello \\ world";message.channel=social::Channel::Team;record.chat=message;
    {social::LogWriter writer(root);assert(writer.Push(record));}
    std::ifstream input(root/"social.jsonl");std::string line;std::getline(input,line);
    assert(line.find("\"text\":\"hello \\\\ world\"")!=std::string::npos);
    assert(line.find("\"name\":\"Player \\\"7\\\"\"")!=std::string::npos);
    assert(line.find("\"channel\":\"team\"")!=std::string::npos);
    input.close();
    // Existing oversized file rotates before appending; older generations cap at3.
    {std::ofstream large(root/"social.jsonl",std::ios::trunc);large<<std::string(1024*1024,'x');}
    {social::LogWriter writer(root);assert(writer.Push(record));}
    assert(std::filesystem::file_size(root/"social.jsonl.1")==1024*1024);
    assert(std::filesystem::file_size(root/"social.jsonl")<2048);
    std::filesystem::remove_all(root);
    std::cout<<"TDM social log: async drain, JSON escaping and bounded rotation passed\n";
}
