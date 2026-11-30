#pragma once
#include <cstdint>

namespace vita_recomp {

// High half of the 128-bit product; ARMv7 lacks __int128. Four 32x32->64
// multiplies give the exact answer without a runtime big-integer library.
constexpr uint64_t multiply_high_unsigned(uint64_t a,uint64_t b) noexcept {
    const uint64_t a0=uint32_t(a), a1=a>>32, b0=uint32_t(b), b1=b>>32;
    const uint64_t w0=a0*b0;
    const uint64_t t=a1*b0+(w0>>32);
    const uint64_t w1=a0*b1+uint32_t(t);
    return a1*b1+(t>>32)+(w1>>32);
}
// Two's-complement correction of the unsigned product, avoiding signed overflow.
constexpr uint64_t multiply_high_signed_bits(uint64_t a,uint64_t b) noexcept {
    return multiply_high_unsigned(a,b)-(a>>63?b:0)-(b>>63?a:0);
}
} // namespace vita_recomp
