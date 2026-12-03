// Platform/renderer boundary for the existing desktop ImGui UI.
#include "native_ui.h"
#include "imgui.h"
#include "multiplayer.h"
#include "mp_match.h"
#include "app/app.h"
#include "common/menu.h"
#include "common/mouse_keyboard.h"
#include "common/options.h"
#include "common/ui_fonts.h"
#include "input_actions.h"
namespace input { void WebKey(int key,bool down); }
#include <emscripten.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <vector>
#include <map>
#include <string>
namespace {
wgpu::RenderPipeline pipeline;
wgpu::Buffer vertices,indices,projection;
wgpu::Texture font;
wgpu::TextureView fontView;
wgpu::Sampler sampler;
wgpu::BindGroup fontGroup;
size_t vertexCapacity=0,indexCapacity=0;
float pixelRatio=1;
struct UiImage {wgpu::Texture texture;wgpu::TextureView view;unsigned width,height;};
struct PendingImage {std::string name;std::vector<unsigned char> pixels;unsigned width,height;};
std::map<std::string,UiImage> images;
std::vector<PendingImage> pendingImages;
void UploadImages(wgpu::Device device){
 for(const auto& image:pendingImages){
  wgpu::TextureDescriptor desc{};desc.size={image.width,image.height,1};desc.format=wgpu::TextureFormat::RGBA8Unorm;
  desc.usage=wgpu::TextureUsage::TextureBinding|wgpu::TextureUsage::CopyDst;
  auto texture=device.CreateTexture(&desc);auto view=texture.CreateView();
  wgpu::TexelCopyTextureInfo destination{};destination.texture=texture;
  wgpu::TexelCopyBufferLayout layout{};layout.bytesPerRow=image.width*4;layout.rowsPerImage=image.height;
  wgpu::Extent3D extent{image.width,image.height,1};device.GetQueue().WriteTexture(&destination,image.pixels.data(),image.pixels.size(),&layout,&extent);
  images.insert_or_assign(image.name,UiImage{texture,view,image.width,image.height});
 }
 pendingImages.clear();
}
// The clipboard is the page's (a worker has none): a copy goes to the page, which writes the system
// clipboard; the page hands a paste over as typed text (web/multiplayer.mjs), so a read finds nothing.
std::string clipboard;
void Context(){
 if(ImGui::GetCurrentContext())return;
 IMGUI_CHECKVERSION();ImGui::CreateContext();
 auto& io=ImGui::GetIO();io.IniFilename=nullptr;io.LogFilename=nullptr;
 io.BackendPlatformName="black-browser";io.BackendRendererName="black-webgpu";
 io.BackendFlags|=ImGuiBackendFlags_RendererHasVtxOffset;
 io.SetClipboardTextFn=[](void*,const char* text){
  clipboard=text?text:"";
  MAIN_THREAD_EM_ASM({self.postMessage({type:'native-clipboard',text:UTF8ToString($0)});},clipboard.c_str());
 };
 io.GetClipboardTextFn=[](void*)->const char*{return clipboard.c_str();};
 io.ConfigFlags|=ImGuiConfigFlags_NavEnableKeyboard;
 app::fonts::Init(io);
 ImGui::StyleColorsDark();
}
ImGuiKey Key(int key){
 if(key>=65&&key<=90)return ImGuiKey(ImGuiKey_A+key-65);
 if(key>=48&&key<=57)return ImGuiKey(ImGuiKey_0+key-48);
 if(key>=112&&key<=123)return ImGuiKey(ImGuiKey_F1+key-112);
 switch(key){case 9:return ImGuiKey_Tab;case 13:return ImGuiKey_Enter;case 27:return ImGuiKey_Escape;
 case 8:return ImGuiKey_Backspace;case 32:return ImGuiKey_Space;case 37:return ImGuiKey_LeftArrow;
 case 38:return ImGuiKey_UpArrow;case 39:return ImGuiKey_RightArrow;case 40:return ImGuiKey_DownArrow;
 case 36:return ImGuiKey_Home;case 35:return ImGuiKey_End;case 33:return ImGuiKey_PageUp;case 34:return ImGuiKey_PageDown;
 case 45:return ImGuiKey_Insert;case 46:return ImGuiKey_Delete;
 case 16:return ImGuiMod_Shift;case 17:return ImGuiMod_Ctrl;case 18:return ImGuiMod_Alt;case 91:return ImGuiMod_Super;
 default:return ImGuiKey_None;}
}
void Init(wgpu::Device device){
 using namespace wgpu;
 const char* code=R"(
struct Projection { scale:vec2f, translate:vec2f };
@group(0) @binding(0) var<uniform> projection:Projection;
@group(0) @binding(1) var image:texture_2d<f32>;
@group(0) @binding(2) var smp:sampler;
struct V { @builtin(position) pos:vec4f, @location(0) uv:vec2f, @location(1) col:vec4f };
@vertex fn vs(@location(0) pos:vec2f,@location(1) uv:vec2f,@location(2) col:vec4f)->V {
 var o:V;o.pos=vec4f(pos*projection.scale+projection.translate,0,1);o.uv=uv;o.col=col;return o;
}
@fragment fn fs(i:V)->@location(0) vec4f { return i.col*textureSample(image,smp,i.uv); }
)";
 ShaderSourceWGSL source{};source.code=code;ShaderModuleDescriptor shaderDesc{};shaderDesc.nextInChain=&source;
 auto shader=device.CreateShaderModule(&shaderDesc);
 VertexAttribute attributes[3]{};
 attributes[0].format=VertexFormat::Float32x2;attributes[0].offset=offsetof(ImDrawVert,pos);attributes[0].shaderLocation=0;
 attributes[1].format=VertexFormat::Float32x2;attributes[1].offset=offsetof(ImDrawVert,uv);attributes[1].shaderLocation=1;
 attributes[2].format=VertexFormat::Unorm8x4;attributes[2].offset=offsetof(ImDrawVert,col);attributes[2].shaderLocation=2;
 VertexBufferLayout layout{};layout.arrayStride=sizeof(ImDrawVert);layout.attributeCount=3;layout.attributes=attributes;
 BlendState blend{};blend.color.srcFactor=BlendFactor::SrcAlpha;blend.color.dstFactor=BlendFactor::OneMinusSrcAlpha;
 blend.alpha.srcFactor=BlendFactor::One;blend.alpha.dstFactor=BlendFactor::OneMinusSrcAlpha;
 ColorTargetState target{};target.format=TextureFormat::BGRA8Unorm;target.blend=&blend;
 FragmentState fragment{};fragment.module=shader;fragment.entryPoint="fs";fragment.targetCount=1;fragment.targets=&target;
 RenderPipelineDescriptor desc{};desc.vertex.module=shader;desc.vertex.entryPoint="vs";desc.vertex.bufferCount=1;desc.vertex.buffers=&layout;
 desc.fragment=&fragment;desc.primitive.topology=PrimitiveTopology::TriangleList;pipeline=device.CreateRenderPipeline(&desc);
 BufferDescriptor uniform{};uniform.size=16;uniform.usage=BufferUsage::Uniform|BufferUsage::CopyDst;projection=device.CreateBuffer(&uniform);
 SamplerDescriptor sd{};sd.minFilter=FilterMode::Linear;sd.magFilter=FilterMode::Linear;sampler=device.CreateSampler(&sd);
 unsigned char* pixels;int width,height;ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels,&width,&height);
 TextureDescriptor td{};td.size={unsigned(width),unsigned(height),1};td.format=TextureFormat::RGBA8Unorm;td.usage=TextureUsage::TextureBinding|TextureUsage::CopyDst;
 font=device.CreateTexture(&td);fontView=font.CreateView();
 TexelCopyTextureInfo destination{};destination.texture=font;
 TexelCopyBufferLayout upload{};upload.bytesPerRow=width*4;upload.rowsPerImage=height;
 Extent3D extent{unsigned(width),unsigned(height),1};device.GetQueue().WriteTexture(&destination,pixels,size_t(width)*height*4,&upload,&extent);
 ImGui::GetIO().Fonts->SetTexID(reinterpret_cast<ImTextureID>(fontView.Get()));
}
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_ui_event(int kind,int key,double x,double y){
 Context();auto& io=ImGui::GetIO();
 switch(kind){
 case 0:io.AddMousePosEvent(float(x),float(y));break;
 case 1:if(key>=0&&key<5){const int vk[]={1,2,4,5,6};input::WebKey(vk[key],x!=0);io.AddMouseButtonEvent(key,x!=0);}break;
 case 2:io.AddMouseWheelEvent(float(x),float(y));break;
 case 3:input::WebKey(key,x!=0);if(const auto mapped=Key(key);mapped!=ImGuiKey_None)io.AddKeyEvent(mapped,x!=0);break;
 case 4:io.AddFocusEvent(x!=0);if(!x){io.ClearInputKeys();input::WebKey(-1,false);}break;
 case 5:pixelRatio=std::max(0.25f,float(x));break;
 }
}
extern "C" EMSCRIPTEN_KEEPALIVE void black_web_ui_text(const char* text){Context();if(text)ImGui::GetIO().AddInputCharactersUTF8(text);}
extern "C" EMSCRIPTEN_KEEPALIVE int black_web_ui_image(const char* name,const unsigned char* pixels,unsigned width,unsigned height){
 if(!name||!pixels||!width||!height||width>4096||height>4096||pendingImages.size()>=64)return 0;
 pendingImages.push_back({name,std::vector<unsigned char>(pixels,pixels+size_t(width)*height*4),width,height});return 1;
}
namespace webui {
Image FindImage(const char* name){const auto it=images.find(name);if(it==images.end())return {};return {reinterpret_cast<uintptr_t>(it->second.view.Get()),it->second.width,it->second.height};}
void Draw(wgpu::Device device,wgpu::RenderPassEncoder pass,unsigned width,unsigned height){
 Context();if(!pipeline)Init(device);UploadImages(device);
 auto& io=ImGui::GetIO();io.DisplaySize={width/pixelRatio,height/pixelRatio};io.DisplayFramebufferScale={pixelRatio,pixelRatio};
 static auto last=std::chrono::steady_clock::now();const auto now=std::chrono::steady_clock::now();
 io.DeltaTime=std::clamp(std::chrono::duration<float>(now-last).count(),.001f,.25f);last=now;
 ImGui::NewFrame();
 if(input::ActionPressed("settings_panel"))app::ToggleMenu();
 if(app::MenuOpen()&&ImGui::IsKeyPressed(ImGuiKey_Escape))app::ToggleMenu();
 app::DrawUi(1.0/io.DeltaTime);
 ImGui::Render();
 const bool blocked=app::MenuOpen()||game::MultiplayerManager::Get().IsChatOpen()||game::mp::match::ChoosingLoadout();
 static int previous=-1;const int state=(blocked?1:0)|(io.WantTextInput?2:0)|(app::Capturing()?4:0);
 if(state!=previous){previous=state;EM_ASM({self.postMessage({type:'native-ui-state',blocked:!!($0&1),text:!!($0&2),capturing:!!($0&4)});},state);}
 ImDrawData* data=ImGui::GetDrawData();if(!data||!data->TotalVtxCount)return;
 const size_t vb=data->TotalVtxCount*sizeof(ImDrawVert),ib=data->TotalIdxCount*sizeof(ImDrawIdx);
 auto allocate=[&](wgpu::Buffer& buffer,size_t& capacity,size_t size,wgpu::BufferUsage usage){
  if(capacity>=size)return;capacity=(size+65535)&~size_t(65535);wgpu::BufferDescriptor desc{};desc.size=capacity;desc.usage=usage|wgpu::BufferUsage::CopyDst;buffer=device.CreateBuffer(&desc);
 };
 allocate(vertices,vertexCapacity,vb,wgpu::BufferUsage::Vertex);allocate(indices,indexCapacity,ib,wgpu::BufferUsage::Index);
 static std::vector<ImDrawVert> vertexData;vertexData.clear();vertexData.reserve(data->TotalVtxCount);
 static std::vector<ImDrawIdx> indexData;indexData.clear();indexData.reserve(data->TotalIdxCount);
 for(const auto* list:data->CmdLists){vertexData.insert(vertexData.end(),list->VtxBuffer.begin(),list->VtxBuffer.end());indexData.insert(indexData.end(),list->IdxBuffer.begin(),list->IdxBuffer.end());}
 const float transform[]={2/data->DisplaySize.x,-2/data->DisplaySize.y,-1-data->DisplayPos.x*2/data->DisplaySize.x,1+data->DisplayPos.y*2/data->DisplaySize.y};
 auto queue=device.GetQueue();queue.WriteBuffer(projection,0,transform,sizeof(transform));queue.WriteBuffer(vertices,0,vertexData.data(),vb);
 // WriteBuffer requires four-byte alignment; ImDrawIdx can be sixteen-bit.
 static std::vector<unsigned char> aligned;aligned.resize((ib+3)&~size_t(3));std::memcpy(aligned.data(),indexData.data(),ib);queue.WriteBuffer(indices,0,aligned.data(),aligned.size());
 auto setup=[&]{pass.SetPipeline(pipeline);pass.SetViewport(0,0,width,height,0,1);pass.SetVertexBuffer(0,vertices,0,vb);pass.SetIndexBuffer(indices,sizeof(ImDrawIdx)==2?wgpu::IndexFormat::Uint16:wgpu::IndexFormat::Uint32,0,ib);};
 setup();unsigned baseIndex=0;int baseVertex=0;
 for(const auto* list:data->CmdLists){
  for(const auto& command:list->CmdBuffer){
   if(command.UserCallback){if(command.UserCallback==ImDrawCallback_ResetRenderState)setup();else command.UserCallback(list,&command);continue;}
   const float x=std::clamp((command.ClipRect.x-data->DisplayPos.x)*pixelRatio,0.f,float(width));
   const float y=std::clamp((command.ClipRect.y-data->DisplayPos.y)*pixelRatio,0.f,float(height));
   const float right=std::clamp((command.ClipRect.z-data->DisplayPos.x)*pixelRatio,0.f,float(width));
   const float bottom=std::clamp((command.ClipRect.w-data->DisplayPos.y)*pixelRatio,0.f,float(height));
   if(right<=x||bottom<=y)continue;
   pass.SetScissorRect(unsigned(x),unsigned(y),unsigned(right)-unsigned(x),unsigned(bottom)-unsigned(y));
   wgpu::BindGroup group=command.GetTexID()==reinterpret_cast<ImTextureID>(fontView.Get())?fontGroup:nullptr;
   if(!group){
   wgpu::BindGroupEntry entries[3]{};entries[0].binding=0;entries[0].buffer=projection;entries[0].size=16;
   entries[1].binding=1;entries[1].textureView=wgpu::TextureView(reinterpret_cast<WGPUTextureView>(command.GetTexID()));
   entries[2].binding=2;entries[2].sampler=sampler;
   wgpu::BindGroupDescriptor desc{};desc.layout=pipeline.GetBindGroupLayout(0);desc.entryCount=3;desc.entries=entries;
   group=device.CreateBindGroup(&desc);
   if(command.GetTexID()==reinterpret_cast<ImTextureID>(fontView.Get()))fontGroup=group;
   }
   pass.SetBindGroup(0,group);pass.DrawIndexed(command.ElemCount,1,baseIndex+command.IdxOffset,baseVertex+command.VtxOffset,0);
  }
  baseIndex+=list->IdxBuffer.Size;baseVertex+=list->VtxBuffer.Size;
 }
}
}
