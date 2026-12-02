#include "vita_recomp/d3d_ring.hpp"
#include <cassert>
#include <cstdio>
#include <random>
using namespace vita_recomp;
int main(){
    GuestMemory m(64*1024);
    constexpr uint32_t device=0x20000000,done=device+16384,size=done+4+4;
    assert(m.commit(device,20480));
    m.store<uint32_t>(device+11024,done);
    m.store<uint32_t>(device+15312,0x31000000);
    m.store<uint32_t>(device+15340,0x2000);
    auto set=[&](uint32_t cur,uint32_t epoch,uint32_t consumed,uint32_t used){
        m.store<uint32_t>(device+15320,cur);m.store<uint32_t>(device+15324,epoch);
        m.store<uint32_t>(done+4,consumed);m.store<uint32_t>(device+15336,used);
    };
    std::mt19937 rand(12345);unsigned successes=0;
    for(unsigned i=0;i<20000;++i){
        const uint32_t cursor=0x30ff0000u+(rand()&0xffffu);
        const uint32_t alignment=1u<<(rand()%9),bytes=4*((rand()%250)+1);
        const uint32_t epoch=rand()%4,consumed=(uint32_t(0x30ff0000u+(rand()&0xffffu))&~3u)|(rand()%4);
        const auto begin=(cursor+alignment-1)&~(alignment-1);
        const uint32_t end=begin+bytes;
        const uint32_t distance=(epoch-consumed)&3u;
        bool expected=end<=0x31000000u&&(distance==0||(distance==1&&end<=(consumed&~3u)));
        set(cursor,epoch,consumed,0);m.store<uint32_t>(size,bytes);
        auto actual=fast_d3d_ring_allocate(m,device,1,size,alignment);
        assert(bool(actual)==expected);
        assert(m.load<uint32_t>(device+15320)==(expected?end:cursor));
        if(actual){assert(*actual==begin);++successes;}
        set(cursor,epoch,consumed,12);
        actual=fast_d3d_inline_allocate(m,device,bytes/4,alignment);
        assert(bool(actual)==expected);
        assert(m.load<uint32_t>(device+15320)==(expected?end:cursor));
        assert(m.load<uint32_t>(device+15336)==(expected?12+bytes:12));
    }
    set(0x30ff0000,0,0,0x2000);
    assert(!fast_d3d_inline_allocate(m,device,1,4));
    assert(m.load<uint32_t>(device+15320)==0x30ff0000);
    m.store<uint32_t>(device+13920,1);assert(!fast_d3d_inline_allocate(m,device,1,4));
    m.store<uint32_t>(device+13920,0);
    m.store<uint8_t>(device+11069,32);assert(fast_d3d_inline_allocate(m,device,1,4)==0);
    m.store<uint8_t>(device+11069,0);
    set(0x30ff0000,0,0,0);
    m.store<uint32_t>(device+13600,1);assert(!fast_d3d_ring_allocate(m,device,1,size,4));
    m.store<uint32_t>(device+13600,0);
    // A mode-zero request returns a chunk length, never mutates rptr.
    // Synthetic independent cases cover clipping, configured minimum,
    // secondary pressure and wrapping consumer epochs.
    unsigned chunk_hits=0;
    m.store<uint32_t>(device+15308,0x30ff0000);
    for(unsigned i=0;i<20000;++i){
        const uint32_t cursor=0x30ff0000u+(rand()&0xffffu);
        const uint32_t bytes=4*((rand()%250)+1),pref=4*((rand()%1024)+1);
        const uint32_t epoch=rand()%4,consumed=(uint32_t(0x30ff0000u+(rand()&0xffffu))&~3u)|(rand()%4);
        const uint32_t secondary=0x30ff0000u+(rand()&0x3ffcu);
        const uint32_t begin=(cursor+31)&~31u;
        const uint32_t end=std::min(0x31000000u,begin+std::max(bytes,pref));
        const uint32_t distance=(epoch-consumed)&3u;
        const bool expected=begin<=end&&end-begin>=bytes&&secondary-0x30ff0000u<=0x2000u&&
            (distance==0||(distance==1&&end<=(consumed&~3u)));
        set(cursor,epoch,consumed,0);m.store<uint32_t>(size,bytes);
        m.store<uint32_t>(device+15316,pref);m.store<uint32_t>(device+15328,secondary);
        auto result=fast_d3d_ring_allocate(m,device,0,size,4);
        assert(bool(result)==expected);
        assert(m.load<uint32_t>(device+15320)==cursor);
        assert(m.load<uint32_t>(size)==(expected?end-begin:bytes));
        if(result){assert(*result==begin);++chunk_hits;}
    }
    assert(chunk_hits>0);
    assert(!fast_d3d_ring_allocate(m,device,1,size,3));
    set(0,0,0,0);assert(!fast_d3d_ring_allocate(m,device,1,size,4));
    std::printf("M68 D3D ring: 60000 randomized transactions, %u inline and %u mode-zero reservations, boundary fallbacks PASS\n",successes,chunk_hits);
}
