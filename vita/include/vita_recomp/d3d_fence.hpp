#pragma once
#include "guest_memory.hpp"
namespace vita_recomp {
// XDK 21119 device fields documented by the Android fork's hook map.
// Unsigned distance comparison handles 32-bit fence-tag rollover.
inline bool d3d_fence_pending(uint32_t tag,uint32_t issued,uint32_t completed) noexcept {
    return tag!=0 && uint32_t(issued-tag)<uint32_t(issued-completed);
}
struct D3dFence {uint32_t issued,completed;};
inline D3dFence read_d3d_fence(const GuestMemory& memory,uint32_t device){
    if(!device||uint64_t(device)+11040>GuestMemory::address_limit)
        throw Fault(FaultCode::range,device,11040);
    auto completion=memory.load<uint32_t>(device+11024);
    return {memory.load<uint32_t>(device+11036),memory.load<uint32_t>(completion)};
}
}
