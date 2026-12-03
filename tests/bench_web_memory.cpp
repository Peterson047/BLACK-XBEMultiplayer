// Measures real guest-pointer translation, independently of rendering/FPS.
#include "address_space.h"
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>
int main(int argc,char**argv){
    const unsigned threads=argc>1?std::strtoul(argv[1],nullptr,10):1;
    const unsigned iterations=argc>2?std::strtoul(argv[2],nullptr,10):2000000;
    if(!threads||threads>8||!iterations)return 2;
    web::MapMemory(0x10000,0x4000);
    for(unsigned i=0;i<4;i++)*reinterpret_cast<uint32_t*>(x86_guest_pointer(0x10000+i*4096,4))=i+1;
    std::barrier gate(threads+1);std::vector<uint64_t> sums(threads);std::vector<std::thread> workers;
    for(unsigned t=0;t<threads;t++)workers.emplace_back([&,t]{gate.arrive_and_wait();uint64_t sum=0;for(unsigned i=0;i<iterations;i++)sum+=*reinterpret_cast<uint32_t*>(x86_guest_pointer(0x10000+(i%4)*4096,4));sums[t]=sum;});
    const auto start=std::chrono::steady_clock::now();gate.arrive_and_wait();for(auto&t:workers)t.join();
    const double elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    uint64_t checksum=0;for(auto sum:sums)checksum+=sum;
    const uint64_t expected=(uint64_t(iterations/4)*10+uint64_t(iterations%4)*(iterations%4+1)/2)*threads;
    if(checksum!=expected)return 1;
    std::printf("threads=%u translations=%llu seconds=%.6f Mtranslations/s=%.3f checksum=%llu\n",threads,(unsigned long long)threads*iterations,elapsed,threads*double(iterations)/elapsed/1e6,(unsigned long long)checksum);
    web::ResetMemory();
}
