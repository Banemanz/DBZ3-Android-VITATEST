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
    const auto cursor=m.load<uint32_t>(device+15320);
    if(!cursor)return {};
    const auto end=m.load<uint32_t>(device+15312);
    const auto epoch=m.load<uint32_t>(device+15324);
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
// Ordinary mode-zero chunk acquisition. The SDK reserves at least its
// configured chunk size, clamps at the current end, and reports the
// available byte count to the caller. Mode zero does NOT advance the
// inline cursor; wrapping/recovery/blocking remain with the guest.
inline std::optional<D3dRingReservation> plan_d3d_chunk(
        const GuestMemory& m,uint32_t device,uint32_t bytes){
    if(!device||device>UINT32_MAX-15344u||!bytes||(bytes&3))return {};
    if(m.load<uint32_t>(device+13600))return {};
    const auto cursor=m.load<uint32_t>(device+15320);
    if(!cursor)return {};
    const auto limit=m.load<uint32_t>(device+15312);
    const auto chunk=m.load<uint32_t>(device+15316)&~3u;
    const uint64_t begin=(uint64_t(cursor)+31)&~uint64_t(31);
    const uint64_t requested_end=begin+std::max(bytes,chunk);
    if(begin>UINT32_MAX||requested_end>UINT32_MAX||begin>limit)return {};
    const uint64_t end=std::min<uint64_t>(requested_end,limit);
    if(end-begin<bytes||((end-begin)&3u))return {};
    const auto base=m.load<uint32_t>(device+15308);
    const auto secondary=m.load<uint32_t>(device+15328);
    if(secondary<base||secondary-base>m.load<uint32_t>(device+15340))return {};
    const auto completion=m.load<uint32_t>(device+11024);
    if(!completion||completion>UINT32_MAX-4u)return {};
    const auto consumed=m.load<uint32_t>(completion+4);
    const auto epoch=m.load<uint32_t>(device+15324);
    const auto distance=(epoch-consumed)&3u;
    if(distance!=0&&(distance!=1||end>(consumed&~3u)))return {};
    return D3dRingReservation{uint32_t(begin),uint32_t(end)};
}
inline std::optional<uint32_t> fast_d3d_ring_allocate(GuestMemory& m,uint32_t device,
        uint32_t mode,uint32_t size_ptr,uint32_t alignment){
    if(mode!=0&&!(mode&1))return {};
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
