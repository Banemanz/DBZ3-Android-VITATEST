#pragma once
#include <array>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stdexcept>

namespace vita_recomp {
// One decoder producer, one display consumer. A displayed buffer remains
// leased until the next confirmed handoff, not merely until submit().
template<unsigned N> class MovieBufferQueue {
    static_assert(N>=2);
    enum class Slot : unsigned char {free,writing,ready,held};
    std::array<Slot,N> states_{};
    std::array<unsigned,N> ready_{};
    unsigned head_=0,count_=0;
    bool done_=false,stopped_=false;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::optional<unsigned> free_slot()const{
        for(unsigned i=0;i<N;++i)if(states_[i]==Slot::free)return i;
        return {};
    }
public:
    std::optional<unsigned> acquire(){
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock,[&]{return stopped_||free_slot().has_value();});
        if(stopped_)return {};
        auto i=*free_slot();states_[i]=Slot::writing;return i;
    }
    bool publish(unsigned i){
        std::lock_guard<std::mutex> lock(mutex_);
        if(i>=N||states_[i]!=Slot::writing)throw std::logic_error("movie buffer publication");
        if(stopped_){states_[i]=Slot::free;return false;}
        states_[i]=Slot::ready;ready_[(head_+count_)%N]=i;++count_;cv_.notify_all();return true;
    }
    void abandon(unsigned i){
        std::lock_guard<std::mutex> lock(mutex_);
        if(i>=N||states_[i]!=Slot::writing)throw std::logic_error("movie buffer abandonment");
        states_[i]=Slot::free;cv_.notify_all();
    }
    std::optional<unsigned> take(){
        std::lock_guard<std::mutex> lock(mutex_);
        if(!count_||stopped_)return {};
        const auto i=ready_[head_];head_=(head_+1)%N;--count_;states_[i]=Slot::held;return i;
    }
    void release(unsigned i){
        std::lock_guard<std::mutex> lock(mutex_);
        if(i>=N||states_[i]!=Slot::held)throw std::logic_error("movie buffer release");
        states_[i]=Slot::free;cv_.notify_all();
    }
    void finish(){std::lock_guard<std::mutex> lock(mutex_);done_=true;cv_.notify_all();}
    bool drained()const{std::lock_guard<std::mutex> lock(mutex_);return done_&&!count_;}
    bool stopped()const{std::lock_guard<std::mutex> lock(mutex_);return stopped_;}
    void stop(){std::lock_guard<std::mutex> lock(mutex_);stopped_=true;cv_.notify_all();}
};
}
