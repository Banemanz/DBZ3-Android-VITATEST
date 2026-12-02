#pragma once
#include "guest_memory.hpp"
#include <optional>
namespace vita_recomp {
struct D3dBlockerSnapshot {
    uint32_t device=0,completion=0,tag=0,segment=0,ring=0,started=0;
    uint8_t flags=0;
    bool operator==(const D3dBlockerSnapshot&)const=default;
};
inline D3dBlockerSnapshot read_d3d_blocker(const GuestMemory& m,uint32_t a){
    m.check_read(a,24,4);
    D3dBlockerSnapshot s;
    s.device=m.load<uint32_t>(a);
    if(!s.device||uint64_t(s.device)+11152>GuestMemory::address_limit)throw Fault(FaultCode::range,s.device,11152);
    s.flags=m.load<uint8_t>(s.device+11069);
    s.completion=m.load<uint32_t>(s.device+11024);
    if(!s.completion||uint64_t(s.completion)+64>GuestMemory::address_limit)throw Fault(FaultCode::range,s.completion,64);
    s.tag=m.load<uint32_t>(s.completion);
    s.segment=m.load<uint32_t>(s.completion+4);
    s.ring=m.load<uint32_t>(s.completion+60);
    s.started=m.load<uint32_t>(a+20);
    return s;
}
// The caller still tests its actual fence/ring predicates. A zero result
// means SDK disabled; a one result means continue polling. Nullopt invokes
// the original timeout/recovery code, preserving guest-visible semantics.
inline std::optional<uint32_t> fast_d3d_blocker(GuestMemory& m,uint32_t a,uint32_t pcr,uint32_t timeout){
    m.check_read(a,24,4);
    const auto blocker=m.aot_window(a,24,Access::read);
    auto device=m.window_load<uint32_t>(blocker,0);
    if(!device||uint64_t(device)+11152>GuestMemory::address_limit)throw Fault(FaultCode::range,device,11152);
    const auto dev=m.aot_window(device+11016,136,Access::read);
    if(m.window_load<uint8_t>(dev,53)&2)return 0;
    auto completion=m.window_load<uint32_t>(dev,8);
    if(!completion||uint64_t(completion)+4>GuestMemory::address_limit)throw Fault(FaultCode::range,completion,4);
    if(!pcr||uint64_t(pcr)+260>GuestMemory::address_limit)throw Fault(FaultCode::range,pcr,260);
    auto thread=m.load<uint32_t>(pcr+256);
    if(!thread||uint64_t(thread)+336>GuestMemory::address_limit)throw Fault(FaultCode::range,thread,336);
    const auto state=m.aot_window(thread+88,248,Access::read);
    auto tag=m.load<uint32_t>(completion),now=m.window_load<uint32_t>(state,0);
    const bool changed=m.window_load<uint32_t>(blocker,8)!=tag;
    const bool owner=m.window_load<uint32_t>(dev,0)==m.window_load<uint32_t>(state,244)&&m.window_load<uint32_t>(dev,132)!=0;
    auto previous=(changed||owner)?now:m.window_load<uint32_t>(blocker,12);
    if(uint32_t(now-previous)>=timeout)return {};
    // Validate before any mutation so a malformed input falls through.
    if(changed||owner)m.check_write(a+8,8,4);
    if(changed||owner){
        const auto writes=m.aot_window(a+8,8,Access::write);
        if(changed)m.window_store<uint32_t>(writes,0,tag);
        m.window_store<uint32_t>(writes,4,now);
    }
    return 1;
}
}
