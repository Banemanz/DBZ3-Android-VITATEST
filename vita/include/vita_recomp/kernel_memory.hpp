#pragma once
#include "guest_memory.hpp"
#include <map>

namespace vita_recomp {
// Reservation bookkeeping for an exclusive guest virtual-address arena.
// No backing on reserve; commit, decommit, and release are distinct.
// Not thread-safe: the kernel must lock around all mapping changes.
class VirtualArena {
public:
    enum class PageState : uint8_t { reserved, read_only, read_write };
    struct Query { uint32_t allocation_base, base, bytes; PageState state; uint32_t allocation_protect; };
    VirtualArena(GuestMemory& memory,uint32_t begin,uint32_t end,uint32_t allocation_page=GuestMemory::page_size);
    uint32_t page_size()const noexcept{return unit_;}
    VirtualArena(const VirtualArena&)=delete;
    VirtualArena& operator=(const VirtualArena&)=delete;
    uint32_t reserve(uint32_t bytes,uint32_t fixed=0,bool top_down=false,uint32_t protection=4);
    bool commit(uint32_t address,uint32_t bytes,bool writable=true);
    bool decommit(uint32_t address,uint32_t bytes);
    bool release(uint32_t allocation_base);
    bool query(uint32_t address,Query& result) const;
    uint32_t allocation_size(uint32_t address) const;
private:
    struct Area { std::vector<PageState> pages; uint32_t protection; };
    using Areas=std::map<uint32_t,Area>;
    GuestMemory& memory_;
    uint32_t begin_,end_,unit_;
    Areas areas_;
    Areas::iterator containing(uint32_t,uint32_t);
    Areas::const_iterator containing(uint32_t,uint32_t) const;
};

// One physical backing shared by the A/C/E guest address aliases. Bounds
// are physical offsets; returned pointers are in the requested page view.
class PhysicalArena {
public:
    explicit PhysicalArena(GuestMemory& memory):memory_(memory){}
    uint32_t allocate(uint32_t bytes,uint32_t protection,uint32_t min,uint32_t max,uint32_t alignment);
    bool release(uint32_t address);
    uint32_t physical_address(uint32_t address) const;
    uint32_t allocation_size(uint32_t address) const;
    uint32_t protection(uint32_t address) const;
private:
    struct Block {uint32_t bytes,view,protect;};
    GuestMemory& memory_;
    std::map<uint32_t,Block> blocks_;
    std::map<uint32_t,Block>::const_iterator find(uint32_t address) const;
};

// PPC title TLS slot allocation (64 slots are required by the inspected
// XEX). Values belong to guest threads; generations prevent freed/reused
// slots from exposing stale values in a different thread.
class TlsSlots {
public:
    static constexpr uint32_t invalid=UINT32_MAX;
    static constexpr size_t count=64;
    struct Thread {
        std::array<uint32_t,count> values{};
        std::array<uint64_t,count> generations{};
    };
    uint32_t allocate();
    bool release(uint32_t index);
    bool set(Thread& thread,uint32_t index,uint32_t value) const noexcept;
    uint32_t get(const Thread& thread,uint32_t index) const noexcept;
private:
    struct Slot { bool used=false; uint64_t generation=1; };
    std::array<Slot,count> slots_{};
};
}
