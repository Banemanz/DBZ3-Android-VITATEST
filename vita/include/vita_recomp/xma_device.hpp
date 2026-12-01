#pragma once
#include "kernel_memory.hpp"
#include <array>
#include <bitset>
#include <memory>

namespace vita_recomp {
// Serialized XMA context engine. The guest scheduler owns all register
// accesses and decoder work; no asynchronous DMA can race a guest lock.
class XmaDevice {
public:
    static constexpr uint32_t mmio_base=0x7fea0000, count=320, context_size=64;
    explicit XmaDevice(GuestMemory&,PhysicalArena&);
    ~XmaDevice();
    uint32_t allocate();
    bool release(uint32_t guest);
    uint32_t map_context(uint32_t physical_or_alias,uint32_t length) const;
    bool read(uint32_t address,unsigned size,uint64_t& value);
    bool write(uint32_t address,unsigned size,uint64_t value);
    bool codec_available()const noexcept;
    struct Stats {uint32_t work_calls=0,decode_calls=0,decode_us=0,work_us=0;};
    static Stats stats() noexcept;
private:
    struct Decoder;
    GuestMemory& memory_;
    PhysicalArena& physical_;
    uint32_t base_=0,control_=3,current_=0,next_=1;
    std::bitset<count> allocated_,pending_;
    std::array<std::unique_ptr<Decoder>,count> decoders_{};
    bool ensure_pool();
    int index(uint32_t guest) const;
    void clear(unsigned id);
    void work(unsigned id);
    void drain();
    const uint8_t* physical_read(uint32_t addr,uint32_t bytes) const;
    uint8_t* physical_write(uint32_t addr,uint32_t bytes);
};
}
