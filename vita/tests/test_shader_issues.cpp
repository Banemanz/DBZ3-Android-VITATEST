#include "vita_recomp/xenos_program.hpp"
#include "vita_recomp/xenos_fetch.hpp"
#include "vita_recomp/native_vertex_cache.hpp"
#include "vita_recomp/render_core.hpp"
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
// Independent full/mini fetch call log. Verify exact decoded fields
// against the old instruction bit layout, not only cached-vs-uncached.
void fetch_cases(){
    unsigned cases=0;
    for(unsigned n=0;n<256;++n){
        const unsigned slot=n%96,format=n%2?57:36,mini_format=n%3?38:6;
        const int offset=int(n%31)-15,mini_offset=int(n%63)-31,exponent=int(n%64)-32;
        const unsigned stride=(n%64+1)*4,conversion=n%8;
        uint32_t va=(1u<<12)|(1u<<19)|((slot/3)<<20)|((slot%3)<<25);
        uint32_t vb=0xa88u|(format<<16)|(conversion<<12)|((unsigned(exponent)&63)<<24);
        uint32_t vc=(stride/4)|((unsigned(offset)&0x7fffff)<<8);
        uint32_t ma=(2u<<12)|(1u<<19)|(31u<<20)|(1u<<25);
        uint32_t mb=0x688u|(mini_format<<16)|(1u<<30);
        uint32_t mc=(unsigned(mini_offset)&0x7fffff)<<8;
        const auto words=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{
            1u|(3u<<12)|(5u<<16),0x2000u,0u,va,vb,vc,ma,mb,mc,
            62u|0x8000u|(15u<<16)|(50u<<26),0,(2u<<16)|(2u<<8)|(2u<<24)|(3u<<30)});
        std::string error;auto p=decode_program(words,true,error);check(bool(p));
        check(p->decoded_fetches.size()==3);
        const auto& f=p->decoded_fetches[0];const auto& m=p->decoded_fetches[1];
        check(f.slot==slot&&f.dest==1&&f.stride==stride&&f.offset==offset*4&&f.exponent==exponent&&f.format==format&&f.conversion==conversion);
        check(m.mini&&m.dest==2&&m.offset==mini_offset*4&&m.format==mini_format);
        struct Call{unsigned slot,index,stride;int offset;unsigned format,conversion;int exponent;};
        struct State{std::vector<Call> calls;};
        State a,b;ShaderUniforms u;
        auto cb=+[](const void* ctx,unsigned slot,uint32_t index,uint32_t stride,int32_t off,uint32_t fmt,uint8_t conv,int8_t exp){
            auto* state=const_cast<State*>(static_cast<const State*>(ctx));
            state->calls.push_back({slot,index,stride,off,fmt,conv,exp});
            return ShaderVec{float(index),float(off),float(fmt),1.f};
        };
        ShaderProgram old=*p;old.decoded_fetches.clear();
        for(unsigned index:{0u,1u,255u,65534u}){
            a.calls.clear();b.calls.clear();
            auto x=execute_program(*p,ShaderBindings{&u,&a,cb},index);
            auto y=execute_program(old,ShaderBindings{&u,&b,cb},index);
            check(equal(x,y)&&a.calls.size()==2&&b.calls.size()==2);
            for(unsigned j=0;j<2;++j){
                const auto& c=a.calls[j];const auto& d=b.calls[j];
                check(c.slot==slot&&c.index==index&&c.stride==stride&&c.offset==(j?mini_offset:offset)*4&&
                    c.format==(j?mini_format:format)&&c.conversion==(j?0:conversion)&&c.exponent==(j?0:exponent));
                check(c.slot==d.slot&&c.index==d.index&&c.stride==d.stride&&c.offset==d.offset&&
                    c.format==d.format&&c.conversion==d.conversion&&c.exponent==d.exponent);
            }
            ++cases;
        }
        // Explicit coordinate source, half-texel offsets, filtering,
        // predication skip and unnormalized flag for fragment fetch.
        const unsigned sx=n%4,sy=(n/4)%4,fs=n%32;
        const int ox=int(n%32)-16,oy=int((n/3)%32)-16;
        va=1u|(2u<<12)|(1u<<19)|(fs<<20)|(sx<<26)|(sy<<28)|(uint32_t(n&1)<<25);
        vb=0x688u|((n&1?1u:3u)<<12)|((n&2?0u:3u)<<14);
        vc=0x4000u|((unsigned(ox)&31)<<16)|((unsigned(oy)&31)<<21);
        auto ps=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{
            1u|(2u<<12)|(1u<<16),0x2000u,0u,va,vb,vc,
            0x8000u|(15u<<16)|(50u<<26),0,(2u<<16)|(2u<<8)|(2u<<24)|(3u<<30)});
        auto shader=decode_program(ps,false,error);check(bool(shader));
        const auto& t=shader->decoded_fetches[0];
        check(t.slot==fs&&t.coord_u==sx&&t.coord_v==sy&&t.offset_x2==ox&&t.offset_y2==oy&&t.unnormalized==bool(n&1));
        struct Sample{unsigned calls=0,slot=0;float u=0,v=0,x=0,y=0;int mag=0,min=0;bool unnormalized=false;};
        Sample sample;ShaderVaryings in{};in[0]={1,2,3,4};
        auto sampler=+[](const void* ctx,unsigned slot,float u,float v,int mag,int min,bool un,float x,float y){
            auto* s=const_cast<Sample*>(static_cast<const Sample*>(ctx));
            *s={s->calls+1,slot,u,v,x,y,mag,min,un};return ShaderVec{u,v,x,y};
        };
        auto result=execute_program(*shader,ShaderBindings{&u,&sample,nullptr,sampler},0,&in);
        check(sample.calls==1&&sample.slot==fs&&sample.u==in[0][sx]&&sample.v==in[0][sy]&&sample.x==.5f*ox&&sample.y==.5f*oy);
        check(sample.mag==(n&1?1:3)&&sample.min==(n&2?0:3)&&sample.unnormalized==bool(n&1));
        ShaderProgram oldps=*shader;oldps.decoded_fetches.clear();sample={};
        check(equal(result,execute_program(oldps,ShaderBindings{&u,&sample,nullptr,sampler},0,&in)));
        ++cases;
    }
    std::printf("M61 shader fetch: %u full/mini/fragment execution and independent operand checks PASS\n",cases);
}
void witness_cases(){
    // Real decoded full + mini vertex fetch, two nonoverlapping
    // portions of a large backing stream; not a mock fetch witness.
    const auto words=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{
        1u|(3u<<12)|(5u<<16),0x2000u,0u,
        (1u<<12)|(1u<<19),0x688u|(57u<<16),8u,
        (2u<<12)|(1u<<19),0x688u|(38u<<16)|(1u<<30),4u<<8,
        62u|0x8000u|(15u<<16)|(50u<<26),0,(2u<<16)|(2u<<8)|(2u<<24)|(3u<<30)});
    std::string reason;auto shader=decode_program(words,true,reason);check(bool(shader));
    check(shader->initial_register_mask==1);
    std::vector<uint8_t> bytes(2*1024*1024);
    std::vector<uint32_t> indices{1,17,49,64};
    ShaderUniforms uniforms;
    VertexFetch desc{0x100000,uint32_t(bytes.size()),0};
    std::vector<NativeVertexCache::Stream> streams{{0,desc,bytes.data()}};
    NativeVertexCache cache;NativeVertexCache::Witness witness;
    struct State {VertexFetch desc;const uint8_t* data;NativeVertexCache::Witness* witness;};
    State state{desc,bytes.data(),&witness};
    auto fetch=+[](const void* opaque,unsigned slot,uint32_t index,uint32_t stride,int32_t off,uint32_t fmt,uint8_t conv,int8_t exp){
        auto& s=*static_cast<const State*>(opaque);VertexFetchSpan span;
        auto v=read_vertex_fetch_bytes(s.data,s.desc,index,stride,off,fmt,0x688,conv,exp,&span);
        if(s.witness)s.witness->record(slot,span);
        return v;
    };
    for(unsigned idx:indices)for(unsigned w=0;w<8;++w){float x=float(idx+w+1);std::memcpy(bytes.data()+idx*32+w*4,&x,4);}
    NativeVertexCache::Key key{shader,uniforms,indices,streams,{},{}};
    std::vector<ShaderVertex> expected;
    for(auto idx:indices)expected.push_back(execute_program(*shader,ShaderBindings{&uniforms,&state,fetch},idx).vertex);
    check(witness.reads.size()==8);cache.remember_witness(key,expected,std::move(witness));state.witness=nullptr;
    check(cache.witness_entries==1&&cache.witness_bytes>0&&cache.witness_bytes<=128);
    for(unsigned n=0;n<256;++n){
        bytes[100000+n]^=1;auto got=cache.lookup(key);check(got&&got->size()==expected.size());
        for(unsigned i=0;i<indices.size();++i){
            const auto v=execute_program(*shader,ShaderBindings{&uniforms,&state,fetch},indices[i]).vertex;
            check(std::memcmp(&v,&(*got)[i],sizeof(ShaderVertex))==0);
        }
    }
    bytes[indices[1]*32+16]^=1;check(!cache.lookup(key));bytes[indices[1]*32+16]^=1;
    // Model-size worker partition, noncontiguous fetches, same actual
    // shader execution as the title/UI witness. Independently compare
    // full scalar output for every replay and every mutated region.
    cache.clear();indices.resize(384);
    expected.resize(indices.size());
    for(unsigned i=0;i<indices.size();++i){
        indices[i]=i*3+2;
        for(unsigned w=0;w<8;++w){float v=float(i+w+1)/16;std::memcpy(bytes.data()+indices[i]*32+w*4,&v,4);}
    }
    std::array<NativeVertexCache::Witness,3> partial;
    native_parallel_ranges_indexed(indices.size(),96,[&](unsigned lane,size_t first,size_t last){
        State local{desc,bytes.data(),&partial[lane]};
        for(size_t i=first;i<last;++i)
            expected[i]=execute_program(*shader,ShaderBindings{&uniforms,&local,fetch},indices[i]).vertex;
    });
    for(unsigned i=1;i<3;++i)partial[0].merge(std::move(partial[i]));
    check(partial[0].valid&&partial[0].reads.size()==indices.size()*2);
    cache.remember_witness(key,expected,std::move(partial[0]));
    check(cache.lookup(key));
    for(unsigned n=0;n<64;++n){
        bytes[100000+n]^=1;
        auto got=cache.lookup(key);check(got);
        for(unsigned i=0;i<indices.size();++i){
            const auto v=execute_program(*shader,ShaderBindings{&uniforms,&state,fetch},indices[i]).vertex;
            check(std::memcmp(&v,&(*got)[i],sizeof(v))==0);
        }
    }
    for(unsigned index:{0u,127u,128u,255u,256u,383u}){
        bytes[indices[index]*32+16]^=1;check(!cache.lookup(key));bytes[indices[index]*32+16]^=1;
    }
    std::puts("M76 worker witness: 384 vertices, 64 exact replays and 24576 independent shader executions; every worker-boundary mutation rejected");
    std::puts("M75 real shader witness: 256 changing unrelated writes, 1024 independent executions and visible mutation rejection PASS");
}
void scalar_liveness_cases(){
    // PS defined unconditionally, optionally overwritten under a guest
    // boolean and per-instruction predicate, then used in an export.
    // A final dead scalar transcendental exposes actual dead computation.
    // Two CF groups (four 48-bit records), ALU starts at group 2.
    auto cf=[](unsigned addr,unsigned count,unsigned hi){return std::pair{uint32_t(addr|(count<<12)),uint32_t(hi)};};
    auto a=cf(2,1,0x1000),b=cf(3,1,0x3400),c=cf(4,2,0x2000);
    auto words=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{
        a.first,a.second|(b.first<<16),(b.first>>16)|(b.second<<16),
        c.first,c.second,0,
        0u,0u,0u, // PS = c0.x + c0.w
        14u<<26,1u<<28,1u, // optionally PS = exp2(c1.w) if !predicate
        0x8000u|(15u<<20)|(1u<<26),0u,2u, // scalar export c2.w + PS
        49u<<26,0u,3u // dead cos(c3.w)
    });
    std::string error;auto p=decode_program(words,false,error);check(bool(p)&&p->ops.size()==4);
    check(p->decoded_issues[0].scalar_live&&p->decoded_issues[1].scalar_live&&
          p->decoded_issues[2].scalar_live&&!p->decoded_issues[3].scalar_live&&
          !p->decoded_issues[3].source_read_mask);
    ShaderProgram original=*p;original.decoded_issues.clear();
    for(unsigned n=0;n<1024;++n){
        ShaderUniforms u;u.values[0].fill(float(n%31)/32);u.values[1].fill(float(n%19)/16);
        u.values[2].fill(float(n%23)/32);u.values[3].fill(123.f);
        u.booleans[0]=n&1;
        auto x=execute_program(*p,ShaderBindings{&u},0),y=execute_program(original,ShaderBindings{&u},0);
        check(equal(x,y));
    }
    std::printf("M63 scalar liveness: 1024 conditional PS chains, dead transcendental and masks PASS\n");
}
void vertex_simd_cases(){
    std::mt19937 rng(0x70);unsigned checked=0;
    for(unsigned vop:{0u,1u,11u,15u,16u,17u})for(unsigned mask=1;mask<16;++mask){
        for(unsigned n=0;n<256;++n){
            // Explicit raw constant operands, swizzles and modifiers.
            uint32_t a=62u|0x8000u|(mask<<16)|(50u<<26);
            uint32_t b=(uint32_t(rng())&0x07ffffffu);
            if(n&1)b&=0x07000000u; // direct identity-swizzle SIMD admission
            uint32_t c=(vop<<24)|(1u<<16)|(2u<<8)|3u;
            auto words=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{
                1u|(1u<<12),0x2000u,0u,a,b,c});
            std::string error;auto p=decode_program(words,true,error);check(bool(p));
            ShaderUniforms u;for(unsigned k=1;k<=3;++k)for(auto& x:u.values[k]){
                if(n%7==0){uint32_t raw=rng();std::memcpy(&x,&raw,4);}
                else x=float(int(rng()%257)-128)/16.f;
            }
            // Undefined NaN payload bits can differ by host SIMD lane
            // order; the conservative admission must fall back for them.
            ShaderBindings bind{&u};
            check(equal(execute_program(*p,bind,0,nullptr,false),execute_program(*p,bind,0,nullptr,true)));
            ++checked;
        }
    }
    std::printf("VERTEX SIMD: %u matrix/vector ALU exact differential cases PASS\n",checked);
}
void float_fetch_cases(){
    // 4 native float layouts, all endian permutations and signed zeros.
    const unsigned lanes[]={0,1,3,2};
    const std::array<float,4> original{-.0f,1.125f,-17.25f,1023.5f};
    unsigned cases=0;
    for(unsigned endian=0;endian<4;++endian)for(unsigned fmt:{36u,37u,38u,57u}){
        auto count=fmt==36?1u:fmt==37?2u:fmt==38?4u:3u;
        std::array<uint8_t,32> data{};
        for(unsigned j=0;j<count;++j){uint32_t bits;std::memcpy(&bits,&original[j],4);for(unsigned k=0;k<4;++k)data[4*j+(k^lanes[endian])]=uint8_t(bits>>(8*k));}
        VertexFetch f{0,32,endian};
        auto got=read_vertex_fetch_bytes(data.data(),f,0,16,0,fmt,0x688);
        ShaderVec expected{};std::copy_n(original.begin(),count,expected.begin());
        check(bits_equal(got,expected));++cases;
    }
    std::printf("M61 native float vertex fetch: %u endian/layout checks PASS\n",cases);
}
}
int main(){
    fetch_cases();witness_cases();float_fetch_cases();scalar_liveness_cases();vertex_simd_cases();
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
            ShaderProgram dense=*p;dense.initial_register_mask=UINT64_MAX;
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
                check(equal(first,second));
                check(equal(first,execute_program(dense,binding,trial,&in)));
                if(vertex)check(equal(first,execute_program(*p,binding,trial,&in,true)));
                ++cases;
            }
        }
    }
    std::printf("Decoded shader issue: %u vertex/fragment bitwise differential executions, all operands verified\n",cases);
}
