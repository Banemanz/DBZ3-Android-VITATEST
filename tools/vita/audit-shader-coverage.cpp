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
            }
        }else ++rejects[stage+": "+error];
    }
    for(unsigned i=0;i<2;++i)std::cout<<(i?"PS":"VS")<<": "<<accepted[i]<<"/"<<counts[i]<<" decoded\n";
    std::cout<<"Max decoded instructions VS/PS: "<<max_ops[0]<<"/"<<max_ops[1]<<"\n";
    std::cout<<"Textured PS: "<<ps_textured<<"; max distinct texture slots: "<<max_samplers<<"\n";
    std::cout<<"Offline-only vertex patch templates: "<<patches<<"\n";
    for(auto& [reason,count]:rejects)std::cout<<count<<" "<<reason<<"\n";
    return counts[0]&&counts[1]?0:2;
}
