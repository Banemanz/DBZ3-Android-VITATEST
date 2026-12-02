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
bool decode_fetch(const Instruction& i,FetchOp& f,uint32_t& dst,const std::optional<FetchOp>& last){
    // A mini vfetch inherits the validated full-fetch slot/stride and
    // index source. Integer vertex IDs make floor/round equivalent.
    const bool mini=(i.b&(1u<<30))!=0;
    if(!i.fetch||(i.a&31)||(i.a&0x40000u)||!(i.a&(1u<<19))||
       (i.b&0x80c00000u)||(i.c>>31))return false;
    if(mini){
        if(!last)return false;
        f.slot=last->slot;f.stride=last->stride;
    }else{
        if((i.a&0xfffu)||(i.a>>30))return false;
        uint32_t selector=(i.a>>25)&3;if(selector>=3)return false;
        f.slot=((i.a>>20)&31)*3+selector;f.stride=(i.c&255)*4;
    }
    uint32_t off=(i.c>>8)&0x7fffff;
    f.offset=(off&0x400000u)?int32_t(off)-0x800000:int32_t(off);
    f.offset*=4;f.format=(i.b>>16)&63;f.swizzle=i.b&4095;
    dst=(i.a>>12)&63;
    bool floating=f.format==31||f.format==32||f.format==36||f.format==37||f.format==38||f.format==57;
    f.conversion=(i.b>>12)&7;
    unsigned exp=(i.b>>24)&63;f.exponent=int8_t(int(exp)-(exp&32?64:0));
    return f.stride&&(floating||f.format==6||f.format==7||f.format==16||f.format==17||
        f.format==25||f.format==26||(f.format>=33&&f.format<=35));
}
// Xenos schedules ALU slots even when neither unit writes. An
// unwritten MAX/RETAIN_PREV is a scheduling NOP, not an unsupported
// shader instruction. Do not skip predicate, kill, or address writes.
bool alu_nop(const Instruction& i){
    if(i.fetch||(i.a&(1u<<15))||(i.a&0x00ff0000u)||(i.b&0xff000000u))return false;
    const unsigned scalar=i.a>>26,vector=(i.c>>24)&31;
    return scalar==50&&vector<=16;
}
bool alu(const Instruction& i,uint32_t& dst,uint32_t& mask,uint32_t& opcode,uint32_t& s1,uint32_t& s2,bool& t1,bool& t2,bool& exp){
    if(i.fetch||(i.a&0x03ff40c0u)&~0x00ff4000u||(i.b&0xff000000u))return false;
    exp=bool(i.a&(1u<<15));
    uint32_t vm=(i.a>>16)&15,sm=(i.a>>20)&15;
    if((!exp&&(sm||(i.a&0x4000u)))||(exp&&(sm&~vm)))return false; // real scalar result unsupported
    dst=i.a&63;mask=vm;opcode=(i.c>>24)&31;
    s1=(i.c>>16)&255;s2=(i.c>>8)&255;t1=(i.c>>31)!=0;t2=(i.c&(1u<<30))!=0;
    unsigned scalar=i.a>>26;
    // Unwritten scalar arithmetic has no observable results; still
    // reject predicate, address and kill side effects.
    bool scalar_safe=scalar<=22||scalar==25||scalar==26||scalar==40||(scalar>=42&&scalar<=50);
    return (mask||(exp&&(i.a&0x4000u)))&&(!t1||s1<64)&&(!t2||s2<64)&&scalar_safe;

}
}
bool shader_no_memory_export(const GpuRing::Shader& shader){
    if(!shader)return false;
    std::vector<Instruction> ops;
    if(!instructions(*shader,ops))return false; // also rejects memory allocations/unknown flow
    for(const auto& i:ops){
        if(i.fetch)continue;
        if(i.a&(1u<<15)){
            // Export writes select vector_dest regardless of scalar opcode.
            auto dest=i.a&63;
            if(dest>=32&&dest<=37)return false;
        }
    }
    return true;
}
std::optional<NativeShaderPlan> specialize_shader(const GpuRing::Shader& vs,const GpuRing::Shader& ps,bool depth_only){
    if(!vs||(!depth_only&&!ps))return {};
    std::vector<Instruction> vi,pi;
    if(!instructions(*vs,vi)||(!depth_only&&!instructions(*ps,pi)))return {};
    NativeShaderPlan plan{};
    auto lane=[](uint32_t swizzle,unsigned c){return (c+(swizzle>>(2*c)))&3;};
    // Fragment specialization permits constant colors, texture sampling and
    // uniform multiplication. Keep the sampled vector unmodified; swizzled
    // constants and interpolator colors can be lowered without a new GXP.
    struct Pixel{enum Kind{undefined,interpolator,sample,tinted,uniform} kind=undefined;
        uint32_t index=0,constant=0;std::array<uint8_t,4> components{0,1,2,3};};
    std::array<Pixel,64> pixel{};
    for(unsigned n=0;n<16;++n)pixel[n]={Pixel::interpolator,n,0};
    Pixel result{};bool got_texture=false;
    // In RB_MODECONTROL depth-only, Xenos ignores the pixel shader.
    // The native path emits a harmless color under a zero color mask.
    if(depth_only)result={Pixel::uniform,0,0};
    for(auto& i:pi){
        if(alu_nop(i))continue;
        if(i.fetch){
            if(got_texture||result.kind!=Pixel::undefined||(i.a&31)!=1||(i.a&((1u<<11)|(1u<<18)|(1u<<25)))||
               (i.a>>26)!=4||(i.b&4095)!=identity_swizzle||
               ((i.b>>12)&15)!=15||((i.b>>16)&3)<2||((i.b>>18)&7)!=0||(i.b&0xe0e00000u)||
               i.c!=(1u<<14))return {};
            auto coord=pixel[(i.a>>5)&63];
            if(coord.kind!=Pixel::interpolator||coord.components[0]!=0||coord.components[1]!=1)return {};
            pixel[(i.a>>12)&63]={Pixel::sample,coord.index,0};
            plan.texture_slot=(i.a>>20)&31;got_texture=true;
        }else{
            uint32_t dst,mask,op,s1,s2;bool t1,t2,exp;
            if(result.kind!=Pixel::undefined||!alu(i,dst,mask,op,s1,s2,t1,t2,exp))return {};
            uint32_t ones=exp?((i.a>>20)&15):0,zeros=exp&&(i.a&0x4000u)?15u&~mask:0;
            if((mask|zeros)!=15)return {};
            auto sw1=(i.b>>16)&255,sw2=(i.b>>8)&255;
            Pixel val;
            if((ones|zeros)==15){
                if(op>16)return {};
                val={Pixel::uniform,0,0};
            }else if(op==2&&t1==t2&&s1==s2&&sw1==sw2){
                val=t1?pixel[s1]:Pixel{Pixel::uniform,0,s1};
                if((val.kind==Pixel::sample||val.kind==Pixel::tinted)&&sw1)return {};
                auto old=val.components;
                for(unsigned c=0;c<4;++c)val.components[c]=old[lane(sw1,c)];
            }else if(op==1&&t1!=t2&&pixel[t1?s1:s2].kind==Pixel::sample&&!(t1?sw1:sw2)){
                val=pixel[t1?s1:s2];val.kind=Pixel::tinted;val.constant=t1?s2:s1;
                for(unsigned c=0;c<4;++c)val.components[c]=uint8_t(lane(t1?sw2:sw1,c));
            }else return {};
            if(val.kind==Pixel::undefined)return {};
            if(ones||zeros){
                if(val.kind==Pixel::sample||val.kind==Pixel::tinted)return {};
                for(unsigned c=0;c<4;++c)if((ones|zeros)&(1u<<c))val.components[c]=(ones&(1u<<c))?5:4;
            }
            if(exp){if(dst)return {};result=val;}else pixel[dst]=val;
        }
    }
    if(result.kind==Pixel::undefined||got_texture!=(result.kind==Pixel::sample||result.kind==Pixel::tinted))return {};
    uint32_t varying=result.index;
    plan.textured=got_texture;plan.tinted=result.kind==Pixel::tinted;
    plan.pixel_constant=result.kind==Pixel::uniform;
    plan.tint_constant=uint8_t(result.constant);plan.tint_components=result.components;
    // Build a bounded expression DAG for live vertex varyings. Position still
    // uses the native homogeneous matrix path. All arithmetic is per vertex,
    // not per fragment, and only reachable expressions are materialized.
    struct Node{enum Kind{undefined,fetch,constant,add,mul,mad,dot,literal,min,max} kind=undefined;
        uint16_t a=0,b=0,c=0;uint8_t index=0,lane=0;
        std::array<uint8_t,4> components{};};
    using Vec=std::array<uint16_t,4>;
    std::vector<Node> nodes(1);
    auto push=[&](Node n){nodes.push_back(n);return uint16_t(nodes.size()-1);};
    std::array<Vec,64> slots{};
    std::vector<FetchOp> fetches;std::optional<FetchOp> last_full;
    auto literal=[&](uint8_t x){return push({Node::literal,0,0,0,x,0});};
    Vec position{},attribute{};
    auto source=[&](uint32_t reg,bool temp,uint32_t sw){
        Vec v{};
        for(unsigned c=0;c<4;++c)v[c]=temp?slots[reg][lane(sw,c)]:
            push({Node::constant,0,0,0,uint8_t(reg),uint8_t(lane(sw,c))});
        return v;
    };
    // r0.x initially holds the vertex index. A full fetch may read it
    // and overwrite it; a mini fetch reuses the previously computed
    // address even if its destination is r0. Never interpret a later
    // full fetch as vertex ID if that lane has been overwritten.
    bool vertex_id=true;
    for(auto& i:vi){
        if(alu_nop(i))continue;
        if(i.fetch){
            FetchOp f;uint32_t dst;
            const bool mini=(i.b&0x40000000u)!=0;
            if(!mini&&!vertex_id)return {};
            if(!decode_fetch(i,f,dst,last_full))return {};
            if(!mini)last_full=f;
            if(!dst&&(f.swizzle&7)!=7)vertex_id=false;
            uint32_t swizzle=f.swizzle;
            // Keep-swizzle channels consume no newly fetched component.
            for(unsigned c=0;c<4;++c){
                unsigned sw=(swizzle>>(3*c))&7;if(sw==6)return {};
                if(sw==7)f.swizzle=(f.swizzle&~(7u<<(3*c)))|(4u<<(3*c));
            }
            auto id=uint8_t(fetches.size());fetches.push_back(f);
            for(unsigned c=0;c<4;++c)if(((swizzle>>(3*c))&7)!=7)
                slots[dst][c]=push({Node::fetch,0,0,0,id,uint8_t(c)});
        }else{
            uint32_t dst,mask,op,s1,s2;bool t1,t2,exp;
            if(!alu(i,dst,mask,op,s1,s2,t1,t2,exp))return {};
            Vec lhs=source(s1,t1,(i.b>>16)&255),rhs=source(s2,t2,(i.b>>8)&255),val{};
            uint32_t ones=exp?((i.a>>20)&15):0,zeros=exp&&(i.a&0x4000u)?15u&~mask:0;
            if((ones|zeros)==15){if(op>16)return {};}
            else if(op==2&&t1==t2&&s1==s2&&((i.b>>8)&255)==((i.b>>16)&255))val=lhs;
            else if(op==0||op==1||op==2||op==3||op==11){
                Vec third{};
                if(op==11){
                    bool temp=(i.c&(1u<<29))!=0;unsigned reg=i.c&255;
                    if(temp&&reg>=64)return {};
                    third=source(reg,temp,i.b&255);
                }
                for(unsigned c=0;c<4;++c)
                    if(lhs[c]&&rhs[c]&&(op!=11||third[c]))
                        val[c]=push({op==0?Node::add:op==1?Node::mul:op==2?Node::max:op==3?Node::min:Node::mad,lhs[c],rhs[c],third[c]});
            }else if(op==15&&t1!=t2){
                auto& fs=t1?lhs:rhs;auto& cs=t1?rhs:lhs;
                uint32_t seen=0;Node d;d.kind=Node::dot;
                for(unsigned c=0;c<4;++c){
                    const auto& f=nodes[fs[c]];const auto& k=nodes[cs[c]];
                    if(f.kind!=Node::fetch||k.kind!=Node::constant||
                       f.index!=nodes[fs[0]].index||k.index!=nodes[cs[0]].index||(seen&(1u<<f.lane)))return {};
                    seen|=1u<<f.lane;d.components[f.lane]=k.lane;
                }
                d.index=nodes[fs[0]].index;d.lane=nodes[cs[0]].index;val.fill(push(d));
            }else return {};
            // Unused interpolators need not be materialized, but their
            // instructions must still be understood (no ignored side effects).
            if(exp&&dst!=62&&(plan.pixel_constant||dst!=varying)){
                if(dst>=16)return {};
                continue;
            }
            auto& target=exp?(dst==62?position:attribute):slots[dst];
            for(unsigned c=0;c<4;++c)if((ones|zeros)&(1u<<c))val[c]=literal((ones>>c)&1);
            mask|=zeros;
            if(!exp&&!dst&&(mask&1))vertex_id=false;
            for(unsigned c=0;c<4;++c)if(mask&(1u<<c)){
                if(!val[c]||(exp&&target[c]))return {};
                target[c]=val[c];
            }
        }
    }
    for(auto n:position)if(!n)return {};
    auto pk=nodes[position[0]].kind;auto id=nodes[position[0]].index;
    bool fast=pk==Node::fetch||pk==Node::dot;
    for(auto n:position)if(nodes[n].kind!=pk||nodes[n].index!=id)fast=false;
    if(fast){
        plan.position=fetches[id];plan.matrix=pk==Node::dot;
        uint32_t pos_swizzle=0;
        for(unsigned c=0;c<4;++c){
            const auto& n=nodes[position[c]];
            if(plan.matrix){plan.matrix_constants[c]=n.lane;plan.matrix_components[c]=n.components;}
            else pos_swizzle|=((plan.position.swizzle>>(3*n.lane))&7)<<(3*c);
        }
        if(!plan.matrix)plan.position.swizzle=pos_swizzle;
        if(plan.matrix&&(plan.position.swizzle>>9)!=5)return {};
        for(unsigned c=0;c<4;++c)if(((plan.position.swizzle>>(3*c))&7)>5)return {};
    }else plan.position_expression=true;
    unsigned count=plan.pixel_constant?0:plan.textured?2:4;
    // Materialize only reachable expressions. Position arithmetic is
    // evaluated on CPU when it cannot use the native matrix fast path.
    std::vector<bool> live(nodes.size());std::vector<uint16_t> remap(nodes.size());
    if(plan.position_expression)for(unsigned c=0;c<4;++c){live[position[c]]=true;plan.position_outputs[c]=position[c];}
    for(unsigned c=0;c<count;++c){
        unsigned component=plan.textured?c:result.components[c];
        auto n=component>=4?literal(component-4):attribute[component];
        if(!n)return {};
        if(live.size()<nodes.size()){live.resize(nodes.size());remap.resize(nodes.size());}
        live[n]=true;plan.attribute_outputs[c]=n;
    }
    for(size_t i=nodes.size();i-->1;)if(live[i]){
        const auto& n=nodes[i];
        if(n.kind==Node::dot||n.kind==Node::undefined)return {};
        if(n.kind==Node::add||n.kind==Node::mul||n.kind==Node::mad||n.kind==Node::min||n.kind==Node::max){live[n.a]=live[n.b]=true;if(n.kind==Node::mad)live[n.c]=true;}
    }
    std::array<int,128> fetch_map{};fetch_map.fill(-1);
    for(size_t i=1;i<nodes.size();++i)if(live[i]){
        const auto& n=nodes[i];AttributeOp a;
        a.kind=n.kind==Node::literal?AttributeOp::literal:n.kind==Node::min?AttributeOp::min:n.kind==Node::max?AttributeOp::max:AttributeOp::Kind(n.kind-1);
        a.index=n.index;a.lane=n.lane;
        if(n.kind==Node::fetch){
            auto& f=fetch_map[n.index];
            if(f<0){f=int(plan.attribute_fetches.size());plan.attribute_fetches.push_back(fetches[n.index]);}
            a.index=uint8_t(f);
        }else if(n.kind==Node::add||n.kind==Node::mul||n.kind==Node::mad||n.kind==Node::min||n.kind==Node::max){
            a.a=remap[n.a];a.b=remap[n.b];a.c=remap[n.c];
        }
        remap[i]=uint16_t(plan.attributes.size());plan.attributes.push_back(a);
    }
    if(plan.position_expression)for(auto& n:plan.position_outputs)n=remap[n];
    for(unsigned c=0;c<count;++c)plan.attribute_outputs[c]=remap[plan.attribute_outputs[c]];
    return plan;
}
}
