#include "vita_recomp/render_core.hpp"
#include "vita_recomp/edram.hpp"
#include <array>
#include <cassert>
#include <cstdio>
using namespace vita_recomp::render;
int main(){
    constexpr unsigned w=65,h=49;
    TargetSpec a{0,0,w,w,h,0};const auto n=target_tiles(a);
    std::array<TargetSpec,3> specs{};
    ReferenceTargetRenderer ref;
    std::array<Texture,3> out;
    for(unsigned i=0;i<3;++i){
        specs[i]={2*i*n,(2*i+1)*n,w,w,h,0};
        auto base=clear_frame(0x60503010u+i*0x00102b31u);
        for(auto& v:base.vertices)v.z=.25f+.2f*i;
        base.draws.front().depth_write=true;
        auto overlay=clear_frame(0x80d0a030u-i*0x000d1907u);
        for(auto& v:overlay.vertices)v.z=.35f;
        auto& d=overlay.draws.front();d.depth=Depth::less;d.depth_write=true;
        d.scissor=Scissor{7+i,5,w-9,h-11-i};d.blend=Blend::alpha;d.color_mask=uint8_t(i?7:15);
        ref.submit(specs[i],base,false);ref.submit(specs[i],overlay,true);out[i]=ref.snapshot(specs[i]);
        std::printf("target %u center %08x background %08x\n",i,out[i].rgba[size_t(h/2)*w+w/2],0x60503010u+i*0x00102b31u);
    }
    assert(out[0].rgba!=out[1].rgba&&out[1].rgba!=out[2].rgba);
    assert(out[0].rgba[size_t(h/2)*w+w/2]==0x60503010u);
    assert(out[2].rgba[size_t(h/2)*w+w/2]!=0x60503010u+2*0x00102b31u);
    std::puts("Fixed-preserve gate reference semantics PASS");
}
