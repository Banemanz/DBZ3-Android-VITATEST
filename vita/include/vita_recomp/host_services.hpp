#pragma once
#include <chrono>
#include <mutex>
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
#ifdef __vita__
class GlobalMutex {
    SceUID uid_;
public:
    GlobalMutex():uid_(sceKernelCreateMutex("GuestGlobal",SCE_KERNEL_MUTEX_ATTR_RECURSIVE,0,nullptr)){
        if(uid_<0)throw std::runtime_error("cannot create guest global mutex");
    }
    ~GlobalMutex(){sceKernelDeleteMutex(uid_);}
    void lock(){if(sceKernelLockMutex(uid_,1,nullptr)<0)throw std::runtime_error("guest global lock failed");}
    void unlock(){if(sceKernelUnlockMutex(uid_,1)<0)std::terminate();}
};
#else
using GlobalMutex=std::recursive_mutex;
#endif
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
