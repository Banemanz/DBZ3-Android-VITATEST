#include "vita_recomp/xenos_shader.hpp"
#include <stdexcept>
namespace vita_recomp::render {
namespace {
struct Instruction{uint32_t a,b,c;bool fetch;};
bool instructions(const std::vector<uint32_t>& words,std::vector<Instruction>& out){
    if(words.empty()||words.size()%3||words.size()>4096)return false;
    size_t groups=words.size()/3,first=groups;
    for(size_t g=0;g<first;++g){
        uint32_t a=words[3*g],b=words[3*g+1],c=words[3*g+2];
        for(unsigned half=0;half<2;++half){
            uint32_t lo=half?(b>>16)|(c<<16):a,hi=half?c>>16:b&0xffff;
            uint32_t op=hi>>12;
            if(op==0||op==15)continue;
            if(op==12){if(((hi>>9)&3)==3)return false;continue;}
            if(op!=1&&op!=2)return false;
            uint32_t addr=lo&4095,n=(lo>>12)&7,seq=(lo>>16)&4095;
            if(n>6||addr<=g||addr+n>groups||out.size()+n>128)return false;
            first=std::min(first,size_t(addr));
            for(unsigned i=0;i<n;++i){
                size_t j=3*(addr+i);
                out.push_back({words[j],words[j+1],words[j+2],bool(seq&(1u<<(i*2)))});
            }
            if(op==2)return true;
        }
    }
    return false;
}
constexpr uint32_t identity_swizzle=0x688,xyz1=0xa88;
bool decode_fetch(const Instruction& i,FetchOp& f,uint32_t& dst){
    // Full vfetch, integer vertex ID r0.x, no relative/predicated/mini,
    // normalized unsigned byte or native float attributes.
    if(!i.fetch||(i.a&31)||(i.a&0x40000u)||(i.a&0xfffu)||
       !(i.a&(1u<<19))||(i.a>>30)||(i.b&0xffc0f000u)||(i.c>>31))return false;
    uint32_t selector=(i.a>>25)&3;
    if(selector>=3)return false;
    f.slot=((i.a>>20)&31)*3+selector;
    f.stride=(i.c&255)*4;
    uint32_t off=(i.c>>8)&0x7fffff;
    f.offset=(off&0x400000u)?int32_t(off)-0x800000:int32_t(off);
    f.offset*=4;f.format=(i.b>>16)&63;f.swizzle=i.b&4095;
    dst=(i.a>>12)&63;
    return f.stride&&dst!=0&&(f.format==6||f.format==36||f.format==37||f.format==38||f.format==57);
}
bool alu_export(const Instruction& i,uint32_t& dst,uint32_t& mask,uint32_t& opcode,uint32_t& s1,uint32_t& s2,bool& t1,bool& t2){
    // No scalar writes, clamp, relative addresses, predication, source
    // modifiers or swizzles; export may write selected components.
    if(i.fetch||!(i.a&(1u<<15))||(i.a&0x03ff40c0u)&~0x000f0000u||i.b)return false;
    dst=i.a&63;mask=(i.a>>16)&15;opcode=(i.c>>24)&31;
    s1=(i.c>>16)&255;s2=(i.c>>8)&255;t1=(i.c>>31)!=0;t2=(i.c&(1u<<30))!=0;
    return mask&&(!t1||s1<64)&&(!t2||s2<64)&&((i.a>>26)==50);
}
}
std::optional<NativeShaderPlan> specialize_shader(const GpuRing::Shader& vs,const GpuRing::Shader& ps){
    if(!vs||!ps)return {};
    std::vector<Instruction> vi,pi;
    if(!instructions(*vs,vi)||!instructions(*ps,pi))return {};
    NativeShaderPlan plan{};
    uint32_t varying=0,texreg=0;bool got_pixel=false,got_texture=false;
    for(auto& i:pi){
        if(i.fetch){
            // One 2D texture fetch from interpolator rN.xy, identity result,
            // base level, normalized coordinates, descriptor filtering.
            if(got_texture||got_pixel||(i.a&31)!=1||(i.a&((1u<<11)|(1u<<18)|(1u<<25)))||
               (i.a>>26)!=4||(i.b&4095)!=identity_swizzle||
               ((i.b>>12)&15)!=15||((i.b>>16)&3)<2||((i.b>>18)&7)!=0||(i.b&0xe0e00000u)||
               i.c!=(1u<<14))return {};
            varying=(i.a>>5)&63;texreg=(i.a>>12)&63;
            if(varying>=16)return {};
            plan.texture_slot=(i.a>>20)&31;got_texture=true;
        }else{
            uint32_t dst,mask,op,s1,s2;bool t1,t2;
            if(got_pixel||!alu_export(i,dst,mask,op,s1,s2,t1,t2)||dst||mask!=15||op!=2||!t1||!t2||s1!=s2)return {};
            if(got_texture){if(s1!=texreg)return {};}else{varying=s1;if(varying>=16)return {};}
            got_pixel=true;
        }
    }
    if(!got_pixel)return {};
    plan.textured=got_texture;
    std::array<std::optional<FetchOp>,64> slots{};
    uint32_t pos_mask=0,pos_source=64;bool got_varying=false;
    for(auto& i:vi){
        if(i.fetch){
            FetchOp fetch;uint32_t dst;
            if(!decode_fetch(i,fetch,dst)||slots[dst])return {};
            slots[dst]=fetch;
        }else{
            uint32_t dst,mask,op,s1,s2;bool t1,t2;
            if(!alu_export(i,dst,mask,op,s1,s2,t1,t2))return {};
            if(dst==62){
                if(pos_mask&mask)return {};
                if(op==2&&t1&&t2&&s1==s2&&mask==15&&!pos_mask&&slots[s1])pos_source=s1;
                else if(op==15&&t1!=t2){
                    uint32_t temp=t1?s1:s2,constant=t1?s2:s1;
                    if(!slots[temp]||(pos_source!=64&&pos_source!=temp))return {};
                    pos_source=temp;plan.matrix=true;
                    for(unsigned c=0;c<4;++c)if(mask&(1u<<c))plan.matrix_constants[c]=uint8_t(constant);
                }else return {};
                pos_mask|=mask;
            }else if(dst==varying&&!got_varying&&mask==15&&op==2&&t1&&t2&&s1==s2&&slots[s1]){
                plan.varying=*slots[s1];got_varying=true;
            }else return {};
        }
    }
    if(pos_mask!=15||!got_varying||pos_source>=64)return {};
    plan.position=*slots[pos_source];
    // GXM's vertex shader consumes xyz with implicit W=1, and one
    // color (UNORM8) or UV attribute. Reject representations not exact.
    if(plan.position.format!=57||plan.position.swizzle!=xyz1)return {};
    if(plan.textured){
        if(plan.varying.format!=37||(plan.varying.swizzle&63)!=8)return {};
    }else if(plan.varying.format!=6||plan.varying.swizzle!=identity_swizzle)return {};
    return plan;
}
}
