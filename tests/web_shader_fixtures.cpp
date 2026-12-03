// Generate shader coverage from the real shared runtime generator. No game data.
#include "gpu/shaders.h"
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <cstddef>
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::filesystem::path dir(argv[1]); std::filesystem::create_directories(dir);
    auto save = [&](const std::string& name, const std::string& text) { std::ofstream(dir / name) << text; };
    std::ofstream layout(dir / "draw-constants-layout.json");
    layout << "{\"size\":" << sizeof(gpu::DrawConstants) << ",\"offsets\":{";
    bool first = true;
#define FIELD(hlsl, cpp) if (!first) layout << ','; first = false; layout << "\"" hlsl "\":" << offsetof(gpu::DrawConstants, cpp)
    FIELD("surf",surf); FIELD("fogp",fog); FIELD("fogcolor",fog_color); FIELD("misc",misc);
    FIELD("pc",pc); FIELD("tfactor",tfactor); FIELD("texsize",texsize); FIELD("bumpmat",bump);
    FIELD("bumplum",bumpl); FIELD("wvp",wvp); FIELD("ext",ext); FIELD("spread",spread);
    FIELD("wv",wv); FIELD("wvn",wvn); FIELD("tm",tm); FIELD("mat",mat); FIELD("amb",amb); FIELD("lt",lt);
#undef FIELD
    layout << "}}";
    save("fixed.vert.hlsl", gpu::FixedVertexHlsl(0xffff, false));
    save("pretransformed.vert.hlsl", gpu::FixedVertexHlsl(0x1ff, true));
    save("sparse.vert.hlsl", gpu::FixedVertexHlsl((1u<<0)|(1u<<3)|(1u<<9), true));
    gpu::FixedKey fixed{}; fixed.light=15; fixed.types=0xffff;
    for (auto& t:fixed.tex) t=0x1320;
    save("lit.vert.hlsl", gpu::FixedVertexHlsl(0xffff,false,0,fixed));
    for(unsigned op=1;op<=13;op++) {
        std::vector<uint32_t> words{0,(op<<21),0,(15u<<12)|(1u<<11)|1};
        save("mac"+std::to_string(op)+".vert.hlsl",gpu::VertexProgramHlsl(words,0xffff));
    }
    for(unsigned op=1;op<=7;op++) {
        std::vector<uint32_t> words{0,(op<<25),0,(15u<<12)|(1u<<11)|5};
        save("ilu"+std::to_string(op)+".vert.hlsl",gpu::VertexProgramHlsl(words,0xffff));
    }
    for(unsigned kind=0;kind<=3;kind++) {
        gpu::PixelKey k{};
        for(auto& t:k.tex) t.kind=uint8_t(kind);
        for(auto& f:k.ff) { f[0]=4;f[1]=2;f[2]=1;f[4]=4;f[5]=2;f[6]=1; }
        save("texture"+std::to_string(kind)+".frag.hlsl",gpu::PixelHlsl(k));
    }
    for(unsigned mode=0;mode<=18;mode++) {
        gpu::PixelKey k{};k.programmable=1;k.count=1;
        // Dependent modes consume t0 and prior dot-product stages. Such modes
        // are invalid in stage 0; build a legal dependency chain instead.
        k.tex_modes=1|(0xAu<<5)|(0xAu<<10)|(mode<<15);
        if(mode==0xB) k.tex_modes=1|(0xAu<<5)|(mode<<10);
        for(auto& t:k.tex)t.kind=gpu::kTex2D;
        k.rgb_in[0]=0x08040901;k.rgb_out[0]=0x00000c00;
        save("mode"+std::to_string(mode)+".frag.hlsl",gpu::PixelHlsl(k));
    }
    gpu::PixelKey shadow{};
    shadow.tex[0].kind=gpu::kTex2D; shadow.tex[0].shadow=1;
    shadow.ff[0][0]=2;shadow.ff[0][1]=2;shadow.ff[0][4]=2;shadow.ff[0][5]=2;
    save("shadow.frag.hlsl",gpu::PixelHlsl(shadow));
}
