#include "vertex_input.h"
#include <cassert>
int main(){
 wgpu::Limits limits{};limits.maxVertexBuffers=2;limits.maxVertexAttributes=2;limits.maxVertexBufferArrayStride=64;
 gpu::Assembled a{};a.buffer_count=2;a.regs=3;
 a.buffers[0].stride=16;a.buffers[1].stride=4;
 a.elements[0]={0x6,0,0};a.elements[1]={0x57,1,0};
 auto fits=[&]{return gpu::native::vertex::Fits(a,limits);};assert(fits());
 limits.maxVertexBuffers=1;assert(!fits());limits.maxVertexBuffers=2;
 limits.maxVertexAttributes=1;assert(!fits());limits.maxVertexAttributes=2;
 limits.maxVertexBufferArrayStride=8;assert(!fits());limits.maxVertexBufferArrayStride=64;
 a.elements[0].offset=2;assert(!fits());a.elements[0].offset=8;assert(!fits());a.elements[0].offset=0;
 a.elements[1].format=0xff;assert(!fits());a.elements[1].format=0x57;
 a.elements[1].buffer=2;assert(!fits());a.elements[1].buffer=1;assert(fits());
}
