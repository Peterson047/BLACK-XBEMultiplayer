#include "net/network.h"
#include <emscripten.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <stdexcept>
namespace {
std::atomic<uint32_t> generation{0};
std::atomic<size_t> outgoing{0};
void Owner(std::function<void()> fn){
 if(emscripten_is_main_runtime_thread()){fn();return;}
 static auto* queue=em_proxying_queue_create();
 auto* task=new std::function<void()>(std::move(fn));
 if(!emscripten_proxy_async(queue,emscripten_main_runtime_thread_id(),[](void* p){
  std::unique_ptr<std::function<void()>> task(static_cast<std::function<void()>*>(p));(*task)();
 },task)){delete task;throw std::runtime_error("Network owner queue unavailable");}
}
class BrowserPackets final:public net::ClientTransport {
 std::mutex mutex;std::deque<std::vector<uint8_t>> incoming;size_t bytes=0;
public:
 bool Open(const std::string& address,uint16_t)override{
  if(!emscripten_is_main_runtime_thread())return false;
  {std::lock_guard lock(mutex);incoming.clear();bytes=0;}
  ++generation;
  return EM_ASM_INT({try {if(Module.blackOpenTransport)return Module.blackOpenTransport(UTF8ToString($0))?1:0;return Module.blackPacketTransport?.open()?1:0;}catch(error){self.postMessage({type:"network-error",message:error.message});return 0;}},address.c_str())!=0;
 }
 void Close()override{
  const auto token=++generation;
  {std::lock_guard lock(mutex);incoming.clear();bytes=0;}
  Owner([token]{if(token==generation.load())EM_ASM({Module.blackPacketTransport?.close();});});
 }
 bool Send(const void* data,size_t size)override{
  if(!size||size>2048)return false;
  if(outgoing.fetch_add(size)+size>65536){outgoing.fetch_sub(size);return false;}
  auto packet=std::make_shared<std::vector<uint8_t>>(static_cast<const uint8_t*>(data),static_cast<const uint8_t*>(data)+size);
  const auto token=generation.load();
  try{Owner([packet,token]{
   outgoing.fetch_sub(packet->size());
   if(token!=generation.load())return;
   EM_ASM({Module.blackPacketTransport?.send(HEAPU8.slice(Number($0),Number($0)+Number($1)));},packet->data(),uint32_t(packet->size()));
  });}catch(...){outgoing.fetch_sub(size);return false;}
  return true;
 }
 bool Receive(std::vector<uint8_t>& out)override{
  std::lock_guard lock(mutex);if(incoming.empty())return false;
  out=std::move(incoming.front());bytes-=out.size();incoming.pop_front();return true;
 }
 void Push(const uint8_t* data,size_t size){
  if(size<sizeof(net::PacketHeader)||size>2048)return;
  std::lock_guard lock(mutex);if(incoming.size()>=512||bytes+size>1048576)return;
  incoming.emplace_back(data,data+size);bytes+=size;
 }
};
std::shared_ptr<BrowserPackets> packets;
}
extern "C" EMSCRIPTEN_KEEPALIVE int black_web_network_configure(){
 if(!packets)packets=std::make_shared<BrowserPackets>();
 return net::NetworkManager::Get().SetClientTransport(packets);
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_net_receive(const uint8_t* data,uint32_t size){if(packets)packets->Push(data,size);}
