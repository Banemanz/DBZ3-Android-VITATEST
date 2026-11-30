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
    return f.stride&&dst!=0&&(f.format==6||f.format==7||f.format==25||f.format==26||f.format==31||f.format==32||f.format==36||f.format==37||f.format==38||f.format==57);
}
bool alu(const Instruction& i,uint32_t& dst,uint32_t& mask,uint32_t& opcode,uint32_t& s1,uint32_t& s2,bool& t1,bool& t2,bool& exp){
    // No scalar writes, clamp, relative addresses, predication, source
    // modifiers or swizzles; export may write selected components.
    if(i.fetch||(i.a&0x03ff40c0u)&~0x000f0000u||i.b)return false;
    exp=bool(i.a&(1u<<15));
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
    // Whole-vector provenance for the supported fragment subset. A MAX
    // with identical unmodified sources is an alias, including temp copies.
    struct Pixel{enum Kind{undefined,interpolator,sample,tinted} kind=undefined;uint32_t index=0,constant=0;};
    std::array<Pixel,64> pixel{};
    for(unsigned n=0;n<16;++n)pixel[n]={Pixel::interpolator,n,0};
    Pixel result{};bool got_texture=false;
    for(auto& i:pi){
        if(i.fetch){
            if(got_texture||result.kind!=Pixel::undefined||(i.a&31)!=1||(i.a&((1u<<11)|(1u<<18)|(1u<<25)))||
               (i.a>>26)!=4||(i.b&4095)!=identity_swizzle||
               ((i.b>>12)&15)!=15||((i.b>>16)&3)<2||((i.b>>18)&7)!=0||(i.b&0xe0e00000u)||
               i.c!=(1u<<14))return {};
            auto coord=pixel[(i.a>>5)&63];
            if(coord.kind!=Pixel::interpolator)return {};
            pixel[(i.a>>12)&63]={Pixel::sample,coord.index,0};
            plan.texture_slot=(i.a>>20)&31;got_texture=true;
        }else{
            uint32_t dst,mask,op,s1,s2;bool t1,t2,exp;
            if(result.kind!=Pixel::undefined||!alu(i,dst,mask,op,s1,s2,t1,t2,exp)||mask!=15)return {};
            Pixel val;
            if(op==2&&t1&&t2&&s1==s2)val=pixel[s1];
            else if(op==1&&t1!=t2&&pixel[t1?s1:s2].kind==Pixel::sample){
                val=pixel[t1?s1:s2];val.kind=Pixel::tinted;val.constant=t1?s2:s1;
            }else return {};
            if(val.kind==Pixel::undefined)return {};
            if(exp){if(dst)return {};result=val;}else pixel[dst]=val;
        }
    }
    if(result.kind==Pixel::undefined||got_texture!=(result.kind!=Pixel::interpolator))return {};
    uint32_t varying=result.index;
    plan.textured=got_texture;plan.tinted=result.kind==Pixel::tinted;plan.tint_constant=uint8_t(result.constant);
    // Component provenance: an immutable fetch result or a DP4 of an
    // unmodified fetch vector with a single c-register. No numeric work on
    // the CPU is needed; the final homogeneous transform executes in GXM.
    struct Value{enum Kind{undefined,fetch,dot} kind=undefined;uint32_t id=0,lane=0;};
    using Vec=std::array<Value,4>;
    std::array<Vec,64> slots{};
    std::vector<FetchOp> fetches;
    Vec position{},attribute{};
    auto full_fetch=[](const Vec& v){
        for(unsigned c=0;c<4;++c)if(v[c].kind!=Value::fetch||v[c].id!=v[0].id||v[c].lane!=c)return false;
        return true;
    };
    for(auto& i:vi){
        if(i.fetch){
            FetchOp f;uint32_t dst;
            if(!decode_fetch(i,f,dst))return {};
            auto id=uint32_t(fetches.size());fetches.push_back(f);
            for(unsigned c=0;c<4;++c)slots[dst][c]={Value::fetch,id,c};
        }else{
            uint32_t dst,mask,op,s1,s2;bool t1,t2,exp;
            if(!alu(i,dst,mask,op,s1,s2,t1,t2,exp))return {};
            Vec val{};
            if(op==2&&t1&&t2&&s1==s2)val=slots[s1];
            else if(op==15&&t1!=t2&&full_fetch(slots[t1?s1:s2])){
                auto id=slots[t1?s1:s2][0].id;
                val.fill({Value::dot,id,t1?s2:s1});
            }else return {};
            if(exp&&dst!=62&&dst!=varying)return {};
            auto& target=exp?(dst==62?position:attribute):slots[dst];
            for(unsigned c=0;c<4;++c)if(mask&(1u<<c)){
                if(val[c].kind==Value::undefined||(exp&&target[c].kind!=Value::undefined))return {};
                target[c]=val[c];
            }
        }
    }
    if(full_fetch(position))plan.position=fetches[position[0].id];
    else{
        for(unsigned c=0;c<4;++c){
            if(position[c].kind!=Value::dot||position[c].id!=position[0].id)return {};
            plan.matrix_constants[c]=uint8_t(position[c].lane);
        }
        plan.position=fetches[position[0].id];plan.matrix=true;
    }
    if(plan.textured){
        if(attribute[0].kind!=Value::fetch||attribute[1].kind!=Value::fetch||attribute[0].id!=attribute[1].id||
           attribute[0].lane!=0||attribute[1].lane!=1)return {};
    }else if(!full_fetch(attribute))return {};
    plan.varying=fetches[attribute[0].id];
    // The native position input is xyz with an implicit W of one.
    if((plan.position.format!=57&&plan.position.format!=38&&plan.position.format!=32&&
        plan.position.format!=26&&plan.position.format!=7)||plan.position.swizzle!=xyz1)return {};
    if(plan.textured){
        auto f=plan.varying.format;
        if((f!=37&&f!=38&&f!=57&&f!=31&&f!=32&&f!=25&&f!=26&&f!=6&&f!=7)||
            (plan.varying.swizzle&63)!=8)return {};
    }else if(plan.varying.format!=6||plan.varying.swizzle!=identity_swizzle)return {};
    return plan;
}
}
