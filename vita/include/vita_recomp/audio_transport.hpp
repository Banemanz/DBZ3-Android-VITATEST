#pragma once
#include "guest_memory.hpp"
#include <array>
#include <atomic>
#include <map>
#include <mutex>
#include <thread>
#include <condition_variable>

namespace vita_recomp {
// 256 samples per channel, 48 kHz, BE planar 5.1 float -> native stereo S16.
// All audio-thread buffers are host-owned. It may never touch guest RAM.
// A genuinely empty output batch can be represented by one silence
// submission followed by an idle port. Never skip a submitted block,
// even when its samples happen to be zero.
struct AudioSinkCadence {
    bool silent=false;
    bool submit(unsigned filled) noexcept {
        if(filled){silent=false;return true;}
        if(silent)return false;
        silent=true;return true;
    }
};
class AudioTransport {
public:
    static constexpr unsigned samples=256,queue_limit=8,client_limit=8,output_batch=4;
    using Frame=std::array<int16_t,samples*2>;
    using Batch=std::array<Frame,output_batch>;
    enum class Submit {ok,invalid,full,unavailable};
    ~AudioTransport(){stop();}
    AudioTransport()=default;
    AudioTransport(const AudioTransport&)=delete;
    bool enable_manual_output(); // deterministic independent self-test sink
    bool start();
    void stop() noexcept;
    uint32_t add_client();
    bool remove_client(uint32_t handle);
    bool registered(uint32_t handle)const;
    bool ready(uint32_t handle)const;
    size_t queued(uint32_t handle)const;
    uint32_t submissions(uint32_t handle)const;
    Submit submit(uint32_t handle,const GuestMemory&,uint32_t samples_address);
    Frame mix();
    Batch mix_batch();
    void note_callback() noexcept {callbacks_.fetch_add(1,std::memory_order_relaxed);}
    bool healthy()const noexcept{return running_.load();}
    static Frame decode(const GuestMemory&,uint32_t address);
    struct Stats {uint32_t submitted=0,nonzero=0,mixed=0,underruns=0,output_errors=0,batches=0,callbacks=0,native_writes=0,idle_skips=0;};
    Stats stats()const noexcept{return {submitted_.load(),nonzero_.load(),mixed_.load(),underruns_.load(),output_errors_.load(),batches_.load(),callbacks_.load(),native_writes_.load(),idle_skips_.load()};}
private:
    mutable std::mutex mutex_;
    std::condition_variable submitted_event_;
    // Fixed-size FIFO: no allocator traffic while streaming, no copies
    // between deque blocks. The guest and sink still share a short lock.
    struct Queue {
        std::array<Frame,queue_limit> storage;
        unsigned read=0,count=0;
        uint32_t submissions=0;
        size_t size()const noexcept{return count;}
        bool empty()const noexcept{return !count;}
        void push(const Frame& f){storage[(read+count)%queue_limit]=f;++count;++submissions;}
        const Frame& front()const{return storage[read];}
        void pop(){read=(read+1)%queue_limit;--count;}
    };
    std::map<uint32_t,Queue> clients_;
    std::atomic<bool> running_{false};
    std::atomic<uint32_t> submitted_{0},nonzero_{0},mixed_{0},underruns_{0},output_errors_{0},batches_{0},callbacks_{0},native_writes_{0},idle_skips_{0};
    bool manual_=false;
    uint32_t next_=0;
    int port_=-1;
    std::thread output_;
    void output_loop() noexcept;
    unsigned mix_into(Frame* frames,unsigned count);
};
}
