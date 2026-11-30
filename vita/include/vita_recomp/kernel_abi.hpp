#pragma once
#include "kernel_memory.hpp"
#include "xex_layout.hpp"
#include <array>

namespace vita_recomp {
// A single bootstrap guest thread. No scheduler, APC delivery, process
// object, or host pointer is exposed. Host workers must not share an instance.
class KernelAbi {
public:
    struct Thread { GuestStack stack{}; uint32_t pcr=0,kthread=0,tls=0,dynamic_tls=0,slots=0; };
    explicit KernelAbi(GuestMemory& memory):memory_(memory),arena_(memory,0x10000000,0x60000000),physical_(memory){}
    Thread bootstrap(const XexLayout& layout,uint32_t stack_base=0x70000000,
                     uint32_t state_base=0x6f000000);
    const Thread& thread() const noexcept { return thread_; }
    template<class C> void bind(C& ctx) const {
        if(!thread_.pcr)throw std::logic_error("guest thread not initialized");
        ctx.r1.u64=thread_.stack.sp;ctx.r13.u64=thread_.pcr;
    }
    template<class C> void attach(Execution<C>& execution) {
        if(&execution.memory!=&memory_)throw std::logic_error("kernel attached to wrong memory");
        execution.kernel=this;
    }
    // Explicitly supported Xbox kernel ordinals; unsupported calls return
    // false WITHOUT mutating inputs or fabricating a success status.
    static bool supports(uint16_t ordinal) noexcept;
    struct Result { uint32_t value=0; bool writes_r3=true; };
    bool invoke(uint16_t ordinal,const std::array<uint32_t,6>& args,Result& result);
    template<class C> bool dispatch(uint16_t ordinal,C& c) {
        Result r;
        if(!invoke(ordinal,{uint32_t(c.r3.u64),uint32_t(c.r4.u64),uint32_t(c.r5.u64),
                            uint32_t(c.r6.u64),uint32_t(c.r7.u64),uint32_t(c.r8.u64)},r))return false;
        if(r.writes_r3)c.r3.u64=r.value;
        return true;
    }
private:
    GuestMemory& memory_;
    VirtualArena arena_;
    PhysicalArena physical_;
    Thread thread_{};
    std::vector<bool> tls_used_;
    uint32_t allocate(uint32_t bp,uint32_t sp,uint32_t flags,uint32_t protect,uint32_t debug);
    uint32_t free(uint32_t bp,uint32_t sp,uint32_t flags,uint32_t debug);
};
}
