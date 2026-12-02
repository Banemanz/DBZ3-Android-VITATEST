#pragma once
#include "guest_memory.hpp"
#include <optional>
#include <algorithm>

namespace vita_recomp {
// A reservation is a transaction: check the SDK's frontier, wrapping
// epoch, and consumer fence before publishing any guest-visible writes.
// Only the ordinary non-wrapping, already-available inline-data path is
// represented here; recovery, alternate devices and command-ring modes
// remain in the original SDK implementation.
struct D3dRingReservation {uint32_t begin,end;};
inline std::optional<D3dRingReservation> plan_d3d_inline_ring(
        const GuestMemory& m,uint32_t device,uint32_t bytes,uint32_t alignment){
    if(!device||device>UINT32_MAX-15344u||!bytes||(bytes&3)||!alignment||
       (alignment&(alignment-1))||alignment>65536u)return {};
    if(m.load<uint32_t>(device+13600))return {};
    const auto window=m.aot_window(device+15308,36,Access::read);
    const auto cursor=m.window_load<uint32_t>(window,12);
    if(!cursor)return {};
    const auto end=m.window_load<uint32_t>(window,4);
    const auto epoch=m.window_load<uint32_t>(window,16);
    const uint64_t start=(uint64_t(cursor)+alignment-1)&~uint64_t(alignment-1);
    const uint64_t next=start+bytes;
    if(next>end||start>UINT32_MAX||next>UINT32_MAX)return {};
    const auto completion=m.load<uint32_t>(device+11024);
    if(!completion||completion>UINT32_MAX-4u)return {};
    const auto consumed=m.load<uint32_t>(completion+4);
    const auto distance=(epoch-consumed)&3u;
    if(distance!=0&&(distance!=1||next>(consumed&~3u)))return {};
    return D3dRingReservation{uint32_t(start),uint32_t(next)};
}
// Ordinary even-mode chunk acquisition (the title's SDK path passes
// mode 2, often with a zero-length request for a default 56-word chunk).
// No cursor publication on this path. Only nonwrapping and ready fences.
inline std::optional<D3dRingReservation> plan_d3d_chunk(
        const GuestMemory& m,uint32_t device,uint32_t bytes){
    if(!device||device>UINT32_MAX-15344u||(bytes&3))return {};
    if(!bytes)bytes=56*4;
    const auto window=m.aot_window(device+15308,36,Access::read);
    uint64_t cursor=m.window_load<uint32_t>(window,12);
    if(!cursor){
        const auto initial=m.load<uint32_t>(device+48);
        if(!initial)return {};
        cursor=uint64_t(initial)+4;
    }
    const auto limit=m.window_load<uint32_t>(window,4);
    const auto chunk=m.window_load<uint32_t>(window,8)&~3u;
    const uint64_t begin=(cursor+31)&~uint64_t(31);
    const uint64_t requested_end=begin+std::max(bytes,chunk);
    if(begin>UINT32_MAX||requested_end>UINT32_MAX||begin>limit)return {};
    uint64_t end=std::min<uint64_t>(requested_end,limit);
    if(end-begin<bytes||end-begin>INT32_MAX||((end-begin)&3u))return {};
    const auto base=m.window_load<uint32_t>(window,0);
    const auto secondary=m.window_load<uint32_t>(window,20);
    if(secondary<base||secondary-base>INT32_MAX||
       ((secondary-base)&~3u)>m.window_load<uint32_t>(window,32))return {};
    const auto epoch=m.window_load<uint32_t>(window,16);
    // SDK's optional blocked frontier is meaningful only for its
    // current or immediately previous epoch. The latter still falls back.
    const auto frontier_window=m.aot_window(device+13600,8,Access::read);
    const auto frontier=m.window_load<uint32_t>(frontier_window,0);
    if(frontier){
        const auto distance=m.window_load<uint32_t>(frontier_window,4)-epoch;
        if(distance==UINT32_MAX)return {};
        if(!distance&&frontier<end){
            end=frontier;
            if(end<begin||end-begin<bytes||end-begin>INT32_MAX||((end-begin)&3u))return {};
        }
    }
    const auto completion=m.load<uint32_t>(device+11024);
    if(!completion||completion>UINT32_MAX-4u)return {};
    const auto consumed=m.load<uint32_t>(completion+4);
    const auto distance=(epoch-consumed)&3u;
    if(distance!=0&&(distance!=1||end>(consumed&~3u)))return {};
    return D3dRingReservation{uint32_t(begin),uint32_t(end)};
}
inline std::optional<uint32_t> fast_d3d_ring_allocate(GuestMemory& m,uint32_t device,
        uint32_t mode,uint32_t size_ptr,uint32_t alignment){
    if(mode!=0&&mode!=2&&!(mode&1))return {};
    auto bytes=m.load<uint32_t>(size_ptr);
    if(!(mode&1)){
        auto r=plan_d3d_chunk(m,device,bytes);
        if(!r)return {};
        m.check_write(size_ptr,4,1);
        m.store<uint32_t>(size_ptr,r->end-r->begin);
        return r->begin;
    }
    auto r=plan_d3d_inline_ring(m,device,bytes,alignment);
    if(!r)return {};
    m.check_write(device+15320,4,4);
    m.store<uint32_t>(device+15320,r->end);
    return r->begin;
}
inline std::optional<uint32_t> fast_d3d_inline_allocate(GuestMemory& m,uint32_t device,
        uint32_t words,uint32_t alignment){
    if(!device||device>UINT32_MAX-15344u)return {};
    if(m.load<uint8_t>(device+11069)&32u)return 0u;
    if(m.load<uint32_t>(device+13920)||words>UINT32_MAX/4)return {};
    const auto bytes=words*4;
    const uint64_t usage=uint64_t(m.load<uint32_t>(device+15336))+bytes;
    if(usage>m.load<uint32_t>(device+15340))return {};
    auto r=plan_d3d_inline_ring(m,device,bytes,alignment);
    if(!r)return {};
    // Preflight both writes so a fallback cannot reserve twice.
    m.check_write(device+15320,4,4);m.check_write(device+15336,4,4);
    m.store<uint32_t>(device+15320,r->end);
    m.store<uint32_t>(device+15336,uint32_t(usage));
    return r->begin;
}
}
