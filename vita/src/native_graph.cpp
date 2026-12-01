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
struct Value {Reg reg{};uint8_t lane=0;int temporary=-1;};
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
        if(!move({Bank::Temp,48},0,a)||!move({Bank::Temp,49},0,b))return false;
        u::VtstF32Semantic t{};t.lhs={Bank::Temp,48};t.rhs={Bank::Temp,49};t.op=cmp;return emit(t);
    }
    bool choose(Reg dst,Value a,Value b,Value yes,Value no,u::CompareOp cmp){
        return compare(a,b,cmp)&&move(dst,0,no)&&move(dst,0,yes,Pred::P0);
    }
};
bool image(const g::ProgramImage& im,std::vector<uint8_t>& bytes){
    auto size=g::required_size(im);if(!size||size>65536)return false;
    bytes.resize(size);return g::write_program(im,bytes.data(),bytes.size());
}
void word(uint8_t* dst,uint32_t v){for(unsigned i=0;i<4;++i)dst[i]=uint8_t(v>>(8*i));}
bool vertex_gxp(unsigned n,std::vector<uint8_t>& out){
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
    uint8_t iface[32]{};word(iface,(1u<<regs)-1);word(iface+16,0x1000);
    uint32_t coords=0;for(unsigned j=0;j<n;++j)coords|=1u<<(3*j);word(iface+20,coords);
    std::array<std::string,native_graph_max_reads> names;
    std::array<g::ParameterDesc,native_graph_max_reads+1> params{};
    params[0]={"graphPosition",0,0,4,0,11,0,1,0};
    for(unsigned j=0;j<n;++j){names[j]="graphUV"+std::to_string(j);params[j+1]={names[j].c_str(),0,0,2,0,14,uint8_t(j),1,4+2*j};}
    g::ProgramImage im{};im.type=g::ProgramType::Vertex;im.sdk_version=0x0165;
    im.program_flags=0x00090000;im.primary_register_count=uint16_t(regs);im.compiler_version_raw=0x0002df30;
    im.vertex_primary_padding_word=true;im.interface_block=iface;im.interface_block_size=sizeof(iface);
    im.primary_instructions=c.words.data();im.primary_instruction_count=c.words.size();
    im.parameters=params.data();im.parameter_count=n+1;
    return image(im,out);
}
struct Compiler {
    const FragmentPlan& graph;
    const std::vector<int>& sample_index;
    Code code;
    Compiler(const FragmentPlan& g,const std::vector<int>& s):graph(g),sample_index(s){}
    std::vector<float> constants;
    std::vector<Value> values;
    std::vector<Bounds> ranges;
    std::vector<unsigned> uses;
    std::array<bool,48> used{};
    unsigned high=0;
    Value zero{},one{};
    Value literal(float v){
        if(!std::isfinite(v)||std::abs(v)>1e6f)return {};
        auto it=std::find(constants.begin(),constants.end(),v);
        unsigned i=unsigned(it-constants.begin());
        if(it==constants.end()){if(constants.size()>=96)return {};constants.push_back(v);}
        return {{Bank::SecondaryAttribute,uint8_t(i/2)},uint8_t(i%2),-1};
    }
    Value allocate(){
        auto it=std::find(used.begin(),used.end(),false);if(it==used.end())return {};
        auto i=unsigned(it-used.begin());*it=true;high=std::max(high,i+1);
        return {{Bank::Temp,uint8_t(i)},0,int(i)};
    }
    void release(uint16_t n){
        if(!uses[n]||--uses[n])return;
        if(values[n].temporary>=0)used[unsigned(values[n].temporary)]=false;
    }
    bool mark(uint16_t n){
        if(n>=graph.nodes.size())return false;
        if(uses[n]++)return true;
        const auto& a=graph.nodes[n];
        if(a.op==O::sample_lane)return a.a<n&&a.b<4&&sample_index[a.a]>=0;
        if(a.op==O::literal)return true;
        if(a.op==O::input||a.op==O::sample||a.op==O::kill_if)return false;
        const uint16_t ids[]={a.a,a.b,a.c};
        for(unsigned k=0;k<operands(a.op);++k)if(ids[k]>=n||!mark(ids[k]))return false;
        return true;
    }
    bool compile_node(unsigned n){
        auto a=graph.nodes[n];
        auto& v=values[n];auto& range=ranges[n];
        if(a.op==O::literal){v=literal(a.value);range=bounds(a.value,a.value);return v.reg.bank!=Bank::Invalid;}
        if(a.op==O::sample_lane){
            unsigned id=unsigned(sample_index[a.a]);v={{Bank::PrimaryAttribute,uint8_t(2*id+a.b/2)},uint8_t(a.b%2),-1};
            range=bounds(0,1);return true;
        }
        v=allocate();if(v.reg.bank==Bank::Invalid)return false;
        auto x=values[a.a],y=operands(a.op)>1?values[a.b]:Value{},z=operands(a.op)>2?values[a.c]:Value{};
        auto A=ranges[a.a],B=operands(a.op)>1?ranges[a.b]:Bounds{},C=operands(a.op)>2?ranges[a.c]:Bounds{};bool ok=false;
        switch(a.op){
        case O::flush:range=A;ok=code.move(v.reg,0,x);break;
        case O::abs:range=bounds(A.lo<=0&&A.hi>=0?0:std::min(std::abs(A.lo),std::abs(A.hi)),std::max(std::abs(A.lo),std::abs(A.hi)));
            ok=code.alu(VecOp::Add,v.reg,x,zero,false,true);break;
        case O::neg:range=bounds(-A.hi,-A.lo);ok=code.alu(VecOp::Add,v.reg,x,zero,true);break;
        case O::add:range=bounds(A.lo+B.lo,A.hi+B.hi);ok=code.alu(VecOp::Add,v.reg,x,y);break;
        case O::sub:range=bounds(A.lo-B.hi,A.hi-B.lo);ok=code.alu(VecOp::Add,v.reg,y,x,true);break;
        case O::mul:range=mul_bounds(A,B);ok=code.alu(VecOp::Mul,v.reg,x,y);break;
        case O::max:range=bounds(std::max(A.lo,B.lo),std::max(A.hi,B.hi));ok=code.alu(VecOp::Max,v.reg,x,y);break;
        case O::min:range=bounds(std::min(A.lo,B.lo),std::min(A.hi,B.hi));ok=code.alu(VecOp::Min,v.reg,x,y);break;
        case O::sat:range=bounds(std::clamp(A.lo,0.f,1.f),std::clamp(A.hi,0.f,1.f));
            ok=code.alu(VecOp::Max,v.reg,x,zero)&&code.alu(VecOp::Min,v.reg,v,one);break;
        case O::eq:case O::ne:case O::gt:case O::ge:{
            auto cmp=a.op==O::eq?u::CompareOp::Equal:a.op==O::ne?u::CompareOp::NotEqual:a.op==O::gt?u::CompareOp::Greater:u::CompareOp::GreaterEqual;
            range=bounds(0,1);ok=code.choose(v.reg,x,y,one,zero,cmp);break;}
        case O::select_eq:case O::select_gt:case O::select_ge:{
            auto cmp=a.op==O::select_eq?u::CompareOp::Equal:a.op==O::select_gt?u::CompareOp::Greater:u::CompareOp::GreaterEqual;
            range=bounds(std::min(B.lo,C.lo),std::max(B.hi,C.hi));ok=code.choose(v.reg,x,zero,y,z,cmp);break;}
        case O::reciprocal:case O::reciprocal_clamp:case O::reciprocal_zero:{
            if(A.lo<=0&&A.hi>=0)return false;
            range=bounds(1.f/A.hi,1.f/A.lo);
            // VCOMP uses paired register numbering.
            if(!code.move({Bank::Temp,48},0,x))return false;
            u::VcompF32Semantic op{};op.op=u::ComplexOp::Reciprocal;op.dst=v.reg;op.src={Bank::Temp,48};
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
        for(unsigned n=0;n<uses.size();++n)if(uses[n]&&!compile_node(n))return false;
        // Accumulate all channels in reserved TEMP50/51. Do not overwrite
        // query PA0 until every live sampled channel has been copied.
        for(unsigned lane=0;lane<4;++lane)if(!code.move({Bank::Temp,uint8_t(50+lane/2)},lane%2,values[graph.color[lane]]))return false;
        u::VpckSemantic out{};out.dst={Bank::PrimaryAttribute,0};out.src1={Bank::Temp,50};out.src2={Bank::Temp,51};
        out.src_format=u::PackFormat::F32;out.dst_format=u::PackFormat::F16;out.dest_mask=15;out.no_schedule=false;
        if(!code.emit(out))return false;
        while(constants.size()%4)constants.push_back(0);
        uint8_t iface[32]={0,0,0,0,0,0,0,0,0,0,1,4,0,0,0,0,4,0,0,0,0,0xf9,0,0,0,0,0,0,0xc0,0,0,0};
        iface[12]=iface[14]=uint8_t(read_count);
        std::array<uint8_t,16*(native_graph_max_reads-1)> records{};
        std::array<uint16_t,16> queries{};
        std::array<std::string,native_graph_max_reads> names;
        std::array<g::ParameterDesc,native_graph_max_reads+1> params{};
        params[0]={"graphConstants",1,0,4,14,0,0,uint32_t(constants.size()/4),0};
        for(unsigned i=0;i<read_count;++i){
            if(i){auto* a=records.data()+16*(i-1);word(a,uint32_t(0xf900|i));word(a+4,i);word(a+12,0xc0u);}
            queries[i]=0x0301;names[i]="graphTexture"+std::to_string(i);
            params[i+1]={names[i].c_str(),2,0,4,0,1,0,1,i};
        }
        const uint8_t extension[8]={0x30};
        const g::ParameterContainerDesc container{14,0,0,uint16_t(constants.size())};
        g::ProgramImage im{};im.type=g::ProgramType::Fragment;im.minor_version=5;im.sdk_version=0x0300;
        im.program_flags=0x00180801;im.buffer_flags=0x10000000;
        for(unsigned i=0;i<read_count;++i)im.texunit_flags[i/8]|=1u<<(4*(i%8));
        im.primary_register_count=uint16_t(read_count*4);im.secondary_register_count=uint16_t(constants.size());
        im.temp_register_count=104;im.primary_phase_count=1;im.default_uniform_buffer_count=uint32_t(constants.size());
        im.compiler_version_raw=0x00033a90;im.interface_block=iface;im.interface_block_size=sizeof(iface);
        im.fragment_additional_inputs=uint8_t(read_count-1);im.fragment_input_components=4;
        if(read_count>1){im.fragment_additional_input_records=records.data();im.fragment_additional_input_records_size=16*(read_count-1);}
        im.fragment_interface_extension=extension;im.fragment_interface_extension_size=sizeof(extension);
        im.sampler_query_info=queries.data();im.sampler_query_info_count=16;
        im.primary_instructions=code.words.data();im.primary_instruction_count=code.words.size();
        im.containers=&container;im.container_count=1;im.parameters=params.data();im.parameter_count=read_count+1;
        packet.constants=constants;packet.temp_pairs=high;
        return image(im,packet.ps);
    }
};
struct Affine {
    bool valid=false,constant=false;
    std::array<float,6> at{};
};
}
std::optional<NativeGraphPacket> compile_native_graph_plan(const Frame& frame,const Draw& d,const FragmentPlan& graph,
    uint32_t w,uint32_t h,std::string* reason){
    auto reject=[&](const char* s)->std::optional<NativeGraphPacket>{if(reason)*reason=s;return {};};
    if(!d.programmable||!d.programmable->pixel||d.count!=6||d.color_mask!=15||d.alpha_test||
       native_needs_depth(d)||d.cull!=Cull::none||effective_blend_word(d)!=0x00010001||
       graph.may_discard||graph.color_mask!=15||graph.fetches.empty()||graph.fetches.size()>native_graph_max_reads||
       graph.nodes.empty()||graph.nodes.size()>2048||uint64_t(d.first)+d.count>frame.indices.size())
        return reject("coverage/state/query count");
    const auto& p=*d.programmable;
    const auto sc=d.scissor.value_or(Scissor{0,0,w,h});
    if(sc.left||sc.top||sc.right!=w||sc.bottom!=h)return reject("partial scissor");
    NativeGraphPacket packet;packet.width=w;packet.height=h;packet.viewport=d.viewport.value_or(default_viewport(w,h));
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
            if(a.a>=n||a.b>=n||a.c>=graph.fetches.size()||!coords[a.a].valid||!coords[a.b].valid)
                return reject("dependent/nonaffine coordinate");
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
            unsigned q=unsigned(packet.reads.size());if(q>=native_graph_max_reads)return reject("query count");
            sample_index[n]=int(q);packet.reads.push_back({s.texture,mag==Filter::linear||min==Filter::linear?Filter::linear:Filter::point,s.u,s.v});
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
    Compiler compiler{folded,sample_index};
    if(!compiler.fragment(unsigned(packet.reads.size()),packet))return reject("native ALU/range/register limit");
    if(!vertex_gxp(unsigned(packet.reads.size()),packet.vs))return reject("vertex GXP encoding");
    return packet;
}
std::optional<NativeGraphPacket> compile_native_graph(const Frame& frame,const Draw& d,uint32_t w,uint32_t h,std::string* reason){
    if(!d.programmable)return {};
    auto graph=prepare_draw_fragment(*d.programmable,false);
    if(!graph){if(reason)*reason="IR unavailable";return {};}
    return compile_native_graph_plan(frame,d,*graph,w,h,reason);
}
}
