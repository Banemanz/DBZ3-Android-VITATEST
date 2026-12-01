#include "vita_recomp/xenos_program.hpp"
#include <cmath>
#include <cstring>
#include <cstdio>
#include <random>
#include <stdexcept>
using namespace vita_recomp;
using namespace vita_recomp::render;
namespace {
void check(bool condition){if(!condition)throw std::runtime_error("decoded shader issue parity");}
bool bits_equal(const ShaderVec& a,const ShaderVec& b){return std::memcmp(a.data(),b.data(),sizeof(a))==0;}
bool equal(const ShaderResult& a,const ShaderResult& b){
    if(a.discarded!=b.discarded||a.position_mask!=b.position_mask||a.color_mask!=b.color_mask||
       !bits_equal(a.vertex.position,b.vertex.position)||!bits_equal(a.color,b.color))return false;
    for(unsigned i=0;i<16;++i)if(!bits_equal(a.vertex.varying[i],b.vertex.varying[i]))return false;
    return true;
}
}
int main(){
    std::mt19937 rng(1968);unsigned cases=0;
    for(bool vertex:{false,true}){
        for(unsigned n=0;n<256;++n){
            // Independent ALU pairs and address updates. The raw swizzle
            // and temporary/relative bits, including scalar constant-pair
            // encodings, are intentionally varied; the validated decoder
            // rejects unsupported operations.
            const unsigned vop=n%24,sop=n%41<35?n%41:42+n%41-35;
            const auto random=[](std::mt19937& r){return uint32_t(r());};
            auto a=uint32_t(1u|(15u<<16)|(sop<<26)); // temporary output
            auto b=random(rng)&~(1u<<28); // unconditional issued ALU
            auto c=(random(rng)&0xe0ffffffu)|(vop<<24);
            // Explicit vector export with second set of source modes and
            // no shader kill. 29 sets address from the first source.
            uint32_t d=(vertex?62u:0u)|0x8000u|(15u<<16)|(50u<<26);
            uint32_t e=random(rng)&~(1u<<28);
            uint32_t f=(random(rng)&0xe0ffffffu)|((n%20)<<24);
            auto words=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{
                1u|(3u<<12),0x2000u,0u,
                2u|(15u<<16)|(23u<<26),0u,(29u<<24)|(7u<<16)|(7u<<8),
                a,b,c,d,e,f});
            std::string error;auto p=decode_program(words,vertex,error);
            check(bool(p)&&p->decoded_issues.size()==p->ops.size());
            ShaderProgram original=*p;original.decoded_issues.clear();
            // Independently check the cached operand bit fields using
            // the original renderer's shift formulas.
            for(size_t k=0;k<p->ops.size();++k){
                auto& op=p->ops[k];auto& issue=p->decoded_issues[k];
                unsigned preceding=0;
                for(unsigned j=0;j<3;++j){
                    auto& s=issue.sources[j];
                    bool temp=(op.c>>(31-j))&1;
                    const auto raw=(op.c>>(16-8*j))&255;
                    check(s.raw==raw&&s.temporary==temp&&s.swizzle==((op.b>>(16-8*j))&255));
                    check(s.negative==bool((op.b>>(26-j))&1)&&s.absolute==bool(temp?raw&128:op.a&128));
                    check(s.relative==(!temp&&bool((op.b>>(preceding?30:31))&1)&&bool(op.b&(1u<<29))));
                    preceding+=!temp;
                }
            }
            for(unsigned trial=0;trial<64;++trial){
                ShaderUniforms u;ShaderVaryings in;
                for(auto& v:u.values)for(auto& x:v)x=float(int(rng()%513)-256)/128.f;
                for(auto& v:in)for(auto& x:v)x=float(int(rng()%257)-128)/64.f;
                ShaderBindings binding{&u};
                auto first=execute_program(*p,binding,trial,&in);
                auto second=execute_program(original,binding,trial,&in);
                check(equal(first,second));++cases;
            }
        }
    }
    std::printf("Decoded shader issue: %u vertex/fragment bitwise differential executions, all operands verified\n",cases);
}
