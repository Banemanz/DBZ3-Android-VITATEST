#include "vita_recomp/xenos_program.hpp"
#include <iostream>
#include <algorithm>
#include <bitset>
#include <map>
#include <sstream>
#include <string>

// The audit is deliberately backend-independent: these requirements describe
// the operations a GXP emitter must implement, not a claim of native lowering.
// Keep all owner-local shader bytes, identifiers and graph data out of output.
namespace {
using namespace vita_recomp::render;
struct Requirements {
    bool dependent=false,guarded=false,discard=false,partial_export=false,math=false,mixed_filter=false;
    unsigned fetches=0,nodes=0,interpolators=0;
};
Requirements requirements(const FragmentPlan& graph){
    using O=FragmentPlan::Op;
    Requirements r{};
    r.discard=graph.may_discard;r.partial_export=graph.color_mask!=15;
    r.fetches=unsigned(graph.fetches.size());r.nodes=unsigned(graph.nodes.size());
    r.interpolators=unsigned(std::bitset<64>(graph.input_lanes).count());
    std::vector<bool> dependent(graph.nodes.size());
    for(size_t i=0;i<graph.nodes.size();++i){
        const auto& n=graph.nodes[i];
        if(n.op==O::literal||n.op==O::input)continue;
        if(n.op==O::sample){
            const auto& f=graph.fetches.at(n.c);
            r.dependent|=dependent.at(n.a)||dependent.at(n.b);
            r.guarded|=f.guard!=UINT16_MAX;
            if(!graph.fetches.empty()){
                const auto& first=graph.fetches.front();
                r.mixed_filter|=f.mag!=first.mag||f.min!=first.min;
            }
            dependent[i]=true;continue;
        }
        if(n.op==O::sample_lane){dependent[i]=true;continue;}
        dependent[i]=dependent.at(n.a);
        switch(n.op){
            case O::select_eq:case O::select_ge:case O::select_gt:case O::mul_prev_guard:
                dependent[i]=dependent[i]||dependent.at(n.c);[[fallthrough]];
            case O::add:case O::sub:case O::mul:case O::min:case O::max:
            case O::eq:case O::ne:case O::gt:case O::ge:
                dependent[i]=dependent[i]||dependent.at(n.b);break;
            case O::exp2:case O::log2:case O::log_clamp:case O::reciprocal:
            case O::reciprocal_clamp:case O::reciprocal_zero:case O::rsqrt:
            case O::rsqrt_clamp:case O::rsqrt_zero:case O::sqrt:case O::sin:case O::cos:
                r.math=true;break;
            default:break;
        }
    }
    return r;
}
}
int main(){
    using namespace vita_recomp;
    using namespace vita_recomp::render;
    std::map<std::string,unsigned> rejects;
    unsigned counts[2]{},accepted[2]{},patches=0,ps_textured=0,max_samplers=0,max_ops[2]{};
    unsigned graph_ok=0,graph_fail=0,dependent_shaders=0,guarded_shaders=0,max_fetches=0,max_nodes=0;
    unsigned all_variants=0,any_variant_failure=0,discard_shaders=0,partial_shaders=0,math_shaders=0,mixed_shaders=0,max_input_lanes=0;
    std::map<size_t,unsigned> fetch_histogram;
    std::map<std::string,unsigned> backend_families;
    ShaderUniforms synthetic{};
    // Nonzero deterministic values avoid falsely eliminating a fetch just
    // because all unprovided draw-time uniforms were initialized to zero.
    for(unsigned i=0;i<synthetic.values.size();++i)
        for(unsigned k=0;k<4;++k)synthetic.values[i][k]=.01f*(1+i+k);
    std::string line;
    while(std::getline(std::cin,line)){
        std::istringstream stream(line);
        std::string stage;stream>>stage;
        if(stage!="vs"&&stage!="ps")return 2;
        bool vertex=stage=="vs";unsigned index=vertex?0:1;++counts[index];
        auto words=std::make_shared<std::vector<uint32_t>>();
        uint32_t word;
        while(stream>>std::hex>>word)words->push_back(word);
        if(!stream.eof()||words->empty())return 2;
        std::string error;auto program=decode_program(words,vertex,error,true);
        if(program){
            ++accepted[index];patches+=program->requires_vertex_patch;
            max_ops[index]=std::max(max_ops[index],unsigned(program->ops.size()));
            if(!vertex){
                auto count=unsigned(std::bitset<32>(program->texture_mask).count());
                ps_textured+=bool(count);max_samplers=std::max(max_samplers,count);
                auto graph=prepare_fragment(*program,synthetic);
                if(!graph){++graph_fail;continue;}
                ++graph_ok;max_nodes=std::max(max_nodes,unsigned(graph->nodes.size()));
                max_fetches=std::max(max_fetches,unsigned(graph->fetches.size()));++fetch_histogram[graph->fetches.size()];
                auto r=requirements(*graph);
                bool complete=true;
                // Whole-corpus probes, independent of draw captures. These are
                // not exhaustive uniform/boolean combinations or pixel parity.
                for(unsigned variant=0;variant<3;++variant){
                    auto env=synthetic;
                    env.booleans.fill(variant==0?UINT32_MAX:variant==1?0xaaaaaaaau:0x55555555u);
                    if(variant==2)for(auto& value:env.values)for(auto& v:value)v=-v;
                    auto extra=prepare_fragment(*program,env);
                    if(!extra){complete=false;continue;}
                    auto e=requirements(*extra);
                    r.dependent|=e.dependent;r.guarded|=e.guarded;r.discard|=e.discard;
                    r.partial_export|=e.partial_export;r.math|=e.math;r.mixed_filter|=e.mixed_filter;
                    r.fetches=std::max(r.fetches,e.fetches);r.nodes=std::max(r.nodes,e.nodes);
                    r.interpolators=std::max(r.interpolators,e.interpolators);
                }
                all_variants+=complete;any_variant_failure+=!complete;
                dependent_shaders+=r.dependent;guarded_shaders+=r.guarded;
                discard_shaders+=r.discard;partial_shaders+=r.partial_export;math_shaders+=r.math;mixed_shaders+=r.mixed_filter;
                max_input_lanes=std::max(max_input_lanes,r.interpolators);
                // Mutually exclusive implementation families; other requirements
                // overlap and are reported independently below.
                ++backend_families[r.dependent?"dependent texture coordinates":r.guarded?"predicate-controlled fetch":
                    r.fetches==0?"ALU only":r.fetches<=3?"1-3 independent reads":"4+ independent reads"];
            }
        }else ++rejects[stage+": "+error];
    }
    for(unsigned i=0;i<2;++i)std::cout<<(i?"PS":"VS")<<": "<<accepted[i]<<"/"<<counts[i]<<" decoded\n";
    std::cout<<"Max decoded instructions VS/PS: "<<max_ops[0]<<"/"<<max_ops[1]<<"\n";
    std::cout<<"Textured PS: "<<ps_textured<<"; max distinct texture slots: "<<max_samplers<<"\n";
    std::cout<<"Offline-only vertex patch templates: "<<patches<<"\n";
    std::cout<<"PS graph (synthetic uniforms): "<<graph_ok<<" compiled, "<<graph_fail<<" failed; max nodes "<<max_nodes<<", max fetches "<<max_fetches<<"\n";
    std::cout<<"Dependent-read shaders: "<<dependent_shaders<<"; guarded-read shaders: "<<guarded_shaders<<"\n";
    std::cout<<"Four environment probes: "<<all_variants<<" compiled in all, "<<any_variant_failure+graph_fail<<" with failure\n";
    std::cout<<"Emitter requirements (overlapping): discard "<<discard_shaders<<", conditional/partial export "<<partial_shaders
             <<", special math "<<math_shaders<<", mixed filter "<<mixed_shaders<<", max interpolator lanes "<<max_input_lanes<<"\n";
    for(const auto& [family,count]:backend_families)std::cout<<"Emitter family "<<family<<": "<<count<<" shaders\n";
    for(const auto& [reads,shaders]:fetch_histogram)std::cout<<"Graph fetches "<<reads<<": "<<shaders<<" shaders\n";
    for(auto& [reason,count]:rejects)std::cout<<count<<" "<<reason<<"\n";
    return counts[0]&&counts[1]?0:2;
}
