#pragma once
#include <array>
#include <atomic>
#include <cstdint>
namespace vita_recomp::render {
// Exact per-slot fragment completion stamps: a later/old stamp is not
// proof of this scene's completion. Zero and missing slots never retire.
// The renderer owns the region and may reset/reuse a slot only once
// all currently submitted resource leases are retired.
template<unsigned Capacity> class CompletionFence {
    volatile uint32_t* words_=nullptr;
    std::array<uint32_t,Capacity> expected_{};
    uint32_t serial_=0;
public:
    void attach(volatile uint32_t* words)noexcept{words_=words;expected_.fill(0);}
    bool available()const noexcept{return words_!=nullptr;}
    uint32_t issue(unsigned slot)noexcept{
        if(!words_||slot>=Capacity)return 0;
        if(++serial_==0)++serial_;
        words_[slot]=0;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        return expected_[slot]=serial_;
    }
    volatile uint32_t* address(unsigned slot)const noexcept{return words_&&slot<Capacity?words_+slot:nullptr;}
    bool completed_slot(unsigned slot)const noexcept{
        if(!words_||slot>=Capacity||!expected_[slot]||words_[slot]!=expected_[slot])return false;
        std::atomic_thread_fence(std::memory_order_acquire);return true;
    }
    bool completed(unsigned count)const noexcept{
        if(!words_||!count||count>Capacity)return false;
        for(unsigned i=0;i<count;++i)
            if(!expected_[i]||words_[i]!=expected_[i])return false;
        std::atomic_thread_fence(std::memory_order_acquire);
        return true;
    }
    void retire()noexcept{expected_.fill(0);}
};
}
