#pragma once
#include <cstdint>
#include <webgpu/webgpu_cpp.h>
namespace webui {
struct Image {uintptr_t id=0;unsigned width=0,height=0;};
Image FindImage(const char* name);
void Draw(wgpu::Device, wgpu::RenderPassEncoder, unsigned width, unsigned height);
}
