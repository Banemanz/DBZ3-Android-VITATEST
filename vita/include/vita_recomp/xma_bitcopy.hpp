#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
namespace vita_recomp {
// Copy MSB-first bits from two validated packet payload spans. Second
// span starts after its 32-bit header. Caller supplies a zeroed output.
// Byte-shift extraction has constant work per output byte, not per bit.
inline void xma_copy_bits(uint8_t* dst,const uint8_t* src,unsigned pos,unsigned count,unsigned dst_bit){
    while(count){
        const unsigned shift=dst_bit&7;
        const unsigned n=std::min(count,8u-shift);
        const unsigned j=pos>>3, offset=pos&7;
        unsigned value=unsigned(src[j])<<8;
        if(offset+n>8)value|=src[j+1];
        value=(value>>(16-offset-n))&((1u<<n)-1);
        dst[dst_bit>>3]|=uint8_t(value<<(8-shift-n));
        count-=n;pos+=n;dst_bit+=n;
    }
}
}
