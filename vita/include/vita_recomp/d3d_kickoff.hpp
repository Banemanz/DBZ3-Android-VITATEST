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
// Ordinary immediate-context submission can bypass the configuration
// packet builder when the SDK's three input predicates prove no packet.
// This does NOT mark work complete or bypass the actual SDK submitter.
enum class KickoffPrelude {original,clean,frontier};
inline KickoffPrelude kickoff_prelude(const GuestMemory& m,uint32_t d){
    if(!d||d>UINT32_MAX-24500u)return KickoffPrelude::original;
    const auto completion=m.load<uint32_t>(d+11024);
    if(completion)(void)m.load<uint32_t>(completion);
    if(m.load<uint8_t>(d+11068)&0x80u)return KickoffPrelude::original;
    if(m.load<uint32_t>(d+13600))return KickoffPrelude::frontier;
    if(m.load<uint64_t>(d+12248)!=0x00000000ffffffffull||
       (m.load<uint8_t>(d+11070)&4u)||m.load<uint32_t>(d+12256))
        return KickoffPrelude::original;
    return KickoffPrelude::clean;
}
// Native outer KickOff for the verified clean/recording-frontier states.
// Preserve the frame and original LR callsites. All actual command
// submission and optional BlockOnFence still run with the original helper.
template<class Exec,class Context> bool native_clean_kickoff(Exec& exec,Context& ctx){
    GuestMemory& m=exec.memory;
    auto d=ctx.r3.u32,sp=ctx.r1.u32;
    KickoffPrelude plan;
    try{
        plan=kickoff_prelude(m,d);
        if(plan==KickoffPrelude::original||sp<112||!exec.lookup(0x822321B0u)||!exec.lookup(0x82231110u)||
           !m.aot_window(sp-112,112,Access::write).data)return false;
    }catch(const Fault&){return false;}
    // Committed phase. Do not retry a guest body once any state is changed.
    ctx.r12.u64=ctx.lr;
    m.store<uint32_t>(sp-8,ctx.r12.u32);
    m.store<uint64_t>(sp-24,ctx.r30.u64);
    m.store<uint64_t>(sp-16,ctx.r31.u64);
    m.store<uint32_t>(sp-112,sp);ctx.r1.u32=sp-112;
    ctx.r31.u64=ctx.r3.u64;
    if(plan==KickoffPrelude::clean){m.store<uint32_t>(sp-32,0);ctx.r30.u64=0;}
    ctx.lr=0x82232588u;exec.call(0x822321B0u,ctx);
    if(!(m.load<uint8_t>(d+11068)&0x80u)&&m.load<uint32_t>(0x8251DD88u)&&!(m.load<uint8_t>(d+11069)&2u)){
        const auto tag=m.load<uint32_t>(d+11036);
        ctx.r4.u64=uint64_t(tag)-2;ctx.r5.u64=ctx.r6.u64=ctx.r7.u64=0;
        ctx.r3.u64=ctx.r31.u64;ctx.lr=0x822325CCu;exec.call(0x82231110u,ctx);
        m.store<uint8_t>(d+11069,m.load<uint8_t>(d+11069)|2u);
    }
    ctx.r3.u64=m.load<uint32_t>(d+48);
    ctx.r1.u64+=112;
    ctx.r12.u64=m.load<uint32_t>(sp-8);ctx.lr=ctx.r12.u64;
    ctx.r30.u64=m.load<uint64_t>(sp-24);ctx.r31.u64=m.load<uint64_t>(sp-16);
    return true;
}
}
