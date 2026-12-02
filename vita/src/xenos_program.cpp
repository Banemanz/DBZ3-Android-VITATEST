#include "vita_recomp/xenos_program.hpp"
#include <algorithm>
#include <cmath>
#include <cfloat>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#if defined(VITA_RECOMP_TEST_NEON)
#include <simde/arm/neon.h>
#define VERTEX_NEON 1
#define VERTEX_INTRIN(x) simde_##x
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#define VERTEX_NEON 1
#define VERTEX_INTRIN(x) x
#endif

namespace vita_recomp::render {
namespace {
uint32_t reg_or(const GpuRing& ring,uint32_t n,uint32_t fallback=0){
    uint32_t v;return ring.read_register(n,v)?v:fallback;
}
unsigned comp(unsigned sw,unsigned lane){return ((sw>>(2*lane))+lane)&3;}
int sext(uint32_t val,unsigned bits){return int(val)-(val&(1u<<(bits-1))?int(1u<<bits):0);}
float mul(float a,float b){return a&&b?a*b:0.f;}
float saturate(float a){return std::isnan(a)?0.f:std::clamp(a,0.f,1.f);}
float maxf(float a,float b){return a>=b?a:b;}
float minf(float a,float b){return a<b?a:b;}
float flush(float x){uint32_t bits;std::memcpy(&bits,&x,4);if(!(bits&0x7f800000u)){bits&=0x80000000u;std::memcpy(&x,&bits,4);}return x;}
bool vertex_format(unsigned f){switch(f){case 6:case 7:case 16:case 17:case 25:case 26:case 31:case 32:case 33:case 34:case 35:case 36:case 37:case 38:case 57:return true;default:return false;}}
bool validate_op(ShaderProgram& p,const ShaderProgram::Op& i,std::string& error,bool& have_full,bool audit_unpatched){
    auto fail=[&](const char* s){error=s;return false;};
    if(i.fetch){
        unsigned op=i.a&31;
        for(unsigned j=0;j<4;++j)if(((i.b>>(3*j))&7)==6)return fail("invalid fetch swizzle");
        if(op==0&&p.vertex){
            bool mini=(i.b>>30)&1;
            unsigned fmt=(i.b>>16)&63;
            bool placeholder=audit_unpatched&&!mini&&fmt==0&&(i.c&255)==0&&((i.a>>20)&31)==31&&((i.a>>25)&3)==2;
            if((i.b&0x00c00000u)||!(i.a&(1u<<19))||(!vertex_format(fmt)&&!placeholder))return fail("unsupported vertex fetch encoding");
            if(placeholder)p.requires_vertex_patch=true;
            if(mini){if(!have_full)return fail("mini fetch before full fetch");}
            else{
                unsigned selector=(i.a>>25)&3,slot=((i.a>>20)&31)*3+selector;
                if(selector==3||slot>=96)return fail("invalid full fetch stride/slot");
                p.vertex_slots.set(slot);have_full=true;
            }
            return true;
        }
        if(op==1&&!p.vertex){
            // Base-level 2D, explicit or descriptor point/linear filtering.
            // With one level, computed LOD and mip mode cannot select
            // another level. Support signed half-texel XY offsets and
            // unnormalized coordinates; reject register LOD/gradients.
            unsigned mag=(i.b>>12)&3,min=(i.b>>14)&3;
            unsigned aniso=(i.b>>18)&7;
            if(mag==2||min==2||(aniso!=0&&aniso!=7)||
               (i.b&0x60000000u)||(i.c&0x7c003ffdu)||((i.c>>14)&3)!=1)
                return fail("unsupported 2D texture sample state");
            p.texture_mask|=1u<<((i.a>>20)&31);return true;
        }
        return fail("unsupported shader fetch opcode");
    }
    unsigned vop=(i.c>>24)&31,sop=i.a>>26;
    bool ex=i.a&0x8000;
    if(vop>=30||sop==41||sop>50)return fail("unsupported ALU opcode");
    p.may_discard|=(vop>=24&&vop<=27)||(sop>=35&&sop<=39);
    // Relative addressing uses aL=0 without loops; a0 is supported for constants.
    if(ex){
        unsigned dest=i.a&63;
        if((p.vertex&&dest!=62&&dest>=16)||(!p.vertex&&dest!=0))return fail("unsupported shader export");
        if(p.vertex&&dest<16)p.varying_mask|=uint16_t(1u<<dest);
        if(i.a&0x40u)return fail("relative export destination");
    }
    if(p.vertex&&((vop>=24&&vop<=27)||(sop>=35&&sop<=39)))return fail("vertex pixel kill");
    return true;
}
ShaderProgram::DecodedIssue decode_issue(const ShaderProgram::Op& i){
    ShaderProgram::DecodedIssue issue{};
    if(i.fetch)return issue;
    issue.vop=(i.c>>24)&31;issue.sop=i.a>>26;issue.vm=(i.a>>16)&15;issue.sm=(i.a>>20)&15;
    issue.export_value=i.a&0x8000;
    issue.maskv=issue.export_value?issue.vm&~issue.sm:issue.vm;
    issue.masks=issue.export_value?issue.sm&~issue.vm:issue.sm;
    unsigned previous_constants=0;
    for(unsigned n=0;n<3;++n){
        auto& operand=issue.sources[n];
        operand.raw=(i.c>>(16-8*n))&255;operand.swizzle=(i.b>>(16-8*n))&255;
        operand.temporary=(i.c>>(31-n))&1;
        operand.relative=!operand.temporary&&bool((i.b>>(previous_constants?30:31))&1)&&bool(i.b&(1u<<29));
        operand.absolute=operand.temporary?bool(operand.raw&128):bool(i.a&128);
        operand.negative=(i.b>>(26-n))&1;
        previous_constants+=!operand.temporary;
    }
    return issue;
}
ShaderProgram::DecodedFetch decode_fetch(const ShaderProgram::Op& i){
    ShaderProgram::DecodedFetch f{};
    if(!i.fetch)return f;
    f.vertex=(i.a&31)==0;
    f.source=(i.a>>5)&63;f.dest=(i.a>>12)&63;f.swizzle=i.b&4095;
    f.predicated=(i.b>>31)!=0;f.condition=(i.c>>31)!=0;
    if(f.vertex){
        f.mini=(i.b>>30)&1;f.rounded=(i.b&(1u<<15))!=0;
        f.index_lane=i.a>>30;f.stride=(i.c&255)*4;f.slot=((i.a>>20)&31)*3+((i.a>>25)&3);
        f.offset=sext((i.c>>8)&0x7fffff,23)*4;
        f.format=(i.b>>16)&63;f.conversion=(i.b>>12)&7;f.exponent=int8_t(sext((i.b>>24)&63,6));
    }else{
        f.slot=(i.a>>20)&31;f.coord_u=(i.a>>26)&3;f.coord_v=(i.a>>28)&3;
        f.mag=(i.b>>12)&3;f.min=(i.b>>14)&3;f.unnormalized=(i.a&(1u<<25))!=0;
        f.offset_x2=int8_t(sext((i.c>>16)&31,5));f.offset_y2=int8_t(sext((i.c>>21)&31,5));
    }
    return f;
}
void write_fetch(ShaderVec& dst,const ShaderVec& src,unsigned sw){
    for(unsigned j=0;j<4;++j){
        unsigned c=(sw>>(3*j))&7;
        if(c<4)dst[j]=src[c];else if(c<6)dst[j]=float(c-4);
    }
}
}
std::shared_ptr<const ShaderProgram> decode_program(const GpuRing::Shader& words,bool vertex,std::string& error,bool audit_unpatched){
    error.clear();
    if(!words||words->empty()||words->size()%3||words->size()>4096){error="invalid shader length";return {};}
    auto p=std::make_shared<ShaderProgram>();p->vertex=vertex;
    size_t groups=words->size()/3,first=groups;
    bool have_full=false,ended=false;
    for(size_t g=0;g<first&&!ended;++g){
        auto a=(*words)[3*g],b=(*words)[3*g+1],c=(*words)[3*g+2];
        for(unsigned h=0;h<2;++h){
            uint32_t lo=h?(b>>16)|(c<<16):a,hi=h?c>>16:b&0xffffu;
            unsigned op=hi>>12;
            if(op==0||op==15)continue;
            if(op==12){if(((hi>>9)&3)==3){error="shader memory export";return {};}continue;}
            if(!((op>=1&&op<=6)||op==13||op==14)){error="unsupported shader control flow "+std::to_string(op);return {};}
            unsigned addr=lo&4095,n=(lo>>12)&7,seq=(lo>>16)&4095;
            if(n>6||(n&&(addr<=g||addr+n>groups))||p->ops.size()+n>512){error="invalid shader clause bounds";return {};}
            if(n)first=std::min(first,size_t(addr));
            unsigned kind=op<=2?0:(op==5||op==6)?2:1;
            unsigned condition=kind==1?(hi>>2)&255:0;
            if(kind)condition|=((hi>>10)&1)<<8;
            const bool end=op==2||op==4||op==6||op==14;
            // End under a conditional may fall through to more clauses.
            p->clauses.push_back({uint16_t(p->ops.size()),uint8_t(n),uint8_t(condition&255),uint8_t(kind|((condition&256)?4:0)),end});
            for(unsigned j=0;j<n;++j){
                size_t k=3*(addr+j);ShaderProgram::Op i{(*words)[k],(*words)[k+1],(*words)[k+2],bool(seq&(1u<<(2*j)))};
                if(!validate_op(*p,i,error,have_full,audit_unpatched))return {};
                p->ops.push_back(i);
            }
            if(end&&!kind){ended=true;break;}
        }
    }
    if(!ended){error="shader lacks unconditional end";return {};}
    if(!vertex){
        // Track reads of the initial pixel register file. Conditional
        // clauses/instructions may skip writes, so only full, unconditional
        // overwrites kill a register's initial dependency. Both ALU units
        // read old registers before either writes. No guest-content patterns.
        uint16_t live=0xffff,read=0;
        auto source=[&](unsigned r){if(r<16)read|=live&uint16_t(1u<<r);};
        auto kill=[&](unsigned r){if(r<16)live&=uint16_t(~(1u<<r));};
        for(const auto& clause:p->clauses)for(unsigned k=0;k<clause.count;++k){
            const auto& i=p->ops[clause.first+k];
            const bool unconditional=(clause.kind&3)==0;
            if(i.fetch){
                source((i.a>>5)&63);
                bool all=true;
                for(unsigned j=0;j<4;++j)all&=((i.b>>(3*j))&7)!=7;
                if(unconditional&&!(i.b>>31)&&all)kill((i.a>>12)&63);
                continue;
            }
            unsigned vop=(i.c>>24)&31,sop=i.a>>26,vm=(i.a>>16)&15,sm=(i.a>>20)&15;
            bool ex=i.a&0x8000;
            unsigned mv=ex?vm&~sm:vm,ms=ex?sm&~vm:sm;
            auto src=[&](unsigned n){if((i.c>>(31-n))&1)source((i.c>>(16-8*n))&63);};
            if(mv||(vop>=20&&vop<=27)||vop==29){
                src(0);if(vop<=7||vop>=11)src(1);
                if((vop>=11&&vop<=14)||vop==17)src(2);
            }
            if(sop>=42&&sop<=47)source((sop&1)|((i.c>>28)&2)|(i.b&0x3c));
            else if(sop!=50&&sop!=33)src(2);
            if(!ex&&unconditional&&!(i.b&(1u<<28))){
                if(mv==15)kill(i.a&63);
                if(ms==15)kill((i.a>>8)&63);
            }
        }
        p->input_read_mask=read;
    }
    {
        p->static_uniform_dependencies=true;
        for(const auto& clause:p->clauses)if((clause.kind&3)==1)
            p->fragment_booleans[clause.condition>>5]|=1u<<(clause.condition&31);
        for(const auto& op:p->ops)if(!op.fetch){
            // Every potentially named constant is included, even if that
            // operand or conditional clause is dead for this draw. Scalar
            // constant-pair operations explicitly read source 3 regardless
            // of the ordinary temporary-source flag.
            if(op.b&(1u<<29))p->static_uniform_dependencies=false;
            for(unsigned n=0;n<3;++n)if(!((op.c>>(31-n))&1))
                p->fragment_constants.set((op.c>>(16-8*n))&255);
            const auto sop=op.a>>26;
            if(sop>=42&&sop<=47)p->fragment_constants.set(op.c&255);
        }

    }
    p->decoded_issues.reserve(p->ops.size());
    p->decoded_fetches.reserve(p->ops.size());
    for(const auto& i:p->ops){p->decoded_issues.push_back(decode_issue(i));p->decoded_fetches.push_back(decode_fetch(i));}
    // Scalar previous (PS) is private to a shader invocation. Backward
    // liveness removes scalar ALU work when it has neither a destination,
    // predicate/address/kill side effect nor a future PS consumer. Join
    // skipped predicated instructions and skipped conditional clauses
    // conservatively; never eliminate a fetch or vector side effect.
    bool previous_live=false;
    for(auto ci=p->clauses.rbegin();ci!=p->clauses.rend();++ci){
        const bool skip_live=previous_live;
        for(unsigned n=ci->count;n>0;--n){
            const auto at=ci->first+n-1;const auto& op=p->ops[at];
            if(op.fetch)continue;
            auto& issue=p->decoded_issues[at];const unsigned sop=issue.sop,vop=issue.vop;
            const bool side=sop==23||sop==24||(sop>=27&&sop<=39);
            const bool uses_previous=sop==1||sop==3||sop==4||sop==26||sop==50;
            issue.scalar_live=side||issue.masks||previous_live;
            if(sop==50&&!issue.masks)issue.scalar_live=false; // PS retained
            const bool before=previous_live;
            previous_live=issue.scalar_live?uses_previous:(sop==50&&previous_live);
            if(op.b&(1u<<28))previous_live|=before;
            unsigned sources=0;
            if(issue.maskv||(vop>=20&&vop<=27)||vop==29){
                sources|=1;
                if(vop<=7||(vop>=11&&vop!=18&&vop!=19))sources|=2;
                if((vop>=11&&vop<=14)||vop==17)sources|=4;
            }
            if(issue.scalar_live&&sop!=50&&sop!=33&&!(sop>=42&&sop<=47))sources|=4;
            issue.source_read_mask=uint8_t(sources);
        }
        if(ci->kind&3)previous_live|=skip_live;
    }
    // The ALU reads complete source vectors (including NEON input
    // lanes), so track only guaranteed FULL register writes. Conditional
    // clauses/instructions never establish a definition on all paths.
    // Relative constants do not index the temporary register file.
    uint64_t defined=0,initial=0;
    auto read=[&](unsigned r){initial|=(uint64_t(1)<<r)&~defined;};
    for(const auto& clause:p->clauses)for(unsigned j=0;j<clause.count;++j){
        const auto at=clause.first+j;
        const auto& op=p->ops[at];
        const bool unconditional=(clause.kind&3)==0;
        if(op.fetch){
            const auto& f=p->decoded_fetches[at];
            if(!f.vertex||!f.mini)read(f.source);
            bool complete=true;
            for(unsigned c=0;c<4;++c)complete&=((f.swizzle>>(3*c))&7)<6;
            if(unconditional&&!f.predicated&&complete)defined|=uint64_t(1)<<f.dest;
        }else{
            const auto& i=p->decoded_issues[at];
            for(const auto& src:i.sources)if(src.temporary)read(src.raw&63);
            if(i.sop>=42&&i.sop<=47)read((i.sop&1)|((op.c>>28)&2)|(i.sources[2].swizzle&0x3c));
            if(unconditional&&!(op.b&(1u<<28))&&!i.export_value){
                unsigned a=op.a&63,b=(op.a>>8)&63;
                if(i.maskv==15||(a==b&&(i.maskv|i.masks)==15))defined|=uint64_t(1)<<a;
                if(i.masks==15)defined|=uint64_t(1)<<b;
            }
        }
    }
    p->initial_register_mask=initial;
    return p;
}
uint32_t active_texture_mask(const ShaderProgram& p,const ShaderUniforms& u) noexcept{
    uint32_t mask=0;
    for(const auto& c:p.clauses){
        const unsigned kind=c.kind&3;
        if(kind==1&&bool((u.booleans[c.condition>>5]>>(c.condition&31))&1)!=bool(c.kind&4))continue;
        for(unsigned j=0;j<c.count;++j){
            const auto& i=p.ops[c.first+j];
            if(i.fetch&&(i.a&31)==1)mask|=1u<<((i.a>>20)&31);
        }
        if(c.end&&kind!=2)break; // dynamic predicate may be false
    }
    return mask;
}
ShaderUniforms shader_uniforms(const GpuRing& r,bool vertex){
    ShaderUniforms u;
    const uint32_t defaults=(255u<<12)|(vertex?0u:256u);
    uint32_t info=reg_or(r,vertex?0x2307u:0x2308u,defaults);
    unsigned base=info&511,count=((info>>12)&511)+1;
    count=std::min(count,512u-base);
    static_assert(sizeof(ShaderVec)==4*sizeof(uint32_t));
    r.copy_shader_registers(0x4000+4*base,count*4,u.values.data());
    r.copy_shader_registers(0x4900,8,u.booleans.data());
    return u;
}
ShaderResult execute_program(const ShaderProgram& p,const ShaderBindings& bindings,uint32_t vertex_index,const ShaderVaryings* in,bool vertex_simd){
    if(p.requires_vertex_patch)throw std::invalid_argument("offline vertex shader needs runtime fetch patching");
    if(!bindings.uniforms)throw std::invalid_argument("shader uniforms missing");
    const auto& u=*bindings.uniforms;
    const bool prepared_issue=p.decoded_issues.size()==p.ops.size()&&!p.decoded_issues.empty();
    const bool prepared_fetch=p.decoded_fetches.size()==p.ops.size()&&!p.decoded_fetches.empty();
    std::array<ShaderVec,64> r;
    const uint64_t initial=prepared_issue&&prepared_fetch?p.initial_register_mask:UINT64_MAX;
    // Dense/hand-written programs retain the original bulk zero path.
    // Sparse decoded shaders initialize only possible live-in registers.
    if(initial==UINT64_MAX)r={};
    else {
        uint32_t low=uint32_t(initial),high=uint32_t(initial>>32);
        while(low){const auto bit=unsigned(__builtin_ctz(low));r[bit]={};low&=low-1;}
        while(high){const auto bit=unsigned(__builtin_ctz(high));r[bit+32]={};high&=high-1;}
    }
    if(p.vertex)r[0][0]=float(vertex_index);
    else if(in)for(unsigned j=0;j<16;++j)if(p.input_read_mask&(1u<<j))r[j]=(*in)[j];
    ShaderResult result;
    bool predicate=false,have_full=false;
    int address=0;
    uint32_t last_index=0,last_slot=0,last_stride=0;
    float previous=0;
    auto constant=[&](int n,unsigned c){return n>=0&&n<512?u.values[unsigned(n)][c]:0.f;};
    for(const auto& clause:p.clauses){
        unsigned kind=clause.kind&3;bool cond=(clause.kind&4)!=0;
        if(kind==1&&bool((u.booleans[clause.condition>>5]>>(clause.condition&31))&1)!=cond)continue;
        if(kind==2&&predicate!=cond)continue;
        for(unsigned ni=0;ni<clause.count;++ni){
            const auto& i=p.ops[clause.first+ni];
            if(i.fetch){
                ShaderProgram::DecodedFetch decoded{};
                const auto& f=prepared_fetch?p.decoded_fetches[clause.first+ni]:(decoded=decode_fetch(i));
                if(f.predicated&&predicate!=f.condition)continue;
                ShaderVec val{};
                if(f.vertex){
                    if(!f.mini){
                        float idx=r[f.source][f.index_lane];
                        idx=std::floor(idx+(f.rounded?.5f:0.f));
                        if(!std::isfinite(idx)||idx<0||idx>16777215)throw std::invalid_argument("vertex fetch index");
                        last_index=uint32_t(idx);last_stride=f.stride;last_slot=f.slot;have_full=true;
                    }
                    if(!have_full||!bindings.vertex_fetch)throw std::invalid_argument("missing vertex fetch resource");
                    val=bindings.vertex_fetch(bindings.context,last_slot,last_index,last_stride,f.offset,f.format,f.conversion,f.exponent);
                }else{
                    if(!bindings.texture_fetch)throw std::invalid_argument("missing texture resource");
                    const auto& coord=r[f.source];
                    val=bindings.texture_fetch(bindings.context,f.slot,coord[f.coord_u],coord[f.coord_v],f.mag,f.min,
                        f.unnormalized,.5f*f.offset_x2,.5f*f.offset_y2);
                }
                write_fetch(r[f.dest],val,f.swizzle);continue;
            }
            if((i.b&(1u<<28))&&predicate!=bool((i.b>>27)&1))continue;
            // Shared interpreter arithmetic and write order remain the
            // oracle. Only the simple bit-field interpretation is cached.
            ShaderProgram::DecodedIssue decoded{};
            const auto* issue=prepared_issue?&p.decoded_issues[clause.first+ni]:&(decoded=decode_issue(i));
            const unsigned vop=issue->vop,sop=issue->sop,vm=issue->vm,sm=issue->sm;
            const bool ex=issue->export_value;
            const unsigned maskv=issue->maskv,masks=issue->masks;
            auto sw=[&](unsigned n){return unsigned(issue->sources[n].swizzle);};
            auto neg=[&](unsigned n){return issue->sources[n].negative;};
            auto cidx=[&](unsigned n){
                // Scalar constant-pair operations explicitly address a
                // constant even when the raw temporary flag is unusual;
                // preserve their original relative-bit rule exactly.
                const auto& operand=issue->sources[n];
                if(!operand.temporary)return int(operand.raw)+(operand.relative?address:0);
                unsigned preceding=0;
                for(unsigned j=0;j<n;++j)preceding+=!issue->sources[j].temporary;
                const bool rel=(i.b>>(preceding?30:31))&1;
                return int(operand.raw)+((rel&&(i.b&(1u<<29)))?address:0);
            };
            // Resolve register/constant pointers, modifiers and swizzles
            // once per issued ALU, rather than once for each scalar lane.
            // The register file is not modified until the paired units
            // have completed, so these pointers retain pre-ALU semantics.
            struct Source {const ShaderVec* values;unsigned swizzle;bool absolute,negative;};
            const ShaderVec zero{};
            Source sources[3]{};
            for(unsigned n=0;n<3;++n)if(issue->source_read_mask&(1u<<n)){
                const auto& operand=issue->sources[n];
                const ShaderVec* values;
                if(operand.temporary)values=&r[operand.raw&63];
                else{
                    const int ci=int(operand.raw)+(operand.relative?address:0);
                    values=ci>=0&&ci<512?&u.values[unsigned(ci)]:&zero;
                }
                sources[n]={values,operand.swizzle,operand.absolute,operand.negative};
            }
            auto src=[&](unsigned n,unsigned lane){
                const auto& source=sources[n];
                float v=(*source.values)[comp(source.swizzle,lane)];
                if(source.absolute)v=std::abs(v);
                return source.negative?-flush(v):flush(v);
            };
            ShaderVec vec{};
            bool new_pred=predicate;int new_address=address;
            bool native_vector=false;
#ifdef VERTEX_NEON
            // Cortex-A9 SIMD is not a general VFP substitute: it uses
            // fixed rounding/FTZ. Only normal, bounded inputs and exact
            // zero are admitted; all exceptional cases retain the oracle.
            // The caller checks FE_TONEAREST once for the immutable draw.
            if(vertex_simd&&p.vertex&&maskv&&(vop==0||vop==1||vop==11||vop==15||vop==16||vop==17)){
                const unsigned count=(vop==11||vop==17)?3:2;
                // Only identity-swizzle operands take the direct NEON
                // route. Nonidentity gathers would cost more than scalar.
                // Reinterpret exponent bits without per-lane FP tests.
                auto a=VERTEX_INTRIN(vdupq_n_f32)(0.f),b=a,c=a;
                bool safe=true;
                auto load=[&](unsigned n,auto& dest){
                    const auto& source=sources[n];
                    if(!source.values||source.swizzle)return false;
                    auto v=VERTEX_INTRIN(vld1q_f32)(source.values->data());
                    auto magnitude=VERTEX_INTRIN(vandq_u32)(VERTEX_INTRIN(vreinterpretq_u32_f32)(v),VERTEX_INTRIN(vdupq_n_u32)(0x7fffffffu));
                    auto exp=VERTEX_INTRIN(vandq_u32)(magnitude,VERTEX_INTRIN(vdupq_n_u32)(0x7f800000u));
                    auto range=VERTEX_INTRIN(vandq_u32)(VERTEX_INTRIN(vcgeq_u32)(exp,VERTEX_INTRIN(vdupq_n_u32)(80u<<23)),VERTEX_INTRIN(vcleq_u32)(exp,VERTEX_INTRIN(vdupq_n_u32)(185u<<23)));
                    auto ok=VERTEX_INTRIN(vorrq_u32)(range,VERTEX_INTRIN(vceqq_u32)(magnitude,VERTEX_INTRIN(vdupq_n_u32)(0)));
                    auto pair=VERTEX_INTRIN(vand_u32)(VERTEX_INTRIN(vget_low_u32)(ok),VERTEX_INTRIN(vget_high_u32)(ok));
                    if((VERTEX_INTRIN(vget_lane_u32)(pair,0)&VERTEX_INTRIN(vget_lane_u32)(pair,1))!=UINT32_MAX)return false;
                    if(source.absolute)v=VERTEX_INTRIN(vabsq_f32)(v);
                    if(source.negative)v=VERTEX_INTRIN(vnegq_f32)(v);
                    dest=v;return true;
                };
                safe=load(0,a)&&load(1,b)&&(count==2||load(2,c));
                if(safe){
                    auto z=VERTEX_INTRIN(vdupq_n_f32)(0.f);
                    if(vop==0)VERTEX_INTRIN(vst1q_f32)(vec.data(),VERTEX_INTRIN(vaddq_f32)(a,b));
                    else{
                        auto product=VERTEX_INTRIN(vmulq_f32)(a,b);
                        // Xenos mul returns +0 for either zero, even -0.
                        auto zero=VERTEX_INTRIN(vorrq_u32)(VERTEX_INTRIN(vceqq_f32)(a,z),VERTEX_INTRIN(vceqq_f32)(b,z));
                        product=VERTEX_INTRIN(vbslq_f32)(zero,z,product);
                        if(vop==11)product=VERTEX_INTRIN(vaddq_f32)(product,c);
                        VERTEX_INTRIN(vst1q_f32)(vec.data(),product);
                        if(vop>=15){
                            float total=0;
                            const unsigned lanes=vop==15?4:vop==16?3:2;
                            // Scalar accumulation order matches Xenos;
                            // never NEON horizontal reassociation/FMA.
                            for(unsigned j=0;j<lanes;++j)total+=vec[j];
                            if(vop==17)total+=VERTEX_INTRIN(vgetq_lane_f32)(c,0);
                            vec.fill(total);
                        }
                    }
                    native_vector=true;
                }
            }
#else
            (void)vertex_simd;
#endif
            if(!native_vector&&(maskv||(vop>=20&&vop<=27)||vop==29)){
                if(vop<=14){
                    // Ordinary component-wise operations have no side
                    // effects outside the vector export/write mask.
                    for(unsigned j=0;j<4;++j)if(maskv&(1u<<j)){
                        const float x=src(0,j),y=(vop<=7||vop>=11)?src(1,j):0.f,z=vop>=11?src(2,j):0.f;
                        switch(vop){case 0:vec[j]=x+y;break;case 1:vec[j]=mul(x,y);break;case 2:vec[j]=maxf(x,y);break;case 3:vec[j]=minf(x,y);break;
                        case 4:vec[j]=float(x==y);break;case 5:vec[j]=float(x>y);break;case 6:vec[j]=float(x>=y);break;case 7:vec[j]=float(x!=y);break;
                        case 8:vec[j]=x-std::floor(x);break;case 9:vec[j]=std::trunc(x);break;case 10:vec[j]=std::floor(x);break;
                        case 11:vec[j]=mul(x,y)+z;break;case 12:vec[j]=x==0?y:z;break;case 13:vec[j]=x>=0?y:z;break;case 14:vec[j]=x>0?y:z;break;}
                    }
                }else if(vop<=17){
                    unsigned n=vop==15?4:vop==16?3:2;float d=0;
                    for(unsigned j=0;j<n;++j)d+=mul(src(0,j),src(1,j));
                    if(vop==17)d+=src(2,0);
                    vec.fill(d);
                }else{
                    ShaderVec a{},b{};
                    for(unsigned j=0;j<4;++j){a[j]=src(0,j);if(vop!=18&&vop!=19)b[j]=src(1,j);}
                    if(vop==18){
                    // Cube coordinate ALU is independent of cube sampling.
                    float x=a[2],y=a[3],z=a[0],ax=std::abs(x),ay=std::abs(y),az=std::abs(z);
                    if(az>=ax&&az>=ay)vec={-y,z<0?-x:x,2*z,z<0?5.f:4.f};
                    else if(ay>=ax)vec={y<0?-z:z,x,2*y,y<0?3.f:2.f};
                    else vec={-y,x<0?z:-z,2*x,x<0?1.f:0.f};
                }else if(vop==19){
                    float v=a[0]>=a[1]&&a[0]>=a[2]&&a[0]>=a[3]?a[0]:
                        a[1]>=a[2]&&a[1]>=a[3]?a[1]:a[2]>=a[3]?a[2]:a[3];
                    vec.fill(v);
                }
                else if(vop>=20&&vop<=23){
                    auto cmp=[&](float x){return vop==20?x==0:vop==21?x!=0:vop==22?x>0:x>=0;};
                    new_pred=a[3]==0&&cmp(b[3]);vec.fill(a[0]==0&&cmp(b[0])?0.f:a[0]+1);
                }else if(vop>=24&&vop<=27){
                    bool k=false;for(unsigned j=0;j<4;++j)k|=vop==24?a[j]==b[j]:vop==25?a[j]>b[j]:vop==26?a[j]>=b[j]:a[j]!=b[j];
                    if(k)result.discarded=true;
                    vec.fill(float(k));
                }else if(vop==28)vec={1,mul(a[1],b[1]),a[2],b[3]};
                else if(vop==29){new_address=int(std::floor(std::clamp(std::isnan(a[3])?0.f:a[3],-256.f,255.f)+.5f));for(unsigned j=0;j<4;++j)vec[j]=maxf(a[j],b[j]);}
                else throw std::invalid_argument("unsupported vector ALU");
                }
            }
            float x=0,y=0,s=previous;
            if(issue->scalar_live){
            if(sop>=42&&sop<=47){
                unsigned t=(sop&1)|((i.c>>28)&2)|(sw(2)&0x3c);
                x=constant(cidx(2),comp(sw(2),3));y=r[t][comp(sw(2),0)];
                if(i.a&128){x=std::abs(x);y=std::abs(y);}
                if(neg(2)){x=-x;y=-y;}
                x=flush(x);y=flush(y);
            }else if(sop!=50&&sop!=33){x=src(2,3);y=src(2,0);}
            switch(sop){
                case 0:case 44:case 45:s=x+y;break;case 1:s=x+previous;break;
                case 2:case 42:case 43:s=mul(x,y);break;case 3:s=mul(x,previous);break;
                case 4:s=previous==-FLT_MAX||!std::isfinite(previous)||!std::isfinite(y)||y<=0?-FLT_MAX:mul(x,previous);break;
                case 5:s=maxf(x,y);break;case 6:s=minf(x,y);break;
                case 7:s=float(x==0);break;case 8:s=float(x>0);break;case 9:s=float(x>=0);break;case 10:s=float(x!=0);break;
                case 11:s=x-std::floor(x);break;case 12:s=std::trunc(x);break;case 13:s=std::floor(x);break;case 14:s=std::exp2(x);break;
                case 15:s=std::log2(x);if(s==-INFINITY)s=-FLT_MAX;break;case 16:s=std::log2(x);break;
                case 17:case 18:case 19:case 20:case 21:case 22:
                    s=1.f/(sop>=20?std::sqrt(x):x);
                    if(std::isinf(s)){if(sop==17||sop==20)s=std::copysign(FLT_MAX,s);else if(sop==18||sop==21)s=std::copysign(0.f,s);}break;
                case 23:case 24:new_address=int(std::floor(std::clamp(std::isnan(x)?0.f:x,-256.f,255.f)+(sop==23?.5f:0.f)));s=maxf(x,y);break;
                case 25:case 46:case 47:s=x-y;break;case 26:s=x-previous;break;
                case 27:case 28:case 29:case 30:new_pred=sop==27?x==0:sop==28?x!=0:sop==29?x>0:x>=0;s=float(!new_pred);break;
                case 31:new_pred=x==1;s=new_pred?0.f:x==0?1.f:x;break;
                case 32:s=x-1;new_pred=s<=0;if(new_pred)s=0;break;case 33:new_pred=false;s=FLT_MAX;break;
                case 34:new_pred=x==0;s=new_pred?0.f:x;break;
                case 35:case 36:case 37:case 38:case 39:s=float(sop==35?x==0:sop==36?x>0:sop==37?x>=0:sop==38?x!=0:x==1);if(s)result.discarded=true;break;
                case 40:s=std::sqrt(x);break;case 48:s=std::sin(x);break;case 49:s=std::cos(x);break;case 50:break;
                default:throw std::invalid_argument("unsupported scalar ALU");
            }
            }
            // Both units read the pre-instruction register file, then commit
            // vector writes followed by scalar writes. Scalar previous is
            // retained before clamp, even when no scalar destination is written.
            previous=s;predicate=new_pred;address=new_address;
            if(i.a&(1u<<24))for(auto& n:vec)n=saturate(n);
            if(i.a&(1u<<25))s=saturate(s);
            if(ex){
                unsigned dest=i.a&63;
                auto& out=p.vertex?(dest==62?result.vertex.position:result.vertex.varying[dest]):result.color;
                unsigned zero=(i.a&0x4000)?15u&~(vm|sm):0,one=vm&sm;
                unsigned mask=maskv|masks|zero|one;
                for(unsigned j=0;j<4;++j){unsigned bit=1u<<j;if(maskv&bit)out[j]=vec[j];else if(masks&bit)out[j]=s;else if(one&bit)out[j]=1;else if(zero&bit)out[j]=0;}
                if(p.vertex&&dest==62)result.position_mask|=uint8_t(mask);
                else if(!p.vertex)result.color_mask|=uint8_t(mask);
            }else{
                auto& v=r[i.a&63];auto& sd=r[(i.a>>8)&63];
                for(unsigned j=0;j<4;++j)if(maskv&(1u<<j))v[j]=vec[j];
                for(unsigned j=0;j<4;++j)if(masks&(1u<<j))sd[j]=s;
            }
            if(result.discarded)return result;
        }
        if(clause.end)break;
    }
    return result;
}
namespace {
using FOp=FragmentPlan::Op;
float eval_scalar(FOp op,float a,float b,float c){
    switch(op){
        case FOp::abs:return std::abs(a);case FOp::neg:return -a;case FOp::flush:return flush(a);
        case FOp::add:return a+b;case FOp::mul:return mul(a,b);case FOp::max:return maxf(a,b);case FOp::min:return minf(a,b);
        case FOp::eq:return float(a==b);case FOp::gt:return float(a>b);case FOp::ge:return float(a>=b);case FOp::ne:return float(a!=b);
        case FOp::fract:return a-std::floor(a);case FOp::trunc:return std::trunc(a);case FOp::floor:return std::floor(a);
        case FOp::select_eq:return a==0?b:c;case FOp::select_ge:return a>=0?b:c;case FOp::select_gt:return a>0?b:c;
        case FOp::sat:return saturate(a);case FOp::sub:return a-b;case FOp::exp2:return std::exp2(a);
        case FOp::log2:return std::log2(a);case FOp::log_clamp:{float x=std::log2(a);return x==-INFINITY?-FLT_MAX:x;}
        case FOp::reciprocal:case FOp::reciprocal_clamp:case FOp::reciprocal_zero:
        case FOp::rsqrt:case FOp::rsqrt_clamp:case FOp::rsqrt_zero:{
            float x=1.f/((op==FOp::rsqrt||op==FOp::rsqrt_clamp||op==FOp::rsqrt_zero)?std::sqrt(a):a);
            if(std::isinf(x)){
                if(op==FOp::reciprocal_clamp||op==FOp::rsqrt_clamp)x=std::copysign(FLT_MAX,x);
                else if(op==FOp::reciprocal_zero||op==FOp::rsqrt_zero)x=std::copysign(0.f,x);
            }return x;
        }
        case FOp::mul_prev_guard:return b==-FLT_MAX||!std::isfinite(b)||!std::isfinite(c)||c<=0?-FLT_MAX:mul(a,b);
        case FOp::sqrt:return std::sqrt(a);case FOp::sin:return std::sin(a);case FOp::cos:return std::cos(a);
        default:throw std::logic_error("invalid compiled scalar operation");
    }
}
unsigned operands(FOp op){
    if(op==FOp::literal||op==FOp::input)return 0;
    if(op==FOp::sample_lane)return 1;
    if(op==FOp::sample)return 2;
    switch(op){
        case FOp::add:case FOp::mul:case FOp::max:case FOp::min:case FOp::eq:case FOp::gt:case FOp::ge:case FOp::ne:case FOp::sub:return 2;
        case FOp::select_eq:case FOp::select_ge:case FOp::select_gt:case FOp::mul_prev_guard:return 3;
        default:return 1;
    }
}
struct FragmentBuilder {
    FragmentPlan plan;
    const FragmentSpecialization* spec=nullptr;
    std::vector<double> bounds;
    struct Key {
        uint32_t bits;uint16_t a,b,c;FOp op;
        bool operator==(const Key& k)const noexcept{return bits==k.bits&&a==k.a&&b==k.b&&c==k.c&&op==k.op;}
    };
    struct Hash {
        size_t operator()(const Key& k)const noexcept{
            size_t h=k.bits;for(unsigned v:{unsigned(k.op),unsigned(k.a),unsigned(k.b),unsigned(k.c)})h=(h^v)*16777619u;
            return h;
        }
    };
    std::unordered_map<Key,uint16_t,Hash> values;
    std::array<uint16_t,8192> flushed;
    FragmentBuilder(const FragmentSpecialization* s):spec(s){flushed.fill(UINT16_MAX);values.reserve(256);}
    using Id=uint16_t;using Vec=std::array<Id,4>;
    Id emit(FragmentPlan::Node n){
        // Common subexpressions and literals are issued once. Never
        // eliminate a resource access or an observable discard operation.
        uint32_t bits;std::memcpy(&bits,&n.value,4);
        const Key key{bits,n.a,n.b,n.c,n.op};
        const bool pure=n.op!=FOp::sample&&n.op!=FOp::kill_if;
        if(pure){auto it=values.find(key);if(it!=values.end())return it->second;}
        if(plan.nodes.size()>=8192)throw std::length_error("fragment graph budget");
        if(spec){
            double b=INFINITY;
            auto a=[&](unsigned i){return bounds[i];};
            switch(n.op){
                case FOp::literal:b=std::abs(double(n.value));break;
                case FOp::input:b=spec->input_bounds[n.a/4][n.a%4];break;
                case FOp::sample_lane:b=1.;break; // all validated programmable samplers normalized
                case FOp::abs:case FOp::neg:case FOp::flush:b=a(n.a);break;
                case FOp::add:case FOp::sub:b=a(n.a)+a(n.b);break;
                case FOp::mul:b=a(n.a)*a(n.b);break;
                case FOp::max:case FOp::min:b=std::max(a(n.a),a(n.b));break;
                case FOp::eq:case FOp::gt:case FOp::ge:case FOp::ne:case FOp::sat:b=1.;break;
                case FOp::select_eq:case FOp::select_ge:case FOp::select_gt:b=std::max(a(n.b),a(n.c));break;
                case FOp::floor:case FOp::trunc:b=a(n.a)+1.;break;
                case FOp::fract:if(std::isfinite(a(n.a)))b=1.;break;
                default:break;
            }
            // Account for ordinary float rounding, avoid proving a value
            // finite near overflow, and do not fold unknown NaN paths.
            bounds.push_back(std::isfinite(b)&&b<=FLT_MAX/4.?b*1.000001:INFINITY);
        }
        plan.nodes.push_back(n);const Id id=Id(plan.nodes.size()-1);
        if(pure)values.emplace(key,id);
        return id;
    }
    Id literal(float f){return emit({FOp::literal,0,0,0,f});}
    Id alu(FOp op,Id a,Id b=0,Id c=0){
        unsigned count=operands(op);
        auto& n=plan.nodes;
        if((op==FOp::select_eq||op==FOp::select_ge||op==FOp::select_gt)&&b==c)return b;
        if(n[a].op==FOp::literal){
            const float x=n[a].value;
            if(op==FOp::select_eq)return x==0?b:c;
            if(op==FOp::select_ge)return x>=0?b:c;
            if(op==FOp::select_gt)return x>0?b:c;
        }
        if(n[a].op==FOp::literal&&(count<2||n[b].op==FOp::literal)&&(count<3||n[c].op==FOp::literal))
            return literal(eval_scalar(op,n[a].value,count>=2?n[b].value:0,count>=3?n[c].value:0));
        if((op==FOp::max||op==FOp::min)&&a==b)return a;
        if(op==FOp::mul&&((n[a].op==FOp::literal&&!n[a].value)||(n[b].op==FOp::literal&&!n[b].value)))return literal(0);
        if(op==FOp::flush){
            if(n[a].op==FOp::flush)return a;
            if(flushed[a]!=UINT16_MAX)return flushed[a];
            return flushed[a]=emit({op,a,b,c});
        }
        return emit({op,a,b,c});
    }
    void compact(){
        // Preserve executed texture fetches even when their value is dead;
        // this preserves resource checking and callback ordering.
        auto& n=plan.nodes;std::vector<uint8_t> live(n.size());
        for(auto i:plan.color)live[i]=1;
        for(auto i:plan.written)live[i]=1;
        for(size_t i=0;i<n.size();++i)if(n[i].op==FOp::sample||n[i].op==FOp::kill_if)live[i]=1;
        for(size_t i=n.size();i-->0;)if(live[i]){
            auto& x=n[i];unsigned k=operands(x.op);
            if(k)live[x.a]=1;
            if(k>1)live[x.b]=1;
            if(k>2)live[x.c]=1;
            if(x.op==FOp::sample&&plan.fetches[x.c].guard!=UINT16_MAX)live[plan.fetches[x.c].guard]=1;
        }
        std::vector<Id> map(n.size());std::vector<FragmentPlan::Node> out;out.reserve(n.size());
        plan.inputs=0;plan.input_lanes=0;
        for(size_t i=0;i<n.size();++i)if(live[i]){
            auto x=n[i];unsigned k=operands(x.op);
            if(k)x.a=map[x.a];
            if(k>1)x.b=map[x.b];else if(x.op!=FOp::sample_lane)x.b=0;
            if(k>2)x.c=map[x.c];else if(x.op!=FOp::sample)x.c=0;
            if(x.op==FOp::sample&&plan.fetches[x.c].guard!=UINT16_MAX)
                plan.fetches[x.c].guard=map[plan.fetches[x.c].guard];
            if(x.op==FOp::input){plan.inputs|=uint16_t(1u<<(x.a/4));plan.input_lanes|=uint64_t(1)<<x.a;}
            map[i]=Id(out.size());out.push_back(x);
        }
        for(auto& i:plan.color)i=map[i];
        for(auto& i:plan.written)i=map[i];
        n=std::move(out);
    }
};
}
float evaluate_fragment_scalar(FragmentPlan::Op op,float a,float b,float c){return eval_scalar(op,a,b,c);}
std::optional<FragmentPlan> prepare_fragment(const ShaderProgram& p,const ShaderUniforms& u,const FragmentSpecialization* spec){
    if(p.vertex||p.requires_vertex_patch)return {};
    try{
        FragmentBuilder f(spec);using Id=FragmentBuilder::Id;using Vec=FragmentBuilder::Vec;
        const auto zero=f.literal(0),one=f.literal(1);
        std::array<Vec,64> r;for(auto& v:r)v.fill(zero);
        f.plan.color.fill(zero);f.plan.written.fill(zero);
        for(unsigned j=0;j<16;++j)if(p.input_read_mask&(1u<<j))
            for(unsigned k=0;k<4;++k){
                const unsigned lane=4*j+k;
                r[j][k]=spec&&(spec->constant_mask&(uint64_t(1)<<lane))?
                    f.literal(spec->constants[j][k]):f.emit({FOp::input,uint16_t(lane)});
            }
        Id previous=zero,predicate=zero,running=one;
        auto literal=[&](Id id){return f.plan.nodes[id].op==FOp::literal;};
        auto truth=[&](Id id){return f.plan.nodes[id].value!=0;};
        auto choose=[&](Id active,Id yes,Id no){return f.alu(FOp::select_eq,active,no,yes);};
        // Boolean guards are exact 0/1, unlike arbitrary shader floats.
        auto is_zero=[&](Id id){return literal(id)&&!truth(id);};
        auto is_one=[&](Id id){return literal(id)&&truth(id);};
        auto invert=[&](Id id){
            if(literal(id))return truth(id)?zero:one;
            return f.alu(FOp::eq,id,zero);
        };
        auto opposite=[&](Id a,Id b){
            const auto& x=f.plan.nodes[a];const auto& y=f.plan.nodes[b];
            return (x.op==FOp::eq&&x.a==b&&is_zero(x.b))||
                   (y.op==FOp::eq&&y.a==a&&is_zero(y.b));
        };
        auto both=[&](Id a,Id b){
            if(is_zero(a)||is_zero(b)||opposite(a,b))return zero;
            if(is_one(a))return b;
            if(is_one(b)||a==b)return a;
            return f.alu(FOp::mul,a,b);
        };
        auto either=[&](Id a,Id b){
            if(is_one(a)||is_one(b)||opposite(a,b))return one;
            if(is_zero(a))return b;
            if(is_zero(b)||a==b)return a;
            return f.alu(FOp::max,a,b);
        };
        for(const auto& clause:p.clauses){
            unsigned kind=clause.kind&3;bool cond=(clause.kind&4)!=0;
            if(is_zero(running))break;
            Id clause_active=running;
            if(kind==2){
                if(literal(predicate)){if(truth(predicate)!=cond)continue;}
                else clause_active=both(running,cond?predicate:invert(predicate));
            }
            if(is_zero(clause_active))continue;
            if(kind==1&&bool((u.booleans[clause.condition>>5]>>(clause.condition&31))&1)!=cond)continue;
            for(unsigned ni=0;ni<clause.count;++ni){
                const auto& i=p.ops[clause.first+ni];
                if(i.fetch){
                    if((i.a&31)!=1)return {};
                    Id active=clause_active;
                    if(i.b>>31){
                        bool wanted=bool(i.c>>31);
                        if(literal(predicate)){if(truth(predicate)!=wanted)continue;}
                        else {auto guard=wanted?predicate:invert(predicate);active=both(active,guard);}
                    }
                    if(is_zero(active))continue;
                    const auto coords=r[(i.a>>5)&63];
                    const Id x=coords[(i.a>>26)&3],y=coords[(i.a>>28)&3];
                    const unsigned slot=(i.a>>20)&31;
                    Vec values;
                    if(spec&&spec->solid_samplers[slot]&&std::isfinite(f.bounds[x])&&std::isfinite(f.bounds[y])){
                        // Resource is actually immutable and uniform, and
                        // both coordinates provably finite. No sample or
                        // address-dependent side effects are lost.
                        for(unsigned j=0;j<4;++j)values[j]=f.literal((*spec->solid_samplers[slot])[j]);
                    }else{
                        auto fetch=uint16_t(f.plan.fetches.size());
                        f.plan.fetches.push_back({uint8_t(slot),uint8_t((i.b>>12)&3),uint8_t((i.b>>14)&3),
                            bool(i.a&(1u<<25)),.5f*sext((i.c>>16)&31,5),.5f*sext((i.c>>21)&31,5),
                            uint16_t(is_one(active)?UINT16_MAX:active)});
                        const Id sample=f.emit({FOp::sample,x,y,fetch});
                        for(unsigned j=0;j<4;++j)values[j]=f.emit({FOp::sample_lane,sample,uint16_t(j)});
                    }
                    auto& dst=r[(i.a>>12)&63];
                    for(unsigned j=0;j<4;++j){
                        unsigned sw=(i.b>>(3*j))&7;
                        if(sw<6)dst[j]=choose(active,sw<4?values[sw]:sw==4?zero:one,dst[j]);
                    }
                    continue;
                }
                Id active=clause_active;
                if(i.b&(1u<<28)){
                    bool wanted=(i.b>>27)&1;
                    if(literal(predicate)){if(truth(predicate)!=wanted)continue;}
                    else {auto guard=wanted?predicate:invert(predicate);active=both(active,guard);}
                }
                if(is_zero(active))continue;
                unsigned vop=(i.c>>24)&31,sop=i.a>>26,vm=(i.a>>16)&15,sm=(i.a>>20)&15;
                if(vop==29||(sop>=23&&sop<=24))return {};
                Id new_pred=predicate;
                bool ex=i.a&0x8000;unsigned mv=ex?vm&~sm:vm,ms=ex?sm&~vm:sm;
                auto src=[&](unsigned n,unsigned lane){
                    unsigned raw=(i.c>>(16-8*n))&255,sw=(i.b>>(16-8*n))&255,k=comp(sw,lane);
                    bool temp=(i.c>>(31-n))&1;
                    auto a=temp?r[raw&63][k]:f.literal(u.values[raw][k]);
                    if(temp?(raw&128):(i.a&128))a=f.alu(FOp::abs,a);
                    a=f.alu(FOp::flush,a);
                    if(i.b&(1u<<(26-n)))a=f.alu(FOp::neg,a);
                    return a;
                };
                Vec vec{};vec.fill(zero);
                if(vop>=24&&vop<=27){
                    Id kill=zero;
                    constexpr FOp compares[]={FOp::eq,FOp::gt,FOp::ge,FOp::ne};
                    for(unsigned j=0;j<4;++j)kill=f.alu(FOp::max,kill,f.alu(compares[vop-24],src(0,j),src(1,j)));
                    f.emit({FOp::kill_if,choose(active,kill,zero)});f.plan.may_discard=true;
                    vec.fill(zero); // surviving fragments always produce zero
                }else if(vop>=20&&vop<=23){
                    constexpr FOp cmp[]={FOp::eq,FOp::ne,FOp::gt,FOp::ge};
                    auto both=[&](unsigned lane){
                        return f.alu(FOp::mul,f.alu(FOp::eq,src(0,lane),zero),
                                              f.alu(cmp[vop-20],src(1,lane),zero));
                    };
                    new_pred=both(3);vec.fill(choose(both(0),zero,f.alu(FOp::add,src(0,0),one)));
                }else if(mv){
                    Vec a{},b{},c{};
                    for(unsigned j=0;j<4;++j){a[j]=src(0,j);if(vop<=7||vop>=11)b[j]=src(1,j);if((vop>=11&&vop<=14)||vop==17)c[j]=src(2,j);}
                    if(vop<=14){
                        constexpr FOp ops[]={FOp::add,FOp::mul,FOp::max,FOp::min,FOp::eq,FOp::gt,FOp::ge,FOp::ne,FOp::fract,FOp::trunc,FOp::floor,FOp::add,FOp::select_eq,FOp::select_ge,FOp::select_gt};
                        for(unsigned j=0;j<4;++j)vec[j]=vop==11?f.alu(FOp::add,f.alu(FOp::mul,a[j],b[j]),c[j]):f.alu(ops[vop],a[j],b[j],c[j]);
                    }else if(vop<=17){
                        Id dot=zero;for(unsigned j=0;j<(vop==15?4u:vop==16?3u:2u);++j)dot=f.alu(FOp::add,dot,f.alu(FOp::mul,a[j],b[j]));
                        if(vop==17)dot=f.alu(FOp::add,dot,c[0]);
                        vec.fill(dot);
                    }else if(vop==19){
                        Id x=choose(f.alu(FOp::ge,a[2],a[3]),a[2],a[3]);
                        Id c1=f.alu(FOp::mul,f.alu(FOp::ge,a[1],a[2]),f.alu(FOp::ge,a[1],a[3]));
                        Id c0=f.alu(FOp::mul,f.alu(FOp::ge,a[0],a[1]),f.alu(FOp::mul,f.alu(FOp::ge,a[0],a[2]),f.alu(FOp::ge,a[0],a[3])));
                        vec.fill(choose(c0,a[0],choose(c1,a[1],x)));
                    }else if(vop==28)vec={one,f.alu(FOp::mul,a[1],b[1]),a[2],b[3]};
                    else return {}; // cube coordinate ALU uses oracle
                }
                Id scalar=previous;
                if(sop!=50){
                    Id a,b;
                    if(sop>=42&&sop<=47){
                        unsigned sw=i.b&255,t=(sop&1)|((i.c>>28)&2)|(sw&0x3c);
                        a=f.literal(u.values[i.c&255][comp(sw,3)]);b=r[t][comp(sw,0)];
                        if(i.a&128){a=f.alu(FOp::abs,a);b=f.alu(FOp::abs,b);}
                        if(i.b&(1u<<24)){a=f.alu(FOp::neg,a);b=f.alu(FOp::neg,b);}
                        a=f.alu(FOp::flush,a);b=f.alu(FOp::flush,b);
                    }else{a=src(2,3);b=src(2,0);}
                    switch(sop){
                        case 0:case 44:case 45:scalar=f.alu(FOp::add,a,b);break;case 1:scalar=f.alu(FOp::add,a,previous);break;
                        case 2:case 42:case 43:scalar=f.alu(FOp::mul,a,b);break;case 3:scalar=f.alu(FOp::mul,a,previous);break;
                        case 4:scalar=f.alu(FOp::mul_prev_guard,a,previous,b);break;
                        case 5:scalar=f.alu(FOp::max,a,b);break;case 6:scalar=f.alu(FOp::min,a,b);break;
                        case 7:case 8:case 9:case 10:scalar=f.alu(FOp(unsigned(FOp::eq)+sop-7),a,zero);break;
                        case 11:case 12:case 13:scalar=f.alu(FOp(unsigned(FOp::fract)+sop-11),a);break;
                        case 14:scalar=f.alu(FOp::exp2,a);break;case 15:scalar=f.alu(FOp::log_clamp,a);break;case 16:scalar=f.alu(FOp::log2,a);break;
                        case 17:case 18:case 19:case 20:case 21:case 22:{
                            constexpr FOp ops[]={FOp::reciprocal_clamp,FOp::reciprocal_zero,FOp::reciprocal,FOp::rsqrt_clamp,FOp::rsqrt_zero,FOp::rsqrt};
                            scalar=f.alu(ops[sop-17],a);break;
                        }
                        case 25:case 46:case 47:scalar=f.alu(FOp::sub,a,b);break;case 26:scalar=f.alu(FOp::sub,a,previous);break;
                        case 27:case 28:case 29:case 30:{
                            constexpr FOp cmp[]={FOp::eq,FOp::ne,FOp::gt,FOp::ge};
                            new_pred=f.alu(cmp[sop-27],a,zero);scalar=f.alu(FOp::eq,new_pred,zero);break;
                        }
                        case 31:new_pred=f.alu(FOp::eq,a,one);scalar=choose(new_pred,zero,choose(f.alu(FOp::eq,a,zero),one,a));break;
                        case 32:scalar=f.alu(FOp::sub,a,one);new_pred=f.alu(FOp::ge,zero,scalar);scalar=choose(new_pred,zero,scalar);break;
                        case 33:new_pred=zero;scalar=f.literal(FLT_MAX);break;
                        case 34:new_pred=f.alu(FOp::eq,a,zero);scalar=choose(new_pred,zero,a);break;
                        case 35:case 36:case 37:case 38:case 39:{
                            constexpr FOp compares[]={FOp::eq,FOp::gt,FOp::ge,FOp::ne,FOp::eq};
                            auto kill=f.alu(compares[sop-35],a,sop==39?one:zero);
                            f.emit({FOp::kill_if,choose(active,kill,zero)});f.plan.may_discard=true;scalar=zero;break;
                        }
                        case 40:scalar=f.alu(FOp::sqrt,a);break;case 48:scalar=f.alu(FOp::sin,a);break;case 49:scalar=f.alu(FOp::cos,a);break;
                        default:return {};
                    }
                }
                previous=choose(active,scalar,previous);
                predicate=choose(active,new_pred,predicate);
                if(i.a&(1u<<24))for(auto& a:vec)a=f.alu(FOp::sat,a);
                if(i.a&(1u<<25))scalar=f.alu(FOp::sat,scalar);
                if(ex){
                    if((i.a&63)!=0)return {};
                    unsigned zeros=(i.a&0x4000)?15u&~(vm|sm):0,ones=vm&sm;
                    const unsigned mask=mv|ms|zeros|ones;
                    for(unsigned j=0;j<4;++j){unsigned bit=1u<<j;
                        if(mask&bit){auto next=(mv&bit)?vec[j]:(ms&bit)?scalar:(zeros&bit)?zero:one;
                            f.plan.color[j]=choose(active,next,f.plan.color[j]);
                            f.plan.written[j]=either(f.plan.written[j],active);}
                    }
                }else for(unsigned j=0;j<4;++j){
                    if(mv&(1u<<j))r[i.a&63][j]=choose(active,vec[j],r[i.a&63][j]);
                    if(ms&(1u<<j))r[(i.a>>8)&63][j]=choose(active,scalar,r[(i.a>>8)&63][j]);
                }
            }
            // Conditional EXEC_END stops this path only; other fragments
            // continue through subsequent clauses with frozen register state.
            if(clause.end)running=both(running,invert(clause_active));
        }
        for(unsigned j=0;j<4;++j){
            if(!is_zero(f.plan.written[j]))f.plan.possible_color_mask|=uint8_t(1u<<j);
            if(is_one(f.plan.written[j]))f.plan.color_mask|=uint8_t(1u<<j);
        }
        f.compact();return std::move(f.plan);
    }catch(const std::length_error&){return {};}
}
ShaderVec FragmentPlan::evaluate(const ShaderBindings& bindings,const ShaderVaryings& in,std::vector<float>& scratch,bool* discarded,uint8_t* exported)const{
    if(discarded)*discarded=false;
    if(exported)*exported=0;
    if(scratch.size()!=nodes.size())scratch.resize(nodes.size());
    // Each fetch is directly followed by its live output lanes (after
    // compaction), so one local vector suffices; no per-pixel allocation.
    ShaderVec sample{};
    for(size_t j=0;j<nodes.size();++j){
        const auto& n=nodes[j];
        switch(n.op){
            case Op::literal:scratch[j]=n.value;break;
            case Op::input:scratch[j]=in[n.a/4][n.a%4];break;
            case Op::sample:{
                const auto& f=fetches[n.c];
                if(f.guard==UINT16_MAX||scratch[f.guard]!=0){
                    if(!bindings.texture_fetch)throw std::invalid_argument("missing texture resource");
                    sample=bindings.texture_fetch(bindings.context,f.slot,scratch[n.a],scratch[n.b],f.mag,f.min,f.unnormalized,f.ox,f.oy);
                }else sample={};
                scratch[j]=0;break;
            }
            case Op::sample_lane:scratch[j]=sample[n.b];break;
            case Op::kill_if:
                if(scratch[n.a]!=0){if(discarded)*discarded=true;return {};}
                scratch[j]=0;break;
            default:{
                scratch[j]=eval_scalar(n.op,scratch[n.a],scratch[n.b],scratch[n.c]);break;
            }
        }
    }
    if(exported){
        *exported=color_mask;
        if(possible_color_mask!=color_mask)for(unsigned j=0;j<4;++j)
            if(scratch[written[j]]!=0)*exported|=uint8_t(1u<<j);
    }
    return {scratch[color[0]],scratch[color[1]],scratch[color[2]],scratch[color[3]]};
}

namespace {
template<unsigned N>
void evaluate_fragment_batch(const FragmentPlan& plan,const ShaderBindings& bindings,
        const std::array<ShaderVaryings,N>& in,std::vector<ShaderVec>& scratch,
        std::array<ShaderVec,N>& colors,std::array<uint8_t,N>& exported){
    using Op=FragmentPlan::Op;
    static_assert(N%4==0);
    constexpr unsigned groups=N/4;
    if(plan.may_discard)throw std::invalid_argument("batch fragment may discard");
    if(scratch.size()!=plan.nodes.size()*groups)scratch.resize(plan.nodes.size()*groups);
    using V=float __attribute__((vector_size(16)));
    using U=uint32_t __attribute__((vector_size(16)));
    auto splat=[](float x){return V{x,x,x,x};};
    auto bits=[](V x){U r;std::memcpy(&r,&x,16);return r;};
    auto floats=[](U x){V r;std::memcpy(&r,&x,16);return r;};
    auto load=[&](unsigned i,unsigned g){V r;std::memcpy(&r,scratch[i*groups+g].data(),16);return r;};
    auto save=[&](unsigned i,unsigned g,V r){std::memcpy(scratch[i*groups+g].data(),&r,16);};
    auto scalar=[&](unsigned i,unsigned k){return scratch[i*groups+k/4][k%4];};
    auto select=[&](U m,V yes,V no){return floats((m&bits(yes))|(~m&bits(no)));};
    auto boolean=[&](U m){return floats(m&U{0x3f800000u,0x3f800000u,0x3f800000u,0x3f800000u});};
    const V zero=splat(0),one=splat(1);
    const U magnitude{0x7fffffffu,0x7fffffffu,0x7fffffffu,0x7fffffffu};
    const U exponent{0x7f800000u,0x7f800000u,0x7f800000u,0x7f800000u};
    std::array<ShaderVec,N> sample{};
    for(size_t j=0;j<plan.nodes.size();++j){
        const auto& n=plan.nodes[j];
        // Dispatch *once* per node, not once per group. Four NEON vectors
        // share instruction decoding, fixed constants, and fetch metadata.
        auto unary=[&](auto fn){for(unsigned g=0;g<groups;++g)save(j,g,fn(load(n.a,g)));};
        auto binary=[&](auto fn){for(unsigned g=0;g<groups;++g)save(j,g,fn(load(n.a,g),load(n.b,g)));};
        auto ternary=[&](auto fn){for(unsigned g=0;g<groups;++g)save(j,g,fn(load(n.a,g),load(n.b,g),load(n.c,g)));};
        switch(n.op){
        case Op::literal:for(unsigned g=0;g<groups;++g)save(j,g,splat(n.value));break;
        case Op::input:for(unsigned g=0;g<groups;++g){V r{};for(unsigned k=0;k<4;++k)r[k]=in[g*4+k][n.a/4][n.a%4];save(j,g,r);}break;
        case Op::sample:{
            const auto& f=plan.fetches[n.c];
            for(unsigned k=0;k<N;++k){
                if(f.guard==UINT16_MAX||scalar(f.guard,k)!=0){
                    if(!bindings.texture_fetch)throw std::invalid_argument("missing texture resource");
                    sample[k]=bindings.texture_fetch(bindings.context,f.slot,scalar(n.a,k),scalar(n.b,k),f.mag,f.min,f.unnormalized,f.ox,f.oy);
                }else sample[k]={};
            }
            for(unsigned g=0;g<groups;++g)save(j,g,zero);
            break;
        }
        case Op::sample_lane:for(unsigned g=0;g<groups;++g){V r{};for(unsigned k=0;k<4;++k)r[k]=sample[g*4+k][n.b];save(j,g,r);}break;
        case Op::kill_if:throw std::logic_error("batch unexpected kill");
        case Op::abs:unary([&](V a){return floats(bits(a)&magnitude);});break;
        case Op::neg:unary([](V a){return -a;});break;
        case Op::flush:unary([&](V a){U raw=bits(a),sub=U((raw&exponent)==U{});return floats(raw&~(sub&magnitude));});break;
        case Op::add:binary([](V a,V b){return a+b;});break;
        case Op::sub:binary([](V a,V b){return a-b;});break;
        case Op::mul:binary([&](V a,V b){return select(U((a!=zero)&(b!=zero)),a*b,zero);});break;
        case Op::min:binary([&](V a,V b){return select(U(a<b),a,b);});break;
        case Op::max:binary([&](V a,V b){return select(U(a>=b),a,b);});break;
        case Op::eq:binary([&](V a,V b){return boolean(U(a==b));});break;
        case Op::ne:binary([&](V a,V b){return boolean(U(a!=b));});break;
        case Op::ge:binary([&](V a,V b){return boolean(U(a>=b));});break;
        case Op::gt:binary([&](V a,V b){return boolean(U(a>b));});break;
        case Op::select_eq:ternary([&](V a,V b,V c){return select(U(a==zero),b,c);});break;
        case Op::select_ge:ternary([&](V a,V b,V c){return select(U(a>=zero),b,c);});break;
        case Op::select_gt:ternary([&](V a,V b,V c){return select(U(a>zero),b,c);});break;
        case Op::sat:unary([&](V a){return select(U(a==a),select(U(a<zero),zero,select(U(a>one),one,a)),zero);});break;
        default:ternary([&](V a,V b,V c){V r{};for(unsigned k=0;k<4;++k)r[k]=eval_scalar(n.op,a[k],b[k],c[k]);return r;});break;
        }
    }
    for(unsigned k=0;k<N;++k){
        exported[k]=plan.color_mask;
        for(unsigned c=0;c<4;++c){
            colors[k][c]=scalar(plan.color[c],k);
            if(plan.possible_color_mask!=plan.color_mask&&scalar(plan.written[c],k)!=0)exported[k]|=uint8_t(1u<<c);
        }
    }
}
}
void FragmentPlan::evaluate4(const ShaderBindings& b,const std::array<ShaderVaryings,4>& in,
        std::vector<ShaderVec>& scratch,std::array<ShaderVec,4>& colors,std::array<uint8_t,4>& exported)const{
    evaluate_fragment_batch<4>(*this,b,in,scratch,colors,exported);
}
void FragmentPlan::evaluate16(const ShaderBindings& b,const std::array<ShaderVaryings,wide_lanes>& in,
        std::vector<ShaderVec>& scratch,std::array<ShaderVec,wide_lanes>& colors,std::array<uint8_t,wide_lanes>& exported)const{
    evaluate_fragment_batch<wide_lanes>(*this,b,in,scratch,colors,exported);
}
}
