#include "net/tdm/discovery.h"
#include "net/tdm/map_catalog.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <filesystem>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <random>
#include <thread>

namespace net::tdm::discovery {
namespace {
using Clock=std::chrono::steady_clock;
using Time=Clock::time_point;
// The sockets of both systems behind one face: Winsock on Windows, POSIX elsewhere.
#ifdef _WIN32
using NativeSocket=SOCKET;
constexpr NativeSocket kInvalidSocket=INVALID_SOCKET;
using socklen_t=int;
constexpr int kRecvFlags=0,kSendFlags=0;  // the socket is non-blocking already; no MSG_TRUNC
void CloseSocket(NativeSocket fd){closesocket(fd);}
bool NonBlocking(NativeSocket fd){u_long one=1;return ioctlsocket(fd,FIONBIO,&one)==0;}
int PollIn(NativeSocket fd,int timeout_ms){WSAPOLLFD entry{fd,POLLRDNORM,0};return WSAPoll(&entry,1,timeout_ms);}
// a datagram larger than the buffer is an error on Windows, not a short read: skip it
bool Oversized(){return WSAGetLastError()==WSAEMSGSIZE;}
bool StartSockets(){static const bool started=[]{WSADATA data;return WSAStartup(MAKEWORD(2,2),&data)==0;}();return started;}
#else
using NativeSocket=int;
constexpr NativeSocket kInvalidSocket=-1;
constexpr int kRecvFlags=MSG_TRUNC,kSendFlags=MSG_DONTWAIT;
void CloseSocket(NativeSocket fd){::close(fd);}
bool NonBlocking(NativeSocket fd){return fcntl(fd,F_SETFL,fcntl(fd,F_GETFL,0)|O_NONBLOCK)==0;}
int PollIn(NativeSocket fd,int timeout_ms){pollfd entry{fd,POLLIN,0};return poll(&entry,1,timeout_ms);}
bool Oversized(){return false;}
bool StartSockets(){return true;}
#endif
template<class T>const char* Option(const T& value){return reinterpret_cast<const char*>(&value);}
long long Receive(NativeSocket fd,std::span<uint8_t> bytes,sockaddr_in& from,socklen_t& size){
    return recvfrom(fd,reinterpret_cast<char*>(bytes.data()),int(bytes.size()),kRecvFlags,reinterpret_cast<sockaddr*>(&from),&size);
}
long long Send(NativeSocket fd,const uint8_t* data,size_t size,const sockaddr_in& to){
    return sendto(fd,reinterpret_cast<const char*>(data),int(size),kSendFlags,reinterpret_cast<const sockaddr*>(&to),sizeof to);
}
struct Socket {NativeSocket fd=kInvalidSocket;~Socket(){if(fd!=kInvalidSocket)CloseSocket(fd);}};
void Put(std::span<uint8_t> bytes,size_t at,uint64_t value,unsigned count){for(unsigned i=0;i<count;++i)bytes[at+i]=uint8_t(value>>(8*i));}
uint64_t Get(std::span<const uint8_t> bytes,size_t at,unsigned count){uint64_t value=0;for(unsigned i=0;i<count;++i)value|=uint64_t(bytes[at+i])<<(8*i);return value;}
bool Name(const std::string& name) {
    if(name.empty()||name.size()>64)return false;
    for(size_t i=0;i<name.size();) {
        const auto first=uint8_t(name[i++]);if(first<0x20||first==0x7f)return false;
        if(first<0x80)continue;
        unsigned rest=0;uint32_t code=0,minimum=0;
        if(first>=0xc2&&first<=0xdf){rest=1;code=first&31;minimum=0x80;}
        else if(first>=0xe0&&first<=0xef){rest=2;code=first&15;minimum=0x800;}
        else if(first>=0xf0&&first<=0xf4){rest=3;code=first&7;minimum=0x10000;}
        else return false;
        if(i+rest>name.size())return false;
        while(rest--){const auto next=uint8_t(name[i++]);if((next&0xc0)!=0x80)return false;code=(code<<6)|(next&63);}
        if(code<minimum||code>0x10ffff||(code>=0xd800&&code<=0xdfff)||(code>=0x80&&code<=0x9f)||code==0x2028||code==0x2029||(code>=0x202a&&code<=0x202e)||(code>=0x2066&&code<=0x2069))return false;
    }return true;
}
bool Valid(const Metadata& metadata){return Name(metadata.name)&&FindMap(metadata.map)&&metadata.capacity==8&&metadata.players<=8&&metadata.game_port;}
bool Address(const Endpoint& endpoint,sockaddr_in& address) {
    if(endpoint.address.empty()||endpoint.address.size()>15||endpoint.address.find('\0')!=std::string::npos)return false;
    address={};address.sin_family=AF_INET;address.sin_port=htons(endpoint.port);
    return endpoint.port&&inet_pton(AF_INET,endpoint.address.c_str(),&address.sin_addr)==1;
}
Endpoint Source(const sockaddr_in& address,uint16_t port) {
    char text[INET_ADDRSTRLEN]{};inet_ntop(AF_INET,&address.sin_addr,text,sizeof text);return {text,port};
}
bool Open(Socket& socket,const std::string& bind_address,uint16_t port,bool broadcast) {
    if(bind_address.empty()||bind_address.size()>15||bind_address.find('\0')!=std::string::npos)return false;
    if(!StartSockets())return false;
    socket.fd=::socket(AF_INET,SOCK_DGRAM,0);if(socket.fd==kInvalidSocket)return false;
    const int one=1,buffer=65536;
    setsockopt(socket.fd,SOL_SOCKET,SO_RCVBUF,Option(buffer),sizeof buffer);
    setsockopt(socket.fd,SOL_SOCKET,SO_REUSEADDR,Option(one),sizeof one);
#ifdef SO_REUSEPORT
    setsockopt(socket.fd,SOL_SOCKET,SO_REUSEPORT,Option(one),sizeof one);
#endif
    if(broadcast&&setsockopt(socket.fd,SOL_SOCKET,SO_BROADCAST,Option(one),sizeof one)<0)return false;
    if(!NonBlocking(socket.fd))return false;
    sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(port);
    return inet_pton(AF_INET,bind_address.c_str(),&address.sin_addr)==1&&bind(socket.fd,reinterpret_cast<sockaddr*>(&address),sizeof address)==0;
}
std::string Key(const Endpoint& endpoint){return endpoint.address+":"+std::to_string(endpoint.port);}
struct Worker {
    mutable std::mutex mutex;std::condition_variable ready;std::thread thread;std::atomic<bool> stop{false};
    bool initialized=false,success=false,running=false;std::string error;uint16_t port=0;
    void Started(bool ok,const char* why,uint16_t bound=0){std::lock_guard lock(mutex);success=running=ok;error=why;port=bound;initialized=true;ready.notify_all();}
    template<class Run>bool Start(std::string& message,Run run) {
        if(thread.joinable()){message="worker already started";return false;}
        {std::lock_guard lock(mutex);initialized=success=running=false;stop=false;}
        try{thread=std::thread([this,run]{try{run();}catch(...){std::lock_guard lock(mutex);running=false;if(!initialized){initialized=true;success=false;error="worker initialization failed";ready.notify_all();}}});}
        catch(...){message="cannot start worker";return false;}
        std::unique_lock lock(mutex);ready.wait(lock,[this]{return initialized;});message=error;return success;
    }
    void Stop(){stop=true;if(thread.joinable())thread.join();std::lock_guard lock(mutex);running=false;}
    ~Worker(){Stop();}
};
}
std::optional<Endpoint> Normalize(const Endpoint& endpoint){sockaddr_in address;if(!Address(endpoint,address))return {};return Source(address,endpoint.port);}
std::optional<std::array<uint8_t,16>> EncodeQuery(uint64_t nonce) {
    if(!nonce)return {};std::array<uint8_t,16> bytes{'T','D','Q','2',2,0,0,0};Put(bytes,8,nonce,8);return bytes;
}
std::optional<uint64_t> DecodeQuery(std::span<const uint8_t> bytes) {
    if(bytes.size()!=16||bytes[0]!='T'||bytes[1]!='D'||bytes[2]!='Q'||bytes[3]!='2'||bytes[4]!=2||bytes[5]||bytes[6]||bytes[7])return {};
    const auto nonce=Get(bytes,8,8);return nonce?std::optional{nonce}:std::nullopt;
}
std::optional<ResponseBytes> EncodeResponse(const Advertisement& response) {
    if(!response.nonce||!Valid(response.metadata))return {};ResponseBytes result;
    auto& b=result.bytes;const auto& m=response.metadata;b[0]='T';b[1]='D';b[2]='R';b[3]='2';b[4]=2;b[5]=m.capacity;b[6]=m.players;b[7]=m.map;
    Put(b,8,response.nonce,8);Put(b,16,m.game_port,2);b[18]=uint8_t(m.name.size());std::copy(m.name.begin(),m.name.end(),b.begin()+20);result.size=20+m.name.size();return result;
}
std::optional<Advertisement> DecodeResponse(std::span<const uint8_t> bytes) {
    if(bytes.size()<21||bytes.size()>84||bytes[0]!='T'||bytes[1]!='D'||bytes[2]!='R'||bytes[3]!='2'||bytes[4]!=2||bytes[19]||bytes[18]!=bytes.size()-20)return {};
    Advertisement response;response.nonce=Get(bytes,8,8);response.metadata={std::string(bytes.begin()+20,bytes.end()),bytes[7],bytes[5],bytes[6],uint16_t(Get(bytes,16,2))};
    return response.nonce&&Valid(response.metadata)?std::optional{response}:std::nullopt;
}
struct Responder::Impl {
    explicit Impl(ResponderOptions value):options(std::move(value)),metadata(options.metadata){}
    ResponderOptions options;Metadata metadata;Worker worker;
    void Run(){
        Socket socket;if(!Open(socket,options.bind_address,options.port,false)){worker.Started(false,"UDP bind failed");return;}
        sockaddr_in local{};socklen_t length=sizeof local;if(getsockname(socket.fd,reinterpret_cast<sockaddr*>(&local),&length)<0){worker.Started(false,"UDP port lookup failed");return;}
        worker.Started(true,"",ntohs(local.sin_port));
        Time window=Clock::now();unsigned global=0;
        struct Rate{Time window;unsigned count=0;};std::map<uint32_t,Rate> sources;
        while(!worker.stop){
            if(PollIn(socket.fd,20)<=0)continue;
            unsigned received=0;
            for(;received<32;++received){
                std::array<uint8_t,256> bytes{};sockaddr_in from{};socklen_t size=sizeof from;
                const auto count=Receive(socket.fd,bytes,from,size);
                if(count<0){if(Oversized())continue;break;}if(size!=sizeof from||from.sin_family!=AF_INET||size_t(count)>bytes.size())continue;
                const auto nonce=DecodeQuery(std::span(bytes).first(size_t(count)));if(!nonce)continue;
                const auto now=Clock::now();if(now-window>=std::chrono::seconds(1)){window=now;global=0;}
                if(global>=32)continue;
                for(auto it=sources.begin();it!=sources.end();)if(now-it->second.window>=std::chrono::seconds(1))it=sources.erase(it);else ++it;
                auto it=sources.find(from.sin_addr.s_addr);if(it==sources.end()){if(sources.size()>=32)continue;it=sources.emplace(from.sin_addr.s_addr,Rate{now,0}).first;}
                if(it->second.count>=4)continue;++it->second.count;++global;
                Metadata current;{std::lock_guard lock(worker.mutex);current=metadata;}
                const auto response=EncodeResponse({*nonce,current});if(response)Send(socket.fd,response->bytes.data(),response->size,from);
            }
            if(received==32)std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
};
Responder::Responder(ResponderOptions options):impl_(std::make_unique<Impl>(std::move(options))){}
Responder::~Responder(){Stop();}
bool Responder::Start(std::string& error){{std::lock_guard lock(impl_->worker.mutex);if(!Valid(impl_->metadata)){error="invalid public metadata";return false;}}return impl_->worker.Start(error,[this]{impl_->Run();});}
void Responder::Stop(){impl_->worker.Stop();}
uint16_t Responder::Port()const{std::lock_guard lock(impl_->worker.mutex);return impl_->worker.port;}
bool Responder::SetMetadata(const Metadata& metadata){if(!Valid(metadata))return false;std::lock_guard lock(impl_->worker.mutex);impl_->metadata=metadata;return true;}
struct Browser::Impl {
    explicit Impl(BrowserOptions value):options(value){}
    BrowserOptions options;Worker worker;
    struct Request{Endpoint target;bool broadcast;};std::deque<Request> requests;
    std::deque<Result> results;
    uint64_t last_nonce=0;
    void Emit(const Result& result){
        std::lock_guard lock(worker.mutex);for(auto& queued:results)if(queued.endpoint==result.endpoint){queued=result;return;}
        if(results.size()<128)results.push_back(result);
    }
    void Run(){
        Socket socket;if(!Open(socket,"0.0.0.0",0,true)){worker.Started(false,"UDP browser socket failed");return;}
        if(!last_nonce){std::random_device random;last_nonce=(uint64_t(random())<<32)^uint64_t(random());if(!last_nonce)last_nonce=1;}
        worker.Started(true,"");
        struct Pending{Endpoint endpoint;bool broadcast;Time sent;};std::map<uint64_t,Pending> pending;
        struct Seen{Result result;Time received;};std::map<std::string,Seen> seen;
        while(!worker.stop){
            std::deque<Request> commands;{std::lock_guard lock(worker.mutex);commands.swap(requests);}
            for(const auto& command:commands){
                if(pending.size()>=64||last_nonce==std::numeric_limits<uint64_t>::max())continue;
                sockaddr_in target;if(!Address(command.target,target))continue;
                const auto nonce=++last_nonce;const auto query=*EncodeQuery(nonce);const auto sent=Clock::now();
                if(Send(socket.fd,query.data(),query.size(),target)==(long long)query.size())pending.emplace(nonce,Pending{command.target,command.broadcast,sent});
            }
            const int ready=PollIn(socket.fd,20);
            if(ready>0)for(unsigned received=0;received<64;++received){
                std::array<uint8_t,256> bytes{};sockaddr_in from{};socklen_t size=sizeof from;
                const auto count=Receive(socket.fd,bytes,from,size);
                if(count<0){if(Oversized())continue;break;}if(size!=sizeof from||from.sin_family!=AF_INET||size_t(count)>bytes.size())continue;
                const auto response=DecodeResponse(std::span(bytes).first(size_t(count)));if(!response)continue;
                const auto request=pending.find(response->nonce);if(request==pending.end())continue;
                const auto now=Clock::now();const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(now-request->second.sent).count();
                if(elapsed<0||elapsed>options.query_timeout_ms||ntohs(from.sin_port)!=request->second.endpoint.port)continue;
                const auto source=Source(from,response->metadata.game_port);
                if(!request->second.broadcast&&source.address!=request->second.endpoint.address)continue;
                Result result{source,response->metadata,response->nonce,uint32_t(elapsed),false};const auto key=Key(source);
                if(seen.find(key)==seen.end()&&seen.size()>=128)continue;
                seen[key]={result,now};Emit(result);
                // A broadcast nonce remains open for multiple responders.
                if(!request->second.broadcast)pending.erase(request);
            }
            const auto now=Clock::now();
            for(auto it=pending.begin();it!=pending.end();)if(now-it->second.sent>=std::chrono::milliseconds(options.query_timeout_ms))it=pending.erase(it);else ++it;
            for(auto it=seen.begin();it!=seen.end();)if(now-it->second.received>=std::chrono::milliseconds(options.expiry_ms)){
                auto expired=it->second.result;expired.expired=true;Emit(expired);it=seen.erase(it);
            }else ++it;
        }
        std::lock_guard lock(worker.mutex);requests.clear();
    }
};
Browser::Browser(BrowserOptions options):impl_(std::make_unique<Impl>(options)){}
Browser::~Browser(){Stop();}
bool Browser::Start(std::string& error){const auto o=impl_->options;if(!o.query_timeout_ms||o.query_timeout_ms>60000||o.expiry_ms<o.query_timeout_ms||o.expiry_ms>60000){error="invalid browser deadlines";return false;}return impl_->worker.Start(error,[this]{impl_->Run();});}
void Browser::Stop(){impl_->worker.Stop();std::lock_guard lock(impl_->worker.mutex);impl_->requests.clear();impl_->results.clear();}
bool Browser::Query(const Endpoint& endpoint,bool broadcast){const auto normalized=Normalize(endpoint);if(!normalized)return false;std::lock_guard lock(impl_->worker.mutex);if(!impl_->worker.running||impl_->requests.size()>=64)return false;impl_->requests.push_back({*normalized,broadcast});return true;}
std::optional<Result> Browser::Poll(){std::lock_guard lock(impl_->worker.mutex);if(impl_->results.empty())return {};auto result=impl_->results.front();impl_->results.pop_front();return result;}
bool Favorites::Add(const Endpoint& endpoint){const auto normalized=Normalize(endpoint);if(!normalized||entries_.size()>=128||std::find(entries_.begin(),entries_.end(),*normalized)!=entries_.end())return false;entries_.push_back(*normalized);return true;}
bool Favorites::Remove(const Endpoint& endpoint){const auto normalized=Normalize(endpoint);if(!normalized)return false;const auto it=std::find(entries_.begin(),entries_.end(),*normalized);if(it==entries_.end())return false;entries_.erase(it);return true;}
bool Favorites::Load(std::string& error){
    std::ifstream file(path_,std::ios::binary);if(!file){error="cannot open favorites";return false;}
    std::string text;char buffer[4096];while(file.read(buffer,sizeof buffer)||file.gcount()){text.append(buffer,size_t(file.gcount()));if(text.size()>65536){error="favorites too large";return false;}}
    if(!file.eof()||!text.starts_with("TDM-FAVORITES 1\n")){error="invalid favorites header/read";return false;}
    std::vector<Endpoint> parsed;size_t at=16;
    while(at<text.size()){
        const auto end=text.find('\n',at);if(end==std::string::npos){error="unterminated favorites entry";return false;}
        const auto line=text.substr(at,end-at);const auto colon=line.find(':');if(colon==std::string::npos||line.find(':',colon+1)!=std::string::npos){error="invalid favorites endpoint";return false;}
        unsigned port=0;const auto number=std::string_view(line).substr(colon+1);const auto converted=std::from_chars(number.data(),number.data()+number.size(),port);
        const auto endpoint=Normalize({line.substr(0,colon),uint16_t(port)});
        if(converted.ec!=std::errc{}||converted.ptr!=number.data()+number.size()||!port||port>65535||!endpoint||parsed.size()>=128||std::find(parsed.begin(),parsed.end(),*endpoint)!=parsed.end()){error="invalid/duplicate favorites entry";return false;}
        parsed.push_back(*endpoint);at=end+1;
    }
    entries_=std::move(parsed);error.clear();return true;
}
bool Favorites::Save(std::string& error)const{
    std::string text="TDM-FAVORITES 1\n";for(const auto& endpoint:entries_)text+=Key(endpoint)+"\n";
#ifdef _WIN32
    // written beside and moved over the old one, as on POSIX
    static std::atomic<uint64_t> serial{0};
    const std::string temporary=path_+".tmp."+std::to_string(GetCurrentProcessId())+"."+std::to_string(++serial);
    {
        std::ofstream file(temporary,std::ios::binary|std::ios::trunc);
        if(!file){error="cannot create favorites temporary";return false;}
        file.write(text.data(),std::streamsize(text.size()));file.flush();
        if(!file){file.close();std::error_code ignored;std::filesystem::remove(temporary,ignored);error="cannot commit favorites";return false;}
    }
    std::error_code moved;std::filesystem::rename(temporary,path_,moved);
    if(moved){std::error_code ignored;std::filesystem::remove(temporary,ignored);error="cannot commit favorites";return false;}
    error.clear();return true;
#else
    static std::atomic<uint64_t> serial{0};const std::string temporary=path_+".tmp."+std::to_string(getpid())+"."+std::to_string(++serial);
    const int fd=open(temporary.c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);if(fd<0){error="cannot create favorites temporary";return false;}
    size_t done=0;bool okay=true;
    while(done<text.size()){const auto written=write(fd,text.data()+done,text.size()-done);if(written<0&&errno==EINTR)continue;if(written<=0){okay=false;break;}done+=size_t(written);}
    if(okay&&fsync(fd)<0)okay=false;if(close(fd)<0)okay=false;
    if(!okay||rename(temporary.c_str(),path_.c_str())<0){unlink(temporary.c_str());error="cannot commit favorites";return false;}
    error.clear();return true;
#endif
}
}
