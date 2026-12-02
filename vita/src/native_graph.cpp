#include "vita_recomp/native_graph.hpp"
#include "vita_recomp/native_lower.hpp"
#include "usse/usse.hpp"
#include "gxp/gxp_writer.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
namespace vita_recomp::render {
namespace {
namespace u=vsc::usse;
namespace g=vsc::gxp;
using O=FragmentPlan::Op;
using Bank=u::RegisterBank;
using Reg=u::RegisterRef;
using Pred=u::Predicate;
using VecOp=u::VectorOp;
// The pinned Vita3K USSE translator has 20 vec4 TEMP slots (80 scalar
// registers). Keep all machine operands inside that conservative profile
// as well as the per-program declared allocation. Four low pairs serve
// staging, comparison and export; live graph values start at pair 4.
constexpr unsigned temp_pair_limit=40;
constexpr unsigned stage_pair=0,compare_pair=1,export_pair=2,scratch_pairs=4;
struct Value {Reg reg{};uint8_t lane=0;int temporary=-1;uint8_t allocation=0;};
struct Bounds {
    float lo=0,hi=0;bool valid=false;
    bool finite()const{return valid&&std::isfinite(lo)&&std::isfinite(hi)&&lo>=-1e6f&&hi<=1e6f;}
};
Bounds bounds(float a,float b){return {a,b,true};}
Bounds mul_bounds(Bounds a,Bounds b){
    if(!a.finite()||!b.finite())return {};
    float v[]={a.lo*b.lo,a.lo*b.hi,a.hi*b.lo,a.hi*b.hi};
    return bounds(*std::min_element(v,v+4),*std::max_element(v,v+4));
}
unsigned operands(O op){
    switch(op){
        case O::literal:case O::input:return 0;
        case O::sample:return 2;
        case O::select_eq:case O::select_ge:case O::select_gt:case O::mul_prev_guard:return 3;
        case O::add:case O::mul:case O::max:case O::min:case O::eq:case O::gt:case O::ge:case O::ne:case O::sub:return 2;
        default:return 1;
    }
}
struct Code {
    std::vector<uint64_t> words;
    template<class T> bool emit(const T& instruction){
        uint64_t w;if(!u::encode_semantic(instruction,&w))return false;
        words.push_back(w);return words.size()<=2048;
    }
    bool start(){return emit(u::PhaseSemantic{u::PhaseMode::Main})&&emit(u::NopSemantic{});}
    bool move(Reg dst,unsigned lane,Value src,Pred pred=Pred::Always){
        u::VmovSemantic m{};m.dst=dst;m.src=src.reg;m.dest_mask=uint8_t(1u<<lane);m.swizzle=src.lane;
        m.predicate=pred;return emit(m);
    }
    bool alu(VecOp op,Reg dst,Value a,Value b,bool neg=false,bool abs=false,unsigned lane=0){
        u::V32NmadSemantic x{};x.op=op;x.dst=dst;x.src1=a.reg;x.src2=b.reg;x.dest_mask=uint8_t(1u<<lane);
        x.src1_swizzle={{u::SwizzleChannel(a.lane),u::SwizzleChannel(a.lane),u::SwizzleChannel(a.lane),u::SwizzleChannel(a.lane)}};
        x.src2_swizzle={{u::SwizzleChannel(b.lane),u::SwizzleChannel(b.lane),u::SwizzleChannel(b.lane),u::SwizzleChannel(b.lane)}};
        x.src1_negative=neg;x.src1_absolute=abs;return emit(x);
    }
    bool compare(Value a,Value b,u::CompareOp cmp){
        // VTST F32 uses paired register numbering. Stage
        // both operands in separate even TEMP registers, compare lane X.
        if(!move({Bank::Temp,stage_pair},0,a)||!move({Bank::Temp,compare_pair},0,b))return false;
        u::VtstF32Semantic t{};t.lhs={Bank::Temp,stage_pair};t.rhs={Bank::Temp,compare_pair};t.op=cmp;return emit(t);
    }
    bool choose(Reg dst,Value a,Value b,Value yes,Value no,u::CompareOp cmp,unsigned lane=0){
        return compare(a,b,cmp)&&move(dst,lane,no)&&move(dst,lane,yes,Pred::P0);
    }
};
bool image(const g::ProgramImage& im,std::vector<uint8_t>& bytes){
    auto size=g::required_size(im);if(!size||size>65536)return false;
    bytes.resize(size);return g::write_program(im,bytes.data(),bytes.size());
}
void word(uint8_t* dst,uint32_t v){for(unsigned i=0;i<4;++i)dst[i]=uint8_t(v>>(8*i));}
bool vertex_gxp(unsigned n,std::vector<uint8_t>& out){
    if(!n||n>native_graph_max_varying_pairs)return false;
    Code c;if(!c.start())return false;
    // Position first, then each TEXCOORD float2. All vertex inputs are
    // ordinary native attributes; the GPU owns interpolation.
    for(unsigned pair=0;pair<2+n;++pair){
        u::VmovSemantic m{};m.dst={Bank::Output,uint8_t(pair)};m.src={Bank::PrimaryAttribute,uint8_t(pair)};
        m.dest_mask=3;if(!c.emit(m))return false;
    }
    uint64_t emit_word=0;u::Instruction emit{};emit.opcode=u::Opcode::Emit;
    if(!u::encode(emit,&emit_word))return false;
    c.words.push_back(emit_word);
    const unsigned regs=4+2*n;
    uint8_t iface[32]{};word(iface,(1u<<regs)-1);word(iface+16,0x1000|(regs<<24));
    uint32_t coords=0;for(unsigned j=0;j<n;++j)coords|=1u<<(3*j);word(iface+20,coords);
    std::array<std::string,native_graph_max_reads> names;
    std::array<g::ParameterDesc,native_graph_max_reads+1> params{};
    params[0]={"graphPosition",0,0,4,0,11,0,1,0};
    for(unsigned j=0;j<n;++j){names[j]="graphUV"+std::to_string(j);params[j+1]={names[j].c_str(),0,0,2,0,14,uint8_t(j),1,4+2*j};}
    g::ProgramImage im{};im.type=g::ProgramType::Vertex;im.sdk_version=0x0165;
    im.program_flags=0x00090000;im.primary_register_count=uint16_t(regs);im.primary_phase_count=1;im.compiler_version_raw=0x0002df30;
    im.vertex_primary_padding_word=true;im.interface_block=iface;im.interface_block_size=sizeof(iface);
    im.primary_instructions=c.words.data();im.primary_instruction_count=c.words.size();
    im.parameters=params.data();im.parameter_count=n+1;
    return image(im,out);
}
void bind_channel_view(NativeGraphRead& r,bool enabled){
    if(!enabled||!r.texture||!r.texture->deferred||r.texture->deferred->physical_view())return;
    auto original=r.texture->deferred->view_source();
    auto sw=r.texture->deferred->view_swizzle();
    if(!original||original->depth24||original->width!=r.texture->width||original->height!=r.texture->height||sw==0x688)return;
    for(unsigned k=0;k<4;++k)if(((sw>>(3*k))&7)>5)return;
    r.shader_swizzle=sw;r.source=std::move(original);
}
struct Compiler {
    const FragmentPlan& graph;
    const std::vector<int>& sample_index;
    const std::vector<int>* input_index=nullptr;
    const std::vector<Bounds>* input_bounds=nullptr;
    const NativeGraphPacket* dependent=nullptr;
    const std::vector<NativeGraphRead>* reads=nullptr;
    std::vector<std::pair<size_t,unsigned>> sample_fixups;
    Code code;
    Compiler(const FragmentPlan& g,const std::vector<int>& s):graph(g),sample_index(s){}
    std::vector<float> constants;
    std::vector<Value> values;
    std::vector<Bounds> ranges;
    std::vector<unsigned> uses;
    std::array<uint8_t,temp_pair_limit> used{{3,3,3,3}};
    unsigned high=scratch_pairs;
    bool packed_temps=true;
    int failed_node=-1;
    Value zero{},one{};
    Value literal(float v){
        if(!std::isfinite(v)||std::abs(v)>1e6f)return {};
        auto it=std::find(constants.begin(),constants.end(),v);
        unsigned i=unsigned(it-constants.begin());
        if(it==constants.end()){if(constants.size()>=96)return {};constants.push_back(v);}
        return {{Bank::SecondaryAttribute,uint8_t(i/2)},uint8_t(i%2),-1};
    }
    Value allocate(bool whole_pair=false){
        whole_pair|=!packed_temps;
        // V32 ALU/VMOV can write either lane of a paired TEMP. Pack
        // independent scalars into the same pair while maintaining a
        // separate lane mask. VCOMP writes a dedicated pair; SMP owns
        // two aligned pairs, so neither can clobber a packed scalar.
        for(unsigned i=scratch_pairs;i<used.size();++i){
            if(whole_pair?used[i]!=0:used[i]==3)continue;
            const uint8_t lane=used[i]&1?1:0,mask=whole_pair?3:uint8_t(1u<<lane);
            used[i]|=mask;high=std::max(high,i+1);
            return {{Bank::Temp,uint8_t(i)},lane,int(i),mask};
        }
        return {};
    }
    Value allocate_sample(){
        for(unsigned i=0;i+1<used.size();i+=2)if(!used[i]&&!used[i+1]){
            used[i]=used[i+1]=3;high=std::max(high,i+2);return {{Bank::Temp,uint8_t(i)},0,int(i),3};
        }
        return {};
    }
    void release(uint16_t n){
        if(!uses[n]||--uses[n])return;
        if(dependent&&graph.nodes[n].op==O::sample_lane){
            // A lane is an alias of the four-register sample result.
            // Keep its parent alive until this lane's last consumer.
            release(graph.nodes[n].a);return;
        }
        if(values[n].temporary>=0){unsigned i=unsigned(values[n].temporary);used[i]&=uint8_t(~values[n].allocation);
            if(dependent&&graph.nodes[n].op==O::sample)used[i+1]=0;
        }
    }
    bool mark(uint16_t n){
        if(n>=graph.nodes.size())return false;
        if(uses[n]++)return true;
        const auto& a=graph.nodes[n];
        if(a.op==O::sample_lane)return a.a<n&&a.b<4&&sample_index[a.a]>=0&&(!dependent||mark(a.a));
        if(a.op==O::literal)return true;
        if(a.op==O::input)return dependent&&(*input_index)[n]>=0;
        if((a.op==O::sample&&!dependent)||a.op==O::kill_if)return false;
        const uint16_t ids[]={a.a,a.b,a.c};
        for(unsigned k=0;k<operands(a.op);++k)if(ids[k]>=n||!mark(ids[k]))return false;
        return true;
    }
    bool compile_node(unsigned n){
        auto a=graph.nodes[n];
        auto& v=values[n];auto& range=ranges[n];
        if(a.op==O::literal){v=literal(a.value);range=bounds(a.value,a.value);return v.reg.bank!=Bank::Invalid;}
        if(a.op==O::input&&dependent){
            unsigned id=unsigned((*input_index)[n]);
            v={{Bank::PrimaryAttribute,uint8_t(id/2)},uint8_t(id%2),-1};
            range=(*input_bounds)[n];return range.finite();
        }
        if(a.op==O::sample&&dependent){
            v=allocate_sample();if(v.reg.bank==Bank::Invalid)return false;
            unsigned q=unsigned(sample_index[n]);if(q>=dependent->reads.size())return false;
            const auto& f=graph.fetches[a.c];const auto& tex=*dependent->reads[q].texture;
            const uint16_t coords[]={a.a,a.b};
            for(unsigned lane=0;lane<2;++lane){
                auto x=values[coords[lane]];auto A=ranges[coords[lane]];
                float dim=float(lane?tex.height:tex.width),offset=(lane?f.oy:f.ox)/dim;
                float scale=f.unnormalized?1.f/dim:1.f;
                if(!A.finite()||std::max(std::abs(A.lo*scale+offset),std::abs(A.hi*scale+offset))>4096)return false;
                Reg stage{Bank::Temp,stage_pair};
                if(scale!=1.f){auto factor=literal(scale);if(factor.reg.bank==Bank::Invalid||!code.alu(VecOp::Mul,stage,x,factor,false,false,lane))return false;}
                else if(!code.move(stage,lane,x))return false;
                if(offset!=0.f){auto bias=literal(offset);if(bias.reg.bank==Bank::Invalid||!code.alu(VecOp::Add,stage,{stage,uint8_t(lane),-1},bias,false,false,lane))return false;}
            }
            // SGX543 SMP: F32 2D, implicit LOD, TEMP coordinates, SA
            // texture state. Four scalar results, DRC0 followed by WDF.
            // SA address is patched after constant allocation completes.
            if(code.words.size()+2>2048)return false;
            sample_fixups.emplace_back(code.words.size(),q);
            code.words.push_back((uint64_t(0x1c)<<59)|(uint64_t(1)<<48)|(uint64_t(3)<<46)|
                (uint64_t(1)<<42)|(uint64_t(3)<<30)|(uint64_t(2)<<28)|
                (uint64_t(v.reg.num*2)<<21)|(uint64_t(stage_pair)<<14));
            code.words.push_back(0xf920000000000000ull);
            release(a.a);release(a.b);range=bounds(0,1);return true;
        }
        if(a.op==O::sample_lane){
            const unsigned id=unsigned(sample_index[a.a]);
            if(!reads||id>=reads->size())return false;
            const unsigned lane=((*reads)[id].shader_swizzle>>(3*a.b))&7u;
            if(lane>=4){if(lane>5)return false;v=lane==5?one:zero;range=bounds(float(lane==5),float(lane==5));return true;}
            if(dependent){v=values[a.a];v.reg.num+=uint8_t(lane/2);v.lane=uint8_t(lane%2);v.temporary=-1;}
            else v={{Bank::PrimaryAttribute,uint8_t(2*id+lane/2)},uint8_t(lane%2),-1};
            range=bounds(0,1);return true;
        }
        const bool complex=a.op==O::rsqrt||a.op==O::rsqrt_clamp||a.op==O::rsqrt_zero||a.op==O::sqrt||
            a.op==O::exp2||a.op==O::log2||a.op==O::log_clamp||a.op==O::reciprocal||
            a.op==O::reciprocal_clamp||a.op==O::reciprocal_zero;
        v=allocate(complex);if(v.reg.bank==Bank::Invalid)return false;
        auto x=values[a.a],y=operands(a.op)>1?values[a.b]:Value{},z=operands(a.op)>2?values[a.c]:Value{};
        auto A=ranges[a.a],B=operands(a.op)>1?ranges[a.b]:Bounds{},C=operands(a.op)>2?ranges[a.c]:Bounds{};bool ok=false;
        switch(a.op){
        case O::flush:range=A;ok=code.move(v.reg,v.lane,x);break;
        case O::abs:range=bounds(A.lo<=0&&A.hi>=0?0:std::min(std::abs(A.lo),std::abs(A.hi)),std::max(std::abs(A.lo),std::abs(A.hi)));
            ok=code.alu(VecOp::Add,v.reg,x,zero,false,true,v.lane);break;
        case O::neg:range=bounds(-A.hi,-A.lo);ok=code.alu(VecOp::Add,v.reg,x,zero,true,false,v.lane);break;
        case O::add:range=bounds(A.lo+B.lo,A.hi+B.hi);ok=code.alu(VecOp::Add,v.reg,x,y,false,false,v.lane);break;
        case O::sub:range=bounds(A.lo-B.hi,A.hi-B.lo);ok=code.alu(VecOp::Add,v.reg,y,x,true,false,v.lane);break;
        case O::mul:
            range=mul_bounds(A,B);
            if(a.a==a.b&&A.finite())range=bounds(A.lo<=0&&A.hi>=0?0.f:std::min(A.lo*A.lo,A.hi*A.hi),std::max(A.lo*A.lo,A.hi*A.hi));
            ok=code.alu(VecOp::Mul,v.reg,x,y,false,false,v.lane);break;
        case O::mul_prev_guard:
            // The exceptional Xenos sentinel is outside the native finite
            // range. Lower only when b is finite and c strictly positive.
            // Otherwise preserve the original shader's sentinel semantics.
            if(!packed_temps||!B.finite()||!C.finite()||C.lo<=0)return false;
            range=mul_bounds(A,B);ok=code.alu(VecOp::Mul,v.reg,x,y,false,false,v.lane);break;
        case O::max:range=bounds(std::max(A.lo,B.lo),std::max(A.hi,B.hi));ok=code.alu(VecOp::Max,v.reg,x,y,false,false,v.lane);break;
        case O::min:range=bounds(std::min(A.lo,B.lo),std::min(A.hi,B.hi));ok=code.alu(VecOp::Min,v.reg,x,y,false,false,v.lane);break;
        case O::fract:range=bounds(0,1);ok=code.alu(VecOp::Frac,v.reg,x,x,false,false,v.lane);break;
        case O::floor:range=bounds(std::floor(A.lo),std::floor(A.hi));
            ok=code.alu(VecOp::Frac,v.reg,x,x,false,false,v.lane)&&code.alu(VecOp::Add,v.reg,v,x,true,false,v.lane);break;
        case O::trunc:
            if(!packed_temps)return false;
            // For finite, nonnegative arguments trunc is floor. For
            // nonpositive values, evaluate -floor(-x). Mixed-sign operands
            // retain the exact fallback until a device-verified select tier.
            if(A.lo>=0){
                range=bounds(std::trunc(A.lo),std::trunc(A.hi));
                ok=code.alu(VecOp::Frac,v.reg,x,x,false,false,v.lane)&&
                    code.alu(VecOp::Add,v.reg,v,x,true,false,v.lane);
            }else if(A.hi<=0){
                const Reg stage{Bank::Temp,stage_pair};
                Value positive{stage,0,-1};
                range=bounds(std::trunc(A.lo),std::trunc(A.hi));
                ok=code.alu(VecOp::Add,stage,x,zero,true)&&
                    code.alu(VecOp::Frac,v.reg,positive,positive,false,false,v.lane)&&
                    code.alu(VecOp::Add,v.reg,positive,v,true,false,v.lane);
                // FRAC - abs(x) = -floor(abs(x)).
                // Above operation is v - positive, not positive - v.
            }else return false;
            break;
        case O::sat:range=bounds(std::clamp(A.lo,0.f,1.f),std::clamp(A.hi,0.f,1.f));
            ok=code.alu(VecOp::Max,v.reg,x,zero,false,false,v.lane)&&code.alu(VecOp::Min,v.reg,v,one,false,false,v.lane);break;
        case O::eq:case O::ne:case O::gt:case O::ge:{
            auto cmp=a.op==O::eq?u::CompareOp::Equal:a.op==O::ne?u::CompareOp::NotEqual:a.op==O::gt?u::CompareOp::Greater:u::CompareOp::GreaterEqual;
            range=bounds(0,1);ok=code.choose(v.reg,x,y,one,zero,cmp,v.lane);break;}
        case O::select_eq:case O::select_gt:case O::select_ge:{
            auto cmp=a.op==O::select_eq?u::CompareOp::Equal:a.op==O::select_gt?u::CompareOp::Greater:u::CompareOp::GreaterEqual;
            range=bounds(std::min(B.lo,C.lo),std::max(B.hi,C.hi));ok=code.choose(v.reg,x,zero,y,z,cmp,v.lane);break;}
        case O::rsqrt:case O::rsqrt_clamp:case O::rsqrt_zero:case O::sqrt:
        case O::exp2:case O::log2:case O::log_clamp:{
            const bool square_root=a.op==O::sqrt;
            const bool exp=a.op==O::exp2,log=a.op==O::log2||a.op==O::log_clamp;
            // Restrict the initial special-math tier to finite, positive
            // nonzero inputs. This is a range proof, not a clamp of guest
            // behavior. Exceptional NaN/Inf or zero-sensitive paths fall back.
            if(!A.finite()||(!exp&&A.lo<=0))return false;
            auto complex=exp?u::ComplexOp::Exp2:log?u::ComplexOp::Log2:u::ComplexOp::Rsqrt;
            if(exp)range=bounds(std::exp2(A.lo),std::exp2(A.hi));
            else if(log)range=bounds(std::log2(A.lo),std::log2(A.hi));
            else if(square_root)range=bounds(std::sqrt(A.lo),std::sqrt(A.hi));
            else range=bounds(1.f/std::sqrt(A.hi),1.f/std::sqrt(A.lo));
            if(!range.finite()||!code.move({Bank::Temp,stage_pair},0,x))return false;
            u::VcompF32Semantic op{};op.op=complex;op.dst=v.reg;op.src={Bank::Temp,stage_pair};op.exp2_base_dest_type=exp;
            ok=code.emit(op)&&(!square_root||code.alu(VecOp::Mul,v.reg,v,x));break;}
        case O::reciprocal:case O::reciprocal_clamp:case O::reciprocal_zero:{
            if(A.lo<=0&&A.hi>=0)return false;
            range=bounds(1.f/A.hi,1.f/A.lo);
            // VCOMP uses paired register numbering.
            if(!code.move({Bank::Temp,stage_pair},0,x))return false;
            u::VcompF32Semantic op{};op.op=u::ComplexOp::Reciprocal;op.dst=v.reg;op.src={Bank::Temp,stage_pair};
            ok=code.emit(op);break;}
        default:return false;
        }
        if(!ok||!range.finite())return false;
        uint16_t ids[]={a.a,a.b,a.c};for(unsigned k=0;k<operands(a.op);++k)release(ids[k]);return true;
    }
    bool fragment(unsigned read_count,NativeGraphPacket& packet){
        values.resize(graph.nodes.size());uses.resize(graph.nodes.size());ranges.resize(graph.nodes.size());
        for(auto n:graph.color)if(!mark(n))return false;
        zero=literal(0);one=literal(1);
        if(!code.start())return false;
        for(unsigned n=0;n<uses.size();++n)if(uses[n]&&!compile_node(n)){failed_node=int(n);return false;}
        // Accumulate all channels in reserved export pairs. Do not overwrite
        // query PA0 until every live sampled channel has been copied.
        for(unsigned lane=0;lane<4;++lane)if(!code.move({Bank::Temp,uint8_t(export_pair+lane/2)},lane%2,values[graph.color[lane]]))return false;
        u::VpckSemantic out{};out.dst={Bank::PrimaryAttribute,0};out.src1={Bank::Temp,export_pair};out.src2={Bank::Temp,export_pair+1};
        out.src_format=u::PackFormat::F32;out.dst_format=u::PackFormat::F16;out.dest_mask=15;out.no_schedule=false;
        if(!code.emit(out))return false;
        while(constants.size()%4)constants.push_back(0);
        const unsigned input_count=dependent?packet.varying_pairs:read_count;
        if(!input_count||input_count>native_graph_max_varying_pairs)return false;
        std::array<g::DependentSamplerDesc,4*native_graph_max_reads> samplers{};
        unsigned sa_size=unsigned(constants.size());
        if(dependent){
            const unsigned base=sa_size;
            if(base+2+4*read_count>128)return false;
            for(unsigned i=0;i<read_count;++i)
                for(unsigned j=0;j<4;++j)samplers[i*4+j]={uint16_t(i*4+j),uint16_t(2+i*4+j)};
            for(auto [where,q]:sample_fixups)code.words[where]|=uint64_t((base+2+4*q)/2)<<7;
            sa_size+=2+4*read_count;
        }
        // The descriptor pointer is relative to the word at interface+16.
        // The first descriptor begins at +20, crosses the 32-byte block,
        // and the final four bytes belong in the extension, not a record.
        uint8_t iface[32]={0,0,0,0,0,0,0,0,0,0,1,4,0,0,0,0,4};
        iface[12]=uint8_t(input_count);iface[14]=dependent?0:uint8_t(read_count);
        std::array<uint8_t,16*native_graph_max_varying_pairs> descriptors{};
        for(unsigned i=0;i<input_count;++i){
            auto* d=descriptors.data()+16*i;
            if(dependent){
                word(d,0x0c40000fu | (i<<12) | (i+1==input_count?0x02000000u:0));
                word(d+8,0x10);
            }else{
                word(d,uint32_t(0xf900|i));word(d+4,i);word(d+8,0xc0);word(d+12,0x30);
            }
        }
        std::memcpy(iface+20,descriptors.data(),12);
        std::array<uint8_t,16*(native_graph_max_varying_pairs-1)> records{};
        std::memcpy(records.data(),descriptors.data()+12,16*(input_count-1));
        uint8_t extension[8]{};
        std::memcpy(extension,descriptors.data()+16*input_count-4,4);
        std::array<uint16_t,16> queries{};
        std::array<std::string,native_graph_max_reads> names;
        std::array<g::ParameterDesc,native_graph_max_reads+1> params{};
        params[0]={"graphConstants",1,0,4,14,0,0,uint32_t(constants.size()/4),0};
        for(unsigned i=0;i<read_count;++i){
            queries[i]=0x0301;names[i]="graphTexture"+std::to_string(i);
            params[i+1]={names[i].c_str(),2,0,4,0,1,0,1,i};
        }
        const g::ParameterContainerDesc containers[]={{14,0,0,uint16_t(constants.size())},
            {19,0,uint16_t(constants.size()),uint16_t(sa_size-constants.size())}};
        g::ProgramImage im{};im.type=g::ProgramType::Fragment;im.minor_version=5;im.sdk_version=0x0300;
        im.program_flags=dependent?0x00181001:0x00180801;im.buffer_flags=0x10000000;
        for(unsigned i=0;i<read_count;++i)im.texunit_flags[i/8]|=uint32_t(dependent?2:1)<<(4*(i%8));
        im.primary_register_count=uint16_t(input_count*(dependent?2:4));im.secondary_register_count=uint16_t(sa_size);
        if(dependent)im.data_buffer_count=sa_size-unsigned(constants.size());
        im.temp_register_count=4*((high+1)/2);im.primary_phase_count=1;im.default_uniform_buffer_count=uint32_t(constants.size());
        im.compiler_version_raw=0x00033a90;im.interface_block=iface;im.interface_block_size=sizeof(iface);
        im.fragment_additional_inputs=uint8_t(input_count-1);im.fragment_input_components=dependent?2:4;
        if(input_count>1){im.fragment_additional_input_records=records.data();im.fragment_additional_input_records_size=16*(input_count-1);}
        im.fragment_interface_extension=extension;im.fragment_interface_extension_size=sizeof(extension);
        im.sampler_query_info=queries.data();im.sampler_query_info_count=16;
        im.primary_instructions=code.words.data();im.primary_instruction_count=code.words.size();
        im.containers=containers;im.container_count=dependent?2:1;im.parameters=params.data();im.parameter_count=read_count+1;
        if(dependent){im.dependent_samplers=samplers.data();im.dependent_sampler_count=read_count*4;packet.dependent_reads=unsigned(sample_fixups.size());}
        packet.constants=constants;packet.temp_pairs=2*((high+1)/2);
        return image(im,packet.ps);
    }
};
struct Affine {
    bool valid=false,constant=false;
    std::array<float,6> at{};
};
// General dependent tier: interpolate the original live inputs, then
// perform the complete scalar dataflow and texture reads on USSE.
std::optional<NativeGraphPacket> dependent_graph(const FragmentPlan& graph,
        const ProgrammableDraw& draw,const std::array<const ShaderVertex*,6>& verts,
        NativeGraphPacket packet,std::string* reason,bool fold_views){
    auto reject=[&](const char* why)->std::optional<NativeGraphPacket>{if(reason)*reason=why;return {};};
    packet.reads.clear();packet.uniform_reads=0;packet.varying_pairs=0;
    for(auto& v:packet.vertices)v.uv.fill(0);
    FragmentPlan folded=graph;
    std::vector<int> samples(graph.nodes.size(),-1),inputs(graph.nodes.size(),-1);
    std::vector<Bounds> input_ranges(graph.nodes.size());
    std::vector<std::optional<ShaderVec>> uniform_samples(graph.nodes.size());
    std::array<int,64> input_slots{};input_slots.fill(-1);unsigned lane_count=0,read_count=0;
    for(unsigned n=0;n<graph.nodes.size();++n){
        const auto a=graph.nodes[n];
        auto constant=[&](unsigned id){return id<n&&folded.nodes[id].op==O::literal;};
        auto fold=[&](float v){folded.nodes[n]={O::literal,0,0,0,v};};
        if(a.op==O::literal)continue;
        if(a.op==O::input){
            if(a.a>=64)return reject("dependent input bounds");
            std::array<float,6> values{};
            for(unsigned j=0;j<6;++j)values[j]=(draw.varying_mask&(1u<<(a.a/4)))?verts[j]->varying[a.a/4][a.a%4]:0.f;
            auto mm=std::minmax_element(values.begin(),values.end());
            if(!std::all_of(values.begin(),values.end(),[](float v){return std::isfinite(v)&&std::abs(v)<=1e6f;}))return reject("dependent input range");
            if(*mm.first==*mm.second){fold(values[0]);continue;}
            if(input_slots[a.a]<0){
                if(lane_count>=2*native_graph_max_varying_pairs)return reject("dependent varying limit");
                input_slots[a.a]=int(lane_count++);
                for(unsigned j=0;j<6;++j)packet.vertices[j].uv[input_slots[a.a]]=values[j];
            }
            inputs[n]=input_slots[a.a];input_ranges[n]=bounds(*mm.first,*mm.second);
            continue;
        }
        if(a.op==O::sample){
            if(a.a>=n||a.b>=n||a.c>=graph.fetches.size())return reject("dependent topology");
            const auto& f=graph.fetches[a.c];
            if(f.guard!=UINT16_MAX||f.slot>=32)return reject("dependent guarded query");
            const auto& t=draw.samplers[f.slot];
            if(!t.texture||!t.texture->width||!t.texture->height||t.texture->depth24||
                t.u>Address::mirror_once||t.v>Address::mirror_once)return reject("dependent sampler state");
            const auto mag=f.mag==3?t.filter:Filter(f.mag),min=f.min==3?t.min_filter.value_or(t.filter):Filter(f.min);
            if(mag>Filter::linear||min>Filter::linear)return reject("dependent filter");
            if(constant(a.a)&&constant(a.b)){
                uniform_samples[n]=native_graph_uniform_sample(draw,f,folded.nodes[a.a].value,folded.nodes[a.b].value);
                ++packet.uniform_reads;continue;
            }
            NativeGraphRead read{t.texture,mag==Filter::linear||min==Filter::linear?Filter::linear:Filter::point,t.u,t.v};
            bind_channel_view(read,fold_views);
            auto it=std::find_if(packet.reads.begin(),packet.reads.end(),[&](const NativeGraphRead& r){
                return r.texture==read.texture&&r.filter==read.filter&&r.u==read.u&&r.v==read.v;});
            unsigned q=unsigned(it-packet.reads.begin());
            if(it==packet.reads.end()){
                if(q>=native_graph_max_reads)return reject("dependent sampler limit");
                packet.reads.push_back(read);
            }
            samples[n]=int(q);++read_count;continue;
        }
        if(a.op==O::sample_lane){
            if(a.a>=n||a.b>=4)return reject("dependent sample lane");
            if(uniform_samples[a.a])fold((*uniform_samples[a.a])[a.b]);
            continue;
        }
        if(a.op==O::kill_if)return reject("dependent discard");
        const uint16_t ids[]={a.a,a.b,a.c};bool all=true;
        for(unsigned k=0;k<operands(a.op);++k){if(ids[k]>=n)return reject("dependent topology");all&=constant(ids[k]);}
        if(all){
            float args[3]{};for(unsigned k=0;k<operands(a.op);++k)args[k]=folded.nodes[ids[k]].value;
            fold(evaluate_fragment_scalar(a.op,args[0],args[1],args[2]));
        }
    }
    if(packet.reads.empty()||read_count+packet.uniform_reads!=graph.fetches.size())return reject("dependent query mapping");
    packet.varying_pairs=(lane_count+1)/2;
    if(!packet.varying_pairs)return reject("dependent varying empty");
    Compiler compiler{folded,samples};compiler.reads=&packet.reads;compiler.packed_temps=packet.packed_temps;
    compiler.dependent=&packet;compiler.input_index=&inputs;compiler.input_bounds=&input_ranges;
    if(!compiler.fragment(unsigned(packet.reads.size()),packet)){
        if(reason){
            *reason="dependent GXP/ALU/range/register limit";
            if(compiler.failed_node>=0)*reason+=" op="+std::to_string(unsigned(folded.nodes[compiler.failed_node].op));
        }
        return {};
    }
    if(!vertex_gxp(packet.varying_pairs,packet.vs))return reject("dependent vertex GXP");
    return packet;
}
}
std::optional<NativeGraphPacket> compile_native_graph_plan(const Frame& frame,const Draw& d,const FragmentPlan& graph,
    uint32_t w,uint32_t h,std::string* reason,bool fold_views,bool packed_temps){
    auto reject=[&](const char* s)->std::optional<NativeGraphPacket>{if(reason)*reason=s;return {};};
    if(!d.programmable||!d.programmable->pixel||d.count!=6||d.color_mask!=15||d.alpha_test||
       native_needs_depth(d)||d.cull!=Cull::none||effective_blend_word(d)!=0x00010001||
       graph.may_discard||graph.color_mask!=15||graph.fetches.empty()||graph.fetches.size()>native_graph_max_reads||
       graph.nodes.empty()||graph.nodes.size()>2048||uint64_t(d.first)+d.count>frame.indices.size())
        return reject("coverage/state/query count");
    const auto& p=*d.programmable;
    const auto sc=d.scissor.value_or(Scissor{0,0,w,h});
    if(sc.left||sc.top||sc.right!=w||sc.bottom!=h)return reject("partial scissor");
    NativeGraphPacket packet;packet.packed_temps=packed_temps;packet.width=w;packet.height=h;packet.viewport=d.viewport.value_or(default_viewport(w,h));
    Frame coverage;Draw c=d;c.programmable.reset();c.material=Material::color;c.transform=identity;c.first=0;
    c.depth_clamp=false;c.clip_position=false;c.float_color=false;coverage.draws.push_back(c);
    std::array<const ShaderVertex*,6> verts{};
    float common_w=0;
    for(unsigned i=0;i<6;++i){
        auto ix=frame.indices[d.first+i];if(ix<p.first_vertex||size_t(ix-p.first_vertex)>=p.vertices.size())return reject("vertex bounds");
        const auto& v=p.vertices[ix-p.first_vertex];verts[i]=&v;const auto& q=v.position;
        if(!std::isfinite(q[3])||q[3]<1e-5f||q[2]<0||q[2]>q[3])return reject("invalid clip position");
        if(!i)common_w=q[3];else packet.perspective|=q[3]!=common_w;
        packet.vertices[i].position=q;
        coverage.vertices.emplace_back(q[0]/q[3],q[1]/q[3],q[2]/q[3],0xffffffff,0,0);
        coverage.indices.push_back(uint16_t(i));
    }
    if(!fully_overwrites_target(coverage,w,h))return reject("not full target");
    std::vector<Affine> coords(graph.nodes.size());std::vector<int> sample_index(graph.nodes.size(),-1);
    std::vector<std::optional<ShaderVec>> uniform_samples(graph.nodes.size());
    FragmentPlan folded=graph;
    for(unsigned n=0;n<graph.nodes.size();++n){
        const auto& a=graph.nodes[n];auto& r=coords[n];
        if(a.op==O::literal){r.valid=r.constant=true;r.at.fill(a.value);}
        else if(a.op==O::input){
            if(a.a>=64)return reject("input bounds");
            r.valid=true;for(unsigned j=0;j<6;++j)r.at[j]=(p.varying_mask&(1u<<(a.a/4)))?verts[j]->varying[a.a/4][a.a%4]:0.f;
            r.constant=std::all_of(r.at.begin(),r.at.end(),[&](float x){return x==r.at[0];});
        }else if(a.op==O::sample){
            if(a.a>=n||a.b>=n||a.c>=graph.fetches.size())return reject("query topology");
            if(!coords[a.a].valid||!coords[a.b].valid)
                return dependent_graph(graph,p,verts,std::move(packet),reason,fold_views);
            const auto& f=graph.fetches[a.c];if(f.slot>=32||f.guard!=UINT16_MAX)return reject("guarded query");
            const auto& s=p.samplers[f.slot];if(!s.texture||!s.texture->width||!s.texture->height||s.texture->depth24||
                s.u>Address::mirror_once||s.v>Address::mirror_once)return reject("sampler state");
            auto mag=f.mag==3?s.filter:Filter(f.mag),min=f.min==3?s.min_filter.value_or(s.filter):Filter(f.min);
            if(mag>Filter::linear||min>Filter::linear)return reject("filter mode");
            // A draw-uniform lookup can be evaluated exactly once using the
            // reference sampler. Dependent coordinates then become affine
            // without requiring a GPU dependent SMP instruction.
            if(coords[a.a].constant&&coords[a.b].constant){
                uniform_samples[n]=native_graph_uniform_sample(p,f,coords[a.a].at[0],coords[a.b].at[0]);
                ++packet.uniform_reads;continue;
            }
            unsigned q=unsigned(packet.reads.size());if(q>=native_graph_max_varying_pairs)return dependent_graph(graph,p,verts,std::move(packet),reason,fold_views);
            sample_index[n]=int(q);packet.reads.push_back({s.texture,mag==Filter::linear||min==Filter::linear?Filter::linear:Filter::point,s.u,s.v});
            bind_channel_view(packet.reads.back(),fold_views);
            for(unsigned j=0;j<6;++j){
                float u=coords[a.a].at[j],v=coords[a.b].at[j];
                if(f.unnormalized){u/=s.texture->width;v/=s.texture->height;}
                u+=f.ox/s.texture->width;v+=f.oy/s.texture->height;
                if(!std::isfinite(u)||!std::isfinite(v)||std::abs(u)>4096||std::abs(v)>4096)return reject("coordinate range");
                packet.vertices[j].uv[q*2]=u;packet.vertices[j].uv[q*2+1]=v;
            }
        }else if(a.op==O::sample_lane){
            if(a.a>=n||a.b>=4)return reject("sample lane bounds");
            if(uniform_samples[a.a]){r.valid=r.constant=true;r.at.fill((*uniform_samples[a.a])[a.b]);}
        }else if(a.op!=O::kill_if){
            const uint16_t ids[]={a.a,a.b,a.c};bool all_constant=true;
            for(unsigned k=0;k<operands(a.op);++k)
                all_constant&=ids[k]<n&&coords[ids[k]].valid&&coords[ids[k]].constant;
            if(all_constant){
                float args[3]{};for(unsigned k=0;k<operands(a.op);++k)args[k]=coords[ids[k]].at[0];
                auto x=evaluate_fragment_scalar(a.op,args[0],args[1],args[2]);
                r.valid=r.constant=true;r.at.fill(x);
            }else if(a.op==O::flush||a.op==O::neg||a.op==O::add||a.op==O::sub||a.op==O::mul){
            if(a.a>=n)continue;
            auto A=coords[a.a];auto B=a.b<n?coords[a.b]:Affine{};
            if(!A.valid)continue;
            if(a.op==O::flush||a.op==O::neg){r=A;if(a.op==O::neg)for(auto& x:r.at)x=-x;}
            else if(B.valid&&(a.op!=O::mul||A.constant||B.constant)){
                r.valid=true;r.constant=A.constant&&B.constant;
                for(unsigned j=0;j<6;++j)r.at[j]=a.op==O::add?A.at[j]+B.at[j]:a.op==O::sub?A.at[j]-B.at[j]:A.at[j]*B.at[j];
            }
            }
        }
        if(r.valid&&!std::all_of(r.at.begin(),r.at.end(),[](float x){return std::isfinite(x)&&std::abs(x)<=1e6f;}))r.valid=false;
        if(r.valid&&r.constant)folded.nodes[n]={O::literal,0,0,0,r.at[0]};
    }
    if(packet.reads.empty()||packet.reads.size()+packet.uniform_reads!=graph.fetches.size())return reject("query mapping");
    packet.varying_pairs=unsigned(packet.reads.size());
    Compiler compiler{folded,sample_index};compiler.reads=&packet.reads;compiler.packed_temps=packet.packed_temps;
    if(!compiler.fragment(unsigned(packet.reads.size()),packet))return dependent_graph(graph,p,verts,std::move(packet),reason,fold_views);
    if(!vertex_gxp(unsigned(packet.reads.size()),packet.vs))return reject("vertex GXP encoding");
    return packet;
}
std::optional<NativeGraphPacket> compile_native_graph(const Frame& frame,const Draw& d,uint32_t w,uint32_t h,std::string* reason,bool fold_views,bool packed_temps){
    if(!d.programmable)return {};
    auto graph=prepare_draw_fragment(*d.programmable,false);
    if(!graph){if(reason)*reason="IR unavailable";return {};}
    return compile_native_graph_plan(frame,d,*graph,w,h,reason,fold_views,packed_temps);
}
std::optional<NativeGraphPacket> NativeGraphCache::compile(const Frame& frame,const Draw& d,
    uint32_t w,uint32_t h,std::string* reason,bool fold_views,bool packed_temps){
    // The coverage gate is also a cache gate; malformed/large draws must
    // use the original transactional compiler instead of allocating keys.
    if(!d.programmable||!d.programmable->pixel||d.programmable->vertices.empty()||
       d.programmable->vertices.size()>16||d.count!=6||d.color_mask!=15||d.alpha_test||
       native_needs_depth(d)||d.cull!=Cull::none||effective_blend_word(d)!=0x00010001||
       uint64_t(d.first)+d.count>frame.indices.size()){
        ++stats_.bypasses;return compile_native_graph(frame,d,w,h,reason,fold_views,packed_temps);
    }
    const auto& p=*d.programmable;
    auto& key=scratch_;key.clear();
    auto add=[&](const void* data,size_t bytes){
        const auto start=key.size();key.resize(start+(bytes+3)/4);
        std::memcpy(key.data()+start,data,bytes);
    };
    auto scalar=[&](uint32_t x){key.push_back(x);};
    scalar(w);scalar(h);scalar(fold_views);scalar(packed_temps);scalar(p.varying_mask);scalar(p.vertices.size());
    scalar(d.viewport.has_value());scalar(d.scissor.has_value());
    if(d.viewport)add(&*d.viewport,sizeof(Viewport));
    if(d.scissor){scalar(d.scissor->left);scalar(d.scissor->top);scalar(d.scissor->right);scalar(d.scissor->bottom);}
    for(unsigned i=0;i<6;++i)scalar(uint32_t(frame.indices[d.first+i])-p.first_vertex);
    if(p.pixel->static_uniform_dependencies){
        for(unsigned i=0;i<p.pixel->fragment_constants.size();++i)if(p.pixel->fragment_constants[i])
            add(p.uniforms.values[i].data(),sizeof(ShaderVec));
        for(unsigned i=0;i<p.pixel->fragment_booleans.size();++i)if(p.pixel->fragment_booleans[i])
            scalar(p.uniforms.booleans[i]&p.pixel->fragment_booleans[i]);
    }else{
        add(p.uniforms.values.data(),sizeof(p.uniforms.values));
        add(p.uniforms.booleans.data(),sizeof(p.uniforms.booleans));
    }
    for(const auto& v:p.vertices){add(v.position.data(),sizeof(v.position));add(v.varying.data(),sizeof(v.varying));}
    // The dependent compiler can merge identical texture+sampler queries.
    // Encode the equivalence classes, never resource IDs or pixel bytes.
    std::array<const Texture*,32> identities{};
    for(unsigned i=0;i<32;++i){
        if(!(p.pixel->texture_mask&(1u<<i)))continue;
        const auto& s=p.samplers[i];const auto* t=s.texture.get();
        scalar(i);scalar(t!=nullptr);
        if(!t)continue;
        unsigned id=0;for(;id<i&&identities[id]!=t;++id){}
        identities[i]=t;
        scalar(id);scalar(t->width);scalar(t->height);scalar(t->depth24);
        NativeGraphRead read{s.texture};bind_channel_view(read,fold_views);scalar(read.shader_swizzle);
        scalar(unsigned(s.filter));scalar(unsigned(s.u));scalar(unsigned(s.v));
        scalar(s.min_filter?unsigned(*s.min_filter)+1:0);scalar(s.border);
    }
    for(auto it=entries_.begin();it!=entries_.end();++it){
        if(it->shader!=p.pixel||it->key!=key)continue;
        auto packet=it->packet;
        for(unsigned i=0;i<packet.reads.size();++i){
            packet.reads[i].texture=p.samplers[it->slots[i]].texture;
            bind_channel_view(packet.reads[i],fold_views);
        }
        entries_.splice(entries_.begin(),entries_,it);
        ++stats_.hits;return packet;
    }
    ++stats_.misses;
    auto packet=compile_native_graph(frame,d,w,h,reason,fold_views,packed_temps);
    if(!packet||packet->uniform_reads)return packet;
    Entry e;e.shader=p.pixel;e.key=key;e.packet=*packet;
    for(unsigned i=0;i<packet->reads.size();++i){
        const auto& r=packet->reads[i];
        unsigned slot=0;while(slot<32&&(!(p.pixel->texture_mask&(1u<<slot))||p.samplers[slot].texture!=r.texture))++slot;
        if(slot==32)return packet;
        e.slots[i]=uint8_t(slot);e.packet.reads[i].texture.reset();e.packet.reads[i].source.reset();
    }
    entries_.push_front(std::move(e));++stats_.stores;
    if(entries_.size()>capacity){entries_.pop_back();++stats_.evictions;}
    return packet;
}
std::optional<NativeGraphChallenge> native_graph_challenge(const Frame& source,const Draw& d,
        const NativeGraphPacket& original,unsigned variant){
    // CPU-folded texture queries depend on the real image. Never certify
    // a different constant specialization using a synthetic input.
    if(!d.programmable||!d.programmable->pixel||original.uniform_reads||original.reads.empty())return {};
    auto p=std::make_shared<ProgrammableDraw>(*d.programmable);
    struct Replacement {std::shared_ptr<const Texture> real,synthetic;};
    std::vector<Replacement> replaced;
    size_t bytes=0;
    for(unsigned j=0;j<32;++j)if(p->pixel->texture_mask&(1u<<j)){
        auto& texture=p->samplers[j].texture;
        if(!texture||texture->depth24||!bounded_surface(texture->width,texture->height))return {};
        auto it=std::find_if(replaced.begin(),replaced.end(),[&](const auto& r){return r.real==texture;});
        if(it!=replaced.end()){texture=it->synthetic;continue;}
        const auto w=texture->width,h=texture->height;
        const size_t count=size_t(w)*h;
        if(replaced.size()>=2||bytes+count*4>4*1024*1024)return {};
        RenderPixels pixels(count);
        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){
            auto gx=(x*191u)/w,gy=(y*173u)/h;
            unsigned r,g,b,a;
            if(variant&1){r=32+(gx*3+gy)%177;g=24+(gy*2+gx)%191;b=48+(gx+gy*3)%159;a=144+(gx+gy)%112;}
            else {r=24+gx;g=32+gy;b=36+(gx+gy)/2;a=192+(gx^gy)%64;}
            pixels[size_t(y)*w+x]=r|(g<<8)|(b<<16)|(a<<24);
        }
        std::shared_ptr<const Texture> synthetic=std::make_shared<const Texture>(w,h,std::move(pixels));
        auto read=std::find_if(original.reads.begin(),original.reads.end(),[&](const auto& r){return r.texture==texture&&r.shader_swizzle!=0x688;});
        if(read!=original.reads.end())synthetic=channel_texture_view(synthetic,read->shader_swizzle);
        replaced.push_back({texture,synthetic});texture=std::move(synthetic);bytes+=count*4;
    }
    Draw draw=d;draw.programmable=std::move(p);
    auto candidate=compile_native_graph(source,draw,original.width,original.height,nullptr,std::any_of(original.reads.begin(),original.reads.end(),[](const auto& r){return r.shader_swizzle!=0x688;}),original.packed_temps);
    if(!candidate||candidate->vs!=original.vs||candidate->ps!=original.ps||
       candidate->constants!=original.constants||candidate->uniform_reads!=original.uniform_reads||
       candidate->dependent_reads!=original.dependent_reads||candidate->varying_pairs!=original.varying_pairs||
       candidate->perspective!=original.perspective||!(candidate->viewport==original.viewport)||
       candidate->reads.size()!=original.reads.size())return {};
    for(unsigned j=0;j<6;++j)if(candidate->vertices[j].position!=original.vertices[j].position||
        candidate->vertices[j].uv!=original.vertices[j].uv)return {};
    for(size_t j=0;j<original.reads.size();++j){
        const auto& a=original.reads[j];const auto& b=candidate->reads[j];
        auto it=std::find_if(replaced.begin(),replaced.end(),[&](const auto& r){return r.real==a.texture;});
        if(it==replaced.end()||it->synthetic!=b.texture||a.filter!=b.filter||a.u!=b.u||a.v!=b.v||a.shader_swizzle!=b.shader_swizzle)return {};
    }
    auto oracle=native_graph_oracle(source,draw,original.width,original.height);
    if(oracle.size()<16||std::all_of(oracle.begin(),oracle.end(),[&](const auto& p){return p.rgba==oracle.front().rgba;}))return {};
    return NativeGraphChallenge{std::move(*candidate),std::move(oracle)};
}
}
