#pragma once
#include "gpu/vertex.h"
#include <webgpu/webgpu_cpp.h>
#include <algorithm>
#include <bit>
namespace gpu::native::vertex {
using wgpu::VertexFormat;
// DXGI input formats emitted by the shared SDK, mapped to core WebGPU formats.
struct VertexType {VertexFormat format;uint32_t bytes;};
inline VertexType InputFormat(uint8_t dxgi){
 switch(dxgi){
 case 0x02:return {VertexFormat::Float32x4,16};case 0x06:return {VertexFormat::Float32x3,12};
 case 0x0d:return {VertexFormat::Snorm16x4,8};case 0x0e:return {VertexFormat::Sint16x4,8};
 case 0x10:return {VertexFormat::Float32x2,8};case 0x1c:return {VertexFormat::Unorm8x4,4};
 case 0x25:return {VertexFormat::Snorm16x2,4};case 0x26:return {VertexFormat::Sint16x2,4};
 case 0x29:return {VertexFormat::Float32,4};case 0x2a:return {VertexFormat::Uint32,4};
 case 0x31:return {VertexFormat::Unorm8x2,2};case 0x3a:return {VertexFormat::Snorm16,2};
 case 0x3b:return {VertexFormat::Sint16,2};case 0x3d:return {VertexFormat::Unorm8,1};
 case 0x57:return {VertexFormat::Unorm8x4BGRA,4};
 default:return {VertexFormat{},0};
 }
}
inline bool Fits(const Assembled&a,const wgpu::Limits& limits){
 if(!a.buffer_count||a.buffer_count>limits.maxVertexBuffers||std::popcount(a.regs)>limits.maxVertexAttributes)return false;
 for(unsigned i=0;i<a.buffer_count;++i)if(!a.buffers[i].stride||a.buffers[i].stride%4||a.buffers[i].stride>limits.maxVertexBufferArrayStride)return false;
 for(unsigned r=0;r<16;++r)if(a.regs&(1u<<r)){const auto&e=a.elements[r];const auto f=InputFormat(e.format);
  if(r>=limits.maxVertexAttributes||e.buffer>=a.buffer_count||!f.bytes||e.offset%std::min(f.bytes,4u)||uint32_t(e.offset)+f.bytes>a.buffers[e.buffer].stride)return false;}
 return true;
}
}
