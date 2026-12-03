#include "shader_cache.h"
#include <cassert>
#include <cstring>
#include <cstdio>
using namespace gpu;
struct MutableHooks: ShaderHooks {
    bool changed=false;
    std::string Output() const override { return changed ? "outc.rgb = 0.5;\n" : ShaderHooks::Output(); }
};
int main() {
    webshader::Cache cache;
    State s{}; Assembled a{}; a.regs=0x209;
    auto v=cache.Vertex(s,a); assert(*v==FixedVertexHlsl(a.regs,a.pretransformed,a.decode,MakeFixedKey(s)));
    assert(v==cache.Vertex(s,a) && v->id && v->id==cache.Vertex(s,a)->id);
    a.pretransformed=true; auto pre=cache.Vertex(s,a); assert(pre!=v && pre->id>v->id);
    assert(*pre==FixedVertexHlsl(a.regs,true,a.decode,MakeFixedKey(s)));
    a.regs|=4; assert(cache.Vertex(s,a)!=pre);
    a.decode=uint64_t(kDecodeInt)<<8; auto dec=cache.Vertex(s,a);
    assert(*dec==FixedVertexHlsl(a.regs,true,a.decode,MakeFixedKey(s)));
    s.vs_handle=1; s.vs=std::make_shared<VertexShader>();
    s.vs->program={0,(1u<<21),0,(15u<<12)|(1u<<11)|1};
    auto program=cache.Vertex(s,a); assert(*program==draw::VertexProgram(*s.vs,a.regs,a.decode));
    assert(program->find("p.w = p.w == 0 ? 1 : magclamp(p.w);")!=std::string::npos);
    s.vs->program[1]=(2u<<21); auto changed=cache.Vertex(s,a); assert(changed!=program && changed->id>program->id);
    assert(*changed==draw::VertexProgram(*s.vs,a.regs,a.decode));
    // Borrowed two-span keys must distinguish a program from its longer prefix
    // extension, then recover both entries after the guest storage reallocates.
    const auto shortProgram = s.vs->program;
    s.vs->program.insert(s.vs->program.end(), 4, 0);
    auto longer = cache.Vertex(s,a);
    assert(longer != changed && *longer == draw::VertexProgram(*s.vs,a.regs,a.decode));
    s.vs->program = shortProgram;
    assert(cache.Vertex(s,a) == changed);
    s.vs->program.insert(s.vs->program.end(), 4, 0);
    assert(cache.Vertex(s,a) == longer);
    s.vs_handle=0; s.rs[kRsLighting]=1;
    assert(*cache.Vertex(s,a)==FixedVertexHlsl(a.regs,true,a.decode,MakeFixedKey(s)));
    PixelKey p{}; auto pixel=cache.Pixel(p); assert(*pixel==PixelHlsl(p)); assert(pixel==cache.Pixel(p));
    p.flat=1; auto flat=cache.Pixel(p); assert(flat!=pixel && *flat==PixelHlsl(p));
    p.tex[0].kind=kTex2D; p.ff[0][0]=2;p.ff[0][1]=2;p.ff[0][4]=2;p.ff[0][5]=2;
    assert(*cache.Pixel(p)==PixelHlsl(p));
    p.programmable=1;p.count=1;p.tex_modes=1;p.rgb_in[0]=0x08040901;p.rgb_out[0]=0xc00;
    auto combiner=cache.Pixel(p); assert(*combiner==PixelHlsl(p));
    p.rgb_out[0]=0xd00; assert(cache.Pixel(p)!=combiner && *cache.Pixel(p)==PixelHlsl(p));
    // Eviction cannot invalidate an outstanding source used by the RPC caller.
    webshader::Cache tiny(1024*1024,1); p={};auto retained=tiny.Pixel(p); const auto text=*retained;
    p.flat=1;auto intervening=tiny.Pixel(p); p={};auto recreated=tiny.Pixel(p);
    assert(recreated!=retained && *retained==text && *recreated==text);
    assert(intervening->id>retained->id && recreated->id>intervening->id);
    // Independent cache instances must not reuse IDs for the same source.
    assert(retained->id!=pixel->id && recreated->id!=pixel->id);
    webshader::Cache uncached(1,10); auto firstUncached=uncached.Pixel(p), secondUncached=uncached.Pixel(p);
    assert(firstUncached!=secondUncached && firstUncached->id<secondUncached->id);
    MutableHooks hooks;g_shader_hooks=&hooks;auto custom=cache.Pixel(p);hooks.changed=true;
    auto customChanged=cache.Pixel(p);assert(customChanged!=custom && customChanged->id>custom->id && *customChanged==PixelHlsl(p));
    g_shader_hooks=nullptr; assert(cache.Pixel(p)==pixel);
    puts("Shader source cache: original bytes, program content mutation, regs/decode/fixed keys, pixel keys, LRU source lifetime, budget, globally monotonic IDs across hits/eviction/bypass and mutable hook bypass passed.");
}
