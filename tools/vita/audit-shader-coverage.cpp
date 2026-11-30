#include "vita_recomp/xenos_program.hpp"
#include <iostream>
#include <algorithm>
#include <bitset>
#include <map>
#include <sstream>
#include <string>

int main(){
    using namespace vita_recomp;
    using namespace vita_recomp::render;
    std::map<std::string,unsigned> rejects;
    unsigned counts[2]{},accepted[2]{},patches=0,ps_textured=0,max_samplers=0,max_ops[2]{};
    unsigned graph_ok=0,graph_fail=0,dependent_shaders=0,guarded_shaders=0,max_fetches=0,max_nodes=0;
    std::map<size_t,unsigned> fetch_histogram;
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
                std::vector<bool> dependent(graph->nodes.size());bool has_dependent=false,has_guard=false;
                using O=FragmentPlan::Op;
                for(size_t i=0;i<graph->nodes.size();++i){
                    const auto& n=graph->nodes[i];
                    if(n.op==O::literal||n.op==O::input)continue;
                    if(n.op==O::sample){
                        has_dependent|=dependent[n.a]||dependent[n.b];
                        has_guard|=graph->fetches[n.c].guard!=UINT16_MAX;
                        dependent[i]=true;continue;
                    }
                    if(n.op==O::sample_lane){dependent[i]=true;continue;}
                    dependent[i]=dependent[n.a];
                    switch(n.op){
                        case O::select_eq:case O::select_ge:case O::select_gt:case O::mul_prev_guard:
                            dependent[i]=dependent[i]||dependent[n.c];[[fallthrough]];
                        case O::add:case O::sub:case O::mul:case O::min:case O::max:
                        case O::eq:case O::ne:case O::gt:case O::ge:
                            dependent[i]=dependent[i]||dependent[n.b];break;
                        default:break;
                    }
                }
                dependent_shaders+=has_dependent;guarded_shaders+=has_guard;
            }
        }else ++rejects[stage+": "+error];
    }
    for(unsigned i=0;i<2;++i)std::cout<<(i?"PS":"VS")<<": "<<accepted[i]<<"/"<<counts[i]<<" decoded\n";
    std::cout<<"Max decoded instructions VS/PS: "<<max_ops[0]<<"/"<<max_ops[1]<<"\n";
    std::cout<<"Textured PS: "<<ps_textured<<"; max distinct texture slots: "<<max_samplers<<"\n";
    std::cout<<"Offline-only vertex patch templates: "<<patches<<"\n";
    std::cout<<"PS graph (synthetic uniforms): "<<graph_ok<<" compiled, "<<graph_fail<<" failed; max nodes "<<max_nodes<<", max fetches "<<max_fetches<<"\n";
    std::cout<<"Dependent-read shaders: "<<dependent_shaders<<"; guarded-read shaders: "<<guarded_shaders<<"\n";
    for(const auto& [reads,shaders]:fetch_histogram)std::cout<<"Graph fetches "<<reads<<": "<<shaders<<" shaders\n";
    for(auto& [reason,count]:rejects)std::cout<<count<<" "<<reason<<"\n";
    return counts[0]&&counts[1]?0:2;
}
