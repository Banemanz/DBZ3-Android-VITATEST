#pragma once
#include "guest_memory.hpp"
#include "image_loader.hpp"
#include <array>
namespace vita_recomp {
struct StackWitness {std::array<uint32_t,12> addresses{};unsigned count=0;};
// Diagnostic only. PPC backchains reveal candidate return addresses,
// not proof that every frame has a saved LR or valid unwinding metadata.
inline StackWitness stack_witness(const GuestMemory& m,GuestStack stack,uint32_t sp,uint32_t code_base,uint32_t code_size){
    StackWitness w;
    const uint64_t end=uint64_t(stack.base)+stack.size,code_end=uint64_t(code_base)+code_size;
    while(w.count<w.addresses.size()&&sp>=stack.base&&uint64_t(sp)+4<=end&&!(sp&15u)){
        const auto frame=m.aot_window(sp,4,Access::read);
        if(!frame.data)break;
        const auto next=m.window_load<uint32_t>(frame,0);
        if(next<=sp||next-sp<32||uint64_t(next)>end||(next&15u))break;
        const auto save=m.aot_window(next-8,4,Access::read);
        if(!save.data)break;
        const auto lr=m.window_load<uint32_t>(save,0);
        if(lr>=code_base&&uint64_t(lr)<code_end&&!(lr&3u))w.addresses[w.count++]=lr;
        else break;
        sp=next;
    }
    return w;
}
}
