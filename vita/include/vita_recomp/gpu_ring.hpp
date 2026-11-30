#pragma once
#include "guest_memory.hpp"
#include "kernel_memory.hpp"
#include <array>
#include <bitset>
#include <memory>
#include <vector>

namespace vita_recomp {
// Bounded transport for publicly documented PM4 packet framing and simple
// register/fence operations. No draw, event, shader or swap emulation.
class GpuRing {
public:
    enum class State {idle,incomplete,blocked,budget,unsupported};
    struct Progress {State state;uint32_t words,header;};
    static constexpr uint32_t mmio_base=0x7fc80000,reg_base=0x1c0,reg_control=0x1c1,
        reg_readback=0x1c3,reg_read=0x1c4,reg_write=0x1c5;
    explicit GpuRing(GuestMemory& m,PhysicalArena& p):memory_(m),physical_(p){}
    ~GpuRing(){if(installed_)memory_.set_mmio({});}
    void initialize(uint32_t physical,uint32_t size_log2);
    void enable_writeback(uint32_t physical,uint32_t block_log2);
    void submit(uint32_t wptr);
    Progress pump(uint32_t budget=32768);
    bool active()const noexcept{return bool(regs_);}
    bool pending()const noexcept{return active()&&(read_!=write_||!indirect_.empty());}
    uint32_t read_pointer()const noexcept{return read_;}
    uint32_t write_pointer()const noexcept{return write_;}
    bool read_register(uint32_t index,uint32_t& value)const;
    bool write_register(uint32_t index,uint32_t value);
    void install_mmio();
private:
    static constexpr uint32_t register_count=0x8000;
    struct Registers {std::array<uint32_t,register_count> value{};std::bitset<register_count> valid{};};
    struct Stream {uint32_t address,words,cursor;};
    GuestMemory& memory_;PhysicalArena& physical_;
    std::unique_ptr<Registers> regs_;
    std::vector<Stream> indirect_;
    uint32_t address_=0,capacity_=0,read_=0,write_=0,writeback_=0,frequency_=0,since_writeback_=0;
    bool installed_=false;
    uint32_t mapped(uint32_t p,uint32_t bytes,bool writable)const;
    uint32_t available()const;
    uint32_t word(uint32_t offset)const;
    void advance(uint32_t words);
    void store_register(uint32_t index,uint32_t value);
    void writeback(bool force);
    static bool valid_shadow(uint32_t i);
    static bool mm_read(void*,uint32_t,unsigned,uint64_t&);
    static bool mm_write(void*,uint32_t,unsigned,uint64_t);
};
}
