#include "vita_recomp/xenos_program.hpp"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
using namespace vita_recomp::render;
namespace vita_recomp::render {
ShaderResult execute_program_legacy(const ShaderProgram&,const ShaderBindings&,uint32_t,const ShaderVaryings*);
}
int main(){
    std::mt19937 rng(0x4d3337); ShaderUniforms u{}; ShaderVaryings in{};
    for(auto& a:u.values)for(float& f:a)f=float(int(rng()%4097)-2048)/2048;
    for(auto& a:in)for(float& f:a)f=float(int(rng()%4097)-2048)/2048;
    ShaderBindings bind{&u}; unsigned cases=0;
    for(unsigned k=0;k<32768;++k){
        // Independently vary source register kinds/modifiers, swizzles,
        // paired masks, and all vector ALU operations.
        unsigned vop=k%30,sop=(k/30)%51;if(sop==41)continue;
        ShaderProgram p;p.input_read_mask=0xffff;
        p.clauses.push_back({0,2,0,0,true});
        unsigned vm=(rng()%15)+1,sm=rng()%16,temp=rng()%8;
        unsigned a=3|(5<<8)|(vm<<16)|(sm<<20)|(sop<<26)|(rng()&0x03000080);
        unsigned b=rng()&0x07ffffff;
        unsigned c=(vop<<24)|(temp<<29)|(rng()&0x00ffffff);
        p.ops.push_back({a,b,c,false});
        // Read register 3 (vector writes) and 5 (paired scalar writes).
        p.ops.push_back({(50u<<26)|0x8000u|(15u<<16),0,(2u<<24)|(3u<<16)|(5u<<8)|(3u<<30),false});
        auto before=execute_program_legacy(p,bind,0,&in),after=execute_program(p,bind,0,&in);
        bool same=before.color_mask==after.color_mask&&before.discarded==after.discarded;
        for(unsigned j=0;j<4;++j)same&=std::memcmp(&before.color[j],&after.color[j],4)==0||
            (std::isnan(before.color[j])&&std::isnan(after.color[j]));
        if(!same){std::printf("MISMATCH %u vop=%u sop=%u\n",k,vop,sop);return 1;}
        ++cases;
    }
    std::printf("M37 legacy/new ALU differential: %u cases passed\n",cases);
    ShaderProgram p;p.input_read_mask=0xffff;
    for(unsigned i=0;i<32;++i){
        unsigned vm=(i&1)?3:15;
        p.clauses.push_back({uint16_t(i),1,0,0,i==31});
        p.ops.push_back({(50u<<26)|(vm<<16)|(i==31?0x8000u:3u),0,
            (11u<<24)|(i%16u<<16)|(1u<<8)|7u|(1u<<31),false});
    }
    volatile float sink=0;
    auto bench=[&](auto fn){
        auto begin=std::chrono::steady_clock::now();
        for(unsigned k=0;k<100000;++k){in[0][0]=float(k&255)/255;sink=sink+fn(p,bind,k,&in).color[0];}
        return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
    };
    auto old=bench(execute_program_legacy),fast=bench(execute_program);
    std::printf("M37 synthetic 100k x 32 ALU: legacy=%lld us new=%lld us sink=%f\n",(long long)old,(long long)fast,double(sink));
}
