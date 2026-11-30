#pragma once
#include "guest_memory.hpp"
#include <array>
#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

namespace vita_recomp {
// 256 samples per channel, 48 kHz, BE planar 5.1 float -> native stereo S16.
// All audio-thread buffers are host-owned. It may never touch guest RAM.
class AudioTransport {
public:
    static constexpr unsigned samples=256,queue_limit=8,client_limit=8;
    using Frame=std::array<int16_t,samples*2>;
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
    Submit submit(uint32_t handle,const GuestMemory&,uint32_t samples_address);
    Frame mix();
    bool healthy()const noexcept{return running_.load();}
    static Frame decode(const GuestMemory&,uint32_t address);
    struct Stats {uint32_t submitted=0,nonzero=0,mixed=0,underruns=0,output_errors=0;};
    Stats stats()const noexcept{return {submitted_.load(),nonzero_.load(),mixed_.load(),underruns_.load(),output_errors_.load()};}
private:
    mutable std::mutex mutex_;
    std::map<uint32_t,std::deque<Frame>> clients_;
    std::atomic<bool> running_{false};
    std::atomic<uint32_t> submitted_{0},nonzero_{0},mixed_{0},underruns_{0},output_errors_{0};
    bool manual_=false;
    uint32_t next_=0;
    int port_=-1;
    std::thread output_;
    void output_loop() noexcept;
};
}
