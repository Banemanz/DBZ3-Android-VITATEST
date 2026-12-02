#pragma once
#include "guest_memory.hpp"
#include <optional>
namespace vita_recomp {
// Direct submission for the ordinary SDK recording context. All observed
// command ring fields are checked before writing anything. No fake completed
// fences, no ring rollover, no asynchronous MMIO and no callback elision.
// Other modes remain in their original SDK implementation.
inline std::optional<uint32_t> fast_d3d_kickoff(GuestMemory& m,uint32_t d){
    if(!d||d>UINT32_MAX-15344u)return {};
    const auto completion=m.load<uint32_t>(d+11024);
    if(completion)(void)m.load<uint32_t>(completion);
    (void)m.load<uint32_t>(d+13600);
    const auto flags=m.load<uint8_t>(d+11068);
    if(!(flags&0x80u)||(flags&0x7fu))return {};
    const auto state=m.load<uint8_t>(d+11069);
    const auto last=m.load<uint32_t>(d+48);
    const auto start=m.load<uint32_t>(d+15332);
    const auto bound=m.load<uint32_t>(d+56);
    if(last>UINT32_MAX-35u||!start||((last|start|bound)&3u))return {};
    const uint32_t end=last+4,aligned=(end+31u)&~31u;
    if(aligned>bound||end<start||end-start>INT32_MAX||aligned<4)return {};
    uint32_t cursor=0,word=0,address=0;
    bool emit=false;
    if(!(state&0x20u)){
        auto context=m.load<uint32_t>(d+13920);
        if(context){
            if(context>UINT32_MAX-152u)return {};
            if(m.load<uint32_t>(context+152)==0&&end!=start){
                const uint32_t words=(end-start)/4;
                if(!words||words>0x00ffffffu)return {};
                cursor=m.load<uint32_t>(d+13940);
                const auto limit=m.load<uint32_t>(d+13944);
                if(!cursor||cursor>UINT32_MAX-8u||cursor+8u>limit||(cursor&3u))return {};
                // Reject aliasing of the SDK object or recording context.
                const uint64_t cend=uint64_t(cursor)+8;
                if((cursor<uint64_t(d)+15344u&&cend>d)||(cursor<uint64_t(context)+156&&cend>context))return {};
                word=0x81000000u|words;
                address=(start&0x1fffffffu)+(((start>>20)+512u)&0x1000u);
                emit=true;
            }
        }
    }
    // Fail closed on protection/holes or deferred overlapping writes.
    m.check_write(d+15332,4,4);m.check_write(d+48,4,4);
    if(emit){m.check_write(cursor,8,4);m.check_write(d+13940,4,4);}
    if(emit){m.store<uint32_t>(cursor,word);m.store<uint32_t>(cursor+4,address);m.store<uint32_t>(d+13940,cursor+8);}
    m.store<uint32_t>(d+15332,aligned);m.store<uint32_t>(d+48,aligned-4);
    return aligned-4;
}
}
