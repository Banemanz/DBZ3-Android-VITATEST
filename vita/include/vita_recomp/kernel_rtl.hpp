#pragma once
#include "kernel_objects.hpp"
#include "kernel_pool.hpp"
#include <set>
namespace vita_recomp {
class KernelRtl {
public:
    KernelRtl(GuestMemory& m,KernelPool& p):memory_(m),pool_(p){}
    bool invoke(uint16_t,const KernelArgs&,KernelObjects::Result&);
private:
    GuestMemory& memory_;KernelPool& pool_;
    std::set<uint32_t> strings_;
};
}
