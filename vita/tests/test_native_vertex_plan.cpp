#include "vita_recomp/xenos_program.hpp"
#include <array>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <stdexcept>
using namespace vita_recomp;
using namespace vita_recomp::render;
namespace {
using Op=std::array<uint32_t,3>;
void check(bool x,const char* why){if(!x)throw std::runtime_error(why);}
bool equal(const ShaderResult& a,const ShaderResult& b){
    return a.position_mask==b.position_mask&&a.color_mask==b.color_mask&&a.discarded==b.discarded&&
        !std::memcmp(&a.vertex,&b.vertex,sizeof(a.vertex))&&!std::memcmp(&a.color,&b.color,sizeof(a.color));
}
std::shared_ptr<const ShaderProgram> program(const std::vector<Op>& ops,unsigned seq=0){
    check(ops.size()<=6,"fixture clause limit");
    std::vector<uint32_t> words{1u|(uint32_t(ops.size())<<12)|(seq<<16),0x2000u,0u};
    for(auto op:ops)words.insert(words.end(),op.begin(),op.end());
    std::string error;auto p=decode_program(std::make_shared<const std::vector<uint32_t>>(words),true,error);
    check(bool(p),"decode fixture");return p;
}
Op alu(unsigned v,unsigned s,unsigned dest,unsigned vm,unsigned sm,uint32_t b,uint32_t src,unsigned scalar_dest=0,bool ex=false){
    return {uint32_t(dest|(scalar_dest<<8)|(ex?0x8000:0)|(vm<<16)|(sm<<20)|(s<<26)),b,(src&0xe0ffffffu)|(v<<24)};
}
struct Calls {
    std::vector<std::array<int,7>> calls;
    bool record=true;
};
ShaderVec fetch(const void* ctx,unsigned slot,uint32_t idx,uint32_t stride,int32_t off,uint32_t fmt,uint8_t conv,int8_t exp){
    auto& s=*const_cast<Calls*>(static_cast<const Calls*>(ctx));
    if(s.record)s.calls.push_back({int(slot),int(idx),int(stride),off,int(fmt),conv,exp});
    return {float(idx%101)/64.f,float(off)/32.f,float(fmt)/64.f,1.f};
}
void compare(const ShaderProgram& p,const NativeVertexPlan& plan,const ShaderUniforms& u,unsigned idx){
    Calls a,b;
    std::feclearexcept(FE_ALL_EXCEPT);
    auto reference=execute_program(p,{&u,&a,fetch},idx);
    auto flags=std::fetestexcept(FE_ALL_EXCEPT);
    std::feclearexcept(FE_ALL_EXCEPT);
    auto actual=execute_native_vertex(plan,{&u,&b,fetch},idx);
    const auto gotflags=std::fetestexcept(FE_ALL_EXCEPT);
    check(equal(reference,actual),"native result bit mismatch");
    check(a.calls==b.calls,"native fetch sequence mismatch");
    check(flags==gotflags,"native FP exception mismatch");
    Calls c;
    check(equal(reference,execute_program(p,{&u,&c,fetch},idx,nullptr,true))&&a.calls==c.calls,
          "native reference SIMD parity");
}
void differential(){
    std::mt19937 rng(0x773d);
    constexpr unsigned vectors[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,28,29};
    constexpr unsigned scalars[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,40,42,43,44,45,46,47,48,49,50};
    unsigned cases=0;
    for(unsigned n=0;n<4096;++n){
        auto random=[&](){return uint32_t(rng());};
        auto a=alu(vectors[n%26],scalars[(n/26)%45],1,1+random()%15,random()%16,random()&~(1u<<28),random(),2);
        auto b=alu(vectors[random()%26],scalars[random()%45],62,random()%16,random()%16,random()&~(1u<<28),random(),0,true);
        // Explicit temporary sources, register overlap and masks. The
        // third operation reads both paired results and scalar previous.
        auto c=alu(vectors[random()%26],1,3,random()%16,random()%16,random()&~(1u<<28),0xe0010200u,0,true);
        if(n&1)a[0]|=1u<<24;
        if(n&2)b[0]|=1u<<25;
        if(n&4)b[0]|=0x4000;
        if(n&8)c[0]|=0x4000;
        if(n&16)a[0]|=128;
        if(n&32)b[1]|=1u<<28;
        if(n&64)c[1]|=1u<<28;
        auto p=program({a,b,c});
        ShaderUniforms u;
        for(auto& v:u.values)for(auto& x:v)x=float(int(random()%1025)-512)/128;
        // One exceptional input at a time; signed zero, subnormals,
        // infinities, NaNs, and exact saturation/reciprocal edge cases.
        if(n%3==0){
            const uint32_t candidates[]={0x80000000u,1u,0x80000001u,0x7f800000u,0xff800000u,0x7fc05933u,0x00800000u,0x7f7fffffu,0x7f805933u};
            uint32_t bits=candidates[(n/3)%9];
            auto ci=a[2]&255u;
            std::memcpy(&u.values[ci][n%4],&bits,4);
        }
        auto plan=prepare_native_vertex(*p,u);check(bool(plan),"static native admission");
        auto accelerated=prepare_native_vertex(*p,u,true);check(bool(accelerated),"SIMD native plan");
        auto reusable=prepare_native_vertex_template(*p,true);check(bool(reusable),"M81 reusable native shader");
        for(unsigned idx:{0u,1u,89u,157u}){
            compare(*p,*plan,u,idx);
            check(equal(execute_program(*p,{&u},idx),execute_native_vertex(*accelerated,{&u},idx)),"compiled native SIMD exact result");
            ++cases;
            // Change the live bank after the template is compiled, including
            // exceptional operands already installed by the differential.
            compare(*p,*reusable,u,idx);
        }
        u.values[n%512][n%4]=float(n%11)/7.f;
        compare(*p,*reusable,u,n%157);
    }
    std::printf("M77 native vertex: %u bitwise paired-ALU, fetch and FP-flag differential executions\n",cases);
}
void fetch_and_control(){
    unsigned checked=0;
    for(unsigned n=0;n<256;++n){
        const unsigned slot=n%96;
        Op a{(1u<<12)|(1u<<19)|((slot/3)<<20)|((slot%3)<<25),0x688u|(57u<<16)|((n%8)<<12),8u};
        Op b{(2u<<12)|(1u<<19),0x688u|(38u<<16)|(1u<<30),((unsigned(n%13)-6u)&0x7fffff)<<8};
        // Full and mini reads, paired scalar with vector source 3, PS
        // chaining, overlapping destination and partial constant exports.
        auto c=alu(11,42,2,15,5,0x03000000u,0xe0010201u,2);
        auto d=alu(15,1,62,7,8,0,0xe0020102u,0,true);
        auto e=alu(2,50,1,15,0,0,0xc0020100u,0,true);
        auto p=program({a,b,c,d,e},5);
        ShaderUniforms u;u.values[1]={.25f,.5f,.75f,1.f};
        auto native=prepare_native_vertex(*p,u);check(bool(native),"full/mini native admission");
        for(unsigned idx:{0u,1u,255u,65534u}){compare(*p,*native,u,idx);++checked;}
        auto bad=program({a,alu(29,50,62,15,0,0,0,0,true)},1);
        auto dynamic=prepare_native_vertex(*bad,u);check(bool(dynamic),"dynamic address compiled");
        compare(*bad,*dynamic,u,n);++checked;
        bad=program({a,alu(2,27,62,15,0,0,0,0,true)},1);
        dynamic=prepare_native_vertex(*bad,u);check(bool(dynamic),"dynamic predicate compiled");
        compare(*bad,*dynamic,u,n);++checked;
        // Predicated full fetch skipped, mini must not be admitted.
        a[1]|=1u<<31;a[2]|=1u<<31;
        bad=program({a,b,d},5);check(!prepare_native_vertex(*bad,u),"orphan mini rejected");
        // A statically false predicate clause and a boolean-conditioned
        // execution are resolved per immutable uniform snapshot.
        auto op=alu(2,50,62,15,0,0,0,0,true);
        std::vector<uint32_t> words{2u|(1u<<12),0x3400u,0,3u|(1u<<12),0x2000u,0,
            op[0],op[1],op[2],d[0],d[1],d[2]};
        // The conditional clause above is a segment that may run, with
        // unconditional end in second CF group.
        std::string error;auto cond=decode_program(std::make_shared<const std::vector<uint32_t>>(words),true,error);
        check(bool(cond),"conditional decode");
        u.booleans[0]=n&1;
        auto bound=prepare_native_vertex(*cond,u);check(bool(bound),"conditional native plan");
        compare(*cond,*bound,u,n);++checked;
        // Plans retain constants, not pointers to the mutable uniform bank.
        const auto old=execute_native_vertex(*bound,{&u},n);
        u.values[0].fill(17.f);u.booleans[0]^=1;
        check(equal(old,execute_native_vertex(*bound,{&u},n)),"immutable uniform snapshot");
        auto reusable=prepare_native_vertex_template(*cond);
        check(bool(reusable),"M81 live boolean template");
        compare(*cond,*reusable,u,n);
        u.booleans[0]^=1;u.values[0].fill(-3.f);
        compare(*cond,*reusable,u,n);
    }
    std::printf("M77 native fetch/control: %u exact executions, dynamic a0/predicate, orphan mini fallback and bound snapshot\n",checked);
}
void dynamic_predication(){
    unsigned checked=0;
    auto pred=alu(2,27,0,0,0,64u,1u<<29);
    auto early=alu(2,50,62,15,0,0,0x00010100,0,true);
    Op fetchop{(1u<<12)|(1u<<19),0x688u|(57u<<16)|(1u<<31),4};
    auto output=alu(2,50,62,15,0,1u<<28,0xc0010100,0,true);
    // Two CF groups: scalar predicate, conditional end when true,
    // else a predicated false full fetch and position export.
    const uint32_t lo=3u|(1u<<12);
    std::vector<uint32_t> words{2u|(1u<<12),0x1000u|(lo<<16),(lo>>16)|(0x6400u<<16),
        4u|(2u<<12)|(1u<<16),0x2000u,0};
    for(auto op:{pred,early,fetchop,output})words.insert(words.end(),op.begin(),op.end());
    std::string error;auto p=decode_program(std::make_shared<const std::vector<uint32_t>>(words),true,error);
    check(bool(p),"dynamic CF decode");
    ShaderUniforms u;u.values[1]={1.f,2.f,3.f,4.f};
    auto plan=prepare_native_vertex(*p,u);check(bool(plan),"dynamic CF native admission");
    for(unsigned n=0;n<2048;++n){compare(*p,*plan,u,n%128);++checked;}
    Calls c;
    auto r=execute_native_vertex(*plan,{&u,&c,fetch},0);
    check(c.calls.empty()&&r.position_mask==15,"conditional end skips subsequent fetch");
    r=execute_native_vertex(*plan,{&u,&c,fetch},17);
    check(c.calls.size()==1&&r.position_mask==15,"false predicate executes fallthrough fetch");
    std::printf("M77 dynamic CF: %u conditional-end/predicated fetch and ALU differentials\n",checked);
}
void palette_addressing(){
    ShaderUniforms u;
    unsigned checked=0;
    // Actual relative addressing from the vertex stream, including
    // negative/out-of-bank indices, rounding, scalar-over-vector a0
    // priority, relative source-3 pairs, and dynamic constant swizzles.
    for(unsigned n=0;n<512;++n){
        auto a=alu(29,n%3==0?23:n%3==1?24:50,1,15,0,0,0x00000102u);
        auto b=alu(11,42,2,15,15,0xe3000000u,0x00030705u,2);
        auto c=alu(15,1,62,7,8,0xe0000000u,0x00090201u,0,true);
        auto p=program({a,b,c});
        for(unsigned j=0;j<512;++j)u.values[j]={float(j)/32,float(j)/64,float(j)/128,float(j)/256};
        u.values[0][3]=float(int(n)-256)+.5f;
        u.values[2][3]=float(int(511-n)-256)+.25f;
        auto plan=prepare_native_vertex(*p,u);check(bool(plan),"relative palette admission");
        compare(*p,*plan,u,n);++checked;
        auto reusable=prepare_native_vertex_template(*p);check(bool(reusable),"M81 palette template");
        compare(*p,*reusable,u,n);
        u.values[0][3]*=-1;
        compare(*p,*reusable,u,n);
    }
    std::printf("M77 dynamic palette: %u independent a0 and relative constant differentials\n",checked);
}
void benchmark(){
    // Representative mesh: two fetches, mul/mad, dot, masked position.
    // No title assets. Compare the same changing vertex sequence and
    // complete shader output, with plan construction included per draw.
    Op a{(1u<<12)|(1u<<19),0x688u|(57u<<16),8u};
    Op b{(2u<<12)|(1u<<19),0x688u|(38u<<16)|(1u<<30),4u<<8};
    auto p=program({a,b,alu(1,50,3,15,0,0,0x80010100u),
        alu(11,50,3,15,0,0,0xc0030202u),
        alu(15,50,62,7,0,0,0x80030300u,0,true),
        alu(0,50,62,8,0,0,0x80030300u,0,true)},5);
    ShaderUniforms u;u.values[1]={.5f,.5f,.5f,.5f};u.values[2]={.125f,.25f,.5f,.75f};u.values[3]={1.f,2.f,3.f,4.f};
    Calls calls;calls.record=false;ShaderBindings binding{&u,&calls,fetch};
    constexpr unsigned count=2048,draws=96;
    auto plan=prepare_native_vertex(*p,u);check(bool(plan),"bench plan");
    for(unsigned i=0;i<count;++i)check(equal(execute_program(*p,binding,i),execute_native_vertex(*plan,binding,i)),"bench parity");
    using Clock=std::chrono::steady_clock;
    auto trial=[&](bool native){
        float checksum=0;
        auto start=Clock::now();
        for(unsigned d=0;d<draws;++d){
            u.values[1][0]=.5f+float(d%17)/32;
            auto bound=native?prepare_native_vertex(*p,u,true):nullptr;
            for(unsigned i=0;i<count;++i){
                auto r=native?execute_native_vertex(*bound,binding,i):execute_program(*p,binding,i,nullptr,true);
                checksum+=r.vertex.position[0];
            }
        }
        return std::pair{std::chrono::duration<double,std::milli>(Clock::now()-start).count(),checksum};
    };
    (void)trial(false);(void)trial(true);
    auto old=trial(false),now=trial(true);
    check(old.second==now.second,"benchmark checksum");
    std::printf("M77 native mesh: %u vertices, old %.2f ms, native %.2f ms, %.2fx (Linux host, compile included)\n",
        count*draws,old.first,now.first,old.first/now.first);
    auto reusable=prepare_native_vertex_template(*p,true);check(bool(reusable),"M81 reusable UI shader");
    constexpr unsigned ui_draws=48000;
    auto ui_trial=[&](bool native){
        float checksum=0;auto start=Clock::now();
        for(unsigned d=0;d<ui_draws;++d){
            u.values[1][0]=.5f+float(d%17)/32;
            for(unsigned i=0;i<4;++i){
                auto r=native?execute_native_vertex(*reusable,binding,i):execute_program(*p,binding,i,nullptr,true);
                checksum+=r.vertex.position[0];
            }
        }
        return std::pair{std::chrono::duration<double,std::milli>(Clock::now()-start).count(),checksum};
    };
    (void)ui_trial(false);(void)ui_trial(true);
    auto ui_old=ui_trial(false),ui_new=ui_trial(true);
    check(ui_old.second==ui_new.second,"M81 UI changing uniform checksum");
    std::printf("M81 native UI: %u changing four-vertex draws, one compiled template: old %.2f ms, native %.2f ms, %.2fx (Linux host)\n",
        ui_draws,ui_old.first,ui_new.first,ui_old.first/ui_new.first);
}
}
int main(){differential();fetch_and_control();dynamic_predication();palette_addressing();benchmark();}
