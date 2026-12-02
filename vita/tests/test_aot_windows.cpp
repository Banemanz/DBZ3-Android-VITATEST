#include "vita_recomp/guest_memory.hpp"
#include "vita_recomp/bridge.hpp"
#include "vita_recomp/completion_fence.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace vita_recomp;
using vita_recomp::render::CompletionFence;
namespace {
void require(bool yes,const char* what){if(!yes)throw std::runtime_error(what);}
template<class T> void op(GuestMemory& m,const GuestMemory::AotWindow& window,uint32_t delta,T value,bool store,bool optimized){
    if(store){if(optimized)m.window_store<T>(window,delta,value);else m.store<T>(window.origin+delta,value);}
    else require((optimized?m.window_load<T>(window,delta):m.load<T>(window.origin+delta))==value,"window load parity");
}
struct Observation {FaultCode fault=FaultCode::mmio;uint32_t addr=0;size_t size=0;std::array<uint64_t,3> result{};};
Observation execute(GuestMemory& m,uint32_t origin,bool optimized,bool write){
    const auto span=m.aot_window(origin,28,write?Access::write:Access::read);
    Observation out;
    try{
        out.result[0]=optimized?m.window_load<uint32_t>(span,0):m.load<uint32_t>(origin);
        if(write){if(optimized)m.window_store<uint64_t>(span,5,0x1029384756abcdefull);else m.store<uint64_t>(origin+5,0x1029384756abcdefull);}
        out.result[1]=optimized?m.window_load<uint16_t>(span,11):m.load<uint16_t>(origin+11);
        out.result[2]=optimized?m.window_load<uint64_t>(span,20):m.load<uint64_t>(origin+20);
    }catch(const Fault& f){out.fault=f.code();out.addr=f.address();out.size=f.size();}
    return out;
}
void same(const Observation& a,const Observation& b){require(a.fault==b.fault&&a.addr==b.addr&&a.size==b.size&&a.result==b.result,"ordered window fault/result");}
}
int main(){
    try{
        GuestMemory a(1<<20),b(1<<20);
        constexpr uint32_t base=0x10000;
        require(a.commit(base,8192)&&b.commit(base,8192),"RAM commit");
        require(a.alias(0x40000,base,8192)&&b.alias(0x40000,base,8192),"alias");
        std::mt19937 random(0x62);
        std::array<uint8_t,8192> initial{};
        for(auto& x:initial)x=uint8_t(random());
        a.write(base,initial.data(),initial.size());b.write(base,initial.data(),initial.size());
        unsigned fast=0,slow=0;
        for(unsigned i=0;i<65536;++i){
            uint32_t off=random()%8192,origin=(i&1?base:0x40000)+off;
            bool write=i&2;auto w=b.aot_window(origin,28,write?Access::write:Access::read);
            (w.data?fast:slow)++;
            same(execute(a,origin,false,write),execute(b,origin,true,write));
        }
        std::array<uint8_t,8192> x{},y{};a.read(base,x.data(),x.size());b.read(base,y.data(),y.size());
        require(x==y,"window stores exact including aliases");
        // A later protection fault must not erase earlier successful writes.
        require(a.protect(base+4096,4096,false)&&b.protect(base+4096,4096,false),"protect");
        for(unsigned i=0;i<64;++i)for(bool write:{false,true})
            same(execute(a,base+4096-32+i,false,write),execute(b,base+4096-32+i,true,write));
        require(a.unmap(base+4096,4096)&&b.unmap(base+4096,4096),"unmap");
        for(unsigned i=0;i<64;++i)same(execute(a,base+4096-32+i,false,true),execute(b,base+4096-32+i,true,true));
        require(!b.aot_window(0xfffffffcu,16,Access::read).data,"wrap rejected");
        // Preflight is non-observing for deferred physical RAM. Each actual
        // fallback access materializes through the authoritative slow path.
        GuestMemory c(1<<20);require(commit_physical(c,0x1000,4096),"physical commit");
        auto payload=std::make_shared<std::array<uint8_t,4096>>();payload->fill(0x5a);
        require(c.defer_physical(0x1000,4096,7,payload,[](uint8_t* dst,size_t size,const void* in,uint64_t){
            std::memcpy(dst,static_cast<const std::array<uint8_t,4096>*>(in)->data(),size);
        }),"deferred setup");
        auto w=c.aot_window(0xc0001000,28,Access::read);
        require(!w.data&&c.deferred_stats().materialized==0,"deferred preflight");
        require(c.window_load<uint32_t>(w,0)==0x5a5a5a5au&&c.deferred_stats().materialized==1,"deferred fallback");
        // Explicit endian mixed widths including one-byte/unaligned stores.
        auto q=b.aot_window(0x40000,32,Access::write);
        op<uint8_t>(b,q,0,0xa5,true,true);op<uint8_t>(b,q,0,0xa5,false,true);
        op<uint16_t>(b,q,1,0x1234,true,true);op<uint16_t>(b,q,1,0x1234,false,true);
        require(b.load<uint32_t>(0x40000)>>8==0xa51234u,"numeric endian");
        std::cout<<"AOT RAM WINDOW: "<<fast<<" fast, "<<slow<<" slow randomized fixtures; faults, alias, endian, deferred visibility passed\n";
        // Synthetic GPU state machine: no missing, stale, out-of-order or
        // partially completed generation may release a flight lease.
        uint32_t words[3]{};CompletionFence<3> f;
        require(!f.completed(1),"unattached");f.attach(words);
        unsigned tests=0;
        for(unsigned i=0;i<10000;++i){
            unsigned count=1+random()%3;std::array<uint32_t,3> stamp{};
            for(unsigned j=0;j<count;++j)stamp[j]=f.issue(j);
            require(!f.completed(count),"issued but not signaled");
            for(unsigned j=0;j<count;++j)words[j]=stamp[j]-1;
            require(!f.completed(count),"stale values");
            for(unsigned j=count;j-->0;){words[j]=stamp[j];require(f.completed_slot(j),"scoped producer completion");require(f.completed(count)==(j==0),"partial out-of-order completion");++tests;}
            f.retire();require(!f.completed(count),"retired old stamps");
        }
        std::cout<<"GXM NOTIFICATION MODEL: "<<tests<<" out-of-order transitions plus 10000 stale/retired generation checks passed\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
