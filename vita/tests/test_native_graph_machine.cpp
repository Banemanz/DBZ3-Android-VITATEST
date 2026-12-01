// Differential test of the actual emitted GXP instructions, not a duplicate
// evaluation of compiler IR. No SDK/GPU is required for this test.
#include "vita_recomp/native_graph.hpp"
#include "gxp/gxp_reader.hpp"
#include "usse/usse.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace vita_recomp::render;
namespace u=vsc::usse;
using O=FragmentPlan::Op;
using Bank=u::RegisterBank;
using Reg=u::RegisterRef;
using Samples=std::array<ShaderVec,native_graph_max_reads>;
namespace {
void require(bool b,const char* msg){if(!b)throw std::runtime_error(msg);}
struct Machine {
    std::array<float,128> pa{},sa{},temp{};
    bool predicate=false;
    const std::array<float,128>& readbank(Bank b)const{
        if(b==Bank::Temp)return temp;
        if(b==Bank::PrimaryAttribute)return pa;
        if(b==Bank::SecondaryAttribute)return sa;
        throw std::runtime_error("unexpected native source bank");
    }
    std::array<float,128>& writebank(Bank b){
        if(b==Bank::Temp)return temp;
        if(b==Bank::PrimaryAttribute)return pa;
        throw std::runtime_error("unexpected native destination bank");
    }
    float get(Reg r,unsigned channel)const{
        if(channel>=4){constexpr float c[]={0,1,2,.5f};return c[channel-4];}
        return readbank(r.bank).at(2*r.num+channel);
    }
    void set(Reg r,unsigned c,float x){writebank(r.bank).at(2*r.num+c)=x;}
    bool enabled(u::Predicate p)const{
        if(p==u::Predicate::Always)return true;
        if(p==u::Predicate::P0)return predicate;
        if(p==u::Predicate::NotP0)return !predicate;
        throw std::runtime_error("unexpected native predicate");
    }
    ShaderVec run(const NativeGraphPacket& p,const Samples& samples){
        for(unsigned n=0;n<p.reads.size();++n)std::copy(samples[n].begin(),samples[n].end(),pa.begin()+4*n);
        std::copy(p.constants.begin(),p.constants.end(),sa.begin());
        vsc::gxp::ProgramView view(p.ps.data(),p.ps.size());require(view.valid(),"GXP structure");
        const auto words=view.primary_program();
        for(size_t i=0;i<words.size;i+=8){
            uint64_t w;std::memcpy(&w,words.data+i,8);
            if(u::classify_control(w)==u::ControlClass::Phase||u::classify_control(w)==u::ControlClass::Nop)continue;
            u::VmovSemantic mov{};
            if(u::decode_vmov_semantic(w,&mov)){
                if(!enabled(mov.predicate))continue;
                ShaderVec v{};for(unsigned k=0;k<4;++k)v[k]=get(mov.src,mov.swizzle<4?mov.swizzle:k);
                for(unsigned k=0;k<4;++k)if(mov.dest_mask&(1u<<k))set(mov.dst,k,v[k]);
                continue;
            }
            u::V32NmadSemantic alu{};
            if(u::decode_v32nmad_semantic(w,&alu)){
                if(!enabled(alu.predicate))continue;
                ShaderVec v{};
                for(unsigned k=0;k<4;++k){
                    float a=get(alu.src1,unsigned(alu.src1_swizzle.c[k])),b=get(alu.src2,unsigned(alu.src2_swizzle.c[k]));
                    if(alu.src1_absolute)a=std::abs(a);
                    if(alu.src1_negative)a=-a;
                    if(alu.src2_absolute)b=std::abs(b);
                    switch(alu.op){case u::VectorOp::Add:v[k]=a+b;break;case u::VectorOp::Mul:v[k]=a*b;break;
                    case u::VectorOp::Min:v[k]=std::min(a,b);break;case u::VectorOp::Max:v[k]=std::max(a,b);break;
                    default:throw std::runtime_error("unexpected native ALU");}
                }
                for(unsigned k=0;k<4;++k)if(alu.dest_mask&(1u<<k))set(alu.dst,k,v[k]);
                continue;
            }
            u::VtstF32Semantic cmp{};
            if(u::decode_vtst_f32_semantic(w,&cmp)){
                require(cmp.predicate_destination==0,"predicate register");
                float a=get(cmp.lhs,cmp.component),b=get(cmp.rhs,cmp.component);
                switch(cmp.op){case u::CompareOp::Equal:predicate=a==b;break;case u::CompareOp::NotEqual:predicate=a!=b;break;
                    case u::CompareOp::Greater:predicate=a>b;break;case u::CompareOp::GreaterEqual:predicate=a>=b;break;
                    case u::CompareOp::Less:predicate=a<b;break;case u::CompareOp::LessEqual:predicate=a<=b;break;}
                continue;
            }
            u::VcompF32Semantic complex{};
            if(u::decode_vcomp_f32_semantic(w,&complex)){
                require(complex.op==u::ComplexOp::Reciprocal,"unexpected native math");
                float x=1/get(complex.src,complex.src_component);
                for(unsigned k=0;k<4;++k)if(complex.dest_mask&(1u<<k))set(complex.dst,k,x);
                continue;
            }
            u::VpckSemantic pack{};
            if(u::decode_vpck_semantic(w,&pack)){
                require(pack.dest_mask==15&&pack.dst.bank==Bank::PrimaryAttribute&&pack.dst.num==0&&
                    pack.src_format==u::PackFormat::F32&&pack.dst_format==u::PackFormat::F16,"native output ABI");
                // Compare pre-F16 values: this test checks actual machine
                // operand selection, liveness, predicates and arithmetic.
                return {get(pack.src1,0),get(pack.src1,1),get(pack.src2,0),get(pack.src2,1)};
            }
            throw std::runtime_error("unexpected native instruction");
        }
        throw std::runtime_error("no native export");
    }
};
}
int main(){
    try{
        Frame frame;auto p=std::make_shared<ProgrammableDraw>();p->pixel=std::make_shared<ShaderProgram>();
        p->varying_mask=1;p->samplers[0].texture=std::make_shared<const Texture>(Texture{4,4,std::vector<uint32_t>(16,0xff010203)});
        for(unsigned j=0;j<4;++j){
            ShaderVertex v{{(j&1)?1.f:-1.f,(j&2)?-1.f:1.f,.5f,1.f},{}};
            v.varying[0]={float(j&1),float(j>>1),0,0};p->vertices.push_back(v);frame.vertices.emplace_back();
        }
        frame.indices={0,1,2,2,1,3};Draw d{0,6,Material::color,Blend::opaque,false};d.depth=Depth::always;d.programmable=p;frame.draws={d};
        FragmentPlan graph;graph.color_mask=graph.possible_color_mask=15;
        auto node=[&](O op,uint16_t a=0,uint16_t b=0,uint16_t c=0,float val=0){graph.nodes.push_back({op,a,b,c,val});return uint16_t(graph.nodes.size()-1);};
        auto U=node(O::input,0),V=node(O::input,1),one=node(O::literal,0,0,0,1),half=node(O::literal,0,0,0,.5f),scale=node(O::literal,0,0,0,1.f/9);
        std::array<std::array<uint16_t,4>,9> lanes{};
        for(unsigned i=0;i<9;++i){
            graph.fetches.push_back({0,3,3,false,float(i%3),float(i/3)});
            auto s=node(O::sample,U,V,uint16_t(i));
            for(unsigned k=0;k<4;++k)lanes[i][k]=node(O::sample_lane,s,uint16_t(k));
        }
        for(unsigned k=0;k<4;++k){
            auto sum=lanes[0][k];for(unsigned i=1;i<9;++i)sum=node(O::add,sum,lanes[i][k]);
            auto average=node(O::mul,sum,scale);
            auto cmp=node(O::gt,lanes[0][k],lanes[1][k]);
            auto difference=node(O::abs,node(O::sub,average,half));
            auto ratio=node(O::reciprocal,node(O::add,one,lanes[2][k]));
            auto choice=node(O::select_eq,cmp,node(O::mul,average,ratio),node(O::add,difference,half));
            graph.color[k]=node(O::sat,choice);
        }
        std::string reason;auto packet=compile_native_graph_plan(frame,d,graph,640,480,&reason);
        if(!packet)throw std::runtime_error("graph compile: "+reason);
        std::mt19937 random(121);std::uniform_real_distribution<float> dist(0,1);
        for(unsigned n=0;n<512;++n){
            Samples samples{};for(auto& s:samples)for(auto& x:s)x=dist(random);
            if(n%17==0)samples[0]=samples[1];
            struct Read{Samples* samples;unsigned index=0;};Read read{&samples};
            ShaderBindings b{};b.context=&read;
            b.texture_fetch=[](const void* c,unsigned,float,float,int,int,bool,float,float){
                auto& r=*const_cast<Read*>(static_cast<const Read*>(c));return r.samples->at(r.index++);};
            std::vector<float> scratch(graph.nodes.size());ShaderVaryings varying{};
            auto expected=graph.evaluate(b,varying,scratch);auto got=Machine{}.run(*packet,samples);
            for(unsigned k=0;k<4;++k)require(std::abs(expected[k]-got[k])<=2e-6f,"native machine vs graph arithmetic mismatch");
        }
        auto dependent=graph;for(auto& n:dependent.nodes)if(n.op==O::sample&&n.c==1)n.a=lanes[0][0];
        require(!compile_native_graph_plan(frame,d,dependent,640,480),"dependent sample should fail closed");
        // A real dependency on a uniform query is not a per-fragment
        // dependency. Sample once, use that exact value in the next UV.
        auto uniform=dependent;
        for(auto& n:uniform.nodes)if(n.op==O::sample&&n.c==0){n.a=half;n.b=half;}
        auto folded=compile_native_graph_plan(frame,d,uniform,640,480,&reason);
        require(folded&&folded->uniform_reads==1&&folded->reads.size()==8,"uniform lookup should fold before dependent coordinates");
        auto exact=native_graph_uniform_sample(*p,uniform.fetches[0],.5f,.5f);
        for(auto& v:folded->vertices)require(std::abs(v.uv[0]-exact[0]-.25f)<1e-6f,"folded dependent UV is exact");
        Samples original{},gpu{};
        original[0]=exact;for(unsigned i=1;i<9;++i){for(auto& x:original[i])x=dist(random);gpu[i-1]=original[i];}
        struct UniformRead{Samples* samples;unsigned index=0;} ur{&original};
        ShaderBindings ub{};ub.context=&ur;ub.texture_fetch=[](const void* c,unsigned,float,float,int,int,bool,float,float){
            auto& r=*const_cast<UniformRead*>(static_cast<const UniformRead*>(c));return r.samples->at(r.index++);};
        std::vector<float> scratch;ShaderVaryings vary{};auto expected=uniform.evaluate(ub,vary,scratch);auto got=Machine{}.run(*folded,gpu);
        for(unsigned k=0;k<4;++k)require(std::abs(expected[k]-got[k])<=2e-6f,"uniform folded ALU mismatch");
        auto unsupported=graph;unsupported.nodes[unsupported.color[0]].op=O::sin;
        require(!compile_native_graph_plan(frame,d,unsupported,640,480),"unsupported opcode should fail closed");
        std::cout<<"NATIVE GRAPH MACHINE: 512 nine-query ALU/compare/select/reciprocal cases passed; uniform dependent folded; varying dependent/unsupported rejected\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"NATIVE GRAPH MACHINE FAIL: "<<e.what()<<"\n";return 1;}
}
