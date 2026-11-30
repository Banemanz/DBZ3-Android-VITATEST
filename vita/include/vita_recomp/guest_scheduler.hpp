#pragma once
#include <chrono>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace vita_recomp {
// Stackful cooperative execution: native threads retain the compiled C++
// call stack, but only one guest thread owns the memory/CPU at a time.
// No asynchronous preemption or guest busy-loop interruption.
class GuestScheduler {
public:
    using Clock=std::chrono::steady_clock;
    using Ready=std::function<std::optional<uint32_t>()>;
    using Deadline=std::optional<Clock::time_point>;
    using Job=std::function<void()>;
    static constexpr uint32_t unsupported=0xc00000bb,timeout=0x102;
    GuestScheduler()=default;
    ~GuestScheduler(){stop();}
    GuestScheduler(const GuestScheduler&)=delete;
    GuestScheduler& operator=(const GuestScheduler&)=delete;
    void bootstrap(uint32_t id);
    bool create(uint32_t id,bool suspended,Job job);
    uint32_t current()const noexcept{return active_;}
    bool finished(uint32_t id)const;
    bool detach(uint32_t id); // only after exit; joins native stack
    bool suspend(uint32_t id,uint32_t& previous);
    bool resume(uint32_t id,uint32_t& previous);
    void yield();
    void set_pump(std::function<Deadline()> pump){pump_=std::move(pump);}
    uint32_t wait(Ready ready,Deadline deadline,uint32_t expired=timeout);
    void stop() noexcept;
    static Deadline after_ticks(uint64_t ticks);
    struct IdleSnapshot { uint32_t polls,waiting,suspended; };
    IdleSnapshot idle_snapshot()const noexcept {return {idle_polls_.load(),waiting_.load(),suspended_.load()};}
private:
    struct Task {
        uint32_t id=0,suspensions=0,result=0,expired=timeout;
        bool finished=false,waiting=false;
        Ready ready;
        Deadline deadline;
        std::thread worker;
#ifdef __vita__
        // A counted native wakeup, retained even if signalled before await().
        int wake=-1;
        ~Task();
#endif
    };
    struct Stopping {};
    std::map<uint32_t,std::unique_ptr<Task>> tasks_;
    std::mutex mutex_;
    std::condition_variable cv_;
    uint32_t active_=0,main_=0;
    bool stopped_=false;
    std::atomic<uint32_t> idle_polls_{0},waiting_{0},suspended_{0};
    std::exception_ptr failure_;
    std::function<Deadline()> pump_;
    // All scheduler methods except current() are called under the guest
    // execution token, or with a worker waiting on this mutex.
    using Lock=std::unique_lock<std::mutex>;
    bool choose(Lock&,uint32_t from);
    void await(Lock&,uint32_t id);
    void notify(uint32_t id) noexcept;
    void fail(std::exception_ptr);
    void worker(uint32_t,Job) noexcept;
};
}
