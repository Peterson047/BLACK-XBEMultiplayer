// Measures real warm shader-cache lookups. No game data or simulated execution.
#include "shader_cache.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
static std::atomic<uint64_t> allocations{0};
void* operator new(std::size_t n){if(auto*p=std::malloc(n?n:1)){allocations.fetch_add(1,std::memory_order_relaxed);return p;}throw std::bad_alloc();}
void operator delete(void*p)noexcept{std::free(p);}
void operator delete(void*p,std::size_t)noexcept{std::free(p);}
int main(){
 gpu::webshader::Cache cache;gpu::State state{};
 std::array<gpu::PixelKey,8> pixel{};std::array<gpu::Assembled,8> vertex{};
 for(unsigned i=0;i<8;++i){pixel[i].flat=i&1;pixel[i].proj=(i>>1)&1;pixel[i].alphakill=(i>>2)&1;vertex[i].regs=(i&1)?0x209:0x20d;vertex[i].pretransformed=(i>>1)&1;vertex[i].decode=(i>>2)&1;cache.Pixel(pixel[i]);cache.Vertex(state,vertex[i]);}
 const auto before=allocations.load();const auto start=std::chrono::steady_clock::now();uint64_t checksum=0;
 for(unsigned i=0;i<100000;++i){checksum+=cache.Pixel(pixel[i&7])->id;checksum+=cache.Vertex(state,vertex[i&7])->id;}
 const auto count=allocations.load()-before;
 const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
 std::printf("lookups=200000 elapsed_ms=%.3f heap_allocations=%llu checksum=%llu\n",ms,(unsigned long long)count,(unsigned long long)checksum);
}
