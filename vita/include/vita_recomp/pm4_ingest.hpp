#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace vita_recomp::pm4_ingest {
// Only ordinary shadow banks, never control, scratch or coherence registers.
inline bool shader_bank(uint32_t first,uint32_t count) noexcept {
    const uint64_t end=uint64_t(first)+count;
    return count&&((first>=0x4000&&end<=0x4800)||
                   (first>=0x4800&&end<=0x48c0)||
                   (first>=0x4900&&end<=0x4928));
}
inline void be_words(const uint8_t* p,uint32_t* out,uint32_t n) noexcept {
    for(uint32_t i=0;i<n;++i){
        const auto* q=p+size_t(i)*4;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        uint32_t v;
        std::memcpy(&v,q,4);
        out[i]=__builtin_bswap32(v);
#else
        out[i]=uint32_t(q[0])<<24|uint32_t(q[1])<<16|uint32_t(q[2])<<8|q[3];
#endif
    }
}
// At most two contiguous pieces of a validated circular command stream.
// The callback performs the actual checked memory access; no raw pointer is retained.
template<class Copy> void ring_words(uint32_t capacity,uint32_t cursor,uint32_t offset,
                                    uint32_t n,uint32_t* out,Copy copy){
    if(!capacity||cursor>=capacity||uint64_t(offset)+n>capacity)
        throw std::invalid_argument("PM4 ring copy range");
    if(!n)return;
    const uint32_t start=uint32_t((uint64_t(cursor)+offset)%capacity);
    const uint32_t first=std::min(n,capacity-start);
    copy(start,first,out);
    if(first<n)copy(0,n-first,out+first);
}
template<unsigned Bytes,unsigned Mode> void index_words(const uint8_t* p,uint32_t* out,
        uint32_t n,uint32_t offset,uint32_t lo,uint32_t hi) noexcept {
    static_assert((Bytes==2||Bytes==4)&&Mode<4);
    constexpr unsigned mask=Mode==0?0:Mode==1?1:Mode==2?3:2;
    for(uint32_t i=0;i<n;++i){
        uint32_t v=0;
        for(unsigned j=0;j<Bytes;++j)v|=uint32_t(p[(i*Bytes+j)^mask])<<(8*j);
        out[i]=std::clamp((v+offset)&0xffffffu,lo,hi);
    }
}
inline void indices(const uint8_t* p,uint32_t* out,uint32_t n,unsigned bytes,unsigned mode,
                    uint32_t offset,uint32_t lo,uint32_t hi){
    if(mode>3||(bytes!=2&&bytes!=4)||lo>hi)throw std::invalid_argument("PM4 index format");
    if(!p){for(uint32_t i=0;i<n;++i)out[i]=std::clamp((i+offset)&0xffffffu,lo,hi);return;}
    if(bytes==2){switch(mode){case 0:return index_words<2,0>(p,out,n,offset,lo,hi);case 1:return index_words<2,1>(p,out,n,offset,lo,hi);case 2:return index_words<2,2>(p,out,n,offset,lo,hi);default:return index_words<2,3>(p,out,n,offset,lo,hi);}}
    switch(mode){case 0:return index_words<4,0>(p,out,n,offset,lo,hi);case 1:return index_words<4,1>(p,out,n,offset,lo,hi);case 2:return index_words<4,2>(p,out,n,offset,lo,hi);default:return index_words<4,3>(p,out,n,offset,lo,hi);}
}
}
