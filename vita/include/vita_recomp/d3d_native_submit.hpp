#pragma once
#include "guest_memory.hpp"
#include "d3d_ring.hpp"
#include <array>
#include <bit>
#include <cstring>
#include <optional>

namespace vita_recomp {
// Native XDK 21119 immediate-context PM4 encoder. This is a bounded
// transaction, not a second GPU or substitute for the completion protocol.
// Device state, packet bytes and reservations are published only after every
// source, destination and allocator frontier has been checked. Exceptional
// recording, shader setup, ring growth and split draws retain the SDK.
enum class D3dUpload {registers, constants, fetch, special};
struct D3dNativeSubmission {
    uint32_t result=0,words=0;
};
namespace d3d_submit_detail {
inline bool overlaps(const void* a,size_t an,const void* b,size_t bn) noexcept {
    auto x=reinterpret_cast<uintptr_t>(a),y=reinterpret_cast<uintptr_t>(b);
    return x<=y ? y-x<an : x-y<bn;
}
inline void put32(uint8_t* p,uint32_t v) noexcept {
    if constexpr(std::endian::native==std::endian::little)v=std::byteswap(v);
    std::memcpy(p,&v,4);
}
inline void put64(uint8_t* p,uint64_t v) noexcept {
    if constexpr(std::endian::native==std::endian::little)v=std::byteswap(v);
    std::memcpy(p,&v,8);
}
inline uint32_t physical(uint32_t a) noexcept {
    return (a&0x1fffffffu)+(((a>>20)+512u)&0x1000u);
}
inline constexpr uint32_t device_bytes=15344;
struct PacketBatch {
    // More than two full 4 KiB constant banks, 32 fetch descriptors,
    // all other dirty register classes, headers, padding and a draw.
    static constexpr size_t capacity=16384;
    const GuestMemory& m;
    uint32_t first,hard,soft;
    size_t used=0,source_count=0;
    struct Source {const uint8_t* p;size_t n;};
    std::array<Source,192> sources;
    std::array<uint8_t,capacity> data;
    PacketBatch(const GuestMemory& mem,uint32_t start,uint32_t limit,uint32_t frontier):
        m(mem),first(start),hard(limit),soft(frontier){}
    uint32_t cursor()const noexcept {return first+uint32_t(used);}
    bool room(size_t n)const noexcept {
        return n<=capacity-used&&uint64_t(first)+used+n<hard;
    }
    bool word(uint32_t v) noexcept {
        if(!room(4))return false;
        put32(data.data()+used,v);used+=4;return true;
    }
    template<class... T> bool words(T... v) noexcept {return (word(uint32_t(v))&&...);}
    bool copy(uint32_t src,size_t n,unsigned align){
        if(!room(n)||source_count==sources.size()||uint64_t(src)+n>GuestMemory::address_limit)return false;
        auto* p=m.raw_read(src,n,align);
        sources[source_count++]={p,n};
        std::memcpy(data.data()+used,p,n);used+=n;return true;
    }
    bool pad(unsigned alignment) noexcept {
        // A type-0 data header must end immediately before the requested
        // data alignment. The SDK pads with real type-2 NOP words.
        while((cursor()+8u)&(alignment-1))if(!word(0x80000000u))return false;
        return true;
    }
    bool run(uint32_t reg,uint32_t src,unsigned groups,unsigned stride_words,unsigned alignment){
        const unsigned n=groups*stride_words;
        if(!n||n>0x4000u||reg>0x7fffu||reg+n>0x8000u||
           !pad(alignment)||!word(((n-1u)<<16)|reg))return false;
        return copy(src,size_t(n)*4,alignment);
    }
    bool upload(uint64_t mask,uint32_t reg,uint32_t src,unsigned stride_words,unsigned alignment){
        if(!mask)return true;
        // MSB index selects a register/constant group; maximal consecutive
        // runs are represented by a single type-0 packet.
        for(unsigned i=0;i<64;){
            if(!(mask&(uint64_t{1}<<(63-i)))){++i;continue;}
            unsigned j=i+1;while(j<64&&(mask&(uint64_t{1}<<(63-j))))++j;
            uint64_t at=uint64_t(src)+i*stride_words*4u,r=uint64_t(reg)+i*stride_words;
            if(at>UINT32_MAX||r>UINT32_MAX||!run(uint32_t(r),uint32_t(at),j-i,stride_words,alignment))return false;
            i=j;
        }
        return true;
    }
    bool fetch(uint32_t d,uint64_t mask){
        if(!mask)return true;
        // Fetch descriptors are six registers, 8-byte data alignment.
        return upload(mask,0x4800u,d+1152,6,8)&&words(0x00025000u,0u,0x00025000u,0u);
    }
    bool special(uint32_t d,uint64_t mask){
        if(!mask)return true;
        if(cursor()>soft)return false;
        // SDK's special four-word groups require an index-window setup
        // before writing the masked registers.
        return words(8199u,m.load<uint32_t>(d+10396),2609u,65536u,0x00010a2fu,0u,4096u,
                     0xc0043c00u,3u,2609u,0u,0x80000000u,8u)&&
            upload(mask,9096u,d+10272,4,8);
    }
    uint8_t* prepare(GuestMemory& mem,const uint8_t* device)const {
        if(!used)return nullptr;
        auto* dst=mem.raw_write(first+4,used,4);
        if(overlaps(dst,used,device,device_bytes))return nullptr;
        for(size_t i=0;i<source_count;++i)if(overlaps(dst,used,sources[i].p,sources[i].n))return nullptr;
        return dst;
    }
};
inline bool valid_device(uint32_t d)noexcept{return d&&!(d&3)&&d<=UINT32_MAX-device_bytes;}
inline bool valid_cursor(uint32_t cursor,uint32_t hard,uint32_t soft)noexcept{
    return cursor&&!(cursor&3)&&!(hard&3)&&!(soft&3)&&cursor<hard&&soft<=hard;
}
inline uint64_t top(uint64_t mask,unsigned shift,unsigned n) noexcept {
    return std::rotl(mask,int(shift))&(~uint64_t{0}<<(64-n));
}
// Ordinary dirty-state registers, excluding unproven shader linkage /
// resource synchronization. The same encoder serves Begin and Indexed.
inline bool emit_dirty(PacketBatch& b,uint32_t d,bool begin,unsigned stride){
    auto& m=b.m;
    uint64_t vs=m.load<uint64_t>(d),ps=m.load<uint64_t>(d+8),r=m.load<uint64_t>(d+16);
    uint64_t fetch=m.load<uint64_t>(d+24),other=m.load<uint64_t>(d+32);
    if(begin){
        fetch&=~uint64_t{1};
        if(stride/4!=m.load<uint8_t>(d+12264)&&m.load<uint32_t>(d+13072))r|=0x80000u;
        // Stride-sensitive linkage/stream state must use the real SDK
        // helpers; not enough to upload old register shadows.
        if(stride/4!=m.load<uint8_t>(d+12904)&&r)return false;
    }
    if((r&0x001e0000u)||(r&m.load<uint64_t>(d+40)))return false;
    if((other>>62)&&(m.load<uint8_t>(d+11072)&0xc0u))return false;
    if(!b.upload(vs,0x4000,d+1920,16,16)||!b.upload(ps,0x4400,d+6016,16,16))return false;
    if(!b.upload(top(r,52,12),8704,d+10548,1,4)||
       !b.upload(top(r,47,5),8576,d+10528,1,4)||
       !b.upload(top(r,6,16),8192,d+10368,1,4)||
       !b.upload(top(r,22,21),8448,d+10444,1,4))return false;
    if(!b.fetch(d,top(fetch,32,32))||
       !b.upload(top(fetch,9,21),8832,d+10596,1,4))return false;
    if(!b.upload(top(other,18,8),9088,d+10832,1,4)||
       !b.special(d,top(other,9,6))||
       ((other&(uint64_t{1}<<56))&&!b.upload(0xffffffffff000000ull,18688,d+10112,1,4))||
       !b.upload(top(other,26,38),8960,d+10680,1,4))return false;
    return b.cursor()<=b.soft;
}
inline uint32_t draw_control(const GuestMemory& m,uint32_t d){
    const auto i=m.load<uint8_t>(d+12563);
    return (uint32_t(m.load<uint8_t>(d+12498+i))|(i?0x100u:0u))&0x13fu;
}
inline void clear_dirty(uint8_t* d,bool begin)noexcept{
    put64(d,0);put64(d+8,0);put64(d+16,0);put64(d+24,begin?1:0);put64(d+32,0);
}
}
// Standalone native state-upload helpers. They admit only a whole
// contiguous transaction; no partial upload when the SDK needs a rollover.
inline std::optional<D3dNativeSubmission> native_d3d_upload(GuestMemory& m,uint32_t d,D3dUpload kind,
        uint64_t mask,uint32_t reg=0,uint32_t src=0){
    using namespace d3d_submit_detail;
    if(!valid_device(d)||!mask)return {};
    const auto* dp=m.raw_read(d,device_bytes,4);
    auto old=m.load<uint32_t>(d+48),hard=m.load<uint32_t>(d+52),soft=m.load<uint32_t>(d+56);
    if(!valid_cursor(old,hard,soft))return {};
    PacketBatch b(m,old,hard,soft);
    bool ok=false;
    switch(kind){
    case D3dUpload::registers:ok=b.upload(mask,reg,src,1,4);break;
    case D3dUpload::constants:ok=b.upload(mask,reg,src,16,16);break;
    case D3dUpload::fetch:ok=b.fetch(d,mask);break;
    case D3dUpload::special:ok=b.special(d,mask);break;
    }
    if(!ok)return {};
    auto* cursor=m.raw_write(d+48,4,4);auto* dst=b.prepare(m,dp);
    if(!dst)return {};
    // Source/destination aliasing the published cursor also changes the
    // original serial semantics, so reject before any write.
    for(size_t i=0;i<b.source_count;++i)if(overlaps(cursor,4,b.sources[i].p,b.sources[i].n))return {};
    std::memcpy(dst,b.data.data(),b.used);put32(cursor,b.cursor());
    return D3dNativeSubmission{0,uint32_t(b.used/4)};
}
inline std::optional<D3dNativeSubmission> native_d3d_begin(GuestMemory& m,uint32_t d,
        uint32_t primitive,uint32_t count,uint32_t stride){
    using namespace d3d_submit_detail;
    if(!valid_device(d)||primitive>63||!count||count>65535||!stride||(stride&3)||stride>1020||
       uint64_t(count)*stride>0x03fffffcu||(m.load<uint8_t>(d+11068)&0x81u)||
       (m.load<uint8_t>(d+11069)&32u)||m.load<uint32_t>(d+13920))return {};
    const uint32_t bytes=count*stride,words=bytes/4;
    auto ring=plan_d3d_inline_ring(m,d,bytes,16);
    const uint64_t usage=uint64_t(m.load<uint32_t>(d+15336))+bytes;
    if(!ring||usage>m.load<uint32_t>(d+15340))return {};
    const auto old=m.load<uint32_t>(d+48),hard=m.load<uint32_t>(d+52),soft=m.load<uint32_t>(d+56);
    if(!valid_cursor(old,hard,soft))return {};
    auto* dp=m.raw_write(d,device_bytes,4);
    PacketBatch b(m,old,hard,soft);
    if(!emit_dirty(b,d,true,stride))return {};
    const auto state_end=b.cursor();
    if(!b.words(0x2102u,0u,0x000548bau,m.load<uint32_t>(d+1896),m.load<uint32_t>(d+1900),
                m.load<uint32_t>(d+1904),m.load<uint32_t>(d+1908),physical(ring->begin)|3u,
                0x10000002u|((words<<2)&0x03fffffcu),0x00025000u,0u,0u,0u,
                0xc0012201u,draw_control(m,d),(count<<16)|primitive|128u))return {};
    auto* dst=b.prepare(m,dp);
    if(!dst)return {};
    auto* inline_data=m.raw_write(ring->begin,bytes,16);
    if(overlaps(dst,b.used,inline_data,bytes)||overlaps(dp,device_bytes,inline_data,bytes))return {};
    std::memcpy(dst,b.data.data(),b.used);
    clear_dirty(dp,true);put32(dp+48,state_end);put32(dp+13844,b.cursor());
    put32(dp+13848,ring->begin);put32(dp+13856,words);
    put32(dp+15320,ring->end);put32(dp+15336,uint32_t(usage));
    return D3dNativeSubmission{ring->begin,uint32_t(b.used/4)};
}
inline std::optional<D3dNativeSubmission> native_d3d_indexed(GuestMemory& m,uint32_t d,
        uint32_t primitive,uint32_t base_vertex,uint32_t first_index,uint32_t count){
    using namespace d3d_submit_detail;
    if(!valid_device(d)||primitive>63||!count||count>65535||(m.load<uint8_t>(d+11068)&0x81u))return {};
    const uint32_t index=m.load<uint32_t>(d+12812);
    if(!index||index>UINT32_MAX-28u)return {};
    const auto* index_source=m.raw_read(index,28,4);
    const auto flags=m.load<uint32_t>(index),base=m.load<uint32_t>(index+24);
    bool wide=(flags&0x80000000u)!=0;
    const uint64_t address=uint64_t(base)+uint64_t(first_index)*(wide?4u:2u);
    if(address>UINT32_MAX)return {};
    const auto old=m.load<uint32_t>(d+48),hard=m.load<uint32_t>(d+52),soft=m.load<uint32_t>(d+56);
    if(!valid_cursor(old,hard,soft))return {};
    auto* dp=m.raw_write(d,device_bytes,4);
    if(overlaps(index_source,28,dp,device_bytes))return {};
    PacketBatch b(m,old,hard,soft);
    if(!emit_dirty(b,d,false,0)||
       !b.words(0x2102u,base_vertex,0xc0032201u,draw_control(m,d),(count<<16)|primitive|(wide?2048u:0u),
                physical(uint32_t(address)),((count*(wide?2u:1u))&0xffffffu)|(std::rotl(flags,1)&0xc0000000u)))return {};
    auto* dst=b.prepare(m,dp);
    if(!dst||overlaps(dst,b.used,index_source,28))return {};
    std::memcpy(dst,b.data.data(),b.used);clear_dirty(dp,false);put32(dp+48,b.cursor());
    return D3dNativeSubmission{0,uint32_t(b.used/4)};
}
// Continuation after the *real* SDK has flushed dirty state, handled
// linkage, and reserved the inline region (Begin) / rolled the ring
// (Indexed). Do not reserve twice or clear any already-published state.
// Local packet arrays avoid the full transaction's 16 KiB stack scratch.
inline std::optional<D3dNativeSubmission> native_d3d_begin_tail(GuestMemory& m,uint32_t d,
        uint32_t cursor,uint32_t ptr,uint32_t words,uint32_t primitive,uint32_t count){
    using namespace d3d_submit_detail;
    if(!valid_device(d)||!ptr||(ptr&15)||!words||words>0xffffffu||!count||count>65535||
       (m.load<uint8_t>(d+11068)&1u))return {};
    auto hard=m.load<uint32_t>(d+52),soft=m.load<uint32_t>(d+56);
    if(!valid_cursor(cursor,hard,soft)||uint64_t(cursor)+64>=hard||
       uint64_t(ptr)+uint64_t(words)*4>GuestMemory::address_limit)return {};
    auto* dp=m.raw_write(d,device_bytes,4);
    auto* dst=m.raw_write(cursor+4,64,4);
    const auto* allocation=m.raw_read(ptr,size_t(words)*4,16);
    if(overlaps(dst,64,dp,device_bytes)||overlaps(dst,64,allocation,size_t(words)*4)||
       overlaps(dp,device_bytes,allocation,size_t(words)*4))return {};
    const uint64_t dirty=m.load<uint64_t>(d+24);
    const std::array<uint32_t,16> packet={0x2102u,0u,0x000548bau,m.load<uint32_t>(d+1896),
        m.load<uint32_t>(d+1900),m.load<uint32_t>(d+1904),m.load<uint32_t>(d+1908),
        physical(ptr)|3u,0x10000002u|((words<<2)&0x03fffffcu),0x00025000u,0u,0u,0u,
        0xc0012201u,draw_control(m,d),(count<<16)|(primitive&63u)|128u};
    for(size_t i=0;i<packet.size();++i)put32(dst+i*4,packet[i]);
    put64(dp+24,dirty|1);put32(dp+13844,cursor+64);put32(dp+13848,ptr);put32(dp+13856,words);
    return D3dNativeSubmission{ptr,16};
}
inline std::optional<D3dNativeSubmission> native_d3d_indexed_tail(GuestMemory& m,uint32_t d,
        uint32_t cursor,uint32_t index,uint32_t primitive,uint32_t base_vertex,uint32_t first_index,uint32_t count){
    using namespace d3d_submit_detail;
    if(!valid_device(d)||!index||index>UINT32_MAX-28u||!count||count>65535||
       (m.load<uint8_t>(d+11068)&1u))return {};
    auto hard=m.load<uint32_t>(d+52),soft=m.load<uint32_t>(d+56);
    if(!valid_cursor(cursor,hard,soft)||uint64_t(cursor)+28>=hard)return {};
    auto* dp=m.raw_write(d,device_bytes,4);
    auto* dst=m.raw_write(cursor+4,28,4);
    const auto* src=m.raw_read(index,28,4);
    if(overlaps(dst,28,dp,device_bytes)||overlaps(dst,28,src,28)||overlaps(src,28,dp,device_bytes))return {};
    const auto flags=m.load<uint32_t>(index),base=m.load<uint32_t>(index+24);
    const bool wide=(flags&0x80000000u)!=0;
    const uint64_t address=uint64_t(base)+uint64_t(first_index)*(wide?4u:2u);
    if(address>UINT32_MAX)return {};
    const std::array<uint32_t,7> packet={0x2102u,base_vertex,0xc0032201u,draw_control(m,d),
        (count<<16)|(primitive&63u)|(wide?2048u:0u),physical(uint32_t(address)),
        ((count*(wide?2u:1u))&0xffffffu)|(std::rotl(flags,1)&0xc0000000u)};
    for(size_t i=0;i<packet.size();++i)put32(dst+i*4,packet[i]);
    put32(dp+48,cursor+28);
    return D3dNativeSubmission{0,7};
}

}
