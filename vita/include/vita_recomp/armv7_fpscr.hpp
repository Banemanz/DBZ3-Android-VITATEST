#pragma once

#include <cstdint>

namespace vita_recomp {

// Layout of ARMv7 VFP FPSCR. Unlike AArch64 FPCR there is no FZ16;
// the Cortex-A9 Advanced SIMD floating-point path itself has constraints.
// Do not use aarch64 mrs/msr on this CPU.
struct Armv7Fpscr {
    static constexpr uint32_t RoundShift = 22;
    static constexpr uint32_t RoundMaskVal = 3u << RoundShift;
    static constexpr uint32_t FlushMask = 1u << 24;
    static constexpr uint32_t ExceptionMask = (1u<<8)|(1u<<9)|(1u<<10)|
        (1u<<11)|(1u<<12)|(1u<<15);
    static constexpr uint32_t GuestToHost[] = {0u,3u<<22,1u<<22,2u<<22};
    static constexpr uint32_t HostToGuest[] = {0u,2u,3u,1u};
    static constexpr void InitHostExceptions(uint32_t& csr) noexcept { csr &= ~ExceptionMask; }
#if defined(__arm__) && !defined(__aarch64__)
    static uint32_t getcsr() noexcept {
        uint32_t value;
        asm volatile("vmrs %0, fpscr" : "=r"(value));
        return value;
    }
    static void setcsr(uint32_t value) noexcept {
        asm volatile("vmsr fpscr, %0" :: "r"(value) : "memory");
    }
#endif
};

} // namespace vita_recomp
