#pragma once
#include "guest_memory.hpp"
#include <array>

namespace vita_recomp {
// Bounded guest MS-style printf family. No guest format string or opaque
// pointer is passed directly to host libc, and guest wchar_t is UTF-16.
class KernelFormat {
public:
    explicit KernelFormat(GuestMemory& m):memory_(m){}
    static bool supports(uint16_t id) noexcept;
    uint32_t invoke(uint16_t,const std::array<uint64_t,8>&,uint32_t sp);
private:
    GuestMemory& memory_;
};
}
