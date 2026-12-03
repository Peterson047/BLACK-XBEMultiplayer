#pragma once
#include "net/tdm/social.h"
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

namespace net::tdm::social {
// Disk ownership belongs exclusively to the worker. The engine never waits on
// disk I/O. Queue admission fails closed; accepted records drain on shutdown.
class LogWriter {
public:
    explicit LogWriter(std::filesystem::path directory):directory_(std::move(directory)),worker_([this]{Run();}){}
    ~LogWriter(){ {std::lock_guard lock(mutex_);stopping_=true;} wake_.notify_one();worker_.join(); }
    LogWriter(const LogWriter&)=delete;
    LogWriter& operator=(const LogWriter&)=delete;
    bool Push(const LogRecord& record){
        std::lock_guard lock(mutex_);
        if(stopping_||failed_||queue_.size()>=256)return false;
        queue_.push_back(record);wake_.notify_one();return true;
    }
    bool Failed()const{std::lock_guard lock(mutex_);return failed_;}
private:
    static constexpr uint64_t kFileLimit=1024*1024;
    std::filesystem::path directory_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<LogRecord> queue_;
    bool stopping_=false,failed_=false;
    std::thread worker_;
    static std::string Quote(std::string_view text){
        constexpr char hex[]="0123456789abcdef";
        std::string result="\"";
        for(unsigned char c:text){
            if(c=='"'||c=='\\'){result+='\\';result+=char(c);}
            else if(c<32){result+="\\u00";result+=hex[c>>4];result+=hex[c&15];}
            else result+=char(c);
        }
        return result+'"';
    }
    static std::string Encode(const LogRecord& record){
        std::string result="{\"accepted_ms\":"+std::to_string(record.accepted_ms)+
            ",\"connection\":"+std::to_string(record.actor.connection)+
            ",\"slot\":"+std::to_string(record.actor.slot)+",\"name\":"+Quote(record.actor_name);
        if(record.chat){const auto& chat=*record.chat;
            result+=",\"kind\":\"chat\",\"epoch\":"+std::to_string(chat.id.epoch)+
                ",\"sequence\":"+std::to_string(chat.id.sequence)+
                ",\"channel\":"+Quote(chat.channel==Channel::Team?"team":"global")+",\"text\":"+Quote(chat.text);
        }else if(record.command){
            result+=",\"kind\":\"admin\",\"request\":"+std::to_string(record.command->request_id)+
                ",\"command\":"+Quote(record.command->kind==AdminKind::Reset?"reset":"stage_rules")+
                ",\"status\":"+std::to_string(record.result?int(record.result->status):int(AdminStatus::Failed));
        }
        return result+"}\n";
    }
    void Run(){
        try{
            std::filesystem::create_directories(directory_);
            auto path=directory_/"social.jsonl";
            uint64_t bytes=std::filesystem::exists(path)?std::filesystem::file_size(path):0;
            std::ofstream stream(path,std::ios::app|std::ios::binary);
            if(!stream)throw std::runtime_error("log open");
            for(;;){
                LogRecord record;
                {std::unique_lock lock(mutex_);wake_.wait(lock,[this]{return stopping_||!queue_.empty();});
                    if(queue_.empty()&&stopping_)break;
                    record=std::move(queue_.front());queue_.pop_front();}
                const auto line=Encode(record);
                if(bytes+line.size()>kFileLimit){
                    stream.close();
                    for(int i=3;i>=1;--i){const auto old=directory_/("social.jsonl."+std::to_string(i));
                        const auto next=directory_/("social.jsonl."+std::to_string(i+1));
                        if(i==3)std::filesystem::remove(old);
                        else if(std::filesystem::exists(old))std::filesystem::rename(old,next);}
                    std::filesystem::rename(path,directory_/"social.jsonl.1");
                    stream.open(path,std::ios::trunc|std::ios::binary);bytes=0;
                }
                stream<<line;stream.flush();if(!stream)throw std::runtime_error("log write");bytes+=line.size();
            }
        }catch(...){std::lock_guard lock(mutex_);failed_=true;}
    }
};
}
