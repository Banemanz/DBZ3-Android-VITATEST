#include "vita_recomp/native_replay.hpp"
#include "vita_recomp/d3d_blocker.hpp"
#include <iostream>
#include <fstream>
#include <stdexcept>
using namespace vita_recomp;
using namespace vita_recomp::render;
namespace {
unsigned count=0;
void check(bool b,const char* why){++count;if(!b)throw std::runtime_error(why);}
void blocker(){
    constexpr uint32_t dev=0x20000000, a=dev+0x4000, pcr=dev+0x5000, thread=dev+0x6000, completion=dev+0x7000;
    GuestMemory m(65536);check(m.commit(dev,0x8000),"memory");
    auto put=[&](uint32_t addr,uint32_t val){m.store<uint32_t>(addr,val);};
    put(a,dev);put(dev+11024,completion);put(pcr+256,thread);
    put(completion,11);put(thread+88,100);put(thread+332,9);put(dev+11016,8);
    check(fast_d3d_blocker(m,a,pcr,50)==1,"new tag");
    check(m.load<uint32_t>(a+8)==11&&m.load<uint32_t>(a+12)==100,"new tag resets time");
    put(thread+88,149);check(fast_d3d_blocker(m,a,pcr,50)==1,"pending");
    check(m.load<uint32_t>(a+12)==100,"stationary clock");
    put(thread+88,150);check(!fast_d3d_blocker(m,a,pcr,50),"timeout falls back");
    check(m.load<uint32_t>(a+12)==100,"fallback unmodified");
    put(dev+11016,9);put(dev+11148,1);
    check(fast_d3d_blocker(m,a,pcr,50)==1&&m.load<uint32_t>(a+12)==150,"owner refresh");
    put(dev+11148,0);put(a+12,0xfffffff0);put(thread+88,0x10);
    check(fast_d3d_blocker(m,a,pcr,33)==1&&!fast_d3d_blocker(m,a,pcr,32),"unsigned wrap");
    auto s=read_d3d_blocker(m,a);
    put(completion+4,7);check(!(s==read_d3d_blocker(m,a)),"segment event");
    s=read_d3d_blocker(m,a);put(completion+60,12);check(!(s==read_d3d_blocker(m,a)),"ring event");
    s=read_d3d_blocker(m,a);put(a+20,10);check(!(s==read_d3d_blocker(m,a)),"started event");
    m.store<uint8_t>(dev+11069,2);check(fast_d3d_blocker(m,a,0,50)==0,"disabled needs no thread");
    m.store<uint8_t>(dev+11069,0);
    bool fault=false;try{fast_d3d_blocker(m,a,0xffffff00,50);}catch(const Fault&){fault=true;}
    check(fault,"wrapped PCR rejected");
}
void replay(const char* path){
    auto t=std::make_shared<const Texture>(2,2,RenderPixels{0xff2040b0,0xff10b060,0xffc0b040,0xffd04080});
    NativeGraphPacket p;p.width=128;p.height=128;p.vs={1,2};p.ps={3,4};p.constants={0.f,1.f};
    p.reads.push_back({t,Filter::linear,Address::clamp,Address::clamp});
    auto key=graph_replay_key(p);
    check(key==graph_replay_key(p),"same graph");
    auto changed=[&](auto modify){auto q=p;modify(q);check(!(key==graph_replay_key(q)),"graph mutation");};
    changed([](auto& q){q.ps[0]++;});changed([](auto& q){q.constants[0]=-0.f;});
    changed([](auto& q){q.vertices[0].uv[0]=1;});changed([](auto& q){q.viewport.xo=1;});
    changed([](auto& q){q.reads[0].filter=Filter::point;});changed([](auto& q){q.reads[0].v=Address::repeat;});
    changed([](auto& q){q.reads[0].texture=std::make_shared<const Texture>(*q.reads[0].texture);});
    changed([](auto& q){q.width++;});changed([](auto& q){q.perspective=true;});
    auto f=texture_frame(t);f.draws[0].depth_write=false;f.draws[0].depth=Depth::always;
    auto a=fixed_replay_key(f,128,128,{});
    check(bool(a),"opaque full overwrite");
    check(a==fixed_replay_key(f,128,128,{}),"fixed identical");
    auto g=f;g.draws[0].filter=Filter::linear;
    check(a!=fixed_replay_key(g,128,128,{}),"fixed sampler");
    g=f;g.vertices[0].rgba^=0xff;check(a!=fixed_replay_key(g,128,128,{}),"fixed geometry");
    g=f;g.draws[0].scissor=Scissor{0,0,64,128};
    check(!fixed_replay_key(g,128,128,{}),"unknown partial color prohibited");
    auto b=fixed_replay_key(g,128,128,0xff000000);
    check(bool(b)&&b!=fixed_replay_key(g,128,128,0xff101010),"known uniform seed");
    g.draws[0].depth_write=true;check(!fixed_replay_key(g,128,128,0xff000000),"depth write prohibited");
    g=f;g.draws[0].texture_slot=0;check(!fixed_replay_key(g,128,128,{}),"inline texture prohibited");
    // Render independent CPU references for a synthetic same-key replay and changed sampler.
    ReferenceSurface before,after;
    reference_submit(f,before,128,128,false);
    g=f;g.draws[0].filter=Filter::linear;
    reference_submit(g,after,128,128,false);
    check(before.color.rgba!=after.color.rgba,"sampler change changes reference image");
    if(path){
        std::ofstream out(path,std::ios::binary);
        out<<"P6\n384 128\n255\n";
        for(unsigned y=0;y<128;++y)for(unsigned col=0;col<3;++col)for(unsigned x=0;x<128;++x){
            auto c=(col==2?after:before).color.rgba[y*128+x];
            const char rgb[]={char(c),char(c>>8),char(c>>16)};out.write(rgb,3);
        }
    }
    f={};g={};p.reads.clear();t.reset();
    check(!(key==key),"expired graph texture never hits");
    check(!(a==a),"expired fixed texture never hits");
}
}
int main(int argc,char** argv){blocker();replay(argc>1?argv[1]:nullptr);std::cout<<count<<" native replay/blocker checks passed\n";}
