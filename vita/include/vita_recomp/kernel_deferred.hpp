#pragma once
#include "guest_memory.hpp"
#include "guest_scheduler.hpp"
#include <deque>
#include <map>

namespace vita_recomp {
// Pointer-based dispatcher timers and deferred procedure calls. The scheduler
// owns all access to guest RAM; the timer pump never calls guest code.
class KernelDeferred {
public:
    explicit KernelDeferred(GuestMemory& m):memory_(m){}
    struct Dpc {uint32_t address,routine,context,arg1,arg2;};
    void init_timer(uint32_t p,uint32_t type,uint32_t process);
    bool set_timer(uint32_t p,uint64_t due,uint32_t period,uint32_t dpc,uint64_t now_filetime);
    bool cancel_timer(uint32_t p);
    void init_dpc(uint32_t p,uint32_t routine,uint32_t context);
    bool insert_dpc(uint32_t p,uint32_t arg1,uint32_t arg2);
    bool remove_dpc(uint32_t p);
    bool pending()const noexcept{return !queue_.empty();}
    Dpc pop();
    uint32_t routine(uint32_t p)const;
    GuestScheduler::Deadline pump();
private:
    using Clock=GuestScheduler::Clock;
    struct Timer {Clock::time_point at;uint32_t period,dpc;};
    GuestMemory& memory_;
    std::map<uint32_t,Timer> timers_;
    std::deque<uint32_t> queue_;
    void validate_timer(uint32_t p)const;
    void validate_dpc(uint32_t p)const;
};
}
