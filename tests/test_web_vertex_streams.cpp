// Shared SDK raw/converted equivalence for indexed ranges, strips and sparse input.
// Uses the actual guest allocator and assembler; this is not a GPU pixel test.
#include "gpu/vertex.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "address_space.h"
#include <cassert>
#include <cstring>
#include <cmath>
struct Vertex {float x,y,z;uint32_t bgra;float u,v;};
int main(){
 assert(mem::Init());web::MapMemory(0x10000,4096);
 constexpr uint32_t data=0x80100000;
 kernel::W32(0x10004,mem::PhysicalFromVirtual(data));
 auto* vertices=reinterpret_cast<Vertex*>(kernel::GuestPointer(data,10001*sizeof(Vertex)));
 for(unsigned i=0;i<10001;++i)vertices[i]={float(i),2,3,0xff204080,0.25f,0.75f};
 gpu::State s{};s.vs_handle=0x142;s.streams[0]={0x10000,sizeof(Vertex)};s.base_vertex=2;
 const uint16_t indices[]={2,3,4};gpu::Assembled raw,converted;
 assert(gpu::Assemble(s,5,0,3,reinterpret_cast<const uint8_t*>(indices),raw));
 assert(raw.vertices.empty()&&raw.buffer_count==1&&raw.buffers[0].bytes==3*sizeof(Vertex));
 assert(raw.index16&&raw.index_count==3&&raw.base_vertex==-2);
 assert(reinterpret_cast<const Vertex*>(raw.buffers[0].src)->x==4);
 assert(raw.elements[3].format==0x57&&raw.elements[3].offset==12);
 assert(gpu::AssembleConverted(s,5,0,3,reinterpret_cast<const uint8_t*>(indices),converted));
 assert(converted.vertices[0]==4&&converted.vertices[3]==1);
 assert(std::abs(converted.vertices[4]-32.f/255)<1e-6f&&std::abs(converted.vertices[5]-64.f/255)<1e-6f&&std::abs(converted.vertices[6]-128.f/255)<1e-6f);
 assert((converted.indices==std::vector<uint32_t>{0,1,2}));
 s.base_vertex=0;
 assert(gpu::Assemble(s,6,1,4,nullptr,raw));assert(raw.strip&&raw.draw_count==4&&!raw.index_count);
 assert(reinterpret_cast<const Vertex*>(raw.buffers[0].src)->x==1);
 assert(gpu::AssembleConverted(s,6,1,4,nullptr,converted));
 assert((converted.indices==std::vector<uint32_t>{0,1,2,2,1,3}));
 const uint16_t sparse[]={0,10000,2};
 assert(gpu::Assemble(s,5,0,3,reinterpret_cast<const uint8_t*>(sparse),raw));
 assert(raw.draw_count==3&&!raw.index_count&&raw.gathered[0].size()==3*sizeof(Vertex));
 const auto* gathered=reinterpret_cast<const Vertex*>(raw.buffers[0].src);
 assert(gathered[0].x==0&&gathered[1].x==10000&&gathered[2].x==2);
 assert(gpu::AssembleConverted(s,5,0,3,reinterpret_cast<const uint8_t*>(sparse),converted));
 assert(converted.vertices[0]==0&&converted.vertices[12]==10000&&converted.vertices[24]==2);
}
