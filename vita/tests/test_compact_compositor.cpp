#include "vita_recomp/compact_color_read.hpp"
#include "vita_recomp/edram.hpp"
#include "vita_recomp/native_lower.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
using namespace vita_recomp;
using namespace vita_recomp::render;
namespace {
unsigned checks=0;
void check(bool b,const char* name){++checks;if(!b)throw std::runtime_error(name);}
std::shared_ptr<const Texture> color(unsigned w,unsigned h,unsigned salt){
    RenderPixels px(size_t(w)*h);for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)
        px[size_t(y)*w+x]=((x*17+y*11+salt)&255)|(((x*7+y*3+salt)&255)<<8)|(((x*13+y*19+salt)&255)<<16)|(((x+y+127)&255)<<24);
    return std::make_shared<const Texture>(w,h,std::move(px));
}
std::shared_ptr<const Texture> plane(unsigned w,unsigned h,bool dual,uint16_t swizzle,unsigned salt){
    auto p=std::make_shared<CompactTexture>();p->format=dual?TextureFormat::rg8:TextureFormat::r8;
    p->profile=dual?CompactProfile::rg00:CompactProfile::r000;
    p->width=w;p->height=h;p->pitch=w*(dual?2:1)+13;p->swizzle=swizzle;p->force_alpha=false;
    p->bytes.resize(size_t(p->pitch)*h);
    for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){auto* q=p->bytes.data()+size_t(y)*p->pitch+x*(dual?2:1);q[0]=uint8_t(x*7+y*3+salt);if(dual)q[1]=uint8_t(x*3+y*19+salt);}
    return make_compact_texture(std::move(p));
}
std::shared_ptr<const Texture> view(unsigned salt){
    return channel_texture_view(point_scaled_texture(color(37,23,salt),148,92),0xa0a);
}
void check_draw(Frame f,unsigned w,unsigned h,std::shared_ptr<const Texture> seed={}){
    auto fast=compact_color_submit(f,w,h,seed?std::optional<uint32_t>{}:std::optional<uint32_t>{0xff321e45},seed);
    check(bool(fast),"CPU compact admission");
    for(auto& tex:f.textures)check(!tex->deferred||!tex->cpu_resident(),"no eager logical or packed decode");
    ReferenceSurface oracle;oracle.color={w,h,RenderPixels(size_t(w)*h,0xff321e45)};oracle.depth.assign(size_t(w)*h,1);oracle.stencil.assign(size_t(w)*h,0);
    if(seed)scanout_point(*seed,oracle.color.rgba.data(),w,h,w);
    reference_submit(f,oracle,w,h,true,false,false,false,true,1);
    check(fast->rgba==oracle.color.rgba,"bitwise eager/lattice compositor parity");
}
Frame triple(unsigned salt){
    auto f=texture_frame(plane(320,240,false,0x000,salt));
    f.textures.push_back(plane(160,120,true,0x208,salt+2));
    f.textures.push_back(plane(160,120,false,0x000,salt+3));
    auto& d=f.draws[0];d.clip_position=true;d.texture_combine=TextureCombine::triple_poly;d.second_texture_slot=2;d.third_texture_slot=3;
    d.filter=d.second_filter=d.third_filter=Filter::linear;
    for(auto& v:f.vertices){v.float_rgba={v.u,v.v,v.u*.7f+.1f,v.v*.7f+.1f};v.aux_uv={v.u,v.v,0,0};}
    d.texture_poly[1]={.8f,.9f,.5f,0.f};d.texture_poly[2]={.35f,.2f,.6f,0.f};d.texture_poly[3]={-.1f,.05f,.25f,0.f};d.texture_poly[0]={.05f,.02f,.09f,1.f};
    return f;
}
}
int main(int argc,char** argv){
    // Logical tap coordinates are exact even under linear filtering and all
    // fixed-function address modes. The test oracle materializes inputs only after fast draw.
    for(unsigned mode=0;mode<4;++mode)for(auto filter:{Filter::point,Filter::linear})for(unsigned salt=0;salt<6;++salt){
        auto f=texture_frame(view(salt));auto& d=f.draws[0];d.filter=filter;d.address_u=Address(mode);d.address_v=Address((mode+1)%4);
        d.blend=Blend::alpha;d.color_mask=uint8_t(1+(salt*3)%15);d.scissor=Scissor{5,3,71,56};
        for(auto& v:f.vertices){v.u=v.u*1.7f-.31f;v.v=v.v*1.3f-.2f;}
        check_draw(std::move(f),80,60,view(salt+12));
    }
    for(unsigned j=0;j<20;++j)check_draw(triple(j),80,60);
    // Physical sample-grid projection, independent eager parity.
    for(unsigned j=0;j<8;++j){
        TargetSpec a{0,1808,640,640,480,0},b{0,1808,320,320,240,2};
        EdramBacking backing;check(backing.publish_color(a,color(640,480,j)),"publish physical source");
        bool all=false;auto projected=backing.prepare_color(b,&all);check(bool(projected),"physical grid view");
        auto f=texture_frame(projected);f.draws[0].filter=Filter::linear;check_draw(std::move(f),80,60);
    }
    // A native/GPU callback must never be invoked by the CPU route.
    unsigned reads=0;auto gpu=std::make_shared<Texture>();gpu->width=80;gpu->height=60;
    gpu->deferred=std::make_shared<DeferredTexturePixels>(4800,[&]{++reads;return RenderPixels(4800,0);});
    auto f=texture_frame(gpu);check(!compact_color_submit(f,80,60,0,{} )&&reads==0,"unknown GPU callback rejected without wait");
    f=texture_frame(color(32,32,0));f.draws[0].depth=Depth::less_equal;check(native_uniform_depth_pass(f,f.draws[0],1.f),"uniform depth strict pass");
    check(!native_uniform_depth_pass(f,f.draws[0],.5f),"equal depth boundary not inferred");
    check(!compact_color_submit(f,80,60,0,{}),"unproven depth rejected");
    f.draws[0].depth=Depth::always;f.draws[0].depth_write=true;check(!compact_color_submit(f,80,60,0,{}),"depth write rejected");
    // Continuous compact producer/resolve/view handoff: no GPU scenes, no
    // expansion. Changing frame generations prevent result-cache replay.
    std::shared_ptr<const Texture> output;uint64_t hash=0;
    auto start=std::chrono::steady_clock::now();
    for(unsigned frame=0;frame<240;++frame){
        auto batch=triple(frame);output=compact_color_submit(batch,80,60,0,{});check(bool(output),"cinematic packed planes");
        auto logical=point_scaled_texture(output,640,480);auto pass=texture_frame(channel_texture_view(logical,0xa88));
        output=compact_color_submit(pass,160,120,0,{});check(bool(output)&&!logical->cpu_resident(),"changing logical color chain");
        hash=hash*16777619u+output->rgba[frame%output->rgba.size()];
    }
    auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
    std::cout<<checks<<" native compact compositor checks passed; 240 changing two-producer frames "<<us<<" us; hash="<<hash<<" (Linux host)\n";
    if(argc>1){std::ofstream ppm(argv[1],std::ios::binary);ppm<<"P6\n"<<output->width<<" "<<output->height<<"\n255\n";for(auto p:output->rgba){char rgb[]={char(p),char(p>>8),char(p>>16)};ppm.write(rgb,3);}}
}
