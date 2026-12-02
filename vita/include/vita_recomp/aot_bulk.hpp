#pragma once
#include "guest_memory.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>
namespace vita_recomp {
struct BulkCopy {unsigned count=0;uint64_t last=0;};
// Execute only complete, one-page iterations. No MMIO, deferred observations,
// protection faults, guest wrap, or host-alias overlap. The generated caller
// retains the original loop and exact checkpoint budget for rejected spans.
inline unsigned bulk_count(uint32_t first,unsigned unit,unsigned requested) noexcept {
    if(!requested||!unit||unit>16||first%unit)return 0;
    return std::min(requested,unsigned((GuestMemory::page_size-(first&(GuestMemory::page_size-1)))/unit));
}
template<class T> inline BulkCopy aot_bulk_copy(GuestMemory& m,uint32_t src,uint32_t dst,unsigned requested) noexcept {
    auto n=std::min(bulk_count(src,sizeof(T),requested),bulk_count(dst,sizeof(T),requested));
    if(n<2)return {};
    auto bytes=size_t(n)*sizeof(T);
    auto a=m.aot_window(src,bytes,Access::read),b=m.aot_window(dst,bytes,Access::write);
    if(!a.data||!b.data)return {};
    auto s=reinterpret_cast<uintptr_t>(a.data),d=reinterpret_cast<uintptr_t>(b.data);
    // Even disjoint virtual ranges can be physically aliased.
    if(s>=d? s-d<bytes:d-s<bytes)return {};
    T last;std::memcpy(&last,a.data+bytes-sizeof(T),sizeof(T));
    std::memcpy(b.data,a.data,bytes);
    if constexpr(sizeof(T)>1) {
        if constexpr(sizeof(T)==2)last=__builtin_bswap16(last);
        if constexpr(sizeof(T)==4)last=__builtin_bswap32(last);
        if constexpr(sizeof(T)==8)last=__builtin_bswap64(last);
    }
    return {n,uint64_t(last)};
}
template<class T,unsigned Words=1> inline unsigned aot_bulk_fill(GuestMemory& m,uint32_t dst,T value,unsigned requested) noexcept {
    constexpr unsigned unit=sizeof(T)*Words;
    unsigned n=bulk_count(dst,unit,requested);
    if(n<2)return 0;
    const size_t bytes=size_t(n)*unit;
    auto b=m.aot_window(dst,bytes,Access::write);
    if(!b.data)return 0;
    T raw=value;
    if constexpr(sizeof(T)==2)raw=__builtin_bswap16(raw);
    if constexpr(sizeof(T)==4)raw=__builtin_bswap32(raw);
    if constexpr(sizeof(T)==8)raw=__builtin_bswap64(raw);
    // Replicate exactly the big-endian word, even when the fill is not memset.
    const auto v=uint64_t(raw);
    if constexpr(sizeof(T)==1)std::memset(b.data,int(raw),bytes);
    else if(raw==T(T(v&255u)*T(~T(0)/255u)))std::memset(b.data,int(v&255u),bytes);
    else for(size_t at=0;at<bytes;at+=sizeof(T))std::memcpy(b.data+at,&raw,sizeof(T));
    return n;
}
struct BulkBlock128 {bool copied=false;uint64_t v112=0,v120=0,v128=0;};
inline BulkBlock128 aot_bulk_block128(GuestMemory& m,uint32_t src,uint32_t dst)noexcept{
    if((src|dst)&7u)return {};
    auto a=m.aot_window(src,128,Access::read),b=m.aot_window(dst,128,Access::write);
    if(!a.data||!b.data)return {};
    const auto s=reinterpret_cast<uintptr_t>(a.data),d=reinterpret_cast<uintptr_t>(b.data);
    if(s>=d?s-d<128:d-s<128)return {};
    auto load=[&](unsigned off){uint64_t v;std::memcpy(&v,a.data+off,8);return __builtin_bswap64(v);};
    BulkBlock128 v{true,load(104),load(112),load(120)};
    std::memcpy(b.data,a.data,128);
    return v;
}
}
