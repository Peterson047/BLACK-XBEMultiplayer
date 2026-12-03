// Exercise the actual native upload ring and WebGPU copies. No game data needed.
#include "../src/web/native_gpu.cpp"
#include <cassert>
static std::atomic<int> status{0};
extern "C" EMSCRIPTEN_KEEPALIVE int black_test_ring_status(){return status.load();}
extern "C" EMSCRIPTEN_KEEPALIVE void black_test_ring(){
 using namespace wgpu;
 auto device=Device::Acquire(emscripten_webgpu_get_device());auto queue=device.GetQueue();
 auto ring=std::make_shared<gpu::native::Ring>(device,BufferUsage::CopySrc,64);
 const std::array<uint32_t,4> a={1,2,3,4},b={11,12,13,14};
 auto first=ring->PutCached(a.data(),16,4,0),same=ring->PutCached(a.data(),16,4,0);
 assert(first.buffer.Get()==same.buffer.Get()&&first.offset==same.offset);
 auto changed=ring->PutCached(b.data(),16,4,0);
 assert(first.offset!=changed.offset);
 auto separate=ring->PutCached(a.data(),16,4,1);assert(separate.offset!=first.offset);
 // Expanding the chunk list must not invalidate a cached span in an older chunk.
 std::array<uint32_t,64> large{};ring->PutCached(large.data(),sizeof(large),4,2);
 auto older=ring->PutCached(a.data(),16,4,1);
 assert(older.buffer.Get()==separate.buffer.Get()&&older.offset==separate.offset);
 BufferDescriptor d{};d.size=48;d.usage=BufferUsage::MapRead|BufferUsage::CopyDst;
 auto read=device.CreateBuffer(&d);ring->Upload(queue);auto encoder=device.CreateCommandEncoder();
 encoder.CopyBufferToBuffer(first.buffer,first.offset,read,0,16);
 encoder.CopyBufferToBuffer(changed.buffer,changed.offset,read,16,16);
 encoder.CopyBufferToBuffer(separate.buffer,separate.offset,read,32,16);
 auto commands=encoder.Finish();queue.Submit(1,&commands);
 ring->Next();auto next=ring->PutCached(a.data(),16,4,0);
 assert(next.buffer.Get()!=first.buffer.Get()); // Cache cannot cross a ring slot.
 read.MapAsync(MapMode::Read,0,48,CallbackMode::AllowSpontaneous,[read,ring,a,b](MapAsyncStatus result,StringView){
  if(result!=MapAsyncStatus::Success){status.store(-1);return;}
  const auto* bytes=static_cast<const uint8_t*>(read.GetConstMappedRange());
  const bool correct=std::memcmp(bytes,a.data(),16)==0&&std::memcmp(bytes+16,b.data(),16)==0&&std::memcmp(bytes+32,a.data(),16)==0;
  read.Unmap();read.Destroy();status.store(correct?1:-2);
 });
}
