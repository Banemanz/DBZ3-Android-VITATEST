#pragma once
#include "guest_memory.hpp"
#include <map>
namespace vita_recomp {
class KernelPool {
public:
    explicit KernelPool(GuestMemory& mem):memory_(mem){}
    uint32_t allocate(uint32_t bytes,uint32_t tag,bool zero);
    bool release(uint32_t pointer);
    uint32_t size(uint32_t pointer)const;
private:
    struct Slab {uint32_t bytes;std::map<uint32_t,uint32_t> free;unsigned live=0;};
    struct Allocation {uint32_t slab,bytes,tag;};
    GuestMemory& memory_;
    std::map<uint32_t,Slab> slabs_;
    std::map<uint32_t,Allocation> allocations_;
};
}
