// Owner-local stdin corpus: same input format as audit-shader-coverage.
// No shader identifiers, guest instructions or data are emitted.
#include "vita_recomp/native_graph.hpp"
#include <iostream>
#include <sstream>
#include <map>
#include <cstdlib>
using namespace vita_recomp;
using namespace vita_recomp::render;
int main(){
    std::string line;unsigned total=0,compiled=0,dependent=0,nine=0,nine_emitted=0,nine_dep=0;std::map<std::string,unsigned> rejects;std::map<size_t,unsigned> reads;uint64_t temp_pairs=0,ps_bytes=0;unsigned temp_peak=0;
    auto texture=std::make_shared<const Texture>(Texture{4,4,{0xff123456,0x00112233,0xffaabbcc,0xffbbffaa,
        0xff888888,0xffaaccdd,0xff770011,0xff004466,0xffeeddcc,0xffaaeecc,0xff110033,0xff773355,0xff887755,0xff221199,0xff1100ff,0xff0011aa}});
    while(std::getline(std::cin,line)){
        std::istringstream s(line);std::string stage;s>>stage;if(stage=="vs")continue;if(stage!="ps")return 2;
        auto words=std::make_shared<std::vector<uint32_t>>();uint32_t word;while(s>>std::hex>>word)words->push_back(word);
        if(!s.eof()||words->empty())return 2;
        ++total;std::string error;auto shader=decode_program(words,false,error,true);
        if(!shader){++rejects["decode"];continue;}
        // Synthetic fullscreen geometry only; actual positions and
        // constants enter the same compiler at draw time.
        auto p=std::make_shared<ProgrammableDraw>();p->pixel=shader;p->varying_mask=shader->input_read_mask;
        if(const char* mask=std::getenv("VITA_AUDIT_VARYING_MASK"))p->varying_mask=uint16_t(std::strtoul(mask,nullptr,0));
        for(auto& a:p->samplers)a.texture=texture;
        for(unsigned i=0;i<p->uniforms.values.size();++i)for(unsigned j=0;j<4;++j)p->uniforms.values[i][j]=.01f*(i+j+1);
        Frame frame;
        for(unsigned k=0;k<4;++k){
            ShaderVertex v{{(k&1)?1.f:-1.f,(k&2)?-1.f:1.f,.5f,1.f},{}};
            for(auto& a:v.varying)a={float(k&1),float(k>>1),std::getenv("VITA_AUDIT_DYNAMIC_LANES")?.25f+.5f*float(k&1):.5f,std::getenv("VITA_AUDIT_DYNAMIC_LANES")?.25f+.5f*float(k>>1):1.f};
            p->vertices.push_back(v);frame.vertices.emplace_back();
        }
        frame.indices={0,1,2,2,1,3};Draw d{0,6,Material::color,Blend::opaque,false};d.depth=Depth::always;d.programmable=p;frame.draws={d};
        auto plan=prepare_draw_fragment(*p,false);
        const bool nine_fetch=plan&&plan->fetches.size()==9;
        nine+=nine_fetch;
        auto packet=compile_native_graph(frame,d,640,480,&error);
        if(packet){temp_pairs+=packet->temp_pairs;ps_bytes+=packet->ps.size();temp_peak=std::max(temp_peak,packet->temp_pairs);++compiled;++reads[packet->reads.size()];dependent+=packet->dependent_reads!=0;
            if(nine_fetch){++nine_emitted;nine_dep+=packet->dependent_reads!=0;}}
        else ++rejects[error];
    }
    if(!total)return 2;
    std::cout<<"Synthetic fullscreen native GXP emission "<<compiled<<"/"<<total<<" PS, dependent="<<dependent<<"\n";
    std::cout<<"Aggregate TEMP pairs "<<temp_pairs<<" peak "<<temp_peak<<" fragment image bytes "<<ps_bytes<<"\n";
    std::cout<<"Nine-fetch plans "<<nine_emitted<<"/"<<nine<<", dependent="<<nine_dep<<"\n";
    for(auto& [n,count]:reads)std::cout<<"Queries "<<n<<": "<<count<<"\n";
    for(auto& [reason,count]:rejects)std::cout<<"Rejected "<<count<<": "<<reason<<"\n";
}
