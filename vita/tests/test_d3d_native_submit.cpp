#include "vita_recomp/d3d_native_submit.hpp"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <random>
#include <vector>
#ifdef VITA_D3D_OWNER_ORACLE
#include "dbz3_pch.h"
DECLARE_REX_FUNC(sub_8223E7C8);
DECLARE_REX_FUNC(sub_8223EB60);
DECLARE_REX_FUNC(sub_8223EA08);
DECLARE_REX_FUNC(sub_8223E888);
DECLARE_REX_FUNC(sub_8223BA00);
DECLARE_REX_FUNC(sub_8223BF08);
DECLARE_REX_FUNC(sub_8223BA00_tail);
DECLARE_REX_FUNC(sub_8223BF08_tail);
static unsigned tail_hits=0;
bool vita_d3d_test_tail(unsigned role,PPCContext& ctx,uint8_t* base){
    using namespace vita_recomp;
    auto& m=Execution<PPCContext>::from(base).memory;
    auto r=role==7?native_d3d_begin_tail(m,ctx.r31.u32,ctx.r30.u32,ctx.r28.u32,
        ctx.r22.u32,ctx.r23.u32,ctx.r24.u32):
        native_d3d_indexed_tail(m,ctx.r31.u32,ctx.r3.u32,ctx.r24.u32,
        ctx.r22.u32,ctx.r17.u32,ctx.r21.u32,ctx.r19.u32);
    if(!r)return false;
    if(role==7)ctx.r3.u64=r->result;
    ++tail_hits;return true;
}
#endif
using namespace vita_recomp;
namespace {
constexpr uint32_t dev=0x20000000,done=dev+0x5000,index_object=dev+0x6000,stack=dev+0xf000;
constexpr uint32_t cmd=0xa0100000,inline_data=0xa0200000;
std::mt19937_64 rng(0xb78d3d);
void maps(GuestMemory& m){
    assert(m.commit(dev,0x10000)&&m.commit(cmd,0x10000)&&m.commit(inline_data,0x10000));
}
void setup(GuestMemory& m,unsigned align){
    std::array<uint32_t,0x4000/4> data;
    for(auto& x:data)x=uint32_t(rng());
    m.write(dev,data.data(),sizeof(data));
    for(unsigned x=0;x<=40;x+=8)m.store<uint64_t>(dev+x,0);
    m.store<uint32_t>(dev+48,cmd+align*4);
    m.store<uint32_t>(dev+52,cmd+0x8000);m.store<uint32_t>(dev+56,cmd+0x7000);
    m.store<uint32_t>(dev+11024,done);m.store<uint8_t>(dev+11068,0);m.store<uint8_t>(dev+11069,0);m.store<uint8_t>(dev+11072,0);
    m.store<uint32_t>(done+4,0);
    m.store<uint32_t>(dev+13600,0);m.store<uint32_t>(dev+13920,0);
    m.store<uint32_t>(dev+15308,inline_data);m.store<uint32_t>(dev+15312,inline_data+0x10000);
    m.store<uint32_t>(dev+15316,256);m.store<uint32_t>(dev+15320,inline_data+128+align*4);
    m.store<uint32_t>(dev+15324,0);m.store<uint32_t>(dev+15328,inline_data);
    m.store<uint32_t>(dev+15332,cmd);m.store<uint32_t>(dev+15336,0);m.store<uint32_t>(dev+15340,0x10000);
    m.store<uint32_t>(dev+12812,index_object);m.store<uint32_t>(index_object,uint32_t(rng()));
    m.store<uint32_t>(index_object+24,inline_data+0x4000);
    m.store<uint32_t>(dev+13072,0);m.store<uint8_t>(dev+12904,8);m.store<uint8_t>(dev+12264,8);
    std::array<uint8_t,0x8000> blank;blank.fill(0xab);m.write(cmd,blank.data(),blank.size());
}
uint64_t mask(unsigned i){return i==0?UINT64_MAX:i==1?1:i==2?0xaaaaaaaaaaaaaaaaull:rng();}
void dirty(GuestMemory& m,unsigned i){
    // Random valid dirty fields with special linkage paths masked out.
    m.store<uint64_t>(dev,i%3?mask(i%17):0);
    m.store<uint64_t>(dev+8,i%4?mask(i%19):0);
    m.store<uint64_t>(dev+16,(rng()&0x03ffffffffffffffull)&~uint64_t{0x1e0000});
    m.store<uint64_t>(dev+24,rng());
    m.store<uint64_t>(dev+32,rng());
}
std::vector<uint32_t> scalar_upload(const GuestMemory& m,uint32_t cursor,uint64_t mask_,uint32_t reg,uint32_t src,unsigned group,unsigned align){
    std::vector<uint32_t> out;
    auto append=[&](uint32_t w){out.push_back(w);cursor+=4;};
    // Reference: traverse each group once, recording runs in a separate
    // vector and constructing their headers from the exact word count.
    std::vector<unsigned> enabled;
    for(unsigned i=0;i<64;++i)if((mask_>>(63-i))&1)enabled.push_back(i);
    for(size_t k=0;k<enabled.size();){
        unsigned first=enabled[k],n=1;
        while(k+n<enabled.size()&&enabled[k+n]==first+n)++n;
        while((cursor+8)%align)append(0x80000000u);
        append(((n*group-1)<<16)|(reg+first*group));
        for(unsigned j=first*group;j<(first+n)*group;++j)append(m.load<uint32_t>(src+j*4));
        k+=n;
    }
    return out;
}
void check_words(GuestMemory& m,uint32_t first,const std::vector<uint32_t>& expected){
    for(unsigned i=0;i<expected.size();++i)assert(m.load<uint32_t>(first+4+i*4)==expected[i]);
    assert(m.load<uint32_t>(first+4+expected.size()*4)==0xababababu);
}
#ifdef VITA_D3D_OWNER_ORACLE
void clone(GuestMemory& dst,GuestMemory& src){
    dst.write(dev,src.raw_read(dev,0x7000),0x7000);
    dst.write(cmd,src.raw_read(cmd,0x8000),0x8000);
}
void equal(GuestMemory& a,GuestMemory& b,unsigned kind,unsigned trial){
    for(unsigned i=0;i<0x4000;i+=4)if(a.load<uint32_t>(dev+i)!=b.load<uint32_t>(dev+i)){
        std::fprintf(stderr,"owner mismatch kind=%u trial=%u device +%u native=%08x sdk=%08x\n",kind,trial,i,a.load<uint32_t>(dev+i),b.load<uint32_t>(dev+i));std::abort();}
    for(unsigned i=0;i<0x8000;i+=4)if(a.load<uint32_t>(cmd+i)!=b.load<uint32_t>(cmd+i)){
        std::fprintf(stderr,"owner mismatch kind=%u trial=%u packet +%u native=%08x sdk=%08x\n",kind,trial,i,a.load<uint32_t>(cmd+i),b.load<uint32_t>(cmd+i));std::abort();}
}
void private_oracle(){
    GuestMemory m(0x40000);maps(m);
    auto exec=std::make_unique<Execution<PPCContext>>(0x40000);maps(exec->memory);
    unsigned checked=0;uint64_t nw=0;double old_us=0,new_us=0;
    for(unsigned kind=0;kind<6;++kind)for(unsigned i=0;i<1024;++i){
        setup(m,i%4);if(kind>=4)dirty(m,i);
        auto mm=mask(i%19);
        if(kind==2)mm&=0xffffffff00000000ull;
        if(kind==3)mm&=0xfc00000000000000ull;
        if(!mm)mm=uint64_t{1}<<63;
        clone(exec->memory,m);
        PPCContext ctx{};ctx.r1.u64=stack;ctx.r3.u64=dev;
        ctx.lr=0x80000000;
        std::optional<D3dNativeSubmission> result;
        auto start=std::chrono::steady_clock::now();
        if(kind<4){
            result=native_d3d_upload(m,dev,D3dUpload(kind),mm,0x4000,dev+1920);
            ctx.r4.u64=mm;ctx.r5.u64=0x4000;ctx.r6.u64=dev+1920;
        }else if(kind==4){
            const unsigned count=3+3*(i%64);
            result=native_d3d_begin(m,dev,4,count,32);
            ctx.r4.u64=4;ctx.r5.u64=count;ctx.r6.u64=32;
        }else{
            result=native_d3d_indexed(m,dev,4,7,i,3+3*(i%64));
            ctx.r4.u64=4;ctx.r5.u64=7;ctx.r6.u64=i;ctx.r7.u64=3+3*(i%64);
        }
        auto middle=std::chrono::steady_clock::now();
        if(!result){std::fprintf(stderr,"native unexpectedly rejected kind=%u trial=%u\n",kind,i);std::abort();}
        switch(kind){
        case 0:sub_8223E7C8(ctx,exec->token());break;
        case 1:sub_8223EB60(ctx,exec->token());break;
        case 2:sub_8223EA08(ctx,exec->token());break;
        case 3:sub_8223E888(ctx,exec->token());break;
        case 4:sub_8223BA00(ctx,exec->token());assert(ctx.r3.u32==result->result);break;
        case 5:sub_8223BF08(ctx,exec->token());break;
        }
        auto end=std::chrono::steady_clock::now();
        new_us+=std::chrono::duration<double,std::micro>(middle-start).count();
        old_us+=std::chrono::duration<double,std::micro>(end-middle).count();
        equal(m,exec->memory,kind,i);++checked;nw+=result->words;
        if(i==1023)std::printf("M78 private SDK oracle kind=%u: 1024 complete device + packet comparisons PASS\n",kind);
    }
    std::printf("M78 private oracle: %u executions, %llu packet words; original %.2f ms, native %.2f ms, %.2fx (host, excludes fixture setup/compare)\n",checked,(unsigned long long)nw,old_us/1000,new_us/1000,old_us/new_us);
    // Run the *actual original allocator, upload and linkage prelude* on
    // both sides; one branch is instrumented at the precise late label.
    auto tail=std::make_unique<Execution<PPCContext>>(0x40000);maps(tail->memory);
    unsigned whole_rejects=0;
    for(unsigned kind=0;kind<2;++kind)for(unsigned i=0;i<1024;++i){
        setup(m,i%4);dirty(m,i);
        // The previous whole-Begin gate rejects stride changes with dirty
        // registers. Actual linkage remains unchanged when no stream
        // override object exists, so the SDK can reach the continuation.
        if(!kind&&i%2)m.store<uint8_t>(dev+12904,4);
        clone(exec->memory,m);clone(tail->memory,m);
        std::array<uint8_t,512> clean_stack{};
        exec->memory.write(stack-512,clean_stack.data(),clean_stack.size());
        tail->memory.write(stack-512,clean_stack.data(),clean_stack.size());
        const unsigned count=3+3*(i%64);
        if(!kind&&i%2){assert(!native_d3d_begin(m,dev,4,count,32));++whole_rejects;}
        PPCContext a{},b{};a.r1.u64=stack;a.r3.u64=dev;a.r4.u64=4;
        a.lr=0x80000000;
        if(!kind){a.r5.u64=count;a.r6.u64=32;}else{a.r5.u64=7;a.r6.u64=i;a.r7.u64=count;}
        b=a;auto before=tail_hits;
        if(!kind){sub_8223BA00(a,exec->token());sub_8223BA00_tail(b,tail->token());assert(a.r3.u64==b.r3.u64);}
        else{sub_8223BF08(a,exec->token());sub_8223BF08_tail(b,tail->token());}
        assert(tail_hits==before+1&&a.r1.u64==b.r1.u64&&a.lr==b.lr);
        equal(tail->memory,exec->memory,6+kind,i);
        // Compare the real nonvolatile guest stack and restored registers.
        assert(std::memcmp(tail->memory.raw_read(stack-512,512),exec->memory.raw_read(stack-512,512),512)==0);
    }
    std::printf("M79 SDK continuation oracle: %u exact device/packet/stack comparisons, %u original whole-Begin gate rejections\n",tail_hits,whole_rejects);

}
#endif
}
int main(){
    GuestMemory m(0x40000);maps(m);
    unsigned checks=0;
    for(unsigned kind=0;kind<4;++kind)for(unsigned i=0;i<1024;++i){
        setup(m,i%4);
        uint64_t mm=mask(i%19);if(kind==2)mm&=0xffffffff00000000ull;if(kind==3)mm&=0xfc00000000000000ull;
        if(!mm)mm=1ull<<63;
        const auto first=m.load<uint32_t>(dev+48);std::vector<uint32_t> expected;
        if(kind==0||kind==1)expected=scalar_upload(m,first,mm,0x4000,dev+1920,kind?16:1,kind?16:4);
        else if(kind==2){expected=scalar_upload(m,first,mm,0x4800,dev+1152,6,8);expected.insert(expected.end(),{0x25000,0,0x25000,0});}
        else{
            expected={8199,m.load<uint32_t>(dev+10396),2609,65536,0x10a2f,0,4096,0xc0043c00,3,2609,0,0x80000000,8};
            auto tail=scalar_upload(m,first+4*expected.size(),mm,9096,dev+10272,4,8);expected.insert(expected.end(),tail.begin(),tail.end());
        }
        auto r=native_d3d_upload(m,dev,D3dUpload(kind),mm,0x4000,dev+1920);
        assert(r&&r->words==expected.size()&&m.load<uint32_t>(dev+48)==first+4*expected.size());
        check_words(m,first,expected);++checks;
    }
    for(unsigned i=0;i<1024;++i){
        setup(m,i%4);const auto first=m.load<uint32_t>(dev+48),ptr=(m.load<uint32_t>(dev+15320)+15)&~15u;
        auto r=native_d3d_begin(m,dev,4,6,32);
        assert(r&&r->result==ptr&&r->words==16);
        uint32_t phys=(ptr&0x1fffffff)+(((ptr>>20)+512)&0x1000);
        const unsigned sel=m.load<uint8_t>(dev+12563),ctrl=(m.load<uint8_t>(dev+12498+sel)|(sel?256:0))&319;
        check_words(m,first,{0x2102,0,0x548ba,m.load<uint32_t>(dev+1896),m.load<uint32_t>(dev+1900),m.load<uint32_t>(dev+1904),m.load<uint32_t>(dev+1908),phys|3,0x100000c2,0x25000,0,0,0,0xc0012201,ctrl,0x60084});
        assert(m.load<uint32_t>(dev+48)==first&&m.load<uint32_t>(dev+13844)==first+64&&m.load<uint32_t>(dev+13848)==ptr&&m.load<uint32_t>(dev+13856)==48&&m.load<uint64_t>(dev+24)==1);
        assert(m.load<uint32_t>(dev+15320)==ptr+192&&m.load<uint32_t>(dev+15336)==192);
        setup(m,i%4);auto dfirst=m.load<uint32_t>(dev+48);auto flags=m.load<uint32_t>(index_object);
        const bool wide=flags>>31;const uint32_t addr=inline_data+0x4000+(wide?4:2)*i;
        const uint32_t p=(addr&0x1fffffff)+(((addr>>20)+512)&0x1000);
        const unsigned s=m.load<uint8_t>(dev+12563),c=(m.load<uint8_t>(dev+12498+s)|(s?256:0))&319;
        r=native_d3d_indexed(m,dev,4,7,i,6);
        assert(r&&r->words==7&&m.load<uint32_t>(dev+48)==dfirst+28);
        check_words(m,dfirst,{0x2102,7,0xc0032201,c,0x60004u|(wide?2048u:0),p,(std::rotl(flags,1)&0xc0000000u)|(wide?12u:6u)});
        checks+=2;
    }
    // Failed plans must not mutate any device or command bytes.
    for(unsigned i=0;i<256;++i){
        setup(m,i%4);dirty(m,i);
        m.store<uint32_t>(dev+52,cmd+32);m.store<uint32_t>(dev+56,cmd+28);
        std::vector<uint8_t> before(0x4000),output(0x8000);
        m.read(dev,before.data(),before.size());m.read(cmd,output.data(),output.size());
        assert(!native_d3d_begin(m,dev,4,6,32)&&!native_d3d_indexed(m,dev,4,0,0,6));
        assert(std::memcmp(before.data(),m.raw_read(dev,before.size()),before.size())==0&&std::memcmp(output.data(),m.raw_read(cmd,output.size()),output.size())==0);
        ++checks;
    }
    for(unsigned i=0;i<256;++i){
        setup(m,i%4);
        // Corrupt draw resource points into the mutable device shadow.
        // The original would read it after dirty-state publication; the
        // native transaction cannot speculate from pre-publication bytes.
        m.store<uint32_t>(dev+12812,dev+8);
        auto old=m.load<uint32_t>(dev+48);
        assert(!native_d3d_indexed(m,dev,4,0,0,6)&&m.load<uint32_t>(dev+48)==old);
        m.store<uint32_t>(dev+12812,index_object);
        m.store<uint8_t>(dev+11068,1);
        assert(!native_d3d_indexed(m,dev,4,0,0,6)&&!native_d3d_begin(m,dev,4,6,32));
        m.store<uint8_t>(dev+11068,0);
        m.store<uint64_t>(dev+16,0x80000u);
        assert(!native_d3d_indexed(m,dev,4,0,0,6)&&!native_d3d_begin(m,dev,4,6,32));
        assert(m.load<uint32_t>(dev+48)==old&&m.load<uint32_t>(old+4)==0xababababu);
        checks+=3;
    }
    std::printf("M78 native SDK packet transactions: %u synthetic comparisons PASS\n",checks);
    for(unsigned i=0;i<1024;++i){
        setup(m,i%4);
        auto first=m.load<uint32_t>(dev+48),ptr=(m.load<uint32_t>(dev+15320)+15)&~15u;
        // Preserve every bit of the already flushed SDK state and do not
        // perform another ring allocation or update the delayed frontier.
        const auto mask_before=rng()&~uint64_t{1};
        m.store<uint64_t>(dev+24,mask_before);
        auto r=native_d3d_begin_tail(m,dev,first,ptr,48,4,6);
        assert(r&&r->words==16&&r->result==ptr);
        assert(m.load<uint64_t>(dev+24)==(mask_before|1)&&m.load<uint32_t>(dev+48)==first&&
               m.load<uint32_t>(dev+15336)==0&&m.load<uint32_t>(dev+13844)==first+64);
        assert(m.load<uint32_t>(first+64)==0x60084u);
        setup(m,i%4);first=m.load<uint32_t>(dev+48);m.store<uint64_t>(dev+16,mask_before);
        r=native_d3d_indexed_tail(m,dev,first,index_object,4,7,i,6);
        assert(r&&r->words==7&&m.load<uint32_t>(dev+48)==first+28&&m.load<uint64_t>(dev+16)==mask_before);
        // Rejected tail must leave both existing device and command bytes
        // untouched; no rollback of the original prefix is necessary.
        auto old=first+28;
        m.store<uint8_t>(dev+11068,1);
        assert(!native_d3d_begin_tail(m,dev,old,ptr,48,4,6)&&
               !native_d3d_indexed_tail(m,dev,old,index_object,4,7,i,6));
        assert(m.load<uint32_t>(old+4)==0xababababu&&m.load<uint32_t>(dev+48)==old);
        m.store<uint8_t>(dev+11068,0);m.store<uint32_t>(dev+52,old+16);m.store<uint32_t>(dev+56,old+12);
        assert(!native_d3d_indexed_tail(m,dev,old,index_object,4,7,i,6)&&m.load<uint32_t>(old+4)==0xababababu);
    }
    std::puts("M79 SDK continuations: 5120 synthetic success/rejection comparisons PASS");

#ifdef VITA_D3D_OWNER_ORACLE
    private_oracle();
#endif
}
