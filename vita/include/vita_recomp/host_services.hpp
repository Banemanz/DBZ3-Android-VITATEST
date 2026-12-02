#pragma once
#include <chrono>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <stdexcept>
#ifdef __vita__
#include <psp2/kernel/threadmgr/mutex.h>
#endif

namespace vita_recomp {
inline uint64_t guest_timebase() {
    using Clock=std::chrono::steady_clock;
    static const auto start=Clock::now();
    auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
    return uint64_t(us)*50; // ReXGlue guest tick frequency is 50 MHz.
}
inline thread_local unsigned guest_global_lock_depth=0;
inline bool guest_global_lock_held() noexcept {return guest_global_lock_depth!=0;}
// The original global lock is overwhelmingly uncontended (guest work
// is cooperatively serialized). Use an ARM LDREX/STREX-backed atomic
// fast path; a real blocking condition-variable path preserves recursion,
// mutual exclusion, and ordering even outside that scheduling contract.
class GlobalMutex {
    std::atomic<uint32_t> state_{0}; // 0 free, 1 held, 2 held/possible waiter
    std::mutex wait_mutex_;
    std::condition_variable wait_cv_;
    inline static thread_local GlobalMutex* owner_=nullptr;
public:
    void lock(){
        if(owner_==this){++guest_global_lock_depth;return;}
        if(owner_)throw std::logic_error("nested distinct guest global locks");
        uint32_t expected=0;
        if(!state_.compare_exchange_strong(expected,1,std::memory_order_acquire,std::memory_order_relaxed)){
            std::unique_lock lock(wait_mutex_);
            while(state_.exchange(2,std::memory_order_acquire)!=0)wait_cv_.wait(lock);
        }
        owner_=this;++guest_global_lock_depth;
    }
    void unlock(){
        if(owner_!=this||!guest_global_lock_depth)std::terminate();
        if(--guest_global_lock_depth)return;
        owner_=nullptr;
        if(state_.exchange(0,std::memory_order_release)==2){
            // Pair with the waiter's mutex: no lost wake if it has marked
            // contention but has not yet entered the condition wait.
            std::lock_guard lock(wait_mutex_);wait_cv_.notify_one();
        }
    }
};

}
namespace rex::thread {
struct global_critical_region {
    static vita_recomp::GlobalMutex& mutex() {
        static vita_recomp::GlobalMutex m;
        return m;
    }
    static std::unique_lock<vita_recomp::GlobalMutex> AcquireDirect(){
        return std::unique_lock<vita_recomp::GlobalMutex>(mutex());
    }
};
}

// Generated unresolved direct branches must stop, not become successful calls.
#ifndef REX_FATAL
#define REX_FATAL(message) throw std::runtime_error(message)
#endif
