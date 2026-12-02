#include "vita_recomp/guest_memory.hpp"
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <vector>
using namespace vita_recomp;
static void check(bool x,const char* what){if(!x)throw std::runtime_error(what);}
int main(){
    GuestMemory m(48*1024*1024);
    constexpr uint32_t start=0x10000000,extent=16*1024*1024;
    check(m.commit(start,extent),"flat allocation");
    check(m.alias(0xa0000000,start,extent),"flat alias");
    check(m.alias(0xc0000000,start,extent,false),"readonly alias");
    for(uint32_t off=0;off<extent;off+=4)m.store<uint32_t>(start+off,off^0x71b38d9a);
    uint64_t sum=0,expected=0;uint32_t seed=0x7cec2681;
    constexpr unsigned operations=12000000;
    auto t=std::chrono::steady_clock::now();
    for(unsigned i=0;i<operations;++i){
        seed=seed*1664525u+1013904223u;
        const uint32_t off=(seed>>6)&(extent-4);
        sum+=m.load<uint32_t>(0xa0000000+off);
    }
    const auto usec=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-t).count();
    seed=0x7cec2681;
    for(unsigned i=0;i<operations;++i){seed=seed*1664525u+1013904223u;expected+=((seed>>6)&(extent-4))^0x71b38d9a;}
    check(sum==expected,"flat alias values");
    check(m.load<uint32_t>(0xc0000004)==(4u^0x71b38d9a),"read-only alias reads");
    auto fails=[&](uint32_t address,FaultCode code,bool store){
        try{if(store)m.store<uint32_t>(address,9);else (void)m.load<uint32_t>(address);return false;}
        catch(const Fault& f){return f.code()==code;}
    };
    check(fails(0xc0000004,FaultCode::protection,true),"readonly alias writes fail");
    check(m.protect(start+4096,4096,false),"protect page");
    check(fails(start+4096,FaultCode::protection,true),"new protection visible");
    m.store<uint32_t>(0xa0001000,0xb8c7e2f1);
    check(m.load<uint32_t>(start+4096)==0xb8c7e2f1,"alias permission independent");
    check(m.unmap(0xa0001000,4096),"unmap alias");
    check(fails(0xa0001000,FaultCode::unmapped,false),"stale translation rejected");
    check(m.alias(0xa0001000,start+8192,4096),"remap new owner");
    check(m.load<uint32_t>(0xa0001000)==(8192u^0x71b38d9a),"remap updates translation");
    check(m.protect(start+4096,4096,true),"restore write permission");
    m.store<uint32_t>(start+4096,0x19c0ca5a);
    check(m.load<uint64_t>(start+4092)==(uint64_t(4092u^0x71b38d9a)<<32|0x19c0ca5a),"cross page checked path");
    // canonical physical aliases and deferred CPU observation (all three).
    constexpr uint32_t p=0x02000000,a=0xa0000000+p,c=0xc0000000+p,e=0xe0000000+p-4096;
    check(m.commit(a,4096)&&m.alias(c,a,4096)&&m.alias(e,a,4096),"physical aliases");
    auto payload=std::make_shared<uint8_t>(0x9a);
    auto writer=+[](uint8_t* dst,size_t n,const void* data,uint64_t){std::memset(dst,*static_cast<const uint8_t*>(data),n);};
    check(m.defer_physical(p,4096,1,payload,writer),"deferred alias set");
    check(m.deferred_stats().materialized==0,"no early materialization");
    check(m.load<uint32_t>(e)==0x9a9a9a9a&&m.load<uint32_t>(a)==0x9a9a9a9a&&m.load<uint32_t>(c)==0x9a9a9a9a,"deferred aliases materialize together");
    check(m.deferred_stats().materialized==1,"exactly one observation");
    check(m.defer_physical(p,4096,2,payload,writer),"deferred alias re-install");
    m.store<uint32_t>(c,0x11223344);
    check(m.load<uint32_t>(a)==0x11223344&&m.load<uint32_t>(e)==0x11223344&&m.deferred_stats().writes==1,"write materializes before write");
    std::printf("Flat memory: %u exact random alias reads, protection/remapping/cross-page/deferred checks PASS; %lld us, metadata %zu bytes\n",operations,(long long)usec,m.metadata_bytes());
}
