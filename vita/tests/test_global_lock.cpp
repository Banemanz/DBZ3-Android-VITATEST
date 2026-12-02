#include "vita_recomp/host_services.hpp"
#include <array>
#include <cassert>
#include <thread>
#include <vector>
#include <atomic>
#include <cstdio>
int main(){
    using namespace vita_recomp;
    GlobalMutex mutex;
    std::atomic<unsigned> ready{0};
    std::atomic<bool> start{false};
    unsigned shared=0;
    std::array<std::thread,4> threads;
    for(auto& t:threads)t=std::thread([&]{
        ready.fetch_add(1);while(!start.load())std::this_thread::yield();
        for(unsigned i=0;i<20000;++i){
            assert(!guest_global_lock_held());
            std::lock_guard outer(mutex);
            assert(guest_global_lock_depth==1);
            {std::lock_guard inner(mutex);assert(guest_global_lock_depth==2);++shared;}
            assert(guest_global_lock_depth==1);
            if((i&255)==0)std::this_thread::yield();
        }
        assert(!guest_global_lock_held());
    });
    while(ready.load()!=threads.size())std::this_thread::yield();
    start.store(true);for(auto& t:threads)t.join();
    assert(shared==80000);
    std::puts("GUEST GLOBAL LOCK: 80,000 recursive sections from four contending host threads; ownership + count PASS");
}
