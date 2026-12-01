// Differential test of the actual emitted GXP instructions, not a duplicate
// evaluation of compiler IR. No SDK/GPU is required for this test.
#include "vita_recomp/native_graph.hpp"
#include "gxp/gxp_reader.hpp"
#include "usse/usse.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <functional>
#include <fstream>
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
// Independent parser and execution of the vertex passthrough. In particular
// assert the actual output count byte, which the Vita3K translator doesn't use
// but compiled SGX profiles include.
void check_vertex(const NativeGraphPacket& p){
    vsc::gxp::ProgramView view(p.vs.data(),p.vs.size());
    const unsigned regs=4+2*p.varying_pairs;
    require(view.valid()&&view.type()==vsc::gxp::ProgramType::Vertex&&view.primary_register_count()==regs,"vertex register count");
    const auto iface=view.varyings();
    require(iface.size>=32&&iface.data[19]==regs,"vertex output scalar count");
    uint32_t coords;std::memcpy(&coords,iface.data+20,4);
    for(unsigned i=0;i<p.varying_pairs;++i)require(((coords>>(3*i))&7)==1,"vertex float2 output mapping");
    require(view.parameter_count()==p.varying_pairs+1,"vertex parameter count");
    const auto code=view.primary_program();
    for(unsigned i=0;i<view.parameter_count();++i){
        vsc::gxp::ParameterView param{};
        require(view.parameter(i,param)&&param.category==0&&param.component_count==(i?2:4)&&param.resource_index==(i?4+2*(i-1):0),"vertex attribute layout");
    }
    for(const auto& vertex:p.vertices){
        std::array<float,32> pa{},out{};
        std::copy(vertex.position.begin(),vertex.position.end(),pa.begin());
        std::copy_n(vertex.uv.begin(),2*p.varying_pairs,pa.begin()+4);
        bool emitted=false;
        for(size_t i=0;i<code.size;i+=8){
            uint64_t w;std::memcpy(&w,code.data+i,8);
            auto ctrl=u::classify_control(w);
            if(ctrl==u::ControlClass::Phase||ctrl==u::ControlClass::Nop)continue;
            if(ctrl==u::ControlClass::Emit){emitted=true;break;}
            u::VmovSemantic mov{};
            require(u::decode_vmov_semantic(w,&mov)&&mov.src.bank==Bank::PrimaryAttribute&&mov.dst.bank==Bank::Output&&mov.dest_mask==3&&mov.swizzle==4&&mov.predicate==u::Predicate::Always,"vertex passthrough instruction");
            for(unsigned k=0;k<2;++k)out.at(2*mov.dst.num+k)=pa.at(2*mov.src.num+k);
        }
        require(emitted&&std::equal(pa.begin(),pa.begin()+regs,out.begin()),"vertex machine output mismatch");
    }
}
struct Machine {
    std::array<float,128> pa{},sa{};
    std::array<float,80> temp{};
    unsigned declared_temp=0;
    bool predicate=false;
    float scalar(Bank b,unsigned index)const{
        if(b==Bank::Temp){require(index<declared_temp,"TEMP read exceeds declared register file");return temp.at(index);}
        if(b==Bank::PrimaryAttribute)return pa.at(index);
        if(b==Bank::SecondaryAttribute)return sa.at(index);
        throw std::runtime_error("unexpected native source bank");
    }
    float get(Reg r,unsigned channel)const{
        if(channel>=4){constexpr float c[]={0,1,2,.5f};return c[channel-4];}
        return scalar(r.bank,2*r.num+channel);
    }
    void set(Reg r,unsigned c,float x){
        const unsigned index=2*r.num+c;
        if(r.bank==Bank::Temp){require(index<declared_temp,"TEMP write exceeds declared register file");temp.at(index)=x;}
        else if(r.bank==Bank::PrimaryAttribute)pa.at(index)=x;
        else throw std::runtime_error("unexpected native destination bank");
    }
    bool enabled(u::Predicate p)const{
        if(p==u::Predicate::Always)return true;
        if(p==u::Predicate::P0)return predicate;
        if(p==u::Predicate::NotP0)return !predicate;
        throw std::runtime_error("unexpected native predicate");
    }
    ShaderVec run(const NativeGraphPacket& p,const Samples& samples,
                  const std::array<float,2*native_graph_max_varying_pairs>& inputs={},
                  const std::function<ShaderVec(unsigned,float,float)>& fetch={}){
        auto load32=[&](size_t off){uint32_t v;require(off+4<=p.ps.size(),"GXP field bounds");std::memcpy(&v,p.ps.data()+off,4);return v;};
        auto load16=[&](size_t off){uint16_t v;require(off+2<=p.ps.size(),"GXP field bounds");std::memcpy(&v,p.ps.data()+off,2);return v;};
        declared_temp=load32(0x34);
        require(declared_temp&&declared_temp<=temp.size()&&declared_temp==2*p.temp_pairs,"GXP TEMP declaration exceeds translator limits");
        const auto varying=0x2c+load32(0x2c);
        const auto desc=varying+16+load32(varying+16);
        require(load16(varying+12)==p.varying_pairs,"varying count");
        for(unsigned i=0;i<p.varying_pairs;++i){
            const auto d=desc+16*i;
            if(p.dependent_reads){
                require((load32(d)&0x4000f00f)==(i<<12|15u),"raw iterator mapping");
                require(load32(d+8)==0x10&&load32(d+12)==0,"raw iterator size");
            }else{
                require(load32(d)==(0xf900|i)&&load32(d+4)==i&&load32(d+8)==0xc0&&load32(d+12)==0x30,"query iterator mapping");
            }
        }
        if(p.dependent_reads)std::copy(inputs.begin(),inputs.end(),pa.begin());
        else for(unsigned n=0;n<p.reads.size();++n)std::copy(samples[n].begin(),samples[n].end(),pa.begin()+4*n);
        const unsigned dep_count=load32(0x80);
        const auto dep=0x84+load32(0x84);
        const auto container=0x94+load32(0x94);
        std::array<int,128> sampler_slot{};sampler_slot.fill(-1);
        if(p.dependent_reads){
            require(dep_count==4*p.reads.size()&&load32(0x90)==2,"dependent metadata count");
            require(load16(container+8)==19,"dependent container");
            unsigned base=load16(container+12);
            for(unsigned i=0;i<dep_count;++i){
                auto layout=load16(dep+4*i),offset=load16(dep+4*i+2);
                require(layout==i&&offset==i+2,"dependent state layout");
                if(layout%4==0)sampler_slot.at(base+offset)=int(layout/4);
            }
        }else require(dep_count==0,"independent shader has no sampler table");
        std::copy(p.constants.begin(),p.constants.end(),sa.begin());
        vsc::gxp::ProgramView view(p.ps.data(),p.ps.size());require(view.valid(),"GXP structure");
        const auto words=view.primary_program();
        for(size_t i=0;i<words.size;i+=8){
            uint64_t w;std::memcpy(&w,words.data+i,8);
            if(u::classify_control(w)==u::ControlClass::Phase||u::classify_control(w)==u::ControlClass::Nop)continue;
            if(w>>59==0x1c){
                require(p.dependent_reads&&bool(fetch),"dependent sample callback");
                require(((w>>46)&3)==3&&((w>>42)&3)==1&&((w>>40)&3)==0&&((w>>30)&3)==3,"dependent instruction ABI");
                const auto dest=(w>>21)&127,coord=2*((w>>14)&127),sa_index=2*((w>>7)&127);
                auto slot=sampler_slot.at(sa_index);require(slot>=0,"SMP state relocation");
                require(coord+1<declared_temp&&dest+3<declared_temp,"SMP register file bounds");
                require(dest%4==0,"SMP vec4 TEMP alignment");
                auto rgba=fetch(unsigned(slot),temp.at(coord),temp.at(coord+1));
                require(i+16<=words.size,"wait after sample bounds");uint64_t wait;std::memcpy(&wait,words.data+i+8,8);
                require(wait==0xf920000000000000ull,"SMP DRC wait");
                std::copy(rgba.begin(),rgba.end(),temp.begin()+dest);i+=8;continue;
            }
            u::VmovSemantic mov{};
            if(u::decode_vmov_semantic(w,&mov)){
                if(!enabled(mov.predicate))continue;
                ShaderVec v{};for(unsigned k=0;k<4;++k)if(mov.dest_mask&(1u<<k))v[k]=get(mov.src,mov.swizzle<4?mov.swizzle:k);
                for(unsigned k=0;k<4;++k)if(mov.dest_mask&(1u<<k))set(mov.dst,k,v[k]);
                continue;
            }
            u::V32NmadSemantic alu{};
            if(u::decode_v32nmad_semantic(w,&alu)){
                if(!enabled(alu.predicate))continue;
                ShaderVec v{};
                for(unsigned k=0;k<4;++k)if(alu.dest_mask&(1u<<k)){
                    float a=get(alu.src1,unsigned(alu.src1_swizzle.c[k])),b=get(alu.src2,unsigned(alu.src2_swizzle.c[k]));
                    if(alu.src1_absolute)a=std::abs(a);
                    if(alu.src1_negative)a=-a;
                    if(alu.src2_absolute)b=std::abs(b);
                    switch(alu.op){case u::VectorOp::Add:v[k]=a+b;break;case u::VectorOp::Mul:v[k]=a*b;break;
                    case u::VectorOp::Frac:v[k]=a-std::floor(b);break;case u::VectorOp::Min:v[k]=std::min(a,b);break;case u::VectorOp::Max:v[k]=std::max(a,b);break;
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
                float a=get(complex.src,complex.src_component),x=0;
                switch(complex.op){
                    case u::ComplexOp::Reciprocal:x=1/a;break;case u::ComplexOp::Rsqrt:x=1/std::sqrt(a);break;
                    case u::ComplexOp::Log2:x=std::log2(a);break;case u::ComplexOp::Exp2:x=std::exp2(a);break;
                }
                for(unsigned k=0;k<4;++k)if(complex.dest_mask&(1u<<k))set(complex.dst,k,x);
                continue;
            }
            u::VpckSemantic pack{};
            if(u::decode_vpck_semantic(w,&pack)){
                require(pack.dest_mask==15&&pack.dst.bank==Bank::PrimaryAttribute&&pack.dst.num==0&&
                    pack.src_format==u::PackFormat::F32&&pack.dst_format==u::PackFormat::F16&&
                    pack.components[0]==0&&pack.components[1]==1&&pack.components[2]==2&&pack.components[3]==3,"native output ABI");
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
int main(int argc,char** argv){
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
        check_vertex(*packet);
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
        auto special=[&](O op,uint16_t a,uint16_t b=0){dependent.nodes.push_back({op,a,b});return uint16_t(dependent.nodes.size()-1);};
        auto positive=special(O::add,dependent.color[0],one);
        dependent.color[0]=special(O::fract,special(O::sqrt,positive));
        dependent.color[1]=special(O::sat,special(O::rsqrt,special(O::add,dependent.color[1],one)));
        dependent.color[2]=special(O::sat,special(O::log2,special(O::exp2,dependent.color[2])));
        dependent.color[3]=special(O::fract,special(O::mul,dependent.color[3],positive));
        auto native_dep=compile_native_graph_plan(frame,d,dependent,640,480,&reason);
        if(!native_dep)throw std::runtime_error("dependent graph compile: "+reason);
        check_vertex(*native_dep);
        require(native_dep->dependent_reads==9&&native_dep->reads.size()==1&&native_dep->varying_pairs==1,"dependent graph sampler reuse");
        auto sample=[](unsigned slot,float u,float v){
            require(slot==0,"sampler slot");
            auto wrap=[](float f){return f-std::floor(f);};
            return ShaderVec{wrap(.17f+u*.73f+v*.31f),wrap(.36f+v*.84f),wrap(.42f+u*.91f),wrap(.57f+u*.21f-v*.45f)};
        };
        struct DepRead{decltype(sample)* callback;};DepRead dr{&sample};
        ShaderBindings db{};db.context=&dr;
        db.texture_fetch=[](const void* c,unsigned slot,float u,float v,int,int,bool unnormalized,float ox,float oy){
            auto& r=*static_cast<const DepRead*>(c);if(unnormalized){u/=4;v/=4;}
            return (*r.callback)(slot,u+ox/4,v+oy/4);};
        for(unsigned n=0;n<512;++n){
            ShaderVaryings varying{};varying[0]={dist(random),dist(random),0,0};
            std::vector<float> tmp;const auto expected=dependent.evaluate(db,varying,tmp);
            std::array<float,2*native_graph_max_varying_pairs> interp{};interp[0]=varying[0][0];interp[1]=varying[0][1];
            const auto got=Machine{}.run(*native_dep,{},interp,sample);
            for(unsigned k=0;k<4;++k)require(std::abs(expected[k]-got[k])<=4e-6f,"dependent machine vs graph sampling mismatch");
        }
        // Shader-side channel selection must match the logical image for
        // both PA iterators and dependent SMP results, including constants.
        const auto raw=p->samplers[0].texture;
        for(unsigned swizzle:{0x60au,0xa88u,0xa0au,0x124u}){
            auto view=channel_texture_view(raw,uint16_t(swizzle));
            p->samplers[0].texture=view;
            auto fold=[swizzle](ShaderVec v){
                ShaderVec out{};
                for(unsigned k=0;k<4;++k){auto lane=(swizzle>>(3*k))&7;out[k]=lane<4?v[lane]:float(lane==5);}
                return out;
            };
            for(bool dep:{false,true}){
                const auto& plan=dep?dependent:graph;
                auto native=compile_native_graph_plan(frame,d,plan,640,480,&reason,true);
                auto baseline=compile_native_graph_plan(frame,d,plan,640,480,&reason,false);
                require(native&&baseline,"channel view compile");
                for(const auto& r:native->reads)require(r.binding()==raw&&r.shader_swizzle==swizzle,"raw native binding");
                for(const auto& r:baseline->reads)require(r.binding()==view&&r.shader_swizzle==0x688,"logical fallback binding");
                for(unsigned n=0;n<128;++n){
                    Samples raw_samples{},logical{};
                    for(unsigned j=0;j<raw_samples.size();++j){for(auto& x:raw_samples[j])x=dist(random);logical[j]=fold(raw_samples[j]);}
                    std::array<float,2*native_graph_max_varying_pairs> interp{};interp[0]=dist(random);interp[1]=dist(random);
                    auto mapped=[&](unsigned slot,float u,float v){return fold(sample(slot,u,v));};
                    auto a=dep?Machine{}.run(*native,{},interp,sample):Machine{}.run(*native,raw_samples);
                    auto b=dep?Machine{}.run(*baseline,{},interp,mapped):Machine{}.run(*baseline,logical);
                    for(unsigned k=0;k<4;++k)require(std::abs(a[k]-b[k])<=4e-6f,"shader-swizzled vs materialized samples");
                }
            }
            require(!view->cpu_resident(),"shader compilation does not observe channel view");
        }
        p->samplers[0].texture=raw;
        std::puts("M58 CHANNEL VIEWS: 1024 independent/dependent comparisons passed");
        // Differential coverage for the wide fallback, including the nine
        // dependent reads plus special math and predicate selection above.
        std::vector<ShaderVec> wide_scratch;
        std::vector<float> scalar_scratch;
        for(unsigned repeat=0;repeat<64;++repeat){
            std::array<ShaderVaryings,FragmentPlan::wide_lanes> inputs{};
            std::array<ShaderVec,FragmentPlan::wide_lanes> colors{};
            std::array<uint8_t,FragmentPlan::wide_lanes> masks{};
            for(auto& input:inputs)input[0]={dist(random),dist(random),0,0};
            dependent.evaluate16(db,inputs,wide_scratch,colors,masks);
            for(unsigned lane=0;lane<inputs.size();++lane){
                uint8_t scalar_mask=0;auto expected=dependent.evaluate(db,inputs[lane],scalar_scratch,nullptr,&scalar_mask);
                require(masks[lane]==scalar_mask,"wide fallback color mask");
                for(unsigned k=0;k<4;++k)require(std::abs(expected[k]-colors[lane][k])<=2e-6f,"wide fallback vs scalar");
            }
        }
        std::puts("M45 WIDE FALLBACK: 1024 nine-query SIMD vs scalar pixels passed");
        // Optional reference image: both panels are produced independently
        // by the original graph and the decoder of the emitted GXP words.
        // This is a host-machine visualization, never an emulator capture.
        if(argc==2){
            constexpr unsigned width=96,height=96;
            std::vector<uint8_t> rgb(2*width*height*3);
            for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x){
                ShaderVaryings varying{};varying[0]={(x+.5f)/width,(y+.5f)/height,0,0};
                std::vector<float> tmp;auto expected=dependent.evaluate(db,varying,tmp);
                std::array<float,2*native_graph_max_varying_pairs> interp{};interp[0]=varying[0][0];interp[1]=varying[0][1];
                auto got=Machine{}.run(*native_dep,{},interp,sample);
                for(unsigned k=0;k<3;++k){
                    require(std::abs(expected[k]-got[k])<=4e-6f,"dependent image parity");
                    rgb[(size_t(y)*2*width+x)*3+k]=uint8_t(std::lround(255*std::clamp(expected[k],0.f,1.f)));
                    rgb[(size_t(y)*2*width+width+x)*3+k]=uint8_t(std::lround(255*std::clamp(got[k],0.f,1.f)));
                }
            }
            std::ofstream out(argv[1],std::ios::binary);
            out<<"P6\n"<<2*width<<" "<<height<<"\n255\n";
            out.write(reinterpret_cast<const char*>(rgb.data()),rgb.size());
            require(bool(out),"reference image output");
        }else require(argc==1,"expected optional PPM argument");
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
        // 40 simultaneous scalar values force the legacy allocator past
        // its 36 usable TEMP pairs. Packed lane allocation must still
        // preserve each live value, including overwriting only one lane.
        FragmentPlan pressure;pressure.color_mask=pressure.possible_color_mask=15;
        auto pn=[&](O op,uint16_t a=0,uint16_t b=0,uint16_t c=0,float val=0){
            pressure.nodes.push_back({op,a,b,c,val});return uint16_t(pressure.nodes.size()-1);
        };
        auto pu=pn(O::input,0),pv=pn(O::input,1);
        pressure.fetches.push_back({0,3,3,false,0,0});
        auto ps=pn(O::sample,pu,pv,0);
        std::array<uint16_t,4> channels{};
        for(unsigned k=0;k<4;++k)channels[k]=pn(O::sample_lane,ps,k);
        std::array<uint16_t,40> scalars{};
        for(unsigned i=0;i<scalars.size();++i)
            scalars[i]=pn(O::mul,channels[i%4],pn(O::literal,0,0,0,float(i+1)/820.f));
        for(unsigned k=0;k<4;++k){
            auto sum=scalars[k];for(unsigned i=k+4;i<scalars.size();i+=4)sum=pn(O::add,sum,scalars[i]);
            pressure.color[k]=sum;
        }
        auto compact=compile_native_graph_plan(frame,d,pressure,640,480,&reason,true,true);
        auto legacy=compile_native_graph_plan(frame,d,pressure,640,480,&reason,true,false);
        require(compact&&!legacy&&compact->temp_pairs<=26,"packed live-pressure coverage");
        check_vertex(*compact);
        for(unsigned i=0;i<1024;++i){
            Samples reads{};for(auto& value:reads[0])value=dist(random);
            ShaderBindings pb{};pb.context=&reads;pb.texture_fetch=[](const void* c,unsigned,float,float,int,int,bool,float,float){return (*static_cast<const Samples*>(c))[0];};
            auto want=pressure.evaluate(pb,{},scratch),actual=Machine{}.run(*compact,reads);
            for(unsigned k=0;k<4;++k)require(std::abs(want[k]-actual[k])<=2e-6f,"packed high pressure parity");
        }
        // The same known-good prior program must also emit unchanged
        // pair-only code on a device that rejects the new allocation.
        auto older=compile_native_graph_plan(frame,d,graph,640,480,&reason,true,false);
        require(older&&!older->packed_temps&&packet->temp_pairs<=older->temp_pairs,"legacy fallback and allocation size");
        auto extra=pressure;
        auto ex=[&](O op,uint16_t a=0,uint16_t b=0,uint16_t c=0,float val=0){
            extra.nodes.push_back({op,a,b,c,val});return uint16_t(extra.nodes.size()-1);
        };
        auto two=ex(O::literal,0,0,0,2.f),quarter=ex(O::literal,0,0,0,.25f);
        extra.color[0]=ex(O::mul,ex(O::trunc,ex(O::mul,channels[0],two)),quarter);
        extra.color[1]=ex(O::mul,ex(O::neg,ex(O::trunc,ex(O::neg,ex(O::mul,channels[1],two)))),quarter);
        extra.color[2]=ex(O::mul_prev_guard,channels[2],channels[3],two);
        auto special_packet=compile_native_graph_plan(frame,d,extra,640,480,&reason);
        require(bool(special_packet),"range-proven trunc and guarded multiply");
        for(unsigned i=0;i<1024;++i){
            Samples reads{};for(auto& value:reads[0])value=dist(random);
            if(i<4)reads[0]={float(i&1),float(i>>1),.25f,.75f};
            ShaderBindings pb{};pb.context=&reads;pb.texture_fetch=[](const void* c,unsigned,float,float,int,int,bool,float,float){return (*static_cast<const Samples*>(c))[0];};
            auto want=extra.evaluate(pb,{},scratch),actual=Machine{}.run(*special_packet,reads);
            for(unsigned k=0;k<4;++k)require(std::abs(want[k]-actual[k])<=2e-6f,"range-proven special ALU parity");
        }
        auto exceptional=extra;
        exceptional.nodes[extra.color[2]].c=channels[0]; // may be zero
        require(!compile_native_graph_plan(frame,d,exceptional,640,480),"guard exceptional sentinel must reject");
        std::cout<<"M62 SHADER PACKING: 2048 new machine differentials; 40 live scalars fit "<<compact->temp_pairs
                 <<" pairs; legacy pressure rejected; sample shader pairs "<<older->temp_pairs<<" -> "<<packet->temp_pairs<<"\n";
        auto unsupported=graph;unsupported.nodes[unsupported.color[0]].op=O::sin;
        require(!compile_native_graph_plan(frame,d,unsupported,640,480),"unsupported opcode should fail closed");
        std::cout<<"NATIVE GRAPH MACHINE: 512 independent and 512 dependent nine-query differential cases passed; GXP vertex/fragment descriptors, TEMP bounds and sampler relocations verified; uniform folded; unsupported rejected\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"NATIVE GRAPH MACHINE FAIL: "<<e.what()<<"\n";return 1;}
}
